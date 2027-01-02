# -*- coding: utf-8 -*-
"""在电脑上模拟独立版固件的画面（读取 font.bin + 课表，按 scene.c 的布局渲染）。

这个工具只用于开发预览：把 C 端的 scene_build 逻辑用 Python 复刻一遍，
方便在没有硬件 / 没装 ESP-IDF 时检查字库、坐标、颜色和排版。

用法：
    python tools/preview_standalone.py
输出：
    server/preview_standalone.png         当前时间 + 真实 weather.json
    server/preview_standalone_states.png  四个示例状态拼图（正在上课/即将上课/预警/余额过期）
"""

from __future__ import annotations

import json
import struct
from datetime import datetime, timedelta
from pathlib import Path

from PIL import Image, ImageDraw

BASE_DIR = Path(__file__).resolve().parent
ROOT = BASE_DIR.parent
FONT_PATH = ROOT / "firmware" / "hueleaf" / "main" / "standalone" / "font.bin"
SCHEDULE_PATH = ROOT / "firmware" / "hueleaf" / "main" / "standalone" / "schedule_default.json"
WEATHER_PATH = ROOT / "server" / "weather.json"
OUT_MAIN = ROOT / "server" / "preview_standalone.png"
OUT_STATES = ROOT / "server" / "preview_standalone_states.png"

W, H = 480, 720
COLOR_RGB = {
    0: (0, 0, 0),
    1: (255, 255, 255),
    2: (238, 198, 0),
    3: (196, 30, 30),
    5: (44, 92, 158),
    6: (36, 128, 72),
}
BLACK, WHITE, YELLOW, RED, BLUE, GREEN = 0, 1, 2, 3, 5, 6


class Font:
    def __init__(self, size, cell_w, cell_h, row_bytes, codepoints, advances, bitmaps):
        self.size = size
        self.cell_w = cell_w
        self.cell_h = cell_h
        self.row_bytes = row_bytes
        self.codepoints = codepoints
        self.index = {cp: i for i, cp in enumerate(codepoints)}
        self.advances = advances
        self.bitmaps = bitmaps

    def glyph_index(self, ch: str) -> int:
        return self.index.get(ord(ch), self.index.get(ord("?"), -1))

    def advance(self, ch: str) -> int:
        idx = self.glyph_index(ch)
        return self.advances[idx] if idx >= 0 else self.size // 2

    def width(self, text: str) -> int:
        return sum(self.advance(ch) for ch in text)

    def pixel(self, idx: int, gx: int, gy: int) -> bool:
        if idx < 0 or gx < 0 or gx >= self.cell_w or gy < 0 or gy >= self.cell_h:
            return False
        off = (idx * self.cell_h + gy) * self.row_bytes + (gx >> 3)
        return bool(self.bitmaps[off] & (0x80 >> (gx & 7)))

    def draw(self, buf: bytearray, x: int, y: int, text: str, color: int) -> None:
        pen = x
        for ch in text:
            idx = self.glyph_index(ch)
            adv = self.advance(ch)
            if idx >= 0:
                for gy in range(self.cell_h):
                    py = y + gy
                    if py < 0 or py >= H:
                        continue
                    row = py * W
                    for gx in range(self.cell_w):
                        px = pen + gx
                        if 0 <= px < W and self.pixel(idx, gx, gy):
                            buf[row + px] = color
            pen += adv
            if pen >= W:
                break


def load_fonts(path: Path) -> dict[int, Font]:
    data = path.read_bytes()
    if data[:4] != b"SSF1":
        raise SystemExit("font.bin 格式不正确")
    count = data[4]
    pos = 8
    fonts: dict[int, Font] = {}
    for _ in range(count):
        size, cell_w, cell_h, row_bytes, n, _res = struct.unpack_from("<BBBBHH", data, pos)
        pos += 8
        cps = list(struct.unpack_from(f"<{n}I", data, pos))
        pos += 4 * n
        advs = list(data[pos:pos + n])
        pos += n
        glyph_bytes = cell_h * row_bytes
        bitmaps = data[pos:pos + glyph_bytes * n]
        pos += glyph_bytes * n
        fonts[size] = Font(size, cell_w, cell_h, row_bytes, cps, advs, bitmaps)
    return fonts


def fit_text(font: Font, text: str, max_w: int) -> str:
    if font.width(text) <= max_w:
        return text
    ell = "…"
    ew = font.width(ell)
    width = 0
    out = []
    for ch in text:
        adv = font.advance(ch)
        if width + adv + ew > max_w:
            break
        width += adv
        out.append(ch)
    return "".join(out) + ell


