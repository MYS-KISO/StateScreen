# -*- coding: utf-8 -*-
"""tools/preview_standalone.py（固件 scene.c 的 Python 复刻）的回归测试。

确保固件端画面的日期/新鲜度逻辑与 PC 渲染一致，且用到的字在 font.bin 里。

运行：
    python -m unittest discover -s server -p "test_*.py" -v
"""

from __future__ import annotations

import sys
import unittest
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import preview_standalone as preview  # noqa: E402

FONTS = preview.load_fonts(preview.FONT_PATH)

SCHEDULE = {
    "term_start": "2026-09-14",
    "courses": [
        {"day": 1, "start": "08:20", "end": "09:55", "name": "课程A", "room": "A101"},
    ],
}

WEATHER = {"valid": True, "text": "晴", "temp": "18", "high": "20", "low": "10"}


def _texts(scene):
    return [e[5] for e in scene.elems if e[0] == "text"]


class StandalonePreviewTests(unittest.TestCase):
    def test_today_spend_requires_matching_date(self):
        now = datetime(2026, 9, 15, 9, 0)
        balance = {
            "has_electricity": True,
            "electricity": 83.28,
            "has_meal": True,
            "meal": 165.7,
            "has_spend": True,
            "today_spent": 23.5,
            "spend_date": "09/14",
            "has_last": True,
            "last_amount": 12.0,
            "last_time": "11:56",
            "last_date": "09/14",
            "updated": datetime(2026, 9, 15, 8, 0).timestamp(),
        }
        lines = _texts(preview.build_scene(FONTS, SCHEDULE, WEATHER, balance, now))
        self.assertFalse(any("今日" in t for t in lines))
        self.assertTrue(any("最近 09/14 11:56 ¥12.00" in t for t in lines))

    def test_today_spend_shown_when_date_matches(self):
        now = datetime(2026, 9, 14, 12, 0)
        balance = {
            "has_electricity": True,
            "electricity": 83.28,
            "has_meal": True,
            "meal": 165.7,
            "has_spend": True,
            "today_spent": 23.5,
            "spend_date": "09/14",
            "has_last": True,
            "last_amount": 12.0,
            "last_time": "11:56",
            "last_date": "09/14",
            "updated": datetime(2026, 9, 14, 12, 0).timestamp(),
        }
        lines = _texts(preview.build_scene(FONTS, SCHEDULE, WEATHER, balance, now))
        detail = [t for t in lines if "今日" in t]
        self.assertEqual(len(detail), 1)
        self.assertIn("今日 ¥23.50", detail[0])
        self.assertIn("最近 11:56 ¥12.00", detail[0])
        # 有账单记录时也要带上余额更新时间
        self.assertIn("更新 12:00", detail[0])

    def test_spend_line_with_stale_update_is_red(self):
        now = datetime(2026, 9, 15, 9, 0)
        balance = {
            "has_electricity": True,
            "electricity": 83.28,
            "has_meal": True,
            "meal": 165.7,
            "has_spend": True,
            "today_spent": 23.5,
            "spend_date": "09/15",
            "updated": datetime(2026, 9, 14, 21, 30).timestamp(),
        }
        scene = preview.build_scene(FONTS, SCHEDULE, WEATHER, balance, now)
        line = next(e for e in scene.elems if e[0] == "text" and "今日" in e[5])
        self.assertIn("更新 09/14 21:30", line[5])
        self.assertEqual(line[4], preview.RED)

        # 很长的账单行 + 非当天更新：降级为不带日期的时间，仍标红不裁掉
        long_balance = {
            **balance,
            "has_last": True,
            "last_amount": 12.0,
            "last_time": "11:56",
            "last_date": "09/14",
        }
        scene = preview.build_scene(FONTS, SCHEDULE, WEATHER, long_balance, now)
        line = next(e for e in scene.elems if e[0] == "text" and "最近" in e[5])
        self.assertIn("更新 21:30", line[5])
        self.assertEqual(line[4], preview.RED)

    def test_stale_update_line_is_red(self):
        now = datetime(2026, 9, 14, 8, 30)
        fresh = {
            "has_electricity": True,
            "electricity": 83.28,
            "has_meal": True,
            "meal": 165.7,
            "updated": datetime(2026, 9, 14, 8, 0).timestamp(),
        }
        stale = {**fresh, "updated": datetime(2026, 9, 13, 21, 30).timestamp()}

        fresh_lines = _texts(preview.build_scene(FONTS, SCHEDULE, WEATHER, fresh, now))
        self.assertIn("更新 08:00", fresh_lines)

        stale_scene = preview.build_scene(FONTS, SCHEDULE, WEATHER, stale, now)
        self.assertIn("更新 09/13 21:30", _texts(stale_scene))
        colors = [
            e[4] for e in stale_scene.elems if e[0] == "text" and e[5] == "更新 09/13 21:30"
        ]
        self.assertEqual(colors, [preview.RED])

    def test_font_subset_has_needed_glyphs(self):
        needed = "更新电量今日最近电费饭卡余额未接入¥/0123456789: ·×降雨停h"
        for size in (17, 24, 34, 38):
            font = FONTS[size]
            for ch in needed:
                self.assertIn(ord(ch), font.index, f"{size}px 字库缺少 {ch!r}")

    def test_battery_and_ip_are_shown_when_available(self):
        now = datetime(2026, 9, 14, 8, 30)
        lines = _texts(preview.build_scene(FONTS, SCHEDULE, WEATHER, {}, now,
                                           ip="192.168.1.111", battery_soc=87))
        self.assertIn("87%", lines)
        self.assertIn("IP 192.168.1.111", lines)
        lines_empty = _texts(preview.build_scene(FONTS, SCHEDULE, WEATHER, {}, now))
        self.assertFalse(any("87%" in t or "IP " in t for t in lines_empty))
        # 100% 时电池框与百分比重叠的回归：框/正极必须在文字左侧
        scene = preview.build_scene(FONTS, SCHEDULE, WEATHER, {}, now,
                                    ip="192.168.1.111", battery_soc=100)
        text = next(e for e in scene.elems if e[0] == "text" and e[5] == "100%")
        right_edge = max(e[3] for e in scene.elems
                         if e[0] in ("outline", "fill") and e[1] > 300 and e[2] < 52)
        self.assertLess(right_edge, text[1], "电池框/正极与 100% 文字重叠")

    def test_alert_level_colors(self):
        now = datetime(2026, 9, 14, 8, 30)
        base = {"valid": True, "text": "晴", "temp": "18", "high": "20", "low": "10"}
        cases = [("黄色", preview.YELLOW), ("蓝色", preview.BLUE), ("红色", preview.RED)]
        for level, expect in cases:
            weather = {**base, "alert": "某地大风预警", "alert_level": level}
            scene = preview.build_scene(FONTS, SCHEDULE, weather, {}, now)
            fills = [e[5] for e in scene.elems
                     if e[0] == "rfill" and e[2] == 62 and e[4] == 95]
            self.assertEqual(fills, [expect], f"{level} 预警背景色不对")
            radii = [e[6] for e in scene.elems
                     if e[0] == "rfill" and e[2] == 62 and e[4] == 95]
            self.assertEqual(radii, [6], f"{level} 预警圆角不对")
        # 橙色：六色屏无橙，用红+黄 4×4 Bayer 有序抖动混色
        scene = preview.build_scene(FONTS, SCHEDULE,
                                    {**base, "alert": "某地大风预警", "alert_level": "橙色"}, {}, now)
        fills = [e[5] for e in scene.elems
                 if e[0] == "rfill" and e[2] == 62 and e[4] == 95]
        dfills = [(e[5], e[6]) for e in scene.elems
                  if e[0] == "rdfill" and e[2] == 62 and e[4] == 95]
        self.assertEqual(fills, [])
        self.assertEqual(dfills, [(preview.RED, preview.YELLOW)])
        # 橙色预警为黑字 + 1px 白色描边（保证在抖动底纹上可读）
        orange_text = next(e for e in scene.elems if e[0] == "text" and "某地大风预警" in e[5])
        self.assertEqual(orange_text[4], preview.BLACK)
        halo = next(e for e in scene.elems if e[0] == "halo" and "某地大风预警" in e[5])
        self.assertEqual(halo[4], preview.WHITE)
        # 其他颜色预警没有描边
        yellow_scene = preview.build_scene(FONTS, SCHEDULE,
                                           {**base, "alert": "某地大风预警", "alert_level": "黄色"}, {}, now)
        self.assertFalse(any(e[0] == "halo" for e in yellow_scene.elems))
        # 旧数据没有 alert_level 时从标题兜底
        scene = preview.build_scene(FONTS, SCHEDULE,
                                    {**base, "alert": "某地大风黄色预警"}, {}, now)
        fills = [e[5] for e in scene.elems
                 if e[0] == "rfill" and e[2] == 62 and e[4] == 95]
        self.assertEqual(fills, [preview.YELLOW])

    def test_multiple_alerts_stacked(self):
        now = datetime(2026, 9, 14, 8, 30)
        base = {"valid": True, "text": "晴", "temp": "18", "high": "20", "low": "10"}
        alerts = [{"text": "大雾", "level": "黄色"}, {"text": "寒潮", "level": "蓝色"},
                  {"text": "大风", "level": "橙色"}]
        scene = preview.build_scene(FONTS, SCHEDULE,
                                    {**base, "alerts": alerts, "alert_count": 3}, {}, now)
        lines = _texts(scene)
        self.assertIn("▲ 大雾", lines)
        self.assertIn("▲ 寒潮", lines)
        self.assertIn("▲ 大风", lines)
        # 三个短标签宽度放得下：同一行（y=56）从右往左排列
        row0 = {}
        for e in scene.elems:
            if e[2] == 56 and e[4] == 56 + preview.ALERT_TAG_H - 1:
                if e[0] in ("fill", "rfill"):
                    row0[e[1]] = e[5]
                elif e[0] in ("dfill", "rdfill"):
                    row0[e[1]] = (e[5], e[6])
        self.assertEqual(set(row0.values()),
                         {preview.YELLOW, preview.BLUE, (preview.RED, preview.YELLOW)})
        # 一行排满后换到下一行（y=77）
        long_alerts = [{"text": f"雷雨大风橙色预警{i}", "level": "橙色"} for i in range(3)]
        scene = preview.build_scene(FONTS, SCHEDULE,
                                    {**base, "alerts": long_alerts, "alert_count": 3}, {}, now)
        rows = {e[2] for e in scene.elems
                if e[0] in ("dfill", "rdfill") and e[4] == e[2] + preview.ALERT_TAG_H - 1}
        self.assertGreaterEqual(len(rows), 2)
        # 超过 4 条时最后一条加 +N
        many = [{"text": f"预警{i}", "level": "黄色"} for i in range(6)]
        scene = preview.build_scene(FONTS, SCHEDULE,
                                    {**base, "alerts": many, "alert_count": 6}, {}, now)
        self.assertTrue(any("+2" in t for t in _texts(scene)))
        # 放不下的预警另起黑色色块、白字「▲+N」
        overflow_bg = [e for e in scene.elems if e[0] == "rfill" and e[5] == preview.BLACK]
        self.assertTrue(overflow_bg)
        overflow_text = next(e for e in scene.elems
                             if e[0] == "text" and e[5].startswith("▲+"))
        self.assertEqual(overflow_text[4], preview.WHITE)

    def test_rain_and_alert_coexist(self):
        now = datetime(2026, 9, 14, 8, 30)
        weather = {**WEATHER, "rain_stop_in_hours": 3,
                   "alerts": [{"text": "大风", "level": "蓝色"}]}
        scene = preview.build_scene(FONTS, SCHEDULE, weather, {}, now)
        lines = _texts(scene)
        self.assertIn("▲ 大风蓝色预警", lines)
        self.assertIn("3h后雨停", lines)
        self.assertTrue(any(e[:6] == ("rfill",280,62,460,95,preview.BLUE) for e in scene.elems))
        rain = next(e for e in scene.elems if e[0] == "routline")
        self.assertEqual((rain[2],rain[3],rain[5],rain[7]), (102,460,preview.BLUE,preview.ALERT_TAG_RADIUS))

    def test_shared_weather_layout(self):
        for life in (False, True):
            for count in (0, 1, 2, 4, 6):
                s = preview.Scene(FONTS)
                alerts = [dict(text="大风",level="黄色")] * count
                preview.weather_alerts(s,FONTS,dict(alerts=alerts,rain_in_hours=3),160,life)
                rain = next(e for e in s.elems if e[0]=="routline" and e[5]==preview.BLUE)
                for fill in s.elems:
                    if fill[0] == "rfill" and fill[5] == preview.YELLOW:
                        self.assertIn(("routline", *fill[1:5], preview.BLACK, 1, fill[6]), s.elems)
                height = 27 if life else 24
                self.assertEqual(rain[4]-rain[2]+1, height)
                boxes = [e for e in s.elems if e[0] in ("rfill", "routline")]
                for box in boxes:
                    self.assertLess(box[4], 149 if life else 140)
                    if count != 1:
                        self.assertEqual(box[4]-box[2]+1, height)
                        self.assertIn(box[2], [56+i*(height+3) for i in range(3)])
                    elif box[0] == "rfill":
                        self.assertEqual(box[4]-box[2]+1, 34)
                self.assertEqual(rain[5], preview.BLUE)
                self.assertIn("3h后小雨", _texts(s))
                if count == 1:
                    self.assertEqual(rain[2],110 if life else 102)
                    self.assertIn("▲ 大风黄色预警", _texts(s))
                elif count > 1:
                    self.assertIn("▲ 大风", _texts(s))
                    if count > 4:
                        self.assertIn("▲+2", _texts(s))

    def test_running_status_is_red_pill(self):
        now = datetime(2026, 9, 14, 8, 30)  # 课程A 正在上
        scene = preview.build_scene(FONTS, SCHEDULE, WEATHER, {}, now)
        label = next(e for e in scene.elems if e[0] == "text" and e[5] == "正在上")
        self.assertEqual(label[4], preview.WHITE, "正在上应为反色白字")
        pill = next(e for e in scene.elems
                    if e[0] == "rfill" and e[5] == preview.RED and e[2] == 148)
        self.assertEqual(pill[1], 18)
        self.assertEqual(pill[4], 183)
        self.assertEqual(pill[6], preview.STATUS_PILL_RADIUS)
        # 文字必须落在红色标签内
        self.assertGreater(label[1], pill[1])
        self.assertLess(label[1], pill[3])

    def test_rain_hint_formats(self):
        now = datetime(2026, 9, 14, 8, 30)
        weather = {**WEATHER, "rain_in_hours": 2, "rain_text": "小雨"}
        self.assertIn("2h后小雨", _texts(preview.build_scene(FONTS, SCHEDULE, weather, {}, now)))
        weather = {**WEATHER, "rain_in_hours": 2, "rain_text": "中雨"}
        self.assertIn("2h后中雨", _texts(preview.build_scene(FONTS, SCHEDULE, weather, {}, now)))
        weather = {**WEATHER, "rain_in_hours": 2}
        self.assertIn("2h后小雨", _texts(preview.build_scene(FONTS, SCHEDULE, weather, {}, now)))
        weather = {**WEATHER, "rain_stop_in_hours": 3}
        self.assertIn("3h后雨停", _texts(preview.build_scene(FONTS, SCHEDULE, weather, {}, now)))

    def test_minutes_to_next_course(self):
        now = datetime(2026, 9, 14, 8, 30)  # 周一 08:30，课程A 08:20-09:55 正在上课
        self.assertEqual(preview.minutes_to_next_course(SCHEDULE, now), 0)
        after = datetime(2026, 9, 14, 10, 0)  # 课程已结束，下周一同一时间
        self.assertEqual(preview.minutes_to_next_course(SCHEDULE, after),
                         7 * 1440 + 8 * 60 + 20 - 10 * 60)
        empty = {"courses": []}
        self.assertEqual(preview.minutes_to_next_course(empty, now), -1)


if __name__ == "__main__":
    unittest.main()
