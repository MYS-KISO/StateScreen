#ifndef STANDALONE_DATA_H
#define STANDALONE_DATA_H

#include <stdbool.h>
#include <stddef.h>

#include "scene.h"

/*
 * 外部余额数据输入接口（POST /api/balance），JSON 与 PC 端 server/balance.json 同格式：
 *
 *   {
 *     "electricity": {"balance": 83.28, "updated": "2026-12-10T23:12:26"},
 *     "meal_card": {
 *       "balance": 165.70, "updated": "2026-12-10T23:12:26",
 *       "today_spent": 23.5, "today_date": "12/10",
 *       "last_amount": 12.0, "last_time": "11:56", "last_date": "12/10"
 *     }
 *   }
 *
 * - 两段可只提供一段（或部分字段），未提供的字段保留设备里上次的值
 * - updated 省略时按当前时间处理；时间按设备本地时区（UTC+8）
 * - 校验通过后写入 NVS 缓存，主循环下一轮读取并重绘画面
 */
bool data_apply_balance_json(const char *json, char *err, size_t err_cap);

/* 主循环取走最近一次通过接口写入的余额数据；有新数据返回 true */
bool data_take_balance(ss_balance_t *out);

/* 自定义数据源用：把新的余额数据交给主循环（不写 NVS，调用前先自己 store_save_balance） */
void data_publish_balance(const ss_balance_t *balance);

/* 把当前余额格式化为接口同款 JSON（GET /api/balance 用）；成功返回 cJSON 分配的字符串（用 cJSON_free 释放） */
char *data_balance_to_json(const ss_balance_t *balance, bool has_data);

#endif /* STANDALONE_DATA_H */
