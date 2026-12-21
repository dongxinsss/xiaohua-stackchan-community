import Foundation

@main
struct TestStatusModel {
    static func main() {
        let sampleJSON = """
        {
          "checked_at": 1797752000,
          "level": "warn",
          "forwarder_running": true,
          "serial_ports": ["/dev/cu.usbmodem101"],
          "desktop_status": {"stamp": 1797751980, "age": 20, "code": "ok"},
          "claude_quota": {
            "stamp": 1797751980,
            "age": 20,
            "source": "desktop",
            "expired": false,
            "five_hour": {"percent": 82, "seconds": 7200},
            "weekly": {"percent": 44, "seconds": 86400}
          },
          "checks": [
            {"key": "claude_collector", "label": "Claude 桌面采集", "level": "ok", "detail": "正常（20秒前）", "hint": ""},
            {"key": "usb", "label": "USB 串口", "level": "warn", "detail": "未发现", "hint": "插上数据线"}
          ]
        }
        """

        guard let report = parseDoctorReport(Data(sampleJSON.utf8)) else {
            fputs("FAIL: parseDoctorReport returned nil\n", stderr)
            exit(1)
        }
        precondition(menuBarTitle(for: report) == "✿ 5h82% 周44%", "unexpected title: \(menuBarTitle(for: report))")
        precondition(menuBarSummary(for: report) == "小花 · 转发中 · USB ×1")
        let diag = formatDiagnosticText(for: report)
        precondition(diag.contains("1 项正常，1 项警告，0 项异常"))
        precondition(diag.contains("→ 插上数据线"))

        let failJSON = sampleJSON.replacingOccurrences(of: "\"level\": \"warn\"", with: "\"level\": \"fail\"")
        guard let failReport = parseDoctorReport(Data(failJSON.utf8)) else {
            fputs("FAIL: failReport decode failed\n", stderr)
            exit(1)
        }
        precondition(menuBarTitle(for: failReport) == "✿ ! 5h82% 周44%")
        precondition(menuBarTitle(for: nil) == "✿")

        let wifiJSON = """
        {
          "checked_at": 1797813569,
          "level": "ok",
          "forwarder_running": true,
          "transport": "wifi",
          "wifi_status": {"target": "192.168.1.42", "paired": false, "reply_age": 0, "firmware": "2.2.15", "connected": true},
          "serial_ports": [],
          "desktop_status": {"stamp": 1797813569, "age": 0, "code": "ok-btn"},
          "claude_quota": {
            "stamp": 1797813569,
            "age": 0,
            "source": "desktop",
            "expired": false,
            "five_hour": {"percent": null, "seconds": null},
            "weekly": {"percent": 34, "seconds": 181252}
          },
          "checks": [
            {"key": "wifi", "label": "Wi-Fi 传输", "level": "ok", "detail": "已连接 192.168.1.42", "hint": ""}
          ]
        }
        """
        guard let wifiReport = parseDoctorReport(Data(wifiJSON.utf8)) else {
            fputs("FAIL: wifiReport decode failed\n", stderr)
            exit(1)
        }
        precondition(menuBarTitle(for: wifiReport) == "✿ 5h— 周34%", "unexpected wifi title: \(menuBarTitle(for: wifiReport))")
        precondition(menuBarSummary(for: wifiReport) == "小花 · 转发中 · Wi-Fi 192.168.1.42")
        var state = MenuSnapshot()
        state.apply(wifiReport, now: wifiReport.checkedAt + 1)
        precondition(state.title == "✿ 5h— 周34%" && state.rows.first?.key == "wifi")
        state.apply(parseDoctorReport(Data("broken".utf8)), now: wifiReport.checkedAt + 2)
        precondition(state.title == "✿ ?" && state.rows.isEmpty && state.report == nil)
        state.apply(report, now: report.checkedAt + 15)
        precondition(state.failed)
        state.apply(report, now: report.checkedAt - 1)
        precondition(state.failed)
        state.apply(report, now: report.checkedAt)
        precondition(!state.failed && state.title == "✿ 5h82% 周44%" && state.rows.count == 2)
        let partial = sampleJSON.replacingOccurrences(of: "\"code\": \"ok\"", with: "\"code\": \"partial-week-busy\"")
        state.apply(parseDoctorReport(Data(partial.utf8)), now: report.checkedAt)
        precondition(state.rows.first?.detail.contains("沿用上次有效值") == true)
        let expired = sampleJSON.replacingOccurrences(of: "\"expired\": false", with: "\"expired\": true")
        precondition(menuBarTitle(for: parseDoctorReport(Data(expired.utf8))) == "✿ 5h— 周—")
        let zero = sampleJSON.replacingOccurrences(of: "\"percent\": 82", with: "\"percent\": 0")
        precondition(menuBarTitle(for: parseDoctorReport(Data(zero.utf8))) == "✿ 5h0% 周44%")
        print("PASS StatusModel")
    }
}
