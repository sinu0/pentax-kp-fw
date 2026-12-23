"""The shell deny list is kept in three places (agent and launcher, ./kp usb, Studio): they must name the same commands."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import kp_usb  # noqa: E402


def quoted(path, start):
    text = (ROOT / path).read_text()
    at = text.index(start)
    return tuple(re.findall(r'"([^"]+)"', re.search(r"=\s*[\[{(](.*?)[\]})];", text[at:], re.S).group(1)))


def main():
    for name, c, rust, py in (
        ("prefixes", "blocked_pre[]", "BLOCKED_SHELL_PREFIXES", kp_usb.BLOCKED_SHELL_PREFIXES),
        ("substrings", "blocked_sub[]", "BLOCKED_SHELL_SUBSTRS", kp_usb.BLOCKED_SHELL_SUBSTRS),
    ):
        assert quoted("mods/assets/kphb/kphb_shell.h", c) == quoted("studio/server/src/ptp.rs", rust) == tuple(py), name
    for bad in ("MED_mwrite 0", '"MED_mwrite" 0', "'x' 1", "sys_rcf C:\\A.TXT", "SYS_rcftb x", "SYS_reg set 0 4 0", "MED_mkdir A:\\x", "MED_fopen x"):
        try:
            kp_usb.check_shell_cmd(bad)
        except kp_usb.PtpError:
            continue
        raise AssertionError(f"not refused: {bad}")
    for good in ("USB_status", "SYS_mplt", "SYS_rtc get", "SYS_dmat", "MED_finfo", "camctl_drivefocus 200"):
        kp_usb.check_shell_cmd(good)
    print("ok")


if __name__ == "__main__":
    main()
