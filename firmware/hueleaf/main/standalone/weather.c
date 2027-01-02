#include "weather.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_rom_md5.h"
#include "schedule.h"
#include "ss_config.h"

static const char *TAG = "weather";

/* 小米/气象局天气代码 0..31（32 以上另有扩展代码，见 weather_code_text） */
static const char *WEATHER_TEXT[32] = {
    "晴", "多云", "阴", "阵雨", "雷阵雨", "雷阵雨伴冰雹", "雨夹雪", "小雨", "中雨", "大雨",
    "暴雨", "大暴雨", "特大暴雨", "阵雪", "小雪", "中雪", "大雪", "暴雪", "雾", "冻雨",
    "沙尘暴", "小到中雨", "中到大雨", "大到暴雨", "暴雨到大暴雨", "大暴雨到特大暴雨",
    "小到中雪", "中到大雪", "大到暴雪", "浮尘", "扬沙", "强沙尘暴",
};

static bool is_rain_code(int code)
{
    switch (code) {
    case 3:
    case 4:
    case 5:
    case 6:
    case 7:
    case 8:
    case 9:
    case 10:
    case 11:
    case 12:
    case 19:
    case 21:
    case 22:
    case 23:
    case 24:
    case 25:
        return true;
    default:
        return false;
    }
}

const char *weather_code_text(int code)
{
    if (code >= 0 && code < 32) {
        return WEATHER_TEXT[code];
    }
    /* 中国气象局扩展代码（小米接口 current.weather 会返回，如 53=霾） */
    switch (code) {
    case 32:
        return "浓雾";
    case 33:
        return "龙卷风";
    case 34:
        return "弱高吹雪";
    case 35:
        return "轻雾";
    case 49:
        return "强浓雾";
    case 53:
        return "霾";
    case 54:
        return "中度霾";
    case 55:
        return "重度霾";
    case 56:
        return "严重霾";
    case 57:
        return "大雾";
    case 58:
        return "特强浓雾";
    case 301:
        return "雨";
    case 302:
        return "雪";
    default:
        return "未知";
    }
}

/* 预警等级：0 未知/其他，1 蓝，2 黄，3 橙，4 红 */
static uint8_t alert_level_of(const char *text)
{
    if (text == NULL) {
        return 0;
    }
    if (strstr(text, "红") != NULL) {
        return 4;
    }
    if (strstr(text, "橙") != NULL) {
        return 3;
    }
    if (strstr(text, "黄") != NULL) {
        return 2;
    }
    if (strstr(text, "蓝") != NULL) {
        return 1;
    }
    return 0;
}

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

/* 从一条预警对象里取出画面用的种类文字与等级。
 * 画面只显示预警种类（type，如 寒潮/大雾/低温），颜色代表等级；
 * type 缺失才退回 title/buttonName。等级优先取 level 字段，
 * 缺失时用完整标题兜底（type 本身不含颜色字）。 */
static void alert_item_of(const cJSON *item, char *text, size_t text_cap, uint8_t *lv_out)
{
    const cJSON *src = NULL;
    const char *keys[] = {"type", "title", "buttonName"};
    for (int i = 0; i < 3; ++i) {
        const cJSON *candidate = cJSON_GetObjectItemCaseSensitive(item, keys[i]);
        if (cJSON_IsString(candidate) && candidate->valuestring != NULL &&
            candidate->valuestring[0] != '\0') {
            src = candidate;
            break;
        }
    }
    copy_utf8(text, text_cap, src ? src->valuestring : "天气预警");

    char title[80] = "";
    const cJSON *title_item = cJSON_GetObjectItemCaseSensitive(item, "title");
    if (cJSON_IsString(title_item) && title_item->valuestring != NULL) {
        copy_utf8(title, sizeof(title), title_item->valuestring);
    }
    char level[16] = "";
    const cJSON *lvl = cJSON_GetObjectItemCaseSensitive(item, "level");
    if (cJSON_IsString(lvl) && lvl->valuestring != NULL) {
        copy_utf8(level, sizeof(level), lvl->valuestring);
    }
    uint8_t lv = alert_level_of(level);
    if (lv == 0) {
        lv = alert_level_of(title[0] ? title : text);
    }
    if (lv_out != NULL) {
        *lv_out = lv;
    }
}

