#include "schedule.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "font.h"
#include "store.h"

extern const uint8_t schedule_default_json_start[] asm("_binary_schedule_default_json_start");
extern const uint8_t schedule_default_json_end[] asm("_binary_schedule_default_json_end");

#define MAX_SCHEDULE_UPLOAD_BYTES 16384

static const char *TAG = "schedule";
static bool s_reload_requested;

/* UTF-8 安全复制：截断时不切断多字节字符 */
static void copy_utf8(char *dst, size_t cap, const char *src)
{
    if (cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len < cap) {
        memcpy(dst, src, len + 1);
        return;
    }
    size_t n = cap - 1;
    while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
        n--;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* Howard Hinnant 的 days_from_civil / civil_from_days */
int schedule_days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int)doe - 719468;
}

void schedule_date_from_days(int days, int *y, int *m, int *d)
{
    int z = days + 719468;
    int era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int yy = (int)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned dd = doy - (153 * mp + 2) / 5 + 1;
    unsigned mm = mp + (mp < 10 ? 3 : -9);
    *y = yy + (mm <= 2);
    *m = (int)mm;
    *d = (int)dd;
}

static int weekday_from_days(int days)
{
    return ((days + 3) % 7 + 7) % 7 + 1; /* 1=周一 .. 7=周日 */
}

static int floor_div(int a, int b)
{
    int q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) {
        q--;
    }
    return q;
}

int schedule_minutes(const char *hhmm)
{
    int h = 0;
    int m = 0;
    if (hhmm == NULL) {
        return 0;
    }
    if (sscanf(hhmm, "%d:%d", &h, &m) != 2) {
        return 0;
    }
    return h * 60 + m;
}

static bool course_in_week(const ss_course_t *c, int week, bool week_valid)
{
    if (c->week_count == 0 || !week_valid) {
        return true;
    }
    for (int i = 0; i < c->week_count; ++i) {
        if (c->weeks[i] == week) {
            return true;
        }
    }
    return false;
}

static void sort_courses(ss_schedule_t *schedule)
{
    for (int i = 1; i < schedule->course_count; ++i) {
        ss_course_t key = schedule->courses[i];
        int j = i - 1;
        while (j >= 0) {
            ss_course_t *prev = &schedule->courses[j];
            int prev_key = prev->day * 10000 + schedule_minutes(prev->start);
            int new_key = key.day * 10000 + schedule_minutes(key.start);
            if (prev_key <= new_key) {
                break;
            }
            schedule->courses[j + 1] = *prev;
            j--;
        }
        schedule->courses[j + 1] = key;
    }
}

static int upload_minutes(const cJSON *value)
{
    if (!cJSON_IsString(value)) return -1;
    const char *s = value->valuestring;
    size_t n = strlen(s);
    if ((n != 4 && n != 5) || s[n - 3] != ':') return -1;
    for (size_t i = 0; i < n; ++i) {
        if (i != n - 3 && (s[i] < '0' || s[i] > '9')) return -1;
    }
    int minutes = schedule_minutes(s);
    return s[n - 2] <= '5' && minutes < 1440 ? minutes : -1;
}

static const char *course_error(const cJSON *item)
{
    const cJSON *day = cJSON_GetObjectItemCaseSensitive(item, "day");
    if (!cJSON_IsNumber(day) || day->valuedouble != day->valueint ||
        day->valueint < 1 || day->valueint > 7) return "星期应为 1 到 7 的整数";
    int start = upload_minutes(cJSON_GetObjectItemCaseSensitive(item, "start"));
    int end = upload_minutes(cJSON_GetObjectItemCaseSensitive(item, "end"));
    if (start < 0 || end < 0) return "请填写有效时间，如 08:20";
    if (end <= start) return "结束时间应晚于开始时间";
    const cJSON *weeks = cJSON_GetObjectItemCaseSensitive(item, "weeks");
    if (!weeks) return NULL;
    if (!cJSON_IsArray(weeks)) return "weeks 应为数组";
    if (cJSON_GetArraySize(weeks) > SS_MAX_WEEKS) return "周次数量超限";
    const cJSON *w = NULL;
    cJSON_ArrayForEach(w, weeks) {
        if (!cJSON_IsNumber(w) || w->valuedouble != w->valueint ||
            w->valueint < 1 || w->valueint > 255) return "周次应为 1 到 255 的整数";
    }
    return NULL;
}

