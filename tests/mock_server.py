#!/usr/bin/env python3
"""v66 本地模拟服务器 - 按 ESP32 固件 C 代码语义复刻
端口: 28080(模拟80) / 28081(模拟8081)
用途: 开发板不可达时在虚拟环境里跑完整测试套件
启动: .venv/bin/python mock_server.py
"""
import threading, time, secrets, json, os
from http.server import HTTPServer, BaseHTTPRequestHandler
from urllib.parse import urlparse, parse_qs

KEY_LEN = 16
ROTATE_INTERVAL = 30  # 秒
MAX_FILES = 4
MAX_NAME = 128
MAX_SIZE = 8 * 1024 * 1024  # 8MB

class KeyManager:
    def __init__(self):
        self.cur = secrets.token_hex(KEY_LEN // 2)
        self.prev = "0" * KEY_LEN
        self.last_fetch = time.time()
        self.active = True
        self.lock = threading.Lock()
        self._start_rotate()

    def _start_rotate(self):
        def rotate():
            while True:
                time.sleep(ROTATE_INTERVAL)
                with self.lock:
                    if not self.active:
                        self.active = True
                        self.last_fetch = time.time()
                    self.prev = self.cur
                    self.cur = secrets.token_hex(KEY_LEN // 2)
        t = threading.Thread(target=rotate, daemon=True)
        t.start()

    def validate(self, key):
        with self.lock:
            if not self.active or not key:
                return False
            return key == self.cur or key == self.prev

    def mark_fetched(self):
        with self.lock:
            self.last_fetch = time.time()
            # 领取即复活：超时停机后再来领密钥，立即重新激活并发放新密钥，
            # 消除"复活后密钥为空、服务器不可用"的空窗期
            if not self.active or not self.cur:
                self.active = True
                self.cur = secrets.token_hex(KEY_LEN // 2)

    def current(self):
        with self.lock:
            return self.cur

    def should_run(self):
        with self.lock:
            if not self.active:
                return False
            return (time.time() - self.last_fetch) <= ROTATE_INTERVAL

    def notify_timeout(self):
        with self.lock:
            self.active = False
            self.cur = ""
            self.prev = ""

km = KeyManager()

class FileStore:
    def __init__(self):
        self.files = {}  # name -> bytes
        self.lock = threading.Lock()

    def store(self, name, data):
        with self.lock:
            if name in self.files:
                self.files[name] = data
                return True
            if len(self.files) >= MAX_FILES:
                return False
            self.files[name] = data
            return True

    def get(self, name):
        with self.lock:
            return self.files.get(name)

    def purge(self):
        with self.lock:
            self.files.clear()

    def count(self):
        with self.lock:
            return len(self.files)

fs = FileStore()
server8081 = None

def stop_and_purge():
    global server8081
    fs.purge()
    km.notify_timeout()
    if server8081:
        server8081.shutdown()
        server8081.server_close()  # 关闭监听socket，否则复活时绑18081会EADDRINUSE
        server8081 = None
        print("[mock] 8081 stopped and purged")

def restart_8081():
    global server8081
    if server8081:
        return
    server8081 = ReuseHTTPServer(("127.0.0.1", 28081), Handler8081)
    t = threading.Thread(target=server8081.serve_forever, daemon=True)
    t.start()
    print("[mock] 8081 restarted")

def guard_task():
    stopped = False
    while True:
        time.sleep(3)
        if km.should_run():
            if stopped:
                restart_8081()
                stopped = False
        else:
            if not stopped:
                stop_and_purge()
                stopped = True

class ReuseHTTPServer(HTTPServer):
    allow_reuse_address = True
    allow_reuse_port = True

class Handler80(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args): pass

    def do_GET(self):
        parsed = urlparse(self.path)
        if parsed.path == "/api/fskey":
            km.mark_fetched()
            restart_8081()
            body = json.dumps({"ok": True, "key": km.current()}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(body)
        elif parsed.path == "/api/download":
            qs = parse_qs(parsed.query)
            key = qs.get("key", [""])[0]
            if not km.validate(key):
                self.send_error(403, "invalid key")
                return
            self.send_response(200)
            self.end_headers()
            self.wfile.write(b"mock_download_data")
        else:
            self.send_response(200)
            self.end_headers()
            self.wfile.write(b"OK")
    def do_POST(self):
        parsed = urlparse(self.path)
        if parsed.path == "/api/upload":
            qs = parse_qs(parsed.query)
            key = qs.get("key", [""])[0]
            if not km.validate(key):
                self.send_error(403, "invalid key")
                return
            self.send_response(200)
            self.end_headers()
            self.wfile.write(b"OK")
        else:
            self.send_response(404)
            self.end_headers()

class Handler8081(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args): pass
    def do_GET(self):
        parsed = urlparse(self.path)
        if parsed.path == "/api/fskey":
            km.mark_fetched()
            body = json.dumps({"ok": True, "key": km.current()}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(body)
            return
        if parsed.path.startswith("/file/"):
            qs = parse_qs(parsed.query)
            key = qs.get("key", [""])[0]
            if not km.validate(key):
                self.send_error(403, "invalid or missing key")
                return
            name = parsed.path[6:]  # strip /file/
            data = fs.get(name)
            if data is None:
                self.send_error(404, "not found")
                return
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(data)
            return
        self.send_error(404)

    def do_POST(self):
        parsed = urlparse(self.path)
        if parsed.path == "/upload":
            qs = parse_qs(parsed.query)
            key = qs.get("key", [""])[0]
            name = qs.get("name", [""])[0]
            if not km.validate(key):
                self.send_error(403, "invalid or missing key")
                return
            if not name:
                self.send_error(400, "missing ?name=")
                return
            content_len = int(self.headers.get("Content-Length", 0))
            if content_len <= 0 or content_len > MAX_SIZE:
                self.send_response(500)
                self.send_header("Access-Control-Allow-Origin", "*")
                self.end_headers()
                self.wfile.write(b"file too large for ESP32 RAM")
                return
            data = self.rfile.read(content_len)
            if not fs.store(name, data):
                self.send_error(500, "too many files")
                return
            body = json.dumps({"ok": True, "name": name, "size": len(data)}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_error(404)

if __name__ == "__main__":
    threading.Thread(target=guard_task, daemon=True).start()
    s80 = ReuseHTTPServer(("127.0.0.1", 28080), Handler80)
    threading.Thread(target=s80.serve_forever, daemon=True).start()
    restart_8081()
    print("[mock] v66 simulator running: port 28080 (main) / 28081 (file)")
    print("[mock] Run: .venv/bin/python test_v66_mock.py")
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass
