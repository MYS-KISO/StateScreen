#include "data.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "status.h"
#include "store.h"

static const char *TAG = "data";

static portMUX_TYPE s_data_lock = portMUX_INITIALIZER_UNLOCKED;
static ss_balance_t s_pending;
static bool s_has_pending;

void data_publish_balance(const ss_balance_t *balance)
{
    if (balance == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_data_lock);
    s_pending = *balance;
    s_has_pending = true;
    portEXIT_CRITICAL(&s_data_lock);
    status_set_balance(true, true, time(NULL));
}

static void set_err(char *err, size_t cap, const char *msg)
{
    if (err != NULL && cap > 0) {
        snprintf(err, cap, "%s", msg);
    }
}

static void copy_field(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    snprintf(dst, cap, "%s", src);
}

/* "YYYY-MM-DDTHH:MM:SS" 或 "YYYY-MM-DD HH:MM:SS"，按本地时区解析 */
static bool parse_local_time(const char *s, time_t *out)
{
    if (s == NULL || out == NULL) {
        return false;
    }
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
    char sep = 0;
    if (sscanf(s, "%4d-%2d-%2d%c%2d:%2d:%2d", &y, &mo, &d, &sep, &h, &mi, &sec) != 7 ||
        (sep != 'T' && sep != ' ')) {
        return false;
    }
    if (y < 2020 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 ||
        h < 0 || h > 23 || mi < 0 || mi > 59 || sec < 0 || sec > 60) {
        return false;
    }
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = sec < 60 ? sec : 59;
    tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    if (t <= 1700000000) {
        return false;
    }
    *out = t;
    return true;
}

static void iso_time(time_t t, char *buf, size_t cap)
{
    struct tm tm;
    if (buf == NULL || cap == 0) {
        return;
    }
    buf[0] = '\0';
    if (t > 0 && localtime_r(&t, &tm) != NULL) {
        strftime(buf, cap, "%Y-%m-%dT%H:%M:%S", &tm);
    }
}

bool data_apply_balance_json(const char *json, char *err, size_t err_cap)
{
    if (json == NULL || err == NULL || err_cap == 0) {
        return false;
    }
    err[0] = '\0';

    cJSON *root = cJSON_ParseWithOpts(json, NULL, true);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        set_err(err, err_cap, "invalid json");
        return false;
    }

#define DATA_FAIL(msg)          \
    do {                        \
        cJSON_Delete(root);     \
        set_err(err, err_cap, msg); \
        return false;           \
    } while (0)

    ss_balance_t bal;
    memset(&bal, 0, sizeof(bal));
    /* 未提供的字段保留设备上次的数据 */
    (void)store_load_balance(&bal);

    time_t now = time(NULL);
    time_t latest = bal.updated;
    bool touched = false;

    const cJSON *elec = cJSON_GetObjectItemCaseSensitive(root, "electricity");
    if (elec != NULL && !cJSON_IsNull(elec)) {
        if (!cJSON_IsObject(elec)) {
            DATA_FAIL("electricity must be object");
        }
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(elec, "balance");
        if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble)) {
            DATA_FAIL("electricity.balance must be number");
        }
        time_t at = now;
        const cJSON *up = cJSON_GetObjectItemCaseSensitive(elec, "updated");
        if (up != NULL && !cJSON_IsNull(up)) {
            if (!cJSON_IsString(up) || !parse_local_time(up->valuestring, &at)) {
                DATA_FAIL("electricity.updated invalid");
            }
        }
        bal.electricity_at = at;
        bal.has_electricity = true;
        bal.electricity = value->valuedouble;
        if (at > latest) {
            latest = at;
        }
        touched = true;
    }

    const cJSON *meal = cJSON_GetObjectItemCaseSensitive(root, "meal_card");
    if (meal != NULL && !cJSON_IsNull(meal)) {
        if (!cJSON_IsObject(meal)) {
            DATA_FAIL("meal_card must be object");
        }
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(meal, "balance");
        if (!cJSON_IsNumber(value) || !isfinite(value->valuedouble)) {
            DATA_FAIL("meal_card.balance must be number");
        }
        time_t at = now;
        const cJSON *up = cJSON_GetObjectItemCaseSensitive(meal, "updated");
        if (up != NULL && !cJSON_IsNull(up)) {
            if (!cJSON_IsString(up) || !parse_local_time(up->valuestring, &at)) {
                DATA_FAIL("meal_card.updated invalid");
            }
        }
        bal.has_meal = true;
        bal.meal = value->valuedouble;
        if (at > latest) {
            latest = at;
        }
        touched = true;

        const cJSON *spent = cJSON_GetObjectItemCaseSensitive(meal, "today_spent");
        if (spent != NULL && !cJSON_IsNull(spent)) {
            if (!cJSON_IsNumber(spent) || !isfinite(spent->valuedouble)) {
                DATA_FAIL("meal_card.today_spent must be number");
            }
            bal.spent_at = at;
            bal.spend_date[0] = 0;
            bal.has_spend = true;
            bal.today_spent = spent->valuedouble;
            const cJSON *date = cJSON_GetObjectItemCaseSensitive(meal, "today_date");
            if (date != NULL && !cJSON_IsNull(date)) {
                if (!cJSON_IsString(date)) {
                    DATA_FAIL("meal_card.today_date must be string");
                }
                copy_field(bal.spend_date, sizeof(bal.spend_date), date->valuestring);
            }
            if (bal.spend_date[0] == '\0') {
                struct tm tm;
                if (localtime_r(&at, &tm) != NULL) {
                    snprintf(bal.spend_date, sizeof(bal.spend_date), "%02u/%02u",
                             (unsigned)(tm.tm_mon + 1) % 100u,
                             (unsigned)tm.tm_mday % 100u);
                }
            }
        }

        const cJSON *last_amount = cJSON_GetObjectItemCaseSensitive(meal, "last_amount");
        if (last_amount != NULL && !cJSON_IsNull(last_amount)) {
            if (!cJSON_IsNumber(last_amount) || !isfinite(last_amount->valuedouble)) {
                DATA_FAIL("meal_card.last_amount must be number");
            }
            bal.has_last = true;
            bal.last_amount = last_amount->valuedouble;
            const cJSON *last_time = cJSON_GetObjectItemCaseSensitive(meal, "last_time");
            if (last_time != NULL && !cJSON_IsNull(last_time)) {
                if (!cJSON_IsString(last_time)) {
                    DATA_FAIL("meal_card.last_time must be string");
                }
                copy_field(bal.last_time, sizeof(bal.last_time), last_time->valuestring);
            }
            const cJSON *last_date = cJSON_GetObjectItemCaseSensitive(meal, "last_date");
            if (last_date != NULL && !cJSON_IsNull(last_date)) {
                if (!cJSON_IsString(last_date)) {
                    DATA_FAIL("meal_card.last_date must be string");
                }
                copy_field(bal.last_date, sizeof(bal.last_date), last_date->valuestring);
            }
        }
    }
