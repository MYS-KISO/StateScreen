# -*- coding: utf-8 -*-
"""HueLeaf 彩叶基础版渲染：480×720 六色墨水屏。

## 面板

EPD037A02，3.7 英寸，480×720（竖放），六色：
黑 / 白 / 红 / 黄 / 蓝 / 绿

## 配色规则

颜色不是装饰，是语义。屏幕上只允许出现这几种：

    白   背景
    黑   正文、分隔线
    红   需要你立刻行动的事：正在上课、余额告急、天气预警
    蓝   信息类：天气、时间列
    绿   状态正常：余额充足
    黄   备用（暂未使用，大面积黄色在墨水屏上会发脏）

## 布局（480 × 720）

    ┌──────────────────────────────┐
    │ 11月30日 周一          16:20  │
    ├──────────────────────────────┤
    │ 晴 18℃                  ▲预警 │
    │ 最高 20 / 最低 10              │
    ├──────────────────────────────┤
    │ ● 正在上 · 还剩 80 分钟        │
    │                              │
    │ 高等数学               │
    │                              │
    │ 10:15 - 11:50                │
    │ 教一 105                     │
    ├──────────────────────────────┤
    │ 今日其余课程                  │
    │ 13:00  大学体育              │
    │        体育馆                 │
    │ 14:55  形势与政策             │
    │        教一 105               │
    ├──────────────────────────────┤
    │ 电费 ¥12.96                  │
    │ 饭卡 ¥129.20                 │
    │ 更新 16:26                    │
    └──────────────────────────────┘
"""

from __future__ import annotations

import hashlib
import io
import json
from datetime import datetime, timedelta
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

BASE_DIR = Path(__file__).resolve().parent

WIDTH, HEIGHT = 480, 720

# ============ 六色调色板 ============
BLACK = (0, 0, 0)
WHITE = (255, 255, 255)
RED = (196, 30, 30)
YELLOW = (238, 198, 0)
BLUE = (44, 92, 158)
GREEN = (36, 128, 72)

PALETTE = [BLACK, WHITE, RED, YELLOW, BLUE, GREEN]

WEEKDAY_CN = "一二三四五六日"

FALLBACK_FONTS = [
    "C:/Windows/Fonts/msyh.ttc",
    "C:/Windows/Fonts/msyhbd.ttc",
    "C:/Windows/Fonts/simhei.ttf",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
    "/System/Library/Fonts/PingFang.ttc",
]

_FONT_CACHE: dict[tuple[str, int], ImageFont.FreeTypeFont] = {}


def _load_json(path: Path, default):
    try:
        with path.open("r", encoding="utf-8") as fh:
            return json.load(fh)
    except (OSError, json.JSONDecodeError):
        return default


def _font_path(cfg: dict) -> str:
    configured = cfg.get("font_path")
    if configured and Path(configured).exists():
        return configured
    for candidate in FALLBACK_FONTS:
        if Path(candidate).exists():
            return candidate
    raise FileNotFoundError(
        "找不到可用的中文字体，请在 server/config.json 里设置 font_path"
    )


def _bold_font_path(cfg: dict) -> str:
    """粗体：反色区块里白字要够重才看得清。"""
    for candidate in ("C:/Windows/Fonts/msyhbd.ttc", "C:/Windows/Fonts/simhei.ttf"):
        if Path(candidate).exists():
            return candidate
    return _font_path(cfg)


def _font(cfg: dict, size: int, bold: bool = True) -> ImageFont.FreeTypeFont:
    """默认全部用粗体：墨水屏细笔画二值化后容易断，粗一点更清楚。"""
    path = cfg["_bold_font_path"] if bold else cfg["_font_path"]
    key = (path, size)
    if key not in _FONT_CACHE:
        _FONT_CACHE[key] = ImageFont.truetype(path, size)
    return _FONT_CACHE[key]


