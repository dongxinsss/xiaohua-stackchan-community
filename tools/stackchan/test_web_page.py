"""The packed web page, the mock server and the firmware agree on the settings."""
import gzip
import re
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE / "web"))
import mock_server  # noqa: E402


def firmware_fields():
    text = (ROOT / "main/boards/m5stack-core-s3/web_config.h").read_text()
    return {k: (int(a), int(b), int(c)) for k, a, b, c in
            re.findall(r'\{"(\w+)", (\d+), (\d+), (\d+)\}', text)}


class WebPageTests(unittest.TestCase):
    def test_packed_page_is_current(self):
        header = (ROOT / "main/boards/m5stack-core-s3/web_page.h").read_text()
        body = header.split("kGz[] = {", 1)[1].split("};", 1)[0]
        packed = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})", body))
        self.assertEqual(gzip.decompress(packed), (HERE / "web/index.html").read_bytes(),
                         "运行 python3 tools/stackchan/web/build_page.py")

    def test_mock_matches_firmware(self):
        self.assertEqual(mock_server.FIELDS, firmware_fields())

    def test_page_keys_exist_in_firmware(self):
        page = (HERE / "web/index.html").read_text()
        keys = re.search(r"const KEYS=\[(.*?)\];", page, re.S)[1]
        keys = set(re.findall(r'"(\w+)"', keys)) - {"volume", "brightness"}
        self.assertEqual(keys, set(firmware_fields()))


if __name__ == "__main__":
    unittest.main()
