#!/bin/zsh
set -eu
cd -- "$(dirname -- "$0")"
export PATH="/opt/homebrew/bin:/usr/local/bin:$HOME/.local/bin:$PATH"
if ! command -v python3 >/dev/null || ! python3 -B -c 'import sys;sys.exit(sys.version_info < (3,9))'; then
    echo "需要 Python 3.9 或更高版本。"
    exit 1
fi
echo "小花 · StackChan  0.2.1"
echo "1   打开离线效果预览（样例）"
echo "2   查询一次当前额度（Claude 近期快照、Codex、反重力）"
echo "3   在终端预览任务和额度（按 Control-C 退出）"
echo "4   通过 USB 转发给小花（请先确认已安装匹配固件）"
echo "5   登录 Claude Code 订阅（仅在需要状态栏自动更新时使用）"
echo "6   打开 Claude Code 终端（按正常方式使用，状态栏收到用量后会更新）"
echo "7   一键健康诊断（检查目录、锁、串口、Claude 采集、Hook）"
echo "8   安装并启动顶部菜单栏图标（Xiaohua Menu.app，无需辅助功能权限）"
read -r 'choice?输入序号，回车默认打开预览 › '
case "$choice" in
    1|"") exec open ./index.html ;;
    2) exec python3 -B monitor.py snapshot </dev/null ;;
    3) exec python3 -B monitor.py run ;;
    4)
        echo "只输入确认属于小花的串口完整路径，例如 /dev/cu.usbmodem1234"
        read -r 'device?串口 › '
        [[ -n "$device" ]] || exit 0
        exec python3 -B monitor.py run --port "$device"
        ;;
    5|6)
        candidates=("$HOME/Library/Application Support/Claude/claude-code"/*/*/claude.app/Contents/MacOS/claude(N.On))
        for cli in "${candidates[@]}"; do
            if /usr/bin/codesign --verify -R='anchor apple generic and identifier "com.anthropic.claude-code" and certificate leaf[subject.OU] = "Q6L2SF6YDW"' "$cli" 2>/dev/null; then
                cd "$HOME"
                if [[ "$choice" == 5 ]]; then exec "$cli" auth login --claudeai; fi
                exec "$cli"
            fi
        done
        echo "未找到签名有效的 Claude 桌面版内置 CLI，可使用独立安装的 Claude Code。"
        exit 1 ;;
    7) exec python3 -B monitor.py doctor ;;
    8) exec bash desktop/install_menubar.sh ;;
    *) echo "已退出" ;;
esac
