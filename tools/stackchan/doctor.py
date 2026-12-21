"""Read-only health diagnostics for StackChan Mac tools. Python 3.9+, stdlib only."""
import fcntl
import glob
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import time

import quotas

LABEL = "local.stackchan.xiaohua.claude"
DEFAULT_DIR = Path.home() / ".stackchan-monitor"
DEFAULT_APP = Path.home() / "Applications" / "Xiaohua Claude.app"
DEFAULT_MENU_APP = Path.home() / "Applications" / "Xiaohua Menu.app"
DEFAULT_PLIST = Path.home() / "Library" / "LaunchAgents" / f"{LABEL}.plist"

STATUS_INFO = {
    "ok": ("ok", "正常", ""),
    "ok-btn": ("ok", "正常（按钮实时值）", ""),
    "permission": (
        "fail",
        "未授辅助功能权限",
        "系统设置 → 隐私与安全性 → 辅助功能，重新勾选 Xiaohua Claude",
    ),
    "closed": ("warn", "Claude 桌面版未运行", "打开 Claude 桌面版并保持侧边栏显示「用量」"),
    "busy": ("info", "用户正在操作，本次跳过", "闲置几秒后会自动重试"),
    "inactive": ("info", "窗口切换中或无法确定主窗口", "保留一个可用的 Claude 主窗口"),
    "hidden": ("info", "窗口已隐藏或最小化", "可将 Claude 放在其他应用后面，无需保持前台"),
    "cooldown": ("info", "暂缓展开浮窗", "仍会采集可见的额度"),
    "no-window": ("warn", "未找到 Claude 窗口", "确认 Claude 桌面版主窗口未最小化到隐藏状态"),
    "no-button": ("warn", "未找到「用量」按钮", "展开 Claude 侧边栏，确认中文界面显示「用量」"),
    "no-panel": ("warn", "用量浮窗未展开", "确认侧边栏「用量」按钮可正常点击"),
    "press-failed": ("warn", "点击「用量」失败", "检查辅助功能权限及 Claude 是否卡顿"),
    "write-error": ("fail", "写入额度快照失败", "检查 ~/.stackchan-monitor 目录权限是否为 0700"),
}


def format_age(seconds):
    seconds = max(0, int(seconds))
    if seconds < 60:
        return f"{seconds}秒前"
    if seconds < 3600:
        return f"{seconds // 60}分{seconds % 60:02d}秒前"
    return f"{seconds // 3600}小时{(seconds % 3600) // 60:02d}分前"


def format_countdown(seconds):
    if seconds is None:
        return "--"
    seconds = max(0, int(seconds))
    if seconds >= 86400:
        return f"{seconds // 86400}d{(seconds % 86400) // 3600}h"
    if seconds >= 3600:
        return f"{seconds // 3600}h{(seconds % 3600) // 60:02d}m"
    return f"{seconds // 60}m"


def item(key, label, level, detail, hint=""):
    return {"key": key, "label": label, "level": level, "detail": detail, "hint": hint}


def check_dir_and_fifo(base_dir):
    results = []
    if not base_dir.exists():
        return [
            item(
                "monitor_dir",
                "监控目录",
                "warn",
                f"{base_dir} 不存在",
                "运行一次 monitor.py run 或 desktop/install.sh 后会自动创建",
            )
        ]
    try:
        info = base_dir.lstat()
        mode = info.st_mode & 0o777
        if info.st_uid != os.getuid() or mode & 0o077:
            results.append(
                item(
                    "monitor_dir",
                    "监控目录",
                    "fail",
                    f"权限过宽 ({oct(mode)})",
                    f"执行 chmod 700 {base_dir}",
                )
            )
        else:
            results.append(item("monitor_dir", "监控目录", "ok", f"正常 ({oct(mode)})"))
    except OSError as err:
        results.append(item("monitor_dir", "监控目录", "fail", f"无法读取 ({err.__class__.__name__})"))
        return results

    fifo = base_dir / "events"
    if not fifo.exists():
        results.append(item("fifo", "事件管道", "warn", "未创建", "启动 monitor.py run 后自动创建"))
    else:
        try:
            import stat

            fi = fifo.lstat()
            fmode = fi.st_mode & 0o777
            if not stat.S_ISFIFO(fi.st_mode) or fi.st_uid != os.getuid() or fmode & 0o077:
                results.append(
                    item("fifo", "事件管道", "fail", f"异常 ({oct(fmode)})", f"删除 {fifo} 后重启转发")
                )
            else:
                results.append(item("fifo", "事件管道", "ok", "FIFO 正常 (0600)"))
        except OSError as err:
            results.append(item("fifo", "事件管道", "fail", f"无法检查 ({err.__class__.__name__})"))
    return results