/* 仅新上传时严格校验，旧版已保存的课表仍可读取。 */
static bool parse_schedule(ss_schedule_t *schedule, const char *json, size_t len,
                           char *error, size_t error_cap)
{
    if (schedule == NULL || json == NULL || len == 0 || len > 64 * 1024) {
        return false;
    }
    memset(schedule, 0, sizeof(*schedule));

    char *copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return false;
    }
    memcpy(copy, json, len);
    copy[len] = '\0';

    cJSON *root = cJSON_ParseWithOpts(copy, NULL, error != NULL);
    free(copy);
    if (root == NULL) {
        return false;
    }

    const cJSON *courses = cJSON_GetObjectItemCaseSensitive(root, "courses");
    if (!cJSON_IsArray(courses)) {
        cJSON_Delete(root);
        return false;
    }

    const cJSON *term = cJSON_GetObjectItemCaseSensitive(root, "term_start");
    if (cJSON_IsString(term) && term->valuestring != NULL) {
        int y, m, d;
        if (sscanf(term->valuestring, "%d-%d-%d", &y, &m, &d) == 3) {
            schedule->has_term_start = true;
            schedule->term_start_day = schedule_days_from_civil(y, m, d);
        }
    }

    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, courses) {
        if (schedule->course_count >= SS_MAX_COURSES) {
            if (error) {
                snprintf(error, error_cap, "课表最多支持 %d 条课程", SS_MAX_COURSES);
                cJSON_Delete(root);
                return false;
            }
            break;
        }
        if (error) {
            const char *reason = course_error(item);
            if (reason) {
                snprintf(error, error_cap, "第 %d 条课程：%s", schedule->course_count + 1, reason);
                cJSON_Delete(root);
                return false;
            }
        }
        const cJSON *day = cJSON_GetObjectItemCaseSensitive(item, "day");
        const cJSON *start = cJSON_GetObjectItemCaseSensitive(item, "start");
        const cJSON *end = cJSON_GetObjectItemCaseSensitive(item, "end");
        if (!cJSON_IsNumber(day) || !cJSON_IsString(start) || !cJSON_IsString(end)) {
            continue;
        }
        int day_num = day->valueint;
        if (day_num < 1 || day_num > 7) {
            continue;
        }

        ss_course_t *c = &schedule->courses[schedule->course_count];
        memset(c, 0, sizeof(*c));
        c->day = (uint8_t)day_num;
        copy_utf8(c->start, sizeof(c->start), start->valuestring);
        copy_utf8(c->end, sizeof(c->end), end->valuestring);

        const cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
        if (cJSON_IsString(name)) {
            copy_utf8(c->name, sizeof(c->name), name->valuestring);
        }
        const cJSON *room = cJSON_GetObjectItemCaseSensitive(item, "room");
        if (cJSON_IsString(room)) {
            copy_utf8(c->room, sizeof(c->room), room->valuestring);
        }
        const cJSON *teacher = cJSON_GetObjectItemCaseSensitive(item, "teacher");
        if (cJSON_IsString(teacher)) {
            copy_utf8(c->teacher, sizeof(c->teacher), teacher->valuestring);
        }

        const cJSON *weeks = cJSON_GetObjectItemCaseSensitive(item, "weeks");
        if (cJSON_IsArray(weeks)) {
            const cJSON *w = NULL;
            cJSON_ArrayForEach(w, weeks) {
                if (!cJSON_IsNumber(w) || c->week_count >= SS_MAX_WEEKS) {
                    continue;
                }
                int week = w->valueint;
                if (week >= 1 && week <= 255) {
                    c->weeks[c->week_count++] = (uint8_t)week;
                }
            }
        }

        schedule->course_count++;
    }

    cJSON_Delete(root);
    sort_courses(schedule);
    return true;
}

