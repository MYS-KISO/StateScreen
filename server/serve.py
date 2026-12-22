# -*- coding: utf-8 -*-
"""本地 HTTP 服务，给墨水屏设备提供画面。

接口：
  GET /version      内容指纹（32 位 md5），设备用来判断要不要刷屏
  GET /frame.raw    172800 字节设备裸帧（480x720 六色，列优先）
  GET /frame.bin    同 /frame.raw（兼容旧地址）
  GET /frame.png    六色 PNG
  GET /preview.png  同 /frame.png（不缓存）
  GET /             自动刷新的预览页

裸帧格式见 render.to_device_frame()。

启动：python serve.py
"""

from __future__ import annotations

import io
import threading
import time
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import render

BASE_DIR = Path(__file__).resolve().parent
_config = render._load_json(BASE_DIR / "config.json", {})
PORT = int(_config.get("port", 8080))

_lock = threading.Lock()
_cache: dict = {"key": None, "raw": b"", "png": b"", "version": ""}


def _data_key() -> tuple:
    """数据文件改动、或者跨分钟了，就重新渲染。"""
    stamps = []
    for name in ("schedule.json", "balance.json", "weather.json", "config.json"):
        path = BASE_DIR / name
        stamps.append(path.stat().st_mtime_ns if path.exists() else 0)
    return (*stamps, time.strftime("%Y%m%d%H%M"))


def _png_bytes(img) -> bytes:
    buf = io.BytesIO()
    img.save(buf, format="PNG", optimize=True)
    return buf.getvalue()


def get_rendered() -> tuple[bytes, bytes, str]:
    """返回 (裸帧, PNG, 内容指纹)。

    指纹来自 stable 渲染（不含顶栏时间与进度条），所以同一分钟内
    多次请求、以及之后内容未变的请求，/version 都保持不变。
    """
    with _lock:
        key = _data_key()
        if _cache["key"] != key:
            now = datetime.now()
            img = render.render(now)
            raw = render.to_device_frame(img)
            png = _png_bytes(img)
            version = render.content_version(now)
            _cache.update(key=key, raw=raw, png=png, version=version)
        return _cache["raw"], _cache["png"], _cache["version"]


def get_raw() -> bytes:
    get_rendered()
    return _cache["raw"]


HTML = """<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<title>StateScreen 预览</title>
<style>
  body {{ background:#1b1b1b; color:#ddd; font-family:system-ui,sans-serif;
         display:flex; flex-direction:column; align-items:center; padding:32px; }}
  h1 {{ font-size:16px; font-weight:400; opacity:.7; }}
  img {{ image-rendering:pixelated; border:1px solid #444;
         width:480px; height:720px; background:#fff; }}
  code {{ background:#000; padding:2px 6px; border-radius:4px; }}
</style>
</head>
<body>
<h1>StateScreen 预览 · 版本 {version}</h1>
<img src="/preview.png" alt="preview">
<p><code>/frame.png</code> · <code>/frame.raw</code> · <code>/version</code> · 每 5 秒自动刷新</p>
<script>setTimeout(() => location.reload(), 5000);</script>
</body>
</html>
"""


class Handler(BaseHTTPRequestHandler):
    # 把默认的每请求一行日志关掉，避免刷屏
    def log_message(self, fmt, *args):
        return

    def do_GET(self):
        path = self.path.split("?", 1)[0]

        if path in ("/", "/index.html"):
            _, _, version = get_rendered()
            body = HTML.format(version=version).encode("utf-8")
            self._send(200, "text/html; charset=utf-8", body, no_cache=True)

        elif path == "/version":
            _, _, version = get_rendered()
            self._send(200, "text/plain; charset=utf-8", version.encode(), no_cache=True)

        elif path in ("/frame.raw", "/frame.bin"):
            raw, _, version = get_rendered()
            self._send(
                200,
                "application/octet-stream",
                raw,
                no_cache=True,
                headers={"X-Frame-Version": version},
            )

        elif path == "/frame.png":
            _, png, _ = get_rendered()
            self._send(200, "image/png", png, no_cache=True)

        elif path == "/preview.png":
            _, png, _ = get_rendered()
            self._send(200, "image/png", png, no_cache=True)

        else:
            self._send(404, "text/plain; charset=utf-8", b"not found")

    def _send(
        self,
        code: int,
        ctype: str,
        body: bytes,
        no_cache: bool = False,
        headers: dict | None = None,
    ):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        if no_cache:
            self.send_header("Cache-Control", "no-store")
        for key, value in (headers or {}).items():
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)


def main():
    server = ThreadingHTTPServer(("0.0.0.0", PORT), Handler)
    print(f"[StateScreen] 监听 0.0.0.0:{PORT}")
    print(f"  预览页: http://127.0.0.1:{PORT}/")
    print(f"  裸帧:   http://127.0.0.1:{PORT}/frame.raw")
    print("  ESP32 里 SS_SERVER_BASE 要填本机局域网 IP，比如 http://192.168.1.100:8080")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\n已停止")


if __name__ == "__main__":
    main()
