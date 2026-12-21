#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
testdir="$(mktemp -d)"
swiftc desktop/Usage.swift desktop/TestUsage.swift -o "$testdir/test-usage"
TZ=Asia/Shanghai "$testdir/test-usage" > "$testdir/packet"
python3 -B - "$testdir" <<'PY'
import sys,time
from pathlib import Path
from unittest.mock import patch
import quotas,monitor
root=Path(sys.argv[1])
path=root/'claude-quota'
now=1797751520
path.write_bytes(b'1797751520 desktop '+(root/'packet').read_bytes())
path.chmod(0o600)
meter=quotas.Meter(enabled=False)
with patch.object(time,'time',return_value=now):
    assert meter.load_claude(path)==('desktop',now)
    values=meter.read()
    assert values[:2]==[(100,15880),(44,243280)],values
    data=monitor.frame([('I',0,0)]*3,values)
    assert data.startswith(b'SC2:') and b'100015880044243280' in data
    assert tuple(meter.read(now+1800)[:2])==quotas.EMPTY
print('PASS desktop → cache → SC2, TTL')
PY
python3 -B -m unittest test_quotas test_monitor test_doctor
swiftc desktop/StatusModel.swift desktop/TestStatusModel.swift -o "$testdir/test-status-model"
"$testdir/test-status-model"
swiftc desktop/menubar.swift desktop/StatusModel.swift -o "$testdir/XiaohuaMenu"
echo "PASS menubar build"
