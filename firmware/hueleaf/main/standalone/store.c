#include "store.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "ss_config.h"

#define NVS_NS "statescreen"
#define KEY_BAL "balance"
#define KEY_WEA "weather"
#define KEY_SCHEDULE "schedule"
#define KEY_SB_IDLE "sb_idle_min"
#define KEY_SB_WAKE "sb_wake_min"
#define KEY_REMIND "remind_min"

#define MAX_SCHEDULE_BYTES (24 * 1024)

static const char *TAG = "store";

typedef struct {
    uint8_t version;
    uint8_t has_electricity;
    uint8_t has_meal;
    uint8_t flags;          /* bit0 = has_spend, bit1 = has_last */
    double electricity;
    double meal;
    double today_spent;
    double last_amount;
    int64_t updated;
    char last_time[8];
    char last_date[8];
    char spend_date[8];
} balance_blob_t;

typedef struct {
    uint8_t version;
    uint8_t valid;
    uint8_t has_high_low;
    uint8_t alert_count;   /* 生效预警总条数 */
    int16_t code;
    int16_t rain_in_hours;
    int16_t rain_stop_in_hours;
    int64_t updated;
    char text[24];
    char temp[8];
    char high[8];
    char low[8];
    char rain_text[32];
    char alerts[SS_MAX_ALERTS][SS_ALERT_TEXT_LEN]; /* 预警种类，按等级从高到低 */
    uint8_t alert_levels[SS_MAX_ALERTS];          /* 0 未知，1 蓝，2 黄，3 橙，4 红 */
} weather_blob_t;


bool store_save_balance(const ss_balance_t *balance)
{
    if (balance == NULL) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    balance_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    blob.version = 3;
    blob.has_electricity = balance->has_electricity ? 1 : 0;
    blob.has_meal = balance->has_meal ? 1 : 0;
    blob.flags = (balance->has_spend ? 1 : 0) | (balance->has_last ? 2 : 0);
    blob.electricity = balance->electricity;
    blob.meal = balance->meal;
    blob.today_spent = balance->today_spent;
    blob.last_amount = balance->last_amount;
    blob.updated = (int64_t)balance->updated;
    memcpy(blob.last_time, balance->last_time, sizeof(blob.last_time));
    memcpy(blob.last_date, balance->last_date, sizeof(blob.last_date));
    memcpy(blob.spend_date, balance->spend_date, sizeof(blob.spend_date));

    esp_err_t err = nvs_set_blob(h, KEY_BAL, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err == ESP_OK;
}

bool store_load_balance(ss_balance_t *balance)
{
    if (balance == NULL) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    balance_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    size_t len = sizeof(blob);
    esp_err_t err = nvs_get_blob(h, KEY_BAL, &blob, &len);
    nvs_close(h);
    /* v3 才有 spend_date；更早版本的缓存直接忽略（下次抓取即可恢复） */
    if (err != ESP_OK || len != sizeof(blob) || blob.version != 3) {
        return false;
    }
    balance->has_electricity = blob.has_electricity != 0;
    balance->electricity = blob.electricity;
    balance->has_meal = blob.has_meal != 0;
    balance->meal = blob.meal;
    balance->has_spend = (blob.flags & 1) != 0;
    balance->has_last = (blob.flags & 2) != 0;
    balance->today_spent = blob.today_spent;
    balance->last_amount = blob.last_amount;
    balance->updated = (time_t)blob.updated;
    memcpy(balance->last_time, blob.last_time, sizeof(balance->last_time));
    memcpy(balance->last_date, blob.last_date, sizeof(balance->last_date));
    memcpy(balance->spend_date, blob.spend_date, sizeof(balance->spend_date));
    balance->last_time[sizeof(balance->last_time) - 1] = '\0';
    balance->last_date[sizeof(balance->last_date) - 1] = '\0';
    balance->spend_date[sizeof(balance->spend_date) - 1] = '\0';
    return true;
}

bool store_get_standby_cfg(int *idle_min, int *wake_min)
{
    if (idle_min == NULL || wake_min == NULL) {
        return false;
    }
    *idle_min = SS_STANDBY_IDLE_MIN;
    *wake_min = SS_STANDBY_WAKE_MIN;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    uint16_t v = 0;
    if (nvs_get_u16(h, KEY_SB_IDLE, &v) == ESP_OK) {
        *idle_min = (int)v;
    }
    if (nvs_get_u16(h, KEY_SB_WAKE, &v) == ESP_OK) {
        *wake_min = (int)v;
    }
    nvs_close(h);
    return true;
}

bool store_set_standby_cfg(int idle_min, int wake_min)
{
    if (idle_min < 0 || idle_min > 1440 || wake_min < 1 || wake_min > 1440) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_set_u16(h, KEY_SB_IDLE, (uint16_t)idle_min);
    if (err == ESP_OK) {
        err = nvs_set_u16(h, KEY_SB_WAKE, (uint16_t)wake_min);
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "待机设置已保存: idle=%d 分钟, wake=%d 分钟", idle_min, wake_min);
    }
    return err == ESP_OK;
}

