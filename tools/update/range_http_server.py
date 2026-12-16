#!/usr/bin/env python3
"""更新の取得（差分・分割ダウンロード・再開）の検証用の、Range 対応の小さな HTTP サーバー。

使い方: python range_http_server.py <配るフォルダ> <ポート> [--no-range] [--slow KB/s] [--log ファイル]
  ・127.0.0.1 だけで待ち受ける。GET / HEAD、Range: bytes=a-b / a- / -n（1 本）に対応（206 + Content-Range）。
  ・--no-range: Range を無視して常に 200 で全体を返す（Range 非対応サーバーの縮退を試す）。
  ・--slow N: 1 接続あたり N KB/s に絞る（分割・並列で速くなるかを見る）。
  ・--log: 受けたリクエスト（メソッド・パス・Range・応答コード・送ったバイト数）を追記する。
GitHub のリリース置き場の代わり。本物のリリースは作らない。
"""
import http.server
import os
import re
import sys
import time


def parse_args(argv):
    root, port = argv[1], int(argv[2])
    opts = {"no_range": False, "slow": 0, "log": None}
    i = 3
    while i < len(argv):
        if argv[i] == "--no-range":
            opts["no_range"] = True
        elif argv[i] == "--slow":
            i += 1
            opts["slow"] = int(argv[i])
        elif argv[i] == "--log":
            i += 1
            opts["log"] = argv[i]
        i += 1
    return root, port, opts


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    root = "."
    opts = {}

    def log_message(self, fmt, *args):  # 標準のログは出さない
        pass

    def _log(self, code, sent):
        path = self.opts.get("log")
        if path:
            with open(path, "a", encoding="utf-8") as f:
                f.write(f"{self.command} {self.path} range={self.headers.get('Range')} -> {code} {sent}\n")

    def _serve(self, head_only):
        rel = self.path.split("?", 1)[0].lstrip("/")
        full = os.path.normpath(os.path.join(self.root, rel))
        if not full.startswith(os.path.normpath(self.root)) or not os.path.isfile(full):
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            self._log(404, 0)
            return
        size = os.path.getsize(full)
        start, end, code = 0, size - 1, 200
        rng = self.headers.get("Range")
        if rng and not self.opts.get("no_range"):
            m = re.match(r"bytes=(\d*)-(\d*)$", rng.strip())
            if m:
                a, b = m.group(1), m.group(2)
                if a == "" and b != "":
                    start, end = max(0, size - int(b)), size - 1
                else:
                    start = int(a)
                    end = int(b) if b else size - 1
                end = min(end, size - 1)
                if start > end or start >= size:
                    self.send_response(416)
                    self.send_header("Content-Range", f"bytes */{size}")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    self._log(416, 0)
                    return
                code = 206
        length = end - start + 1
        self.send_response(code)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Accept-Ranges", "none" if self.opts.get("no_range") else "bytes")
        self.send_header("Content-Length", str(length))
        if code == 206:
            self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.end_headers()
        sent = 0
        if not head_only:
            slow = self.opts.get("slow", 0)
            with open(full, "rb") as f:
                f.seek(start)
                left = length
                while left > 0:
                    n = min(left, 64 * 1024)
                    buf = f.read(n)
                    if not buf:
                        break
                    try:
                        self.wfile.write(buf)
                    except (BrokenPipeError, ConnectionResetError, OSError):
                        break
                    sent += len(buf)
                    left -= len(buf)
                    if slow:
                        time.sleep(len(buf) / (slow * 1024.0))
        self._log(code, sent)

    def do_GET(self):
        self._serve(False)

    def do_HEAD(self):
        self._serve(True)


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 64


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    root, port, opts = parse_args(sys.argv)
    Handler.root = os.path.abspath(root)
    Handler.opts = opts
    srv = Server(("127.0.0.1", port), Handler)
    print(f"serving {Handler.root} on 127.0.0.1:{port}", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
