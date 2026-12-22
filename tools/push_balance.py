# -*- coding: utf-8 -*-
"""把余额数据推给设备（POST /api/balance），用于二次开发或从其他数据源接入。

设备端不再内置任何校园卡抓取逻辑，余额数据由外部写入；格式见 README.dev.md。

用法：
    # 把 server/balance.json 推给设备
    python tools/push_balance.py --device 192.168.1.111 --file server/balance.json

    # 直接传一段 JSON
    python tools/push_balance.py --device http://192.168.1.111 -d '{"electricity":{"balance":80.5}}'

    # 从标准输入读 JSON
    type balance.json | python tools/push_balance.py --device 192.168.1.111

    # 读取设备当前保存的余额数据
    python tools/push_balance.py --device 192.168.1.111 --get
"""

from __future__ import annotations

import argparse
import json
import sys
import urllib.error
import urllib.request


def normalize_base(device: str) -> str:
    device = device.strip().rstrip("/")
    if not device.startswith(("http://", "https://")):
        device = "http://" + device
    return device


def strip_notes(value):
    """去掉 JSON 里的说明字段（_开头），设备不需要。"""
    if isinstance(value, dict):
        return {
            k: strip_notes(v)
            for k, v in value.items()
            if not (isinstance(k, str) and k.startswith("_"))
        }
    if isinstance(value, list):
        return [strip_notes(v) for v in value]
    return value


def request(url: str, payload: bytes | None, timeout: float = 8.0) -> dict:
    headers = {"Accept": "application/json"}
    if payload is not None:
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(
        url,
        data=payload,
        headers=headers,
        method="POST" if payload is not None else "GET",
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            body = resp.read().decode("utf-8", errors="replace")
            return json.loads(body)
    except urllib.error.HTTPError as exc:
        body = exc.read().decode("utf-8", errors="replace")
        try:
            return json.loads(body)
        except Exception:  # noqa: BLE001
            return {"ok": False, "error": f"HTTP {exc.code}: {body[:200]}"}
    except Exception as exc:  # noqa: BLE001
        return {"ok": False, "error": str(exc)}


def main() -> int:
    parser = argparse.ArgumentParser(description="给 StateScreen 设备写入余额数据")
    parser.add_argument("--device", required=True, help="设备 IP 或地址，如 192.168.1.111")
    parser.add_argument("--file", help="余额 JSON 文件路径（如 server/balance.json）")
    parser.add_argument("-d", "--json", dest="json_text", help="直接传入 JSON 字符串")
    parser.add_argument("--get", action="store_true", help="读取设备当前余额数据")
    args = parser.parse_args()

    url = normalize_base(args.device) + "/api/balance"

    if args.get:
        result = request(url, None)
        print(json.dumps(result, ensure_ascii=False, indent=2))
        return 0 if result.get("ok") else 1

    if args.file:
        with open(args.file, "r", encoding="utf-8") as fh:
            data = json.load(fh)
    elif args.json_text is not None:
        data = json.loads(args.json_text)
    elif not sys.stdin.isatty():
        data = json.load(sys.stdin)
    else:
        parser.error("需要 --file、-d/--json，或从标准输入传入 JSON")

    if not isinstance(data, dict):
        print("JSON 顶层需要是对象", file=sys.stderr)
        return 2

    payload = json.dumps(strip_notes(data), ensure_ascii=False).encode("utf-8")
    result = request(url, payload)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0 if result.get("ok") else 1


if __name__ == "__main__":
    raise SystemExit(main())
