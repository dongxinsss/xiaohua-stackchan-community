# 小花 · StackChan 额度与任务面板 0.2.1

适用于本地小花工程的 M5Stack CoreS3 / ESP32-S3 和 320 × 240 屏幕。将整个仓库放在固定位置。

## Mac 要运行什么

- 看效果可以直接打开 [index.html](index.html)，不需要 Python 或机器人。16 张快照由固件的 LVGL 界面、中文字体和表情代码在 Mac 上绘制，灯光和外壳为示意。示例额度不会随时间变化。
- 实时转发需要 Python 3.9+，只用标准库。双击 StackChan.command 可以选择离线预览、单次查额度、终端预览或 USB 转发。按 Control-C 停止。程序不会安装后台服务或改写客户端设置。
- 任务事件由下文的客户端 Hook 提供。额度有独立来源，能单独使用。首次接入需要配置对应客户端。单次查询可运行 `python3 monitor.py snapshot`，它不会连接机器人，也只使用最近 30 分钟内的 Claude 用量快照。
- 旧版 0.1 固件只识别任务帧。配合新版 Mac 程序时请用 `python3 monitor.py run --tasks-only --port /dev/cu.usbmodemEXAMPLE`。新版固件可识别两版消息。

## 额度从哪里来

| 客户端 | 接入方式 | 限制 |
| --- | --- | --- |
| [Claude Code 状态栏](https://code.claude.com/docs/en/statusline) | 将 config claude 生成的 statusLine 配置加入 Claude Code。在前台转发程序启动后，等待支持额度的本地会话更新状态栏。 | 只处理 rate_limits 中的 five_hour 和 seven_day。普通 Claude 聊天不提供此输入。如果已有状态栏，请保留原配置，在自定义脚本里将同一份 JSON 额外送入生成的 statusline 命令并丢弃该命令的标准输出。 |
| [Codex App Server](https://developers.openai.com/codex/app-server/) | 调用已登录的 codex app-server，通过标准输入输出请求 account/rateLimits/read。优先使用 PATH 中的 codex，也支持本机 ChatGPT 应用内附的命令行。 | 仅识别 Codex 自身 300 分钟和 10080 分钟的额度。命令行与桌面客户端应使用同一账号。 |
| [Antigravity CLI](https://antigravity.google/docs/cli/commands/usage/) | 需要支持 agy usage --json 的已登录 CLI，版本 1.5.22 或更高。通过 --agy 指定路径，用 --agy-group 指定完整组名。 | 优先选择 Gemini Models，如不存在则选首个可识别模型组，在终端显示名称。Gemini API Key 登录不支持该查询。仅提供次数且没有百分比的窗口显示横线。已通过 1.5.32 的真实账户验证。满格时重置时间可能随查询滚动，超出窗口不超过一分钟时，屏幕倒计时从窗口上限开始显示。 |

Codex 和 Antigravity 在转发程序运行期间每 120 秒查询一次，客户端可能需要联网。超过 5 分钟未更新就清空相应数据。Claude 由桌面用量工具或状态栏提供，30 分钟未收到新数据视为过期。只想接收推送可以加 --no-poll。切换账号或模型组时请重启转发程序。

额度条表示剩余百分比。每秒根据 Mac 时间重算倒计时，d 表示天。未知额度和未知时间分别显示横线，重置时清除旧值，等待下一次有效数据。0% 只表示明确用尽。机身灯按当前页最低的已知剩余额度显示，超过 50% 为绿，31–50% 为蓝，11–30% 为黄，1–10% 为橙，0% 为红，全未知为灰蓝。手动指定的灯光优先。

## Claude 桌面版和终端

如需使用终端，可在 ~/.claude/settings.json 中添加 statusLine。安装脚本使用 ~/.local/share/stackchan-monitor/0.2.1/ 下的独立副本。启动器选 5 可登录 Claude Code 的订阅账号，选 6 可打开终端会话。请使用与桌面版相同的账号。状态栏需要在支持的会话收到 API 响应之后才可能提供额度。只登录桌面应用无法保证终端也处于登录状态。若已在使用单独安装的 Claude Code，也可照常使用原来的终端。

### macOS 桌面版定时同步

在此目录运行 `bash desktop/install.sh`，然后运行 `open -g "$HOME/Applications/Xiaohua Claude.app" --args --request`。在系统设置的「隐私与安全性 → 辅助功能」允许 Xiaohua Claude。此权限可控制界面，程序只针对 Claude 的用量按钮和浮窗。安装脚本优先使用已有的 Xiaohua Local Signer；没有可用证书时使用临时签名，重新编译后可能需要重新授权。

用户登录后每 120 秒读取一次 Claude 中文桌面版。侧边栏需要显示用量按钮。已打开的浮窗会直接读取并保持原样。Claude 主窗口在前台、未最小化且约 8 秒没有键鼠操作时，工具可短暂展开用量并收起。Claude 留在其他应用后面时也能展开用量并收起，不需要等其他应用停止操作。隐藏、最小化或无法确定目标窗口时只读可见数据。

采集工具把这一次实际读到的值写入 `desktop-observation`，定时脚本只接收本次运行期间的新观测，随后合并写入 `claude-quota`。兼容旧三列缓存，新增两列分别保存 5 小时和每周的采样时间。每项到重置点或满 30 分钟独立失效。状态 `ok` 表示两项均读取成功，`partial-week-*` 和 `partial-5h-*` 表示本次只更新周或 5 小时额度。切换账号后请确认两项均完成新采集。


- 查看最近一次时间戳和状态用 `cat ~/.stackchan-monitor/desktop-status`。ok 为已写入，permission 为未授权，busy 为正在操作，closed 为未运行，no-button 为未找到用量入口。
- 立即采集用 `launchctl kickstart gui/$UID/local.stackchan.xiaohua.claude`，数秒后运行 `python3 -B monitor.py snapshot --no-poll` 检查 Claude 时间戳。此命令不查询其他客户端。
- 停止并禁用用 `launchctl disable gui/$UID/local.stackchan.xiaohua.claude` 和 `launchctl bootout gui/$UID/local.stackchan.xiaohua.claude`。重新启用用 `launchctl enable gui/$UID/local.stackchan.xiaohua.claude` 和 `launchctl bootstrap gui/$UID ~/Library/LaunchAgents/local.stackchan.xiaohua.claude.plist`。
- 离线测试用 `bash desktop/test.sh`，不会写入实际额度或连接设备。

### 单次导入

桌面用量浮窗可以作为单次快照来源。单次导入命令不会自动点击窗口。可通过 monitor.py claude-import 从标准输入导入 JSON。observed_at 为实际采样时间的 Unix 秒数，rate_limits 的两项按上表使用 Claude Code 状态栏格式。每周选所有模型，used_percentage 填已用百分比，resets_at 为 Unix 秒数。状态栏或单次导入仅在 ~/.stackchan-monitor/claude-quota 中记录来源、时间、两项剩余百分比与各自重置时间，权限为 0600。快照过期后显示横线，不会将旧值当作新数据。切换账号后应等待新账号提供额度或超过 30 分钟再使用。若要停用状态栏，可移除自己设置的 statusLine 项。

## 触摸和轮播

待机且无任务时每 8 秒切换一页，依次为 5 小时、每周、Claude、Codex、Antigravity 和小花表情。自动跳过没有数据的页面。小花固件 2.2.7 收到有效数据且处于待机时，单指静止按住 0.65 到 1.25 秒再松开，可跳到下一页有数据的额度。到最后一页再翻或 15 秒不操作即恢复自动模式。新任务、待授权、出错或工具错误会打断手动查额度。原有单击、双击、滑动和移动摸头保留。静止按住 1.8 到 3.5 秒再松开，切换整个看板的显示与隐藏。两段之间的静止按压不操作看板。

沿用原机省电开关。当小花允许休眠时，普通额度心跳和自动轮播不延长亮屏。空闲 60 秒后背光调至 10%，灯环熄灭，暂停扫视。有正在运行或等待授权的任务时保持唤醒，新出现的终止错误只唤醒一次。隐藏看板后任务不唤醒。唤醒后恢复手动灯色或手动关灯状态，自动模式优先显示小花互动，再显示任务和额度。

## 先看模拟效果

```sh
python3 monitor.py demo
```

这条命令只处理三条内置模拟事件，不修改设置，不打开 USB，不启动常驻程序。加上 `--wire` 可查看固件接收的原始帧。

## 机器人端的表现

- 小智正常启动并进入待机以后，有任务才出现三行面板。显示 Claude Code、Codex 和 Antigravity 的阶段、活动会话数量和当前会话耗时。单个会话省略数量。耗时从收到首个事件开始计算，超过一小时改用小时和分钟。
- 多个会话优先显示等待授权的会话，其余取最近有活动的会话。蓝色表示工作，橙色提示待授权，红色表示错误。普通停止显示“已结束”，无法由此确定任务是否成功。工具报错后会话可以继续。没有可靠的总工作量时不显示百分比。
- 小智对话、配网、升级、图片预览、低电量提醒优先。小智回到待机且交互提示消失后，面板才会重新出现。表情和自动灯色随阶段变化。原有语音唤醒、单击对话、双击、滑动、移动摸头和舵机逻辑保留。任务事件不会主动触发语音、执行授权或驱动舵机。
- 收到心跳时，在小智待机状态静止按住屏幕 1.8 到 3.5 秒再松开可隐藏或恢复面板。手指移动可能触发原来的摸头动作。隐藏开关仅在当前开机周期生效。
- 已结束、中断、出错的会话保留 20 秒，所有会话空闲时转入额度轮播或表情。活动会话 30 分钟没有新事件时按下方任务核验规则处理。5 秒没有有效数据帧，机器人自动收起面板。Mac 端每秒发送一次，串口掉线后每 3 秒尝试重新打开同一路径。

## 在 Mac 接入本地会话

先运行 `python3 monitor.py run` 在终端预览。按 Control-C 退出。转发进程只在前台运行，不会安装登录项。没启动转发程序时 Hook 丢弃事件，没有历史回放。

用以下命令分别生成配置片段。它们只打印到终端。配置引用本机 Python 和 monitor.py 的绝对路径，移动目录后需重新生成。

```sh
python3 monitor.py config claude
python3 monitor.py config codex
python3 monitor.py config antigravity
```

| 客户端 | 默认用户级文件 | 如何合并 |
| --- | --- | --- |
| [Claude Code](https://code.claude.com/docs/en/hooks) | `~/.claude/settings.json` | 将生成的 hooks 各事件数组追加到已有同名数组。适用本地 Code 会话，普通 Claude 聊天未覆盖。 |
| [Codex](https://developers.openai.com/codex/hooks/) | `~/.codex/hooks.json` | 同上。仅审核本工具生成的命令。在设置的 Hooks 或 CLI 的 /hooks 中按客户端提示信任新命令。 |
| [Antigravity](https://antigravity.google/docs/hooks/) | `~/.gemini/config/hooks.json` | 合并顶层的 stackchan-monitor 分组。部分版本无法区分子会话。 |

保留现有配置和其他 Hook。每一项只添加一次。不同版本的事件支持有差异，客户端不识别的事件可以略过。重开本地会话后观察预览。要停用，退出前台程序并撤销自己添加的命令或分组。云端会话无法直接访问这个 Mac 的本地管道。

## USB 联调

先核对实机型号、现有分区表、当前启动槽、PSRAM 配置及现有固件备份。编译得到的 `xiaozhi.bin` 仅包含应用程序，适配本工程 16 MB Flash、Quad PSRAM、双 3 MiB 应用分区及配套资源。它不是整片镜像，不能写入地址 0。请勿在未知分区布局或原厂固件上直接覆盖。编译所用 ESP-IDF 为 5.5.2。未在实机验证。

装有本版固件后，使用可传输数据的 USB-C 线。停止占用同一串口的串口监视器。将下方的示例路径替换为实际确认属于机器人的端口。

```sh
python3 monitor.py run --port /dev/cu.usbmodemEXAMPLE
```

仅指定端口会被打开，不会扫描其他设备。USB 为单向状态下发。显示“串口已打开”只代表 Mac 成功打开端口，是否收包应以屏幕为准。任务数据传输无需联网，小智本身仍沿用原有联网启动流程。

## 数据范围

Hook 在本地解析客户端提供的 JSON，超过 4 MiB 的事件会被跳过。通过当前用户私有的 `~/.stackchan-monitor/events` 命名管道传递应用编号、会话标识的摘要、状态码和新回合标志，以及 Claude 状态栏的两个剩余百分比和重置时间。状态暂存在内存中，最多 256 个会话。不会读取历史对话文件、保存原始事件、记录串口调试文本或把任务发给外部服务。USB 帧只含三组状态、数量、耗时和六组额度与倒计时。图标由本机安装的 Claude、Codex、Antigravity 应用资源缩放转换，仅作为识别标志。现有小智语音与联网行为不变。

## 从源码验证

以下命令在 工程根目录运行，使用本机的 C++17 编译器和虚拟串口。测试不会打开真实设备或改写客户端设置。

```sh
mkdir -p build
clang++ -std=c++17 -Wall -Wextra -Werror -I main/boards/m5stack-core-s3 tools/stackchan/test_receiver.cc -o build/test_receiver
python3 -B -m unittest discover -s tools/stackchan -v
python3 tools/stackchan/monitor.py demo --wire | build/test_receiver
```

旧版帧为 ASCII 的 `SC1:`、依次对应三应用的三个 8 字节字段、星号、四位大写十六进制 CRC-16/CCITT-FALSE 和 LF。每个字段为状态字符、两位活动数、五位秒数。CRC 覆盖星号前 28 字节。无效帧不会刷新心跳，也不会改变状态。接收端只解释固定的状态码。

新版 SC2 帧在三组任务之后按应用顺序追加 5 小时和每周字段，共六组。每组 3 位剩余百分比和 6 位剩余秒数，未知值使用同宽的横线。CRC 覆盖星号前 82 字节，全帧含换行共 88 字节。新版固件收到 SC1 时会清空额度。

如需重新生成离线预览，使用本地的 CMake、Ninja、Clang 和项目依赖，在工程根目录运行 bash tools/stackchan/preview/render.sh。生成的页面位于 build/stackchan-preview/index.html。

## 2.2.13 起的变化

**运行状态**：`python3 monitor.py status` 显示转发程序是否在运行，以及每一行的任务状态、USB 和 Wi-Fi 链路、对端看板协议版本（不代表实际固件版本）、三家额度的新旧程度，还有 Claude 桌面采集近 1 小时的成功次数。转发程序每 5 秒写一次 `~/.stackchan-monitor/forwarder-status.json`。这个文件只记录状态和时间，不含任何内容。

**任务核验**：Hook 事件里带有发生时间和客户端进程号。
- 完成、取消、错误行显示 20 秒。各会话的最近时间戳保留 4 小时，最多保存 256 条。旧时间戳的通知不能重新激活已结束任务，重启后仍可去重。事件时间以本机 Hook 接收时为准，无法判断客户端在调用 Hook 之前的延迟。
- Codex 客户端运行时，转发器每两秒以只读方式核对本机 ~/.codex/thread_history_1.sqlite 的回合状态、时间及最近操作类型，用于补足桌面 Hook 未上报或漏掉结束的回合。不查询正文、工具参数、回答或模型内部内容；只在内存中按会话摘要合并。若数据库不存在或结构不兼容，回退到 Hook。
- 各客户端仍共用一行显示各自会话的聚合状态。真实待授权优先，同一客户端有其他活动会话时不会用已结束行覆盖它。
- 客户端进程退出后，对应任务约 15 秒内标记为"已中断"。
- 所有任务（含待授权）超过 30 分钟无新证据后不再压住其他活动会话。没有其他活动时短暂提示未知 20 秒，随后让出看板轮播，不发送假完成或取消事件。后续新事件仍可恢复显示。
- 旧固件不认识"未知"，对它仍按原规则，30 分钟后清除。
- 会话状态保存在 `~/.stackchan-monitor/tasks.json`，转发程序重启后会继续沿用。

**Wi-Fi**：
- `run --udp auto` 会根据小花的回应自动找到它，记在 `~/.stackchan-monitor/robot-ip`。小花 15 秒没有回应时，改用广播重新查找。
- 小花在 Wi-Fi 断开、IP 变化或网络出错后会自动重建接收，间隔 2 到 30 秒逐步拉长。
- USB 和 Wi-Fi 同时有数据时以 USB 为准，USB 停止 3 秒后才改用 Wi-Fi。

**配对（可选，需要固件 2.2.13）**：用 USB 连接小花，并停止使用 `--port` 的转发程序，然后运行 `python3 monitor.py pair --port /dev/cu.usbmodem…`。
- 配对后，小花只接受这台 Mac 签名的 Wi-Fi 数据（HMAC-SHA256，计数器只增不减），可以防止局域网里其他设备干扰看板。
- 密钥保存在 `~/.stackchan-monitor/udp-key`（权限 0600）和小花的 NVS 里。
- 取消配对用 `pair --port … --clear`。
- 没有配对时，行为和 2.2.12 一样。

**升级顺序**：先刷固件，再更新 Mac 程序，最后按需配对。新版 Mac 程序对 2.2.12 自动降级：不发"未知"状态，未配对时也不签名，所以 Mac 先升级也能正常工作。已配对的 Mac 要是 30 秒收不到回应，会同时补发未签名的数据，这样小花刷回旧固件后也能继续收到。

**Claude 桌面采集**：
- `desktop/install.sh` 只在 Swift 源码有变化时才重新编译采集程序，所以平时更新不会丢掉辅助功能授权。签名身份变化后可能需要重新授权。
- Claude 在其他应用后面时，采集器通过辅助功能直接展开用量按钮，读取两项额度后收起。不会主动激活 Claude、模拟鼠标或切换桌面。已有浮窗只读。隐藏、最小化、多窗口无法确定主窗口或按钮不可见时不主动展开。后台操作结果记录在 `~/.stackchan-monitor/desktop-background`，只记录时间、前台是否保持、浮窗是否识别和收起。
- LaunchAgent 每 120 秒运行一次 `desktop_sync.py`：
  - 结果是 busy、no-window、no-button 时，最多再试 3 次；
  - 已经按过按钮却读不出面板（no-panel）时不再重按，连续 3 次失败后 6 分钟内只读取侧栏或已打开的浮窗。用户正在操作时，先保存侧栏额度，12 秒后再尝试一次；
  - 每次运行记一行到 `~/.stackchan-monitor/desktop-history`，最多保留 720 行。
- 采集失败时不会改写快照，也不会延长有效期。
- 较旧的快照（例如晚到的单次导入）不会覆盖较新的快照。

**测试**：`bash tools/stackchan/run_tests.sh` 运行全部 C++、Python 和 Swift 测试。

## 久坐和喝水提醒（固件 2.2.15 起）

由转发程序根据这台 Mac 的键盘和鼠标空闲时间来判断。读取空闲时间用的是 `ioreg`，不需要任何系统权限，也不读取你输入的内容。

- **久坐**：连续使用电脑 50 分钟、中间没有离开超过 5 分钟，就提醒你起来活动；之后如果还是一直没离开，每 30 分钟再提醒一次。离开 5 分钟以上就重新计时。
- **喝水**：使用电脑的时间累计满 45 分钟就提醒一次（只算有操作的时间）。离开 30 分钟以上，累计时间清零。
- **调整间隔**：`run --sit-minutes 40 --water-minutes 40`，设成 0 表示关闭这项提醒。
- **小花的表现**：横幅显示"坐很久啦，起来活动一下吧"（绿色）或"该喝口水啦"（蓝色），灯环闪 2 次，点一下头，再响一声提示音。夜间静音时段不响。正在对话时，提醒会等对话结束、回到待机后再显示；超过 15 分钟还没显示的提醒自动作废。
- **协议**：提醒指令是一行 `SN1:<S|W><4 位序号>*<CRC>`，同时从 USB 和 Wi-Fi 重复发送 1 分钟。小花按序号去重，同一条提醒只显示一次。旧固件收到这行会直接忽略。

## 网页管理（固件 2.2.17 起）

在同一个 Wi-Fi 下，用手机或电脑浏览器打开 `http://<小花的 IP>:8080`（例如 `http://192.168.1.42:8080`）。

- **能改的设置**：
  - 唤醒：语音唤醒开关、"面前有人"和"没看到人"两档门槛、"有人"保持多久。
  - 提醒：各类提醒的开关、额度提醒的比例、静音时段。
  - 转头、声音和屏幕：待机张望的开关和间隔、有人靠近时亮屏、音量、屏幕亮度。
  - 省电：待机时 Wi-Fi 省电的开关、省电时段。在省电时段里，Wi-Fi 一定省电，小花不张望，有人靠近也不亮屏。
  - 改完点"保存"立刻生效，不用重启，设置保存在小花上，刷固件也不会丢。
- **唤醒记录**：每次听到"你好小花"都会画一个点，标出把握是多少、是放行了还是被拦下。拖动门槛时，按新门槛会被唤醒的点会变成粉色，方便调门槛。
- **PIN**：查看不需要 PIN；修改设置、重启和恢复默认，都要输入 6 位 PIN。点"在小花屏幕上显示 PIN"，PIN 会在小花屏幕上显示 20 秒。连续输错 5 次，会锁定 1 分钟。
- **为什么用 8080 端口**：80 端口留给配网页面。小花进入配网模式时，网页管理会自动关闭。
- **注意**：网页走的是 HTTP，不是 HTTPS，同一网络里有人抓包是能看到 PIN 的，只适合在家里或信得过的网络里用。
- **刷固件不在网页上做**：在线升级可能覆盖另一个启动槽，请事先做好备份。

修改页面：编辑 `tools/stackchan/web/index.html`，然后运行 `python3 tools/stackchan/web/build_page.py` 重新打包。本地预览用 `python3 tools/stackchan/web/mock_server.py`（假数据，PIN 是 123456）。`test_web_page.py` 会检查打包结果和设置列表有没有和源文件对上。

## 表情（2.2.19 起）

- 画脸的代码在 `main/boards/m5stack-core-s3/cute_face.h`，照着 `tools/stackchan/face/face_demo_cute.html` 实现：21 种表情、在听、说话、被摸头，以及任务面板的几种心情。
- 说话时嘴巴跟着喇叭实际播放的音量开合，不再随机抖动。
- 不刷机就能预览固件画出来的样子：
  ```bash
  clang++ -std=c++17 -I main/boards/m5stack-core-s3 tools/stackchan/face/render_firmware_face.cc -o /tmp/rf && /tmp/rf > tools/stackchan/face/firmware_faces.html
  ```
- 小花每 60 秒在串口日志里打印一行 `Face: draw avg=…us max=…us`，是画一帧脸花的时间；每帧的间隔是 50 ms。