bool store_get_reminder_min(int *minutes)
{
    if (minutes == NULL) {
        return false;
    }
    *minutes = SS_REMINDER_MIN;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    uint16_t v = 0;
    if (nvs_get_u16(h, KEY_REMIND, &v) == ESP_OK && v <= 180) {
        *minutes = (int)v;
    }
    nvs_close(h);
    return true;
}

bool store_set_reminder_min(int minutes)
{
    if (minutes < 0 || minutes > 180) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_set_u16(h, KEY_REMIND, (uint16_t)minutes);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "上课提醒已保存: %d 分钟", minutes);
    }
    return err == ESP_OK;
}


bool store_save_weather(const ss_weather_t *weather)
{
    if (weather == NULL || !weather->valid) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    weather_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    blob.version = 5;
    blob.valid = 1;
    blob.has_high_low = weather->has_high_low ? 1 : 0;
    blob.code = (int16_t)weather->code;
    blob.rain_in_hours = (int16_t)weather->rain_in_hours;
    blob.rain_stop_in_hours = (int16_t)weather->rain_stop_in_hours;
    blob.updated = (int64_t)weather->updated;
    memcpy(blob.text, weather->text, sizeof(blob.text));
    memcpy(blob.temp, weather->temp, sizeof(blob.temp));
    memcpy(blob.high, weather->high, sizeof(blob.high));
    memcpy(blob.low, weather->low, sizeof(blob.low));
    memcpy(blob.rain_text, weather->rain_text, sizeof(blob.rain_text));
    memcpy(blob.alerts, weather->alerts, sizeof(blob.alerts));
    memcpy(blob.alert_levels, weather->alert_levels, sizeof(blob.alert_levels));
    blob.alert_count = weather->alert_count;

    esp_err_t err = nvs_set_blob(h, KEY_WEA, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err == ESP_OK;
}

bool store_load_weather(ss_weather_t *weather)
{
    if (weather == NULL) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    weather_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    size_t len = sizeof(blob);
    esp_err_t err = nvs_get_blob(h, KEY_WEA, &blob, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(blob) || blob.version != 5 || blob.valid == 0) {
        return false;
    }
    memset(weather, 0, sizeof(*weather));
    weather->valid = true;
    weather->code = blob.code;
    weather->has_high_low = blob.has_high_low != 0;
    weather->rain_in_hours = blob.rain_in_hours;
    weather->rain_stop_in_hours = blob.rain_stop_in_hours;
    weather->updated = (time_t)blob.updated;
    memcpy(weather->text, blob.text, sizeof(weather->text));
    memcpy(weather->temp, blob.temp, sizeof(weather->temp));
    memcpy(weather->high, blob.high, sizeof(weather->high));
    memcpy(weather->low, blob.low, sizeof(weather->low));
    memcpy(weather->rain_text, blob.rain_text, sizeof(weather->rain_text));
    memcpy(weather->alerts, blob.alerts, sizeof(weather->alerts));
    memcpy(weather->alert_levels, blob.alert_levels, sizeof(weather->alert_levels));
    weather->alert_count = blob.alert_count;
    weather->text[sizeof(weather->text) - 1] = '\0';
    weather->temp[sizeof(weather->temp) - 1] = '\0';
    weather->high[sizeof(weather->high) - 1] = '\0';
    weather->low[sizeof(weather->low) - 1] = '\0';
    weather->rain_text[sizeof(weather->rain_text) - 1] = '\0';
    for (int i = 0; i < SS_MAX_ALERTS; ++i) {
        weather->alerts[i][sizeof(weather->alerts[i]) - 1] = '\0';
    }
    return true;
}

bool store_load_schedule_json(char **out, size_t *len)
{
    if (out == NULL || len == NULL) {
        return false;
    }
    *out = NULL;
    *len = 0;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t need = 0;
    esp_err_t err = nvs_get_blob(h, KEY_SCHEDULE, NULL, &need);
    if (err != ESP_OK || need == 0 || need > MAX_SCHEDULE_BYTES) {
        nvs_close(h);
        return false;
    }
    char *buf = (char *)malloc(need + 1);
    if (buf == NULL) {
        nvs_close(h);
        return false;
    }
    err = nvs_get_blob(h, KEY_SCHEDULE, buf, &need);
    nvs_close(h);
    if (err != ESP_OK) {
        free(buf);
        return false;
    }
    buf[need] = '\0';
    *out = buf;
    *len = need;
    return true;
}

bool store_save_schedule_json(const char *json, size_t len)
{
    if (json == NULL || len == 0 || len > MAX_SCHEDULE_BYTES) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "无法打开 NVS");
        return false;
    }
    esp_err_t err = nvs_set_blob(h, KEY_SCHEDULE, json, len);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "保存课表失败: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

