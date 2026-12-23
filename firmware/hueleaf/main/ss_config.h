#ifndef SS_CONFIG_H
#define SS_CONFIG_H

// ============================================================
// StateScreen 独立版配置（HueLeaf 固件，不依赖电脑）
// ============================================================

// 天气接口：小米天气（设备直接 HTTPS 请求）
#define SS_WEATHER_APPKEY "weather20151024"
#define SS_WEATHER_LAT "31.23"
#define SS_WEATHER_LON "121.47"


// 抓取周期（秒）：默认 15 分钟
#define SS_FETCH_INTERVAL_S (15 * 60)

// 抓取失败后的重试间隔（秒）
#define SS_FETCH_RETRY_S 60

// 状态检查周期（毫秒）：只比较内容指纹，不抓数据
#define SS_STATE_POLL_MS 5000

// ============================================================
// 待机（长时间无课时显示待机图片）
// ============================================================
// 距下一节课开始 >= 这么多分钟（或未来 7 天都没有课）时自动进入待机。
// 设为 0 关闭自动待机。
#define SS_STANDBY_IDLE_MIN 180
// 短按电源键唤醒后，强制显示主画面这么多分钟（之后若仍长时间无课会再次待机）
#define SS_STANDBY_WAKE_MIN 15
// 下课后缓冲：即使已经满足进入待机的条件（比如最后一节课刚下课），
// 也继续显示主画面这么多分钟，之后再进入待机。
#define SS_AFTER_CLASS_HOLD_MIN 15

// 上课提醒：距离上课开始 <= 这么多分钟时，主画面反色显示「即将开始」。
// 设为 0 关闭提醒高亮；可在网页 /config 的“待机设置”里调整。
#define SS_REMINDER_MIN 25


#endif // SS_CONFIG_H
