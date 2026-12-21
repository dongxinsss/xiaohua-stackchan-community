"""StackChan local event adapter. Python 3.9+, no third-party packages."""
import argparse
import binascii
import fcntl
import hashlib
import hmac
import json
import math
import os
from pathlib import Path
import re
import secrets
import select
import shlex
import socket
import sqlite3
import stat
import subprocess
import sys
import termios
import time
import tty

import quotas

APPS = ("claude", "codex", "antigravity")
LABELS = {"I": "空闲", "T": "思考", "R": "读取", "W": "编辑", "X": "执行",
          "U": "工具", "A": "待授权", "D": "已结束", "E": "出错",
          "C": "已中断", "F": "工具错", "Q": "未知"}
TERMINAL = "DEC"
UDP_PORT = 47829  # Firmware 2.2.9+ listens here on the LAN for the same frames.
COMMON = ("PreToolUse", "PostToolUse", "Stop")
EVENTS = {
    "claude": COMMON + ("UserPromptSubmit", "PermissionRequest", "PostToolUseFailure", "StopFailure", "Interrupt"),
    "codex": COMMON + ("UserPromptSubmit", "PermissionRequest", "Interrupt"),
    "antigravity": COMMON + ("PreInvocation",),
}
TOOLS = {
    "W": {"edit", "write", "multiedit", "apply_patch", "write_file", "edit_file",
          "replace_file_content", "multi_replace_file_content", "write_to_file", "notebookedit"},
    "R": {"read", "grep", "glob", "read_file", "list_dir", "view_file", "search_files"},
    "X": {"bash", "shell", "exec_command", "run_command", "shell_command", "powershell"},
}
FIFO = Path.home() / ".stackchan-monitor" / "events"
MAX_INPUT = 4 * 1024 * 1024
STALE = 1800        # No event for this long: still listed, but shown as unknown (Q).
FORGET = 4 * 3600   # No event for this long: forgotten.
VISIBLE_END = 20
UNKNOWN_NOTICE = 20
VERIFY_EVERY = 15   # Seconds between checks that the clients behind active tasks still run.
# Firmware level that understands Q rows and signed Wi-Fi datagrams (announced as "SCA1 x.y.z").
PROTO_Q = (2, 2, 13)
# Process names (basename, lower case) of each client, for "is it still running" checks.
CLIENTS = {0: ("claude",), 1: ("codex",), 2: ("antigravity", "language_server")}


def normalize(app, data, now_ms=None, pid=None):
    """Allowlist the event type, never forward tool arguments, output or messages."""
    if not isinstance(data, dict):
        return None
    event = data.get("hook_event_name") or data.get("hookEventName")
    session = data.get("session_id") or data.get("conversationId")
    if event not in EVENTS[app] or not isinstance(session, str) or not session:
        return None
    # A subagent stopping is not a stop of the parent.
    if data.get("agent_id") or (data.get("rootConversationId") or session) != session:
        return None
    if event == "PreToolUse":
        tool = data.get("tool_name") or (data.get("toolCall") or {}).get("name")
        tool = tool.lower() if isinstance(tool, str) else ""
        code = next((c for c, names in TOOLS.items() if tool in names), "U")
    elif event == "Stop":
        reason = data.get("terminationReason")
        code = "E" if reason == "ERROR" else "C" if reason == "USER_CANCELED" else "D"
    elif event == "PostToolUse" and data.get("error"):
        code = "F"
    else:
        code = {"PermissionRequest": "A", "StopFailure": "E", "Interrupt": "C",
                "PostToolUseFailure": "F"}.get(event, "T")
    key = hashlib.sha256(session.encode()).hexdigest()[:16]
    # Event time (ms) orders late or duplicated deliveries; the hook's parent process lets
    # the forwarder check later that the client behind the task is still running.
    stamp = int(time.time() * 1000) if now_ms is None else now_ms
    return (f"{APPS.index(app)}{key}{code}{int(event == 'UserPromptSubmit')}"
            f":{stamp:013d}:{os.getppid() if pid is None else pid}\n").encode()


