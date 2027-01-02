/* Modified for StateScreen from osptek/devkit-hueleaf_base examples/3.7einkDvb (Apache-2.0). See NOTICE. */
// StateScreen 独立版固件（HueLeaf Base，ESP32-C5）
//
// 不依赖电脑：
//   - 课表：嵌入在固件里的 schedule_default.json
//   - 天气：ESP32 自己 HTTPS 请求小米天气接口
//   - 画面：设备端用点阵字库（font.bin）逐列渲染 480×720 六色帧，流式刷屏
//   - 时间：WiFi 连上后用 SNTP 校时，时区 UTC+8
//
// 循环：
//   WiFi 可用时：天气 / 余额各自独立抓取（成功 SS_FETCH_INTERVAL_S 后再抓，
//   失败 SS_FETCH_RETRY_S 后重试），首轮抓完再画
//   WiFi 不可用时：只要 RTC 有时间就继续渲染（课表 + 缓存天气/余额）
//   每 SS_STATE_POLL_MS 重新计算画面内容指纹，有变化才全刷（六色屏一次 20~30 秒）

#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "axp2101.h"
#include "board.h"
#include "data.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "font.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "pcf8563.h"
#include "schedule.h"
#include "scene.h"
#include "standby.h"
#include "screen_driver.h"
#include "screen_rotation.h"
#include "ss_config.h"
#include "status.h"
#include "store.h"
#include "weather.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "statescreen";

static bool s_sntp_started;
static bool s_sntp_synced;
static time_t s_last_sntp_wait;
static ss_schedule_t s_schedule;
static ss_weather_t s_weather;
static ss_balance_t s_balance;


/* 抓取失败后的重试间隔：60 秒起步，连续失败逐步拉长到 30 分钟，
 * 避免网络空窗或凭据失效期间每 60 秒反复请求。 */
static int fetch_retry_delay_s(int fails)
{
    if (fails <= 1) {
        return SS_FETCH_RETRY_S;
    }
    if (fails == 2) {
        return 5 * 60;
    }
    if (fails == 3) {
        return 15 * 60;
    }
    return 30 * 60;
}

/* RTC 存本地时间（UTC+8），转成 UTC epoch 供系统使用 */
static time_t rtc_local_to_epoch(const pcf8563_time_t *t)
{
    int days = schedule_days_from_civil(t->year, t->month, t->day);
    return (time_t)days * 86400 + (time_t)t->hour * 3600 +
           (time_t)t->minute * 60 + t->second - 8 * 3600;
}

/* 开机先从 RTC 恢复时间（RTC 无效时 pcf8563_init 会写入编译时间） */
static void restore_time_from_rtc(void)
{
    if (pcf8563_init() != ESP_OK) {
        ESP_LOGW(TAG, "RTC 初始化失败");
        return;
    }
    pcf8563_time_t rt;
    if (pcf8563_get_time(&rt) != ESP_OK) {
        return;
    }
    time_t epoch = rtc_local_to_epoch(&rt);
    if (epoch > 1700000000) {
        struct timeval tv = {.tv_sec = epoch, .tv_usec = 0};
        settimeofday(&tv, NULL);
        ESP_LOGI(TAG, "已从 RTC 恢复时间");
    }
}

/* SNTP 同步成功后把本地时间写回 RTC */
static void save_time_to_rtc(void)
{
    time_t now = time(NULL);
    struct tm tm;
    if (now <= 1700000000 || localtime_r(&now, &tm) == NULL) {
        return;
    }
    pcf8563_time_t t;
    memset(&t, 0, sizeof(t));
    t.year = (uint16_t)(tm.tm_year + 1900);
    t.month = (uint8_t)(tm.tm_mon + 1);
    t.day = (uint8_t)tm.tm_mday;
    t.weekday = (uint8_t)tm.tm_wday;
    t.hour = (uint8_t)tm.tm_hour;
    t.minute = (uint8_t)tm.tm_min;
    t.second = (uint8_t)tm.tm_sec;
    (void)pcf8563_set_time(&t);
}

