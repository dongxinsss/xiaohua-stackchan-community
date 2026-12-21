import AppKit
import Foundation

final class AppDelegate: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private var statusItem: NSStatusItem!
    private let menu = NSMenu()
    private var timer: Timer?
    private var snapshot = MenuSnapshot()
    private var pendingRefresh = false
    private var tracking = false
    private var nextRead = Date.distantFuture
    private var syncStarted: Date?
    private var historyBeforeSync: Date?
    private var syncMessage = "立即同步 Claude 额度"
    private let header = NSMenuItem()
    private let statusRows = (0..<7).map { _ in NSMenuItem() }
    private let fwItem = NSMenuItem()
    private let syncItem = NSMenuItem()
    private var historyDate: Date? {
        let path = NSHomeDirectory() + "/.stackchan-monitor/desktop-history"
        return (try? FileManager.default.attributesOfItem(atPath: path))?[.modificationDate] as? Date
    }
    private var isRefreshing = false
    private let queue = DispatchQueue(label: "local.stackchan.xiaohua.menu.refresh", qos: .utility)

    private var stackchanRoot: String {
        if let configured = Bundle.main.object(forInfoDictionaryKey: "StackChanRoot") as? String,
           !configured.isEmpty {
            return configured
        }
        return URL(fileURLWithPath: CommandLine.arguments[0])
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .path
    }

    private var pythonPath: String {
        for candidate in ["/opt/homebrew/bin/python3", "/usr/local/bin/python3", "/usr/bin/python3"] {
            if FileManager.default.isExecutableFile(atPath: candidate) {
                return candidate
            }
        }
        return "/usr/bin/python3"
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        if let iconURL = Bundle.main.url(forResource: "AppIcon", withExtension: "icns"),
           let icon = NSImage(contentsOf: iconURL) {
            NSApp.applicationIconImage = icon
        }
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        statusItem.button?.title = "✿"
        statusItem.button?.toolTip = "小花 · StackChan"
        menu.delegate = self
        statusItem.menu = menu
        rebuildMenu()
        refresh()
        let clock = Timer(timeInterval: 1, repeats: true) { [weak self] _ in self?.tick() }
        timer = clock
        RunLoop.main.add(clock, forMode: .common)
        NSWorkspace.shared.notificationCenter.addObserver(self, selector: #selector(woke),
            name: NSWorkspace.didWakeNotification, object: nil)
    }

    @objc private func woke() {
        if let report = snapshot.report {
            snapshot.apply(report, now: Int(Date().timeIntervalSince1970))
            render()
        }
        refresh()
    }

    private func tick() {
        let now = Date()
        if let started = syncStarted {
            // sync.py replaces history only after committing the cache, including retries.
            if let date = historyDate, date != historyBeforeSync {
                finishSync("立即同步 Claude 额度")
            } else if now.timeIntervalSince(started) >= 140 {
                finishSync("同步超时 · 点击重试")
            }
        }
        if now >= nextRead { refresh() }
    }

    func menuDidClose(_ menu: NSMenu) { tracking = false }

    func applicationWillTerminate(_ notification: Notification) {
        timer?.invalidate()
    }

    func menuWillOpen(_ menu: NSMenu) {
        tracking = true
        refresh()
    }

    @objc private func refresh() {
        nextRead = Date().addingTimeInterval(tracking ? 5 : 15)
        guard !isRefreshing else { pendingRefresh = true; return }
        isRefreshing = true
        let root = stackchanRoot
        let python = pythonPath
        queue.async { [weak self] in
            let report = Self.fetchReport(python: python, root: root)
            RunLoop.main.perform(inModes: [.common]) { [weak self] in
                guard let self = self else { return }
                self.isRefreshing = false
                self.accept(report)
                if self.pendingRefresh {
                    self.pendingRefresh = false
                    self.refresh()
                }
            }
        }
    }

    private static func fetchReport(python: String, root: String) -> DoctorReport? {
        let script = URL(fileURLWithPath: root).appendingPathComponent("monitor.py").path
        guard FileManager.default.fileExists(atPath: script) else { return nil }
        let proc = Process()
        let pipe = Pipe()
        proc.executableURL = URL(fileURLWithPath: python)
        proc.arguments = ["-B", script, "doctor", "--json"]
        proc.standardOutput = pipe
        proc.standardError = FileHandle.nullDevice
        var env = ProcessInfo.processInfo.environment
        env["PATH"] = "/opt/homebrew/bin:/usr/local/bin:\(NSHomeDirectory())/.local/bin:/usr/bin:/bin"
        proc.environment = env
        do {
            try proc.run()
            let timeout = DispatchWorkItem {
                if proc.isRunning { proc.terminate() }
            }
            DispatchQueue.global().asyncAfter(deadline: .now() + 8, execute: timeout)
            defer { timeout.cancel() }
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            proc.waitUntilExit()
            return parseDoctorReport(data)
        } catch {
            return nil
        }
    }

    private func accept(_ value: DoctorReport?) {
        snapshot.apply(value, now: Int(Date().timeIntervalSince1970))
        render()
    }

    private func render() {
        statusItem.button?.title = snapshot.title
        statusItem.button?.toolTip = snapshot.summary
        header.title = snapshot.summary
        let rows = snapshot.rows
        for (i, row) in statusRows.enumerated() {
            row.isHidden = i >= rows.count
            guard !row.isHidden else { row.title = ""; row.toolTip = nil; continue }
            let check = rows[i]
            row.title = "\(check.icon) \(check.label)：\(check.detail)"
            row.toolTip = check.hint.isEmpty ? nil : check.hint
        }
        let running = snapshot.report?.forwarderRunning == true
        fwItem.title = snapshot.report == nil ? "转发状态未知" : (running ? "停止 Wi-Fi 转发" : "启动 Wi-Fi 转发")
        fwItem.isEnabled = snapshot.report != nil
        fwItem.action = running ? #selector(stopForwarder) : #selector(startForwarder)
        syncItem.title = syncMessage
        syncItem.isEnabled = syncStarted == nil
    }

    private func rebuildMenu() {
        // Keep item identities stable while AppKit tracks the highlighted command.
        menu.autoenablesItems = false
        header.isEnabled = false
        menu.addItem(header)
        menu.addItem(.separator())
        for row in statusRows {
            row.isEnabled = false
            menu.addItem(row)
        }
        menu.addItem(.separator())
        fwItem.keyEquivalent = "f"
        fwItem.target = self
        menu.addItem(fwItem)
        syncItem.action = #selector(syncClaudeNow)
        syncItem.keyEquivalent = "s"
        syncItem.target = self
        menu.addItem(syncItem)
        render()

        let diagItem = NSMenuItem(title: "查看完整健康诊断…", action: #selector(showDiagnostics), keyEquivalent: "d")
        diagItem.target = self
        menu.addItem(diagItem)

        let refreshItem = NSMenuItem(title: "刷新状态", action: #selector(refresh), keyEquivalent: "r")
        refreshItem.target = self
        menu.addItem(refreshItem)

        menu.addItem(.separator())

        let launcherItem = NSMenuItem(title: "打开 StackChan 启动器", action: #selector(openLauncher), keyEquivalent: "")
        launcherItem.target = self
        menu.addItem(launcherItem)

        let dirItem = NSMenuItem(title: "打开监控目录 (~/.stackchan-monitor)", action: #selector(openMonitorDir), keyEquivalent: "")
        dirItem.target = self
        menu.addItem(dirItem)

        let accessItem = NSMenuItem(title: "打开系统「辅助功能」设置", action: #selector(openAccessibility), keyEquivalent: "")
        accessItem.target = self
        menu.addItem(accessItem)

        menu.addItem(.separator())

        let quitItem = NSMenuItem(title: "退出小花菜单栏", action: #selector(quitApp), keyEquivalent: "q")
        quitItem.target = self
        menu.addItem(quitItem)
    }

    private var forwarderLabel: String { "local.stackchan.xiaohua.forwarder" }
    private var forwarderPlist: String {
        FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent("Library/LaunchAgents/\(forwarderLabel).plist").path
    }

    @objc private func startForwarder() {
        let uid = getuid()
        let plist = forwarderPlist
        let label = forwarderLabel
        let root = stackchanRoot
        let python = pythonPath
        queue.async { [weak self] in
            if FileManager.default.fileExists(atPath: plist) {
                Self.runProcess("/bin/launchctl", ["enable", "gui/\(uid)/\(label)"])
                Self.runProcess("/bin/launchctl", ["bootstrap", "gui/\(uid)", plist])
                Self.runProcess("/bin/launchctl", ["kickstart", "gui/\(uid)/\(label)"])
            } else {
                let proc = Process()
                proc.executableURL = URL(fileURLWithPath: python)
                proc.arguments = ["-B", "\(root)/monitor.py", "run", "--udp", "auto"]
                proc.currentDirectoryURL = URL(fileURLWithPath: root)
                proc.standardOutput = FileHandle.nullDevice
                proc.standardError = FileHandle.nullDevice
                var env = ProcessInfo.processInfo.environment
                env["PATH"] = "/opt/homebrew/bin:/usr/local/bin:\(NSHomeDirectory())/.local/bin:/usr/bin:/bin"
                proc.environment = env
                try? proc.run()
            }
            DispatchQueue.main.asyncAfter(deadline: .now() + 2.5) {
                self?.refresh()
            }
        }
    }

    @objc private func stopForwarder() {
        let uid = getuid()
        let label = forwarderLabel
        let pidFile = FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent(".stackchan-monitor/forwarder.pid")
        let fwStatusFile = FileManager.default.homeDirectoryForCurrentUser
            .appendingPathComponent(".stackchan-monitor/forwarder-status.json")
        queue.async { [weak self] in
            Self.runProcess("/bin/launchctl", ["bootout", "gui/\(uid)/\(label)"])
            if let raw = try? String(contentsOf: pidFile, encoding: .utf8),
               let pid = Int32(raw.trimmingCharacters(in: .whitespacesAndNewlines)), pid > 1 {
                if Self.isMonitorProcess(pid) {
                    kill(pid, SIGTERM)
                }
                try? FileManager.default.removeItem(at: pidFile)
            } else if let data = try? Data(contentsOf: fwStatusFile),
                      let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                      let pid = obj["pid"] as? Int32, pid > 1,
                      Self.isMonitorProcess(pid) {
                kill(pid, SIGTERM)
            }
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
                self?.refresh()
            }
        }
    }

    private static func isMonitorProcess(_ pid: Int32) -> Bool {
        let proc = Process()
        let pipe = Pipe()
        proc.executableURL = URL(fileURLWithPath: "/bin/ps")
        proc.arguments = ["-p", "\(pid)", "-o", "command="]
        proc.standardOutput = pipe
        proc.standardError = FileHandle.nullDevice
        do {
            try proc.run()
            let data = pipe.fileHandleForReading.readDataToEndOfFile()
            proc.waitUntilExit()
            let out = String(data: data, encoding: .utf8) ?? ""
            return out.contains("monitor.py run")
        } catch {
            return false
        }
    }

    private static func runProcess(_ executable: String, _ args: [String]) {
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: executable)
        proc.arguments = args
        proc.standardOutput = FileHandle.nullDevice
        proc.standardError = FileHandle.nullDevice
        try? proc.run()
        proc.waitUntilExit()
    }

    private func finishSync(_ message: String) {
        syncStarted = nil
        syncMessage = message
        render()
        refresh()
    }

    @objc private func syncClaudeNow() {
        guard syncStarted == nil else { return }
        historyBeforeSync = historyDate
        syncStarted = Date()
        syncMessage = "正在同步 Claude 额度…"
        render()
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/bin/launchctl")
        proc.arguments = ["kickstart", "gui/\(getuid())/local.stackchan.xiaohua.claude"]
        proc.standardOutput = FileHandle.nullDevice
        proc.standardError = FileHandle.nullDevice
        proc.terminationHandler = { [weak self] task in
            guard task.terminationStatus != 0 else { return }
            RunLoop.main.perform(inModes: [.common]) { [weak self] in
                self?.finishSync("启动同步失败 · 点击重试")
            }
        }
        do { try proc.run() } catch { finishSync("启动同步失败 · 点击重试") }
    }

    @objc private func showDiagnostics() {
        let root = stackchanRoot
        let python = pythonPath
        queue.async { [weak self] in
            let report = Self.fetchReport(python: python, root: root)
            RunLoop.main.perform(inModes: [.common]) { [weak self] in
                guard let self = self else { return }
                self.accept(report)
                let report = self.snapshot.report
                NSApp.activate(ignoringOtherApps: true)
                let alert = NSAlert()
                alert.messageText = "小花 · 健康诊断"
                if let icon = NSApp.applicationIconImage {
                    alert.icon = icon
                }
                if let report = report {
                    alert.informativeText = formatDiagnosticText(for: report)
                    alert.alertStyle = report.level == "fail" ? .critical : .informational
                } else {
                    alert.informativeText = "无法运行 monitor.py doctor，请确认目录存在：\n\(root)/monitor.py"
                    alert.alertStyle = .warning
                }
                alert.addButton(withTitle: "好的")
                alert.addButton(withTitle: "打开监控目录")
                let response = alert.runModal()
                if response == .alertSecondButtonReturn {
                    self.openMonitorDir()
                }
            }
        }
    }

    @objc private func openLauncher() {
        let cmd = URL(fileURLWithPath: stackchanRoot).appendingPathComponent("StackChan.command")
        NSWorkspace.shared.open(cmd)
    }

    @objc private func openMonitorDir() {
        let dir = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent(".stackchan-monitor")
        if !FileManager.default.fileExists(atPath: dir.path) {
            try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        }
        NSWorkspace.shared.open(dir)
    }

    @objc private func openAccessibility() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility") {
            NSWorkspace.shared.open(url)
        }
    }

    @objc private func quitApp() {
        NSApp.terminate(nil)
    }
}

@main
struct XiaohuaMenuMain {
    static func main() {
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        let delegate = AppDelegate()
        app.delegate = delegate
        app.run()
    }
}