def pipe_fd(path, mode):
    fd = os.open(path, mode | os.O_NOFOLLOW | os.O_NONBLOCK)
    info = os.fstat(fd)
    if not stat.S_ISFIFO(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
        os.close(fd)
        raise PermissionError("需要当前用户专用的 FIFO")
    return fd


def relay(app, path=FIFO):
    # Observer only. No hook decision, no retries and no disk queue if offline.
    try:
        raw = sys.stdin.buffer.read(MAX_INPUT + 1)
        if len(raw) <= MAX_INPUT and path.exists():
            event = normalize(app, json.loads(raw))
            if event:
                fd = pipe_fd(path, os.O_WRONLY)
                try:
                    os.write(fd, event)  # one atomic write below PIPE_BUF
                finally:
                    os.close(fd)
    except (OSError, ValueError, AttributeError, TypeError, RecursionError):
        pass
    if app == "antigravity":
        print("{}")


def process_table(shells=None):
    """{pid: (ppid, basename)} of this user's processes, or {} if ps fails."""
    try:
        out = subprocess.run(["/bin/ps", "-x", "-o", "pid=,ppid=,etime=,tty=,comm="], capture_output=True,
                             timeout=3, check=True).stdout.decode(errors="replace")
    except (OSError, subprocess.SubprocessError):
        return {}
    table = {}
    for line in out.splitlines():
        parts = line.split(None, 4)
        if len(parts) == 5 and parts[0].isdigit() and parts[1].isdigit():
            parent = int(parts[1])
            name = os.path.basename(parts[4].strip()).lower()
            table[int(parts[0])] = (parent, name)
            if shells is not None and name in ("zsh", "bash", "sh", "fish") and parts[3] in ("??", "?"):
                try:
                    elapsed = 0
                    for field in parts[2].replace("-", ":").split(":")[-3:]:
                        elapsed = elapsed * 60 + int(field)
                    if "-" not in parts[2]:
                        shells.append((parent, elapsed))
                except ValueError:
                    pass
    return table


def is_client(app, name):
    return any(name.startswith(p) for p in CLIENTS[app])


def find_client(app, pid, table):
    """The client process that ran a hook: the hook's parent or one of its ancestors."""
    for _ in range(5):
        if not pid or pid not in table:
            return None
        ppid, name = table[pid]
        if is_client(app, name):
            return pid
        pid = ppid
    return None


class Tasks:
    """Aggregates per-session hook events into the three rows the robot shows.

    Each session keeps [code, start, last, event_ms, client_pid]. Times are the caller's
    clock (monotonic in serve). Late events (older event_ms) never reactivate a finished
    task; a task whose client process is gone ends as interrupted (C); a task without any
    event for STALE seconds is shown as unknown (Q) when the robot understands it.
    """

    def __init__(self, unknown=True):
        self.items = {}
        self.unknown = unknown
        self.changed = False

    def accept(self, line, now, client=None):
        match = re.fullmatch(rb"([012][a-f0-9]{16})([TRWXUADECF])([01])(?::(\d{13}):(\d{1,7}))?", line)
        if not match:
            return
        key, code = match[1], match[2].decode()
        prompt = match[3] == b"1"
        stamp = int(match[4]) if match[4] else None
        old = self.items.get(key)
        if old and stamp is not None and old[3] is not None:
            if stamp < old[3] or (stamp == old[3] and old[0] in TERMINAL and not prompt and code not in TERMINAL):
                return  # Delivered late: an older event must not undo a newer one.
            if stamp == old[3] and code == old[0]:
                return  # Duplicate.
        if old and old[0] in TERMINAL and old[3] is not None and stamp is None and not prompt and code not in TERMINAL:
            return  # Legacy messages cannot prove they belong to a newer task.
        if old and old[0] in TERMINAL and code in TERMINAL:
            if old[0] != "D" or code == "D":
                return
        start = now if not old or old[0] in TERMINAL or prompt else old[1]
        pid = client if client is not None else (old[4] if old and not prompt and old[0] not in TERMINAL else None)
        self.items[key] = [code, start, now, stamp if stamp is not None else (old[3] if old else None), pid]
        self.changed = True
        if len(self.items) > 256:
            del self.items[min(self.items, key=lambda k: self.items[k][2])]

    def verify(self, now, table):
        """End tasks whose client is gone. table: process_table() snapshot."""
        if not table:
            return  # Cannot tell: never guess that a task ended.
        running = {app: any(is_client(app, name) for _, name in table.values()) for app in CLIENTS}
        for key, item in self.items.items():
            if item[0] in TERMINAL:
                continue
            app = key[0] - 48
            pid = item[4]
            gone = (pid not in table or not is_client(app, table[pid][1])) if pid else not running[app]
            if gone:
                item[0], item[2] = "C", now
                self.changed = True

    def rows(self, now, desktop=None):
        # Retain terminal watermarks across display expiry, reconnects and restarts.
        keep = {k: v for k, v in self.items.items() if now - v[2] < FORGET}
        if len(keep) != len(self.items):
            self.changed = True
        self.items = keep
        view = dict(keep)
        for k, entry in (desktop or {}).items():
            hook = view.get(k)
            if hook and hook[2] >= entry[1]:
                # A current explicit approval or failure is more specific than a
                # generic turn-in-progress. A finished desktop turn supersedes it.
                if entry[0] not in TERMINAL and (hook[0] in TERMINAL or
                        (hook[0] == "A" and now - hook[2] < STALE) or hook[2] >= entry[2]):
                    continue
                if entry[0] in TERMINAL and hook[2] > entry[2] + 1:
                    continue
            view[k] = entry
        result = []
        for index in range(3):
            group = [v for k, v in view.items() if k[0] == 48 + index]
            active = [v for v in group if v[0] not in TERMINAL and now - v[2] < STALE]
            ended = [v for v in group if v[0] in TERMINAL and now - v[2] < VISIBLE_END]
            silent = [v for v in group if v[0] not in TERMINAL and
                      STALE <= now - v[2] < STALE + UNKNOWN_NOTICE and self.unknown]
            choices = active or ended or silent
            if not choices:
                result.append(("I", 0, 0))
                continue
            code, start, last = max(choices, key=lambda v: (bool(active) and v[0] == "A", v[2]))[:3]
            if choices is silent:
                code = "Q"
            elapsed = (last if ended and not active else now) - start
            # On this protocol D/E with zero means "duration unavailable".
            # Encode a measured sub-second completion in its first second.
            if code in ("D", "E") and 0 < elapsed < 1:
                elapsed = 1
            count = len(choices) if code not in TERMINAL else 0
            result.append((code, min(count, 99), min(99999, max(0, int(elapsed)))))
        return result

    def save(self, path, now):
        """Persist sessions (wall-clock times) so a forwarder restart keeps them."""
        wall = time.time()
        data = {k.decode(): [v[0], wall - (now - v[1]), wall - (now - v[2]), v[3], v[4]]
                for k, v in self.items.items()}
        tmp = path.with_name(".tasks.json")
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_NOFOLLOW, 0o600)
        with os.fdopen(fd, "w") as f:
            json.dump(data, f)
        os.replace(tmp, path)
        self.changed = False

    def load(self, path, now):
        try:
            with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW), "r") as f:
                data = json.load(f)
        except (OSError, ValueError):
            return
        wall = time.time()
        for k, v in data.items() if isinstance(data, dict) else ():
            try:
                code, start, last, stamp, pid = v
                if not re.fullmatch(r"[012][a-f0-9]{16}", k) or code not in LABELS or code == "Q":
                    continue
                if math.isfinite(float(start)) and 0 <= float(start) <= float(last) <= wall + 2 and wall - float(last) < FORGET:
                    self.items[k.encode()] = [code, now - (wall - float(start)), now - (wall - float(last)),
                                              int(stamp) if stamp is not None else None,
                                              int(pid) if pid else None]
            except (TypeError, ValueError):
                continue


