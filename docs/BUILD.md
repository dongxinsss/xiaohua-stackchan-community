# 从源码构建小花

## 先确认硬件

此版本面向 M5Stack CoreS3 和配套 StackChan 硬件。示例配置选用 ESP32-S3、16 MB Flash、Quad PSRAM、GC0308 及 [16 MB 分区表](../partitions/v1/16m_stackchan.csv)。其他 Core 系列、不同 PSRAM 接线和其他分区布局请先完成适配。

刷写前离线保存整片 Flash、分区表和配置，验证备份可读并确认当前启动槽。备份可能含 Wi-Fi、设备身份和连接凭据，勿上传。仅预览看板无需刷机。

## 固件

使用 ESP-IDF 5.5.2，先按 Espressif 的安装方式激活对应环境。以下命令在全新工作副本的根目录运行。已有构建的开发者请另建副本，避免重置现有配置。

```sh
idf.py --version
idf.py set-target esp32s3
idf.py menuconfig
idf.py build
```

在菜单中搜索 `OTA_URL`，将 `https://example.invalid/xiaozhi/ota/` 换成自己信任的兼容服务。只在本机生成的 `sdkconfig` 中保存。不要把地址和口令写回受版本控制的默认配置。首次构建需要获取依赖，版本见 [dependencies.lock](../dependencies.lock)。

核对构建输出中的板型、Flash、PSRAM 和分区表。应用文件为 `build/xiaozhi.bin`，每个应用槽限制为 3 MiB。**不能把单独的应用文件写到地址 0。** 首次安装还涉及 bootloader、分区表、语音模型和资源。使用 ESP-IDF 生成的本机烧录参数，并先确认这些分区是否允许覆盖。已有设备请按其当前分区布局规划升级，别覆盖仍需保留的回退槽。

## Mac 端

进入 `tools/stackchan`。先执行 `python3 monitor.py demo` 检查看板样例，然后运行 `python3 monitor.py doctor` 查看缺少的依赖。检查脚本后按需选择以下功能。

| 命令 | 作用 |
|---|---|
| `python3 monitor.py run --udp auto` | 当前终端运行 Wi-Fi 转发。按 Control-C 结束 |
| `bash desktop/install_menubar.sh` | 编译并打开 Xiaohua Menu。加 `--autostart` 可登录启动 |
| `bash desktop/install.sh` | 安装 Claude 桌面采集工具及每两分钟运行一次的用户级定时任务 |
| `bash desktop/install_forwarder.sh` | 安装登录后运行的 Wi-Fi 转发服务。请先停止手动转发实例 |

请将仓库放在固定位置。连接器、客户端 Hook、配对与停用方法见 [Mac 使用手册](../tools/stackchan/README.md)。菜单栏不需要辅助功能权限，只有 Claude 桌面采集器需要。

## 常见问题

- 只看到周额度时，确认 Claude 中文桌面版侧边栏显示用量按钮。尝试展开用量浮窗再同步。两项各自计时，30 分钟未更新或达到重置点后过期。
- 有额度却看不到任务时，检查对应客户端 Hook 是否已合并、是否获得客户端信任、转发器是否正在运行。
- USB 有串口但屏幕没有变化时，检查数据线、串口占用和固件协议。串口打开成功不代表设备已经显示数据。
- 改完网页看不到变化时，先重新运行页面打包脚本，再对照构建目录里的版本和嵌入文件。