esp_err_t schedule_load_embedded(ss_schedule_t *schedule)
{
    if (schedule == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t len = (size_t)(schedule_default_json_end - schedule_default_json_start);
    if (!parse_schedule(schedule, (const char *)schedule_default_json_start, len, NULL, 0)) {
        ESP_LOGE(TAG, "默认课表解析失败");
        return ESP_ERR_INVALID_RESPONSE;
    }
    ESP_LOGI(TAG, "默认课表已加载: %d 门课", schedule->course_count);
    return ESP_OK;
}

esp_err_t schedule_load(ss_schedule_t *schedule)
{
    if (schedule == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    char *json = NULL;
    size_t len = 0;
    if (store_load_schedule_json(&json, &len)) {
        bool ok = parse_schedule(schedule, json, len, NULL, 0);
        free(json);
        if (ok) {
            ESP_LOGI(TAG, "课表已从 NVS 加载: %d 门课", schedule->course_count);
            s_reload_requested = false;
            return ESP_OK;
        }
        ESP_LOGW(TAG, "NVS 课表解析失败，回退嵌入默认课表");
    }
    esp_err_t err = schedule_load_embedded(schedule);
    if (err == ESP_OK) {
        s_reload_requested = false;
    }
    return err;
}

bool schedule_active_json(char **out, size_t *len)
{
    if (out == NULL || len == NULL) {
        return false;
    }
    *out = NULL;
    *len = 0;
    if (store_load_schedule_json(out, len)) {
        return true;
    }
    size_t n = (size_t)(schedule_default_json_end - schedule_default_json_start);
    char *buf = (char *)malloc(n + 1);
    if (buf == NULL) {
        return false;
    }
    memcpy(buf, schedule_default_json_start, n);
    buf[n] = '\0';
    *out = buf;
    *len = n;
    return true;
}

static size_t encode_utf8(uint32_t cp, char buf[5])
{
    if (cp < 0x80) {
        buf[0] = (char)cp;
        buf[1] = '\0';
        return 1;
    }
    if (cp < 0x800) {
        buf[0] = (char)(0xC0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3F));
        buf[2] = '\0';
        return 2;
    }
    if (cp < 0x10000) {
        buf[0] = (char)(0xE0 | (cp >> 12));
        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = (char)(0x80 | (cp & 0x3F));
        buf[3] = '\0';
        return 3;
    }
    buf[0] = (char)(0xF0 | (cp >> 18));
    buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    buf[3] = (char)(0x80 | (cp & 0x3F));
    buf[4] = '\0';
    return 4;
}

/* 收集 17/24/34/38 字库中缺少的字符（用于上传时的警告） */
static void collect_missing(const char *text, char *missing, size_t cap, size_t *used)
{
    if (text == NULL || missing == NULL || cap == 0) {
        return;
    }
    static const int sizes[4] = {17, 24, 34, 38};
    const char *p = text;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        if (cp < 0x20) {
            continue;
        }
        bool present = true;
        for (int i = 0; i < 4; ++i) {
            const ss_font_t *f = font_get(sizes[i]);
            if (f != NULL && font_glyph_index(f, cp) < 0) {
                present = false;
                break;
            }
        }
        if (present) {
            continue;
        }
        char seq[5];
        encode_utf8(cp, seq);
        if (strstr(missing, seq) != NULL) {
            continue;
        }
        size_t n = strlen(seq);
        if (*used + n + 1 > cap) {
            continue;
        }
        memcpy(missing + *used, seq, n);
        *used += n;
        missing[*used] = '\0';
    }
}

esp_err_t schedule_save_uploaded(const char *json, size_t len,
                                 char *missing, size_t missing_cap)
{
    if (missing != NULL && missing_cap > 0) {
        missing[0] = '\0';
    }
    if (json == NULL || len == 0 || len > MAX_SCHEDULE_UPLOAD_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }

    ss_schedule_t *tmp = (ss_schedule_t *)malloc(sizeof(*tmp));
    if (tmp == NULL) {
        return ESP_ERR_NO_MEM;
    }
    char fallback[1];
    bool ok = parse_schedule(tmp, json, len, missing ? missing : fallback,
                             missing ? missing_cap : sizeof(fallback));
    if (ok && missing != NULL && missing_cap > 0) {
        size_t used = 0;
        for (int i = 0; i < tmp->course_count; ++i) {
            collect_missing(tmp->courses[i].name, missing, missing_cap, &used);
            collect_missing(tmp->courses[i].room, missing, missing_cap, &used);
            collect_missing(tmp->courses[i].teacher, missing, missing_cap, &used);
        }
    }
    free(tmp);
    if (!ok) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!store_save_schedule_json(json, len)) {
        ESP_LOGE(TAG, "课表写入 NVS 失败（可能空间不足）");
        return ESP_FAIL;
    }
    s_reload_requested = true;
    return ESP_OK;
}

bool schedule_clear_uploaded(void)
{
    if (!store_clear_schedule_json()) {
        return false;
    }
    s_reload_requested = true;
    return true;
}

bool schedule_take_reload(void)
{
    bool v = s_reload_requested;
    s_reload_requested = false;
    return v;
}

