# -*- coding: utf-8 -*-
"""通过 Yunzai 课表插件的 HTTP API 获取自己的课表，转换成 StateScreen 格式。

前提（Yunzai 侧）：
  1. 课表插件已启动且 API 服务已开启（默认关闭）：
     在 Guoba →「课表模块设置」→「课表 API」里开启，或在
     plugins/schedule/config/config/schedule.yaml 中设置：
         apiEnabled: true
         apiHost: 0.0.0.0
         apiPort: 3010
  2. 用 QQ 私聊 Bot 发送 `#申请课表API`，拿到绑定的令牌（sc_ 开头，只显示一次）。
  3. 令牌可以用环境变量 SCHEDULE_API_TOKEN 提供，不建议在命令行明文传。

接口（见插件 components/ScheduleApiServer.js）：
  GET /api/schedule
    Authorization: Bearer <令牌>
    If-None-Match: <上次响应的 ETag>      # 可选
  → 200 + 原生课表 JSON；304 表示课表内容未变（不返回响应体）；
    401 token 无效/过期；404 该用户没有课表。

用法：
  # 从 API 拉取并转换为 server/schedule.json（推荐用环境变量传令牌）
  $env:SCHEDULE_API_TOKEN = "sc_xxx"
  python tools\\fetch_schedule_api.py --url http://127.0.0.1:3010

  # 同时写入固件目录的默认课表（之后仍需 gen_font.py 更新字库并重新烧录）
  python tools\\fetch_schedule_api.py --url http://127.0.0.1:3010 --to-firmware

  # 离线测试：直接把 Yunzai 的原生 JSON 文件转换一次
  python tools/fetch_schedule_api.py --from-file path/to/schedule.json
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path

import requests

BASE_DIR = Path(__file__).resolve().parent
ROOT = BASE_DIR.parent
DEFAULT_OUT = ROOT / "server" / "schedule.json"
FIRMWARE_SCHEDULE = ROOT / "firmware" / "hueleaf" / "main" / "standalone" / "schedule_default.json"
DEFAULT_STATE = BASE_DIR / ".schedule_api_state.json"


def convert_native(native: dict) -> dict:
    """把 Yunzai 原生课表 JSON 转成 StateScreen 的 schedule.json 格式。"""
    if not isinstance(native, dict):
        raise ValueError("响应不是 JSON 对象")
    courses = []
    for item in native.get("courses") or []:
        if not isinstance(item, dict):
            continue
        try:
            day = int(item["day"])
        except (KeyError, TypeError, ValueError):
            continue
        weeks = item.get("weeks") or []
        try:
            weeks = sorted(int(w) for w in weeks)
        except (TypeError, ValueError):
            weeks = []
        courses.append(
            {
                "day": day,
                "start": str(item.get("startTime", "")),
                "end": str(item.get("endTime", "")),
                "name": str(item.get("name", "?")),
                "room": str(item.get("location", "")),
                "teacher": str(item.get("teacher", "")),
                "weeks": weeks,
            }
        )
    courses.sort(key=lambda c: (c["day"], c["start"]))
    term_start = str(native.get("semesterStart") or "")
    if len(term_start) >= 10:
        term_start = term_start[:10]
    table_name = native.get("tableName") or ""
    return {
        "_说明": f"从 Yunzai 课表 API 获取（{table_name}）",
        "term_start": term_start,
        "courses": courses,
    }


def write_schedule(data: dict, out_path: Path, to_firmware: bool) -> None:
    text = json.dumps(data, ensure_ascii=False, indent=2) + "\n"
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(text, encoding="utf-8")
    print(f"已写入 {out_path}（{len(data['courses'])} 门课，term_start={data['term_start']}）")
    if to_firmware:
        FIRMWARE_SCHEDULE.write_text(text, encoding="utf-8")
        print(f"已同步到固件默认课表 {FIRMWARE_SCHEDULE}")
        print("提示：如果新课表出现字库外的字符，请运行 python tools\\gen_font.py 重新生成字库并重新烧录固件")


def endpoint_of(url: str) -> str:
    base = url.rstrip("/")
    if base.endswith("/api/schedule"):
        return base
    return base + "/api/schedule"


def load_state(path: Path) -> dict:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError):
        return {}


def save_state(path: Path, state: dict) -> None:
    try:
        path.write_text(json.dumps(state, ensure_ascii=False, indent=2), encoding="utf-8")
    except OSError as exc:
        print(f"警告：保存 ETag 状态失败：{exc}")


def fetch_from_api(args) -> int:
    token = (args.token or os.environ.get("SCHEDULE_API_TOKEN") or "").strip()
    if not token:
        print("缺少令牌：请设置环境变量 SCHEDULE_API_TOKEN，或用 --token 传入。")
        print("令牌获取方式：QQ 私聊 Bot 发送 `#申请课表API`（需要 Bot 主先在课表插件开启 API 服务）。")
        return 2

    endpoint = endpoint_of(args.url)
    state = load_state(Path(args.state_file))
    headers = {"Authorization": f"Bearer {token}", "Accept": "application/json"}
    etag = state.get("etag") if state.get("url") == args.url else None
    if etag:
        headers["If-None-Match"] = etag

    try:
        resp = requests.get(endpoint, headers=headers, timeout=args.timeout)
    except requests.RequestException as exc:
        print(f"请求失败：{exc}")
        print("请确认 Yunzai 正在运行、课表插件 apiEnabled 已开启、地址和端口正确、防火墙放行。")
        return 1

    if resp.status_code == 304:
        print("课表内容未变化（HTTP 304），未修改本地文件。")
        return 0

    if resp.status_code == 200:
        etag_new = resp.headers.get("ETag")
        try:
            native = resp.json()
        except ValueError:
            print("响应不是合法 JSON：", resp.text[:200])
            return 1
        try:
            data = convert_native(native)
        except ValueError as exc:
            print(f"转换失败：{exc}")
            return 1
        write_schedule(data, Path(args.out), args.to_firmware)
        if etag_new:
            save_state(Path(args.state_file), {"url": args.url, "etag": etag_new})
        return 0

    # 错误响应：优先打印服务端 JSON 里的 error/message（不含课表内容与令牌）
    detail = resp.text[:300].strip()
    try:
        payload = resp.json()
        detail = f"{payload.get('error', '')}: {payload.get('message', '')}".strip(": ")
    except ValueError:
        pass
    print(f"API 返回 HTTP {resp.status_code}：{detail}")
    if resp.status_code == 401:
        print("令牌缺失、无效或已过期：QQ 私聊 Bot 发送 `#申请课表API` 重新申请（旧令牌会立即失效）。")
    elif resp.status_code == 404:
        print("该账号尚未设置课表：先在 Bot 里导入课表。")
    return 1


def main() -> int:
    parser = argparse.ArgumentParser(description="通过 Yunzai 课表 API 获取课表并转换为 StateScreen 格式")
    parser.add_argument("--url", default="http://127.0.0.1:3010", help="Yunzai 课表 API 基础地址（默认 http://127.0.0.1:3010）")
    parser.add_argument("--token", default=None, help="API 令牌（建议改用环境变量 SCHEDULE_API_TOKEN）")
    parser.add_argument("--out", default=str(DEFAULT_OUT), help="输出的 schedule.json 路径")
    parser.add_argument("--to-firmware", action="store_true", help="同时写入固件目录 standalone/schedule_default.json")
    parser.add_argument("--state-file", default=str(DEFAULT_STATE), help="保存 ETag 缓存的本地状态文件")
    parser.add_argument("--timeout", type=float, default=20.0, help="HTTP 超时（秒）")
    parser.add_argument("--from-file", default=None, help="离线转换：直接读取 Yunzai 原生课表 JSON 文件")
    args = parser.parse_args()

    if args.from_file:
        try:
            native = json.loads(Path(args.from_file).read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            print(f"读取原生课表失败：{exc}")
            return 1
        try:
            data = convert_native(native)
        except ValueError as exc:
            print(f"转换失败：{exc}")
            return 1
        write_schedule(data, Path(args.out), args.to_firmware)
        return 0

    return fetch_from_api(args)


if __name__ == "__main__":
    sys.exit(main())