class Scene:
    def __init__(self, fonts: dict[int, Font]):
        self.fonts = fonts
        self.elems: list[tuple] = []

    def fill(self, x0, y0, x1, y1, color):
        self.elems.append(("fill", x0, y0, x1, y1, color))

    def dither_fill(self, x0, y0, x1, y1, color_a, color_b):
        """两种墨色 4×4 Bayer 有序抖动混色（如红+黄≈橙）。"""
        self.elems.append(("dfill", x0, y0, x1, y1, color_a, color_b))

    def round_fill(self, x0, y0, x1, y1, color, radius):
        """圆角矩形填充（radius >= 高度一半时是两端半圆的胶囊）。"""
        self.elems.append(("rfill", x0, y0, x1, y1, color, radius))

    def round_dither_fill(self, x0, y0, x1, y1, color_a, color_b, radius):
        """圆角 4×4 Bayer 有序抖动混色底纹（红+黄≈橙，与固件一致）。"""
        self.elems.append(("rdfill", x0, y0, x1, y1, color_a, color_b, radius))

    def round_outline(self, x0, y0, x1, y1, color, thickness, radius):
        self.elems.append(("routline", x0, y0, x1, y1, color, thickness, radius))

    def outline(self, x0, y0, x1, y1, color, thickness=1):
        self.elems.append(("outline", x0, y0, x1, y1, color, thickness))

    def line(self, x0, x1, y, thickness, color):
        self.elems.append(("line", x0, x1, y, thickness, color))

    def text(self, x, y, size, color, align, text, halo=None):
        font = self.fonts.get(size)
        if font is None or not text:
            return
        if align == 1:
            x -= font.width(text) // 2
        elif align == 2:
            x -= font.width(text)
        if halo is not None:
            # 文字外描边（1px，四邻域），先画描边再画正文
            self.elems.append(("halo", x, y, size, halo, text))
        self.elems.append(("text", x, y, size, color, text))

    def render(self) -> Image.Image:
        buf = bytearray([WHITE]) * (W * H)
        for e in self.elems:
            kind = e[0]
            if kind == "fill":
                _, x0, y0, x1, y1, color = e
                x0 = max(0, x0)
                x1 = min(W - 1, x1)
                y0 = max(0, y0)
                y1 = min(H - 1, y1)
                for y in range(y0, y1 + 1):
                    start = y * W
                    for x in range(x0, x1 + 1):
                        buf[start + x] = color
            elif kind == "dfill":
                _, x0, y0, x1, y1, c1, c2 = e
                for y in range(max(0, y0), min(H - 1, y1) + 1):
                    row = y * W
                    for x in range(max(0, x0), min(W - 1, x1) + 1):
                        buf[row + x] = c1 if orange_mask_red(x, y, x0, y0) else c2
            elif kind in ("rfill", "rdfill", "routline"):
                if kind == "routline":
                    _, x0, y0, x1, y1, color, t, radius = e
                elif kind == "rfill":
                    _, x0, y0, x1, y1, color, radius = e
                else:
                    _, x0, y0, x1, y1, c1, c2, radius = e
                r = max(0, min(int(radius), (x1 - x0 + 1) // 2, (y1 - y0 + 1) // 2))

                def _inside(px, py, rx0, ry0, rx1, ry1, rr):
                    if px < rx0 or px > rx1 or py < ry0 or py > ry1:
                        return False
                    if rr <= 0:
                        return True
                    cx = min(max(px, rx0 + rr), rx1 - rr)
                    cy = min(max(py, ry0 + rr), ry1 - rr)
                    return (px - cx) ** 2 + (py - cy) ** 2 <= rr * rr

                for y in range(max(0, y0), min(H - 1, y1) + 1):
                    row = y * W
                    for x in range(max(0, x0), min(W - 1, x1) + 1):
                        if kind == "routline":
                            if _inside(x, y, x0, y0, x1, y1, r) and not _inside(
                                    x, y, x0 + t, y0 + t, x1 - t, y1 - t, max(0, r - t)):
                                buf[row + x] = color
                        elif _inside(x, y, x0, y0, x1, y1, r):
                            if kind == "rfill":
                                buf[row + x] = color
                            else:
                                buf[row + x] = c1 if orange_mask_red(x, y, x0, y0) else c2
            elif kind == "outline":
                _, x0, y0, x1, y1, color, t = e
                for k in range(t):
                    for x in range(max(0, x0), min(W - 1, x1) + 1):
                        for y in (y0 + k, y1 - k):
                            if 0 <= y < H:
                                buf[y * W + x] = color
                    for y in range(max(0, y0), min(H - 1, y1) + 1):
                        for x in (x0 + k, x1 - k):
                            if 0 <= x < W:
                                buf[y * W + x] = color
            elif kind == "line":
                _, x0, x1, y, t, color = e
                for k in range(t):
                    yy = y + k
                    if 0 <= yy < H:
                        for x in range(max(0, x0), min(W - 1, x1) + 1):
                            buf[yy * W + x] = color
            elif kind == "halo":
                _, x, y, size, color, text = e
                font = self.fonts[size]
                pen = x
                for ch in text:
                    idx = font.glyph_index(ch)
                    adv = font.advance(ch)
                    if idx >= 0:
                        for gy in range(font.cell_h):
                            py = y + gy
                            if py < 0 or py >= H:
                                continue
                            row = py * W
                            for gx in range(font.cell_w):
                                if font.pixel(idx, gx, gy):
                                    continue
                                for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                                    nx, ny = gx + dx, gy + dy
                                    if (0 <= nx < font.cell_w and 0 <= ny < font.cell_h
                                            and font.pixel(idx, nx, ny)):
                                        px = pen + gx
                                        if 0 <= px < W:
                                            buf[row + px] = color
                                        break
                    pen += adv
            elif kind == "text":
                _, x, y, size, color, text = e
                self.fonts[size].draw(buf, x, y, text, color)

        img = Image.new("RGB", (W, H))
        pixels = img.load()
        for y in range(H):
            row = y * W
            for x in range(W):
                pixels[x, y] = COLOR_RGB[buf[row + x]]
        return img


# ---------------- 课表逻辑（与 C 端 schedule.c 一致） ----------------

def days_from_civil(y, m, d):
    y -= m <= 2
    era = (y if y >= 0 else y - 399) // 400
    yoe = y - era * 400
    doy = (153 * (m + (-3 if m > 2 else 9)) + 2) // 5 + d - 1
    doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
    return era * 146097 + doe - 719468


def civil_from_days(days):
    z = days + 719468
    era = (z if z >= 0 else z - 146096) // 146097
    doe = z - era * 146097
    yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
    yy = yoe + era * 400
    doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
    mp = (5 * doy + 2) // 153
    dd = doy - (153 * mp + 2) // 5 + 1
    mm = mp + (3 if mp < 10 else -9)
    return yy + (1 if mm <= 2 else 0), mm, dd


def weekday_from_days(days):
    return (days + 3) % 7 + 1


def minutes(hhmm):
    try:
        h, m = hhmm.split(":")
        return int(h) * 60 + int(m)
    except Exception:
        return 0


def course_in_week(course, week, week_valid):
    weeks = course.get("weeks") or []
    if not weeks or not week_valid:
        return True
    return week in weeks


def today_view(schedule, now):
    term_start = schedule.get("term_start")
    term_days = None
    if term_start:
        y, m, d = (int(v) for v in term_start.split("-"))
        term_days = days_from_civil(y, m, d)
    today_days = days_from_civil(now.year, now.month, now.day)
    now_min = now.hour * 60 + now.minute
    today_wd = weekday_from_days(today_days)

    week_valid = term_days is not None
    today_week = (today_days - term_days) // 7 + 1 if week_valid else 0

    remaining = []
    for c in schedule.get("courses") or []:
        if c.get("day") != today_wd:
            continue
        if not course_in_week(c, today_week, week_valid):
            continue
        end_min = minutes(c.get("end") or c.get("start") or "00:00")
        if end_min > now_min:
            remaining.append(c)

    if remaining:
        return {"title": "今日其余课程", "items": remaining[:4], "count": min(len(remaining), 4),
                "is_today": True, "is_tomorrow": False, "has_courses": True}

    for offset in range(1, 8):
        day_days = today_days + offset
        wd = weekday_from_days(day_days)
        week = (day_days - term_days) // 7 + 1 if week_valid else 0
        day_courses = []
        for c in schedule.get("courses") or []:
            if c.get("day") != wd:
                continue
            if not course_in_week(c, week, week_valid):
                continue
            day_courses.append(c)
        if day_courses:
            if offset == 1:
                title = "明日其余课程"
                is_tomorrow = True
            else:
                _, m, d = civil_from_days(day_days)
                title = f"{m}/{d} 其余课程"
                is_tomorrow = False
            return {"title": title, "items": day_courses[:4], "count": min(len(day_courses), 4),
                    "is_today": False, "is_tomorrow": is_tomorrow, "has_courses": True}

    return {"title": "暂无课程", "items": [], "count": 0,
            "is_today": False, "is_tomorrow": False, "has_courses": False}


# ---------------- 画面构建（与 C 端 scene.c 一致） ----------------

WEEKDAY_CN = ["一", "二", "三", "四", "五", "六", "日"]


def minutes_to_next_course(schedule, now):
    """与 C 端 schedule_minutes_to_next 一致：正在上课 0，未来 7 天无课 -1。"""
    term_days = None
    term_start = schedule.get("term_start")
    if term_start:
        y, m, d = (int(v) for v in term_start.split("-"))
        term_days = days_from_civil(y, m, d)
    today_days = days_from_civil(now.year, now.month, now.day)
    now_min = now.hour * 60 + now.minute
    week_valid = term_days is not None
    best = -1
    for offset in range(0, 8):
        day_days = today_days + offset
        wd = weekday_from_days(day_days)
        week = (day_days - term_days) // 7 + 1 if week_valid else 0
        for c in schedule.get("courses") or []:
            if c.get("day") != wd:
                continue
            if not course_in_week(c, week, week_valid):
                continue
            start_min = minutes(c.get("start", "00:00"))
            end_min = minutes(c.get("end") or c.get("start") or "00:00")
            if offset == 0:
                if start_min <= now_min < end_min:
                    return 0
                if start_min <= now_min:
                    continue
                delta = start_min - now_min
            else:
                delta = offset * 1440 + start_min - now_min
            if best < 0 or delta < best:
                best = delta
    return best


SS_MAX_ALERTS = 4

# 圆角标签：状态「正在上」与天气预警/雨停标签（B 方案：小圆角）
STATUS_PILL_RADIUS = 8
ALERT_TAG_RADIUS = 4
# 橙色预警 = 红+黄 4×4 Bayer 有序抖动：bayer>=6 取红（10/16=62.5% 红），与固件 scene.c 同步
DITHER_BAYER = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))
ORANGE_RED_THRESHOLD = 6


