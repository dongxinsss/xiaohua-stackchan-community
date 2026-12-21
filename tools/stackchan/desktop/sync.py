"""Run the Claude desktop usage collector with bounded retries and keep a short history.

Started by the LaunchAgent every 120 s. The signed helper app does the Accessibility work
(macOS grants the permission to that app, so it is always launched through LaunchServices
with `open`, never exec'd from here). This wrapper only decides whether to try again and
records what happened. It never reads cookies, tokens or chats, merges only fresh observations
without changing timestamps: a failed run leaves the last real snapshot to expire.
"""
import os
from pathlib import Path
import subprocess
import sys
# The launch agent uses python -I. Load only the installed local adapter.
if __name__ == '__main__':
    here = Path(__file__).resolve().parent
    sys.path.insert(0, str(here.parent if here.name == 'desktop' else here / '0.2.1'))
import quotas
import time

DIR = Path.home() / ".stackchan-monitor"
APP = Path.home() / "Applications" / "Xiaohua Claude.app"
HISTORY_LINES = 720           # About one day at one line per two-minute run.
# Only statuses where the helper pressed nothing are retried: a retry after "no-panel" or
# "press-failed" would press the Usage button again in the user's window.
RETRY = {"busy": 20, "no-window": 20, "no-button": 20}
# Statuses that mean the helper pressed the button but could not read the panel. After
# BACKOFF_AFTER of them in a row, try only every BACKOFF_SECONDS until a run succeeds.
PRESSED_FAILURES = {"no-panel", "press-failed"} | {
    f"partial-{field}-{reason}" for field in ("5h", "week")
    for reason in ("no-panel", "press-failed", "format")}
BACKOFF_AFTER = 3
BACKOFF_SECONDS = 360
DEADLINE = 95                 # Seconds; stays inside the 120-second launch interval.
MAX_ATTEMPTS = 4


def status_after(start):
    """The helper's status line if it was written by this attempt, else 'no-status'."""
    try:
        stamp, status = (DIR / "desktop-status").read_text().split(None, 1)
        if int(stamp) >= int(start):
            return status.strip()[:40] or "no-status"
    except (OSError, ValueError):
        pass
    return "no-status"


def record(line):
    path = DIR / "desktop-history"
    try:
        lines = path.read_text().splitlines()[-(HISTORY_LINES - 1):] if path.exists() else []
    except OSError:
        lines = []
    lines.append(line)
    tmp = path.with_name(".desktop-history")
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, "w") as f:
        f.write("\n".join(lines) + "\n")
    os.replace(tmp, path)


def run_once(launch=None, clock=time.time, sleep=time.sleep, passive=False):
    flags = ["--args", "--read-only"] if passive else []
    launch = launch or (lambda: subprocess.run(["/usr/bin/open", "-gjW", str(APP), *flags],
                                               timeout=40, check=False,
                                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    began = clock()
    tried = []
    for attempt in range(1, MAX_ATTEMPTS + 1):
        start = clock()
        try:
            launch()
            status = status_after(start)
        except (OSError, subprocess.SubprocessError):
            status = "launch-failed"
        tried.append(status)
        if passive:
            break
        # A valid sidebar sample must survive a later failed retry. Commit
        # immediately, and only try again if no press was attempted.
        if status in ("partial-week-busy", "partial-5h-busy") and attempt == 1:
            if commit_sample(status, start, clock()) == status:
                sleep(12)
                continue
        wait = RETRY.get(status)
        if wait is None or clock() - began + wait > DEADLINE:
            break
        sleep(wait)
    return tried


def backing_off(now):
    """True while the last runs that actually tried all failed after pressing."""
    try:
        rows = [l.split() for l in (DIR / "desktop-history").read_text().splitlines()]
    except OSError:
        return False
    tried = [r for r in rows if len(r) >= 2 and r[1] != "backoff" and (r[-1] != "passive" or r[1] == "ok")][-BACKOFF_AFTER:]
    if len(tried) < BACKOFF_AFTER or not all(r[1] in PRESSED_FAILURES for r in tried):
        return False
    return now - int(tried[-1][0]) < BACKOFF_SECONDS


def commit_sample(status, began, now):
    if status != "ok" and not status.startswith("partial-"):
        return status
    try:
        ts, raw = (DIR / "desktop-observation").read_bytes().split()
        stamp = float(ts)
        if not began <= stamp <= now:
            return "stale-observation"
        pair = quotas.decode_packet(raw)
        if status == "ok" and any(None in w for w in pair):
            return "incomplete"
        quotas.save_claude(pair, "desktop", DIR / "claude-quota", stamp)
        return status
    except (ValueError, OSError):
        return "write-error"


def main():
    os.umask(0o077)
    DIR.mkdir(mode=0o700, exist_ok=True)
    now = int(time.time())
    passive = backing_off(now)
    began = time.time()
    tried = run_once(passive=passive)
    status = commit_sample(tried[-1], began, time.time())
    if status != tried[-1]:
        (DIR / "desktop-status").write_text(f"{int(time.time())} {status}\n")
    tried[-1] = status
    detail = "passive" if passive else ",".join(tried)
    record(f"{int(time.time())} {tried[-1]} {detail}")
    print(tried[-1])
    return 0


if __name__ == "__main__":
    sys.exit(main())