def _fit_font(draw, text: str, cfg: dict, max_width: int, max_size: int, min_size: int = 20):
    """长课程名自动缩字号，避免撑破屏幕。"""
    for size in range(max_size, min_size - 1, -2):
        font = _font(cfg, size)
        if draw.textlength(text, font=font) <= max_width:
            return font
    return _font(cfg, min_size)


def _minutes(hhmm: str) -> int:
    try:
        hour, minute = hhmm.split(":")
        return int(hour) * 60 + int(minute)
    except (ValueError, AttributeError):
        return 0


def _current_week(schedule: dict, day) -> int | None:
    term_start = schedule.get("term_start")
    if not term_start:
        return None
    try:
        start = datetime.strptime(term_start, "%Y-%m-%d").date()
    except ValueError:
        return None
    return (day - start).days // 7 + 1


def _courses_on(schedule: dict, day, week: int | None) -> list[dict]:
    result = []
    for course in schedule.get("courses") or []:
        if course.get("day") != day.isoweekday():
            continue
        weeks = course.get("weeks")
        if weeks and week is not None and week not in weeks:
            continue
        result.append(course)
    result.sort(key=lambda c: _minutes(c.get("start", "00:00")))
    return result


def today_view(schedule: dict, now: datetime) -> tuple[str, list[dict], bool]:
    """只取当天的课；当天全上完了，就切到之后最近的一天。"""
    week = _current_week(schedule, now.date())
    now_min = now.hour * 60 + now.minute

    todays = _courses_on(schedule, now.date(), week)
    remaining = [
        c
        for c in todays
        if _minutes(c.get("end", c.get("start", "00:00"))) > now_min
    ]
    if remaining:
        return "今日其余课程", remaining, True

    for offset in range(1, 8):
        day = now.date() + timedelta(days=offset)
        day_courses = _courses_on(schedule, day, _current_week(schedule, day))
        if not day_courses:
            continue
        title = "明日其余课程" if offset == 1 else f"{day.month}/{day.day} 其余课程"
        return title, day_courses, False

    return "暂无课程", [], False


def _stamp(entry: dict | None) -> str:
    updated = str((entry or {}).get("updated") or "")
    if "T" in updated:
        return updated.split("T")[1][:5]
    if " " in updated:
        return updated.split(" ")[1][:5]
    return ""


def _electricity_value(entry: dict | None) -> float | None:
    """电费余额（元）。

    坑：接口字段名叫 restElecDegree，但单位是人民币元。
    """
    if not entry:
        return None
    value = entry.get("balance")
    if value is None:
        value = entry.get("degree")
    return None if value is None else float(value)


def _money_value(entry: dict | None) -> float | None:
    if not entry or entry.get("balance") is None:
        return None
    return float(entry["balance"])


def _balance_color(value: float | None, warn_below: float) -> tuple:
    if value is None:
        return BLACK
    return RED if value < warn_below else GREEN


def _meal_detail(entry: dict | None, now: datetime) -> str:
    """饭卡副标题：今日消费 + 最近一次消费。"""
    if not entry:
        return ""

    parts: list[str] = []

    spent = entry.get("today_spent")
    spent_date = entry.get("today_date")
    # 只在消费日期就是今天时才显示「今日」；跨天后旧数据不再冒充今日
    if spent is not None and spent_date == now.strftime("%m/%d"):
        parts.append(f"今日 ¥{spent:.2f}")

    last_amount = entry.get("last_amount")
    if last_amount is not None:
        last_time = entry.get("last_time") or ""
        last_date = entry.get("last_date") or ""
        # 最近一笔不是今天，就带上日期
        when = last_time
        if last_date and last_date != now.strftime("%m/%d"):
            when = f"{last_date} {last_time}"
        parts.append(f"最近 {when} ¥{last_amount:.2f}")

    return "  ·  ".join(parts)


