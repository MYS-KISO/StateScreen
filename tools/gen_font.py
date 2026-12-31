# -*- coding: utf-8 -*-
"""生成设备端点阵字库 font.bin，并同步默认课表到固件。

独立版固件（不依赖电脑）在设备端用点阵字库渲染 480×720 六色画面。
本脚本从系统字体生成 17/24/34/38 四档点阵字库并嵌入固件（38px 用于主课程名）。

字库格式（小端序）：
  文件头  "SSF1" + 1 字节字体档数 + 3 字节保留
  每档    size(1) cell_w(1) cell_h(1) row_bytes(1) count(2 LE) reserved(2)
          count × uint32 码点（升序）
          count × uint8 advance（像素）
          count × cell_h × row_bytes 位图（每行 MSB 在左，逐字逐行）

字符集：
  17px / 34px / 38px：固定文案 + 课表字符 + 天气文案 + ASCII + 常用符号
  24px       ：上述字符 + GB2312 一级汉字（3755 字）

用法：
  python tools/gen_font.py
  python tools/gen_font.py --font C:/Windows/Fonts/NotoSansSC-VF.ttf
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

BASE_DIR = Path(__file__).resolve().parent
ROOT = BASE_DIR.parent
DEFAULT_SCHEDULE = ROOT / "server" / "schedule.json"
OUT_FONT = ROOT / "firmware" / "hueleaf" / "main" / "standalone" / "font.bin"
OUT_SCHEDULE = ROOT / "firmware" / "hueleaf" / "main" / "standalone" / "schedule_default.json"

FONT_CANDIDATES = [
    r"C:\Windows\Fonts\NotoSansSC-VF.ttf",
    r"C:\Windows\Fonts\NotoSansSC-Bold.otf",
    r"C:\Windows\Fonts\msyhbd.ttc",
    r"C:\Windows\Fonts\msyh.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
]

# 必须与固件 C 代码里的固定文案保持一致。
# 24px 有 GB2312 一级兜底；17px / 34px / 38px 只包含这里的字符 + 课表字符 + 天气文案。
FIXED_TEXTS = [
    "月", "日", "周", "一二三四五六日",
    "刷新", "更新", "电量", "暂无课程", "近期没有排课",
    "可在设备网页或课表中添加", "课表为空",
    "最高", "最低", "天气未接入", "天气预警",
    "即将开始", "上课", "正在上", "下课", "下一节", "明天",
    "今日其余课程", "明日其余课程", "其余课程", "其余", "今天没有更多课了", "只排了这一节", "课程",
    "近7日共", "昨日", "电费", "饭卡", "余额未接入", "今日", "最近", "未知", "小时", "后", "停",
    # 预警常见字（接口返回的动态预警文字需要）
    "预警蓝色黄色橙色红色大风暴雨雷电降温台风寒潮高温干旱雾霾沙尘暴冰雹霜冻道路结冰",
    # 符号与中文标点
    "℃¥▲·—…，。：；（）《》“”‘’！？、×",
]

WEATHER_TEXTS = [
    "晴", "多云", "阴", "阵雨", "雷阵雨", "雷阵雨伴冰雹", "雨夹雪", "小雨", "中雨", "大雨",
    "暴雨", "大暴雨", "特大暴雨", "阵雪", "小雪", "中雪", "大雪", "暴雪", "雾", "冻雨",
    "沙尘暴", "小到中雨", "中到大雨", "大到暴雨", "暴雨到大暴雨", "大暴雨到特大暴雨",
    "小到中雪", "中到大雪", "大到暴雪", "浮尘", "扬沙", "强沙尘暴", "浓雾", "强浓雾",
    "中度霾", "重度霾", "严重霾", "大雾", "特强浓雾", "轻雾", "龙卷风", "弱高吹雪",
    "霾", "雨", "雪",
]


def gb2312_level1() -> list[str]:
    """GB2312 一级汉字（3755 个）。"""
    chars: list[str] = []
    for hi in range(0xB0, 0xD8):
        for lo in range(0xA1, 0xFF):
            try:
                chars.append(bytes([hi, lo]).decode("gb2312"))
            except UnicodeDecodeError:
                continue
    return chars


def load_schedule_chars(schedule_path: Path) -> set[str]:
    data = json.loads(schedule_path.read_text(encoding="utf-8"))
    chars: set[str] = set()
    for course in data.get("courses") or []:
        for key in ("name", "room", "teacher"):
            chars.update(course.get(key) or "")
    return chars


def find_font_family(configured: str | None) -> str:
    if configured and Path(configured).exists():
        return configured
    for candidate in FONT_CANDIDATES:
        if Path(candidate).exists():
            return candidate
    raise SystemExit("找不到可用的中文字体，请用 --font 指定 TTF/OTF/TTC 路径")


def load_font(font_path: str, size: int) -> ImageFont.FreeTypeFont:
    font = ImageFont.truetype(font_path, size)
    try:
        names = font.get_variation_names()
        for want in ("Bold", "Medium"):
            for name in names:
                text = name.decode() if isinstance(name, bytes) else name
                if text == want:
                    font.set_variation_by_name(name)
                    break
            else:
                continue
            break
    except Exception:  # noqa: BLE001  非可变字体没有 variation
        pass
    return font


def render_glyph(font, ch: str, cell_w: int, cell_h: int, row_bytes: int):
    img = Image.new("L", (cell_w, cell_h), 0)
    draw = ImageDraw.Draw(img)
    draw.text((0, 0), ch, font=font, fill=255)
    px = img.load()
    rows = bytearray()
    for y in range(cell_h):
        row = bytearray(row_bytes)
        for x in range(cell_w):
            if px[x, y] > 120:
                row[x >> 3] |= 1 << (7 - (x & 7))
        rows.extend(row)
    advance = max(1, min(255, int(round(font.getlength(ch)))))
    return advance, bytes(rows)


def build_charset(sizes: list[int], schedule_chars: set[str]) -> dict[int, list[str]]:
    base: set[str] = set(chr(i) for i in range(32, 127))
    for text in FIXED_TEXTS:
        base.update(text)
    for text in WEATHER_TEXTS:
        base.update(text)
    base.update(schedule_chars)

    full = set(base)
    full.update(gb2312_level1())

    result = {}
    for size in sizes:
        chars = full if size == 24 else base
        result[size] = sorted(chars, key=ord)
    return result


def build_font_bin(font_path: str, sizes: list[int], charset: dict[int, list[str]]) -> bytes:
    out = bytearray(b"SSF1" + bytes([len(sizes)]) + b"\0\0\0")
    for size in sizes:
        chars = charset[size]
        cell_w = size + 2
        cell_h = size + 6
        row_bytes = (cell_w + 7) // 8
        font = load_font(font_path, size)

        advances = bytearray()
        bitmaps = bytearray()
        for ch in chars:
            advance, glyph = render_glyph(font, ch, cell_w, cell_h, row_bytes)
            advances.append(advance)
            bitmaps.extend(glyph)

        out.extend(struct.pack("<BBBBHH", size, cell_w, cell_h, row_bytes, len(chars), 0))
        for ch in chars:
            out.extend(struct.pack("<I", ord(ch)))
        out.extend(advances)
        out.extend(bitmaps)
        print(
            f"  {size}px: {len(chars)} 字, {cell_w}x{cell_h}, "
            f"位图 {len(bitmaps)} 字节"
        )
    return bytes(out)


def main() -> None:
    parser = argparse.ArgumentParser(description="生成设备端点阵字库 font.bin")
    parser.add_argument("--font", default=None, help="字体文件路径（默认自动探测）")
    parser.add_argument("--schedule", default=str(DEFAULT_SCHEDULE), help="课表 JSON 路径")
    parser.add_argument("--out", default=str(OUT_FONT), help="输出 font.bin 路径")
    parser.add_argument("--sizes", default="17,24,34,38", help="字号列表，逗号分隔")
    parser.add_argument("--no-sync", action="store_true", help="不同步课表到固件目录")
    args = parser.parse_args()

    sizes = [int(x) for x in args.sizes.split(",") if x.strip()]
    if 24 not in sizes:
        print("提示：24px 负责正文常用字全量，当前字号列表没有 24，按需子集生成。")

    font_path = find_font_family(args.font)
    schedule_path = Path(args.schedule)
    schedule_chars = load_schedule_chars(schedule_path)

    print(f"字体: {font_path}")
    print(f"课表字符数: {len(schedule_chars)}")
    charset = build_charset(sizes, schedule_chars)
    data = build_font_bin(font_path, sizes, charset)

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(data)
    print(f"已写入 {out_path}（{len(data)} 字节）")

    if not args.no_sync:
        OUT_SCHEDULE.write_bytes(schedule_path.read_bytes())
        print(f"已同步课表到 {OUT_SCHEDULE}")


if __name__ == "__main__":
    sys.exit(main())
