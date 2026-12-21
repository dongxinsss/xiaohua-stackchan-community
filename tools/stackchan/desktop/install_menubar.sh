#!/bin/bash
set -eu
cd "$(dirname "$0")"
stackchan_root="$(cd .. && pwd)"
app="$HOME/Applications/Xiaohua Menu.app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources" "$HOME/Library/LaunchAgents"
swiftc menubar.swift StatusModel.swift -o "$app/Contents/MacOS/XiaohuaMenu"
if [[ -f AppIcon.icns ]]; then
    cp AppIcon.icns "$app/Contents/Resources/AppIcon.icns"
fi
python3 - "$app/Contents/Info.plist" "$stackchan_root" <<'PY'
import plistlib, sys
plist_path, root = sys.argv[1:]
with open(plist_path, "wb") as f:
    plistlib.dump({
        "CFBundleIdentifier": "local.stackchan.xiaohua.menu",
        "CFBundleName": "Xiaohua Menu",
        "CFBundleExecutable": "XiaohuaMenu",
        "CFBundleIconFile": "AppIcon",
        "CFBundlePackageType": "APPL",
        "CFBundleVersion": "1",
        "LSUIElement": True,
        "StackChanRoot": root,
    }, f)
PY
identity="-"
if security find-identity -v -p codesigning 2>/dev/null | grep -q '"Xiaohua Local Signer"'; then
    identity="Xiaohua Local Signer"
fi
codesign -fs "$identity" "$app"
codesign --verify "$app"
if [[ "${1:-}" == "--autostart" ]]; then
    label=local.stackchan.xiaohua.menu
    file="$HOME/Library/LaunchAgents/$label.plist"
    python3 - "$file" "$label" "$app" <<'PY'
import plistlib, sys
path, label, app = sys.argv[1:]
with open(path, "wb") as f:
    plistlib.dump(dict(
        Label=label,
        ProgramArguments=["/usr/bin/open", "-a", app],
        RunAtLoad=True,
        LimitLoadToSessionType="Aqua",
    ), f)
PY
    plutil -lint "$file"
    launchctl bootout "gui/$UID/$label" >/dev/null 2>&1 || true
    launchctl bootstrap "gui/$UID" "$file"
fi
pkill -x XiaohuaMenu >/dev/null 2>&1 || true
open -a "$app"
echo "已安装并启动 Xiaohua Menu.app（顶部菜单栏会出现 ✿ 图标，无需辅助功能权限）"
