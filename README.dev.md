# StateScreen 二次开发指南

这份文档写给想改代码、接自己的数据源或扩展功能的人。第一次安装和使用请看 [README.md](README.md)。

## 1. 它是怎么跑起来的

```
ESP32-C5（无 PSRAM，4MB Flash）
  │
  ├─ RTC（PCF8563）开机给时间；联网后 SNTP 校准并写回
  ├─ 天气：每 15 分钟抓一次小米天气接口 → 存 NVS 缓存
  ├─ 余额：本仓库不抓取，只等外部写入 POST /api/balance → 存 NVS 缓存
  ├─ 每 5 秒：用当前时间 + 课表 + 天气 + 余额 + 电量/IP 生成画面
  │     └─ 算内容指纹（FNV-1a）：没变不刷；变了才让墨水屏整屏刷新（20~30 秒）
  └─ 长时间无课：显示待机图片；短按电源键唤醒
```

单独的任务 `state_task`（`main/main.c`）负责抓数据、算画面、刷屏；HTTP 服务 `web_server` 在另一个任务里接收网页请求，只读写 NVS 和状态快照。两边靠临界区变量和 `data_take_balance()` 一类的小接口传话。

## 2. 目录与模块

```
firmware/hueleaf/
  CMakeLists.txt / partitions.csv / sdkconfig.defaults
  main/
    main.c                  主循环：恢复时间 → 天气调度 → 画面 → 条件刷屏 → 待机
    ss_config.h             编译期配置：天气坐标、抓取周期、待机默认值
    standalone/
      schedule.c/h          课表 JSON 解析、当前周/今日/下一节课、待机计时
      weather.c/h           天气抓取（小米接口）与解析（含多条预警、降雨）
      scene.c/h             组装画面元素（矩形/线/文字）并逐列流式刷屏
      font.c/h + font.bin   点阵字库（SSF1 格式）读取与测宽
      store.c/h             NVS 读写（课表、余额缓存、天气缓存、待机设置）
      data.c/h              外部余额数据接口（解析 JSON、写 NVS、通知主循环）
      standby.c/h           待机图片分区读写与刷屏
      status.c/h            运行状态快照（/api/state）
    web_server/
      web_server.c          网页与 API 路由（内置官方上传页 + 配置页）
      www/index.html        首页（Vue 3，离线可用）：配网/文本/图片/设置
      www/config.html       配置页：状态、课表、待机、数据接口
      www/eink_pipeline.js  图片转六色点阵的前端处理
  server/                   PC 端预览与单元测试
    render.py               用 Pillow 按同样的布局渲染 PNG / 设备裸帧
    serve.py                本地 HTTP 服务（/version、/frame.raw、预览页）
    preview_states.py       各种状态的总览图
    test_render.py / test_preview_standalone.py   单元测试
    schedule.json / balance.json / weather.json / config.json   示例数据
  tools/
    gen_font.py             从 TTF/OTF 生成点阵字库 font.bin
    preview_standalone.py   在电脑上模拟设备端画面（复刻 scene.c）
    push_balance.py         把余额 JSON 推给设备
    fetch_weather.py        电脑端抓天气（调试用）
    fetch_schedule_api.py / import_schedule.py   从 Yunzai 课表插件导课表
  docs/WIRING.md            硬件参数、引脚与按键
```

## 3. 构建、测试与预览

```powershell
# 编译（先打开 ESP-IDF 5.5 PowerShell）
cd firmware\hueleaf
idf.py set-target esp32c5      # 只需第一次
idf.py build
idf.py -p COM5 flash
idf.py -p COM5 monitor         # 串口日志，Ctrl+] 退出

# PC 端测试（在仓库根目录）
pip install -r server/requirements.txt
python -m unittest discover -s server -p "test_*.py" -v

# 预览图（不接硬件也能看效果）
python server/render.py                 # server/preview.png
python tools/preview_standalone.py      # 模拟固件画面（读 font.bin）
```

改固件代码后先跑单测（改到 `scene.c` 布局逻辑时同步改 `preview_standalone.py` 并补测试），再上板看 `/config` 状态面板和串口日志。

