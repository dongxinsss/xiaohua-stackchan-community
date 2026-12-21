import json
import os
from pathlib import Path
import pty
import select
import shlex
import signal
import subprocess
import sys
import tempfile
import time
import unittest

import monitor as m
import quotas as q

BUILD = Path(__file__).resolve().parents[2]/"build"
NOW = 1800000000


class Quotas(unittest.TestCase):
    def test_windows(self):
        d = {"limitId": "codex", "primary": {"windowDurationMins": 10080, "usedPercent": 60},
             "secondary": {"windowDurationMins": 300, "usedPercent": 100, "resetsAt": NOW+20}}
        self.assertEqual(q.codex({"rateLimitsByLimitId": {"codex": d}}), ((0, NOW+20), (40, None)))
        d["limitId"] = "other"
        self.assertEqual(q.codex({"rateLimits": d}), q.EMPTY)
        self.assertEqual(q.codex({"rateLimits": {"primary": {"usedPercent": 88}}}), q.EMPTY)
        self.assertEqual(q.claude({"rate_limits": {"five_hour": {"used_percentage": 99.9},
                                                   "seven_day": {"used_percentage": 0}}}),
                         ((1, None), (100, None)))

    def test_stale(self):
        meter = q.Meter(enabled=False)
        pair = ((12, NOW+1), (None, NOW+4000))
        meter.values[0] = NOW, pair
        meter.values[1] = NOW, pair
        self.assertEqual(meter.read(NOW)[0], (12, 1))
        self.assertEqual(meter.read(NOW+1)[0], (None, None))
        self.assertEqual(meter.read(NOW+300)[1], (None, 3700))
        self.assertEqual(meter.read(NOW+300)[3], (None, None))
        self.assertEqual(meter.read(NOW+1800), list(q.EMPTY)*3)
        self.assertEqual(q.seconds(((40, NOW+19000), (0, NOW)), NOW), ((40, None), (None, None)))

    def test_groups(self):
        data = {"quotaSummary": {"groups": [
            {"displayName": "Gemini", "buckets": [
                {"refreshWindowLabel": "5-hour", "remainingFraction": .2, "resetTime": "2026-01-01T00:00:00Z"},
                {"window": "weekly", "remainingAmount": "8", "reset_time": {"seconds": "1234"}}]},
            {"displayName": "Claude + GPT", "buckets": [
                {"window": "WEEKLY", "remainingPercentage": 90}]}]}}
        self.assertEqual(q.antigravity(data), ("Gemini", ((20, 1767225600), (None, 1234))))
        self.assertEqual(q.antigravity(data, "Claude + GPT")[1], ((None, None), (90, None)))
        self.assertEqual(q.antigravity(data, "none")[1], q.EMPTY)
        text = "Gemini  5 hour limit  65%   2h 23m\nGemini  Weekly  56%  1d 2h"
        self.assertEqual(q.antigravity({"response": text}, now=0)[1], ((65, 8580), (56, 93600)))

    def test_agy_rows(self):
        rows = [{"modelGroup": "Gemini", "limit": "5h", "left": "45%", "resets": NOW},
                {"modelGroup": "Gemini", "limit": "Weekly", "left": "45", "reset": NOW+5}]
        self.assertEqual(q.antigravity({"rows": rows})[1], ((45, NOW), (None, NOW+5)))

    def test_agy_official_payload(self):
        tab = "Gemini Models\tFive Hour Limit Remaining\t88%\t2026-01-01T00:00:00Z\n"
        data = {"response": tab, "command": {"name": "usage", "data": {"groups": [
            {"name": "Claude and GPT models", "buckets": [{"window": "weekly", "remaining_fraction": .25}]},
            {"name": "Gemini Models", "buckets": [
                {"window": "5h", "remaining_fraction": 1, "reset_time": NOW+18033},
                {"window": "weekly", "remaining_fraction": .84, "reset_time": NOW+40000}]}]}}}
        name, pair = q.antigravity(json.dumps(data))
        self.assertEqual(name, "Gemini Models")
        self.assertEqual(q.seconds(pair, NOW, agy=True), ((100, 18000), (84, 40000)))
        self.assertEqual(q.seconds(pair, NOW+40, agy=True)[0], (100, 17993))
        self.assertEqual(q.seconds(pair, NOW-35, agy=True)[0], (100, None))
        self.assertEqual(q.antigravity({"response": tab}), ("Gemini Models", ((88, 1767225600), (None, None))))

    def test_claude_cache(self):
        path = Path(tempfile.mkdtemp(dir=BUILD))/"quota"
        meter = q.Meter(enabled=False)
        now = int(time.time())
        pair = ((12, now+10), (80, now+3600))
        q.save_claude(pair, "desktop", path, now-1801)
        self.assertIsNone(meter.load_claude(path))
        q.save_claude(pair, "desktop", path, now-120)
        self.assertEqual(meter.load_claude(path), ("desktop", now-120))
        self.assertEqual(meter.read(now)[:2], [(12, 10), (80, 3600)])
        self.assertEqual(meter.read(now+10)[0], (None, None))
        self.assertEqual(meter.read(now+1680)[:2], list(q.EMPTY))
        self.assertIsNone(meter.load_claude(path))
        self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        q.save_claude(((11, now+10), (75, now+3600)), path=path, stamp=now-1)
        self.assertEqual(meter.load_claude(path), ("statusline", now-1))
        self.assertEqual(meter.read(now)[0], (11, 10))

    def test_older_snapshot_never_replaces_newer(self):
        path = Path(tempfile.mkdtemp(dir=BUILD))/"quota"
        now = int(time.time())
        q.save_claude(((50, now+100), (60, now+3600)), "desktop", path, now-10)
        q.save_claude(((90, now+100), (95, now+3600)), "desktop", path, now-500)   # Late import.
        self.assertEqual(q.cached_stamp(path), now-10)
        meter = q.Meter(enabled=False)
        self.assertEqual(meter.load_claude(path), ("desktop", now-10))
        self.assertEqual(meter.read(now)[0][0], 50)
        q.save_claude(((40, now+100), (55, now+3600)), path=path, stamp=now)        # Newer wins.
        self.assertEqual(q.cached_stamp(path), now)

    def test_filter(self):
        for value in [None, {}, "0", True, -1, 101, float("nan")]:
            self.assertEqual(q.window({"usedPercent": value}), (None, None))
        meter = q.Meter(enabled=False)
        meter.accept(b"Q101----------000----------")
        self.assertFalse(meter.values)

    def test_frames(self):
        rows = [("I", 0, 0)]*3
        data = [(0, 18000), (100, 604800), (None, 5), (15, None), *q.EMPTY]
        packet = m.frame(rows, data)
        self.assertEqual(len(packet), 88)
        bad = [packet[:k]+bytes([packet[k]^1])+packet[k+1:] for k in range(87)]
        bad.extend(m.frame(rows, [item]+data[1:]) for item in [(101, 50), (20, 0), (1, 18001)])
        stream = packet+b"".join(bad)+m.frame(rows)
        lines = subprocess.check_output([BUILD/"test_receiver"], input=stream).decode().splitlines()
        self.assertTrue(lines[0].endswith("0/18000 100/604800 -1/5 15/-1 -1/-1 -1/-1"))
        self.assertEqual(lines[1:-1], ["invalid"]*len(bad))
        self.assertTrue(lines[-1].endswith(" -1/-1"*6))

    def test_status_to_usb(self):
        home = Path(tempfile.mkdtemp(dir=BUILD))
        env = dict(os.environ, HOME=str(home), PYTHONDONTWRITEBYTECODE="1")
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        proc = subprocess.Popen([sys.executable, "-B", "-c",
            "import monitor,quotas,sys; monitor.serve(sys.argv[1],meter=quotas.Meter(enabled=False))",
            os.ttyname(slave)], cwd=Path(__file__).parent, env=env,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            def receive():
                self.assertTrue(select.select([master], [], [], 5)[0])
                return os.read(master, 128)
            self.assertEqual(receive(), m.frame([("I", 0, 0)]*3, list(q.EMPTY)*3))
            data = {"secret": "private", "rate_limits": {"five_hour": {
                "used_percentage": 25, "resets_at": int(time.time()) + 99}}}
            cmd = shlex.split(m.hooks("claude")["statusLine"]["command"])
            out = subprocess.check_output(cmd, input=json.dumps(data).encode(), env=env)
            self.assertIn(b"75%", out)
            packet = receive()
            self.assertNotIn(b"private", packet+out)
            self.assertIn(b" 75/9", subprocess.check_output([BUILD/"test_receiver"], input=packet))
            # Packet dispatch may straddle an extra wall-clock second.
            after = int(receive()[31:37])
            expected = data["rate_limits"]["five_hour"]["resets_at"] - int(time.time())
            self.assertLess(after, int(packet[31:37]))
            self.assertLessEqual(abs(after - expected), 1)
        finally:
            proc.send_signal(signal.SIGINT)
            proc.communicate(timeout=5)


if __name__ == "__main__":
    unittest.main()