def codex_activity(now, wall=None, path=None):
    """Use only local turn timing, state and item type. Never query item_json or messages."""
    wall = time.time() if wall is None else wall
    path = path or Path.home() / ".codex" / "thread_history_1.sqlite"
    if not path.is_file():
        return {}
    result = {}
    db = None
    try:
        db = sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True, timeout=0.04)
        db.execute("PRAGMA query_only=ON")
        turns = db.execute("""
            SELECT thread_id, turn_id, status, started_at, completed_at
            FROM thread_turns
            WHERE (root_turn_id IS NULL OR root_turn_id=turn_id)
              AND (started_at >= ? OR completed_at >= ?)
            ORDER BY started_at DESC, rollout_ordinal DESC LIMIT 64""",
            (wall - FORGET, wall - FORGET))
        for thread, turn, state, start, end in turns:
            if not start or start > wall + 2:
                continue
            key = ("1" + hashlib.sha256(thread.encode()).hexdigest()[:16]).encode()
            if key in result:
                continue
            if state == "inProgress":
                recent = db.execute("""
                    SELECT item_type, created_at_ms, completed_at_ms
                    FROM thread_items WHERE thread_id=? AND turn_id=?
                    ORDER BY rollout_ordinal DESC LIMIT 1""", (thread, turn)).fetchone()
                code, last = "T", start
                if recent:
                    kind, created, completed = recent
                    last = max(start, (completed or created or 0)/1000)
                    if not completed:
                        code = {"commandExecution": "X", "fileChange": "W",
                                "mcpToolCall": "U", "webSearch": "R"}.get(kind, "T")
            else:
                code = {"completed":"D", "failed":"E", "interrupted":"C"}.get(state)
                if not code or not end:
                    continue
                last = end
            result[key] = [code, now + start - wall, now + min(last, wall) - wall, None, None]
    except (sqlite3.Error, OSError, TypeError, ValueError, AttributeError):
        return {}  # Schema changes or lock contention must never stop forwarding.
    finally:
        if db is not None:
            db.close()
    return result


def mark_codex_shell(desktop, table, shells, now):
    # The desktop sometimes publishes a commandExecution only after exit.
    # Only attribute a non-interactive direct shell when there is a single
    # current turn, and never read process arguments or environment variables.
    live = [v for v in desktop.values() if v[0] not in TERMINAL]
    if len(live) != 1 or live[0][0] != "T":
        return
    for parent, age in shells:
        if table.get(parent, (0, ""))[1] == "codex" and 0 <= age <= now - live[0][1] + 1:
            live[0][0], live[0][2] = "X", now
            return


def frame(rows, limits=None):
    body = "".join(f"{c}{n:02d}{s:05d}" for c, n, s in rows)
    if limits is None:
        body = ("SC1:" + body).encode()
    else:
        if len(limits) != 6:
            raise ValueError("需要六组额度")
        suffix = "".join(("---" if p is None else f"{p:03d}") +
                         ("------" if t is None else f"{t:06d}") for p, t in limits)
        body = ("SC2:" + body + suffix).encode()
    return body + f"*{binascii.crc_hqx(body, 0xffff):04X}\n".encode()


def hooks(app):
    command = shlex.join([sys.executable, str(Path(__file__).resolve()), "hook", app])
    handler = {"type": "command", "command": command, "timeout": 2}
    entries = {name: [{"hooks": [dict(handler)]}] for name in EVENTS[app]}
    if app == "antigravity":
        # Antigravity lists handlers directly for non-tool events; wrapping them in
        # {"hooks": [...]} makes the whole hooks.json fail to load.
        # No PreToolUse/PostToolUse: Antigravity 2.35 treats the observer's "{}" reply to
        # PreToolUse as a denial and blocks every tool call. Session start/stop only.
        entries = {name: [dict(handler)] for name in ("PreInvocation", "Stop")}
    config = {"stackchan-monitor" if app == "antigravity" else "hooks": entries}
    if app == "claude":
        status = shlex.join([sys.executable, str(Path(__file__).resolve()), "statusline"])
        config["statusLine"] = {"type": "command", "command": status}
    return config