## 4. 余额数据接口（核心扩展点）

设备不包含任何电费/校园卡抓取代码。任何能访问设备 IP 的程序都能把余额写进来：

### 4.1 `POST /api/balance`

- 请求体：JSON 对象，≤ 2047 字节，UTF-8
- 成功返回 `{"ok":true}`；失败返回 `{"ok":false,"error":"原因"}`
- 写入后保存在设备 NVS，下一轮（≤ 5 秒）更新画面并触发刷屏

| 字段 | 类型 | 说明 |
|---|---|---|
| `electricity.balance` | 数字 | 电费余额（元） |
| `electricity.updated` | 字符串 | 最后更新时间，`YYYY-MM-DDTHH:MM:SS`（本地时间，可省略，默认现在） |
| `meal_card.balance` | 数字 | 饭卡余额（元） |
| `meal_card.updated` | 字符串 | 同上 |
| `meal_card.today_spent` | 数字 | 今日饭卡消费（可选） |
| `meal_card.today_date` | 字符串 | `today_spent` 是哪天的，`MM/DD`（省略按今天） |
| `meal_card.last_amount` | 数字 | 最近一笔消费金额（可选） |
| `meal_card.last_time` / `last_date` | 字符串 | 最近一笔时间 `HH:MM` / 日期 `MM/DD` |

规则：

- `electricity`、`meal_card` 至少给一个；可以只推电费或只推饭卡。
- 对象里没给的字段保留设备上次的值（按段合并），不是整包覆盖。
- 数字字段必须是数字（不是字符串）；否则报错不写入。
- 设备画面只在 `today_date` 等于今天时显示「今日 ¥x」；`updated` 不是今天时，底部更新时间会变红并带日期。

### 4.2 `GET /api/balance`

返回设备当前保存的数据（格式同上，多 `"ok"` 和 `"has_data"`）：

```json
{
  "ok": true,
  "has_data": true,
  "electricity": {"balance": 83.28, "updated": "2026-09-14T08:00:00"},
  "meal_card": {
    "balance": 165.7, "updated": "2026-09-14T08:00:00",
    "today_spent": 12.5, "today_date": "09/14",
    "last_amount": 12.0, "last_time": "11:56", "last_date": "09/14"
  }
}
```

### 4.3 接入自己的数据源

**方式 A：局域网脚本定时推送（最简单）**

在电脑、树莓派或 NAS 上写一个小脚本，抓到你学校的电费/饭卡数据后拼成上面的 JSON，每 15 分钟调一次 `POST /api/balance`。仓库自带推送工具：

```powershell
python tools/push_balance.py --device 192.168.1.111 --file balance.json
python tools/push_balance.py --device 192.168.1.111 -d "{\"electricity\":{\"balance\":80.5}}"
python tools/push_balance.py --device 192.168.1.111 --get
```

**方式 B：直接写进固件**

在 `main/standalone/` 加自己的采集模块（复用一个任务或定时器），拿到数据后：

```c
#include "data.h"
#include "store.h"

ss_balance_t bal;
memset(&bal, 0, sizeof(bal));
if (store_load_balance(&bal)) {
    /* 保留上次的消费明细等；也可以全部重新赋值 */
}
bal.has_electricity = true;
bal.electricity = 83.28;
bal.updated = time(NULL);
if (store_save_balance(&bal)) {
    data_publish_balance(&bal);   /* 主循环下一轮取走并重绘 */
}
```

`data_publish_balance()` 只更新内存里的待处理数据，别忘了先 `store_save_balance()` 落盘（否则重启丢失）。`ss_balance_t` 定义在 `scene.h`。

## 5. HTTP 接口与网页

路由都在 `web_server.c` 的 `handlers[]` 里注册（`max_uri_handlers = 28`）。公开版本的路由：

