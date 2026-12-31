#include "status.h"

#include <string.h>

#include "freertos/FreeRTOS.h"

static portMUX_TYPE s_status_lock = portMUX_INITIALIZER_UNLOCKED;
static ss_status_t s_status;

void status_set_wifi(bool up)
{
    portENTER_CRITICAL(&s_status_lock);
    s_status.wifi_up = up;
    portEXIT_CRITICAL(&s_status_lock);
}

void status_set_time_synced(time_t now)
{
    portENTER_CRITICAL(&s_status_lock);
    s_status.time_synced = true;
    s_status.time_synced_at = now;
    portEXIT_CRITICAL(&s_status_lock);
}

void status_set_weather(bool ok, time_t now)
{
    portENTER_CRITICAL(&s_status_lock);
    s_status.weather_try_at = now;
    s_status.weather_ok = ok;
    if (ok) {
        s_status.weather_ok_at = now;
    }
    portEXIT_CRITICAL(&s_status_lock);
}

void status_set_balance(bool has_data, bool ok, time_t now)
{
    portENTER_CRITICAL(&s_status_lock);
    s_status.balance_has_data = has_data;
    s_status.balance_try_at = now;
    s_status.balance_ok = ok;
    if (ok) {
        s_status.balance_ok_at = now;
        s_status.balance_error = SS_BALANCE_ERR_NONE;
        s_status.balance_token_bad = false;
        s_status.balance_sid_bad = false;
        s_status.balance_tgc_bad = false;
    }
    portEXIT_CRITICAL(&s_status_lock);
}

void status_set_balance_error(uint8_t err, bool token_bad, bool sid_bad, bool tgc_bad)
{
    portENTER_CRITICAL(&s_status_lock);
    s_status.balance_error = err;
    s_status.balance_token_bad = token_bad;
    s_status.balance_sid_bad = sid_bad;
    s_status.balance_tgc_bad = tgc_bad;
    portEXIT_CRITICAL(&s_status_lock);
}

void status_set_flush(bool ok, time_t now, uint32_t hash)
{
    portENTER_CRITICAL(&s_status_lock);
    s_status.flush_ok = ok;
    if (ok) {
        s_status.flush_at = now;
        s_status.flush_count++;
        s_status.content_hash = hash;
    }
    portEXIT_CRITICAL(&s_status_lock);
}

void status_set_standby(bool active, bool present)
{
    portENTER_CRITICAL(&s_status_lock);
    s_status.standby_active = active;
    s_status.standby_present = present;
    portEXIT_CRITICAL(&s_status_lock);
}

void status_snapshot(ss_status_t *out)
{
    if (out == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_status_lock);
    *out = s_status;
    portEXIT_CRITICAL(&s_status_lock);
}
