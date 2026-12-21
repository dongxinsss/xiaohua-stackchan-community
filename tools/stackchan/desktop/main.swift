import AppKit
import ApplicationServices

let home = FileManager.default.homeDirectoryForCurrentUser
let dir = home.appendingPathComponent(".stackchan-monitor")
umask(0o077)
func finish(_ status:String) -> Never {
    let line = "\(Int(Date().timeIntervalSince1970)) \(status)\n"
    try? Data(line.utf8).write(to:dir.appendingPathComponent("desktop-status"),options:.atomic)
    print(status)
    exit(0)
}
func get(_ e:AXUIElement,_ attr:String) -> AnyObject? {
    var result:CFTypeRef?
    guard AXUIElementCopyAttributeValue(e,attr as CFString,&result) == .success else {return nil}
    return result
}
func children(_ e:AXUIElement) -> [AXUIElement] {
    get(e,"AXChildren") as? [AXUIElement] ?? []
}
func name(_ e:AXUIElement) -> String {
    for attr in ["AXTitle","AXDescription","AXLabel","AXValue"] {
        if let text = get(e,attr) as? String, !text.isEmpty {return text}
    }
    return ""
}
func role(_ e:AXUIElement)->String {get(e,"AXRole") as? String ?? ""}
var budget = 450
func button(_ e:AXUIElement, depth:Int=0) -> AXUIElement? {
    guard depth < 24, budget > 0 else {return nil}
    budget -= 1
    let r = role(e)
    if ["AXButton","AXPopUpButton","AXMenuButton"].contains(r) {
        let s = name(e)
        return s == "用量" || s.hasPrefix("用量：") ? e : nil
    }
    guard ["AXWindow","AXGroup","AXScrollArea","AXWebArea","AXSplitGroup","AXGenericElement","AXToolbar"].contains(r) else {return nil}
    for c in children(e) {
        if let found = button(c,depth:depth+1) {return found}
    }
    return nil
}
func compact(_ text:String) -> String { text.filter{!$0.isWhitespace} }
func isUsageMarker(_ label:String) -> Bool {
    let c = compact(label)
    return c.contains("套餐使用限额") || c.contains("5小时限额") || c.contains("每周·所有模型")
}
func collectSubtree(_ element:AXUIElement, _ items:inout [(String,Int?)], maxDepth:Int=12, maxItems:Int=80) {
    func walk(_ e:AXUIElement, _ depth:Int) {
        guard depth < maxDepth, items.count < maxItems else {return}
        let r = role(e)
        if r == "AXTextArea" || r == "AXTextField" {return}
        collect(e,&items)
        for c in children(e) {walk(c,depth+1)}
    }
    walk(element,0)
}
// Electron may render the usage popover either right after the button, as the focused
// element, as a portal elsewhere in the window tree, or in a separate floating AXWindow.
func panel(_ window:AXUIElement, trigger:AXUIElement) -> [(String,Int?)]? {
    var owner:pid_t = 0
    AXUIElementGetPid(window,&owner)
    let system = AXUIElementCreateApplication(owner)
    if let focus = get(system,"AXFocusedUIElement") {
        let f = focus as! AXUIElement
        var pid:pid_t = 0, target:pid_t = 0
        AXUIElementGetPid(f,&pid)
        AXUIElementGetPid(window,&target)
        let fr = role(f), fn = role(f) == "AXGroup" ? name(f) : ""
        let isTrigger = ["AXButton","AXPopUpButton","AXMenuButton"].contains(fr) && (fn == "用量" || fn.hasPrefix("用量："))
        if pid == target && !isTrigger && (fn.hasPrefix("用量 套餐") || isUsageMarker(fn)) {
            var focused = [(String,Int?)]()
            collectSubtree(f,&focused,maxDepth:15,maxItems:100)
            if parsePanel(focused,now:Date()) != nil {return focused}
        }
    }
    // Electron can keep focus on the trigger, or place it inside the popover.
    // Limit this path to the button and its immediate siblings.
    var nearby = children(trigger)
    if let parent = get(trigger,"AXParent") {
        nearby += children(parent as! AXUIElement).prefix(12)
    }
    for node in nearby where role(node) == "AXGroup" {
        for candidate in [node] + Array(children(node).prefix(4)) {
            guard role(candidate) == "AXGroup", isUsageMarker(name(candidate)) else {continue}
            var values = [(String,Int?)]()
            collectSubtree(candidate,&values)
            if parsePanel(values,now:Date()) != nil {return values}
        }
    }
    var after = false
    var count = 0
    var found = false
    var items = [(String,Int?)]()
    func scan(_ e:AXUIElement, _ depth:Int) {
        guard count < 900, depth < 32, items.count < 80 else {return}
        count += 1
        let r = role(e)
        if !after {
            if ["AXButton","AXPopUpButton","AXMenuButton"].contains(r) {
                let label = name(e)
                after = label == "用量" || label.hasPrefix("用量：")
                return
            }
            guard ["AXWindow","AXGroup","AXScrollArea","AXWebArea","AXSplitGroup","AXGenericElement","AXToolbar"].contains(r) else {return}
        } else {
            if r == "AXSplitter" || r == "AXTextArea" || r == "AXTextField" { count = 900; return }
            let label = name(e)
            if ["AXButton","AXPopUpButton","AXMenuButton"].contains(r) && (label == "用量" || label.hasPrefix("用量：")) {
                return
            }
            if isUsageMarker(label) {found = true}
            if label.contains("主窗格") {count = 900; return}
            collect(e,&items)
        }
        for c in children(e) {scan(c,depth+1)}
    }
    scan(window,0)
    let bestFallback:[(String,Int?)]? = (found && !items.isEmpty) ? items : nil
    if let candidate = bestFallback, parsePanel(candidate,now:Date()) != nil {return candidate}
    // Never search the conversation for panel-like text. Only inspect a
    // focused usage group or the sidebar adjacent to the usage button.
    return bestFallback
}
func extractUsedPercent(_ text:String) -> Int? {
    let compact = text.filter{!$0.isWhitespace}
    for prefix in ["已使用","已用"] {
        if compact.hasPrefix(prefix), compact.hasSuffix("%"),
           let n = Int(compact.dropFirst(prefix.count).dropLast()), (0...100).contains(n) {
            return n
        }
    }
    return nil
}
func collect(_ e:AXUIElement,_ items:inout [(String,Int?)],depth:Int=0) {
    guard depth < 12, items.count < 120 else {return}
    let label = name(e)
    var used:Int?
    if let v = get(e,"AXValueDescription") as? String {
        used = extractUsedPercent(v)
    }
    if used == nil {
        used = extractUsedPercent(label)
    }
    if used == nil, let v = get(e,"AXValue") as? NSNumber,
       ["5小时限额","每周·所有模型"].contains(compact(label)) || role(e) == "AXProgressIndicator" || role(e) == "AXLevelIndicator",
       v.doubleValue == Double(v.intValue), (0...100).contains(v.intValue) {
        used = v.intValue
    }
    items.append((label,used))

}

