"""`./kp app --card DIR --check` (tools/kp_app.py): a launcher card with mods, made by tools/zeroflash_sd.py, is booted
from a copy; DIR stays as it was and both PATCHER.LOG are printed side by side.
Run: .venv/bin/python -I tests/test_qemu_app_card.py. Skips without a QEMU build."""
import contextlib
import io
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU  # noqa: E402
from tools import kp_app, zeroflash_sd  # noqa: E402


def snapshot(d):
    return {p.relative_to(d): p.read_bytes() if p.is_file() else None for p in d.rglob("*")}


if not QEMU.exists():
    print(f"skip: needs {QEMU}")
    sys.exit(0)
with tempfile.TemporaryDirectory(prefix="kp-card-") as td:
    card = Path(td) / "card"
    zeroflash_sd.prepare_sd(card, "launcher", mods=True)
    (card / "KPHB/MODS.INI").write_text("zebra_high=235\r\n")
    (card / "KPHB/PATCHER.LOG").write_text("FROM THE CAMERA\r\n")
    for i in range(20):   # more root files than one directory cluster of the card image holds
        (card / f"ROOT{i}.TXT").write_text("x")
    before = snapshot(card)
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        kp_app.run_card(card, Path(td) / "work", ["--check"])
    text = out.getvalue()
    print(text)
    assert snapshot(card) == before, "the card directory was written to"
    patcher = text.split("=== PATCHER.LOG")[1].split("=== SOUND.LOG")[0]
    row = next(l for l in patcher.splitlines() if "FROM THE CAMERA" in l)
    assert "| KPHB Runtime Patcher" in row and "TOTAL ok=2 err=0" in patcher, patcher
    assert "(no file)" in text.split("=== SOUND.LOG")[1], text
    try:
        kp_app.run_card(Path(td) / "work/sd", Path(td) / "work", ["--check"])
        raise AssertionError("the working copy was accepted as the source")
    except SystemExit as e:
        assert "overlaps" in str(e), e
print("qemu app --card ok")