def check_forwarder_lock(base_dir):
    lock_path = base_dir / "lock"
    if not lock_path.exists():
        return item("forwarder", "转发进程", "warn", "未运行", "运行 monitor.py run --port /dev/cu.usbmodem…")
    fd = None
    try:
        fd = os.open(lock_path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            fcntl.flock(fd, fcntl.LOCK_UN)
            return item("forwarder", "转发进程", "warn", "未运行（锁空闲）", "需要时启动 monitor.py run")
        except BlockingIOError:
            return item("forwarder", "转发进程", "ok", "运行中")
    except OSError as err:
        return item("forwarder", "转发进程", "warn", f"无法检测 ({err.__class__.__name__})")
    finally:
        if fd is not None:
            os.close(fd)


def parse_forwarder_status(path, now=None):
    now = time.time() if now is None else now
    if not path.exists():
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError, RecursionError):
        return None
    if not isinstance(data, dict):
        return None
    stamp = data.get("time")
    if not isinstance(stamp, (int, float)) or isinstance(stamp, bool):
        return None
    if not math.isfinite(stamp):
        return None
    age = max(0, int(now - stamp))
    fresh = 0 <= (now - stamp) < 15
    usb = data.get("usb") if isinstance(data.get("usb"), dict) else {}
    wifi = data.get("wifi") if isinstance(data.get("wifi"), dict) else {}
    reply_age = wifi.get("reply_age")
    if type(reply_age) in (int, float) and math.isfinite(reply_age) and reply_age >= 0:
        reply_age = int(reply_age + max(0, now - stamp))
    else:
        reply_age = None
    reply_ok = reply_age is not None and reply_age < 15
    return {
        "rows": data.get("rows"),
        "time": int(stamp),
        "age": age,
        "fresh": fresh,
        "usb": {
            "port": usb.get("port") if isinstance(usb.get("port"), str) else None,
            "open": bool(usb.get("open")),
            "firmware": usb.get("firmware") if isinstance(usb.get("firmware"), str) else None,
        },
        "wifi": {
            "target": wifi.get("target") if isinstance(wifi.get("target"), str) else None,
            "paired": bool(wifi.get("paired")),
            "reply_age": reply_age,
            "firmware": wifi.get("firmware") if isinstance(wifi.get("firmware"), str) else None,
            "connected": bool(fresh and wifi.get("target") and reply_ok),
        },
    }


def check_tasks(snapshot):
    from monitor import LABELS
    rows = snapshot.get("rows") if snapshot and snapshot["fresh"] else None
    if not isinstance(rows, list) or len(rows) != 3:
        return item("tasks", "任务", "info", "暂无新数据")
    parts = []
    for name, row in zip(("Claude", "Codex", "Antigravity"), rows):
        if (not isinstance(row, list) or len(row) != 3 or not isinstance(row[0], str)
                or row[0] not in LABELS or any(type(n) is not int or n < 0 for n in row[1:])):
            return item("tasks", "任务", "warn", "状态格式异常")
        code, count, _ = row
        parts.append(f"{name} {LABELS[code]}" + (f" ×{count}" if count > 1 else ""))
    return item("tasks", "任务", "info", " · ".join(parts))


def check_wifi_status(fw_status):
    if not fw_status or not fw_status["fresh"]:
        return None
    w = fw_status["wifi"]
    target = w["target"]
    if not target:
        return None
    fw = f"，协议 {w['firmware']}" if w["firmware"] else ""
    pair = "" if w["paired"] else " · 未配对"
    if w["connected"]:
        reply = f"，响应 {w['reply_age']}秒前" if w["reply_age"] is not None else ""
        return item("wifi", "Wi-Fi 传输", "ok", f"已连接 {target}{fw}{reply}{pair}")
    return item(
        "wifi",
        "Wi-Fi 传输",
        "warn",
        f"发送中，等待小花响应 ({target}{fw})",
        "确认小花与 Mac 在同一 Wi-Fi 且未休眠断网",
    )


def check_serial_ports(pattern="/dev/cu.usbmodem*", wifi_connected=False):
    ports = sorted(glob.glob(pattern))
    if not ports:
        if wifi_connected:
            return item("usb", "USB 串口", "info", "未连接（当前走 Wi-Fi 传输）"), []
        return item("usb", "USB 串口", "warn", "未发现 /dev/cu.usbmodem*", "确认数据线已插好且支持数据传输"), []
    return item("usb", "USB 串口", "ok", f"发现 {len(ports)} 个: " + ", ".join(ports)), ports


