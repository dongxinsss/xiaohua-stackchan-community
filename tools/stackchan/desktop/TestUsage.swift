import Foundation

@main
struct TestUsage {
    static func main() {
        func allowed(_ bg:Bool = true, hidden:Bool = false, minimized:Bool = false,
                     main:Bool? = nil, single:Bool = true, other:Bool = true,
                     busy:Bool = true, passive:Bool = false) -> Bool {
            canPressUsage(background:bg, hidden:hidden, minimized:minimized, main:main,
                          singleWindow:single, otherFront:other, busy:busy, readOnly:passive)
        }
        precondition(allowed() && allowed(main:true,single:false))
        precondition(!allowed(hidden:true) && !allowed(minimized:true) && !allowed(passive:true))
        precondition(!allowed(single:false) && !allowed(other:false))
        precondition(!allowed(false) && allowed(false,main:true,busy:false))
        precondition(!allowed(false,main:false,busy:false))
        let now = Date(timeIntervalSince1970:1797751520)
        let actual:[(String,Int?)] = [("用量",nil),("19:50 重置",nil),("5 小时限额",0),
                                       ("周三11:00 重置",nil),("每周 · 所有模型",56)]
        let packet = parsePanel(actual,now:now)
        precondition(packet == "Q10017977674000441797994800")
        precondition(parsePanel(Array(actual.dropLast()),now:now) == nil)
        precondition(parsePanel(actual+[actual[3],actual[4]],now:now) == nil)
        precondition(parsePanel(Array(actual.prefix(4))+[("每周 · Sonnet",3)],now:now) == nil)
        precondition(parsePanel(Array(actual.prefix(4))+[("每周 · 所有模型",101)],now:now) == nil)
        precondition(resetTime("15:20 重置",weekly:false,now:now) == nil)
        precondition(resetTime("23:50 重置",weekly:false,now:now) == nil)
        precondition(resetTime("00:20 重置",weekly:false,now:Date(timeIntervalSince1970:1797778800)) == 1797783600)
        precondition(resetTime("周日14:00 重置",weekly:true,now:now) == 1798351200)
        precondition(resetTime("周日14:00 重置",weekly:false,now:now) == nil)
        precondition(resetTime("周日25:00 重置",weekly:true,now:now) == nil)
        precondition(Usage(used:100,reset:1797767400).packet == "0001797767400")
        let modern:[(String,Int?)] = [
            ("套餐使用限额 · Pro", nil), ("查看全部 →", nil),
            ("5 小时限额", nil), ("19:50 重置", nil), ("60%", nil),
            ("每周 · 所有模型", nil), ("周三11:00 重置", nil), ("64%", nil)
        ]
        precondition(parsePanel(modern, now:now) == "Q04017977674000361797994800")
        let modernProgress:[(String,Int?)] = [
            ("套餐使用限额 · Pro", nil),
            ("5 小时限额", nil), ("19:50 重置", nil), ("", 60),
            ("每周 · 所有模型", nil), ("周三11:00 重置", nil), ("", 64)
        ]
        precondition(parsePanel(modernProgress, now:now) == "Q04017977674000361797994800")
        let modernDup = modern + [("每周 · 所有模型", nil), ("周三11:00 重置", nil), ("64%", nil)]
        precondition(parsePanel(modernDup, now:now) == nil)
        let btn5h = parseButtonLabel("用量：5 小时限额的 64%、19:50 重置", now:now)
        precondition(btn5h?.weekly == false && btn5h?.usage.used == 64 && btn5h?.usage.reset == 1797767400)
        let btnWk = parseButtonLabel("用量：每周 · 所有模型：64%、周三11:00 重置", now:now)
        precondition(btnWk?.weekly == true && btnWk?.usage.used == 64 && btnWk?.usage.reset == 1797994800)
        precondition(parseButtonLabel("用量", now:now) == nil)
        precondition(singleObservation(weekly:false,usage:btn5h!.usage) == "Q0361797767400-------------")
        precondition(singleObservation(weekly:true,usage:btnWk!.usage) == "Q-------------0361797994800")
        let zeroUnused:[(String,Int?)] = [
            ("套餐使用限额 · Pro", nil),
            ("5 小时限额", nil), ("0%", nil),
            ("每周 · 所有模型", nil), ("周三11:00 重置", nil), ("67%", nil)
        ]
        precondition(parsePanel(zeroUnused, now:now) == "Q100----------0331797994800")
        print(packet!)
    }
}
