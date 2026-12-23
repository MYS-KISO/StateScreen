/* Modified for StateScreen from osptek/devkit-hueleaf_base examples/3.7einkDvb (Apache-2.0). See NOTICE. */
#include "wifi_mgr.h"

#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "wifi";

#define NVS_NS          "wifi_cfg"
#define NVS_KEY_SSID    "ssid"
#define NVS_KEY_PASS    "pass"
#define GOT_IP_BIT      BIT0
#define STA_FAIL_BIT    BIT1
#define BOOT_WAIT_MS    20000
#define SCAN_MAX        24

static EventGroupHandle_t s_events;
static SemaphoreHandle_t s_lock;
static esp_netif_t *s_ap_netif;
static esp_netif_t *s_sta_netif;
static wifi_mgr_ready_cb_t s_ready_cb;
static volatile bool s_sta_up;
static volatile bool s_ap_up;
/* 扫描/切换配网 AP 期间挂起事件里的自动重连，避免和手动 connect/scan 打架 */
static volatile bool s_suspend_connect;
static char s_sta_ip[16];
static char s_ssid[33];
static char s_pass[65];
static int s_retry;
static esp_timer_handle_t s_retry_timer;

/* STA 断线后永不放弃重连：前 3 次立刻重试，之后 1s/5s/15s/60s 退避，
 * 即使已经退回配网 AP 模式也在后台继续尝试，网络恢复后自动连回 STA。 */
static void stop_retry_timer(void)
{
    if (s_retry_timer) {
        (void)esp_timer_stop(s_retry_timer);
    }
}

static void schedule_sta_retry(void);

static void retry_timer_cb(void *arg)
{
    (void)arg;
    if (s_ssid[0] && !s_sta_up && !s_suspend_connect) {
        ESP_LOGI(TAG, "STA reconnect (retry %d)", s_retry);
        esp_err_t err = esp_wifi_connect();
        /* ESP_ERR_WIFI_CONN = 已在连接中，等 DISCONNECTED/GOT_IP 事件即可；
         * 其他错误（例如扫描中返回 ERROR_STATE）不会产生事件，必须重新排期，
         * 否则重试链会在这里永久中断。 */
        if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
            ESP_LOGW(TAG, "STA reconnect failed: %s, reschedule", esp_err_to_name(err));
            s_retry++;
            schedule_sta_retry();
        }
    }
}

static void schedule_sta_retry(void)
{
    if (!s_retry_timer) {
        return;
    }
    int delay_s;
    if (s_retry <= 4) {
        delay_s = 1;
    } else if (s_retry <= 6) {
        delay_s = 5;
    } else if (s_retry <= 9) {
        delay_s = 15;
    } else {
        delay_s = 60;
    }
    (void)esp_timer_stop(s_retry_timer);
    (void)esp_timer_start_once(s_retry_timer, (uint64_t)delay_s * 1000000ULL);
}

static void lock(void)
{
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

static void unlock(void)
{
    if (s_lock) {
        xSemaphoreGive(s_lock);
    }
}

static void load_creds(void)
{
    nvs_handle_t nvs;
    s_ssid[0] = 0;
    s_pass[0] = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    size_t ssid_len = sizeof(s_ssid);
    size_t pass_len = sizeof(s_pass);
    (void)nvs_get_str(nvs, NVS_KEY_SSID, s_ssid, &ssid_len);
    (void)nvs_get_str(nvs, NVS_KEY_PASS, s_pass, &pass_len);
    nvs_close(nvs);
}

static void save_creds(const char *ssid, const char *pass)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) != ESP_OK) {
        ESP_LOGW(TAG, "nvs open failed");
        return;
    }
    (void)nvs_set_str(nvs, NVS_KEY_SSID, ssid ? ssid : "");
    (void)nvs_set_str(nvs, NVS_KEY_PASS, pass ? pass : "");
    (void)nvs_commit(nvs);
    nvs_close(nvs);
}

/* 必须在发起 esp_wifi_connect() 之前调用：连接过程中改 band/country/protocol
 * 会把正在进行的认证打断（日志表现为 auth -> init 后重试）。 */
