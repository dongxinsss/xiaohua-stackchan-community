"""Quota adapters. Retain only remaining percent and absolute reset time."""
import fcntl
import datetime as dt
import json
import math
import os
from pathlib import Path
import re
import select
import shutil
import stat
import tempfile
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

EMPTY = ((None, None), (None, None))
DURATIONS = (18000, 604800)


def number(value):
    if isinstance(value, (float, int)) and not isinstance(value, bool) and abs(value) < 1e15:
        return value


def epoch(value):
    if isinstance(value, dict):
        value = value.get("seconds")
    if isinstance(value, str):
        if value.isdecimal() and len(value) < 16:
            value = int(value)
        else:
            try:
                date = dt.datetime.fromisoformat(value.replace("Z", "+00:00"))
                return int(date.timestamp()) if date.tzinfo else None
            except (ValueError, OverflowError, OSError):
                return None
    n = number(value)
    if n is not None and n > 0:
        return int(n / 1000 if n >= 1e12 else n)


def fields(data):
    return {k.replace("_", "").lower(): v for k, v in data.items()} if isinstance(data, dict) else {}


def window(data):
    d = fields(data)
    if d.get("disabled"):
        return None, None
    p = None
    for key in ("left", "remaining"):
        value = d.get(key)
        if isinstance(value, str) and re.fullmatch(r"[0-9]{1,3}(?:[.][0-9]+)?%", value):
            d.setdefault("remainingpercent", float(value[:-1]))
    for key, scale, used in (("remainingfraction", 100, False), ("remainingpercentage", 1, False),
                             ("remainingpercent", 1, False), ("usedpercentage", 1, True),
                             ("usedpercent", 1, True)):
        n = number(d.get(key))
        if n is not None:
            x = n * scale
            if 0 <= x <= 100:
                x = 100 - x if used else x
                p = max(1, min(99, int(x + 0.5))) if 0 < x < 100 else int(x)
            break
    return p, epoch(d.get("resetsat") or d.get("resettime") or d.get("resetat") or d.get("resets") or d.get("reset"))


def named(data):
    d = fields(data)
    return (window(d.get("fivehour") or d.get("5h")),
            window(d.get("sevenday") or d.get("weekly") or d.get("7d")))


def claude(data):
    return named(fields(data).get("ratelimits"))


def codex(data):
    data = fields(data)
    d = fields(fields(data.get("ratelimitsbylimitid")).get("codex") or data.get("ratelimits"))
    if d.get("limitid") not in (None, "codex"):
        return EMPTY
    result = list(EMPTY)
    for k in ("primary", "secondary"):
        item = fields(d.get(k))
        mins = item.get("windowdurationmins", item.get("windowminutes"))
        if mins in (300, 10080):
            result[int(mins == 10080)] = window(item)
    return tuple(result)