def parse_desktop_status(path, now=None):
    now = time.time() if now is None else now
    if not path.exists():
        return None
    try:
        raw = path.read_text(encoding="utf-8", errors="replace").strip()
    except OSError:
        return {"error": "unreadable"}
    parts = raw.split(None, 1)
    if len(parts) != 2 or not parts[0].isdigit():
        return {"error": "invalid"}
    stamp = int(parts[0])
    code = parts[1].strip()
    return {"stamp": stamp, "age": max(0, int(now - stamp)), "code": code}


def check_desktop_status(base_dir, now=None):
    now = time.time() if now is None else now
    parsed = parse_desktop_status(base_dir / "desktop-status", now=now)
    if parsed is None:
        return item(
            "claude_collector",
            "Claude 桌面采集",
            "warn",
            "暂无状态记录",
            "运行 bash tools/stackchan/desktop/install.sh 安装定时采集",
        ), None
    if "error" in parsed:
        return item("claude_collector", "Claude 桌面采集", "fail", "状态文件格式异常"), None
    code = parsed["code"]
    age_text = format_age(parsed["age"])
    if code.startswith("partial-") or code == "ok-btn":
        field = "周" if code.startswith("partial-week-") else ("5 小时" if code.startswith("partial-5h-") else "单项")
        level, desc, hint = "warn", f"本次仅采到{field}额度", "打开 Claude 用量浮窗可补采两项"
        reason = code.split("-", 2)[-1]
        if reason in ("hidden", "inactive", "cooldown", "no-panel", "busy", "press-failed"):
            _, cause, hint = STATUS_INFO[reason]
            desc += " · " + cause
    elif code.startswith("format-"):
        level, desc, hint = "fail", f"浮窗格式未识别 ({code})", "Claude 桌面版 UI 可能改版，需更新 Usage.swift"
    else:
        level, desc, hint = STATUS_INFO.get(code, ("warn", f"状态: {code}", ""))
    if code == "ok":
        try:
            audit = (base_dir / "desktop-background").read_text().split()
        except (OSError, UnicodeError):
            audit = []
        if (len(audit) == 4 and audit[0] in (str(parsed["stamp"]), str(parsed["stamp"]-1))
                and audit[1:] == ["stable=true", "panel=true", "closed=true"]):
            desc = "后台已读取两项额度"
    if level == "ok" and parsed["age"] > 600:
        level = "warn"
        hint = "超过 10 分钟未刷新，检查 LaunchAgent 是否运行"
    return item("claude_collector", "Claude 桌面采集", level, f"{desc}（{age_text}）", hint), parsed


def parse_claude_quota(path, now=None):
    now = time.time() if now is None else now
    if not path.exists():
        return None
    try:
        stamp, src, pair, times = quotas.read_cache(path)
    except (OSError, ValueError):
        return {"error": "invalid"}
    age = now - stamp
    expired = not (0 <= age < quotas.CLAUDE_TTL)
    windows = quotas.seconds(quotas.fresh_windows(pair, times, now), now)
    return {
        "stamp": int(stamp),
        "age": max(0, int(age)),
        "source": src,
        "expired": expired,
        "five_hour": {"age": int(now-times[0]) if times[0] else None, "percent": windows[0][0], "seconds": windows[0][1]},
        "weekly": {"age": int(now-times[1]) if times[1] else None, "percent": windows[1][0], "seconds": windows[1][1]},
    }


def check_claude_quota(base_dir, now=None):
    now = time.time() if now is None else now
    data = parse_claude_quota(base_dir / "claude-quota", now=now)
    if data is None:
        return item("claude_quota", "Claude 额度快照", "warn", "暂无快照", "先同步 Claude 桌面版或配置 statusLine"), None
    if "error" in data:
        return item("claude_quota", "Claude 额度快照", "fail", "快照文件格式异常"), None
    h5, wk = data["five_hour"], data["weekly"]
    h5_s = f"{h5['percent']}%" if h5["percent"] is not None else "--"
    wk_s = f"{wk['percent']}%" if wk["percent"] is not None else "--"
    if data["expired"]:
        return (
            item(
                "claude_quota",
                "Claude 额度快照",
                "warn",
                f"已过期（{format_age(data['age'])}，来源 {data['source']}）",
                "超过 30 分钟未更新，看板会自动显示横线",
            ),
            data,
        )
    def show(title, window, percentage):
        seen = format_age(window["age"]) if window["age"] is not None else "未采到"
        return f"{title} 剩 {percentage} ({format_countdown(window['seconds'])}，{seen})"
    detail = show("5h", h5, h5_s) + " · " + show("周", wk, wk_s)
    complete = all(w["percent"] is not None and w["seconds"] is not None for w in (h5, wk))
    return item("claude_quota", "Claude 额度快照", "ok" if complete else "warn", detail), data