static void apply_radio(bool with_ap)
{
    esp_err_t err;
#if CONFIG_IDF_TARGET_ESP32C5
    /* ESP32-C5 单射频：AP 固定在 2.4G（信道 6）时，STA 也只能呆在 2.4G。
     * 若这里保持 BAND_AUTO，同名双频 SSID 会优先选到信号更强的 5G BSSID，
     * 结果 AP 2.4G + STA 5G 无法同时工作，回退配网热点后 STA 永远连不回；
     * 配网时配网页也会因为选 5G 那条而失败。所以 AP 存在时强制 2.4G-only。 */
    err = esp_wifi_set_band_mode(with_ap ? WIFI_BAND_MODE_2G_ONLY : WIFI_BAND_MODE_AUTO);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "band %s: %s", with_ap ? "2G" : "AUTO", esp_err_to_name(err));
    }
#endif
    err = esp_wifi_set_country_code("CN", true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "country: %s", esp_err_to_name(err));
    }
#if CONFIG_IDF_TARGET_ESP32C5
    wifi_protocols_t sta_proto = {
        .ghz_2g = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AX,
        .ghz_5g = WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AC | WIFI_PROTOCOL_11AX,
    };
    wifi_protocols_t ap_proto = {
        .ghz_2g = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AX,
        .ghz_5g = WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11N | WIFI_PROTOCOL_11AC | WIFI_PROTOCOL_11AX,
    };
    err = esp_wifi_set_protocols(WIFI_IF_STA, &sta_proto);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "sta proto: %s", esp_err_to_name(err));
    }
    if (with_ap) {
        err = esp_wifi_set_protocols(WIFI_IF_AP, &ap_proto);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "ap proto: %s", esp_err_to_name(err));
        }
    }
#else
    err = esp_wifi_set_protocol(WIFI_IF_STA,
                                WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N |
                                WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11AC | WIFI_PROTOCOL_11AX);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "sta proto: %s", esp_err_to_name(err));
    }
    if (with_ap) {
        err = esp_wifi_set_protocol(WIFI_IF_AP,
                                    WIFI_PROTOCOL_11A | WIFI_PROTOCOL_11N |
                                    WIFI_PROTOCOL_11AC | WIFI_PROTOCOL_11AX);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "ap proto: %s", esp_err_to_name(err));
        }
    }
#endif
    (void)esp_wifi_set_ps(WIFI_PS_NONE);
    (void)esp_wifi_set_max_tx_power(80);
}

static esp_err_t config_ap(void)
{
    wifi_config_t ap = { 0 };
    strncpy((char *)ap.ap.ssid, WIFI_AP_SSID, sizeof(ap.ap.ssid) - 1);
    ap.ap.ssid_len = strlen(WIFI_AP_SSID);
    ap.ap.channel = WIFI_AP_CHANNEL;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_OPEN;
    ap.ap.beacon_interval = 100;
    ap.ap.pmf_cfg.required = false;
    return esp_wifi_set_config(WIFI_IF_AP, &ap);
}

static esp_err_t config_sta(const char *ssid, const char *pass)
{
    wifi_config_t sta = { 0 };
    strncpy((char *)sta.sta.ssid, ssid, sizeof(sta.sta.ssid) - 1);
    if (pass && pass[0]) {
        strncpy((char *)sta.sta.password, pass, sizeof(sta.sta.password) - 1);
    }
    sta.sta.threshold.authmode = pass && pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    sta.sta.pmf_cfg.capable = true;
    sta.sta.pmf_cfg.required = false;
    return esp_wifi_set_config(WIFI_IF_STA, &sta);
}

