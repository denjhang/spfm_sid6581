#!/usr/bin/env python3
"""serve.py - 本地起一个只读 HTTP 服务，把模拟器和走查证据一起端出来。

为什么要它：index.html 直接双击打开时浏览器不给 fetch 本地文件（file:// 的
CORS 限制），只能手动拖文件进去。起个服务就能自动载入 walkout/ 里的
WTRACE*.BIN 和 WSHOT*.txt，刷新页面即最新数据。

    python nuttx-build/simh5/serve.py            # 默认 8765
    python nuttx-build/simh5/serve.py --port 9000

打开 http://127.0.0.1:8765/

路由：
    /                  -> simh5/index.html
    /walkout.json      -> walkout/ 下所有 .BIN/.txt 的文件名清单
    /walkout/<name>    -> walkout/<name>（也在 trace/ 子目录里找）
"""

import argparse
import json
import os
import posixpath
import urllib.parse
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.dirname(HERE)
WALK = os.path.join(BUILD, "walkout")

MIME = {
    ".bin": "application/octet-stream",
    ".txt": "text/plain; charset=utf-8",
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".png": "image/png",
    ".json": "application/json",
}


def listing():
    """walkout 里的证据文件清单。

    只列 .BIN 和 .txt —— .png 是渲染出来的中间产物，模拟器不需要。
    trace 子目录里的 BIN 用相对路径列出来，方便前端按原名取。
    """
    out = []
    if not os.path.isdir(WALK):
        return out
    for root, _dirs, files in os.walk(WALK):
        for f in files:
            if not f.lower().endswith((".bin", ".txt")):
                continue
            rel = os.path.relpath(os.path.join(root, f), WALK)
            out.append(rel.replace("\\", "/"))
    return sorted(out)


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw):
        super().__init__(*a, directory=HERE, **kw)

    def log_message(self, fmt, *args):
        # 别每帧刷一行；只在出错时说话
        if args and str(args[1] if len(args) > 1 else "").startswith(("4", "5")):
            super().log_message(fmt, *args)

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        path = posixpath.normpath(urllib.parse.unquote(path))

        if path in ("/", "/index.html"):
            return self._file(os.path.join(HERE, "index.html"))

        if path == "/walkout.json":
            body = json.dumps(listing()).encode()
            self.send_response(200)
            self.send_header("Content-Type", MIME[".json"])
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)
            return

        if path.startswith("/walkout/"):
            name = path[len("/walkout/"):]
            # 先按原样找，再落到 trace/ 子目录（前端只用一个平铺名字）
            for cand in (name, posixpath.join("trace", posixpath.basename(name))):
                full = os.path.normpath(os.path.join(WALK, cand.replace("/", os.sep)))
                if full.startswith(WALK) and os.path.isfile(full):
                    return self._file(full)
            self.send_error(404, "no such trace")
            return

        # 其它静态文件（index.html 同目录）
        full = os.path.normpath(os.path.join(HERE, path.lstrip("/")))
        if full.startswith(HERE) and os.path.isfile(full):
            return self._file(full)

        self.send_error(404)

    def _file(self, full):
        try:
            with open(full, "rb") as f:
                body = f.read()
        except OSError as e:
            return self.send_error(404, str(e))
        ext = os.path.splitext(full)[1].lower()
        self.send_response(200)
        self.send_header("Content-Type", MIME.get(ext, "application/octet-stream"))
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--host", default="127.0.0.1")
    args = ap.parse_args()

    n = len(listing())
    print("SH1107 simulator  http://%s:%d/" % (args.host, args.port))
    print("evidence dir      %s  (%d files)" % (WALK, n))
    if not n:
        print("  (walkout is empty -- run `python nuttx-build/run_walk.py` first,")
        print("   or just drag WTRACE*.BIN into the page)")

    srv = ThreadingHTTPServer((args.host, args.port), Handler)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