bool store_clear_schedule_json(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_erase_key(h, KEY_SCHEDULE);
    if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err == ESP_OK;
}

/* Nine slots: today, seven complete dates and their opening baseline.
 * Keep this separate from the existing balance and weather cache formats. */
typedef struct {
    int day, closing, meal;
    int topped_up;
} daily_t;
static daily_t ledger[9];
static bool loaded;

static void history_load(void)
{
    if (loaded) return;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    size_t len = sizeof(ledger);
    if (nvs_get_blob(h, "life_v1", ledger, &len) != ESP_OK || len != sizeof(ledger))
        memset(ledger, 0, sizeof(ledger));
    nvs_close(h);
    loaded = true;
}

void history_record(time_t now, const ss_balance_t *b, bool electricity, bool bill)
{
    struct tm tm;
    if (!localtime_r(&now, &tm) || tm.tm_year < 120) return;
    int day = schedule_days_from_civil(tm.tm_year+1900, tm.tm_mon+1, tm.tm_mday);
    history_load();
    if (!loaded) return;
    daily_t *cur = &ledger[day%9], *prev = &ledger[(day-1)%9];
    daily_t saved = *cur;
    if (cur->day > day) return;
    if (cur->day != day) *cur = (daily_t){day,-1,-1,0};
    if (electricity && b->has_electricity && b->electricity >= 0 && b->electricity < 1000000) {
        int v = (int)(b->electricity*100+0.5);
        int last = cur->closing;
        if (last < 0 && prev->day == day-1) last = prev->closing;
        if (last >= 0 && v > last) cur->topped_up = 1;
        cur->closing = v;
    }
    char md[8];
    strftime(md,sizeof(md),"%m/%d",&tm);
    if (bill && b->has_spend && !strcmp(b->spend_date,md) &&
        b->today_spent >= 0 && b->today_spent < 1000000)
        cur->meal = (int)(b->today_spent*100+0.5);
    if (!memcmp(cur,&saved,sizeof(saved))) return;
    nvs_handle_t h;
    if (nvs_open(NVS_NS,NVS_READWRITE,&h) != ESP_OK) {
        *cur = saved;
        return;
    }
    if (nvs_set_blob(h,"life_v1",ledger,sizeof(ledger)) != ESP_OK || nvs_commit(h) != ESP_OK) {
        ESP_LOGW(TAG,"history write failed");
        *cur = saved;
    }
    nvs_close(h);
}

void history_read(int today, int cents[2][7])
{
    history_load();
    for (int i=0; i<7; ++i) {
        int day = today-7+i;
        const daily_t *cur = &ledger[day%9], *prev = &ledger[(day-1)%9];
        cents[0][i] = cents[1][i] = -1;
        if (cur->day != day) continue;
        cents[1][i] = cur->meal;
        if (prev->day == day-1 && !cur->topped_up &&
            cur->closing >= 0 && prev->closing >= cur->closing)
            cents[0][i] = prev->closing-cur->closing;
    }
}
