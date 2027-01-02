#ifndef STANDALONE_SCENE_H
#define STANDALONE_SCENE_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "schedule.h"
#include "weather.h"

typedef struct {
    bool has_electricity;
    double electricity;
    bool has_meal;
    double meal;
    bool has_spend;
    double today_spent;
    bool has_last;
    double last_amount;
    char last_time[8];       /* "HH:MM" */
    char last_date[8];       /* "MM/DD" */
    char spend_date[8];      /* today_spent 对应的日期 "MM/DD"，为空表示未知（不显示「今日」） */
    /* Per-field timestamps for partial external pushes; never persisted. */
    time_t electricity_at, spent_at;
    time_t updated;          /* 余额最后成功抓取时间 */
} ss_balance_t;

/* 按当前课表/天气/余额与时间构建画面，返回内容指纹（不含刷新时间与进度条）。
 * reminder_min：上课前多少分钟开始「即将开始」高亮，0 关闭。
 * ip：设备当前 IP（空串不显示）；battery_soc：电量百分比（<0 不显示）。 */
uint32_t scene_build(const ss_schedule_t *schedule,
                     const ss_weather_t *weather,
                     const ss_balance_t *balance,
                     time_t now,
                     int reminder_min,
                     const char *ip,
                     int battery_soc, bool powered);

/* 持旋转锁，把当前场景逐列流式写入墨水屏（172800 字节裸帧）。成功返回 true。 */
bool scene_flush(void);
uint32_t scene_life(const ss_schedule_t *schedule, const ss_weather_t *weather, const ss_balance_t *balance,
                    time_t now, const char *ip, int battery_soc, bool powered);

#endif /* STANDALONE_SCENE_H */