def statusline(path=FIFO):
    pair = quotas.EMPTY
    try:
        raw = sys.stdin.buffer.read(MAX_INPUT+1)
        if len(raw) <= MAX_INPUT:
            pair = quotas.claude(json.loads(raw))
            if pair != quotas.EMPTY:
                try:
                    quotas.save_claude(pair, path=path.with_name("claude-quota"))
                except OSError:
                    pass
                fd = pipe_fd(path, os.O_WRONLY)
                try:
                    os.write(fd, quotas.packet(pair))
                finally:
                    os.close(fd)
    except (OSError, ValueError, TypeError, RecursionError):
        pass
    print("Claude  " + quotas.summary(quotas.seconds(pair, time.time())))


def describe(limits):
    return " | ".join(f"{name} {quotas.summary(limits[i*2:i*2+2])}" for i, name in enumerate(APPS))


def open_serial(path):
    fd = os.open(path, os.O_RDWR | os.O_NONBLOCK | os.O_NOCTTY | os.O_NOFOLLOW)
    try:
        if not os.isatty(fd):
            raise ValueError("需要串口设备")
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        tty.setraw(fd, termios.TCSANOW)
        attrs = termios.tcgetattr(fd)
        attrs[4] = attrs[5] = termios.B115200
        attrs[2] &= ~termios.HUPCL
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
        return fd
    except Exception:
        os.close(fd)
        raise


def hid_idle():
    """Seconds since the last keyboard/mouse input (IOHIDSystem; needs no permission)."""
    try:
        out = subprocess.run(["/usr/sbin/ioreg", "-c", "IOHIDSystem", "-d", "4"],
                             capture_output=True, text=True, timeout=3).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    match = re.search(r'"HIDIdleTime" = (\d+)', out)
    return int(match[1]) / 1e9 if match else None


def nudge_line(kind, seq):
    """SN1 care line understood by firmware 2.2.15+ (older firmware ignores it)."""
    body = f"SN1:{kind}{seq % 10000:04d}".encode()
    return body + f"*{binascii.crc_hqx(body, 0xffff):04X}\n".encode()


class Care:
    """Sitting and water reminders from keyboard/mouse activity on this Mac.

    Activity means input within the last BREAK seconds. Sitting: a nudge after `sit`
    seconds of activity without a break of BREAK seconds, then every REPEAT seconds while
    still no break. Water: a nudge after every `water` seconds of time with input (within
the last two checks);
    being away for AWAY seconds starts the count again. Each nudge is repeated for
    RESEND seconds so it survives a lost datagram or a USB reconnect."""

    BREAK = 5 * 60
    AWAY = 30 * 60
    REPEAT = 30 * 60
    RESEND = 60
    CHECK = 15

    def __init__(self, sit=60 * 60, water=45 * 60, idle=hid_idle, seq=None):
        self.sit, self.water, self.idle = sit, water, idle
        self.seq = secrets.randbelow(10000) if seq is None else seq
        self.active_since = None
        self.next_sit = None
        self.drunk = 0.0
        self.last = None
        self.next_check = 0
        self.outgoing = []          # (line, until)

    def tick(self, now):
        """Returns the kinds ('S', 'W') that became due on this call."""
        due = []
        if now >= self.next_check:
            self.next_check = now + self.CHECK
            idle = self.idle()
            if idle is not None:
                due = self._update(now, idle)
        self.outgoing = [(line, until) for line, until in self.outgoing if until > now]
        return due

    def _update(self, now, idle):
        step = 0 if self.last is None else min(now - self.last, 2 * self.CHECK)
        self.last = now
        due = []
        if idle >= self.BREAK:
            self.active_since = self.next_sit = None
            if idle >= self.AWAY:
                self.drunk = 0.0
            return due
        if self.active_since is None:
            self.active_since = now - idle
            self.next_sit = self.active_since + self.sit
        if idle < 2 * self.CHECK:   # Input during this interval: it counts as time at the Mac.
            self.drunk += step
        if now >= self.next_sit:
            due.append("S")
            self.next_sit = now + self.REPEAT
        if self.drunk >= self.water:
            due.append("W")
            self.drunk = 0.0
        for kind in due:
            self.seq = (self.seq + 1) % 10000
            self.outgoing.append((nudge_line(kind, self.seq), now + self.RESEND))
        return due

    def lines(self):
        return [line for line, _ in self.outgoing]


def send(fd, rows, limits=None):
    packet = frame(rows, limits)
    if os.write(fd, packet) != len(packet):
        raise OSError("串口写入不完整")


def parse_version(text):
    try:
        return tuple(int(x) for x in text.split(".")[:3])
    except ValueError:
        return None


def private_ip(addr):
    try:
        a = socket.inet_aton(addr)
    except OSError:
        return False
    return a[0] == 10 or a[0] == 127 or (a[0] == 172 and 16 <= a[1] < 32) or (a[0] == 192 and a[1] == 168)


def read_key(path):
    """The Wi-Fi pairing key (16 bytes) or None. Only a private 0600 file is trusted."""
    try:
        with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW), "rb") as f:
            info = os.fstat(f.fileno())
            if info.st_uid != os.getuid() or info.st_mode & 0o077:
                return None
            raw = f.read(64).strip()
        return bytes.fromhex(raw.decode()) if re.fullmatch(rb"[0-9a-f]{32}", raw) else None
    except (OSError, ValueError):
        return None


def sign(key, counter, packet):
    """SU1 datagram: the robot checks the tag and that the counter keeps increasing."""
    head = f"{counter:016x}:".encode()
    tag = hmac.new(key, head + packet, hashlib.sha256).digest()[:8].hex().encode()
    return b"SU1:" + head + tag + b":" + packet