def inspect_codesign(app_path):
    if not app_path.exists():
        return None
    try:
        proc = subprocess.run(
            ["/usr/bin/codesign", "-dv", "--verbose=2", str(app_path)],
            capture_output=True,
            text=True,
            timeout=5,
        )
        output = (proc.stderr or "") + "\n" + (proc.stdout or "")
        if "Signature=adhoc" in output:
            return "adhoc"
        if proc.returncode == 0 and "Authority=" in output:
            return "signed"
        return "unknown"
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def check_launch_agent(plist_path=DEFAULT_PLIST, app_path=DEFAULT_APP, run_launchctl=True):
    results = []
    if not app_path.exists():
        results.append(
            item("collector_app", "采集应用", "warn", f"未安装 ({app_path.name})", "运行 bash tools/stackchan/desktop/install.sh")
        )
    else:
        sig = inspect_codesign(app_path)
        if sig == "adhoc":
            results.append(
                item(
                    "collector_app",
                    "采集应用",
                    "warn",
                    "已安装（ad-hoc 临时签名）",
                    "每次重编译可能失去辅助功能权限，建议仅在需要时重编译或改用固定本地证书",
                )
            )
        else:
            results.append(item("collector_app", "采集应用", "ok", "已安装"))

    if not plist_path.exists():
        results.append(item("launch_agent", "定时采集任务", "warn", "LaunchAgent 未安装"))
        return results

    if not run_launchctl:
        results.append(item("launch_agent", "定时采集任务", "info", "plist 已存在（跳过 launchctl 查询）"))
        return results

    try:
        proc = subprocess.run(
            ["launchctl", "print", f"gui/{os.getuid()}/{LABEL}"],
            capture_output=True,
            text=True,
            timeout=5,
        )
        if proc.returncode == 0:
            results.append(item("launch_agent", "定时采集任务", "ok", "LaunchAgent 已加载（每 120 秒）"))
        else:
            results.append(
                item(
                    "launch_agent",
                    "定时采集任务",
                    "warn",
                    "plist 存在但未加载",
                    f"执行 launchctl bootstrap gui/{os.getuid()} {plist_path}",
                )
            )
    except (OSError, subprocess.SubprocessError):
        results.append(item("launch_agent", "定时采集任务", "info", "无法调用 launchctl"))
    return results


def _contains_monitor_ref(obj):
    if isinstance(obj, str):
        return "monitor.py" in obj or "stackchan-monitor" in obj
    if isinstance(obj, list):
        return any(_contains_monitor_ref(v) for v in obj)
    if isinstance(obj, dict):
        return any(_contains_monitor_ref(k) or _contains_monitor_ref(v) for k, v in obj.items())
    return False


def check_hook_config(app_name, path, require_key=None):
    """Read-only check: reports only presence/validity, never prints config content or secrets."""
    if not path.exists():
        return item(f"hook_{app_name}", f"{app_name} Hook", "info", "未配置（文件不存在）")
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError, RecursionError):
        return item(f"hook_{app_name}", f"{app_name} Hook", "fail", "JSON 解析失败", f"检查 {path}")
    if not isinstance(data, dict):
        return item(f"hook_{app_name}", f"{app_name} Hook", "fail", "格式不是 JSON 对象")
    has_ref = _contains_monitor_ref(data.get(require_key)) if require_key else _contains_monitor_ref(data)
    if has_ref:
        detail = "已接入"
        if app_name == "claude" and _contains_monitor_ref(data.get("statusLine")):
            detail += "（含 statusLine）"
        return item(f"hook_{app_name}", f"{app_name} Hook", "ok", detail)
    return item(f"hook_{app_name}", f"{app_name} Hook", "warn", "文件存在但未包含 monitor.py")


def check_clis():
    results = []
    for key, label in (("codex", "Codex CLI"), ("agy", "Antigravity CLI")):
        path = quotas.executable(key)
        if path:
            results.append(item(f"cli_{key}", label, "ok", "已找到"))
        else:
            results.append(item(f"cli_{key}", label, "info", "未在默认路径找到"))
    return results