| 路径 | 方法 | 用途 |
|---|---|---|
| `/` | GET | 首页（配网、文本刷屏、图片上传、设置） |
| `/config` | GET | 配置页 `www/config.html` |
| `/api/state` | GET | 运行状态 JSON |
| `/api/balance` | GET / POST | 读取 / 写入余额数据 |
| `/api/schedule` | GET / POST | 读取 / 上传课表 JSON（≤ 16384 字节） |
| `/api/schedule/reset` | POST | 恢复固件内置默认课表 |
| `/api/settings` | GET / POST | 待机阈值 `standby_idle_min`、唤醒保持 `standby_wake_min`、上课提醒提前量 `reminder_min`（0..180，0=关闭） |
| `/api/standby` | POST | 上传待机图片（172800 字节六色帧） |
| `/api/status` `/api/panel` `/api/job` `/api/frame` `/api/clear` `/api/charge` `/api/wifi/*` | — | 首页的配网、图片刷屏、充电设置等官方接口 |

`/api/state` 字段（`status.h` 的快照）：

| 字段 | 含义 |
|---|---|
| `wifi` / `ip` | Wi-Fi 是否已连上 / 当前 IP |
| `time_synced` / `time_synced_at` | 是否 SNTP 校时成功 / 时间 |
| `weather_ok` / `weather_at` / `weather_try_at` | 最近天气抓取是否成功 / 成功时间 / 尝试时间 |
| `balance_has_data` / `balance_ok` / `balance_at` / `balance_try_at` | 余额是否有数据 / 最近是否成功 / 成功时间 / 尝试时间 |
| `balance_error` / `token_bad` / `sid_bad` / `tgc_bad` | 余额最近失败原因（`network` / `token` / `sid` / `tgc`，正常为空） / 令牌、旧接口会话凭据、CAS 免密续期凭据是否被判定过期（新接口成功时 `balance_error` 为空，但后两个仍如实上报） |
| `flush_ok` / `flush_at` / `flush_count` | 刷屏是否成功 / 最近成功时间 / 次数 |
| `hash` | 最近一次刷屏的内容指纹（8 位十六进制） |
| `standby_active` / `standby_present` | 当前是否待机 / 是否上传过待机图 |
| `free_heap` / `min_heap` | 当前 / 历史最低剩余堆（字节） |

### 改网页

`config.html` 在 `CMakeLists.txt` 的 `EMBED_FILES` 里，编译时直接嵌进固件；改完重新 `idf.py build flash` 即可。它是纯静态 HTML + 原生 JS，无外部依赖，手机/电脑都能开。样式用 CSS 变量，自动跟随系统深浅色。

`index.html` 是官方首页的 Vue 单页应用，额外依赖只读的 `vue.global.prod.js` 和 `eink_pipeline.js`，同样是本地嵌入、离线可用。首页右上角「配置」按钮跳到 `/config`。

新增接口时：写好 `xxx_handler`，把它加进 `handlers[]`，同时把 `config.max_uri_handlers` 留足余量（当前 28，已用 22 条左右）。请求体读取参考 `schedule_post_handler`（有长度上限，别一次性 malloc 太大）。

## 6. 画面是怎么画出来的

- 屏幕：EPD037A02，480×720，六色：黑 0 / 白 1 / 黄 2 / 红 3 / 蓝 5 / 绿 6
- 帧缓冲：172800 字节，**列优先**，每字节高半字节是偶数行的颜色；由 `screen_driver_show_stream()` 回调逐块喂给驱动
- `scene.c` 里所有内容先变成元素列表（`rect` / `outline` / `line` / `text` / `fill` / `dfill`），再由 `scene_flush()` 按列合成裸帧
- 文本只能用 `font.bin` 里已有的字，缺字用 `?`
- **内容指纹** = 参与显示的元素与文字做 FNV-1a；顶栏「刷新 HH:MM」和上课进度条不参与，所以时间流逝不会每分钟触发全刷
- 电量是 15 分钟快照（按电源键时顺带更新），避免 1% 变化引发频繁全刷
- 颜色语义：红=需注意（正在上课/余额低/预警），蓝=信息，绿=正常，黄=预警底色；橙色预警用红+黄 4×4 Bayer 有序抖动（62.5% 红）+ 黑字 + 1px 白描边近似

改布局/加元素时：