def key_line(key):
    body = b"SCK1:" + key.hex().encode()
    return body + f"*{binascii.crc_hqx(body, 0xffff):04X}\n".encode()


def local_broadcasts():
    """Directed broadcast addresses of this Mac's private interfaces. macOS refuses
    255.255.255.255 without a bound interface (EHOSTUNREACH)."""
    try:
        out = subprocess.run(["/sbin/ifconfig"], capture_output=True, text=True, timeout=3).stdout
    except (OSError, subprocess.SubprocessError):
        return []
    found = []
    for line in out.splitlines():
        parts = line.split()
        if "broadcast" in parts:
            addr = parts[parts.index("broadcast") + 1] if parts.index("broadcast") + 1 < len(parts) else ""
            if private_ip(addr) and addr not in found:
                found.append(addr)
    return found


class Link:
    """Wi-Fi sender: signs when paired, learns the robot's address from its replies and
    falls back to broadcast discovery when the robot stops answering."""

    LOST = 15      # Seconds without a reply before broadcasting to find the robot again.
    PLAIN = 30     # Seconds without a reply before also sending unsigned (old firmware).

    def __init__(self, mode, state_dir, clock=time.monotonic, broadcasts=local_broadcasts):
        self.dir = state_dir
        self.broadcasts = broadcasts
        self.cached = (None, [])
        self.clock = clock
        self.auto = mode == "auto"
        self.target = None if mode in ("auto", "broadcast") else mode
        self.saved = None
        try:
            saved = (state_dir / "robot-ip").read_text().strip()
            if private_ip(saved):
                self.saved = saved
        except OSError:
            pass
        if self.auto and self.saved:
            self.target = self.saved
        self.broadcast = mode == "broadcast"
        self.key = read_key(state_dir / "udp-key")
        self.counter = 0
        self.last_reply = None
        self.started = clock()
        self.peer = None
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.sock.setblocking(False)

    def silent_for(self):
        return self.clock() - (self.last_reply if self.last_reply is not None else self.started)

    def destinations(self):
        out = []
        if self.target:
            out.append(self.target)
        if self.broadcast or (self.auto and (not self.target or self.silent_for() >= self.LOST)):
            when, cached = self.cached
            if when is None or self.clock() - when >= 60:
                cached = [a for a in self.broadcasts() if a != self.target]
                self.cached = (self.clock(), cached)
            out.extend(cached)
        return out

    def send(self, packet):
        datagrams = [packet]
        if self.key:
            self.counter = max(self.counter + 1, int(time.time() * 1000))
            datagrams = [sign(self.key, self.counter, packet)]
            if self.silent_for() >= self.PLAIN:
                datagrams.append(packet)
        failure = None
        delivered = False
        for addr in self.destinations():
            for data in datagrams:
                try:
                    self.sock.sendto(data, (addr, UDP_PORT))
                    delivered = True
                except OSError as exc:   # One unreachable broadcast must not stop the rest.
                    failure = exc
        if failure and not delivered:
            raise failure

    def poll(self):
        """Read replies; returns a message when the robot's address changed."""
        note = None
        while True:
            try:
                data, (addr, _) = self.sock.recvfrom(256)
            except (BlockingIOError, InterruptedError):
                return note
            if not data.startswith(b"SCA1 ") or not private_ip(addr):
                continue
            self.last_reply = self.clock()
            self.peer = parse_version(data[5:].strip().decode(errors="replace"))
            if (self.auto or self.broadcast) and addr != self.target:
                note = f"找到小花 {addr}"
                self.target = addr
            if addr != self.saved:
                # Remember the address in every mode, so `--udp auto` works next time even on
                # networks where broadcasts cannot reach the robot (other subnet, AP isolation).
                try:
                    tmp = self.dir / ".robot-ip"
                    tmp.write_text(addr + "\n")
                    os.chmod(tmp, 0o600)
                    os.replace(tmp, self.dir / "robot-ip")
                    self.saved = addr
                except OSError:
                    pass

    def close(self):
        self.sock.close()


class Throttle:
    """Print a repeated message at most once a minute."""

    def __init__(self):
        self.seen = {}

    def __call__(self, *parts, err=True):
        text = " ".join(str(p) for p in parts)
        now = time.monotonic()
        if now - self.seen.get(text, -1e9) >= 60:
            self.seen[text] = now
            print(text, file=sys.stderr if err else sys.stdout, flush=True)