def collect_report(
    base_dir=None,
    app_path=None,
    plist_path=None,
    home_dir=None,
    serial_pattern="/dev/cu.usbmodem*",
    run_launchctl=True,
    now=None,
):
    now = time.time() if now is None else now
    home_dir = Path.home() if home_dir is None else Path(home_dir)
    base_dir = home_dir / ".stackchan-monitor" if base_dir is None else Path(base_dir)
    app_path = home_dir / "Applications" / "Xiaohua Claude.app" if app_path is None else Path(app_path)
    plist_path = (
        home_dir / "Library" / "LaunchAgents" / f"{LABEL}.plist" if plist_path is None else Path(plist_path)
    )

    checks = []
    checks.extend(check_dir_and_fifo(base_dir))
    fw_status = parse_forwarder_status(base_dir / "forwarder-status.json", now=now)
    forwarder = check_forwarder_lock(base_dir)
    if forwarder["level"] != "ok" and fw_status and fw_status["fresh"]:
        forwarder = item("forwarder", "转发进程", "ok", "运行中")
    checks.append(forwarder)
    checks.append(check_tasks(fw_status))
    usb_open = bool(fw_status and fw_status["fresh"] and fw_status["usb"]["open"])
    wifi_connected = bool(fw_status and fw_status["wifi"]["connected"])
    wifi_item = check_wifi_status(fw_status)
    usb_item, ports = check_serial_ports(serial_pattern, wifi_connected=wifi_connected)
    if not usb_open and wifi_item is not None:
        checks.append(wifi_item)
        checks.append(usb_item)
    else:
        checks.append(usb_item)
        if wifi_item is not None:
            checks.append(wifi_item)
    if usb_open:
        transport = "usb"
    elif wifi_connected:
        transport = "wifi"
    elif wifi_item is not None:
        transport = "wifi-wait"
    else:
        transport = "none"
    status_item, desktop_status = check_desktop_status(base_dir, now=now)
    checks.append(status_item)
    quota_item, claude_quota = check_claude_quota(base_dir, now=now)
    checks.append(quota_item)
    checks.extend(check_launch_agent(plist_path=plist_path, app_path=app_path, run_launchctl=run_launchctl))
    checks.extend(
        [
            check_hook_config("claude", home_dir / ".claude" / "settings.json"),
            check_hook_config("codex", home_dir / ".codex" / "hooks.json"),
            check_hook_config("antigravity", home_dir / ".gemini" / "config" / "hooks.json", "stackchan-monitor"),
        ]
    )
    checks.extend(check_clis())

    summary_level = "ok"
    if any(c["level"] == "fail" for c in checks):
        summary_level = "fail"
    elif any(c["level"] == "warn" for c in checks):
        summary_level = "warn"

    return {
        "checked_at": int(now),
        "level": summary_level,
        "forwarder_running": forwarder["level"] == "ok",
        "transport": transport,
        "wifi_status": fw_status["wifi"] if fw_status else None,
        "serial_ports": ports,
        "desktop_status": desktop_status,
        "claude_quota": claude_quota,
        "checks": checks,
    }


ICONS = {"ok": "✅", "warn": "⚠️", "fail": "❌", "info": "ℹ️"}


def format_report(report):
    lines = ["小花 · StackChan Mac 健康诊断", ""]
    for c in report["checks"]:
        lines.append(f"{ICONS.get(c['level'], '·')} {c['label']}: {c['detail']}")
        if c.get("hint"):
            lines.append(f"   → {c['hint']}")
    counts = {lv: sum(1 for c in report["checks"] if c["level"] == lv) for lv in ("ok", "warn", "fail")}
    lines.append("")
    lines.append(f"汇总：{counts['ok']} 项正常，{counts['warn']} 项警告，{counts['fail']} 项异常")
    return "\n".join(lines)


def main(argv=None):
    import argparse

    parser = argparse.ArgumentParser(description="StackChan Mac 只读健康诊断")
    parser.add_argument("--json", action="store_true", help="输出 JSON 格式（供菜单栏使用）")
    parser.add_argument("--no-launchctl", action="store_true", help="跳过 launchctl 查询")
    args = parser.parse_args(argv)
    report = collect_report(run_launchctl=not args.no_launchctl)
    if args.json:
        print(json.dumps(report, ensure_ascii=False))
    else:
        print(format_report(report))
    return 1 if report["level"] == "fail" else 0


if __name__ == "__main__":
    sys.exit(main())
