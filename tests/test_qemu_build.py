"""Q0: the kp machine is listed and starts/quits (skips without a QEMU build)."""
import subprocess
import sys
from pathlib import Path

Q = Path(__file__).resolve().parents[1] / "ext/qemu/build/qemu-system-arm"


def main():
    if not Q.exists():
        print("skip")
        return
    out = subprocess.run([str(Q), "-M", "help"], capture_output=True, text=True, check=True).stdout
    assert any(l.startswith("kp ") for l in out.splitlines()), out
    r = subprocess.run([str(Q), "-M", "kp", "-nographic", "-S", "-monitor", "none", "-serial", "none",
                        "-qmp", "stdio"], input='{"execute":"qmp_capabilities"}\n{"execute":"quit"}\n',
                       capture_output=True, text=True, timeout=30)
    assert r.returncode == 0 and '"return"' in r.stdout, (r.returncode, r.stdout, r.stderr)
    print("ok")


if __name__ == "__main__":
    main()