static esp_err_t start_apsta(bool connect_sta)
{
    /* 模式切换会触发 STA_DISCONNECTED；挂起自动重连，等 radio 与 AP 配置好后
     * 由本函数统一发起连接，避免在 apply_radio() 设置频段/协议的过程中打断认证。 */
    s_suspend_connect = true;
    stop_retry_timer();
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) {
        s_suspend_connect = false;
        return err;
    }
    err = config_ap();
    if (err != ESP_OK) {
        s_suspend_connect = false;
        return err;
    }
    err = esp_wifi_start();
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
        s_suspend_connect = false;
        return err;
    }
    apply_radio(true);
    (void)config_ap();
    s_ap_up = true;
    s_retry = 0;
    ESP_LOGI(TAG, "provision AP \"%s\"  open  %s", WIFI_AP_SSID, WIFI_AP_URL);
    /* STA 也继续在后台尝试（射频参数已经就绪，此时再发起连接不会被改写打断） */
    if (connect_sta && s_ssid[0] && !s_sta_up) {
        (void)config_sta(s_ssid, s_pass);
        esp_err_t cerr = esp_wifi_connect();
        if (cerr != ESP_OK && cerr != ESP_ERR_WIFI_CONN) {
            ESP_LOGW(TAG, "AP fallback STA connect: %s", esp_err_to_name(cerr));
            schedule_sta_retry();
        }
    }
    s_suspend_connect = false;
    return ESP_OK;
}

static void stop_ap_keep_sta(void)
{
    if (!s_ap_up) {
        return;
    }
    (void)esp_wifi_set_mode(WIFI_MODE_STA);
    s_ap_up = false;
#if CONFIG_IDF_TARGET_ESP32C5
    /* AP 已关闭，恢复双频模式（当前仍在 2.4G 连接上，不会触发切换） */
    esp_err_t err = esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "band AUTO: %s", esp_err_to_name(err));
    }
#endif
    ESP_LOGI(TAG, "SoftAP off, STA only");
}

static void on_got_ip(const char *ip)
{
    lock();
    strncpy(s_sta_ip, ip, sizeof(s_sta_ip) - 1);
    s_sta_up = true;
    s_retry = 0;
    unlock();
    stop_retry_timer();
    if (s_events) {
        xEventGroupClearBits(s_events, STA_FAIL_BIT);
    }
    save_creds(s_ssid, s_pass);
    stop_ap_keep_sta();
    if (s_events) {
        xEventGroupSetBits(s_events, GOT_IP_BIT);
    }
    ESP_LOGI(TAG, "STA up  ssid=\"%s\" ip=%s", s_ssid, ip);
    if (s_ready_cb) {
        s_ready_cb();
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        /* 连接改由 wifi_mgr_start()/start_apsta() 在 apply_radio() 之后发起 */
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_sta_up = false;
        s_sta_ip[0] = 0;
        if (s_suspend_connect) {
            /* 扫描或切换配网 AP 期间：不自动重连，由调用方结束后恢复 */
        } else if (s_ssid[0]) {
            s_retry++;
            if (s_retry <= 3) {
                ESP_LOGW(TAG, "STA retry %d", s_retry);
                stop_retry_timer();
                (void)esp_wifi_connect();
            } else {
                /* 连续失败先通知启动流程退回配网 AP，同时继续后台退避重连 */
                if (s_retry == 6 && s_events) {
                    xEventGroupSetBits(s_events, STA_FAIL_BIT);
                }
                ESP_LOGW(TAG, "STA disconnected, background retry %d scheduled", s_retry);
                schedule_sta_retry();
            }
        } else if (s_events) {
            xEventGroupSetBits(s_events, STA_FAIL_BIT);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *e = data;
        ESP_LOGI(TAG, "phone " MACSTR " joined AP", MAC2STR(e->mac));
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&e->ip_info.ip));
        on_got_ip(ip);
    }
}