static void md5_hex(const char *text, char out[33])
{
    uint8_t digest[16];
    md5_context_t ctx;
    esp_rom_md5_init(&ctx);
    esp_rom_md5_update(&ctx, text, (uint32_t)strlen(text));
    esp_rom_md5_final(digest, &ctx);
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 0x0F];
    }
    out[32] = '\0';
}

static void json_string(const cJSON *item, char *dst, size_t cap)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        copy_utf8(dst, cap, item->valuestring);
    } else if (cJSON_IsNumber(item)) {
        snprintf(dst, cap, "%d", item->valueint);
    } else {
        dst[0] = '\0';
    }
}

static int json_int(const cJSON *item, int fallback)
{
    if (cJSON_IsNumber(item)) {
        return item->valueint;
    }
    if (cJSON_IsString(item) && item->valuestring != NULL && item->valuestring[0]) {
        return atoi(item->valuestring);
    }
    return fallback;
}

/* 解析 ISO-8601 时间（如 2026-12-15T21:00:00+08:00）为 UTC epoch 秒 */
static bool parse_iso_time(const char *s, time_t *out)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
    if (s == NULL || sscanf(s, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &sec) != 6) {
        return false;
    }
    int offset_min = 0;
    const char *t = strchr(s, 'T');
    const char *p = t ? t + 1 : NULL;
    if (p != NULL) {
        const char *plus = strchr(p, '+');
        const char *minus = strchr(p, '-');
        if (plus != NULL) {
            int oh = 0, om = 0;
            if (sscanf(plus + 1, "%d:%d", &oh, &om) >= 1) {
                offset_min = oh * 60 + om;
            }
        } else if (minus != NULL) {
            int oh = 0, om = 0;
            if (sscanf(minus + 1, "%d:%d", &oh, &om) >= 1) {
                offset_min = -(oh * 60 + om);
            }
        }
    }
    int days = schedule_days_from_civil(y, mo, d);
    *out = (time_t)days * 86400 + (time_t)h * 3600 + (time_t)mi * 60 + sec -
           (time_t)offset_min * 60;
    return true;
}

