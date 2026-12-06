#!/usr/bin/env python3
"""Clean up a game's Ghidra function map and find the entry points Ghidra missed.

usage: tools/prepare_function_map.py <elf> <functions.csv> <entry_points.toml> <fixed.csv>
                                     [--code-range LO-HI]... [--config <game.toml>]

1. Where the code is. An executable with a `.text` section has its code
   there, and the rest of its executable segment (`.vutext`, `.ctors`,
   `.dtors`) is data. One without (a single segment of code and data
   together, as Ys V's) is told by `--code-range 0x100000-0x259000` (as many
   as it has), or by `code_ranges = ["0x100000-0x259000", ...]` under
   `[function_map]` in the game's config; with neither, the ranges are read
   from the Ghidra map itself (its functions, joined across gaps of less
   than 4 KB) and printed, to be checked and written down. In that case each
   stretch of data between the ranges is written into the fixed map as a
   function `data_<address>`, and into the entry points' file as
   `skip_data`, for the game's config to skip: the recompiler ends a
   function it makes for an entry point at the next function's start, and
   without these the last entry before a stretch of data takes the data as
   its code.

2. Clamp non-contiguous functions. ExportPS2Functions.java writes
   End = body.getMaxAddress() + 1, which for a function with a far tail-call
   chunk spans everything up to the chunk: a function of 28 bytes can claim
   tens of kilobytes and shadow thousands of function-table slots, the
   syscall stubs among them. Each function is clamped to the next start.

3. Seed missing entry points. Ghidra only makes functions of what it reaches
   through direct calls, so routines found only through tables of pointers
   (virtual methods, callbacks) are left out, and the runtime stops with
   `guest-branch:missing-target` when the game jumps into one. Entry points
   are written for code addresses that are stored as words in the data,
   built in code with `lui` + `addiu`/`ori`, or the targets of J/JAL, and
   that fall in a gap no function covers or start right after a
   `jr $ra; <delay slot>` pair inside one (two functions merged); and for
   orphan Ghidra labels and the first instruction of every gap in the code.

The fixed map goes to <fixed.csv> (the recompiler's `ghidra_output`), the
entry points to <entry_points.toml> (merged into the recompiler's config by
the game's tools). Drakengard 1 and 2 and Ys V each had a copy of this
script; this is the one for the next game.
"""
import argparse
import csv
import struct
import sys
import tomllib
from bisect import bisect_right
from pathlib import Path

JR_RA = 0x03E00008
LABEL_PREFIXES = ("entry_", "caseD_", "default", "switchD_", "LAB_")
JOIN_GAP = 0x1000  # functions closer than this are taken as one stretch of code