def serve(port, path=FIFO, meter=None, udp=None, care=None):
    path.parent.mkdir(mode=0o700, exist_ok=True)
    info = path.parent.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise PermissionError("需要当前用户专用的事件目录")
    try:
        os.mkfifo(path, 0o600)
    except FileExistsError:
        pass
    lock = os.open(path.parent / "lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    source = pipe_fd(path, os.O_RDWR)
    state = path.with_name("tasks.json")
    status_path = path.with_name("forwarder-status.json")
    tasks, buf, serial, next_tick = Tasks(unknown=False), b"", None, 0
    tasks.load(state, time.monotonic())
    serial_in, usb_peer = b"", None
    log = Throttle()
    link = Link(udp, path.parent) if udp else None
    if link:
        print("Wi-Fi 发送到", ", ".join(link.destinations()) or "（等待发现）",
              "· 已配对" if link.key else "· 未配对", flush=True)
    desktop, next_desktop = {}, 0
    table, table_at, next_verify, next_status, stale_note = {}, -1e9, 0, 0, None
    try:
        while True:
            readable, _, _ = select.select([source], [], [], max(0, next_tick - time.monotonic()))
            now = time.monotonic()
            if readable:
                buf += os.read(source, 4096)
                *lines, buf = buf.split(b"\n")
                if len(buf) > 64:
                    buf = b"!"
                for line in lines:
                    if meter and line.startswith(b"Q"):
                        # The file carries both per-window times; FIFO is a wake-up only.
                        cache = path.with_name("claude-quota")
                        if not meter.load_claude(cache) and not cache.exists():
                            meter.accept(line)
                        continue
                    pid = re.search(rb":(\d{1,7})$", line)
                    client = None
                    if pid:
                        if now - table_at > 2:
                            table, table_at = process_table(), now
                        client = find_client(line[0] - 48, int(pid[1]), table) if line[:1] in b"012" else None
                    tasks.accept(line, now, client)
            if now < next_tick:
                continue
            next_tick = now + 1
            try:
                if now >= next_desktop:
                    shells = []
                    table, table_at = process_table(shells), now
                    desktop = codex_activity(now) if any(is_client(1, n) for _, n in table.values()) else {}
                    mark_codex_shell(desktop, table, shells, now)
                    next_desktop = now + 2
                if now >= next_verify:
                    tasks.verify(now, table)
                    next_verify = now + VERIFY_EVERY
                peer = max(filter(None, [usb_peer, link.peer if link else None]), default=None)
                tasks.unknown = peer is not None and peer >= PROTO_Q
                rows = tasks.rows(now, desktop)
                if tasks.changed:
                    tasks.save(state, now)
                limits = None
                if meter:
                    meter.load_claude(path.with_name("claude-quota"))
                    meter.refresh()
                    limits = meter.read()
                    stale = sum(None in w for w in limits[:2])
                    if stale != stale_note:
                        print(("Claude 两项额度已更新", "Claude 仅一项完整", "Claude 额度不完整或已过期")[stale],
                              file=sys.stderr if stale else sys.stdout, flush=True)
                        stale_note = stale
                packet = frame(rows, limits)
                if care:
                    for kind in care.tick(now):
                        print(time.strftime("%H:%M"), "提醒：", "起来活动一下" if kind == "S" else "喝口水", flush=True)
                extra = care.lines() if care else []
                if link:
                    try:
                        link.send(packet)
                        for line in extra:
                            link.send(line)
                        note = link.poll()
                        if note:
                            print(note, flush=True)
                    except OSError as err:
                        log("Wi-Fi 发送失败", err)
                if now >= next_status:
                    write_status(status_path, rows, limits, meter, link, usb_peer, serial is not None, port)
                    next_status = now + 5
            except Exception as err:  # Keep forwarding: one bad tick must not stop the service.
                log("转发出错，已跳过本次：", type(err).__name__, err)
                continue
            if not port:
                if link:
                    continue
                print(" | ".join(f"{a} {LABELS[c]} ({n}) {s}s" for a, (c, n, s)
                                 in zip(APPS, rows)), describe(limits) if limits else "", flush=True)
                continue
            try:
                if serial is None:
                    serial = open_serial(port)
                    print("串口已打开", port, flush=True)
                # Robot log output is discarded, never logged or sent to hooks; only its
                # "SCA1 <version>" reply is read.
                if select.select([serial], [], [], 0)[0]:
                    data = os.read(serial, 16384)
                    if not data:
                        raise OSError("USB 已断开")
                    serial_in = (serial_in + data)[-512:]
                    for match in re.finditer(rb"SCA1 (\d+\.\d+\.\d+)\r?\n", serial_in):
                        usb_peer = parse_version(match[1].decode())
                    serial_in = serial_in[serial_in.rfind(b"\n") + 1:]
                send(serial, rows, limits)
                for line in extra:
                    if os.write(serial, line) != len(line):
                        raise OSError("串口写入不完整")
            except (OSError, termios.error) as err:
                if serial is not None:
                    os.close(serial)
                    serial = None
                usb_peer = None
                log("等待串口重连", err)
                next_tick = now + 3
    finally:
        if link:
            link.close()
        if serial is not None:
            os.close(serial)
        if tasks.changed:
            try:
                tasks.save(state, time.monotonic())
            except OSError:
                pass
        os.close(source)
        os.close(lock)


def write_status(path, rows, limits, meter, link, usb_peer, usb_open, port):
    """Small JSON snapshot for `monitor.py status`: states and ages only, no content."""
    data = {
        "time": int(time.time()), "pid": os.getpid(),
        "rows": [list(r) for r in rows],
        "usb": {"port": port, "open": usb_open, "firmware": ".".join(map(str, usb_peer)) if usb_peer else None},
        "wifi": None if not link else {
            "target": link.target, "paired": bool(link.key),
            "reply_age": None if link.last_reply is None else int(link.clock() - link.last_reply),
            "firmware": ".".join(map(str, link.peer)) if link.peer else None},
        "quota_age": meter.ages() if meter else None,
        "limits": limits,
    }
    tmp = path.with_name(".forwarder-status.json")
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, "w") as f:
        json.dump(data, f)
    os.replace(tmp, path)


