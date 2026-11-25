"""Service-level fakes: one file per stub, each with `install(machine)`.

A stub file replaces firmware functions with Python where emulating the hardware below them
is not worth it (NAND and the file system, the body microcontroller, the CC core):

    # emu/soc/stubs/example.py
    def install(machine):
        machine.cpus[0].stub(0x40123456, lambda cpu: 0)      # the function now returns 0

Every file here is installed by default, in name order. `Machine(stubs=["nand", "files"])`
(CLI: `--stubs nand,files`) installs only those; `stubs=[]` (CLI: `--stubs none`) none.
"""
import importlib
import pkgutil


def available() -> list[str]:
    return sorted(m.name for m in pkgutil.iter_modules(__path__) if not m.name.startswith("_"))  # _x.py: shared helpers


def install(machine, names=None) -> list[str]:
    """Install the named stub files (None = all) and return the names installed."""
    have = available()
    names = have if names is None else list(names)
    if unknown := sorted(set(names) - set(have)):
        raise SystemExit(f"unknown stub {', '.join(unknown)}; emu/soc/stubs/ has: {', '.join(have) or 'none yet'}")
    for name in sorted(names):
        importlib.import_module(f"{__name__}.{name}").install(machine)
    return sorted(names)
