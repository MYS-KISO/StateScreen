# StateScreen

### ⚠️本项目完全由Deepseek生成，代码未经人工审计，是否使用请自行抉择。

一块放在桌上的墨水屏小屏：显示**下一节课 / 今日课程**、**天气与预警**、**电费与饭卡余额**、**电量与 IP**。配好网后自己运行，不用电脑常开。

> 示例画面（数据为虚构演示）：
>
> ```
> ┌──────────────────────────┐
> │ 9月14日 周一   刷新 08:12 │
> ├──────────────────────────┤
> │ 多云 18℃         IP ...   │
> │ 最高 21 / 最低 13         │
> ├──────────────────────────┤
> │ 即将开始                  │
> │ 线性代数                  │
> │ 10:15 - 11:50             │
> │ 教二 305                  │
> ├──────────────────────────┤
> │ 今日其余课程              │
> │ 14:00  通用学术英语        │
> │        人文楼 105          │
> ├──────────────────────────┤
> │ 电费 ¥83.28              │
> │ 饭卡 ¥165.70             │
> └──────────────────────────┘
> ```

屏幕刷新一次要 20~30 秒（六色墨水屏的特性），所以它是“信息板”，不是秒表。内容没变就不会刷屏，比较省电。

颜色有含义：**红** = 需要马上注意（正在上课、余额偏低、天气预警）；**蓝** = 提示信息（天气、时间）；**绿** = 状态正常；**黄** = 天气黄色预警底色。

---

## 你需要什么

| 项目 | 说明 |
|---|---|
| 开发板 | OSPTEK 彩叶 **HueLeaf Base**（ESP32-C5 + 3.7″ 六色墨水屏 480×720 + 4MB Flash + 电池） |
| 线材 | USB-C 数据线（能传数据，不只是充电线） |
| 电脑 | Windows / macOS / Linux 都行 |
| 网络 | 一个能直接上网的 2.4G 或 5G Wi-Fi（**配网热点是 2.4GHz**，配网时只扫描/连接 2.4G 热点） |
| 软件 | ESP-IDF **5.5.x**（不是 Arduino）、Python 3.10+ |

---

## 安装（第一次）

### 1. 装好 ESP-IDF 和 Python 依赖

1. 按乐鑫官网教程安装 **ESP-IDF v5.5.x**：<https://docs.espressif.com/projects/esp-idf/zh_CN/latest/esp32c5/get-started/index.html>
   - Windows 推荐用离线安装包（ESP-IDF Tools Installer），装完开始菜单里会有 **ESP-IDF 5.5 PowerShell**。
   - 下面的编译命令都在这个 PowerShell 里跑。
2. 装 PC 端预览/工具用的 Python 包：

```powershell
pip install -r server/requirements.txt
```

### 2. 准备课表

仓库自带一份**虚构的示例课表** `server/schedule.json`，照着改成自己的即可：

| 字段 | 意思 |
|---|---|
| `term_start` | 开学第一天，`YYYY-MM-DD` |
| `courses[].day` | 1=周一 … 7=周日 |
| `start` / `end` | 上课、下课时间，`HH:MM`（24 小时制） |
| `name` / `room` / `teacher` | 课程名、教室、老师（后两项可留空） |
| `weeks` | 第几周上这门课，如 `[1,3,5]`；不写表示每周都上 |

改完运行下面这条，生成屏幕用的点阵字库，并把课表同步进固件：

```powershell
python tools/gen_font.py
```

> 字库就是“屏幕能显示的字”。默认会自动找系统里的中文字体；找不到就手动指定：
> `python tools/gen_font.py --font C:/Path/To/NotoSansSC-VF.ttf`（思源黑体 Noto Sans SC，SIL OFL 免费）。

### 3. 编译并烧录固件

用 USB-C 线把板子连到电脑，然后：

```powershell
cd firmware\hueleaf
idf.py set-target esp32c5
idf.py build
idf.py -p COM5 flash
```

- `COM5` 换成你的串口：Windows 在「设备管理器 → 端口」里看，一般叫 **USB 串行设备 (COMx)**；macOS 类似 `/dev/cu.usbmodem*`，Linux 类似 `/dev/ttyACM0`。
- 如果一直连不上，按住板子上的 **BOOT** 键再插 USB（或按一下 RST），然后重新执行 `flash`。
- 想串口看日志：`idf.py -p COM5 monitor`，按 `Ctrl+]` 退出。

