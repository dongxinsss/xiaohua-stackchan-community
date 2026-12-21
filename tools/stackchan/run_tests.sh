#!/bin/bash
# Run every host-side test: firmware logic (C++), Mac forwarder (Python), desktop collector (Swift).
set -u
cd "$(dirname "$0")/../.."
out="$(mktemp -d)"
board=main/boards/m5stack-core-s3
fail=0
for t in test_events test_receiver test_policy test_volume_swipe test_wake_metrics test_touch test_link test_care test_wake_gate test_web_config test_cute_face; do
    [ -f "tools/stackchan/$t.cc" ] || continue
    if clang++ -std=c++17 -Wall -Wextra -Werror -I "$board" -I main/audio/wake_words \
        "tools/stackchan/$t.cc" -o "$out/$t" && "$out/$t" </dev/null; then
        echo "PASS $t"
    else
        echo "FAIL $t"; fail=1
    fi
done
# test_monitor runs the receiver binary from build/.
mkdir -p build && cp "$out/test_receiver" build/test_receiver
(cd tools/stackchan && python3 -B -m unittest test_quotas test_monitor test_desktop_sync test_doctor test_web_page) || fail=1
bash tools/stackchan/desktop/test.sh >/dev/null 2>&1 && echo "PASS desktop/test.sh" || { echo "FAIL desktop/test.sh"; fail=1; }
exit $fail
