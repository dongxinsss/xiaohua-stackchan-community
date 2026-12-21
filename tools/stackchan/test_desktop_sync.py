import importlib.util
import doctor
import quotas
from pathlib import Path
import tempfile
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location("desktop_sync", Path(__file__).with_name("desktop") / "sync.py")
sync = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sync)


class Clock:
    def __init__(self):
        self.t = 1_800_000_000.0

    def __call__(self):
        return self.t

    def sleep(self, s):
        self.t += s


class DesktopSyncTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        patcher = mock.patch.object(sync, "DIR", self.dir)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.addCleanup(self.tmp.cleanup)
        self.clock = Clock()

    def helper(self, statuses):
        seq = iter(statuses)

        def launch():
            self.clock.t += 3
            status = next(seq)
            if status is not None:
                (self.dir / "desktop-status").write_text(f"{int(self.clock.t)} {status}\n")
        return launch

    def run_statuses(self, statuses):
        return sync.run_once(self.helper(statuses), self.clock, self.clock.sleep)

    def test_independent_window_ages_62_minutes(self):
        t = self.clock()
        cache = self.dir / "claude-quota"
        meter = quotas.Meter(enabled=False)
        for minute in range(0, 63, 2):
            now = t + minute * 60
            pair = ((85, int(t+10000)) if not minute else (None, None), (33, int(t+60000)))
            (self.dir / "desktop-observation").write_bytes(f"{now} ".encode()+quotas.packet(pair))
            status = "partial-week-inactive" if minute else "ok"
            self.assertEqual(sync.commit_sample(status, now-1, now+1), status)
            with mock.patch("time.time",return_value=now):
                meter.load_claude(cache)
            item, snapshot = doctor.check_claude_quota(self.dir, now=now)
            self.assertEqual(meter.read(now)[0][0], 85 if minute < 30 else None)
            self.assertEqual(snapshot["five_hour"]["percent"], meter.read(now)[0][0])
            self.assertEqual(item["level"], "ok" if minute < 30 else "warn")
            self.assertEqual(meter.read(now)[1][0], 33)
        self.assertEqual(sync.commit_sample(status,now+2,now+3), "stale-observation")

    def test_ttl_between_refreshes_and_reset(self):
        now = self.clock()
        path = self.dir / "claude-quota"
        quotas.save_claude(((93,int(now+6000)),(33,int(now+2000))),"desktop",path,now)
        quotas.save_claude(((None,None),(32,int(now+2000))),"desktop",path,now+1740)
        m = quotas.Meter(enabled=False)
        with mock.patch("time.time",return_value=now+1741):
            m.load_claude(path)
        self.assertEqual(m.read(now+1799)[0][0],93)
        self.assertEqual(m.read(now+1800)[0][0],None)
        self.assertEqual(m.read(now+1800)[1][0],32)
        self.assertEqual(m.read(now+2000)[:2],list(quotas.EMPTY))

    def test_partial_is_not_full_success(self):
        now = self.clock()
        (self.dir/"desktop-status").write_text(f"{int(now)} partial-week-inactive")
        self.assertEqual(doctor.check_desktop_status(self.dir,now)[0]["level"],"warn")

    def test_passive_does_not_click_or_retry(self):
        with mock.patch.object(sync.subprocess, "run") as run:
            sync.run_once(clock=self.clock, sleep=self.clock.sleep, passive=True)
            self.assertEqual(run.call_count, 1)
            self.assertEqual(run.call_args.args[0][-2:], ["--args", "--read-only"])

    def test_busy_sidebar_retries_once_while_preserving_sample(self):
        t = self.clock()
        packet = quotas.packet(((None,None),(30,int(t+60000))))
        (self.dir / "desktop-observation").write_bytes(f"{t} ".encode()+packet)
        self.assertEqual(self.run_statuses(["partial-week-busy", "closed"]), ["partial-week-busy", "closed"])
        self.assertEqual(self.clock(), t+18)
        self.assertEqual(quotas.read_cache(self.dir/"claude-quota")[2][1][0], 30)

    def test_ok_first_try(self):
        self.assertEqual(self.run_statuses(["ok"]), ["ok"])

    def test_busy_retries_then_ok(self):
        self.assertEqual(self.run_statuses(["busy", "busy", "ok"]), ["busy", "busy", "ok"])

    def test_permission_and_closed_do_not_retry(self):
        self.assertEqual(self.run_statuses(["permission"]), ["permission"])
        self.assertEqual(self.run_statuses(["closed"]), ["closed"])

    def test_pressing_failures_are_not_retried(self):
        self.assertEqual(self.run_statuses(["no-panel", "ok"]), ["no-panel"])
        self.assertEqual(self.run_statuses(["press-failed", "ok"]), ["press-failed"])

    def test_backoff_after_repeated_panel_failures(self):
        now = 1_800_000_000
        for i in range(3):
            sync.record(f"{now - 240 + i * 120} no-panel no-panel")
        self.assertTrue(sync.backing_off(now))
        sync.record(f"{now} backoff skipped")
        self.assertTrue(sync.backing_off(now + 120))
        self.assertFalse(sync.backing_off(now + sync.BACKOFF_SECONDS))
        for i in range(5):
            sync.record(f"{now + 120 * (i + 2)} backoff skipped")
        self.assertFalse(sync.backing_off(now + 900))
        sync.record(f"{now + 120} partial-week-cooldown passive")
        self.assertTrue(sync.backing_off(now + 240))
        sync.record(f"{now + 241} ok passive")
        self.assertFalse(sync.backing_off(now + 242))
        sync.record(f"{now + 200} ok ok")
        self.assertFalse(sync.backing_off(now + 300))

    def test_bounded_by_attempts_and_deadline(self):
        tried = self.run_statuses(["busy"] * 10)
        self.assertEqual(set(tried), {"busy"})
        self.assertLessEqual(len(tried), sync.MAX_ATTEMPTS)
        self.assertLessEqual(self.clock.t - 1_800_000_000.0, sync.DEADLINE + 40)

    def test_stale_status_is_not_trusted(self):
        (self.dir / "desktop-status").write_text(f"{int(self.clock.t) - 500} ok\n")
        self.assertEqual(self.run_statuses([None]), ["no-status"])

    def test_history_is_bounded(self):
        with mock.patch.object(sync, "HISTORY_LINES", 5):
            for i in range(9):
                sync.record(f"{i} ok ok")
        lines = (self.dir / "desktop-history").read_text().splitlines()
        self.assertEqual(lines, [f"{i} ok ok" for i in range(4, 9)])
        self.assertEqual((self.dir / "desktop-history").stat().st_mode & 0o777, 0o600)


if __name__ == "__main__":
    unittest.main()
