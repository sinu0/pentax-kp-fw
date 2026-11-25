#!/usr/bin/env python3
"""Functions that ran in trace B but not in trace A (`soc run --trace` TSVs, emu/soc/trace.py), by first hit.

    .venv/bin/python -I tools/trace_diff.py A.tsv B.tsv [--named]

A is the plain run, B the same run with one change (a key press): the rows left are the code that
change made run. A function is matched by core and address. --named drops Ghidra's FUN_ names.
Output: B's TSV rows (core, addr, name, file, first_ms, hits), then a count on stderr.
"""
import sys


def load(path):
    with open(path) as f:
        header = next(f)
        return header, [line.rstrip("\n").split("\t") for line in f]


def main(argv):
    named = "--named" in argv
    paths = [a for a in argv if a != "--named"]
    if len(paths) != 2:
        print(__doc__.strip())
        return 2
    _, a = load(paths[0])
    header, b = load(paths[1])
    seen = {(row[0], row[1]) for row in a}
    new = [row for row in b if (row[0], row[1]) not in seen and not (named and row[2].startswith("FUN_"))]
    new.sort(key=lambda row: float(row[4]))
    sys.stdout.write(header)
    for row in new:
        print("\t".join(row))
    print(f"{len(new)} functions in {paths[1]} that are not in {paths[0]}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