def _latest_updated(balance: dict, now: datetime) -> tuple[str, bool] | None:
    """余额最近一次更新时间 -> (显示文字, 是否为今天)。没有可解析的时间返回 None。"""
    latest: datetime | None = None
    for key in ("electricity", "meal_card"):
        raw = str((balance.get(key) or {}).get("updated") or "")
        try:
            moment = datetime.fromisoformat(raw)
        except ValueError:
            continue
        if latest is None or moment > latest:
            latest = moment
    if latest is None:
        return None
    if latest.date() == now.date():
        return f"更新 {latest.strftime('%H:%M')}", True
    return f"更新 {latest.strftime('%m/%d %H:%M')}", False


def _weather_hint(weather: dict) -> tuple[str, str]:
    """返回 (类型, 文字)。类型 alert = 预警，rain = 降水，空 = 无提示。"""
    alert = (weather.get("alert") or "").strip()
    if alert:
        return "alert", alert

    stop = weather.get("rain_stop_in_hours")
    if stop:
        return "rain", f"{stop}h后雨停"

    hours = weather.get("rain_in_hours")
    if hours:
        return "rain", f"{hours}h后{weather.get('rain_text') or '小雨'}"

    return "", ""


def _alert_style(weather: dict) -> tuple[tuple, tuple]:
    """按预警等级取 (底色, 字色)。优先 level，其次从文字里找。"""
    level = " ".join(str(weather.get(k) or "") for k in ("alert_level", "alert_title", "alert"))
    if "红" in level or "橙" in level:
        return RED, WHITE
    if "黄" in level:
        return YELLOW, BLACK
    if "蓝" in level:
        return BLUE, WHITE
    return RED, WHITE


def _fit_name(
    draw,
    name: str,
    cfg: dict,
    max_width: int,
    max_size: int = 44,
    min_size: int = 28,
    bold: bool = True,
) -> tuple[str, int]:
    """先逐级缩字号，缩到最小仍放不下才截断加省略号。

    返回 (文字, 字号)。
    """
    for size in range(max_size, min_size - 1, -2):
        font = _font(cfg, size, bold)
        if draw.textlength(name, font=font) <= max_width:
            return name, size

    font = _font(cfg, min_size, bold)
    for cut in range(len(name) - 1, 0, -1):
        candidate = name[:cut] + "…"
        if draw.textlength(candidate, font=font) <= max_width:
            return candidate, min_size
    return name[:1] + "…", min_size


def quantize_6color(img: Image.Image) -> Image.Image:
    """把 RGB 图量化到六色。配合墨水屏的实际色板。"""
    flat: list[int] = []
    for color in PALETTE:
        flat.extend(color)
    flat.extend([0] * (256 * 3 - len(flat)))

    palette_image = Image.new("P", (1, 1))
    palette_image.putpalette(flat)

    # dither=NONE：文字边缘更干净，不会出现杂点
    return img.quantize(palette=palette_image, dither=Image.Dither.NONE)


