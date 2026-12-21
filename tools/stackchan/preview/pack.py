"""Embed native captures from render.cc in a standalone preview."""
import base64
import json
from pathlib import Path
import sys

source = Path(__file__).parent
screens = {}
for line in (source/"samples.txt").read_text().splitlines():
    name = line.split()[0]
    raw = (Path(sys.argv[1])/(name+".png")).read_bytes()
    assert raw[16:24] == bytes.fromhex("00000140000000f0")
    screens[name] = "data:image/png;base64,"+base64.b64encode(raw).decode()
html = (source/"index.template").read_text().replace("__SCREENS__", json.dumps(screens))
Path(sys.argv[2]).write_text(html)
