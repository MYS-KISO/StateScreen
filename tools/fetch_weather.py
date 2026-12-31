# -*- coding: utf-8 -*-
"""抓取小米天气，写入 server/weather.json。

## 接口

    GET https://weatherapi.market.xiaomi.com/wtr-v3/weather/all
        参数：latitude longitude locale=zh_cn isGlobal=false device=mi appKey=weather20151024
        签名：sign = md5(参数按 key 升序拼接)

返回里我们用到的部分：

    current.temperature / feelsLike / humidity / weather(代码)
    forecastDaily.temperature.value[0] = {from: 最高, to: 最低}
    forecastHourly.weather.value / pubTime   逐小时天气代码
    alerts                                   预警列表（无预警时是空数组）

## 天气代码

小米这套代码和和风天气一致：0=晴 1=多云 2=阴 3=阵雨 7=小雨 ...

用法：python fetch_weather.py
"""

from __future__ import annotations

import hashlib
import json
from datetime import datetime, timedelta
from pathlib import Path

import requests

BASE_DIR = Path(__file__).resolve().parent
WEATHER_PATH = BASE_DIR.parent / "server" / "weather.json"
CONFIG_PATH = BASE_DIR.parent / "server" / "config.json"

API = "https://weatherapi.market.xiaomi.com/wtr-v3/weather/all"
APP_KEY = "weather20151024"

WEATHER_TEXT = {
    0: "晴",
    1: "多云",
    2: "阴",
    3: "阵雨",
    4: "雷阵雨",
    5: "雷阵雨伴冰雹",
    6: "雨夹雪",
    7: "小雨",
    8: "中雨",
    9: "大雨",
    10: "暴雨",
    11: "大暴雨",
    12: "特大暴雨",
    13: "阵雪",
    14: "小雪",
    15: "中雪",
    16: "大雪",
    17: "暴雪",
    18: "雾",
    19: "冻雨",
    20: "沙尘暴",
    21: "小到中雨",
    22: "中到大雨",
    23: "大到暴雨",
    24: "暴雨到大暴雨",
    25: "大暴雨到特大暴雨",
    26: "小到中雪",
    27: "中到大雪",
    28: "大到暴雪",
    29: "浮尘",
    30: "扬沙",
    31: "强沙尘暴",
    32: "浓雾",
    33: "强浓雾",
    34: "中度霾",
    35: "重度霾",
    36: "严重霾",
    37: "大雾",
    38: "特强浓雾",
}

# 需要带伞的代码
RAIN_CODES = {3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 19, 21, 22, 23, 24, 25}


def load_config() -> dict:
    try:
        with CONFIG_PATH.open("r", encoding="utf-8") as fh:
            return json.load(fh)
    except (OSError, json.JSONDecodeError):
        return {}


def fetch(cfg: dict) -> dict:
    params = {
        "latitude": str(cfg.get("latitude", 30.83)),
        "longitude": str(cfg.get("longitude", 121.51)),
        "locale": "zh_cn",
        "isGlobal": "false",
        "device": "mi",
        "appKey": APP_KEY,
    }
    query = "&".join(f"{k}={params[k]}" for k in sorted(params))
    sign = hashlib.md5(query.encode()).hexdigest()

    response = requests.get(
        f"{API}?{query}&sign={sign}",
        headers={
            "User-Agent": (
                "Mozilla/5.0 (Linux; Android 13; 22021211RC) "
                "AppleWebKit/537.36 (KHTML, like Gecko) "
                "Chrome/120.0 Mobile Safari/537.36"
            )
        },
        timeout=15,
    )
    response.raise_for_status()
    return response.json()


def _value(node: dict | None) -> str:
    return str((node or {}).get("value", ""))


def _hourly_start(data: dict, now: datetime):
    """逐小时预报的起点与天气代码数组（起点按 now 的时区对齐）。"""
    hourly = data.get("forecastHourly") or {}
    weather = hourly.get("weather") or {}
    codes = weather.get("value") or []
    pub = weather.get("pubTime")
    if not codes or not pub:
        return None, []
    try:
        start = datetime.fromisoformat(pub)
    except ValueError:
        return None, []
    # pubTime 可能不带时区，而 now 通常是 aware，直接比较会 TypeError
    if start.tzinfo is None and now.tzinfo is not None:
        start = start.replace(tzinfo=now.tzinfo)
    elif start.tzinfo is not None and now.tzinfo is not None:
        start = start.astimezone(now.tzinfo)
    return start, codes


def find_rain(data: dict, now: datetime, horizon_hours: int = 9) -> tuple[int, str] | None:
    """没在下雨时：找未来第一场雨，返回 (几小时后, 雨型文字)。"""
    start, codes = _hourly_start(data, now)
    if start is None:
        return None
    for index, code in enumerate(codes[:horizon_hours]):
        try:
            code_int = int(code)
        except (TypeError, ValueError):
            continue
        if code_int not in RAIN_CODES:
            continue
        moment = start + timedelta(hours=index)
        if moment <= now:
            continue
        hours = max(1, round((moment - now).total_seconds() / 3600))
        return hours, WEATHER_TEXT.get(code_int, "小雨")
    return None