esp_err_t wifi_mgr_start(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    s_lock = xSemaphoreCreateMutex();
    s_events = xEventGroupCreate();
    if (s_lock == NULL || s_events == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_timer_create_args_t retry_args = {
        .callback = retry_timer_cb,
        .arg = NULL,
        .name = "wifi_retry",
    };
    if (esp_timer_create(&retry_args, &s_retry_timer) != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }

    load_creds();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_ap_netif = esp_netif_create_default_wifi_ap();
    s_sta_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    if (s_ssid[0]) {
        ESP_LOGI(TAG, "saved SSID \"%s\", try STA", s_ssid);
        err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err != ESP_OK) return err;
        err = config_sta(s_ssid, s_pass);
        if (err != ESP_OK) return err;
        err = esp_wifi_start();
        if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) return err;
        apply_radio(false);
        (void)esp_wifi_connect();
        EventBits_t bits = xEventGroupWaitBits(s_events, GOT_IP_BIT | STA_FAIL_BIT,
                                               pdFALSE, pdFALSE, pdMS_TO_TICKS(BOOT_WAIT_MS));
        if (bits & GOT_IP_BIT) {
            return ESP_OK;
        }
        ESP_LOGW(TAG, "STA timeout, fall back to provision AP");
        xEventGroupClearBits(s_events, GOT_IP_BIT | STA_FAIL_BIT);
        s_retry = 0;
    }

    return start_apsta(true);
}

wifi_mgr_mode_t wifi_mgr_mode(void)
{
    return s_sta_up ? WIFI_MGR_MODE_STA : WIFI_MGR_MODE_AP;
}

bool wifi_mgr_is_sta_up(void)
{
    return s_sta_up;
}

esp_err_t wifi_mgr_get_ip(char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    if (s_sta_up && s_sta_ip[0]) {
        strncpy(buf, s_sta_ip, len - 1);
        buf[len - 1] = 0;
    } else {
        strncpy(buf, "192.168.4.1", len - 1);
        buf[len - 1] = 0;
    }
    unlock();
    return ESP_OK;
}

esp_err_t wifi_mgr_get_ssid(char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    strncpy(buf, s_sta_up && s_ssid[0] ? s_ssid : WIFI_AP_SSID, len - 1);
    buf[len - 1] = 0;
    unlock();
    return ESP_OK;
}

esp_err_t wifi_mgr_service_url(char *buf, size_t len)
{
    char ip[16];
    wifi_mgr_get_ip(ip, sizeof(ip));
    snprintf(buf, len, "http://%s", ip);
    return ESP_OK;
}

esp_err_t wifi_mgr_scan_json(char *buf, size_t len)
{
    /* ESP32-C5 双频全信道扫描：默认 active 扫描每信道最长 1500ms，很容易超过
     * 网页 20 秒超时，而且扫描期间配网 AP（2.4G）会暂停。这里缩短每信道时间，
     * 并设置 home_chan_dwell_time 让扫描间隙回到 AP 所在信道。
     * 配网/回退 AP 时 band 被限定 2.4G-only，因此列表只会有 2.4G 热点
     *（避免同名双频选到 5G 后，AP 2.4G + STA 5G 单射频冲突连不上）。 */
    wifi_scan_config_t scan = {
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time = {
            .active = { .min = 80, .max = 150 },
        },
        .home_chan_dwell_time = 30,
        .max_scan_ap_num = SCAN_MAX,
    };
    uint16_t n = SCAN_MAX;
    wifi_ap_record_t rec[SCAN_MAX];

    if (buf == NULL || len < 32) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ap_up && !s_sta_up) {
        if (start_apsta(false) != ESP_OK) {
            snprintf(buf, len, "{\"ok\":false,\"err\":\"wifi_start\"}");
            return ESP_FAIL;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }

    /* STA 未连上时可能正处于后台重连（connecting），此时 scan_start 会被驱动
     * 拒绝（ESP_ERR_WIFI_STATE）：先挂起自动重连并断开 STA，扫描完再恢复。 */
    bool paused = false;
    if (s_ssid[0] && !s_sta_up) {
        s_suspend_connect = true;
        stop_retry_timer();
        (void)esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(120));
        paused = true;
    }

    int64_t scan_t0 = esp_timer_get_time();
    esp_err_t err = esp_wifi_scan_start(&scan, true);
    int64_t scan_ms = (esp_timer_get_time() - scan_t0) / 1000;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan failed (%lld ms): %s", (long long)scan_ms, esp_err_to_name(err));
        snprintf(buf, len, "{\"ok\":false,\"err\":\"%s\"}", esp_err_to_name(err));
    } else {
        err = esp_wifi_scan_get_ap_records(&n, rec);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "scan records failed (%lld ms): %s", (long long)scan_ms,
                     esp_err_to_name(err));
            snprintf(buf, len, "{\"ok\":false,\"err\":\"scan\"}");
        } else {
            ESP_LOGI(TAG, "scan done: %u aps in %lld ms", (unsigned)n, (long long)scan_ms);
            size_t off = (size_t)snprintf(buf, len, "{\"ok\":true,\"aps\":[");
            for (uint16_t i = 0; i < n && off + 80 < len; i++) {
                char ssid[33] = { 0 };
                memcpy(ssid, rec[i].ssid, sizeof(rec[i].ssid));
                for (char *p = ssid; *p; p++) {
                    if (*p == '"' || *p == '\\') {
                        *p = ' ';
                    }
                }
                const char *band = rec[i].primary >= 36 ? "5G" : "2.4G";
                off += (size_t)snprintf(buf + off, len - off,
                                        "%s{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":%d,\"band\":\"%s\"}",
                                        i ? "," : "", ssid, rec[i].rssi, (int)rec[i].authmode, band);
            }
            if (off + 3 < len) {
                memcpy(buf + off, "]}", 3);
            }
        }
    }

    if (paused) {
        s_suspend_connect = false;
        if (s_ssid[0] && !s_sta_up) {
            if (s_retry < 4) {
                s_retry = 4;
            } else {
                s_retry++;
            }
            schedule_sta_retry();
        }
    }
    return err;
}

