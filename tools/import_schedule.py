# -*- coding: utf-8 -*-
"""把 Yunzai 课表插件的数据导入成 StateScreen 的 schedule.json。

源：Yunzai 课表插件导出的原生 JSON 文件（命令行参数传入）
目标：server/schedule.json

字段映射：
    name        -> name
    teacher     -> teacher
    location    -> room
    day         -> day
    startTime   -> start
    endTime     -> end
    weeks       -> weeks
    semesterStart -> term_start

用法：python import_schedule.py [源文件路径]
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

BASE_DIR = Path(__file__).resolve().parent
DST = BASE_DIR.parent / "server" / "schedule.json"
BACKUP = BASE_DIR.parent / "server" / "schedule.example.json"

DEFAULT_SRC = BASE_DIR / "schedule_native.json"


def main() -> None:
    src_path = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_SRC
    if not src_path.exists():
        raise SystemExit(f"找不到源文件: {src_path}")

    with src_path.open("r", encoding="utf-8") as fh:
        src = json.load(fh)

    raw_courses = src.get("courses") or []
    if not raw_courses:
        raise SystemExit("源文件里没有 courses")

    courses = []
    for item in raw_courses:
        courses.append(
            {
                "day": int(item["day"]),
                "start": item["startTime"],
                "end": item["endTime"],
                "name": item.get("name", "?"),
                "room": item.get("location", ""),
                "teacher": item.get("teacher", ""),
                "weeks": sorted(int(w) for w in item.get("weeks") or []),
            }
        )

    courses.sort(key=lambda c: (c["day"], c["start"]))

    result = {
        "_说明": f"从 Yunzai schedule 导入（{src.get('tableName', '')}）",
        "term_start": src.get("semesterStart", ""),
        "courses": courses,
    }

    # 首次导入时把原来的示例课表留一份
    if DST.exists() and not BACKUP.exists():
        BACKUP.write_text(DST.read_text(encoding="utf-8"), encoding="utf-8")
        print(f"已备份示例课表到 {BACKUP.name}")

    DST.write_text(
        json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )

    print(f"学期起始: {result['term_start']}")
    print(f"导入课程: {len(courses)} 门")
    for day in range(1, 8):
        same_day = [c for c in courses if c["day"] == day]
        if same_day:
            print(f"  周{day}: {len(same_day)} 门  首节 {same_day[0]['start']}")
    print(f"已写入 {DST}")


if __name__ == "__main__":
    main()
