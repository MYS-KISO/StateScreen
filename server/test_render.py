# -*- coding: utf-8 -*-
"""render.py 的单元测试。

运行：
    python -m unittest discover -s server -p "test_*.py" -v
"""

from __future__ import annotations

import sys
import unittest
from datetime import date, datetime
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import render  # noqa: E402

# 2026-09-14 是周一，作为测试学期的第 1 周
SCHEDULE = {
    "term_start": "2026-09-14",
    "courses": [
        {"day": 1, "start": "08:20", "end": "09:55", "name": "课程A", "room": "A101"},
        {
            "day": 1,
            "start": "10:15",
            "end": "11:50",
            "name": "课程B",
            "room": "B202",
            "weeks": [1, 3, 5],
        },
        {"day": 2, "start": "08:20", "end": "09:55", "name": "课程C", "room": "C303"},
    ],
}

NORMAL_BAL = {
    "electricity": {"balance": 83.28, "updated": "2026-09-14T08:00:00"},
    "meal_card": {
        "balance": 165.7,
        "updated": "2026-09-14T08:00:00",
        "today_spent": 23.5,
        "today_date": "09/14",
        "last_amount": 12.0,
        "last_time": "11:56",
        "last_date": "09/14",
    },
}

LOW_BAL = {
    "electricity": {"balance": 5.6, "updated": "2026-09-14T08:00:00"},
    "meal_card": {
        "balance": 12.3,
        "updated": "2026-09-14T08:00:00",
        "today_spent": 23.5,
        "today_date": "09/14",
        "last_amount": 12.0,
        "last_time": "11:56",
        "last_date": "09/14",
    },
}

WEATHER = {
    "text": "晴",
    "temp": "18",
    "high": "20",
    "low": "10",
    "rain_in_hours": None,
    "rain_text": "",
    "alert": "",
}


def _render(when, schedule=SCHEDULE, balance=NORMAL_BAL, weather=WEATHER, **kwargs):
    return render.render(when, schedule=schedule, balance=balance, weather=weather, **kwargs)


class ScheduleTests(unittest.TestCase):
    def test_current_week(self):
        self.assertEqual(render._current_week(SCHEDULE, date(2026, 9, 14)), 1)
        self.assertEqual(render._current_week(SCHEDULE, date(2026, 9, 21)), 2)

    def test_weeks_filter(self):
        courses = render._courses_on(SCHEDULE, date(2026, 9, 21), 2)
        self.assertEqual([c["name"] for c in courses], ["课程A"])
        courses = render._courses_on(SCHEDULE, date(2026, 9, 28), 3)
        self.assertEqual([c["name"] for c in courses], ["课程A", "课程B"])

    def test_today_running_and_next(self):
        title, courses, is_today = render.today_view(SCHEDULE, datetime(2026, 9, 14, 8, 30))
        self.assertEqual(title, "今日其余课程")
        self.assertTrue(is_today)
        self.assertEqual(courses[0]["name"], "课程A")

        title, courses, is_today = render.today_view(SCHEDULE, datetime(2026, 9, 14, 9, 56))
        self.assertTrue(is_today)
        self.assertEqual([c["name"] for c in courses], ["课程B"])

    def test_tomorrow_and_after_weekend(self):
        _, courses, is_today = render.today_view(SCHEDULE, datetime(2026, 9, 14, 12, 0))
        self.assertFalse(is_today)
        self.assertEqual(courses[0]["name"], "课程C")

        title, courses, is_today = render.today_view(SCHEDULE, datetime(2026, 9, 18, 12, 0))
        self.assertFalse(is_today)
        self.assertEqual(title, "9/21 其余课程")
        self.assertEqual(courses[0]["name"], "课程A")

    def test_empty_schedule(self):
        title, courses, is_today = render.today_view({"courses": []}, datetime(2026, 9, 14, 8, 30))
        self.assertEqual(title, "暂无课程")
        self.assertEqual(courses, [])
        self.assertFalse(is_today)


