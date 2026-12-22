# -*- coding: utf-8 -*-
"""生成各种状态下的界面预览，并拼成一张总览图。

测试数据通过 render() 的参数注入，不会改写真实的 balance.json / weather.json。

用法：
    python preview_states.py

输出：
    server/states/*.png      每个状态的单张
    server/states/_overview.png   3 列总览
"""

from __future__ import annotations

from datetime import datetime
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

import render

OUT = render.BASE_DIR / "states"
OUT.mkdir(exist_ok=True)

# ---------------- 测试数据 ----------------

NORMAL_BAL = {
    "electricity": {"balance": 83.28, "updated": "2026-12-10T23:12:26"},
    "meal_card": {
        "balance": 165.70,
        "updated": "2026-12-10T23:12:26",
        "today_spent": 23.50,
        "last_amount": 12.00,
        "last_time": "11:56",
        "last_date": "12/10",
        "last_kind": "POS消费",
    },
}

LOW_BAL = {
    "electricity": {"balance": 5.60, "updated": "2026-12-10T23:12:26"},
    "meal_card": {
        "balance": 12.30,
        "updated": "2026-12-10T23:12:26",
        "today_spent": 23.50,
        "last_amount": 12.00,
        "last_time": "11:56",
        "last_date": "12/10",
        "last_kind": "POS消费",
    },
}

NORMAL_WEA = {
    "text": "晴",
    "temp": "18",
    "high": "20",
    "low": "10",
    "rain_in_hours": None,
    "rain_text": "",
    "alert": "",
}

RAIN_WEA = {
    "text": "多云",
    "temp": "17",
    "high": "19",
    "low": "12",
    "rain_in_hours": 3,
    "rain_text": "小雨",
    "alert": "",
    "updated": "2026-12-10T23:12:26",
}

ALERT_WEA = {
    "text": "阴",
    "temp": "15",
    "high": "17",
    "low": "9",
    "rain_in_hours": None,
    "rain_text": "",
    "alert": "大风蓝色预警",
    "updated": "2026-12-10T23:12:26",
}

# ---------------- 状态列表 ----------------

STATES = [
    ("01_正在上课", datetime(2026, 12, 10, 9, 5), NORMAL_BAL, NORMAL_WEA),
    ("02_即将上课", datetime(2026, 12, 10, 14, 35), NORMAL_BAL, NORMAL_WEA),
    ("03_下一节", datetime(2026, 12, 10, 10, 35), NORMAL_BAL, NORMAL_WEA),
    ("04_今日结束", datetime(2026, 12, 10, 17, 20), NORMAL_BAL, NORMAL_WEA),
    ("05_周末", datetime(2026, 12, 12, 11, 0), NORMAL_BAL, NORMAL_WEA),
    ("06_余额告急", datetime(2026, 12, 10, 9, 5), LOW_BAL, NORMAL_WEA),
    ("07_降水提醒", datetime(2026, 12, 10, 14, 35), NORMAL_BAL, RAIN_WEA),
    ("08_天气预警", datetime(2026, 12, 10, 14, 35), NORMAL_BAL, ALERT_WEA),
    ("09_无数据", datetime(2026, 12, 10, 9, 5), {}, {}),
]


def render_state(name: str, now: datetime, balance: dict, weather: dict) -> Path:
    """用注入的数据渲染预览，不改动任何真实数据文件。"""
    path = OUT / f"{name}.png"
    render.render(now, balance=balance, weather=weather).save(path)
    return path


def _font(size: int) -> ImageFont.FreeTypeFont:
    for candidate in render.FALLBACK_FONTS:
        if Path(candidate).exists():
            return ImageFont.truetype(candidate, size)
    raise RuntimeError("找不到字体")


def montage(names: list[str], target: Path, cols: int = 3, thumb_width: int = 240) -> None:
    thumbs = []
    for name in names:
        img = Image.open(OUT / f"{name}.png").convert("RGB")
        height = int(img.height * thumb_width / img.width)
        thumbs.append(img.resize((thumb_width, height), Image.LANCZOS))

    thumb_h = thumbs[0].height
    label_h = 34
    rows = (len(thumbs) + cols - 1) // cols
    gap = 14
    margin = 16

    width = margin * 2 + cols * thumb_width + (cols - 1) * gap
    height = margin * 2 + rows * (thumb_h + label_h) + (rows - 1) * gap

    canvas = Image.new("RGB", (width, height), (245, 245, 245))
    draw = ImageDraw.Draw(canvas)
    title_font = _font(20)

    for index, (name, thumb) in enumerate(zip(names, thumbs)):
        row, col = divmod(index, cols)
        x = margin + col * (thumb_width + gap)
        y = margin + row * (thumb_h + label_h + gap)
        draw.text((x, y), name.split("_", 1)[1], font=title_font, fill=(40, 40, 40))
        canvas.paste(thumb, (x, y + label_h))

    canvas.save(target)


def main() -> None:
    names = []
    for name, now, balance, weather in STATES:
        path = render_state(name, now, balance, weather)
        print(f"生成 {path.name}")
        names.append(name)

    overview = OUT / "_overview.png"
    montage(names, overview)
    print(f"\n总览图: {overview}")


if __name__ == "__main__":
    main()