def render(
    now: datetime | None = None,
    *,
    stable: bool = False,
    schedule: dict | None = None,
    balance: dict | None = None,
    weather: dict | None = None,
    reminder_min: int | None = None,
) -> Image.Image:
    """渲染一帧 480×720 六色图。

    stable=True 时生成「内容指纹帧」：不画顶栏的「刷新 HH:MM」时间和
    右侧上课进度条，其余完全一致。这样内容没变时 /version 不会因为
    分钟变化而改变，设备就不必全屏刷新（六色屏全刷要 20~30 秒）。

    schedule / balance / weather 传入 dict 时优先使用，避免预览脚本
    改写真实数据文件。
    """
    now = now or datetime.now()

    cfg = _load_json(BASE_DIR / "config.json", {})
    cfg["_font_path"] = _font_path(cfg)
    cfg["_bold_font_path"] = _bold_font_path(cfg)
    if reminder_min is None:
        reminder_min = int(cfg.get("reminder_min", 25))
    if schedule is None:
        schedule = _load_json(BASE_DIR / "schedule.json", {"courses": []})
    if balance is None:
        balance = _load_json(BASE_DIR / "balance.json", {})
    if weather is None:
        weather = _load_json(BASE_DIR / "weather.json", {})

    img = Image.new("RGB", (WIDTH, HEIGHT), WHITE)
    draw = ImageDraw.Draw(img)

    # ================= 顶栏：日期 + 上次刷新 =================
    # 墨水屏一次刷新要二三十秒，显示「现在几点」会骗人，
    # 所以只标一个「这一帧是什么时候生成的」。
    draw.text(
        (20, 14),
        f"{now.month}月{now.day}日 周{WEEKDAY_CN[now.weekday()]}",
        font=_font(cfg, 26),
        fill=BLACK,
    )
    if not stable:
        draw.text(
            (WIDTH - 20, 22),
            f"刷新 {now.strftime('%H:%M')}",
            font=_font(cfg, 17),
            fill=BLACK,
            anchor="ra",
        )
    draw.line([(16, 52), (WIDTH - 16, 52)], fill=BLACK, width=2)

    # ================= 天气区 =================
    if weather.get("text"):
        draw.text((20, 66), weather["text"], font=_font(cfg, 34), fill=BLUE)
        temp = weather.get("temp") or ""
        draw.text(
            (20 + draw.textlength(weather["text"] + " ", font=_font(cfg, 34)), 66),
            f"{temp}℃",
            font=_font(cfg, 34),
            fill=BLUE,
        )

        high, low = weather.get("high"), weather.get("low")
        if high and low:
            draw.text((20, 112), f"最高 {high} / 最低 {low}", font=_font(cfg, 20), fill=BLUE)

        kind, hint = _weather_hint(weather)
        if kind == "alert":
            # 预警：按等级反色圆角标签（红/橙→红底白字，黄→黄底黑字，蓝→蓝底白字）
            bg, fg = _alert_style(weather)
            text = f"▲ {hint}"
            font = _font(cfg, 17, bold=True)
            box_w = max(150, int(draw.textlength(text, font=font)) + 30)
            box_x = WIDTH - 20 - box_w
            draw.rounded_rectangle([box_x, 62, WIDTH - 20, 104], radius=4, fill=bg)
            draw.text((box_x + box_w / 2, 83), text, font=font, fill=fg, anchor="mm")
        elif kind == "rain":
            # 降水：蓝色圆角描边 + 蓝字
            font = _font(cfg, 17, bold=True)
            box_w = max(140, int(draw.textlength(hint, font=font)) + 30)
            box_x = WIDTH - 20 - box_w
            draw.rounded_rectangle([box_x, 62, WIDTH - 20, 104], radius=4,
                                   outline=BLUE, width=2)
            draw.text((box_x + box_w / 2, 83), hint, font=font, fill=BLUE, anchor="mm")
    else:
        draw.text((20, 66), "天气未接入", font=_font(cfg, 24), fill=BLACK)

    draw.line([(16, 150), (WIDTH - 16, 150)], fill=BLACK, width=1)

    # ================= 主课程区 =================
    # 只报时间点，不做倒计时——倒计时在慢刷新的屏上必然过时。
    title, courses, is_today = today_view(schedule, now)
    now_min = now.hour * 60 + now.minute

    if not courses:
        draw.text((20, 186), "近期没有排课", font=_font(cfg, 36), fill=BLACK)
        draw.text(
            (20, 242), "可以在 server/schedule.json 里补课表", font=_font(cfg, 20), fill=BLACK
        )
    else:
        head = courses[0]
        start_min = _minutes(head.get("start", "00:00"))
        end_min = _minutes(head.get("end", head.get("start", "00:00")))
        running = is_today and start_min <= now_min < end_min
        soon = is_today and reminder_min > 0 and 0 < (start_min - now_min) <= reminder_min
        highlight = soon  # 上课前 reminder_min 分钟内才反色
        span = f"{head.get('start', '')} - {head.get('end', '')}"

        if highlight:
            # 即将上课：反色块，状态一行大字（时间在下方单独显示，标题不再重复时间点）
            draw.rectangle([12, 156, WIDTH - 12, 336], fill=BLUE)
            text_color = WHITE
            headline = "即将开始"
            headline_color = WHITE
        elif running:
            # 正在上课：红底白字圆角标签（下课时间在下方单独显示）
            text_color = BLACK
            headline = "正在上"
            headline_color = WHITE
        else:
            text_color = BLACK
            headline_color = BLUE
            if is_today:
                headline = "下一节"
            elif title == "明日其余课程":
                headline = "明天"
            else:
                headline = title

        head_font = _font(cfg, 27, bold=True)
        if running:
            tw = draw.textlength(headline, font=head_font)
            draw.rounded_rectangle([18, 154, 28 + tw + 12, 194], radius=8, fill=RED)
            draw.text((28, 162), headline, font=head_font, fill=headline_color)
        else:
            draw.text((28, 162), headline, font=head_font, fill=headline_color)

        name_text, name_size = _fit_name(
            draw, head.get("name", "?"), cfg, WIDTH - 72, 44, 28, bold=True
        )
        name_y = 198 + (44 - name_size) // 2
        draw.text(
            (28, name_y), name_text, font=_font(cfg, name_size, bold=True), fill=text_color
        )

        draw.text((28, 254), span, font=_font(cfg, 26, bold=True), fill=text_color)

        room_line = ""
        if head.get("room") and head.get("teacher"):
            room_line = f"{head['room']}·{head['teacher']}"
        elif head.get("room"):
            room_line = head["room"]
        elif head.get("teacher"):
            room_line = head["teacher"]
        if room_line:
            draw.text(
                (28, 288),
                room_line,
                font=_font(cfg, 24, bold=True),
                fill=text_color,
            )

        # 正在上课：最右侧一条垂直进度条，左边一条竖线做分隔（无边框）
        # 进度条按分钟变化，不参与内容指纹（stable 模式不画）。
        if running and not stable:
            progress = (now_min - start_min) / max(1, end_min - start_min)
            progress = max(0.0, min(1.0, progress))
            draw.line([(444, 160), (444, 332)], fill=BLACK, width=2)
            bar_x0, bar_x1 = 452, 468
            bar_y0, bar_y1 = 160, 332
            draw.rectangle([bar_x0, bar_y0, bar_x1, bar_y1], fill=WHITE)
            filled = int((bar_y1 - bar_y0) * progress)
            if filled > 0:
                draw.rectangle([bar_x0, bar_y0, bar_x1, bar_y0 + filled], fill=BLUE)

    draw.line([(16, 340), (WIDTH - 16, 340)], fill=BLACK, width=1)

    # ================= 课程列表 =================
    draw.text((20, 354), title, font=_font(cfg, 20), fill=BLACK)

    rest = courses[1:4]
    if rest:
        line_y = 390
        for course in rest:
            draw.text(
                (20, line_y + 2), course.get("start", ""), font=_font(cfg, 22), fill=BLUE
            )
            name_text, name_size = _fit_name(
                draw, course.get("name", "?"), cfg, WIDTH - 96 - 20, 24, 18
            )
            draw.text((96, line_y), name_text, font=_font(cfg, name_size), fill=BLACK)
            if course.get("room") or course.get("teacher"):
                if course.get("room") and course.get("teacher"):
                    room_line = f"{course['room']}·{course['teacher']}"
                else:
                    room_line = course.get("room") or course.get("teacher") or ""
                draw.text((96, line_y + 30), room_line, font=_font(cfg, 20), fill=BLACK)
            line_y += 70
    else:
        message = "今天没有更多课了" if is_today else "只排了这一节"
        draw.text((20, 400), message, font=_font(cfg, 24), fill=BLACK)

    draw.line([(16, 584), (WIDTH - 16, 584)], fill=BLACK, width=1)

    # ================= 余额区 =================
    elec_entry = balance.get("electricity")
    meal_entry = balance.get("meal_card")

    elec_value = _electricity_value(elec_entry)
    meal_value = _money_value(meal_entry)

    def draw_balance(y: int, label: str, value: float | None, warn_below: float) -> None:
        text = "—" if value is None else f"¥{value:.2f}"
        line = f"{label} {text}"
        if value is not None and value < warn_below:
            # 告急：整行反色，不用凑近看数字
            draw.rectangle([12, y - 8, WIDTH - 12, y + 40], fill=RED)
            draw.text((24, y), line, font=_font(cfg, 30, bold=True), fill=WHITE)
        else:
            color = GREEN if value is not None else BLACK
            draw.text((24, y), line, font=_font(cfg, 30), fill=color)

    draw_balance(598, "电费", elec_value, 10)
    draw_balance(648, "饭卡", meal_value, 30)

    detail = _meal_detail(meal_entry, now)
    if detail:
        draw.text((24, 694), detail, font=_font(cfg, 16), fill=BLACK)
    else:
        stamp = _latest_updated(balance, now)
        if stamp is not None:
            text, is_today = stamp
            # 不是今天更新的：带日期并标红，提示余额可能已过期
            draw.text((24, 694), text, font=_font(cfg, 16),
                      fill=BLACK if is_today else RED)

    return quantize_6color(img)


