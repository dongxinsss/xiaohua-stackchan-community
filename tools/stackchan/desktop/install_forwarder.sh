#!/bin/bash
set -eu
cd "$(dirname "$0")"
umask 077
stackchan_root="$(cd .. && pwd)"
python_bin="$(command -v python3)"
label="local.stackchan.xiaohua.forwarder"
plist="$HOME/Library/LaunchAgents/$label.plist"
log_dir="$HOME/.stackchan-monitor"
mkdir -p "$HOME/Library/LaunchAgents" "$log_dir"
chmod 700 "$log_dir"

# Stop an existing manual background forwarder if we recorded its PID.
if [[ -f "$log_dir/forwarder.pid" ]]; then
    old_pid="$(cat "$log_dir/forwarder.pid" 2>/dev/null || true)"
    if [[ -n "$old_pid" ]] && ps -p "$old_pid" -o command= 2>/dev/null | grep -q "monitor.py run"; then
        kill "$old_pid" 2>/dev/null || true
        sleep 1
    fi
    rm -f "$log_dir/forwarder.pid"
fi

python3 - "$plist" "$label" "$python_bin" "$stackchan_root" "$log_dir/forwarder.log" "$HOME" <<'PY'
import plistlib, sys
plist_path, label, python_bin, root, log_path, home = sys.argv[1:]
data = {
    "Label": label,
    "ProgramArguments": [python_bin, "-B", f"{root}/monitor.py", "run", "--udp", "auto"],
    "WorkingDirectory": root,
    "EnvironmentVariables": {
        "PATH": f"/opt/homebrew/bin:/usr/local/bin:{home}/.local/bin:/usr/bin:/bin"
    },
    "RunAtLoad": True,
    "KeepAlive": {"SuccessfulExit": False},
    "StandardOutPath": log_path,
    "StandardErrorPath": log_path,
    "LimitLoadToSessionType": "Aqua",
}
with open(plist_path, "wb") as f:
    plistlib.dump(data, f)
PY
chmod 600 "$plist"
plutil -lint "$plist"
launchctl bootout "gui/$UID/$label" >/dev/null 2>&1 || true
launchctl enable "gui/$UID/$label" >/dev/null 2>&1 || true
launchctl bootstrap "gui/$UID" "$plist"
echo "已安装并启动 Wi-Fi 转发自启任务 ($label)"