def query_codex(executable):
    # Short-lived stdio session, no thread creation or conversation access.
    init = {"method": "initialize", "id": 1, "params": {"clientInfo": {
        "name": "stackchan_monitor", "title": "StackChan", "version": "0.2.0"}}}
    with subprocess.Popen([executable, "app-server"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, bufsize=0) as proc:
        def write(obj):
            proc.stdin.write(json.dumps(obj).encode() + b"\n")
        try:
            write(init)
            end = time.monotonic() + 12
            buf = b""
            while time.monotonic() < end and len(buf) < 1048576:
                if not select.select([proc.stdout], [], [], max(0, end-time.monotonic()))[0]:
                    break
                block = proc.stdout.read(65536)
                if not block:
                    break
                *lines, buf = (buf+block).split(b"\n")
                for line in lines:
                    msg = json.loads(line)
                    if msg.get("error"):
                        return EMPTY
                    if msg.get("id") == 1:
                        write({"method": "initialized"})
                        write({"method": "account/rateLimits/read", "id": 2, "params": {}})
                    elif msg.get("id") == 2:
                        return codex(msg.get("result"))
            return EMPTY
        finally:
            proc.stdin.close()
            try:
                proc.wait(timeout=1)
            except subprocess.TimeoutExpired:
                proc.kill()


def seconds(pair, now, *, agy=False):
    out = []
    for duration, (pct, reset) in zip(DURATIONS, pair):
        remaining = None if reset is None else math.ceil(reset-now)
        # Fresh, unused agy buckets may start on the server clock, slightly ahead of the Mac.
        # Keep the absolute time intact; only cap the seconds encoded for the SC2 display.
        if agy and pct == 100 and remaining is not None and duration < remaining <= duration + 60:
            remaining = duration
        if remaining is not None and remaining <= 0:
            out.append((None, None))
        else:
            out.append((pct, remaining if remaining is not None and remaining <= duration else None))
    return tuple(out)


def summary(pair):
    def fmt(p, s):
        value = "--" if p is None else f"{p}%"
        timer = "--" if s is None else f"{s//3600:02}:{s//60%60:02}:{s%60:02}"
        return f"{value} / {timer}"
    return f"5h {fmt(*pair[0])}   7d {fmt(*pair[1])}"


def period(label):
    s = re.sub(r"[-_ ]", "", str(label).lower())
    if re.search(r"(?<!\d)(?:5h|fivehour|5小时|18000s|300min)", s):
        return 0
    if re.search(r"week|(?<!\d)(?:7d|sevenday|7天|604800s|10080min)|每周", s):
        return 1


def agy_text(text, now):
    """Some CLI versions wrap the printed usage table in a JSON string."""
    groups = {}
    group = ""
    for line in text.splitlines():
        row = re.sub(r"\x1b\[[0-9;]*m", "", line).strip(" │|")
        match = re.search(r"\b((?:5|five)[ -]?h(?:ours?)?|weekly|7[ -]?days?)\b", row, re.I)
        if not match:
            continue
        name = row[:match.start()].strip(" \t│|:·-")
        group = name or group
        tail = row[match.end():]
        percent = re.search(r"(\d+(?:\.\d+)?)\s*%", tail)
        reset = re.search(r"\d{4}-\d\d-\d\dT[\d:.]+(?:Z|[+-]\d\d:\d\d)", tail)
        clock = epoch(reset[0]) if reset else None
        if not clock:
            units = re.findall(r"(\d+)\s*(d|h|m|s)(?:ays?|ours?|in(?:utes?)?|ec(?:onds?)?)?\b", tail, re.I)
            if units:
                clock = int(now) + sum(int(n)*dict(d=86400, h=3600, m=60, s=1)[u.lower()] for n, u in units)
        bucket = window({"remainingPercent": float(percent[1]) if percent else None, "resetAt": clock})
        if bucket != (None, None):
            groups.setdefault(group, list(EMPTY))[period(match[1])] = bucket
    return groups


def agy_groups(data, now):
    if isinstance(data, str):
        try:
            data = json.loads(data)
            if isinstance(data, str):
                return agy_text(data, now)
        except ValueError:
            return agy_text(data, now)
    if isinstance(data, list):
        data = {"groups": data}
    d = fields(data)
    # agy 1.5.32 returns a translated text table plus official numeric buckets.
    command = fields(d.get("command"))
    payload = fields(command.get("data"))
    if command.get("name") == "usage" and payload.get("groups"):
        return agy_groups(payload, now)
    for key in ("quotasummary", "result", "response", "output", "usage", "data", "text"):
        if d.get(key):
            return agy_groups(d[key], now)
    groups = {}
    entries = d.get("groups") or d.get("modelgroups") or d.get("quotas") or d.get("rows") or [data]
    if isinstance(entries, dict):
        entries = [dict(v, group=k) for k, v in entries.items() if isinstance(v, dict)]
    for entry in entries:
        item = fields(entry)
        name = str(item.get("modelgroup") or item.get("group") or item.get("model") or item.get("displayname") or item.get("name") or "")
        out = groups.setdefault(name, list(EMPTY))
        for i, bucket in enumerate(named(item)):
            if bucket != (None, None):
                out[i] = bucket
        for bucket in item.get("buckets") or item.get("limits") or [entry]:
            b = fields(bucket)
            slot = period(b.get("refreshwindowlabel") or b.get("window") or b.get("limit")
                          or b.get("displayname") or b.get("bucketid"))
            if slot is not None and not b.get("disabled"):
                out[slot] = window(b)
    return groups


def antigravity(data, group="", now=None):
    groups = agy_groups(data, time.time() if now is None else now)
    if not group and "Gemini Models" in groups:
        group = "Gemini Models"
    for name, windows in groups.items():
        if (not group or group.casefold() == name.casefold()) and tuple(windows) != EMPTY:
            return name, tuple(windows)
    return group, EMPTY


def query_agy(executable, group):
    result = subprocess.run([executable, "usage", "--json"], stdin=subprocess.DEVNULL,
                            capture_output=True, timeout=12, check=True)
    return antigravity(result.stdout.decode(), group)


def executable(app):
    if app == "codex":
        path = Path("/Applications/ChatGPT.app/Contents/Resources/codex-cli/CodexCLI.app/Contents/MacOS/codex")
    else:
        path = Path.home()/".local/bin/agy"
    return shutil.which(app) or (str(path) if os.access(path, os.X_OK) else None)


def packet(pair):
    # Atomic, fixed-size allowlist. Status line input may contain private data.
    return ("Q" + "".join(("---" if p is None else f"{p:03d}") +
                          ("----------" if not t or t > 9999999999 else f"{t:010d}")
                          for p, t in pair) + "\n").encode()


CLAUDE_CACHE = Path.home()/".stackchan-monitor"/"claude-quota"
CLAUDE_TTL = 1800


def cached_stamp(path=CLAUDE_CACHE):
    """Collection time of the cached Claude snapshot, or None when absent or unreadable."""
    try:
        with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), "rb") as f:
            return float(f.read(128).split()[0])
    except (OSError, ValueError, IndexError):
        return None


