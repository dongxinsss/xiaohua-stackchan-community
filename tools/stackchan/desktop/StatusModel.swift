import Foundation

struct CheckItem: Decodable, Equatable {
    let key: String
    let label: String
    let level: String
    let detail: String
    let hint: String

    var icon: String {
        switch level {
        case "ok": return "✅"
        case "warn": return "⚠️"
        case "fail": return "❌"
        default: return "ℹ️"
        }
    }
}

struct QuotaWindow: Decodable, Equatable {
    let percent: Int?
    let seconds: Int?
}

struct ClaudeQuotaSnapshot: Decodable, Equatable {
    let stamp: Int
    let age: Int
    let source: String
    let expired: Bool
    let fiveHour: QuotaWindow
    let weekly: QuotaWindow

    enum CodingKeys: String, CodingKey {
        case stamp, age, source, expired
        case fiveHour = "five_hour"
        case weekly
    }
}

struct DesktopStatusSnapshot: Decodable, Equatable {
    let stamp: Int
    let age: Int
    let code: String
}

struct WifiStatusSnapshot: Decodable, Equatable {
    let target: String?
    let paired: Bool
    let replyAge: Int?
    let firmware: String?
    let connected: Bool

    enum CodingKeys: String, CodingKey {
        case target, paired, firmware, connected
        case replyAge = "reply_age"
    }
}

struct DoctorReport: Decodable, Equatable {
    let checkedAt: Int
    let level: String
    let forwarderRunning: Bool
    let transport: String?
    let wifiStatus: WifiStatusSnapshot?
    let serialPorts: [String]
    let desktopStatus: DesktopStatusSnapshot?
    let claudeQuota: ClaudeQuotaSnapshot?
    let checks: [CheckItem]

    enum CodingKeys: String, CodingKey {
        case checkedAt = "checked_at"
        case level
        case forwarderRunning = "forwarder_running"
        case transport
        case wifiStatus = "wifi_status"
        case serialPorts = "serial_ports"
        case desktopStatus = "desktop_status"
        case claudeQuota = "claude_quota"
        case checks
    }
}

func parseDoctorReport(_ data: Data) -> DoctorReport? {
    try? JSONDecoder().decode(DoctorReport.self, from: data)
}

func menuBarTitle(for report: DoctorReport?) -> String {
    guard let report = report else { return "✿" }
    let prefix = report.level == "fail" ? "✿ !" : "✿"
    if let q = report.claudeQuota, !q.expired {
        func percent(_ n: Int?) -> String {
            guard let n = n, (0...100).contains(n) else { return "—" }
            return "\(n)%"
        }
        return "\(prefix) 5h\(percent(q.fiveHour.percent)) 周\(percent(q.weekly.percent))"
    }
    return "\(prefix) 5h— 周—"
}

func menuBarSummary(for report: DoctorReport?) -> String {
    guard let report = report else { return "小花 · 正在读取状态…" }
    let fwd = report.forwarderRunning ? "转发中" : "未转发"
    if report.transport == "usb" {
        return "小花 · \(fwd) · USB"
    }
    if report.transport == "wifi" {
        if let ip = report.wifiStatus?.target, !ip.isEmpty {
            return "小花 · \(fwd) · Wi-Fi \(ip)"
        }
        return "小花 · \(fwd) · Wi-Fi 已连接"
    }
    if report.transport == "wifi-wait" {
        if let ip = report.wifiStatus?.target, !ip.isEmpty {
            return "小花 · \(fwd) · Wi-Fi 等待响应 (\(ip))"
        }
        return "小花 · \(fwd) · Wi-Fi 等待响应"
    }
    let usb = report.serialPorts.isEmpty ? "未连接" : "USB ×\(report.serialPorts.count)"
    return "小花 · \(fwd) · \(usb)"
}

func formatDiagnosticText(for report: DoctorReport) -> String {
    var lines = ["小花 · StackChan Mac 健康诊断", ""]
    for c in report.checks {
        lines.append("\(c.icon) \(c.label): \(c.detail)")
        if !c.hint.isEmpty {
            lines.append("   → \(c.hint)")
        }
    }
    let okCount = report.checks.filter { $0.level == "ok" }.count
    let warnCount = report.checks.filter { $0.level == "warn" }.count
    let failCount = report.checks.filter { $0.level == "fail" }.count
    lines.append("")
    lines.append("汇总：\(okCount) 项正常，\(warnCount) 项警告，\(failCount) 项异常")
    return lines.joined(separator: "\n")
}

// A failed read must invalidate both the displayed values and the start/stop decision.
struct MenuSnapshot {
    private(set) var report: DoctorReport?
    private(set) var failed = false

    mutating func apply(_ value: DoctorReport?, now: Int) {
        report = value.flatMap { $0.checkedAt <= now && $0.checkedAt > now - 15 ? $0 : nil }
        failed = report == nil
    }

    var title: String { failed ? "✿ ?" : menuBarTitle(for: report) }
    var summary: String { failed ? "小花 · 状态读取失败，等待重试" : menuBarSummary(for: report) }
    var rows: [CheckItem] {
        guard let r = report else { return [] }
        let keys = ["claude_quota", "claude_collector", "tasks",
                    r.transport == "usb" ? "usb" : "wifi",
                    r.transport == "usb" ? "wifi" : "usb", "forwarder", "launch_agent"]
        return keys.compactMap { key in
            if key == "usb" && (r.transport == "wifi" || r.transport == "wifi-wait") { return nil }
            guard let row = r.checks.first(where: { $0.key == key }) else { return nil }
            if key == "claude_collector", let code = r.desktopStatus?.code,
               let q = r.claudeQuota, !q.expired, q.fiveHour.percent != nil, q.weekly.percent != nil,
               code.hasPrefix("partial-week-") || code.hasPrefix("partial-5h-") {
                let week = code.hasPrefix("partial-week-")
                return CheckItem(key:key, label:row.label, level:"info",
                    detail:week ? "周额度已更新，5 小时沿用上次有效值" : "5 小时已更新，周额度沿用上次有效值",
                    hint:row.detail + " " + row.hint)
            }
            return row
        }
    }
}
