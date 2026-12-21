import Foundation

struct Usage {
    let used: Int
    let reset: Int?
    var packet: String {
        let pct = String(format:"%03d", 100 - used)
        let ts = reset.map { String(format:"%010lld", Int64($0)) } ?? "----------"
        return pct + ts
    }
}

func resetTime(_ text:String, weekly:Bool, now:Date, calendar:Calendar = .current) -> Int? {
    let pattern = #"^(?:周|星期)?([一二三四五六日天])?\s*([01]?\d|2[0-3])[:：]([0-5]\d)\s*重置$"#
    let s = text.trimmingCharacters(in:.whitespacesAndNewlines) as NSString
    guard let m = try? NSRegularExpression(pattern:pattern).firstMatch(in:s as String,range:NSRange(location:0,length:s.length)),
          let h = Int(s.substring(with:m.range(at:2))), let minute = Int(s.substring(with:m.range(at:3))) else { return nil }
    var comps = DateComponents(hour:h,minute:minute,second:0)
    if m.range(at:1).location != NSNotFound {
        comps.weekday = ["日":1,"天":1,"一":2,"二":3,"三":4,"四":5,"五":6,"六":7][s.substring(with:m.range(at:1))]
    }
    guard !weekly || comps.weekday != nil,
          let target = calendar.nextDate(after:now, matching:comps, matchingPolicy:.strict),
          target.timeIntervalSince(now) <= (weekly ? 604800 : 18000) else {return nil}
    return Int(target.timeIntervalSince1970)
}

func barePercent(_ text:String) -> Int? {
    let s = text.filter { !$0.isWhitespace }
    if s.hasSuffix("%"), let n = Int(s.dropLast()), (0...100).contains(n) { return n }
    for prefix in ["已使用", "已用"] {
        if s.hasPrefix(prefix), s.hasSuffix("%"),
           let n = Int(s.dropFirst(prefix.count).dropLast()), (0...100).contains(n) {
            return n
        }
    }
    return nil
}

func parsePanel(_ items:[(String,Int?)], now:Date) -> String? {
    // 1) Legacy format: ("19:50 重置", nil) followed by ("5 小时限额", used).
    var lastTime:String?
    var result = [Bool:Usage]()
    var sawLegacy = false
    for (label,value) in items {
        let key = label.filter { !$0.isWhitespace }
        if key.hasSuffix("重置") { lastTime = label; continue }
        guard let n = value else { continue }
        let weekly = key == "每周·所有模型"
        if weekly || key == "5小时限额" {
            sawLegacy = true
            guard result[weekly] == nil, (0...100).contains(n), let s = lastTime,
                  let reset = resetTime(s,weekly:weekly,now:now) else { return nil }
            result[weekly] = Usage(used:n,reset:reset)
        }
        lastTime = nil
    }
    if sawLegacy {
        guard let a = result[false], let b = result[true] else { return nil }
        return "Q"+a.packet+b.packet
    }
    // 2) Current popover format: label ("5 小时限额" / "每周 · 所有模型") followed by
    // reset text ("19:50 重置") and percent ("60%" text or progress indicator value).
    var rows = [Bool:Usage]()
    var curWeekly:Bool?
    var curReset:Int?
    var curUsed:Int?
    func commit() -> Bool {
        guard let weekly = curWeekly else { return true }
        guard let used = curUsed, (curReset != nil || used == 0) else {
            curWeekly = nil; curReset = nil; curUsed = nil
            return true
        }
        if rows[weekly] != nil { return false }
        rows[weekly] = Usage(used:used, reset:curReset)
        curWeekly = nil; curReset = nil; curUsed = nil
        return true
    }
    for (label, value) in items {
        let key = label.filter { !$0.isWhitespace }
        if key == "5小时限额" || key == "每周·所有模型" {
            if !commit() { return nil }
            let weekly = key == "每周·所有模型"
            if rows[weekly] != nil { return nil }
            curWeekly = weekly
            if let n = value {
                guard (0...100).contains(n) else { return nil }
                curUsed = n
            }
            continue
        }
        if key.hasPrefix("每周") && key != "每周·所有模型" { continue }
        guard let weekly = curWeekly else { continue }
        if key.hasSuffix("重置") {
            if let r = resetTime(label, weekly:weekly, now:now) {
                curReset = r
            }
        }
        if let n = value {
            guard (0...100).contains(n) else { return nil }
            curUsed = n
        } else if let n = barePercent(label) {
            curUsed = n
        }
        if curReset != nil && curUsed != nil {
            if !commit() { return nil }
        }
    }
    if !commit() { return nil }
    guard let a = rows[false], let b = rows[true] else { return nil }
    return "Q"+a.packet+b.packet
}

// Parse the live sidebar trigger button title, e.g.:
//   "用量：5 小时限额的 64%、19:50 重置"
//   "用量：每周 · 所有模型：64%、周三11:00 重置"
func parseButtonLabel(_ text:String, now:Date) -> (weekly:Bool, usage:Usage)? {
    let s = text.filter { !$0.isWhitespace }
    let weekly:Bool
    if s.contains("每周·所有模型") {
        weekly = true
    } else if s.contains("5小时限额") {
        weekly = false
    } else {
        return nil
    }
    guard let pm = try? NSRegularExpression(pattern:#"(\d{1,3})%"#)
        .firstMatch(in:s, range:NSRange(location:0, length:(s as NSString).length)),
          let used = Int((s as NSString).substring(with:pm.range(at:1))),
          (0...100).contains(used) else { return nil }
    guard let rm = try? NSRegularExpression(pattern:#"((?:周|星期)?[一二三四五六日天]?(?:[01]?\d|2[0-3])[:：][0-5]\d重置)"#)
        .firstMatch(in:s, range:NSRange(location:0, length:(s as NSString).length)) else { return nil }
    let resetRaw = (s as NSString).substring(with:rm.range(at:1))
    guard let reset = resetTime(resetRaw, weekly:weekly, now:now) else { return nil }
    return (weekly:weekly, usage:Usage(used:used, reset:reset))
}


// Observations contain only fields actually seen during this sample.
// The shared Python cache owns the clock and expiry for each window.
func singleObservation(weekly:Bool, usage:Usage) -> String {
    let empty = String(repeating:"-",count:13)
    return "Q" + (weekly ? empty + usage.packet : usage.packet + empty)
}

// A single background window may lack AXMain. Never guess between windows.
func canPressUsage(background:Bool, hidden:Bool, minimized:Bool, main:Bool?,
                   singleWindow:Bool, otherFront:Bool, busy:Bool, readOnly:Bool) -> Bool {
    guard !hidden, !minimized, !readOnly else {return false}
    if background {return otherFront && (singleWindow || main == true)}
    return main != false && !busy
}