def parse_range(text):
    lo, hi = text.replace(" ", "").split("-")
    lo, hi = int(lo, 0), int(hi, 0)
    if hi <= lo:
        raise ValueError(f"empty code range {text}")
    return lo, hi


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("elf")
    parser.add_argument("functions_csv")
    parser.add_argument("entry_points_toml")
    parser.add_argument("fixed_csv")
    parser.add_argument("--code-range", action="append", default=[], help="LO-HI, hexadecimal; repeat for more")
    parser.add_argument("--config", help="a game config with [function_map] code_ranges")
    args = parser.parse_args(argv)

    elf_path, csv_path = Path(args.elf), Path(args.functions_csv)
    out_path, fixed_csv_path = Path(args.entry_points_toml), Path(args.fixed_csv)

    # --- ELF segments -------------------------------------------------------
    data = elf_path.read_bytes()
    e_phoff, = struct.unpack_from("<I", data, 0x1C)
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 0x2A)
    segments = []  # (vaddr, bytes, executable)
    for i in range(e_phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, _, p_flags, _ = struct.unpack_from(
            "<8I", data, e_phoff + i * e_phentsize)
        if p_type == 1 and p_filesz:
            segments.append((p_vaddr, data[p_offset:p_offset + p_filesz], bool(p_flags & 1)))
    seg_base, seg, _ = next(s for s in segments if s[2])
    seg_end = seg_base + len(seg)

    def word_at(addr):
        return struct.unpack_from("<I", seg, addr - seg_base)[0]

    with csv_path.open() as f:
        rows = list(csv.DictReader(f))

    def is_label(row):
        return row["Name"].startswith(LABEL_PREFIXES)

    # --- 1. Where the code is -------------------------------------------------
    data_blobs = [(base, blob) for base, blob, executable in segments if not executable]
    code_ranges = [parse_range(r) for r in args.code_range]
    source = "--code-range" if code_ranges else None
    if not code_ranges and args.config:
        config = tomllib.loads(Path(args.config).read_text(encoding="utf-8"))
        code_ranges = [parse_range(r) for r in config.get("function_map", {}).get("code_ranges", [])]
        source = args.config if code_ranges else None
    text_section = None
    if not code_ranges:
        e_shoff, = struct.unpack_from("<I", data, 0x20)
        e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 0x2E)
        if e_shoff and e_shnum:
            headers = [struct.unpack_from("<10I", data, e_shoff + i * e_shentsize) for i in range(e_shnum)]
            names = headers[e_shstrndx][4]
            for sh_name, _, _, sh_addr, _, sh_size, *_ in headers:
                name = data[names + sh_name:data.index(b"\0", names + sh_name)]
                if name == b".text" and seg_base <= sh_addr and sh_addr + sh_size <= seg_end:
                    text_section = (sh_addr, sh_addr + sh_size)
    if text_section:
        # Code is .text alone; what follows it in the segment is data.
        lo, hi = text_section
        rest = (hi + 3) & ~3
        data_blobs.append((rest, seg[rest - seg_base:]))
        code_ranges = [(lo, hi)]
        split_data = False
    else:
        if not code_ranges:
            extents = sorted((int(r["Start"], 16), int(r["End"], 16)) for r in rows if not is_label(r))
            for start, end in extents:
                if not (seg_base <= start < seg_end):
                    continue
                if code_ranges and start - code_ranges[-1][1] < JOIN_GAP:
                    code_ranges[-1] = (code_ranges[-1][0], max(code_ranges[-1][1], end))
                else:
                    code_ranges.append((start, end))
            code_ranges = [(lo, (hi + 3) & ~3) for lo, hi in code_ranges]
            source = "the Ghidra map"
            print("prepare_function_map: no .text and no code ranges given; read from the Ghidra map "
                  "(check them and write them into the game's config):", file=sys.stderr)
            for lo, hi in code_ranges:
                print(f'  "0x{lo:08X}-0x{hi:08X}",', file=sys.stderr)
        code_ranges.sort()
        cursor = seg_base
        for lo, hi in code_ranges:
            if cursor < lo:
                data_blobs.append((cursor, seg[cursor - seg_base:lo - seg_base]))
            cursor = max(cursor, hi)
        if cursor < seg_end:
            data_blobs.append((cursor, seg[cursor - seg_base:]))
        split_data = True

    def in_code(addr):
        return any(lo <= addr < hi for lo, hi in code_ranges)

    # --- 2. Function map --------------------------------------------------------
    known_starts = {int(r["Start"], 16) for r in rows}
    func_rows = sorted((r for r in rows if not is_label(r)), key=lambda r: int(r["Start"], 16))
    starts = [int(r["Start"], 16) for r in func_rows]
    clamped = 0
    for i, r in enumerate(func_rows):
        if i + 1 < len(starts) and int(r["End"], 16) > starts[i + 1]:
            r["End"] = f"0x{starts[i + 1]:08X}"
            clamped += 1
    ends = [int(r["End"], 16) for r in func_rows]

    def containing_function(addr):
        i = bisect_right(starts, addr) - 1
        return starts[i] if i >= 0 and starts[i] <= addr < ends[i] else None

    data_rows = []
    if split_data:
        for base, blob in data_blobs:
            if seg_base <= base < seg_end and blob:
                data_rows.append({"Name": f"data_{base:08x}", "Start": f"0x{base:08X}",
                                  "End": f"0x{base + len(blob):08X}", "Size": str(len(blob))})
    dropped_labels = []
    fixed_csv_path.parent.mkdir(parents=True, exist_ok=True)
    with fixed_csv_path.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["Name", "Start", "End", "Size"])
        w.writeheader()
        for r in data_rows:
            w.writerow(r)
        for r in rows:
            if is_label(r):
                start = int(r["Start"], 16)
                owner = containing_function(start)
                if owner is None:
                    dropped_labels.append(start)  # its owner was clamped; seeded again below
                    continue
                owner_end = ends[starts.index(owner)]
                if int(r["End"], 16) > owner_end:
                    r["End"] = f"0x{owner_end:08X}"
            w.writerow(r)

    # --- 3. Missing entry points ------------------------------------------------
    def is_candidate(addr):
        if addr & 3 or not in_code(addr):
            return False
        if containing_function(addr) is None:
            if addr in known_starts and addr not in dropped_labels:
                return False
            return word_at(addr) != 0 or word_at(addr - 4) == JR_RA  # not zero padding
        if addr in known_starts:
            return False
        return addr - 8 >= seg_base and word_at(addr - 8) == JR_RA

    found = {}
    for base, blob in data_blobs:  # pointers stored in data
        for off in range(0, len(blob) - 3, 4):
            value, = struct.unpack_from("<I", blob, off)
            if is_candidate(value):
                found.setdefault(value, f"data@0x{base + off:08X}")

    hi_parts = {}  # lui/addiu|ori address construction and J/JAL targets in code
    for lo, hi in code_ranges:
        for pc in range(lo, hi, 4):
            insn = word_at(pc)
            op, rs, rt, imm = insn >> 26, (insn >> 21) & 31, (insn >> 16) & 31, insn & 0xFFFF
            if op == 0x0F:  # lui
                hi_parts[rt] = imm << 16
                continue
            if op in (0x09, 0x0D) and rs in hi_parts:  # addiu / ori
                low = imm - 0x10000 if (op == 0x09 and imm & 0x8000) else imm
                value = (hi_parts[rs] + low) & 0xFFFFFFFF
                if is_candidate(value):
                    found.setdefault(value, f"code@0x{pc:08X}")
            if op in (0x02, 0x03):  # j / jal
                target = ((pc + 4) & 0xF0000000) | ((insn & 0x03FFFFFF) << 2)
                if containing_function(target) is None and is_candidate(target):
                    found.setdefault(target, f"jump@0x{pc:08X}")
            if op in (0x02, 0x03) or (op == 0 and (insn & 0x3F) in (0x08, 0x09)):
                hi_parts.clear()  # crude basic-block boundary
            elif op not in (0x2B, 0x3F, 0x1F, 0x23, 0x37):
                hi_parts.pop(rt, None)  # rt overwritten (stores do not write rt)

    for addr in dropped_labels:  # labels no function owns any more
        if in_code(addr):
            found.setdefault(addr, "ghidra-label")

    for lo, hi in code_ranges:  # the first instruction of every gap in the code
        cursor = lo
        for start, end in zip(starts + [hi], ends + [hi]):
            if end <= lo:
                continue
            gap = cursor
            while gap < min(start, hi) and word_at(gap) == 0:
                gap += 4
            if gap < start and gap < hi:
                found.setdefault(gap, "gap-start")
            cursor = max(cursor, min(end, hi))
            if cursor >= hi:
                break

    lines = [
        "# Generated by tools/prepare_function_map.py -- do not edit by hand.",
        f"# {len(found)} entry points Ghidra did not define (vtable / callback / tail-chunk targets).",
        "entry_points = [",
    ]
    lines += [f'  "0x{addr:08X}",  # {why}' for addr, why in sorted(found.items())]
    lines.append("]")
    if data_rows:
        lines += [
            "",
            "# The stretches of data in the executable segment, written into the function map",
            "# as functions to skip: the recompiler ends a function it makes for an entry point",
            "# at the next function's start, and these keep it out of the data.",
            "skip_data = [",
        ]
        lines += [f'  "{r["Name"]}@{r["Start"]}",' for r in data_rows]
        lines.append("]")
    out_path.write_bytes(("\n".join(lines) + "\n").encode())

    in_gap = sum(1 for a in found if containing_function(a) is None)
    print(f"code: {source or '.text'}; clamped {clamped} non-contiguous functions, dropped "
          f"{len(dropped_labels)} orphan labels -> {fixed_csv_path}")
    print(f"{len(found)} entry points ({in_gap} in gaps, {len(found) - in_gap} after jr $ra) -> {out_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