/*
 * 尝试 SNTP 校时并写回 RTC。
 * - 断网时不动网络：只要 RTC 有有效时间就返回 true（离线也能渲染课表和缓存）
 * - 有 RTC 时间时最多等 2 秒、60 秒内不重复等待；没有有效时间时每次等 10 秒
 */
static bool ensure_time(bool online)
{
    if (!online) {
        return time(NULL) > 1700000000;
    }
    if (!s_sntp_started) {
        esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
        if (esp_netif_sntp_init(&cfg) != ESP_OK) {
            ESP_LOGW(TAG, "SNTP 初始化失败");
            return time(NULL) > 1700000000;
        }
        s_sntp_started = true;
    }
    if (!s_sntp_synced) {
        time_t now = time(NULL);
        bool have_time = now > 1700000000;
        bool should_wait = !have_time || s_last_sntp_wait == 0 ||
                           now - s_last_sntp_wait >= 60;
        if (should_wait) {
            s_last_sntp_wait = now;
            TickType_t wait = pdMS_TO_TICKS(have_time ? 2000 : 10000);
            if (esp_netif_sntp_sync_wait(wait) == ESP_OK && time(NULL) > 1700000000) {
                save_time_to_rtc();
                s_sntp_synced = true;
                status_set_time_synced(time(NULL));
                ESP_LOGI(TAG, "SNTP 校时成功并写回 RTC");
            }
        }
    }
    return time(NULL) > 1700000000;
}

static SemaphoreHandle_t page_request;
static void request_page(void)
{
    xSemaphoreGive(page_request);
}