> 改完课表后，如果想让默认课表跟着变：重新跑一次 `python tools/gen_font.py`，再 `idf.py build flash`。

### 4. 首次配网

1. 手机连热点 **`Eink E6 3.7`**（无密码，**2.4GHz 信道 6**）。
2. 浏览器打开 `http://192.168.4.1`。
3. 在「网络」页扫描 Wi-Fi 或手动填名称和密码，点连接。
4. 连上后热点会自动关闭，手机改连同一个 Wi-Fi，去路由器里看设备 IP（或看屏幕右上角）。
5. 浏览器打开 `http://设备IP/` 开始使用。以后换 Wi-Fi 也是回这个页面的「网络」页。

> 设备要能直接上外网。**需要网页登录的校园网用不了**（设备没有浏览器），请用自己拉的路由器或手机热点。
> 连上的一瞬间手机页面可能提示“提交失败”，这是正常的——设备把配网热点关掉了。

### 5. 打开配置页

浏览器打开 `http://设备IP/config`，可以：

- 看设备运行状态（网络、校时、天气、余额数据、刷屏、内存、待机）
- 上传或修改课表、恢复默认课表
- 设置自动待机
- 查看/测试余额数据接口

待机图片在首页的「图片」页上传后，点「设为待机图片」。

---

## 日常使用

- **自动刷新**：设备每 5 秒算一次画面内容，只有内容变了才刷屏；天气默认每 15 分钟更新一次，失败 60 秒后重试。断网时会用 RTC 时钟和上次缓存继续显示。
- **生活屏**：今天剩余时间和明天都没课时自动显示。短按 BOOT 可切到另一页，刷完 3 分钟后自动返回，再按一次也能返回。运行时显示未来 6 小时、3 天预报和预警。用 `python tools/preview_forecast.py` 查看模拟布局。
- **消费趋势**：通过余额接口推送数据后，设备按日记录。电费按相邻日期最后一次余额的差额估算，检测到充值或缺数据时留空。饭卡使用每天最后收到的当日消费额。七天数据齐全才显示合计。
- **课间待机**：今天还有课且距下一节课至少 180 分钟时可显示已上传的待机图片，下课后先保留主画面 15 分钟。短按电源键唤醒。可在 `/config` 把阈值设为 0 关闭。
- **上课提醒**：距下一节课 ≤ 25 分钟时，主画面反色显示「即将开始」；提前分钟数可在 `/config` 的「待机设置」里改（0 表示关闭提醒）。
- **顶栏时间**：右上角「刷新 HH:MM」是上一次刷屏的时间，不是实时钟。
- **余额显示**：有数据时显示电费/饭卡金额；底部会显示「今日消费 / 最近一笔 / 更新 HH:MM」。如果数据不是今天更新的，时间会变红并带日期，提醒你数据旧了。
- **建议插电用**：500mAh 电池常开 Wi-Fi + 频繁刷屏撑不太久，放桌上长期用请插 USB。

---

## 电费 / 饭卡余额数据

**本仓库不包含**任何学校校园卡、电费的抓取代码（这类接口通常还涉及个人隐私）。设备只负责**显示**余额，数据由你通过接口写入：

```powershell
# 把 JSON 推给设备（格式见下方，或直接看 server/balance.json）
python tools/push_balance.py --device 192.168.1.111 --file server/balance.json
```

也可以自己发 HTTP 请求（`POST /api/balance`）：

```powershell
curl -X POST http://192.168.1.111/api/balance -H "Content-Type: application/json" -d "{\"electricity\":{\"balance\":83.28},\"meal_card\":{\"balance\":165.70,\"today_spent\":12.5,\"today_date\":\"09/14\",\"last_amount\":12.0,\"last_time\":\"11:56\",\"last_date\":\"09/14\"}}"
```

- 金额单位是元，字段都可省略；没传的字段保留设备上次的值。
- 写入后保存在设备本地（掉电不丢），几秒内自动重绘。
- 接口细节、字段表、怎么接自己的脚本，见 **[README.dev.md](README.dev.md)** 的数据接口章节。
- 没有数据时屏幕显示「电费 — / 饭卡 —」，其它功能不受影响。