def status(directory=FIFO.parent):
    """Print what the forwarder and the Claude desktop collector are doing."""
    now = time.time()
    code = 0
    try:
        lock = os.open(directory / "lock", os.O_RDWR | os.O_NOFOLLOW)
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            print("转发程序：未运行")
            code = 1
        except BlockingIOError:
            print("转发程序：运行中")
        finally:
            os.close(lock)
    except OSError:
        print("转发程序：未运行（从未启动）")
        code = 1
    try:
        st = json.loads((directory / "forwarder-status.json").read_text())
        age = int(now - st["time"])
        print(f"  状态更新于 {age} 秒前" + ("（历史状态）" if age >= 15 or code else ""))
        for app, (c, n, sec) in zip(APPS, st["rows"] if age < 15 and not code else []):
            print(f"  {app:12} {LABELS.get(c, c)}  会话 {n}  {sec}s")
        usb = st.get("usb") or {}
        if usb.get("port"):
            print(f"  USB {usb['port']}  {'已连接' if usb.get('open') and not code and age < 15 else '未连接'}  协议 {usb.get('firmware') or '未知'}")
        wifi = st.get("wifi")
        if wifi:
            reply = wifi.get("reply_age")
            if reply is not None:
                reply += max(0, age)
            print(f"  Wi-Fi 目标 {wifi.get('target') or '广播'}  {'已配对' if wifi.get('paired') else '未配对'}"
                  f"  最近回应 {'无' if reply is None else str(reply) + ' 秒前'}  协议 {wifi.get('firmware') or '未知'}")
        ages = st.get("quota_age") if age < 15 and not code else None
        if ages:
            for app, a in zip(APPS, ages):
                print(f"  {app:12} 额度 {'无数据' if a is None else str(a) + ' 秒前'}")
    except (OSError, ValueError, KeyError, TypeError):
        print("  没有状态文件")
    import doctor
    snapshot, _ = doctor.check_claude_quota(directory, now)
    print("Claude 额度快照 " + snapshot["detail"])
    try:
        rows = [l.split() for l in (directory / "desktop-history").read_text().splitlines()]
        recent = [r for r in rows if len(r) >= 2 and now - int(r[0]) < 3600]
        ok = [r for r in recent if r[1] == "ok"]
        partial = sum(r[1] == "ok-btn" or r[1].startswith("partial-") for r in recent)
        skipped = sum(r[1] in ("backoff", "busy", "closed", "inactive") for r in recent)
        failed = len(recent) - len(ok) - partial - skipped
        last_ok = next((int(r[0]) for r in reversed(rows) if len(r) >= 2 and r[1] == "ok"), None)
        print(f"桌面采集：近 1 小时 {len(recent)} 次，完整 {len(ok)}，部分 {partial}，跳过 {skipped}，失败 {failed}；最近一次 {rows[-1][1]}"
              f"（{int(now - int(rows[-1][0]))} 秒前）；上次完整采集 "
              + ("从未" if last_ok is None else f"{int(now - last_ok)} 秒前"))
    except (OSError, ValueError, IndexError):
        print("桌面采集：没有记录")
    return code


def pair(port, clear=False, directory=FIFO.parent, timeout=8):
    """Send the Wi-Fi key to the robot over USB. Needs firmware 2.2.13 or later."""
    key_path = directory / "udp-key"
    key = bytes(16) if clear else (read_key(key_path) or secrets.token_bytes(16))
    fd = open_serial(port)
    try:
        deadline, buf, version, saved = time.monotonic() + timeout, b"", None, False
        sent_key = False
        while time.monotonic() < deadline and not saved:
            if version is None:
                send(fd, [("I", 0, 0)] * 3)  # Any valid frame makes the robot announce itself.
            elif not sent_key:
                os.write(fd, key_line(key))
                sent_key = True
            if select.select([fd], [], [], 0.5)[0]:
                buf = (buf + os.read(fd, 16384))[-4096:]
                found = re.findall(rb"SCA1 (\d+\.\d+\.\d+)", buf)
                if found and version is None:
                    version = parse_version(found[-1].decode())
                    if version < PROTO_Q:
                        raise SystemExit(f"小花固件 {found[-1].decode()} 不支持配对，需要 2.2.13 或更新版本")
                saved = sent_key and re.search(rb"Task panel key (saved|cleared)", buf) is not None
        if not saved:
            raise SystemExit("没有收到小花的确认，请确认 USB 已连接、转发程序没有占用串口")
    finally:
        os.close(fd)
    if clear:
        try:
            key_path.unlink()
        except FileNotFoundError:
            pass
        print("已取消 Wi-Fi 配对：小花重新接受未签名的数据")
    else:
        tmp = key_path.with_name(".udp-key")
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_NOFOLLOW, 0o600)
        with os.fdopen(fd, "w") as f:
            f.write(key.hex() + "\n")
        os.replace(tmp, key_path)
        print("已配对：小花只接受这台 Mac 签名的 Wi-Fi 数据。请重启转发程序。")


