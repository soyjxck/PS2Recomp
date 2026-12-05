#!/usr/bin/env python3
"""Name the frames of a crash report from the linker's map of the same build.

A program that dies writes "[crash]" lines into its log, with the stack as
module+offset (ps2xRuntime/include/ps2_crash_report.h): a release has no
symbols. The map that `link /MAP` writes beside a Windows program has the
address of every function of it, so the offsets of that program's own frames
can be named from it afterwards:

    resolve_crash.py game.map game.log
    resolve_crash.py game.map - < pasted_report.txt

prints the report's lines again, each `game.exe+0x<offset>` followed by the
function the offset is in and the offset into it. The map has to be the one
of the build that crashed: the report's "time stamp" line is the number at
the top of the map, "Timestamp is ...". Frame 0 is the instruction that
faulted; the others are return addresses, the instruction after a call.
"""

import bisect
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True


def read_map(path):
    """The functions of a map, as (offset from the load address, name), sorted."""
    base = None
    functions = []
    symbol = re.compile(r"^\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{16})\s+(f\s)?")
    with open(path, "r", errors="replace") as lines:
        for line in lines:
            if base is None:
                found = re.search(r"Preferred load address is ([0-9a-fA-F]+)", line)
                if found:
                    base = int(found.group(1), 16)
                continue
            found = symbol.match(line)
            if found and found.group(3):
                functions.append((int(found.group(2), 16) - base, found.group(1)))
    functions.sort()
    return functions


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    functions = read_map(sys.argv[1])
    if not functions:
        sys.exit(f"{sys.argv[1]}: no functions found: is it a map written by link /MAP?")
    starts = [start for start, _ in functions]
    program = Path(sys.argv[1]).stem
    place = re.compile(re.escape(program) + r"\.exe\+0x([0-9a-fA-F]+)", re.IGNORECASE)
    log = sys.stdin if sys.argv[2] == "-" else open(sys.argv[2], "r", errors="replace")
    for line in log:
        if "[crash]" not in line:
            continue
        line = line.rstrip()
        found = place.search(line)
        if found:
            offset = int(found.group(1), 16)
            at = bisect.bisect_right(starts, offset) - 1
            if at >= 0:
                start, name = functions[at]
                line += f"    {name}+0x{offset - start:x}"
        print(line)


if __name__ == "__main__":
    main()