esp_err_t wifi_mgr_connect(const char *ssid, const char *password)
{
    if (ssid == NULL || ssid[0] == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    stop_retry_timer();
    lock();
    strncpy(s_ssid, ssid, sizeof(s_ssid) - 1);
    s_ssid[sizeof(s_ssid) - 1] = 0;
    strncpy(s_pass, password ? password : "", sizeof(s_pass) - 1);
    s_pass[sizeof(s_pass) - 1] = 0;
    s_sta_up = false;
    s_retry = 0;
    unlock();
    if (s_events) {
        xEventGroupClearBits(s_events, STA_FAIL_BIT | GOT_IP_BIT);
    }

    /* 配网期间处于 APSTA 模式（AP 2.4G），STA 也限定 2.4G（见 apply_radio 注释） */
    if (!s_ap_up) {
        esp_err_t start_err = start_apsta(false);
        if (start_err != ESP_OK) return start_err;
    } else {
        esp_err_t mode_err = esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (mode_err != ESP_OK) return mode_err;
    }

    /* 挂起事件自动重连，避免 disconnect 触发的 connect 与本函数重复调用，
     * 导致第二次 connect 返回 ESP_ERR_WIFI_CONN(已在连接中) 被网页当成失败。 */
    s_suspend_connect = true;
    esp_err_t err = config_sta(s_ssid, s_pass);
    if (err != ESP_OK) {
        s_suspend_connect = false;
        return err;
    }
    (void)esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(60));
    err = esp_wifi_connect();
    s_suspend_connect = false;
    if (err == ESP_ERR_WIFI_CONN) {
        err = ESP_OK; /* 已在连接中，等事件即可 */
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect start failed: %s, retry in background", esp_err_to_name(err));
        s_retry = 4;
        schedule_sta_retry();
        return ESP_OK; /* 让网页显示 connecting，后台继续重试 */
    }
    return ESP_OK;
}

esp_err_t wifi_mgr_clear_creds(void)
{
    stop_retry_timer();
    lock();
    s_ssid[0] = 0;
    s_pass[0] = 0;
    s_sta_up = false;
    s_retry = 0;
    unlock();
    save_creds("", "");
    return start_apsta(false);
}

void wifi_mgr_set_ready_cb(wifi_mgr_ready_cb_t cb)
{
    s_ready_cb = cb;
}