def decode_packet(line):
    if not re.fullmatch(rb"Q(?:(?:---|\d{3})(?:----------|\d{10})){2}", line):
        raise ValueError("invalid quota packet")
    pair = []
    for k in (1, 14):
        p, t = line[k:k+3], line[k+3:k+13]
        if p.isdigit() and int(p) > 100:
            raise ValueError("invalid percentage")
        pair.append((int(p) if p.isdigit() else None, int(t) if t.isdigit() else None))
    return tuple(pair)


def read_cache(path):
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), "rb") as f:
        info = os.fstat(f.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
            raise PermissionError("unsafe cache")
        fields = f.read(192).split()
    if len(fields) not in (3, 5) or fields[1] not in (b"desktop", b"statusline"):
        raise ValueError("invalid quota cache")
    stamp = float(fields[0])
    times = tuple(map(float, fields[3:])) if len(fields) == 5 else (stamp, stamp)
    if not math.isfinite(stamp) or any(not math.isfinite(t) or not 0 <= t <= stamp for t in times):
        raise ValueError("invalid timestamps")
    return stamp, fields[1].decode(), decode_packet(fields[2]), times


def fresh_windows(pair, times, now):
    return tuple(w if 0 <= now - t < CLAUDE_TTL else (None, None)
                 for w, t in zip(pair, times))


def save_claude(pair, source="statusline", path=CLAUDE_CACHE, stamp=None):
    if pair == EMPTY or source not in ("statusline", "desktop"):
        return
    path.parent.mkdir(mode=0o700, exist_ok=True)
    info = path.parent.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise PermissionError("需要当前用户专用的额度目录")
    stamp = time.time() if stamp is None else stamp
    if not math.isfinite(stamp) or stamp <= 0:
        return
    # Desktop and statusLine may finish concurrently. Merge under a common lock.
    lock = os.open(path.with_name("." + path.name + ".lock"),
                   os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    with os.fdopen(lock, "r+b") as guard:
        fcntl.flock(guard, fcntl.LOCK_EX)
        try:
            prev, src, old, ages = read_cache(path)
            if prev > stamp:
                return
            if src != source:
                old = EMPTY  # never mix CLI and desktop accounts
        except (OSError, ValueError):
            old, ages = EMPTY, (0, 0)
        merged, times = [], []
        for w, v, t in zip(pair, old, ages):
            if w != (None, None):
                merged.append(w)
                times.append(stamp)
            elif 0 <= stamp-t < CLAUDE_TTL and v[1] and v[1] > stamp:
                merged.append(v)
                times.append(t)
            else:
                merged.append((None, None))
                times.append(0)
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=".quota-", delete=False) as f:
            f.write(f"{stamp:.6f} {source} ".encode() + packet(merged).strip()
                    + f" {times[0]:.6f} {times[1]:.6f}\n".encode())
        os.replace(f.name, path)


class Meter:
    def __init__(self, agy=None, group="", enabled=True):
        self.clients = {}
        self.group = group
        if enabled:
            self.clients = {1: executable("codex"), 2: agy or executable("agy")}
        self.values = {}
        self.pending = {}
        self.due = {}
        self.pool = ThreadPoolExecutor(max_workers=2)

    def load_claude(self, path=CLAUDE_CACHE):
        try:
            stamp, src, pair, times = read_cache(path)
            if not 0 <= time.time()-stamp < CLAUDE_TTL or self.values.get(0, (0, EMPTY))[0] >= stamp:
                return
            self.values[0] = stamp, pair
            self.claude_times = times
            return src, stamp
        except (OSError, ValueError):
            return

    def accept(self, line, stamp=None):
        try:
            pair = decode_packet(line)
        except ValueError:
            return
        stamp = time.time() if stamp is None else stamp
        self.values[0] = stamp, pair
        self.claude_times = (stamp, stamp)
        return True

    def refresh(self, wait=False):
        for index, cmd in self.clients.items():
            if not cmd:
                continue
            if index not in self.pending and time.monotonic() >= self.due.get(index, 0):
                job = (query_codex, cmd) if index == 1 else (query_agy, cmd, self.group)
                self.pending[index] = self.pool.submit(*job)
        for i, job in list(self.pending.items()):
            if not wait and not job.done():
                continue
            try:
                pair = job.result()
                if i == 2:
                    name, pair = pair
                    if name and not self.group:
                        self.group = name
                        print("Antigravity 模型组", re.sub(r"[^\w .()+/-]", "", name)[:60], file=sys.stderr)
                if pair == EMPTY:
                    raise ValueError
                self.values[i] = time.time(), pair
            except (OSError, ValueError, TypeError, KeyError, AttributeError, OverflowError,
                    RecursionError, subprocess.SubprocessError):
                print(("Codex" if i == 1 else "Antigravity") + " 未获取到额度，请检查登录和版本", file=sys.stderr)
            self.due[i] = time.monotonic() + 120
            del self.pending[i]

    def ages(self, now=None):
        """Seconds since each app's last real value (None if never), for diagnostics."""
        now = time.time() if now is None else now
        return [None if i not in self.values else max(0, int(now - self.values[i][0])) for i in range(3)]

    def read(self, now=None):
        now = time.time() if now is None else now
        limits = []
        for i in range(3):
            stamp, pair = self.values.get(i, (0, EMPTY))
            # Claude pushes on responses. Active polls are stale after two missed checks.
            if not 0 <= now-stamp < (CLAUDE_TTL if i == 0 else 300):
                pair = EMPTY
            if i == 0:
                pair = fresh_windows(pair, getattr(self, "claude_times", (stamp, stamp)), now)
            limits.extend(seconds(pair, now, agy=i == 2))
        return limits
