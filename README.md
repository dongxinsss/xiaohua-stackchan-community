![小花 StackChan，带粉色发卡的桌面机器人](docs/images/xiaohua.png)

# 小花 · StackChan

小花是一台基于 M5Stack CoreS3 的桌面机器人。它能和你说话、跟着声音做口型，也能在你写代码时显示 Claude、Codex 和 Antigravity 的任务状态。哪个客户端在等授权、哪项额度快用完，看一眼桌面就知道。

**[先看演示](#先看演示) · [固件构建](docs/BUILD.md) · [Mac 接入](tools/stackchan/README.md) · [隐私边界](docs/PRIVACY.md) · [版本记录](CHANGELOG.md)**

| 等待授权 | 5 小时剩余 | 每周剩余 |
|:--:|:--:|:--:|
| ![任务与等待授权](docs/images/approval.png) | ![5 小时额度与重置倒计时](docs/images/five.png) | ![每周额度与重置倒计时](docs/images/week.png) |

封面为外壳示意图，表情来自固件绘制代码。看板使用早期界面的模拟数据，实际界面随版本变化。百分比表示剩余额度，横线表示没有有效数据。

## 先看演示

下载仓库 ZIP 并解压，直接在浏览器打开下面两个文件。无需账号、机器人或辅助功能权限。

- [任务和额度演示](tools/stackchan/index.html) 可切换工作、待授权、额度不足等状态。
- [小花表情图鉴](tools/stackchan/face/firmware_faces.html) 展示 21 种表情，以及说话、倾听等状态。

在仓库根目录运行以下命令，可通过模拟事件检查终端显示，再打开 Web 管理页的本地演示。

```sh
python3 tools/stackchan/monitor.py demo
python3 tools/stackchan/web/mock_server.py
```

浏览器访问 [本地演示页面](http://127.0.0.1:8765/)。演示 PIN 为 `123456`，与真实设备无关。按 Control-C 退出。

## 拿到机器人之后

1. **先核对硬件。** 目标为配套 StackChan 底座的 CoreS3，ESP32-S3、320 × 240 屏、16 MB Flash、Quad PSRAM。先看[构建与备份说明](docs/BUILD.md)。示例 OTA 地址不可用，须配置自己的可信小智服务。
2. **连接 Mac。** 已有匹配固件时，将 Mac 和小花接入同一可信局域网。进入 `tools/stackchan`，运行 `python3 monitor.py run --udp auto`。也可用 USB-C 数据线和指定串口。仅启动转发不会自动安装客户端 Hook。
3. **逐个接入客户端。** 参照[接入说明](tools/stackchan/README.md)生成并合并任务 Hook，保留已有配置。额度可单独接入。Claude 桌面采集是可选项，需授予指定辅助程序 macOS 辅助功能权限。
4. **按习惯调整小花。** 在浏览器访问 `http://设备局域网IP:8080/`。设置语音唤醒、提醒、静音时段、音量、亮度、转头和省电时段。修改时使用小花屏幕显示的临时 PIN。请勿将管理端口暴露到公网。

<details>
<summary>查看 Web 管理页的唤醒设置示例</summary>

![小花管理页，模拟唤醒记录与两档灵敏度](docs/images/settings.png)

</details>

## 三个客户端分别提供什么

| 客户端 | 额度来源 | 使用条件 |
|---|---|---|
| Claude | 中文桌面版用量浮窗或 Claude Code 状态栏 | 后台采集依赖界面可访问。隐藏、最小化或布局变化时可能只读到一项 |
| Codex | 已登录的 Codex App Server | 需要支持用量查询的客户端与账号 |
| Antigravity | 已登录的 `agy usage --json` | 以实际模型组和返回的重置周期为准 |

桌面版可用性取决于客户端版本和账号。普通聊天不一定产生任务事件。任务页显示阶段、并发数和耗时，没有估算完成百分比。任务状态、额度与小智语音可以分别使用。

## 开发与贡献

Mac 工具使用 Python 3.9+ 标准库，菜单栏和桌面采集器使用 Swift。安装 Xcode 命令行工具后，在仓库根目录运行 `bash tools/stackchan/run_tests.sh`。修改网页后，用 `python3 tools/stackchan/web/build_page.py` 同步固件内嵌页面。

欢迎提交复现步骤、修复和新表情。提交前请阅读[贡献指南](CONTRIBUTING.md)。请勿在 Issue 中粘贴凭据、完整设备日志、聊天截图或网络配置。

基于 [mo-hantang/Stackchan-HtSz](https://github.com/mo-hantang/Stackchan-HtSz) 与 [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)。保留上游 [MIT 许可证](LICENSE)。第三方组件、字体、产品名称及标志归各自权利人所有。本项目由社区维护。