def main():
    parser = argparse.ArgumentParser()
    commands = parser.add_subparsers(dest="action", required=True)
    for name in ("config", "hook"):
        commands.add_parser(name).add_argument("app", choices=APPS)
    run = commands.add_parser("run")
    run.add_argument("--port", help="指定 /dev/cu.usbmodem…，省略时仅在终端预览")
    commands.add_parser("statusline")
    commands.add_parser("claude-import", help="从标准输入导入 Claude 桌面用量快照，保留 30 分钟")
    snapshot = commands.add_parser("snapshot", help="单次查询三家额度，Claude 使用最近 30 分钟的快照")
    for cmd in (run, snapshot):
        cmd.add_argument("--agy", help="已登录的 Antigravity CLI 路径")
        cmd.add_argument("--agy-group", default="", help="指定完整模型组名称，默认首个有效组")
        cmd.add_argument("--no-poll", action="store_true", help="禁止调用 Codex 和 Antigravity 查询")
    run.add_argument("--tasks-only", action="store_true", help="只发旧版 SC1 任务帧")
    run.add_argument("--sit-minutes", type=int, default=50, help="连续使用电脑多少分钟后提醒起来活动，0 关闭（需固件 2.2.15+）")
    run.add_argument("--water-minutes", type=int, default=45, help="累计使用电脑多少分钟提醒喝水，0 关闭（需固件 2.2.15+）")
    run.add_argument("--udp", metavar="IP", help="通过 Wi-Fi 发送：小花的局域网 IP、auto（自动发现，推荐）或 broadcast（需固件 2.2.9+）")
    pairing = commands.add_parser("pair", help="通过 USB 把 Wi-Fi 密钥写入小花（固件 2.2.13+）")
    pairing.add_argument("--port", required=True, help="/dev/cu.usbmodem…")
    pairing.add_argument("--clear", action="store_true", help="取消配对")
    commands.add_parser("status", help="查看转发程序和 Claude 桌面采集的运行状态")
    demo = commands.add_parser("demo")
    demo.add_argument("--wire", action="store_true", help="输出固件接收的原始数据帧")
    diag = commands.add_parser("doctor", help="只读健康诊断（目录、锁、串口、采集、Hook）")
    diag.add_argument("--json", action="store_true", help="输出 JSON 格式")
    diag.add_argument("--no-launchctl", action="store_true", help="跳过 launchctl 查询")
    args = parser.parse_args()
    if args.action == "doctor":
        import doctor
        sys.exit(doctor.main((["--json"] if args.json else []) + (["--no-launchctl"] if args.no_launchctl else [])))
    elif args.action == "hook":
        relay(args.app)
    elif args.action == "statusline":
        statusline()
    elif args.action == "status":
        sys.exit(status())
    elif args.action == "pair":
        if not re.fullmatch(r"/dev/cu\.usbmodem[\w.-]+", args.port):
            parser.error("请指定 StackChan 的 /dev/cu.usbmodem… 设备")
        try:
            pair(args.port, args.clear)
        except BlockingIOError:
            parser.error("串口正被占用：请先停止使用 --port 的转发程序")
    elif args.action == "claude-import":
        try:
            data = json.loads(sys.stdin.buffer.read(MAX_INPUT+1))
            pair = quotas.claude(data)
            stamp = float(data["observed_at"])
            if pair == quotas.EMPTY or not 0 <= time.time()-stamp < quotas.CLAUDE_TTL:
                raise ValueError
            quotas.save_claude(pair, "desktop", stamp=stamp)
            print("Claude Desktop", quotas.summary(quotas.seconds(pair, time.time())))
        except (TypeError, KeyError, ValueError, RecursionError):
            parser.error("需要有效的 Claude 用量和实际采集时间 observed_at")
    elif args.action == "snapshot":
        meter = quotas.Meter(args.agy, args.agy_group, not args.no_poll)
        cached = meter.load_claude()
        if cached:
            print("Claude", cached[0], time.strftime("%m-%d %H:%M:%S", time.localtime(cached[1])), file=sys.stderr)
        if not sys.stdin.isatty() and select.select([sys.stdin], [], [], 1)[0]:
            raw = sys.stdin.buffer.read(MAX_INPUT+1)
            if raw and len(raw) <= MAX_INPUT:
                try:
                    meter.accept(quotas.packet(quotas.claude(json.loads(raw))).strip())
                except (ValueError, RecursionError):
                    parser.error("需要有效的 Claude 状态栏 JSON")
        meter.refresh(wait=True)
        print(describe(meter.read()))
    elif args.action == "config":
        print(json.dumps(hooks(args.app), ensure_ascii=False, indent=2))
    elif args.action == "demo":
        tasks = Tasks()
        for app, payload in zip(APPS, [
            {"hook_event_name": "PreToolUse", "tool_name": "Edit"},
            {"hook_event_name": "PermissionRequest"},
            {"hookEventName": "PreToolUse", "toolCall": {"name": "run_command"}},
        ]):
            tasks.accept(normalize(app, dict(payload, session_id="example")).strip(), 0)
        rows = tasks.rows(15)
        if args.wire:
            sys.stdout.buffer.write(frame(rows))
        else:
            print("StackChan  ·  模拟数据  ·  USB 未启用")
            for app, (code, count, seconds) in zip(("Claude", "Codex", "Antigravity"), rows):
                print(f"{app:12} {LABELS[code]:　<3}   {seconds // 60:02}:{seconds % 60:02}")
    else:
        if args.port and not re.fullmatch(r"/dev/cu\.usbmodem[\w.-]+", args.port):
            parser.error("请指定 StackChan 的 /dev/cu.usbmodem… 设备")
        if args.udp and args.udp not in ("broadcast", "auto") and not private_ip(args.udp):
            parser.error("--udp 需要局域网 IPv4 地址、auto 或 broadcast")
        try:
            meter = None if args.tasks_only else quotas.Meter(args.agy, args.agy_group, not args.no_poll)
            sit, water = max(0, args.sit_minutes) * 60, max(0, args.water_minutes) * 60
            care = Care(sit or float("inf"), water or float("inf")) if sit or water else None
            serve(args.port, meter=meter, udp=args.udp, care=care)
        except BlockingIOError:
            parser.error("已有一个 StackChan 转发进程正在运行")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
