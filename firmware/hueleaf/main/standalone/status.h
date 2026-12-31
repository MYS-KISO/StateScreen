#ifndef STANDALONE_STATUS_H
#define STANDALONE_STATUS_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/*
 * 独立版运行状态快照：state_task 写、网页 /api/state 读，仅用于展示与排查。
 * 所有字段都在短临界区里更新/复制，允许跨任务读取。
 */
/* 余额抓取的最近失败原因（0 表示无错误；公开版不使用，恒为 0） */
typedef enum {
    SS_BALANCE_ERR_NONE = 0,
    SS_BALANCE_ERR_NETWORK, /* 网络不可达 / 超时 / 服务器异常 */
    SS_BALANCE_ERR_TOKEN,   /* 访问令牌失效，且没有可用的旧接口凭据 */
    SS_BALANCE_ERR_SID,     /* 旧接口会话失效（等待免密续期或未配置续期凭据） */
    SS_BALANCE_ERR_TGC,     /* 免密续期凭据失效，需要重新登录并填写凭据 */
} ss_balance_err_t;

typedef struct {
    bool wifi_up;
    bool time_synced;          /* SNTP 校时成功过；false 表示只用 RTC 时间 */
    time_t time_synced_at;
    bool weather_ok;           /* 最近一次天气抓取是否成功 */
    time_t weather_ok_at;      /* 最近一次成功时间（失败时保留） */
    time_t weather_try_at;     /* 最近一次尝试时间 */
    bool balance_has_data;     /* 是否有可显示的余额数据（缓存或外部接口写入） */
    bool balance_ok;           /* 最近一次余额更新是否成功 */
    time_t balance_ok_at;      /* 最近一次成功时间（无数据时为 0） */
    time_t balance_try_at;     /* 最近一次尝试/推送时间 */
    uint8_t balance_error;     /* 最近一次失败原因（ss_balance_err_t） */
    bool balance_token_bad;    /* 访问令牌被判定为已失效 */
    bool balance_sid_bad;      /* 旧接口会话凭据被判定为已失效 */
    bool balance_tgc_bad;      /* 旧接口 CAS TGC 被判定为已失效 */
    bool flush_ok;             /* 最近一次刷屏是否成功 */
    time_t flush_at;           /* 最近一次成功刷屏时间 */
    uint32_t flush_count;
    uint32_t content_hash;     /* 最近一次成功刷屏的内容指纹 */
    bool standby_active;       /* 当前是否在显示待机图片 */
    bool standby_present;      /* 是否已上传待机图片 */
} ss_status_t;

void status_set_wifi(bool up);
void status_set_time_synced(time_t now);
void status_set_weather(bool ok, time_t now);
void status_set_balance(bool has_data, bool ok, time_t now);
/* 记录余额失败原因与各凭据状态；成功时由 status_set_balance(ok=true) 自动清零 */
void status_set_balance_error(uint8_t err, bool token_bad, bool sid_bad, bool tgc_bad);
void status_set_flush(bool ok, time_t now, uint32_t hash);
void status_set_standby(bool active, bool present);
void status_snapshot(ss_status_t *out);

#endif /* STANDALONE_STATUS_H */
