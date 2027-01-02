#ifndef STANDALONE_WEATHER_H
#define STANDALONE_WEATHER_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#define SS_MAX_ALERTS 4
#define SS_ALERT_TEXT_LEN 48
#define SS_VISIBLE_HOURS 6
/* Keep one spare slot for the hour rollover between weather fetches. */
#define SS_CACHED_HOURS (SS_VISIBLE_HOURS + 1)

typedef struct {
    bool valid;
    int code;                   /* 天气代码（0..38），-1 未知 */
    char text[24];              /* 天气中文，UTF-8 */
    char temp[8];               /* 当前温度（字符串，原样显示） */
    bool has_high_low;
    char high[8];
    char low[8];
    int rain_in_hours;          /* 没在下雨时：未来几小时开始下雨；0 表示没有 */
    char rain_text[32];         /* 那场雨的类型（小雨/中雨/…） */
    int rain_stop_in_hours;     /* 正在下雨时：未来几小时雨停；0 表示没有/未在下雨 */
    /* 生效预警（最多展示 SS_MAX_ALERTS 条），按等级从高到低排序：
     * alerts[i] 是预警种类（接口 type，如 寒潮/大雾/低温），空串表示没有。 */
    char alerts[SS_MAX_ALERTS][SS_ALERT_TEXT_LEN];
    uint8_t alert_levels[SS_MAX_ALERTS]; /* 0 未知/其他，1 蓝，2 黄，3 橙，4 红 */
    uint8_t alert_count;        /* 当前生效预警总条数（可能大于 SS_MAX_ALERTS） */
    time_t first_hour;
    struct { int16_t code, temp; } hours[SS_CACHED_HOURS];
    struct { int16_t code, high, low; } days[3];
    time_t updated;
} ss_weather_t;

const char *weather_code_text(int code);
void weather_clear(ss_weather_t *weather);

/* 直接请求小米天气接口并解析；成功写入 *out，失败不动 *out */
bool weather_fetch(ss_weather_t *out, time_t now);

#endif /* STANDALONE_WEATHER_H */