static void state_task(void *arg)
{
    (void)arg;

    setenv("TZ", "CST-8", 1);
    tzset();
    restore_time_from_rtc();
    status_set_wifi(wifi_mgr_is_sta_up());

    if (!font_init()) {
        ESP_LOGE(TAG, "字库初始化失败");
    }
    if (schedule_load(&s_schedule) != ESP_OK) {
        ESP_LOGE(TAG, "课表加载失败，将显示空课表");
    }
    weather_clear(&s_weather);
    if (store_load_weather(&s_weather)) {
        ESP_LOGI(TAG, "已加载天气缓存: %s %s℃", s_weather.text, s_weather.temp);
    }
    memset(&s_balance, 0, sizeof(s_balance));
    if (store_load_balance(&s_balance)) {
        ESP_LOGI(TAG, "已加载余额缓存（电费:%d 饭卡:%d）",
                 s_balance.has_electricity ? 1 : 0, s_balance.has_meal ? 1 : 0);
        if (s_balance.updated > 0) {
            status_set_balance(true, true, s_balance.updated);
        }
    }

    uint32_t last_hash = 0;
    bool have_hash = false;
    time_t weather_next = 0;
    int weather_fails = 0;
    bool was_online = false;
    bool first_online_sync = false;
    bool standby_active = false;
    uint32_t standby_screen_version = 0;
    time_t standby_wake_until = 0;
    /* 深睡被定时唤醒时先进入“静默模式”：不刷屏，抓完数据直接回睡。
     * 只有电源键唤醒或到了白天才正常显示（公开版恒为 false）。 */
    bool quiet_flush = false;
    TickType_t preview_started = 0;
    bool preview = false, preview_visible = false, preview_life = false;
    bool previous_default_life = false, was_night = false;
    bool was_due = false, toggle = false;
    /* 电量快照：每 SS_FETCH_INTERVAL_S 更新一次，避免 1% 级变化频繁触发全刷 */
    int battery_display = -1;
    time_t battery_next = 0;

    while (1) {
        bool online = wifi_mgr_is_sta_up();
        status_set_wifi(online);

        /* 没有 WiFi 时只要 RTC 有时间也继续渲染：课表 + 缓存天气/余额照样能用 */
        if (!ensure_time(online)) {
            ESP_LOGW(TAG, "等待 SNTP 校时（RTC 无有效时间）...");
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        if (schedule_take_reload()) {
            if (schedule_load(&s_schedule) == ESP_OK) {
                ESP_LOGI(TAG, "课表已重新加载");
            }
        }

        time_t now = time(NULL);

        /* 外部接口（POST /api/balance）写入的新余额：取走并立即参与渲染 */
        ss_balance_t pushed;
        if (data_take_balance(&pushed)) {
            s_balance = pushed;
            if (pushed.electricity_at > 0)
                history_record(pushed.electricity_at, &pushed, true, false);
            if (pushed.spent_at > 0)
                history_record(pushed.spent_at, &pushed, false, true);
            ESP_LOGI(TAG, "已应用外部余额数据");
        }

        if (online) {
            if (!was_online) {
                /* 断线重连后清空退避，尽快抓一次 */
                weather_next = 0;
                weather_fails = 0;
            }
            was_online = true;

            /* 天气每 SS_FETCH_INTERVAL_S 刷新一次，失败按 60s/5min/15min/30min 退避。
             * 刚联网完成首轮抓取（first_online_sync）前先抓再画，避免先闪一帧旧数据。 */
            if (!first_online_sync || now >= weather_next) {
                ss_weather_t fresh = s_weather;
                bool ok = weather_fetch(&fresh, now);
                if (ok) {
                    s_weather = fresh;
                    store_save_weather(&s_weather);
                    weather_fails = 0;
                } else {
                    ESP_LOGW(TAG, "天气抓取失败，保留旧值");
                    weather_fails++;
                }
                weather_next = now + (ok ? SS_FETCH_INTERVAL_S
                                         : fetch_retry_delay_s(weather_fails));
                status_set_weather(ok, now);
            }


            first_online_sync = true;
        } else {
            was_online = false;
        }

        /* 抓取可能跨过上下课或夜间时段边界。 */
        now = time(NULL);
        bool powered = axp2101_vbus_present();
        bool powered_night = false;

        /* 网络 IP 与电池电量（显示在画面上） */
        char ip[16] = "";
        wifi_mgr_get_ip(ip, sizeof(ip));
        int battery_soc = -1;
        bool gauge_enabled = false;
        bool battery_present = false;
        if (axp2101_gauge_status(&gauge_enabled, &battery_present, &battery_soc) != ESP_OK) {
            battery_soc = -1;
        }

        /* 电池专用处理：电量每 5 秒都会动，直接进画面指纹会频繁触发 20~30 秒全刷。
         * 这里只做“电量快照”，每 SS_FETCH_INTERVAL_S（默认 15 分钟）才把当前电量
         * 更新到画面；快照变化才触发刷新。电源键唤醒时也会顺带更新一次快照。 */
        if (battery_next == 0 || now >= battery_next) {
            battery_display = battery_soc;
            battery_next = now + SS_FETCH_INTERVAL_S;
        }

        /* 待机设置（网页 /config 可改，存 NVS；改完下一轮生效） */
        int standby_idle_min = SS_STANDBY_IDLE_MIN;
        int standby_wake_min = SS_STANDBY_WAKE_MIN;
        (void)store_get_standby_cfg(&standby_idle_min, &standby_wake_min);
        int reminder_min = SS_REMINDER_MIN;
        (void)store_get_reminder_min(&reminder_min);

        /* 电源键短按：退出待机并在一段时间内保持主画面 */
        bool key_short = false;
        if (axp2101_take_pwron_short_press(&key_short) == ESP_OK && key_short) {
            ESP_LOGI(TAG, "电源键短按");
            if (standby_active) {
                standby_active = false;
                have_hash = false;
            }
            if (!powered_night) standby_wake_until = now + (time_t)standby_wake_min * 60;
            /* 唤醒本来就要刷主画面，顺带把电量快照更新到最新，不额外多刷一次 */
            battery_display = battery_soc;
            battery_next = now + SS_FETCH_INTERVAL_S;
        }

        int to_next = schedule_minutes_to_next(&s_schedule, now);
        /* 下课后先保持主画面 SS_AFTER_CLASS_HOLD_MIN 分钟（如最后一节课刚下课），
         * 缓冲期内不进入待机，免得一下课就切走画面。 */
        int since_class_end = schedule_minutes_since_class_end(&s_schedule, now);
        bool after_class_hold = since_class_end >= 0 &&
                                since_class_end < SS_AFTER_CLASS_HOLD_MIN;
        /* Calendar days in the configured local timezone, not a rolling 24 h.
         * A current class gives to_next=0. No result in 7 days is a long break. */
        struct tm local;
        localtime_r(&now, &local);
        int until_midnight = 1440 - (local.tm_hour*60 + local.tm_min);
        bool default_life = to_next < 0 || to_next >= until_midnight + 1440;
        bool night = false;
        bool due = to_next >= 0 && to_next <= reminder_min;
        bool idle_today = !powered_night && standby_idle_min > 0 && !after_class_hold && !due &&
                          to_next >= standby_idle_min && to_next < until_midnight;
        bool standby_ready = standby_image_present();
        if (xSemaphoreTake(page_request, 0) == pdTRUE) toggle = true;
        bool expired = preview_visible &&
            (TickType_t)(xTaskGetTickCount()-preview_started) >= pdMS_TO_TICKS(180000);
        bool interrupt = key_short || (due && !was_due) || (night && !was_night) ||
                         default_life != previous_default_life;
        if (preview && (toggle || expired || interrupt)) {
            preview = preview_visible = false;
            quiet_flush = false;
        } else if (!preview && toggle && !key_short && !night) {
            preview = true;
            preview_life = !default_life;
        }
        previous_default_life = default_life;
        was_night = night;
        was_due = due;
        bool want_standby = !preview && (night || idle_today) &&
                            (standby_ready || standby_active) && now >= standby_wake_until;
        bool show_life = preview ? preview_life : default_life;
        if (preview_visible) goto wait_for_poll;

        if (want_standby) {
            if (!standby_active) {
                if (!quiet_flush) {
                    ESP_LOGI(TAG, "进入待机画面（距下一节 %d 分钟）", to_next);
                    if (standby_flush()) {
                        standby_active = true;
                        standby_screen_version = standby_image_version();
                        have_hash = false;
                    }
                }
            } else if (standby_image_version() != standby_screen_version) {
                if (!quiet_flush) {
                    ESP_LOGI(TAG, "待机图片已更新，重新刷屏");
                    if (standby_flush()) {
                        standby_screen_version = standby_image_version();
                    }
                }
            }
        } else if (standby_active) {
            ESP_LOGI(TAG, "退出待机，恢复主画面");
            standby_active = false;
            have_hash = false;
        }
        if (standby_active && !standby_image_present() && !standby_update_active()) {
            /* 待机图片被清除/损坏（上传失败也会擦掉旧图），退回主画面 */
            ESP_LOGW(TAG, "待机图片不可用，退出待机");
            standby_active = false;
            have_hash = false;
        }
        status_set_standby(standby_active, standby_image_present());

        if (!standby_active) {
            uint32_t hash = show_life
                ? scene_life(&s_schedule, &s_weather, &s_balance, now, ip, battery_display, powered)
                : scene_build(&s_schedule, &s_weather, &s_balance, now, reminder_min, ip, battery_display, powered);
            if (!quiet_flush && (preview || !have_hash || hash != last_hash)) {
                ESP_LOGI(TAG, "开始刷屏: %s", show_life ? "life" : "schedule");
                bool flushed = scene_flush();
                status_set_flush(flushed, now, hash);
                if (flushed) {
                    if (preview) {
                        preview_started = xTaskGetTickCount();
                        preview_visible = true;
                    }
                    last_hash = hash;
                    have_hash = true;
                }
            }
        }


wait_for_poll:
        toggle = xSemaphoreTake(page_request, pdMS_TO_TICKS(SS_STATE_POLL_MS)) == pdTRUE;
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "StateScreen standalone (no PC required)");

    esp_err_t err = board_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "board_init 失败: %s", esp_err_to_name(err));
        return;
    }
    if (axp2101_pwron_init() != ESP_OK) {
        ESP_LOGW(TAG, "电源键短按中断初始化失败");
    }

    ESP_ERROR_CHECK(screen_driver_init());
    page_request = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(page_request ? ESP_OK : ESP_ERR_NO_MEM);
    screen_set_boot_action(request_page);
    ESP_ERROR_CHECK(screen_rotation_init());
    ESP_ERROR_CHECK(wifi_mgr_start());
    ESP_ERROR_CHECK(web_server_start());

    if (xTaskCreate(state_task, "state_task", 16384, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "创建 state_task 失败");
    }
}