1. 定位 `main/standalone/scene.c` 的 `scene_build()` 里的坐标，注意 480×720 边界和文字宽度（`font_text_width`）。
2. 同步修改 `tools/preview_standalone.py` 里的 `build_scene()`（Python 复刻），跑 `preview_standalone.py` 看效果。
3. 新文案需要的字要进 `tools/gen_font.py` 的 `FIXED_TEXTS` / `WEATHER_TEXTS`，否则大字显示 `?`。
4. 跑单测：`python -m unittest discover -s server -p "test_*.py"`。

## 7. 课表与字库

### 课表逻辑（`schedule.c`）

- 开机读 NVS 里网页上传的课表；没有就用固件内置的 `schedule_default.json`
- `term_start` 算当前第几周；`weeks` 不写=每周，写了就按周过滤
- 画面优先显示“正在上/即将上”的课，再列今天剩下的课；今天没课或上完了自动看之后最近的一天（显示「明天/周X」）
- 待机时长用 `schedule_minutes_to_next()`：正在上课返回 0，未来 7 天无课返回 -1

### 字库（`font.bin`，SSF1）

- 4 档字号：17 / 24 / 34 / 38（38px 是主课程名）
- 17/34/38：ASCII + 固定文案 + 天气文案 + **课表里出现过的字**；24：再额外包含 GB2312 一级 3755 个常用汉字
- 生成：`python tools/gen_font.py`（可 `--schedule`、`--out`、`--sizes`、`--no-sync`；默认自动找系统 Noto Sans SC / 微软雅黑，找不到会提示 `--font`）
- 网页上传课表时如果出现字库没有的字，会返回缺少字符列表；把这些课写进 `server/schedule.json` 重新 `gen_font.py` + 烧录即可补齐

## 8. 天气、待机与存储

- **天气**（`weather.c`）：`GET https://weatherapi.market.xiaomi.com/wtr-v3/weather/all`，参数含 `appKey`（公开常量）、经纬度（`ss_config.h` 的 `SS_WEATHER_LAT/LON`）、MD5 签名（参数按 key 升序拼接）。解析当前天气、高低温、未来降雨/雨停、生效预警（最多显示 4 条，按红>橙>黄>蓝排序）。接口是第三方非正式接口，可能变动。
- **待机**（`standby.c`）：待机图片放在独立 `standby` 分区（0x260000，192KB）：16 字节头（`SSBY` + 格式 + 长度 + 校验）+ 172800 字节六色帧。网页「图片」页上传时生成。
- **NVS 表**（namespace `statescreen`，分区 24KB）：

| 键 | 内容 |
|---|---|
| `balance` | 余额缓存 blob（v3） |
| `weather` | 天气缓存 blob（v5） |
| `schedule` | 网页上传的课表原文 |
| `sb_idle_min` / `sb_wake_min` | 待机阈值 / 唤醒保持分钟 |

- 分区表：`nvs` 24KB、`factory` 2.3MB、`standby` 192KB、`image_cache` 1MB（后两个给首页图片缓存、待机图用）

## 9. 调试小抄

- 串口：`idf.py -p COM5 monitor`，`app_main` 的 TAG 是 `statescreen`；刷屏、天气、余额都有 `ESP_LOGI/W/E` 日志
- 网页：`/config` 顶部状态卡片每 5 秒刷新；也可以直接 `curl http://设备IP/api/state`
- 模拟设备画面：`python tools/preview_standalone.py`
- 单独测天气接口：`python tools/fetch_weather.py --help`
- 堆不够时（无 PSRAM，总堆约 300KB）：别整页 malloc 大 HTML；响应体上限 64KB，字库/课表直接放 Flash 映射读取

## 10. 提交改动前

- 跑一遍 Python 单测
- 改过 C 代码要 `idf.py build` 通过
- 不要把个人课表、真实金额、凭据、`build/`、`sdkconfig` 提交上去（`.gitignore` 已忽略构建产物）
- 不要删除 `LICENSE`、`NOTICE`、`THIRD-PARTY-LICENSES.txt`；从上游示例复制新文件或修改上游文件时保留文件头的修改说明
- 新增的图片/字体注意版权；示例数据请用虚构内容