func record(_ packet:String, _ now:Date, _ status:String) -> String {
    let line = "\(now.timeIntervalSince1970) \(packet)\n"
    do {
        try Data(line.utf8).write(to:dir.appendingPathComponent("desktop-observation"),options:.atomic)
        return status
    } catch { return "write-error" }
}

func sync() -> String {
    let prompt = CommandLine.arguments.contains("--request")
    guard AXIsProcessTrustedWithOptions(["AXTrustedCheckOptionPrompt":prompt] as CFDictionary) else {return "permission"}
    guard let app = NSRunningApplication.runningApplications(withBundleIdentifier:"com.anthropic.claudefordesktop").first else {return "closed"}
    let root = AXUIElementCreateApplication(app.processIdentifier)
    AXUIElementSetMessagingTimeout(root,0.6)
    // Ask Electron to keep its accessibility tree current while occluded.
    if !app.isActive && !CommandLine.arguments.contains("--read-only") {
        _ = AXUIElementSetAttributeValue(root,"AXManualAccessibility" as CFString,kCFBooleanTrue)
        Thread.sleep(forTimeInterval:0.15)
    }
    guard let windows = get(root,"AXWindows") as? [AXUIElement] else {return "no-window"}
    for window in windows {
        budget = 450
        guard let b = button(window) else {continue}
        let now = Date()
        let sample = parseButtonLabel(name(b),now:now)
        func fallback(_ reason:String) -> String {
            guard let v = sample else {return reason}
            return record(singleObservation(weekly:v.weekly,usage:v.usage),now,
                          (v.weekly ? "partial-week-" : "partial-5h-") + reason)
        }
        let expanded = (get(b,"AXExpanded") as? Bool) == true
        if let items = panel(window,trigger:b) {
            if let packet = parsePanel(items,now:now) {return record(packet,now,"ok")}
            return fallback("format")
        }
        if expanded {return fallback("loading")}
        if CommandLine.arguments.contains("--read-only") {return fallback("cooldown")}
        // AXPress targets the usage control directly. Never activate, unhide,
        // unminimize, synthesize mouse events or switch Spaces.
        let front = NSWorkspace.shared.frontmostApplication?.processIdentifier
        let background = !app.isActive
        let minimized = (get(window,"AXMinimized") as? Bool) == true
        let main = get(window,"AXMain") as? Bool
        func unchanged() -> Bool {
            NSWorkspace.shared.frontmostApplication?.processIdentifier == front &&
                app.isActive != background && !app.isHidden
        }
        let busy = [CGEventType.keyDown, .leftMouseDown, .mouseMoved, .scrollWheel].contains {
            CGEventSource.secondsSinceLastEventType(.combinedSessionState,eventType:$0) < 8
        }
        guard canPressUsage(background:background, hidden:app.isHidden, minimized:minimized,
                            main:main, singleWindow:windows.count == 1,
                            otherFront:front != nil && front != app.processIdentifier,
                            busy:busy, readOnly:CommandLine.arguments.contains("--read-only")) else {
            return fallback(app.isHidden || minimized ? "hidden" : (!background && busy ? "busy" : "inactive"))
        }
        guard unchanged() else {return fallback("inactive")}
        guard AXUIElementPerformAction(b,"AXPress" as CFString) == .success else {return fallback("press-failed")}
        var sawPanel = false
        defer {
            budget = 450
            var closed = false
            // Do not close a panel the user has taken over by activating Claude.
            if app.isActive != background, !app.isHidden, let bb = button(window),
               (get(bb,"AXExpanded") as? Bool) == true || panel(window,trigger:bb) != nil {
                if AXUIElementPerformAction(bb,"AXPress" as CFString) == .success && background {
                    Thread.sleep(forTimeInterval:0.2)
                    closed = (get(bb,"AXExpanded") as? Bool) != true && panel(window,trigger:bb) == nil
                }
            }
            if background {
                let audit = "\(Int(Date().timeIntervalSince1970)) stable=\(unchanged()) panel=\(sawPanel) closed=\(closed)\n"
                try? Data(audit.utf8).write(to:dir.appendingPathComponent("desktop-background"), options:.atomic)
            }
        }
        for _ in 0..<14 {
            Thread.sleep(forTimeInterval:0.35)
            guard unchanged() else {break}
            if let items = panel(window,trigger:b) {
                sawPanel = true
                let stamp = Date()
                if let packet = parsePanel(items,now:stamp) {return record(packet,stamp,"ok")}
            }
        }
        return fallback(sawPanel ? "format" : "no-panel")
    }
    return "no-button"
}
finish(sync())
