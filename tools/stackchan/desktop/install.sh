#!/bin/bash
# Install or update the Claude desktop usage collector.
#
# macOS ties the Accessibility grant to the helper's code signature. An ad-hoc signature
# changes with every rebuild, which is why the grant used to be lost after each install.
# The helper is therefore rebuilt only when its Swift sources change (or with --rebuild);
# after a rebuild, grant "Xiaohua Claude" again in System Settings > Privacy & Security >
# Accessibility. Retry and history logic lives in sync.py, which can change freely.
set -eu
cd "$(dirname "$0")"
umask 077
app="$HOME/Applications/Xiaohua Claude.app"
share="$HOME/.local/share/stackchan-monitor"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources" "$HOME/.stackchan-monitor" "$HOME/Library/LaunchAgents" "$share"
sources="$(cat main.swift Usage.swift AppIcon.icns 2>/dev/null | shasum -a 256 | cut -d' ' -f1)"
# Kept outside the bundle: a file inside it would break the signature seal.
stamp="$share/desktop-helper.sha256"
if [ "${1:-}" = "--rebuild" ] || [ ! -x "$app/Contents/MacOS/XiaohuaClaude" ] || [ "$(cat "$stamp" 2>/dev/null)" != "$sources" ]; then
    swiftc main.swift Usage.swift -o "$app/Contents/MacOS/XiaohuaClaude"
    if [ -f AppIcon.icns ]; then
        cp AppIcon.icns "$app/Contents/Resources/AppIcon.icns"
    fi
    cat >"$app/Contents/Info.plist" <<'PL'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>local.stackchan.xiaohua.claude</string>
<key>CFBundleName</key><string>Xiaohua Claude</string>
<key>CFBundleExecutable</key><string>XiaohuaClaude</string>
<key>CFBundleIconFile</key><string>AppIcon</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleVersion</key><string>1</string>
<key>LSUIElement</key><true/>
</dict></plist>
PL
    echo "$sources" >"$stamp"
    identity="-"
    if security find-identity -v -p codesigning 2>/dev/null | grep -q '"Xiaohua Local Signer"'; then
        identity="Xiaohua Local Signer"
    fi
    codesign -fs "$identity" "$app"
    if [ "$identity" = "-" ]; then
        echo "已使用临时签名重新编译（未找到已信任的 Xiaohua Local Signer 证书）：请在 系统设置 > 隐私与安全性 > 辅助功能 里重新允许 Xiaohua Claude。"
    else
        echo "已使用固定本地证书 ($identity) 签名重新编译，保留辅助功能授权。"
    fi
else
    echo "采集程序未变化，保留现有签名和辅助功能授权。"
fi
codesign --verify "$app"
touch "$app"
/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$app" || true
mkdir -p "$share/0.2.1"
install -m 600 ../quotas.py "$share/0.2.1/quotas.py"
install -m 600 sync.py "$share/desktop_sync.py"
label=local.stackchan.xiaohua.claude
file="$HOME/Library/LaunchAgents/$label.plist"
python3 - "$file" "$label" "$share/desktop_sync.py" <<'PY'
import sys,plistlib
path,label,script=sys.argv[1:]
with open(path,'wb') as f:
    plistlib.dump(dict(Label=label,ProgramArguments=['/usr/bin/python3','-I','-B',script],
                       RunAtLoad=True,StartInterval=120,LimitLoadToSessionType='Aqua'),f)
PY
plutil -lint "$file"
# Reload so launchd picks up the new program arguments.
launchctl bootout "gui/$UID/$label" 2>/dev/null || true
launchctl bootstrap "gui/$UID" "$file"
