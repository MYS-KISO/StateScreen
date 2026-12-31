#ifndef STANDALONE_STORE_H
#define STANDALONE_STORE_H

#include <stdbool.h>
#include <stddef.h>

#include "scene.h"

/* Single writer: state_task. Values in cents, -1 for missing days. */
void history_record(time_t now, const ss_balance_t *b, bool electricity, bool bill);
void history_read(int today, int cents[2][7]);

/* 设备本地 NVS 存储（namespace: statescreen） */


/* 余额缓存：重启后先显示上次成功抓到的值 */
bool store_load_balance(ss_balance_t *balance);
bool store_save_balance(const ss_balance_t *balance);

/* 天气缓存：断网重启时仍能显示上次天气 */
bool store_load_weather(ss_weather_t *weather);
bool store_save_weather(const ss_weather_t *weather);

/* 网页上传的课表 JSON（原始文本）；优先于固件嵌入的默认课表 */
bool store_load_schedule_json(char **out, size_t *len);
bool store_save_schedule_json(const char *json, size_t len);
bool store_clear_schedule_json(void);

/* 待机设置（NVS；未保存时用 ss_config.h 的默认值）：
 * idle_min = 距下一节课至少多少分钟进入待机（0 关闭自动待机）；
 * wake_min = 短按电源键唤醒后保持主画面的分钟数（1..1440）。 */
bool store_get_standby_cfg(int *idle_min, int *wake_min);
bool store_set_standby_cfg(int idle_min, int wake_min);

/* 上课提醒提前量（分钟，0 关闭；未保存时用 ss_config.h 的 SS_REMINDER_MIN） */
bool store_get_reminder_min(int *minutes);
bool store_set_reminder_min(int minutes);


#endif /* STANDALONE_STORE_H */