static bool http_read_body(const char *url, char **body, size_t *body_len)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 20000,
        .buffer_size = 2048,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return false;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTPS open 失败: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return false;
    }

    int64_t content_length = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGE(TAG, "天气接口 HTTP %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }
    if (content_length > 65536) {
        ESP_LOGE(TAG, "天气响应过大: %lld", (long long)content_length);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }

    size_t cap = content_length > 0 ? (size_t)content_length + 1 : 4096;
    if (cap > 65536) {
        cap = 65536;
    }
    char *buf = (char *)malloc(cap);
    if (buf == NULL) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return false;
    }

    size_t len = 0;
    bool ok = true;
    for (;;) {
        if (len + 1 >= cap) {
            if (cap >= 65536) {
                ok = false;
                break;
            }
            size_t new_cap = cap * 2;
            char *grown = (char *)realloc(buf, new_cap);
            if (grown == NULL) {
                ok = false;
                break;
            }
            buf = grown;
            cap = new_cap;
        }
        int n = esp_http_client_read(client, buf + len, (int)(cap - 1 - len));
        if (n < 0) {
            ok = false;
            break;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (!ok || len == 0) {
        free(buf);
        return false;
    }
    buf[len] = '\0';
    *body = buf;
    *body_len = len;
    return true;
}

void weather_clear(ss_weather_t *weather)
{
    if (weather != NULL) {
        memset(weather, 0, sizeof(*weather));
    }
}

static int hourly_value(const cJSON *series, const cJSON *values, time_t slot, int fallback)
{
    const cJSON *pub = cJSON_GetObjectItemCaseSensitive(series, "pubTime");
    time_t start;
    if (!cJSON_IsString(pub) || !parse_iso_time(pub->valuestring, &start) ||
        !cJSON_IsArray(values)) return fallback;
    start -= start % 3600;
    if (slot < start || slot - start >= 48*3600) return fallback;
    return json_int(cJSON_GetArrayItem(values, (slot-start)/3600), fallback);
}

bool weather_fetch(ss_weather_t *out, time_t now)
{
    if (out == NULL) {
        return false;
    }

    char query[160];
    snprintf(query, sizeof(query),
             "appKey=%s&device=mi&isGlobal=false&latitude=%s&locale=zh_cn&longitude=%s",
             SS_WEATHER_APPKEY, SS_WEATHER_LAT, SS_WEATHER_LON);

    char sign[33];
    md5_hex(query, sign);

    char url[280];
    snprintf(url, sizeof(url),
             "https://weatherapi.market.xiaomi.com/wtr-v3/weather/all?%s&sign=%s",
             query, sign);

    char *body = NULL;
    size_t body_len = 0;
    if (!http_read_body(url, &body, &body_len)) {
        ESP_LOGW(TAG, "天气抓取失败（保留旧值）");
        return false;
    }

    cJSON *root = cJSON_Parse(body);
    free(body);
    if (root == NULL) {
        ESP_LOGE(TAG, "天气 JSON 解析失败");
        return false;
    }

    ss_weather_t tmp;
    weather_clear(&tmp);

    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(root, "current");
    if (cJSON_IsObject(cur)) {
        const cJSON *w = cJSON_GetObjectItemCaseSensitive(cur, "weather");
        tmp.code = json_int(w, -1);
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(cur, "temperature");
        if (cJSON_IsObject(t)) {
            json_string(cJSON_GetObjectItemCaseSensitive(t, "value"),
                        tmp.temp, sizeof(tmp.temp));
        }
    }
    copy_utf8(tmp.text, sizeof(tmp.text), weather_code_text(tmp.code));

    const cJSON *daily = cJSON_GetObjectItemCaseSensitive(root, "forecastDaily");
    const cJSON *daily_temp = cJSON_IsObject(daily)
        ? cJSON_GetObjectItemCaseSensitive(daily, "temperature") : NULL;
    const cJSON *daily_values = cJSON_IsObject(daily_temp)
        ? cJSON_GetObjectItemCaseSensitive(daily_temp, "value") : NULL;
    if (cJSON_IsArray(daily_values)) {
        const cJSON *first = cJSON_GetArrayItem(daily_values, 0);
        if (cJSON_IsObject(first)) {
            json_string(cJSON_GetObjectItemCaseSensitive(first, "from"),
                        tmp.high, sizeof(tmp.high));
            json_string(cJSON_GetObjectItemCaseSensitive(first, "to"),
                        tmp.low, sizeof(tmp.low));
            tmp.has_high_low = tmp.high[0] != '\0' && tmp.low[0] != '\0';
        }
    }

    const cJSON *hourly = cJSON_GetObjectItemCaseSensitive(root, "forecastHourly");
    const cJSON *hourly_weather = cJSON_IsObject(hourly)
        ? cJSON_GetObjectItemCaseSensitive(hourly, "weather") : NULL;
    if (cJSON_IsObject(hourly_weather)) {
        const cJSON *pub = cJSON_GetObjectItemCaseSensitive(hourly_weather, "pubTime");
        const cJSON *values = cJSON_GetObjectItemCaseSensitive(hourly_weather, "value");
        time_t pub_time = 0;
        if (cJSON_IsString(pub) && parse_iso_time(pub->valuestring, &pub_time) &&
            cJSON_IsArray(values)) {
            int count = cJSON_GetArraySize(values);
            if (count > 9) {
                count = 9;
            }
            bool raining_now = is_rain_code(tmp.code);
            for (int i = 0; i < count; ++i) {
                int code = json_int(cJSON_GetArrayItem(values, i), -1);
                bool hour_rain = is_rain_code(code);
                if (raining_now) {
                    /* 正在下雨：找未来第一个非雨小时 → Nh后雨停 */
                    if (hour_rain) {
                        continue;
                    }
                    time_t moment = pub_time + (time_t)i * 3600;
                    if (moment <= now) {
                        continue;
                    }
                    long diff = (long)(moment - now);
                    int hours = (int)((diff + 1800) / 3600);
                    if (hours < 1) {
                        hours = 1;
                    }
                    tmp.rain_stop_in_hours = hours;
                    break;
                }
                /* 没在下雨：找未来第一个降雨小时 → Nh后<雨型>（如 2h后小雨） */
                if (!hour_rain) {
                    continue;
                }
                time_t moment = pub_time + (time_t)i * 3600;
                if (moment <= now) {
                    continue;
                }
                long diff = (long)(moment - now);
                int hours = (int)((diff + 1800) / 3600);
                if (hours < 1) {
                    hours = 1;
                }
                tmp.rain_in_hours = hours;
                copy_utf8(tmp.rain_text, sizeof(tmp.rain_text), weather_code_text(code));
                break;
            }
        }
    }

    /* Keep a small projection of the existing response. Missing readings
     * are distinct from 0 degrees / clear skies. */
    const cJSON *temps = cJSON_GetObjectItemCaseSensitive(hourly, "temperature");
    const cJSON *tv = cJSON_GetObjectItemCaseSensitive(temps, "value");
    const cJSON *wv = cJSON_GetObjectItemCaseSensitive(hourly_weather, "value");
    const cJSON *dw = cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(daily, "weather"), "value");
    time_t next = now - now % 3600 + 3600;
    tmp.first_hour = next;
    for (int h = 0; h < SS_CACHED_HOURS; ++h) {
        time_t slot = next + h * 3600;
        tmp.hours[h].code = hourly_value(hourly_weather, wv, slot, -1);
        tmp.hours[h].temp = hourly_value(temps, tv, slot, -999);
    }
    for (int i = 0; i < 3; ++i) {
        const cJSON *t = cJSON_GetArrayItem(daily_values, i+1);
        const cJSON *w = cJSON_GetArrayItem(dw, i+1);
        tmp.days[i].code = json_int(cJSON_IsObject(w) ?
            cJSON_GetObjectItemCaseSensitive(w, "from") : w, -1);
        tmp.days[i].high = json_int(cJSON_GetObjectItemCaseSensitive(t, "from"), -999);
        tmp.days[i].low = json_int(cJSON_GetObjectItemCaseSensitive(t, "to"), -999);
    }

    const cJSON *alerts = cJSON_GetObjectItemCaseSensitive(root, "alerts");
    if (cJSON_IsArray(alerts)) {
        /* 小米接口会把同一条预警重复推送（例如 10:00 和 10:05 各一条，
         * 种类/标题/等级都相同）：按（种类, 等级）去重，alert_count 也按去重后计数。
         * 多条预警按等级从高到低排序（红>橙>黄>蓝，未知垫底、同级保持接口顺序），
         * 最多展示 SS_MAX_ALERTS 条，画面每行一条。 */
        int total = cJSON_GetArraySize(alerts);
        int unique_total = 0;
        for (int a = 0; a < total; ++a) {
            const cJSON *item = cJSON_GetArrayItem(alerts, a);
            if (!cJSON_IsObject(item)) {
                continue;
            }
            char text[SS_ALERT_TEXT_LEN];
            uint8_t lv = 0;
            alert_item_of(item, text, sizeof(text), &lv);
            bool dup = false;
            for (int b = 0; b < a && !dup; ++b) {
                const cJSON *other = cJSON_GetArrayItem(alerts, b);
                if (!cJSON_IsObject(other)) {
                    continue;
                }
                char otext[SS_ALERT_TEXT_LEN];
                uint8_t olv = 0;
                alert_item_of(other, otext, sizeof(otext), &olv);
                if (olv == lv && strcmp(otext, text) == 0) {
                    dup = true;
                }
            }
            if (!dup) {
                unique_total++;
            }
        }
        int stored = 0;
        for (int want_rank = 4; want_rank >= 0 && stored < SS_MAX_ALERTS; --want_rank) {
            for (int a = 0; a < total && stored < SS_MAX_ALERTS; ++a) {
                const cJSON *item = cJSON_GetArrayItem(alerts, a);
                if (!cJSON_IsObject(item)) {
                    continue;
                }
                char text[SS_ALERT_TEXT_LEN];
                uint8_t lv = 0;
                alert_item_of(item, text, sizeof(text), &lv);
                if ((int)lv != want_rank) {
                    continue;
                }
                bool dup = false;
                for (int j = 0; j < stored; ++j) {
                    if (tmp.alert_levels[j] == lv && strcmp(tmp.alerts[j], text) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (dup) {
                    continue;
                }
                snprintf(tmp.alerts[stored], sizeof(tmp.alerts[stored]), "%s", text);
                tmp.alert_levels[stored] = lv;
                stored++;
            }
        }
        tmp.alert_count = (uint8_t)(unique_total > 255 ? 255 : unique_total);
    }

    cJSON_Delete(root);

    tmp.valid = true;
    tmp.updated = now;
    *out = tmp;
    ESP_LOGI(TAG, "天气已更新: %s %s℃ 雨%d小时后 预警:%u(%s%s)",
             tmp.text, tmp.temp, tmp.rain_in_hours, (unsigned)tmp.alert_count,
             tmp.alerts[0], tmp.alert_count > 1 ? " …" : "");
    return true;
}
