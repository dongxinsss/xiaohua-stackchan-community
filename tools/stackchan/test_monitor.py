import io
import json
import os
from pathlib import Path
import pty
import select
import shlex
import signal
import subprocess
import sys
import socket
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

import monitor as m

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build"


class MonitorTests(unittest.TestCase):
    def setUp(self):
        self.tasks = m.Tasks(unknown=False)  # Behaviour with firmware before 2.2.13.

    def put(self, app, name, now, session="example", **kwargs):
        data = dict(kwargs, session_id=session, hook_event_name=name)
        self.tasks.accept(m.normalize(app, data).rstrip(), now)

    def test_concurrent(self):
        self.put("codex", "UserPromptSubmit", 10)
        self.put("codex", "PermissionRequest", 12)
        self.put("codex", "PreToolUse", 13, "two", tool_name="Bash")
        self.assertEqual(self.tasks.rows(20)[1], ("A", 2, 10))
        self.put("codex", "Stop", 21)
        self.assertEqual(self.tasks.rows(22)[1], ("X", 1, 9))
        self.put("codex", "Interrupt", 23, "two")
        self.assertEqual(self.tasks.rows(24)[1], ("C", 0, 10))
        self.assertEqual(self.tasks.rows(43)[1], ("I", 0, 0))

    def test_end_and_error(self):
        self.put("claude", "PreToolUse", 0, tool_name="Read")
        self.assertEqual(self.tasks.rows(10)[0], ("R", 1, 10))
        self.put("claude", "PostToolUseFailure", 12)
        self.assertEqual(self.tasks.rows(12)[0][0], "F")
        self.put("claude", "StopFailure", 15)
        self.put("claude", "Stop", 16)
        self.assertEqual(self.tasks.rows(17)[0], ("E", 0, 15))
        self.put("claude", "UserPromptSubmit", 18)
        self.put("claude", "Stop", 20)
        self.assertEqual(self.tasks.rows(24)[0], ("D", 0, 2))
        self.put("claude", "PreToolUse", 25, tool_name="Edit")
        self.assertEqual(self.tasks.rows(1825)[0], ("I", 0, 0))

    def test_google(self):
        data = dict(conversationId="demo", hookEventName="PreToolUse",
                    toolCall=dict(name="edit_file", args={"text": "private"}))
        self.assertIn(b"W0", m.normalize("antigravity", data))
        self.assertIsNone(m.normalize("antigravity", dict(data, rootConversationId="parent")))
        for reason, code in [("ERROR", "E"), ("USER_CANCELED", "C"), ("NO_TOOL_CALL", "D")]:
            self.put("antigravity", "Stop", 10, reason, terminationReason=reason)
            self.assertEqual(self.tasks.items[m.normalize("antigravity", {
                "conversationId": reason, "hookEventName": "Stop"})[:17]][0], code)

    def test_no_sensitive_content(self):
        payload = dict(session_id="secret-session", hook_event_name="PreToolUse",
                       tool_name="secret-tool", tool_input={"cmd": "secret"}, prompt="secret")
        event = m.normalize("claude", payload)
        self.assertRegex(event, rb"^0[a-f0-9]{16}U0:\d{13}:\d+\n$")
        self.assertNotIn(b"secret", event)
        self.assertIsNone(m.normalize("claude", dict(payload, agent_id="child")))
        self.assertIsNone(m.normalize("claude", {}))
        self.assertIsNone(m.normalize("codex", {"hook_event_name": "bad", "session_id": "a"}))
        for raw in (b"null", b"{", b"0" * (m.MAX_INPUT + 1)):
            with patch.object(sys, "stdin", io.TextIOWrapper(io.BytesIO(raw))):
                m.relay("claude", BUILD / "unused")

    def test_native_receiver(self):
        inputs = [m.frame([(c, 0 if c in "IDEC" else 2, 0 if c == "I" else 99)] * 3)
                  for c in m.LABELS]
        invalid = [m.frame([(c, n, s)] * 3) for c, n, s in
                   [("?", 1, 0), ("I", 1, 0), ("X", 0, 0), ("I", 0, 1), ("D", 1, 0)]]
        output = subprocess.check_output([BUILD / "test_receiver"], input=b"".join(inputs + invalid))
        lines = output.decode().splitlines()
        self.assertEqual([l[0] for l in lines[:len(inputs)]], list(m.LABELS))
        self.assertEqual(lines[len(inputs):], ["invalid"] * len(invalid))

    def test_relay_loop(self):
        home = Path(tempfile.mkdtemp(dir=BUILD))
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        env = dict(os.environ, HOME=str(home))
        # Only the virtual TTY and this test's synthetic FIFO can be accessed.
        process = subprocess.Popen(
            [sys.executable, "-B", "-c",
             "import monitor,sys; monitor.serve(sys.argv[1])", os.ttyname(slave)],
            env=env, cwd=Path(__file__).parent, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            def receive():
                self.assertTrue(select.select([master], [], [], 4)[0])
                return os.read(master, 128)
            self.assertEqual(receive(), m.frame([("I", 0, 0)] * 3))
            subprocess.run([sys.executable, m.__file__, "hook", "codex"], env=env, check=True,
                           input=b'{"session_id":"test","hook_event_name":"PermissionRequest"}')
            packet = receive()
            self.assertIn(b"A01", packet)
            self.assertTrue(subprocess.check_output([BUILD / "test_receiver"], input=packet).startswith(b"A "))
            self.assertNotIn(b"test", packet)
        finally:
            process.send_signal(signal.SIGINT)
            out, err = process.communicate(timeout=4)
            self.assertIn("串口已打开".encode(), out)
            self.assertIn(b"KeyboardInterrupt", err)

    def test_hooks_to_pseudo_usb(self):
        # Run real hook commands with a private synthetic HOME, no user settings or USB devices.
        home = Path(tempfile.mkdtemp(dir=BUILD))
        fifo = home / ".stackchan-monitor" / "events"
        fifo.parent.mkdir(mode=0o700)
        os.mkfifo(fifo, 0o600)
        reader = m.pipe_fd(fifo, os.O_RDWR)
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        self.addCleanup(os.close, reader)
        for app, data in zip(m.APPS, [
            dict(hook_event_name="PreToolUse", session_id="alpha", tool_name="Write"),
            dict(hook_event_name="PermissionRequest", session_id="beta"),
            dict(hookEventName="PreToolUse", conversationId="gamma", toolCall={"name": "run_command"}),
        ]):
            group = next(iter(m.hooks(app).values()))
            entry = next(iter(group.values()))[0]
            command = entry["hooks"][0]["command"] if "hooks" in entry else entry["command"]
            result = subprocess.run(shlex.split(command), input=json.dumps(data).encode(),
                                    env=dict(os.environ, HOME=str(home)), capture_output=True, check=True)
            self.assertEqual(result.stdout.strip(), b"{}" if app == "antigravity" else b"")
            self.assertEqual(result.stderr, b"")
            self.tasks.accept(os.read(reader, 128).strip(), 0)
        serial = m.open_serial(os.ttyname(slave))
        self.addCleanup(os.close, serial)
        m.send(serial, self.tasks.rows(15))
        self.assertTrue(select.select([master], [], [], 1)[0])
        self.assertEqual(os.read(master, 64), b"SC1:W0100015A0100015X0100015*0B13\n")


class TaskOrderTests(unittest.TestCase):
    """P0-2: late, duplicated and orphaned events."""

    def ev(self, app, name, ms, session="s1", pid=4242, **kw):
        return m.normalize(app, dict(kw, session_id=session, hook_event_name=name), now_ms=ms, pid=pid).rstrip()

    def test_late_event_does_not_reactivate(self):
        t = m.Tasks()
        t.accept(self.ev("claude", "UserPromptSubmit", 1_000), 0)
        t.accept(self.ev("claude", "Stop", 5_000), 5)
        t.accept(self.ev("claude", "PreToolUse", 4_000, tool_name="Bash"), 6)  # Delivered late.
        self.assertEqual(t.rows(7)[0], ("D", 0, 5))
        t.accept(self.ev("claude", "UserPromptSubmit", 9_000), 9)            # Real new task.
        self.assertEqual(t.rows(10)[0], ("T", 1, 1))

    def test_duplicate_and_old_format(self):
        t = m.Tasks()
        line = self.ev("codex", "PreToolUse", 2_000, tool_name="Bash")
        t.accept(line, 0)
        t.accept(line, 30)                                     # Same event twice.
        self.assertEqual(t.items[line[:17]][2], 0)
        t.accept(line[:19], 40)                                # Pre-2.2.13 hook format.
        self.assertEqual(t.rows(41)[1][0], "X")

    def test_client_gone_ends_task(self):
        t = m.Tasks()
        t.accept(self.ev("claude", "PreToolUse", 1_000, tool_name="Bash"), 0, client=700)
        table = {700: (1, "claude"), 1: (0, "launchd")}
        t.verify(10, table)
        self.assertEqual(t.rows(11)[0][0], "X")
        t.verify(20, {1: (0, "launchd"), 800: (1, "claude")})   # Pid 700 exited.
        self.assertEqual(t.rows(21)[0][0], "C")
        self.assertEqual(t.rows(45)[0][0], "I")

    def test_unresolved_client_uses_app_presence(self):
        t = m.Tasks()
        t.accept(self.ev("antigravity", "PreInvocation", 1_000), 0)
        t.verify(10, {900: (1, "language_server_macos_arm")})
        self.assertEqual(t.rows(11)[2][0], "T")
        t.verify(20, {1: (0, "launchd")})                        # No Antigravity at all.
        self.assertEqual(t.rows(21)[2][0], "C")
        t2 = m.Tasks()
        t2.accept(self.ev("codex", "UserPromptSubmit", 1_000), 0)
        t2.verify(10, {})                                         # ps failed: never guess.
        self.assertEqual(t2.rows(11)[1][0], "T")

    def test_find_client_walks_parents(self):
        table = {10: (5, "sh"), 5: (3, "codex"), 3: (1, "chatgpt")}
        self.assertEqual(m.find_client(1, 10, table), 5)
        self.assertIsNone(m.find_client(0, 10, table))
        self.assertIsNone(m.find_client(1, 99, table))

    def test_silent_task_is_unknown_not_dropped(self):
        t = m.Tasks(unknown=True)
        t.accept(self.ev("claude", "PreToolUse", 1_000, tool_name="Bash"), 0)
        self.assertEqual(t.rows(m.STALE - 1)[0][0], "X")           # Long command: still X.
        self.assertEqual(t.rows(m.STALE + 1)[0], ("Q", 1, m.STALE + 1))
        t.accept(self.ev("claude", "PostToolUse", 2_000), m.STALE + 5)
        self.assertEqual(t.rows(m.STALE + 6)[0][0], "T")             # Comes back with events.
        self.assertEqual(t.rows(m.STALE + 5 + m.FORGET)[0][0], "I")
        # Old firmware cannot show Q: keep the 2.2.12 behaviour (dropped after STALE).
        old = m.Tasks(unknown=False)
        old.accept(self.ev("claude", "PermissionRequest", 1_000), 0)
        self.assertEqual(old.rows(m.STALE - 1)[0][0], "A")
        self.assertEqual(old.rows(m.STALE + 1)[0][0], "I")

    def test_approval_is_visible_until_stale_then_yields_to_live_sessions(self):
        t = m.Tasks(unknown=True)
        t.accept(self.ev("codex", "PermissionRequest", 1_000), 0)
        self.assertEqual(t.rows(m.STALE - 1)[1][0], "A")
        self.assertEqual(t.rows(m.STALE + 1)[1][0], "Q")
        self.assertEqual(t.rows(m.STALE + 60)[1][0], "I")
        t.accept(self.ev("codex", "PreToolUse", 7200000, "s2", tool_name="Bash"), 7200)
        self.assertEqual(t.rows(7201)[1], ("X", 1, 1))
        t.accept(self.ev("codex", "PermissionRequest", 7203000), 7203)
        self.assertEqual(t.rows(7204)[1][0], "A")

    def test_terminal_watermark_outlives_screen_and_restart(self):
        path = Path(tempfile.mkdtemp(dir=BUILD)) / "state"
        t = m.Tasks()
        t.accept(self.ev("codex", "UserPromptSubmit", 1000), 0)
        t.accept(self.ev("codex", "Stop", 5000), 4)
        self.assertEqual(t.rows(25)[1][0], "I")
        t.save(path, 25)
        fresh = m.Tasks()
        fresh.load(path, 500)
        for stamp in (3000, 5000):
            fresh.accept(self.ev("codex", "PreToolUse", stamp), 501)
            self.assertEqual(fresh.rows(502)[1][0], "I")
        fresh.accept(self.ev("codex", "UserPromptSubmit", 5100), 503)
        self.assertEqual(fresh.rows(504)[1][0], "T")

    def test_subsecond_completion_is_not_missing_duration(self):
        t = m.Tasks()
        t.accept(self.ev("claude","UserPromptSubmit",1000),10)
        t.accept(self.ev("claude","Stop",1100),10.1)
        self.assertEqual(t.rows(11)[0],("D",0,1))

    def test_live_shell_requires_one_matching_desktop_turn(self):
        table = {22:(1,"codex"), 23:(1,"terminal")}
        turns = {"x":["T",10,11,None,None]}
        m.mark_codex_shell(turns, table, [(22,50),(23,1)],20)
        self.assertEqual(turns["x"][0],"T")
        turns["y"] = ["T",15,16,None,None]
        m.mark_codex_shell(turns, table, [(22,3)],20)
        self.assertEqual(turns["x"][0],"T")
        turns.pop("y")
        m.mark_codex_shell(turns, table, [(22,3)],20)
        self.assertEqual(turns["x"][:3],["X",10,20])

    def test_desktop_turn_metadata_without_messages(self):
        path = Path(tempfile.mkdtemp(dir=BUILD)) / "history"
        t = m.Tasks()
        wall = 1800000000
        from contextlib import closing
        with closing(m.sqlite3.connect(path)) as db:
            db.executescript("""
                CREATE TABLE thread_turns(thread_id, turn_id, root_turn_id, status, started_at, completed_at, rollout_ordinal);
                CREATE TABLE thread_items(thread_id, turn_id, item_type, created_at_ms, completed_at_ms, rollout_ordinal);
                INSERT INTO thread_turns VALUES('s1','a','a','inProgress',1799999990,NULL,1);
                INSERT INTO thread_turns VALUES('child','b','a','inProgress',1799999992,NULL,2);
                INSERT INTO thread_items VALUES('s1','a','commandExecution',1799999997000,NULL,1);
            """)
            rows = lambda n: t.rows(100+n, m.codex_activity(100+n,wall+n,path))[1]
            self.assertEqual(rows(0), ("X",1,10))
            t.accept(self.ev("codex", "PermissionRequest", 1000), 99)
            self.assertEqual(rows(0)[0], "A")
            db.execute("UPDATE thread_turns SET status='completed',completed_at=? WHERE turn_id='a'", (wall+1,))
            db.commit()
            self.assertEqual(rows(2), ("D",0,11))
            self.assertEqual(rows(22)[0], "I")
            t.accept(self.ev("codex", "UserPromptSubmit", 4000), 130)
            self.assertEqual(rows(31)[0], "T")
            self.assertEqual(m.codex_activity(100,wall,path.with_name("missing")), {})


    def test_concurrent_sessions_and_restart(self):
        home = Path(tempfile.mkdtemp(dir=BUILD))
        t = m.Tasks()
        t.accept(self.ev("claude", "UserPromptSubmit", 1_000, "a"), 100)
        t.accept(self.ev("claude", "PermissionRequest", 1_500, "b"), 101)
        t.accept(self.ev("claude", "Stop", 2_000, "a"), 102)
        self.assertEqual(t.rows(103)[0], ("A", 1, 2))
        t.save(home / "tasks.json", 103)
        self.assertEqual((home / "tasks.json").stat().st_mode & 0o777, 0o600)
        restarted = m.Tasks()
        restarted.load(home / "tasks.json", 5000)                    # New monotonic clock.
        self.assertEqual(restarted.rows(5001)[0][0], "A")
        restarted.accept(self.ev("claude", "PostToolUse", 1_400, "b"), 5002)  # Older than saved.
        self.assertEqual(restarted.rows(5003)[0][0], "A")


class LinkTests(unittest.TestCase):
    """P1-1: signed datagrams, discovery, fallbacks. Vectors match tools/stackchan/test_link.cc."""

    def test_sign_matches_firmware_vector(self):
        frame = b"SC1:W0100015A0100015X0100015*0B13\n"
        self.assertEqual(m.sign(bytes(range(16)), 0x19b3c1a2b00, frame),
                         b"SU1:0000019b3c1a2b00:3ad9994d1b66a12a:" + frame)
        self.assertEqual(m.key_line(bytes(range(16))), b"SCK1:000102030405060708090a0b0c0d0e0f*B683\n")

    def make(self, mode, key=None):
        home = Path(tempfile.mkdtemp(dir=BUILD))
        home.chmod(0o700)
        if key:
            (home / "udp-key").write_text(key.hex() + "\n")
            (home / "udp-key").chmod(0o600)
        self.clock = [100.0]
        link = m.Link(mode, home, clock=lambda: self.clock[0], broadcasts=lambda: ["127.255.255.255"])
        self.addCleanup(link.close)
        return link, home

    def test_auto_discovery_and_memory(self):
        link, home = self.make("auto")
        self.assertEqual(link.destinations(), ["127.255.255.255"])
        robot = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.addCleanup(robot.close)
        robot.bind(("127.0.0.1", 0))
        # The link socket is unbound until it sends; send once so it has a port.
        link.sock.sendto(b"x", ("127.0.0.1", robot.getsockname()[1]))
        robot.recvfrom(16)
        robot.sendto(b"SCA1 2.2.13\n", ("127.0.0.1", link.sock.getsockname()[1]))
        robot.sendto(b"junk", ("127.0.0.1", link.sock.getsockname()[1]))
        select.select([link.sock], [], [], 1)
        self.assertEqual(link.poll(), "找到小花 127.0.0.1")
        self.assertEqual(link.peer, (2, 2, 13))
        self.assertEqual((home / "robot-ip").read_text().strip(), "127.0.0.1")
        self.assertEqual(link.destinations(), ["127.0.0.1"])
        self.clock[0] += m.Link.LOST + 1                              # Robot went quiet.
        self.assertEqual(link.destinations(), ["127.0.0.1", "127.255.255.255"])
        again = m.Link("auto", home, clock=lambda: 0, broadcasts=list)  # Remembered next start.
        self.addCleanup(again.close)
        self.assertEqual(again.target, "127.0.0.1")

    def test_fixed_target_signed_with_plain_fallback(self):
        key = bytes(range(16))
        link, _ = self.make("127.0.0.1", key)
        sent = []
        link.sock.close()
        link.sock = type("S", (), {"sendto": lambda _s, d, a: sent.append((d, a)), "close": lambda _s: None,
                                   "recvfrom": lambda _s, n: (_ for _ in ()).throw(BlockingIOError())})()
        frame = m.frame([("I", 0, 0)] * 3)
        link.send(frame)
        self.assertEqual(len(sent), 1)
        self.assertTrue(sent[0][0].startswith(b"SU1:") and sent[0][1] == ("127.0.0.1", m.UDP_PORT))
        first = int(sent[0][0][4:20], 16)
        link.send(frame)
        self.assertGreater(int(sent[1][0][4:20], 16), first)          # Counter keeps rising.
        self.clock[0] += m.Link.PLAIN + 1                             # No replies: old firmware?
        sent.clear()
        link.send(frame)
        self.assertEqual([d[:4] for d, _ in sent], [b"SU1:", b"SC1:"])

    def test_fixed_mode_remembers_robot_and_survives_bad_broadcast(self):
        link, home = self.make("127.0.0.1")
        robot = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.addCleanup(robot.close)
        robot.bind(("127.0.0.1", 0))
        link.sock.sendto(b"x", ("127.0.0.1", robot.getsockname()[1]))
        robot.sendto(b"SCA1 2.2.13\n", ("127.0.0.1", link.sock.getsockname()[1]))
        select.select([link.sock], [], [], 1)
        self.assertIsNone(link.poll())                                 # Target unchanged.
        self.assertEqual((home / "robot-ip").read_text().strip(), "127.0.0.1")
        # A failing destination does not hide a successful one; all failing raises.
        sent = []

        class Sock:
            def sendto(self, data, addr):
                if addr[0] == "10.0.0.255":
                    raise OSError(65, "No route to host")
                sent.append(addr[0])

            def close(self):
                pass

        auto, _ = self.make("auto")
        auto.broadcasts = lambda: ["10.0.0.255", "127.0.0.1"]
        auto.sock.close()
        auto.sock = Sock()
        auto.send(b"SC1:x")
        self.assertEqual(sent, ["127.0.0.1"])
        auto.broadcasts = lambda: ["10.0.0.255"]
        auto.cached = (None, [])
        with self.assertRaises(OSError):
            auto.send(b"SC1:x")

    def test_untrusted_key_file_is_ignored(self):
        home = Path(tempfile.mkdtemp(dir=BUILD))
        (home / "udp-key").write_text("00" * 16)
        (home / "udp-key").chmod(0o644)
        self.assertIsNone(m.read_key(home / "udp-key"))
        self.assertFalse(m.private_ip("8.8.8.8"))
        self.assertTrue(m.private_ip("192.168.1.9") and m.private_ip("192.168.1.42"))


class PairTests(unittest.TestCase):
    def test_pair_over_pseudo_usb(self):
        home = Path(tempfile.mkdtemp(dir=BUILD))
        home.chmod(0o700)
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        got = []

        def robot():
            buf = b""
            end = time.monotonic() + 5
            while time.monotonic() < end:
                if not select.select([master], [], [], 0.2)[0]:
                    continue
                buf += os.read(master, 1024)
                if b"SC1:" in buf and not got:
                    os.write(master, b"I (1) board: log line\nSCA1 2.2.13\n")
                    got.append("frame")
                if b"SCK1:" in buf and b"\n" in buf[buf.index(b"SCK1:"):]:
                    got.append(buf[buf.index(b"SCK1:"):].split(b"\n")[0])
                    os.write(master, b"I (2) M5StackCoreS3Board: Task panel key saved\n")
                    return

        thread = threading.Thread(target=robot)
        thread.start()
        m.pair(os.ttyname(slave), directory=home, timeout=5)
        thread.join()
        key = m.read_key(home / "udp-key")
        self.assertIsNotNone(key)
        self.assertEqual(got[1] + b"\n", m.key_line(key))


class CareTests(unittest.TestCase):
    """Sitting and water reminders; vectors match tools/stackchan/test_care.cc."""

    def run_for(self, care, idle_at, start, end, step=15):
        got = []
        t = start
        while t <= end:
            self.idle = idle_at(t)
            got += [(t, k) for k in care.tick(t)]
            t += step
        return got

    def make(self, **kw):
        return m.Care(idle=lambda: self.idle, seq=41, **kw)

    def test_line_format(self):
        self.assertEqual(m.nudge_line("S", 42), b"SN1:S0042*D45E\n")
        self.assertEqual(m.nudge_line("W", 10007), b"SN1:W0007*C139\n")

    def test_sit_after_an_hour_then_every_half_hour(self):
        care = self.make(water=float("inf"))
        got = self.run_for(care, lambda t: 10, 0, 2 * 3600)
        sits = [t for t, k in got if k == "S"]
        self.assertEqual(sits[0], 3600)                      # 60 min without a break.
        self.assertEqual([b - a for a, b in zip(sits, sits[1:])], [1800, 1800])
        self.assertEqual(care.lines(), [m.nudge_line("S", 44)])  # Only the latest is resent.

    def test_break_resets_sitting(self):
        care = self.make(water=float("inf"))
        # Active 50 min, away 6 min (idle grows past BREAK), active again.
        idle = lambda t: (t - 3000) if 3000 <= t < 3360 else 10
        got = self.run_for(care, idle, 0, 3000 + 360 + 3600 + 30)
        sits = [t for t, k in got if k == "S"]
        self.assertEqual(len(sits), 1)
        self.assertGreaterEqual(sits[0], 3000 + 360 + 3600 - 30)  # Counted from the return.

    def test_water_counts_active_time_only(self):
        care = self.make(sit=float("inf"))
        # 30 min active, 20 min away (break, but short of AWAY), 15 min active → due.
        idle = lambda t: (t - 1800) if 1800 <= t < 3000 else 10
        got = self.run_for(care, idle, 0, 3000 + 15 * 60 + 30)
        waters = [t for t, k in got if k == "W"]
        self.assertEqual(len(waters), 1)
        self.assertLess(abs(waters[0] - (3000 + 15 * 60)), 60)
        # A long absence starts the water count again.
        care2 = self.make(sit=float("inf"))
        idle2 = lambda t: (t - 1800) if 1800 <= t < 1800 + m.Care.AWAY + 60 else 10
        self.assertEqual([k for _, k in self.run_for(care2, idle2, 0, 1800 + m.Care.AWAY + 60 + 1800)], [])

    def test_resend_window_and_unknown_idle(self):
        care = self.make(sit=60, water=float("inf"))
        care.CHECK = 1
        self.idle = 0
        care.tick(0)
        self.assertEqual(care.tick(61), ["S"])
        self.assertTrue(care.lines())
        self.idle = None                                       # ioreg failed: no guesses.
        self.assertEqual(care.tick(100), [])
        self.assertTrue(care.lines())                          # Still resending...
        care.tick(61 + m.Care.RESEND + 1)
        self.assertEqual(care.lines(), [])                     # ...for one minute only.

    def test_real_idle_query(self):
        idle = m.hid_idle()
        self.assertTrue(idle is None or idle >= 0)


class StatusTests(unittest.TestCase):
    def test_status_without_forwarder(self):
        home = Path(tempfile.mkdtemp(dir=BUILD))
        out = io.StringIO()
        with patch.object(sys, "stdout", out):
            self.assertEqual(m.status(home), 1)
        self.assertIn("未运行", out.getvalue())


if __name__ == "__main__":
    unittest.main()
