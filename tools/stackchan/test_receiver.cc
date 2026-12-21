#include "task_monitor.h"
#include <cassert>
#include <iostream>
#include <string>

int main() {
    using namespace task_monitor;
    Receiver rx;
    assert(SelectView(false, true, false, 'X', 0) == View::Face);
    assert(SelectView(true, false, false, 'A', 3) == View::Face);
    assert(SelectView(true, true, true, 'X', 4) == View::Face);
    assert(SelectView(true, true, false, 'I', -1) == View::Face);
    assert(SelectView(true, true, false, 'X', -1) == View::Tasks);
    assert(SelectView(true, true, false, 'A', 2) == View::Tasks);
    assert(SelectView(true, true, false, 'X', 3) == View::Quota);
    Limits q;
    assert(AutoPage(q, 2) == -1);
    q[3].seconds = 123;
    assert(AutoPage(q, 0) == 1 && AutoPage(q, 1) == 3 && AutoPage(q, 2) == -1);
    for (auto& limit : q) limit.percent = 0;
    for (int i=0; i<5; i++) assert(AutoPage(q,i) == i);
    auto feed = [&](const std::string& packet, int64_t t) {
        unsigned count = 0;
        for (char ch : packet) count += rx.Feed(ch, t);
        return count;
    };
    assert(!rx.Connected(0));
    const std::string example = "SC1:W0100015A0100015X0100015*0B13\n";
    assert(!feed(example.substr(0, 14), 1));
    assert(feed(example.substr(14), 2) == 1);
    assert(rx.Focus() == 'A' && rx.rows()[2].seconds == 15);
    for (size_t i = 0; i < example.size() - 1; ++i) {
        auto broken = example;
        broken[i] ^= 1;
        assert(!feed(broken, 3000));
    }
    assert(!feed(std::string(1500, 'z') + example, 4000));
    assert(rx.Connected(5001) && !rx.Connected(5002));
    assert(feed(example + example, 6000) == 2);
    assert(!feed("log line\n", 7000));
    // 2.2.13: Q (unconfirmed) is a running stage with a session count.
    assert(feed("SC1:Q0101900I0000000I0000000*4FEE\n", 7100) == 1 && rx.rows()[0].stage == 'Q' && rx.Focus() == 'Q');
    assert(!feed("SC1:Q0001900I0000000I0000000*2236\n", 7200));  // Q without a session is invalid.
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!feed(line + "\n", 8000)) {
            std::cout << "invalid\n";
            continue;
        }
        std::cout << rx.Focus();
        for (auto row : rx.rows()) std::cout << " " << row.stage << "/" << row.count << "/" << row.seconds;
        for (auto limit : rx.limits()) std::cout << " " << limit.percent << "/" << limit.seconds;
        std::cout << "\n";
    }
}