void schedule_today_view(const ss_schedule_t *schedule, time_t now, ss_course_view_t *view)
{
    memset(view, 0, sizeof(*view));
    if (schedule == NULL) {
        strcpy(view->title, "暂无课程");
        return;
    }

    struct tm tm;
    if (localtime_r(&now, &tm) == NULL) {
        strcpy(view->title, "暂无课程");
        return;
    }

    int today_days = schedule_days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    int now_min = tm.tm_hour * 60 + tm.tm_min;
    int today_wd = weekday_from_days(today_days);

    bool today_week_valid = schedule->has_term_start;
    int today_week = 0;
    if (today_week_valid) {
        today_week = floor_div(today_days - schedule->term_start_day, 7) + 1;
    }

    const ss_course_t *first4[4] = {0};
    int total = 0;
    for (int i = 0; i < schedule->course_count; ++i) {
        const ss_course_t *c = &schedule->courses[i];
        if (c->day != today_wd) {
            continue;
        }
        if (!course_in_week(c, today_week, today_week_valid)) {
            continue;
        }
        int end_min = schedule_minutes(c->end[0] ? c->end : c->start);
        if (end_min > now_min) {
            if (total < 4) {
                first4[total] = c;
            }
            total++;
        }
    }

    if (total > 0) {
        strcpy(view->title, "今日其余课程");
        view->is_today = true;
        view->has_courses = true;
        view->count = total > 4 ? 4 : total;
        for (int i = 0; i < view->count; ++i) {
            view->items[i] = first4[i];
        }
        return;
    }

    for (int offset = 1; offset <= 7; ++offset) {
        int day_days = today_days + offset;
        int day_wd = weekday_from_days(day_days);
        bool week_valid = schedule->has_term_start;
        int week = 0;
        if (week_valid) {
            week = floor_div(day_days - schedule->term_start_day, 7) + 1;
        }

        const ss_course_t *day_first4[4] = {0};
        int day_total = 0;
        for (int i = 0; i < schedule->course_count; ++i) {
            const ss_course_t *c = &schedule->courses[i];
            if (c->day != day_wd) {
                continue;
            }
            if (!course_in_week(c, week, week_valid)) {
                continue;
            }
            if (day_total < 4) {
                day_first4[day_total] = c;
            }
            day_total++;
        }

        if (day_total > 0) {
            if (offset == 1) {
                strcpy(view->title, "明日其余课程");
                view->is_tomorrow = true;
            } else {
                int y, m, d;
                schedule_date_from_days(day_days, &y, &m, &d);
                snprintf(view->title, sizeof(view->title), "%d/%d 其余课程", m, d);
            }
            view->has_courses = true;
            view->count = day_total > 4 ? 4 : day_total;
            for (int i = 0; i < view->count; ++i) {
                view->items[i] = day_first4[i];
            }
            return;
        }
    }

    strcpy(view->title, "暂无课程");
}

int schedule_minutes_to_next(const ss_schedule_t *schedule, time_t now)
{
    if (schedule == NULL) {
        return -1;
    }
    struct tm tm;
    if (localtime_r(&now, &tm) == NULL) {
        return -1;
    }
    int today_days = schedule_days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    int now_min = tm.tm_hour * 60 + tm.tm_min;
    int best = -1;
    for (int offset = 0; offset <= 7; ++offset) {
        int day_days = today_days + offset;
        int wd = weekday_from_days(day_days);
        bool week_valid = schedule->has_term_start;
        int week = week_valid ? floor_div(day_days - schedule->term_start_day, 7) + 1 : 0;
        for (int i = 0; i < schedule->course_count; ++i) {
            const ss_course_t *c = &schedule->courses[i];
            if (c->day != wd || !course_in_week(c, week, week_valid)) {
                continue;
            }
            int start_min = schedule_minutes(c->start);
            int end_min = schedule_minutes(c->end[0] ? c->end : c->start);
            if (offset == 0) {
                if (start_min <= now_min && now_min < end_min) {
                    return 0; /* 正在上课 */
                }
                if (start_min <= now_min) {
                    continue; /* 今天的课已经上完 */
                }
                int delta = start_min - now_min;
                if (best < 0 || delta < best) {
                    best = delta;
                }
            } else {
                int delta = offset * 1440 + start_min - now_min;
                if (best < 0 || delta < best) {
                    best = delta;
                }
            }
        }
    }
    return best;
}

int schedule_minutes_since_class_end(const ss_schedule_t *schedule, time_t now)
{
    if (schedule == NULL) {
        return -1;
    }
    struct tm tm;
    if (localtime_r(&now, &tm) == NULL) {
        return -1;
    }
    int today_days = schedule_days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    int now_min = tm.tm_hour * 60 + tm.tm_min;
    int wd = weekday_from_days(today_days);
    bool week_valid = schedule->has_term_start;
    int week = week_valid ? floor_div(today_days - schedule->term_start_day, 7) + 1 : 0;
    int since = -1;
    for (int i = 0; i < schedule->course_count; ++i) {
        const ss_course_t *c = &schedule->courses[i];
        if (c->day != wd || !course_in_week(c, week, week_valid)) {
            continue;
        }
        int start_min = schedule_minutes(c->start);
        int end_min = schedule_minutes(c->end[0] ? c->end : c->start);
        if (end_min <= start_min || end_min > now_min) {
            continue; /* 时间无效、还没结束或正在上课 */
        }
        int delta = now_min - end_min;
        if (since < 0 || delta < since) {
            since = delta; /* 取最近一次下课 */
        }
    }
    return since;
}
