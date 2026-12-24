#ifndef STANDALONE_SCHEDULE_H
#define STANDALONE_SCHEDULE_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "esp_err.h"

#define SS_MAX_COURSES 64
#define SS_MAX_WEEKS 32
#define SS_COURSE_NAME_LEN 96
#define SS_COURSE_ROOM_LEN 80
#define SS_COURSE_TEACHER_LEN 48
#define SS_COURSE_TIME_LEN 6

typedef struct {
    uint8_t day;                        /* 1 = 周一 .. 7 = 周日 */
    char start[SS_COURSE_TIME_LEN];     /* "HH:MM" */
    char end[SS_COURSE_TIME_LEN];
    char name[SS_COURSE_NAME_LEN];      /* UTF-8 */
    char room[SS_COURSE_ROOM_LEN];      /* UTF-8 */
    char teacher[SS_COURSE_TEACHER_LEN];/* UTF-8，可空 */
    uint8_t weeks[SS_MAX_WEEKS];        /* 空表示每周都上 */
    uint8_t week_count;
} ss_course_t;

typedef struct {
    bool has_term_start;
    int term_start_day;                 /* 自 1970-01-01 起的天数 */
    int course_count;
    ss_course_t courses[SS_MAX_COURSES];
} ss_schedule_t;

typedef struct {
    char title[24];                     /* "今日其余课程" / "明日其余课程" / "12/14 其余课程" / "暂无课程" */
    const ss_course_t *items[4];        /* 主区 1 节 + 列表最多 3 节 */
    int count;
    bool is_today;
    bool is_tomorrow;
    bool has_courses;
} ss_course_view_t;

/* 解析嵌入的默认课表 schedule_default.json */
esp_err_t schedule_load_embedded(ss_schedule_t *schedule);

/* 加载课表：优先 NVS 中网页上传的课表，失败回退嵌入默认 */
esp_err_t schedule_load(ss_schedule_t *schedule);

/* 获取当前生效的课表原文（malloc，调用者 free）：NVS 优先，其次嵌入默认 */
bool schedule_active_json(char **out, size_t *len);

/*
 * 校验并保存网页上传的课表 JSON 到 NVS，成功后置位「需要重新加载」。
 * 校验失败返回 ESP_ERR_INVALID_ARG；NVS 写入失败返回 ESP_FAIL。
 * missing（可传 NULL）：字库中缺少的字符（UTF-8，可能为空），仅作警告、不阻止保存。
 */
esp_err_t schedule_save_uploaded(const char *json, size_t len,
                                 char *missing, size_t missing_cap);

/* 清除网页上传的课表，恢复嵌入默认课表 */
bool schedule_clear_uploaded(void);

/* 是否有待重新加载的课表变更（主循环每轮检查） */
bool schedule_take_reload(void);

/* 与 server/render.py 的 today_view() 同逻辑 */
void schedule_today_view(const ss_schedule_t *schedule, time_t now, ss_course_view_t *view);

/*
 * 距下一节课开始的分钟数（用于待机判断）：
 *   正在上课返回 0；未来 7 天内没有课返回 -1；否则返回 >= 1 的分钟数。
 */
int schedule_minutes_to_next(const ss_schedule_t *schedule, time_t now);

/*
 * 距今天最近一次下课的分钟数（用于下课后的缓冲期）：
 *   今天还没有课结束返回 -1；刚下课返回 0；否则返回 >= 1 的分钟数。
 */
int schedule_minutes_since_class_end(const ss_schedule_t *schedule, time_t now);

int schedule_minutes(const char *hhmm);
int schedule_days_from_civil(int y, int m, int d);
void schedule_date_from_days(int days, int *y, int *m, int *d);

#endif /* STANDALONE_SCHEDULE_H */
