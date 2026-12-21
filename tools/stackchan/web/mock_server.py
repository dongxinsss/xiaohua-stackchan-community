"""Local preview of the web admin page with fake robot data (PIN 123456).

python3 mock_server.py  ->  http://127.0.0.1:8765/
"""
import json
import random
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

PAGE = Path(__file__).with_name("index.html")
FIELDS = {  # key: (min, max, default) -- mirrors main/boards/m5stack-core-s3/web_config.h
    "wake_near": (20, 80, 35), "wake_far": (20, 90, 45), "wake_win": (1, 30, 3), "wake_on": (0, 1, 1),
    "scan_on": (0, 1, 1), "scan_sec": (5, 300, 15), "quiet_from": (0, 23, 23), "quiet_to": (0, 23, 8),
    "quota_low": (1, 50, 10), "rem_approve": (0, 1, 1), "rem_done": (0, 1, 1), "rem_quota": (0, 1, 1),
    "rem_care": (0, 1, 1), "presence": (0, 1, 1), "wifi_ps": (0, 1, 1), "save_from": (0, 23, 0),
    "save_to": (0, 23, 0),
}
settings = {k: v[2] for k, v in FIELDS.items()} | {"volume": 70, "brightness": 60}
START = time.time()
WAKES = [(40, .3788, .35, False, True), (300, .5330, .35, True, True), (1200, .3966, .45, False, False),
         (2400, .3120, .35, False, True), (3000, .4610, .45, True, False), (4000, .4020, .35, True, True)]


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, code, obj=None, body=None, ctype="application/json"):
        data = body if body is not None else json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def state(self):
        return {
            "status": {"version": "2.2.17", "uptime_s": int(time.time() - START) + 7300, "state": 3,
                       "battery": 91, "charging": True, "heap_free": 66100, "heap_min": 49200,
                       "psram_free": 3620000, "ssid": "HomeWiFi", "ip": "192.168.1.42",
                       "rssi": -58 + random.randint(-2, 2), "time": time.strftime("%Y-%m-%d %H:%M"),
                       "quiet": False, "save_hours": False, "wifi_saving": bool(settings["wifi_ps"]),
                       "wake_need": settings["wake_near"] / 100, "camera": True, "paired": False,
                       "reminders": 0},
            "settings": settings,
            "limits": {k: list(v) for k, v in FIELDS.items()},
            "wakes": [{"ago": a, "prob": p, "need": n, "ok": ok, "near": near} for a, p, n, ok, near in WAKES],
            "locked_s": 0,
        }

    def do_GET(self):
        if self.path == "/":
            self.reply(200, body=PAGE.read_bytes(), ctype="text/html; charset=utf-8")
        elif self.path == "/api/state":
            self.reply(200, self.state())
        else:
            self.reply(404, {"error": "not found"})

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
        if self.path == "/api/pin":
            return self.reply(200, {"shown": True})
        if body.get("pin") != "123456":
            return self.reply(403, {"error": "pin"})
        if self.path == "/api/settings":
            new = settings | {k: v for k, v in body.get("settings", {}).items() if k in settings}
            for k, (lo, hi, _) in FIELDS.items():
                if not lo <= new[k] <= hi:
                    return self.reply(400, {"error": k})
            if new["wake_far"] < new["wake_near"]:
                return self.reply(400, {"error": "wake_far must be >= wake_near"})
            settings.update(new)
            return self.reply(200, self.state())
        if self.path == "/api/reset":
            settings.update({k: v[2] for k, v in FIELDS.items()})
            return self.reply(200, self.state())
        if self.path == "/api/reboot":
            return self.reply(200, {"rebooting": True})
        self.reply(404, {"error": "not found"})


if __name__ == "__main__":
    ThreadingHTTPServer(("127.0.0.1", 8765), Handler).serve_forever()