def find_rain_stop(data: dict, now: datetime, horizon_hours: int = 9) -> int | None:
    """正在下雨时：找未来第一个不下雨的小时，返回几小时后雨停。"""
    start, codes = _hourly_start(data, now)
    if start is None:
        return None
    for index, code in enumerate(codes[:horizon_hours]):
        try:
            code_int = int(code)
        except (TypeError, ValueError):
            continue
        if code_int in RAIN_CODES:
            continue
        moment = start + timedelta(hours=index)
        if moment <= now:
            continue
        return max(1, round((moment - now).total_seconds() / 3600))
    return None


def parse(data: dict, now: datetime | None = None) -> dict:
    now = now or datetime.now().astimezone()

    current = data.get("current") or {}
    daily = data.get("forecastDaily") or {}

    try:
        code = int(current.get("weather", -1))
    except (TypeError, ValueError):
        code = -1

    temps = (daily.get("temperature") or {}).get("value") or []
    high = low = None
    if temps:
        high = temps[0].get("from")
        low = temps[0].get("to")

    if code in RAIN_CODES:
        # 正在下雨：提示雨停时间，不再提示“几小时后下雨”
        rain = None
        rain_stop = find_rain_stop(data, now)
    else:
        rain = find_rain(data, now)
        rain_stop = None

    alert = ""
    alert_level = ""
    alert_title = ""
    raw_alerts = [a for a in (data.get("alerts") or []) if isinstance(a, dict)]
    # 小米接口会把同一条预警重复推送（例如 10:00 和 10:05 各一条，
    # 种类/标题/等级完全相同）：按（种类, 等级）去重，重复时保留 pubTime 更新的那条。
    deduped: dict[tuple, tuple] = {}
    order = []
    for item in raw_alerts:
        title = (item.get("title") or item.get("type") or item.get("buttonName")
                 or "天气预警")
        kind = (item.get("type") or item.get("title") or item.get("buttonName")
                or "天气预警")
        level = item.get("level") or ""
        if not level:
            for ch in ("红", "橙", "黄", "蓝"):
                if f"{ch}色预警" in title:
                    level = f"{ch}色"
                    break
        rank = next((r for r, ch in enumerate(("蓝", "黄", "橙", "红"), start=1)
                     if ch in level), 0)
        pub = str(item.get("pubTime") or "")
        key = (kind, level)
        entry = (rank, kind, level, title, pub)
        if key not in deduped:
            deduped[key] = entry
            order.append(key)
        elif pub > deduped[key][4]:
            deduped[key] = entry
    # 全部预警按等级从高到低排序（红>橙>黄>蓝，同级保持接口顺序），
    # 画面每行显示一个种类（type），颜色代表等级。
    ranked = [deduped[k] for k in order]
    ranked.sort(key=lambda item: -item[0])
    alert_count = len(ranked)
    alerts_out = [{"text": kind, "level": level} for _, kind, level, _, _ in ranked]
    if ranked:
        _, alert, alert_level, alert_title, _ = ranked[0]

    aqi_node = data.get("aqi") or {}

    return {
        "code": code,
        "text": WEATHER_TEXT.get(code, "未知"),
        "temp": _value(current.get("temperature")),
        "feels": _value(current.get("feelsLike")),
        "humidity": _value(current.get("humidity")),
        "high": high,
        "low": low,
        "aqi": aqi_node.get("aqi"),
        "rain_in_hours": rain[0] if rain else None,
        "rain_text": rain[1] if rain else "",
        "rain_stop_in_hours": rain_stop or 0,
        "alerts": alerts_out,
        "alert": alert,
        "alert_title": alert_title,
        "alert_level": alert_level,
        "alert_count": alert_count,
        "updated": now.isoformat(timespec="seconds"),
    }


def main() -> None:
    cfg = load_config()
    try:
        data = fetch(cfg)
        weather = parse(data)
    except Exception as exc:  # noqa: BLE001
        print(f"天气抓取失败（保留旧值）: {exc}")
        return

    with WEATHER_PATH.open("w", encoding="utf-8") as fh:
        json.dump(weather, fh, ensure_ascii=False, indent=2)

    summary = f"{weather['text']} {weather['temp']}℃（{weather['low']}~{weather['high']}℃）"
    print(f"天气: {summary}")
    if weather["rain_stop_in_hours"]:
        print(f"降水: {weather['rain_stop_in_hours']} 小时后雨停")
    elif weather["rain_in_hours"]:
        print(f"降水: {weather['rain_in_hours']} 小时后{weather['rain_text']}")
    if weather["alert"]:
        print(f"预警: {weather['alert']}")
    print(f"已更新 {WEATHER_PATH}")


if __name__ == "__main__":
    main()