def render_png(now: datetime | None = None, **kwargs) -> bytes:
    """返回六色 PNG，供预览或上传到墨水屏。"""
    buf = io.BytesIO()
    render(now, **kwargs).save(buf, format="PNG", optimize=True)
    return buf.getvalue()


# ============ 设备裸帧（EPD037A02，见 screen_driver.h） ============
# 设备颜色值：黑0 白1 黄2 红3 蓝5 绿6
# 注意和我们 PALETTE 的顺序不一致：我们 RED=2、YELLOW=3
SCREEN_COLOR = (0x0, 0x1, 0x3, 0x2, 0x5, 0x6)

SCREEN_WIDTH, SCREEN_HEIGHT = 480, 720
SCREEN_FRAME_BYTES = SCREEN_WIDTH * SCREEN_HEIGHT // 2  # 172800


def to_device_frame(img: Image.Image) -> bytes:
    """把 render() 的六色图转成设备裸帧（172800 字节）。

    格式（screen_driver.h 里的约定）：
      - 列优先：按列排列，每列 720 像素
      - 每字节 2 个纵向像素：高半字节 = 偶 y，低半字节 = 奇 y
      - 4bit 颜色索引
      frame[x * 360 + y // 2] = (color(x, y_even) << 4) | color(x, y_odd)
    """
    width, height = img.size
    if (width, height) != (SCREEN_WIDTH, SCREEN_HEIGHT):
        raise ValueError(f"期望 {SCREEN_WIDTH}x{SCREEN_HEIGHT}，得到 {width}x{height}")

    pixels = img.load()
    frame = bytearray(SCREEN_FRAME_BYTES)
    for x in range(width):
        base = x * (height // 2)
        for y in range(0, height, 2):
            even = SCREEN_COLOR[pixels[x, y]]
            odd = SCREEN_COLOR[pixels[x, y + 1]]
            frame[base + (y // 2)] = (even << 4) | odd
    return bytes(frame)


def render_raw(now: datetime | None = None, **kwargs) -> bytes:
    """返回 172800 字节设备裸帧，固件可直接 screen_driver_show_frame()。"""
    return to_device_frame(render(now, **kwargs))


def content_version(now: datetime | None = None, **kwargs) -> str:
    """当前内容的内容指纹（32 位 md5），用于设备的条件刷新。

    只取决于「画面内容」：日期、课程状态（即将开始/正在上/下一节/明日）、
    课程与地点、天气、余额、消费明细。不包含顶栏刷新时间和上课进度条，
    所以内容没变时设备可以跳过刷屏。
    """
    return hashlib.md5(render_raw(now, stable=True, **kwargs)).hexdigest()


def render_frame(now: datetime | None = None) -> bytes:
    """保留旧接口名，返回 PNG（旧 1-bit 裸位图已不再适用）。"""
    return render_png(now)


if __name__ == "__main__":
    out = BASE_DIR / "preview.png"
    data = render_png()
    out.write_bytes(data)
    print(f"已生成预览: {out} ({WIDTH}x{HEIGHT}, {len(data)} 字节)")
