import fcntl
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import doctor
import quotas


class DoctorTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.home = Path(self.tmp.name)
        self.base = self.home / ".stackchan-monitor"
        self.base.mkdir(mode=0o700)
        os.chmod(self.base, 0o700)
        self.now = 1797752000

    def tearDown(self):
        self.tmp.cleanup()

    def test_dir_fifo_and_lock_states(self):
        fifo = self.base / "events"
        os.mkfifo(fifo, 0o600)
        os.chmod(fifo, 0o600)
        items = doctor.check_dir_and_fifo(self.base)
        self.assertEqual([i["level"] for i in items], ["ok", "ok"])

        self.assertEqual(doctor.check_forwarder_lock(self.base)["level"], "warn")
        lock_file = self.base / "lock"
        fd = os.open(lock_file, os.O_CREAT | os.O_RDWR, 0o600)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.assertEqual(doctor.check_forwarder_lock(self.base)["level"], "ok")
        finally:
            os.close(fd)
        self.assertEqual(doctor.check_forwarder_lock(self.base)["level"], "warn")

    def test_background_status_requires_recent_confirmation(self):
        stamp = int(self.now)
        status = self.base / "desktop-status"
        status.write_text(f"{stamp} ok")
        for delta, closed, expected in [(0,"true",True), (1,"true",True), (120,"true",False), (0,"false",False)]:
            (self.base / "desktop-background").write_text(f"{stamp-delta} stable=true panel=true closed={closed}")
            info, _ = doctor.check_desktop_status(self.base, self.now)
            self.assertEqual("后台已读取" in info["detail"], expected)
        status.write_text(f"{stamp} partial-week-hidden")
        info, _ = doctor.check_desktop_status(self.base, self.now)
        self.assertIn("最小化", info["detail"])

    def test_desktop_status_parsing(self):
        st = self.base / "desktop-status"
        st.write_text(f"{self.now - 30} ok\n", encoding="utf-8")
        item, parsed = doctor.check_desktop_status(self.base, now=self.now)
        self.assertEqual(item["level"], "ok")
        self.assertEqual(parsed["code"], "ok")

        st.write_text(f"{self.now - 10} permission\n", encoding="utf-8")
        item, _ = doctor.check_desktop_status(self.base, now=self.now)
        self.assertEqual(item["level"], "fail")
        self.assertIn("辅助功能", item["detail"])

        st.write_text(f"{self.now - 900} ok\n", encoding="utf-8")
        item, _ = doctor.check_desktop_status(self.base, now=self.now)
        self.assertEqual(item["level"], "warn")

        st.write_text(f"{self.now - 5} format-12-0-1\n", encoding="utf-8")
        item, _ = doctor.check_desktop_status(self.base, now=self.now)
        self.assertEqual(item["level"], "fail")

    def test_claude_quota_fresh_and_expired(self):
        qfile = self.base / "claude-quota"
        pair = ((82, self.now + 7200), (44, self.now + 86400))
        quotas.save_claude(pair, "desktop", path=qfile, stamp=self.now - 60)
        item, data = doctor.check_claude_quota(self.base, now=self.now)
        self.assertEqual(item["level"], "ok")
        self.assertFalse(data["expired"])
        self.assertEqual(data["five_hour"]["percent"], 82)
        self.assertEqual(data["weekly"]["percent"], 44)

        # save_claude refuses to replace a newer snapshot with an older one (2.2.13),
        # so start from an empty cache to simulate a snapshot that has aged out.
        qfile.unlink()
        quotas.save_claude(pair, "desktop", path=qfile, stamp=self.now - 2000)
        item, data = doctor.check_claude_quota(self.base, now=self.now)
        self.assertEqual(item["level"], "warn")
        self.assertTrue(data["expired"])

    def test_hook_config_never_leaks_secrets(self):
        secret = "TEST_ONLY_DO_NOT_PRINT"
        claude_cfg = self.home / ".claude" / "settings.json"
        claude_cfg.parent.mkdir(parents=True)
        claude_cfg.write_text(
            json.dumps({
                "apiKey": secret,
                "hooks": {"Stop": [{"hooks": [{"command": "python3 /x/monitor.py hook claude"}]}]},
                "statusLine": {"command": "python3 /x/monitor.py statusline"},
            }),
            encoding="utf-8",
        )
        res = doctor.check_hook_config("claude", claude_cfg)
        self.assertEqual(res["level"], "ok")
        self.assertIn("statusLine", res["detail"])
        self.assertNotIn(secret, json.dumps(res))

        bad_cfg = self.home / ".codex" / "hooks.json"
        bad_cfg.parent.mkdir(parents=True)
        bad_cfg.write_text("{not-json", encoding="utf-8")
        self.assertEqual(doctor.check_hook_config("codex", bad_cfg)["level"], "fail")

    def test_collect_report_and_format(self):
        os.mkfifo(self.base / "events", 0o600)
        (self.base / "desktop-status").write_text(f"{self.now - 10} ok\n", encoding="utf-8")
        report = doctor.collect_report(
            base_dir=self.base,
            app_path=self.home / "Applications" / "Xiaohua Claude.app",
            plist_path=self.home / "Library" / "LaunchAgents" / "test.plist",
            home_dir=self.home,
            serial_pattern=str(self.home / "no-serial-*"),
            run_launchctl=False,
            now=self.now,
        )
        self.assertIn(report["level"], ("ok", "warn", "fail"))
        encoded = json.dumps(report, ensure_ascii=False)
        self.assertIn("checks", json.loads(encoded))
        text = doctor.format_report(report)
        self.assertIn("小花 · StackChan Mac 健康诊断", text)

    def test_menu_snapshot_boundaries(self):
        path = self.base / "forwarder-status.json"
        def read(age, reply, rows=None):
            path.write_text(json.dumps({"time": self.now-age, "rows": rows,
                "wifi": {"target": "example", "reply_age": reply}}))
            return doctor.parse_forwarder_status(path, self.now)
        self.assertTrue(read(4, 10)["wifi"]["connected"])
        self.assertEqual(read(5, 10)["wifi"]["reply_age"], 15)
        for reply in (10, -1, None, True, "0"):
            self.assertFalse(read(5, reply)["wifi"]["connected"])
        rows = [["I",0,0], ["X",2,5], ["D",1,3]]
        self.assertEqual(doctor.check_tasks(read(14, 0, rows))["detail"],
                         "Claude 空闲 · Codex 执行 ×2 · Antigravity 已结束")
        for age in (15, -1):
            self.assertEqual(doctor.check_tasks(read(age, 0, rows))["detail"], "暂无新数据")
        self.assertEqual(doctor.check_tasks(read(1, 0, [[], [], []]))["level"], "warn")

    def test_wifi_transport_when_usb_disconnected(self):
        fw_file = self.base / "forwarder-status.json"
        fw_file.write_text(
            json.dumps({
                "time": self.now - 1,
                "pid": 1234,
                "usb": {"port": None, "open": False, "firmware": None},
                "wifi": {"target": "192.168.1.42", "paired": False, "reply_age": 0, "firmware": "2.2.15"},
            }),
            encoding="utf-8",
        )
        report = doctor.collect_report(
            base_dir=self.base,
            app_path=self.home / "Applications" / "Xiaohua Claude.app",
            plist_path=self.home / "Library" / "LaunchAgents" / "test.plist",
            home_dir=self.home,
            serial_pattern=str(self.home / "no-serial-*"),
            run_launchctl=False,
            now=self.now,
        )
        self.assertEqual(report["transport"], "wifi")
        self.assertTrue(report["wifi_status"]["connected"])
        by_key = {c["key"]: c for c in report["checks"]}
        self.assertEqual(by_key["wifi"]["level"], "ok")
        self.assertIn("192.168.1.42", by_key["wifi"]["detail"])
        self.assertEqual(by_key["usb"]["level"], "info")

        # Stale reply -> wifi-wait
        fw_file.write_text(
            json.dumps({
                "time": self.now - 1,
                "usb": {"port": None, "open": False, "firmware": None},
                "wifi": {"target": "192.168.1.42", "paired": True, "reply_age": 60, "firmware": "2.2.15"},
            }),
            encoding="utf-8",
        )
        wait_report = doctor.collect_report(
            base_dir=self.base,
            app_path=self.home / "Applications" / "Xiaohua Claude.app",
            plist_path=self.home / "Library" / "LaunchAgents" / "test.plist",
            home_dir=self.home,
            serial_pattern=str(self.home / "no-serial-*"),
            run_launchctl=False,
            now=self.now,
        )
        self.assertEqual(wait_report["transport"], "wifi-wait")


if __name__ == "__main__":
    unittest.main()