---

## 常见问题

**Q：`idf.py` 不是内部或外部命令？**
用的是普通 PowerShell。请打开开始菜单里的 **ESP-IDF 5.5 PowerShell**。

**Q：找不到串口 / 烧录失败？**
确认用的是数据线；按住 **BOOT** 再插线后重试；换一个 USB 口；Windows 设备管理器里看有没有黄色感叹号（缺驱动就装 CP210x/CH343 或乐鑫 USB 驱动，本板原生 USB 一般免驱）。

**Q：手机搜不到配网热点 `Eink E6 3.7`？**
热点是 **2.4GHz** 的，手机或电脑都能搜到；也可以在首页「网络」页手动输入 Wi-Fi 名字和密码。同名双频路由器请选 2.4G 那条（配网热点占用 2.4G 射频，ESP32-C5 单射频不能同时 AP 2.4G + STA 5G；配网完成后普通连接 2.4G/5G 都支持）。

**Q：连上 Wi-Fi 但没网？**
多半是校园网需要网页认证，设备做不了。请换一个能直接上网的路由器/热点。路由器如果是 2.4G/5G 同名，建议设备连 5G 或 2.4G 单独的名字。

**Q：屏幕上有字显示成 `?`？**
字库里没有这个字。把课表保存时页面会提示缺了哪些字：把课表写进 `server/schedule.json` 后重新 `python tools/gen_font.py`，再 `idf.py build flash` 即可；24px 正文自带常用汉字，17/34/38px 大字只包含课表里出现过的字。

**Q：课表改了但屏幕没变？**
网页上传保存会立即生效；改仓库里的 `server/schedule.json` 后必须重新 `gen_font.py` 并烧录。另外看 `/config` 的状态面板确认设备有没有正常刷屏。

**Q：天气不对 / 想换城市？**
改 `firmware/hueleaf/main/ss_config.h` 里的 `SS_WEATHER_LAT` / `SS_WEATHER_LON`（默认上海），重新编译烧录。时间默认用 `ntp.aliyun.com` 校时。

**Q：屏幕刷新好慢，还会闪几下？**
正常。六色墨水屏整屏刷新一次 20~30 秒，所以别拿它当秒表。

**Q：设备网页要不要设密码？**
没有鉴权，只在个人内网用，不要在公共 Wi-Fi 下开放。详见 `docs/WIRING.md` 的硬件说明与安全提醒。

**Q：开机后屏幕一直不更新？**
看 `/config` 最上面的状态卡片，或 `idf.py monitor` 看串口日志。常见原因：没联网、还没校时、在待机状态（短按电源键唤醒）。

---

## 目录说明（先看这些）

```
firmware/hueleaf/        独立运行的固件（ESP-IDF 工程）
server/                  PC 端预览与测试（render.py 生成效果图）
tools/                   课表/字库/天气/推送余额等小工具
docs/WIRING.md           硬件参数与引脚
README.dev.md            二次开发指南：架构、数据接口、改画面、调试
```

`server/preview.png`、`server/preview_standalone*.png` 是用示例数据生成的预览图。没有硬件时可以先跑 `python server/render.py` 看效果。

---

## 致谢与说明

- 硬件：OSPTEK 彩叶 HueLeaf Base 开发套件。固件基于官方示例 [osptek/devkit-hueleaf_base](https://github.com/osptek/devkit-hueleaf_base) 的 `examples/3.7einkDvb`（Apache-2.0）修改而来；上游硬件资料与文档另有 CC BY-NC-SA 4.0 授权，本项目未包含。
- 依赖：ESP-IDF（Apache-2.0）、首页离线脚本 Vue（MIT）、固件内置 cJSON（MIT，经 ESP-IDF）、Pillow（HPND）；字库由 Noto Sans SC（SIL OFL 1.1）生成。
- 天气数据来自公开天气页面接口，仅供个人学习使用。
- **许可证**：本项目采用 [Apache License 2.0](LICENSE)。可以自由使用、修改、分发（包括商用），请保留 [LICENSE](LICENSE)、[NOTICE](NOTICE) 和 [THIRD-PARTY-LICENSES.txt](THIRD-PARTY-LICENSES.txt)。