def orange_mask_red(x: int, y: int, x0: int, y0: int) -> bool:
    return DITHER_BAYER[y & 3][x & 3] >= ORANGE_RED_THRESHOLD
ALERT_MAX_ROWS = 3       # 预警区最多 3 行（高度加高后 4 行会挤）
ALERT_TAG_H = 24
LIFE_ALERT_TAG_H = 27
ALERT_TEXT_GAP = 30      # 预警区与左侧天气文字/高低温之间保留的空白

# 课程卡片主区排版（与固件 scene.c 保持同步）：C 方案（时间 34 号放大）
CARD_LAYOUT = {
    "name_y": 188, "name_y_34": 190, "name_y_24": 196,
    "span_y": 234, "span_size": 34,
    "room_y": 280, "room_size": 24,
}


def _alert_level_text(level: str, title: str) -> str:
    """等级文字：优先 level；缺失时从标题的「X色预警」兜底。"""
    if level:
        return level
    for ch in ("红", "橙", "黄", "蓝"):
        if f"{ch}色预警" in (title or ""):
            return f"{ch}色"
    return ""


def weather_alerts(s, fonts, weather, weather_text_w, life=False):
    # 预警列表：优先 alerts 数组；兼容旧的单条 alert/alert_level
    alerts = weather.get("alerts")
    if not isinstance(alerts, list):
        alerts = []
        if (weather.get("alert") or "").strip():
            alerts = [{"text": weather["alert"], "level": weather.get("alert_level") or ""}]
    count = max(len(alerts), int(weather.get("alert_count") or 0))
    high_low_text = ""
    if weather.get("high") and weather.get("low"):
        high_low_text = f"最高 {weather['high']} / 最低 {weather['low']}"
    if life and high_low_text:
        high_low_text = high_low_text.replace(" /", "℃ /") + "℃"
    high_low_w = fonts[17].width(high_low_text) if high_low_text else 0
    single = count == 1 and alerts and alerts[0].get("text")
    if single:
        kind = alerts[0]["text"]
        level = _alert_level_text(alerts[0].get("level") or "", kind)
        suffix = "" if "预警" in kind else ("" if "色" in kind else level) + "预警"
        label = "▲ " + kind + suffix
        size = 24 if fonts[24].width(label) <= 176 else 17
        y = 70 if life else 62
        if "橙" in level:
            s.round_dither_fill(280,y,460,y+33,RED,YELLOW,6)
        else:
            color = YELLOW if "黄" in level else BLUE if "蓝" in level else RED if "红" in level else BLACK
            s.round_fill(280,y,460,y+33,color,6)
            if color == YELLOW:
                s.round_outline(280,y,460,y+33,BLACK,1,6)
        s.text(370,y+(2 if size==24 else 6),size,BLACK if "橙" in level or "黄" in level else WHITE,
               1,fit_text(fonts[size],label,176),halo=WHITE if "橙" in level else None)
        alerts, count = [], 0

    def _row_x_min(row):
        # 行 0/1 与天气大字同高，避开天气大字；行 2 与高低温行同高，避开高低温
        if not single and row <= 1:
            x = (22 if life else 20) + weather_text_w + ALERT_TEXT_GAP
        elif high_low_w:
            x = (24 if life else 20) + high_low_w + ALERT_TEXT_GAP
        else:
            x = 20
        return min(364, max(20, x))

    def _fit_box(text, row):
        row_w = max(96, 460 - _row_x_min(row))
        if fonts[17].width(text) + 30 > row_w:
            text = fit_text(fonts[17], text, row_w - 30)
        return text, fonts[17].width(text) + 30

    # 右侧小标签：行内从左往右按顺序排，整行右对齐（右边缘对齐 460）。
    # 预警尽量多放（最多 ALERT_MAX_ROWS 行），放不下的预警另起黑色色块「▲+N」白字；
    # 降雨提示排在最后（▲+N 之后），能放下才放。
    rain_text = ""
    if weather.get("rain_stop_in_hours"):
        rain_text = f"{weather['rain_stop_in_hours']}h后雨停"
    elif weather.get("rain_in_hours"):
        rain_text = (f"{weather['rain_in_hours']}h后"
                     f"{weather.get('rain_text') or '小雨'}")

    def _layout(chips):
        """从左往右按顺序贪心分行；每项 (text, width, level)。返回 (rows, dropped)。"""
        rows = []
        dropped = 0
        for chip_text, level in chips:
            row = len(rows) - 1
            if row >= 0:
                avail = 460 - _row_x_min(row)
                used = sum(x[1] for x in rows[row]) + 6 * len(rows[row])
                t, w = _fit_box(chip_text, row)
                if used + w <= avail:
                    rows[row].append((t, w, level))
                    continue
            if len(rows) < ALERT_MAX_ROWS:
                t, w = _fit_box(chip_text, len(rows))
                rows.append([(t, w, level)])
            else:
                dropped += 1
        return rows, dropped

    alert_chips = []
    shown_src = min(len(alerts), SS_MAX_ALERTS)
    for i in range(shown_src):
        item = alerts[i] or {}
        kind = (item.get("text") or "").strip()
        if not kind:
            break
        level = _alert_level_text(item.get("level") or "", kind)
        alert_chips.append((f"▲ {kind}", level))

    rows, dropped = _layout(alert_chips)
    placed_alerts = len(alert_chips) - dropped
    remaining = count - placed_alerts
    while remaining > 0:
        trial = alert_chips[:placed_alerts] + [(f"▲+{remaining}", "overflow")]
        rows_try, dropped = _layout(trial)
        if dropped == 0:
            rows = rows_try
            break
        if placed_alerts == 0:
            break
        # 三行都满了：少显示一条预警腾出位置放 ▲+N 色块
        placed_alerts -= 1
        remaining += 1

    if rain_text:
        base = [(t, lv) for r in rows for (t, _w, lv) in r]
        rows_try, dropped = _layout(base + [(rain_text, "rain")])
        if dropped == 0:
            rows = rows_try

    # 每行右对齐：从左往右放置，整体靠右
    placements = []
    for r, items in enumerate(rows):
        total_w = sum(x[1] for x in items) + 6 * (len(items) - 1)
        x = 460 - total_w
        for text, w, level in items:
            placements.append([r, x, x + w, w, text, level])
            x += w + 6

    for prow, box_x, right_edge, box_w, text, level in placements:
        height = LIFE_ALERT_TAG_H if life else ALERT_TAG_H
        top = (110 if life else 102) if single else 56 + prow * (height + 3)
        bottom = top + height - 1
        rr = ALERT_TAG_RADIUS
        if level == "rain":
            if rr > 0:
                s.round_outline(box_x, top, right_edge, bottom, BLUE, 2, rr)
            else:
                s.outline(box_x, top, right_edge, bottom, BLUE, 2)
            fg = BLUE
        elif level == "overflow":
            # 放不下的预警：黑色色块白字「▲+N」
            if rr > 0:
                s.round_fill(box_x, top, right_edge, bottom, BLACK, rr)
            else:
                s.fill(box_x, top, right_edge, bottom, BLACK)
            fg = WHITE
        elif "橙" in level:
            # 六色屏无橙：红+黄 4×4 Bayer 有序抖动（62.5% 红），黑字 + 1px 白描边
            if rr > 0:
                s.round_dither_fill(box_x, top, right_edge, bottom, RED, YELLOW, rr)
            else:
                s.dither_fill(box_x, top, right_edge, bottom, RED, YELLOW)
            fg = BLACK
        elif "黄" in level:
            if rr > 0:
                s.round_fill(box_x, top, right_edge, bottom, YELLOW, rr)
                s.round_outline(box_x, top, right_edge, bottom, BLACK, 1, rr)
            else:
                s.fill(box_x, top, right_edge, bottom, YELLOW)
            fg = BLACK
        elif "蓝" in level:
            if rr > 0:
                s.round_fill(box_x, top, right_edge, bottom, BLUE, rr)
            else:
                s.fill(box_x, top, right_edge, bottom, BLUE)
            fg = WHITE
        else:  # 红色/未知
            if rr > 0:
                s.round_fill(box_x, top, right_edge, bottom, RED, rr)
            else:
                s.fill(box_x, top, right_edge, bottom, RED)
            fg = WHITE
        halo = WHITE if "橙" in level else None
        s.text(box_x + box_w // 2, top + (3 if life else 1), 17, fg, 1, text, halo=halo)
    return high_low_text


def build_scene(fonts, schedule, weather, balance, now, ip="", battery_soc=None, powered=False):
    s = Scene(fonts)
    wd = WEEKDAY_CN[now.weekday()]

    # 顶栏（整体下移 8px 给屏幕边框留白）：左 日期(34px 大字)；
    # 右侧两行右对齐：第 1 行 刷新时间 + 电池框/百分比，第 2 行 IP
    s.text(20, 8, 34, BLACK, 0, f"{now.month}月{now.day}日 周{wd}")
    refresh_right = 460
    if battery_soc is not None:
        soc = max(0, min(100, battery_soc))
        pct = f"{soc}%"
        pct_w = fonts[17].width(pct)
        critical = not powered and soc <= 10
        ink = WHITE if critical else RED if not powered and soc <= 20 else BLACK
        right = 455 if critical else 460
        text_x = right - pct_w
        bx, by, bw, bh = text_x - 31, 12, 24, 12
        if critical:
            s.round_fill(bx - 5, 6, 459, 28, RED, 5)
        s.outline(bx, by, bx + bw - 1, by + bh - 1, ink, 1)
        s.fill(bx + bw, by + 3, bx + bw + 1, by + bh - 4, ink)
        inner = bw - 4
        fill_w = inner * soc // 100
        if soc > 0 and fill_w < 1:
            fill_w = 1
        if fill_w > 0:
            s.fill(bx + 2, by + 2, bx + 2 + fill_w - 1, by + bh - 3, ink)
        s.text(right, 8, 17, ink, 2, pct)
        refresh_right = bx - (11 if critical else 6)
    s.text(refresh_right, 8, 17, BLACK, 2, f"刷新 {now.hour:02d}:{now.minute:02d}")
    if ip:
        s.text(460, 28, 17, BLACK, 2, f"IP {ip}")
    s.line(16, 464, 52, 2, BLACK)

    # 天气区
    valid = bool(weather and weather.get("valid", bool(weather.get("text"))))
    if valid:
        temp = weather.get("temp", "")
        weather_text = f"{weather.get('text', '')} {temp}℃"
        s.text(20, 56, 34, BLUE, 0, weather_text)
        weather_text_w = fonts[34].width(weather_text)

        high_low_text = weather_alerts(s, fonts, weather, weather_text_w)
        high_low_y = 102
        if high_low_text:
            s.text(20, high_low_y, 17, BLUE, 0, high_low_text)
    else:
        s.text(20, 60, 24, BLACK, 0, "天气未接入")
    s.line(16, 464, 140, 1, BLACK)

    # 主课程区
    view = today_view(schedule, now)
    now_min = now.hour * 60 + now.minute
    if not view["has_courses"] or view["count"] == 0:
        s.text(28, 176, 34, BLACK, 0, "近期没有排课")
        s.text(28, 236, 24, BLACK, 0, "可在设备网页或课表中添加")
    else:
        head = view["items"][0]
        start_min = minutes(head.get("start", "00:00"))
        end_min = minutes(head.get("end") or head.get("start") or "00:00")
        running = view["is_today"] and start_min <= now_min < end_min
        soon = view["is_today"] and 0 < (start_min - now_min) <= 25
        text_color = BLACK
        if soon:
            s.fill(12, 146, 468, 326, BLUE)
            text_color = WHITE
            s.text(28, 152, 24, WHITE, 0, "即将开始")
        elif running:
            # 「正在上」反色圆角标签（红底白字），比原来的红字更醒目
            label = "正在上"
            tw = fonts[24].width(label)
            px0, py0, ph = 18, 148, 36
            px1 = 28 + tw + 10
            if STATUS_PILL_RADIUS > 0:
                s.round_fill(px0, py0, px1, py0 + ph - 1, RED, STATUS_PILL_RADIUS)
            else:
                s.fill(px0, py0, px1, py0 + ph - 1, RED)
            s.text(28, py0 + 3, 24, WHITE, 0, label)
        else:
            if view["is_today"]:
                headline = "下一节"
            elif view["is_tomorrow"]:
                headline = "明天"
            else:
                headline = view["title"]
            s.text(28, 152, 24, BLUE, 0, headline)

        name = head.get("name") or "?"
        lay = CARD_LAYOUT
        if 38 in fonts and fonts[38].width(name) <= 420:
            s.text(28, lay["name_y"], 38, text_color, 0, name)
        elif fonts[34].width(name) <= 420:
            s.text(28, lay["name_y_34"], 34, text_color, 0, name)
        else:
            s.text(28, lay["name_y_24"], 24, text_color, 0, fit_text(fonts[24], name, 420))
        s.text(28, lay["span_y"], lay["span_size"], text_color, 0,
               f"{head.get('start', '')} - {head.get('end', '')}")
        room_line = ""
        if head.get("room") and head.get("teacher"):
            room_line = f"{head['room']}·{head['teacher']}"
        elif head.get("room"):
            room_line = head["room"]
        elif head.get("teacher"):
            room_line = head["teacher"]
        if room_line:
            s.text(28, lay["room_y"], lay["room_size"], text_color, 0,
                   fit_text(fonts[lay["room_size"]], room_line, 420))

        if running:
            s.fill(444, 150, 445, 322, BLACK)
            span = end_min - start_min
            filled = int((now_min - start_min) * 172 / span) if span > 0 else 0
            filled = max(0, min(172, filled))
            if filled > 0:
                s.fill(452, 150, 468, 150 + filled, BLUE)
    s.line(16, 464, 336, 1, BLACK)

    # 课程列表
    s.text(20, 342, 24, BLACK, 0, view["title"] or "暂无课程")
    if view["has_courses"] and view["count"] > 1:
        line_y = 382
        for course in view["items"][1:4]:
            s.text(20, line_y, 24, BLUE, 0, course.get("start", ""))
            s.text(96, line_y, 24, BLACK, 0, fit_text(fonts[24], course.get("name") or "?", 360))
            if course.get("room") or course.get("teacher"):
                if course.get("room") and course.get("teacher"):
                    room_line = f"{course['room']}·{course['teacher']}"
                else:
                    room_line = course.get("room") or course.get("teacher") or ""
                s.text(96, line_y + 32, 17, BLACK, 0, fit_text(fonts[17], room_line, 360))
            line_y += 66
    elif view["has_courses"] and view["count"] == 1:
        msg = "今天没有更多课了" if view["is_today"] else "只排了这一节"
        s.text(20, 396, 24, BLACK, 0, msg)
    s.line(16, 464, 584, 1, BLACK)

    # 余额区
    def balance_row(y, label, has_value, value, warn_below):
        x = 24 + fonts[34].width('电费 ') + 6
        low = has_value and value < warn_below
        color = BLACK if low or not has_value else GREEN
        s.text(24, y, 34, color, 0, label)
        text = f"¥{value:.2f}" if has_value else "—"
        if low:
            s.round_fill(x-6, y-1, x+fonts[34].width(text)+8, y+37, RED, 8)
        s.text(x, y, 34, WHITE if low else color, 0, text)

    balance_row(592, "电费", balance.get("has_electricity", False),
                balance.get("electricity", 0), 10.0)
    balance_row(636, "饭卡", balance.get("has_meal", False),
                balance.get("meal", 0), 30.0)

    today_md = now.strftime("%m/%d")
    # 与 scene.c 一致：「今日消费」只在日期就是今天时显示
    spend_today = bool(balance.get("has_spend")) and balance.get("spend_date") == today_md
    upd = ""
    upd_short = ""
    updated_today = False
    if balance.get("updated"):
        dt = datetime.fromtimestamp(balance["updated"])
        updated_today = dt.date() == now.date()
        upd_short = f"更新 {dt.hour:02d}:{dt.minute:02d}"
        if updated_today:
            upd = upd_short
        else:
            # 不是今天更新的：带日期并标红，提示余额可能已过期
            upd = f"更新 {dt.month:02d}/{dt.day:02d} {dt.hour:02d}:{dt.minute:02d}"
    if spend_today or balance.get("has_last"):
        parts = []
        if spend_today:
            parts.append(f"今日 ¥{balance['today_spent']:.2f}")
        if balance.get("has_last"):
            last_date = balance.get("last_date") or ""
            last_time = balance.get("last_time", "")
            when = f"{last_date} {last_time}" if last_date and last_date != today_md else last_time
            parts.append(f"最近 {when} ¥{balance['last_amount']:.2f}")
        line = "  ·  ".join(parts)
        # 有账单记录也把更新时间带上；放不下时依次降级：
        # 宽松分隔 → 紧凑分隔 → 非当天时去掉更新日期（仍标红）→ 裁切
        if upd:
            full = f"{line}  ·  {upd}"
            if fonts[17].width(full) > 440:
                full = f"{line} · {upd}"
            if fonts[17].width(full) > 440 and not updated_today:
                full = f"{line} · {upd_short}"
            if fonts[17].width(full) > 440:
                full = fit_text(fonts[17], full, 440)
            line = full
        s.text(24, 688, 17, RED if (upd and not updated_today) else BLACK, 0, line)
    elif (balance.get("has_electricity") or balance.get("has_meal")) and upd:
        s.text(24, 688, 17, BLACK if updated_today else RED, 0, upd)
    else:
        s.text(24, 688, 17, BLACK, 0, "余额未接入")

    return s


def main() -> None:
    fonts = load_fonts(FONT_PATH)
    schedule = json.loads(SCHEDULE_PATH.read_text(encoding="utf-8"))
    try:
        real_weather = json.loads(WEATHER_PATH.read_text(encoding="utf-8"))
    except Exception:
        real_weather = {}

    now = datetime.now()
    img = build_scene(fonts, schedule, real_weather, {}, now,
                      ip="192.168.1.111", battery_soc=87).render()
    img.save(OUT_MAIN)
    print(f"已生成 {OUT_MAIN}")

    # 示例状态（用真实课表中的课程）：正在上课 / 即将上课+降水 / 预警 / 余额过期
    samples = []
    running_time = datetime(2026, 9, 14, 8, 30)   # 周一第 1 节（第 1 周）
    samples.append(("running", running_time,
                    {"valid": True, "text": "晴", "temp": "18", "high": "20", "low": "10"},
                    {"has_electricity": True, "electricity": 83.28,
                     "has_meal": True, "meal": 165.70, "has_spend": True,
                     "today_spent": 4.5, "spend_date": "09/14",
                     "has_last": True, "last_amount": 4.5,
                     "last_time": "08:05", "last_date": "09/14",
                     "updated": running_time.timestamp()}))
    samples.append(("soon", datetime(2026, 9, 14, 10, 0),
                    {"valid": True, "text": "多云", "temp": "17", "high": "19", "low": "12",
                     "rain_in_hours": 3, "rain_text": "小雨"},
                    {"has_electricity": True, "electricity": 5.60,
                     "has_meal": True, "meal": 12.30, "has_spend": True,
                     "today_spent": 23.5, "spend_date": "09/14",
                     "has_last": True, "last_amount": 12.0,
                     "last_time": "09:52", "last_date": "09/14",
                     "updated": datetime(2026, 9, 14, 10, 0).timestamp()}))
    samples.append(("alert", datetime(2026, 9, 14, 10, 15),
                    {"valid": True, "text": "阴", "temp": "15", "high": "17", "low": "9",
                     "alert": "大风蓝色预警"},
                    {"has_electricity": True, "electricity": 83.28,
                     "has_meal": True, "meal": 165.70,
                     "updated": datetime(2026, 9, 14, 10, 0).timestamp()}))
    samples.append(("stale", running_time,
                    {"valid": True, "text": "晴", "temp": "18", "high": "20", "low": "10"},
                    {"has_electricity": True, "electricity": 83.28,
                     "has_meal": True, "meal": 165.70,
                     "updated": datetime(2026, 9, 13, 21, 30).timestamp()}))

    thumb_w = 300
    gap = 16
    margin = 16
    title_h = 30
    thumbs = []
    for label, when, weather, balance in samples:
        s = build_scene(fonts, schedule, weather, balance, when,
                        ip="192.168.1.111", battery_soc=87).render()
        thumbs.append((label, s.resize((thumb_w, int(720 * thumb_w / 480)))))

    thumb_h = thumbs[0][1].height
    canvas = Image.new("RGB", (margin * 2 + thumb_w * len(thumbs) + gap * (len(thumbs) - 1),
                               margin * 2 + title_h + thumb_h), (240, 240, 240))
    draw = ImageDraw.Draw(canvas)
    for i, (label, thumb) in enumerate(thumbs):
        x = margin + i * (thumb_w + gap)
        draw.text((x, margin), label, fill=(40, 40, 40))
        canvas.paste(thumb, (x, margin + title_h))
    canvas.save(OUT_STATES)
    print(f"已生成 {OUT_STATES}")


if __name__ == "__main__":
    main()