#undef DATA_FAIL

    if (!touched) {
        cJSON_Delete(root);
        set_err(err, err_cap, "need electricity or meal_card");
        return false;
    }
    cJSON_Delete(root);

    bal.updated = latest > 0 ? latest : now;
    if (!store_save_balance(&bal)) {
        set_err(err, err_cap, "nvs save failed");
        return false;
    }

    data_publish_balance(&bal);
    ESP_LOGI(TAG, "余额数据已更新（电费:%d 饭卡:%d）",
             bal.has_electricity ? 1 : 0, bal.has_meal ? 1 : 0);
    return true;
}

bool data_take_balance(ss_balance_t *out)
{
    if (out == NULL) {
        return false;
    }
    bool has = false;
    portENTER_CRITICAL(&s_data_lock);
    if (s_has_pending) {
        *out = s_pending;
        s_has_pending = false;
        has = true;
    }
    portEXIT_CRITICAL(&s_data_lock);
    return has;
}

char *data_balance_to_json(const ss_balance_t *balance, bool has_data)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddBoolToObject(root, "has_data", (has_data && balance != NULL));

    if (has_data && balance != NULL) {
        char ts[24];
        if (balance->has_electricity) {
            cJSON *elec = cJSON_AddObjectToObject(root, "electricity");
            if (elec != NULL) {
                cJSON_AddNumberToObject(elec, "balance", balance->electricity);
                iso_time(balance->updated, ts, sizeof(ts));
                cJSON_AddStringToObject(elec, "updated", ts);
            }
        }
        if (balance->has_meal) {
            cJSON *meal = cJSON_AddObjectToObject(root, "meal_card");
            if (meal != NULL) {
                cJSON_AddNumberToObject(meal, "balance", balance->meal);
                iso_time(balance->updated, ts, sizeof(ts));
                cJSON_AddStringToObject(meal, "updated", ts);
                if (balance->has_spend) {
                    cJSON_AddNumberToObject(meal, "today_spent", balance->today_spent);
                }
                if (balance->spend_date[0]) {
                    cJSON_AddStringToObject(meal, "today_date", balance->spend_date);
                }
                if (balance->has_last) {
                    cJSON_AddNumberToObject(meal, "last_amount", balance->last_amount);
                    if (balance->last_time[0]) {
                        cJSON_AddStringToObject(meal, "last_time", balance->last_time);
                    }
                    if (balance->last_date[0]) {
                        cJSON_AddStringToObject(meal, "last_date", balance->last_date);
                    }
                }
            }
        }
    }

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}