class RenderTests(unittest.TestCase):
    def test_size_and_six_color_palette(self):
        img = _render(datetime(2026, 9, 14, 8, 30))
        self.assertEqual(img.size, (480, 720))
        self.assertEqual(img.mode, "P")
        allowed = set(render.PALETTE)
        colors = {color for _, color in img.convert("RGB").getcolors()}
        self.assertTrue(colors <= allowed, f"出现非六色像素: {colors - allowed}")

    def test_device_frame_layout(self):
        img = _render(datetime(2026, 9, 14, 8, 30))
        raw = render.to_device_frame(img)
        self.assertEqual(len(raw), render.SCREEN_FRAME_BYTES)
        self.assertEqual(len(raw), 172800)

        pixels = img.load()
        valid = {0, 1, 2, 3, 5, 6}
        for byte in raw:
            self.assertIn(byte >> 4, valid)
            self.assertIn(byte & 0x0F, valid)

        for x, y in [(0, 0), (20, 30), (239, 359), (479, 718)]:
            byte = raw[x * 360 + (y // 2)]
            nibble = byte >> 4 if y % 2 == 0 else byte & 0x0F
            self.assertEqual(nibble, render.SCREEN_COLOR[pixels[x, y]])

    def test_frame_size_mismatch_rejected(self):
        img = _render(datetime(2026, 9, 14, 8, 30)).crop((0, 0, 100, 100))
        with self.assertRaises(ValueError):
            render.to_device_frame(img)

    def test_stable_frame_ignores_minute_and_progress(self):
        a = _render(datetime(2026, 9, 14, 8, 30), stable=True)
        b = _render(datetime(2026, 9, 14, 9, 10), stable=True)
        self.assertEqual(a.tobytes(), b.tobytes())

    def test_full_frame_changes_with_minute(self):
        a = _render(datetime(2026, 9, 14, 8, 30))
        b = _render(datetime(2026, 9, 14, 9, 10))
        self.assertNotEqual(a.tobytes(), b.tobytes())

    def test_content_version_stable_and_sensitive(self):
        kwargs = dict(schedule=SCHEDULE, balance=NORMAL_BAL, weather=WEATHER)
        running_1 = render.content_version(datetime(2026, 9, 14, 8, 30), **kwargs)
        running_2 = render.content_version(datetime(2026, 9, 14, 9, 10), **kwargs)
        self.assertEqual(len(running_1), 32)
        self.assertEqual(running_1, running_2)

        next_lesson = render.content_version(datetime(2026, 9, 14, 9, 56), **kwargs)
        self.assertNotEqual(running_1, next_lesson)

        low = render.content_version(
            datetime(2026, 9, 14, 8, 30),
            schedule=SCHEDULE,
            balance=LOW_BAL,
            weather=WEATHER,
        )
        self.assertNotEqual(running_1, low)

    def test_low_balance_highlight(self):
        normal = _render(datetime(2026, 9, 14, 9, 56))
        low = _render(datetime(2026, 9, 14, 9, 56), balance=LOW_BAL)
        normal_colors = {color for _, color in normal.convert("RGB").getcolors()}
        low_colors = {color for _, color in low.convert("RGB").getcolors()}
        self.assertNotIn(render.RED, normal_colors)
        self.assertIn(render.RED, low_colors)

    def test_reminder_min_controls_soon_highlight(self):
        def blue_pixels(img):
            colors = img.convert("RGB").getcolors()
            return sum(count for count, color in colors if color == render.BLUE)

        # 10:15 的课，9:56 距上课 19 分钟
        wide = _render(datetime(2026, 9, 14, 9, 56), reminder_min=25)
        narrow = _render(datetime(2026, 9, 14, 9, 56), reminder_min=10)
        off = _render(datetime(2026, 9, 14, 9, 56), reminder_min=0)
        self.assertGreater(blue_pixels(wide), blue_pixels(narrow))
        self.assertEqual(blue_pixels(narrow), blue_pixels(off))

    def test_no_data_renders(self):
        img = _render(
            datetime(2026, 9, 14, 8, 30),
            schedule={"courses": []},
            balance={},
            weather={},
        )
        self.assertEqual(img.size, (480, 720))

    def test_meal_detail_hides_yesterday_spend(self):
        when = datetime(2026, 9, 15, 9, 0)
        entry = {
            **NORMAL_BAL["meal_card"],
            "updated": "2026-09-15T08:00:00",
            "today_date": "09/14",
            "last_date": "09/14",
        }
        detail = render._meal_detail(entry, when)
        self.assertNotIn("今日", detail)
        self.assertIn("最近 09/14 11:56 ¥12.00", detail)

    def test_meal_detail_shows_today_when_date_matches(self):
        when = datetime(2026, 9, 14, 12, 0)
        detail = render._meal_detail(NORMAL_BAL["meal_card"], when)
        self.assertIn("今日 ¥23.50", detail)
        self.assertIn("最近 11:56 ¥12.00", detail)

    def test_stale_balance_gets_red_update_line(self):
        when = datetime(2026, 9, 14, 8, 30)
        fresh = {
            "electricity": {"balance": 83.28, "updated": "2026-09-14T08:00:00"},
            "meal_card": {"balance": 165.7, "updated": "2026-09-14T08:00:00"},
        }
        stale = {
            "electricity": {"balance": 83.28, "updated": "2026-09-13T21:30:00"},
            "meal_card": {"balance": 165.7, "updated": "2026-09-13T21:30:00"},
        }
        self.assertEqual(render._latest_updated(fresh, when), ("更新 08:00", True))
        self.assertEqual(render._latest_updated(stale, when), ("更新 09/13 21:30", False))

        # 只比较底部状态行（正在上课的标题本身就是红色）
        def bottom_colors(bal):
            img = _render(when, balance=bal).crop((0, 680, 480, 720))
            return {c for _, c in img.convert("RGB").getcolors()}

        self.assertNotIn(render.RED, bottom_colors(fresh))
        self.assertIn(render.RED, bottom_colors(stale))

    def test_weather_alert_and_rain_hint(self):
        self.assertEqual(
            render._weather_hint({**WEATHER, "alert": "大风", "alert_level": "蓝色"}),
            ("alert", "大风"),
        )
        self.assertEqual(
            render._weather_hint({**WEATHER, "rain_in_hours": 3, "rain_text": "小雨"}),
            ("rain", "3h后小雨"),
        )
        self.assertEqual(
            render._weather_hint({**WEATHER, "rain_stop_in_hours": 2}),
            ("rain", "2h后雨停"),
        )
        self.assertEqual(render._weather_hint(WEATHER), ("", ""))
        self.assertEqual(render._alert_style({**WEATHER, "alert": "大风", "alert_level": "蓝色"}),
                         (render.BLUE, render.WHITE))
        self.assertEqual(render._alert_style({**WEATHER, "alert": "大风", "alert_level": "黄色"}),
                         (render.YELLOW, render.BLACK))


if __name__ == "__main__":
    unittest.main()
