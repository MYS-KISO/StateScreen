# 硬件说明：OSPTEK 彩叶 HueLeaf Base

一体化开发套件，**不需要自己接线**。这里记录硬件参数和开发时用得上的引脚表。

官方资料：
- 仓库：[osptek/devkit-hueleaf_base](https://github.com/osptek/devkit-hueleaf_base)（代码为 Apache-2.0；硬件资料与文档为 CC BY-NC-SA 4.0，本项目仅参考参数，未复制其文件；原理图 PDF 请到原仓库查看）
- 社区固件：[tankey33/ESP32-C5-display-epd-3.7inch-480x720](https://github.com/tankey33/ESP32-C5-display-epd-3.7inch-480x720)
- 3D 外壳：[makerworld 模型](https://makerworld.com.cn/zh/models/3128516-yu-ying-guang-dian-esp32c5xin-pian-3-7ying-cun-mo)

## 规格

| 项目 | 参数 |
|---|---|
| 主控 | ESP32-C5（ESP32-C5HF4），双核 RISC-V，HP 240MHz |
| 无线 | 双频 Wi-Fi 6，**2.4 / 5 GHz**，BT 5.2 + 802.15.4 |
| 屏幕 | EPD037A02，3.7″ 六色（黑/白/红/黄/蓝/绿），480×720 |
| 屏幕尺寸 | 58 × 85.64 × 0.9 mm，SPI 接口 |
| 电源管理 | AXP2101（0x34），充电最大 1000mA |
| 电池 | 500mAh 3.7V，带 NTC 检测 |
| RTC | PCF8563（0x51） |
| 加速度计 | MSA321（0x62） |
| 存储 | 4MB Flash + TF 卡槽 |
| 接口 | USB-C（原生 USB），复位/电源/BOOT 三键 |
| 整机厚度 | 约 8.5mm（3D 打印外壳） |
| 待机 | 官方深睡口径 30 天以上（当前固件未接入深睡，常驻运行） |

## 引脚分配

| 功能 | GPIO |
|---|---|
| SPI MOSI | 0 |
| SPI CLK | 1 |
| SPI MISO | 9（TF 卡用） |
| 墨水屏 CS | 5 |
| 墨水屏 DC | 6 |
| 墨水屏 RST | 7 |
| 墨水屏 BUSY | 8 |
| TF 卡 CS | 10 |
| I2C SDA | 2 |
| I2C SCL | 3 |
| 加速度计中断 | 4 |
| RTC 中断 | 23 |
| PMIC 中断 | 25 |
| BOOT 键 | 28（低电平有效） |

I2C 设备地址：AXP2101 `0x34`、PCF8563 `0x51`、MSA321 `0x62`。

## 按键

| 操作 | 行为 |
|---|---|
| 电源键短按（0.5 秒） | 开机 |
| 电源键长按（4 秒） | 关机 |
| 电源键单击 | 白屏 / 恢复切换 |
| **BOOT 单击** | **画面旋转 90°**（竖屏/横屏切换，官方/社区固件功能；本项目 `main.c` 未接入） |
| BOOT 长按 | 社区固件里是开临时 Wi-Fi 热点 |

首次配网热点 `Eink E6 3.7` 固定在 **2.4GHz 信道 6**（`wifi_mgr.h` 的 `WIFI_AP_CHANNEL`）。

## 开发方式

官方示例基于 **ESP-IDF**（不是 Arduino）：

```bash
cd examples/3.7einkDvb
idf.py build flash monitor
```

出厂固件也可以通过合并镜像恢复：

```bash
esptool.py --chip esp32c5 write_flash 0x0 examples/3.7einkDvb/firmware/3.7einkDvb_factory_0x0.bin
```

## 关于刷新速度

据官方示例说明，目前只开放了六色全局刷新（约 23 秒）；更多色阶以及局部刷新、快速刷新（约 2~3 秒）等功能暂未开放，以后续官方版本为准。本项目也只使用六色全局刷新。

社区固件也提到整屏刷新约 30 秒。

**结论：现在只能整屏六色刷新，一次 20~30 秒，屏幕会闪几下。** 所以刷新间隔要拉到 15 分钟以上，不适合做秒级仪表盘。

## 供电

- 平时用电池，500mAh 够撑数周（取决于刷新频率）
- 充电直接插 USB-C，AXP2101 会按 0.2C / 0.5C / 1C 档位充
- 配网热点默认是 **2.4GHz 信道 6**，手机或电脑都能连；配网时只扫描/连接 2.4G 热点

## 安全提醒

- 墨水屏是玻璃基板，别压
- 墨水屏**没有背光**，暗处看不见
- 6 色的实际观感比预览图淡，别期待手机屏幕那种鲜艳
