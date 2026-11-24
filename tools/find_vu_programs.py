#!/usr/bin/env python3
"""Find the VU1 microprograms in a game's executable that no recording holds.

A PS2_VU_PROGRAM_PROFILE recording only holds the programs that ran while it
was made, and a part of the game nobody recorded runs its programs on the
interpreter, several times slower. A game that keeps its VU1 code in its
executable has it there as DMA packets that upload it with VIF MPG commands:
inline behind a tag such as cnt, or behind a ref tag whose data is the MPG and
the code. This writes every such packet no recording holds as a profile
directory, in the layout PS2_VU_PROGRAM_PROFILE records, to be compiled with
the recordings (PS2X_VU_PROGRAM_PROFILES).

Each found program goes into a recorded image in place of a sibling loaded at
the same address (the rest of micro memory as it was recorded, for the calls
that leave the program), and is entered where the siblings were whenever both
have the same pair there, at the branches of the jump table a program loaded
at 0 starts with, or else where it is loaded. The same jump table entries are
added to recorded images where no run took them. Without recordings every
program stands alone, entered at those places.

Where a found program is entered is worked out, not seen: a program the game
enters somewhere else runs on the interpreter there as before, until that is
recorded. The output is game code, like the recordings; keep it local.

usage: find_vu_programs.py --game <executable> --output <directory>
                           [--recorded <profile directory> ...]
"""

import argparse
import importlib.util
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location("vu_program_manifest", HERE / "vu_program_manifest.py")
manifest = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(manifest)
PAIRS = manifest.PAIRS
CODE_SIZE = manifest.CODE_SIZE
B = 0x20  # lower opcode of an unconditional branch
# Says that an output directory is this tool's own, to be written anew.
MARK = "found.txt"


def segments(elf):
    """(file offset, address, size) of each loaded segment; none if this is not an ELF."""
    if elf[:4] != b"\x7fELF":
        return []
    phoff, = struct.unpack_from("<I", elf, 0x1C)
    phsize, phnum = struct.unpack_from("<HH", elf, 0x2A)
    found = []
    for index in range(phnum):
        kind, offset, address, _, size = struct.unpack_from("<5I", elf, phoff + index * phsize)
        if kind == 1:
            found.append((offset, address, size))
    return found


def mpg_uploads(elf, start, end):
    """The MPG uploads of a VIF stream of NOPs and MPGs, or None if it is something else."""
    if end > len(elf):
        return None
    uploads, position = [], start
    while position < end:
        code, = struct.unpack_from("<I", elf, position)
        position += 4
        command = (code >> 24) & 0x7F
        if command == 0x4A:
            count, first = (code >> 16) & 0xFF or 256, code & 0xFFFF
            if position + count * 8 > end or first + count > PAIRS:
                return None
            uploads.append((position, first, count))
            position += count * 8
        elif command not in manifest.ONE_WORD_VIF or (command == 0 and code):
            return None
    return uploads


def packets_in(elf):
    """Each upload packet as ((code bytes, first pair, pairs), ...), the inline ones first."""
    found = list(manifest.uploads_in(elf))
    loaded = segments(elf)
    seen = set()
    # A ref tag only has the address of its data, which the segments place in the file.
    for tag in range(0, len(elf) - 15, 16) if loaded else ():
        word, address = struct.unpack_from("<II", elf, tag)
        if (word >> 28) & 7 != 3 or not word & 0xFFFF:
            continue
        address &= 0x0FFFFFFF
        offset = next((o + address - a for o, a, s in loaded if a <= address < a + s), None)
        if offset is None or offset in seen:
            continue
        uploads = mpg_uploads(elf, offset, offset + (word & 0xFFFF) * 16)
        if uploads:
            seen.add(offset)
            found.append(uploads)
    # A program the executable holds twice is one program.
    return list(dict.fromkeys(tuple((elf[o:o + c * 8], f, c) for o, f, c in packet) for packet in found))


def load_recorded(directories):
    images, entries = {}, {}
    for directory in directories:
        listing = directory / "entries.txt"
        if not listing.is_file():
            continue
        for line in listing.read_text().splitlines():
            fields = line.split()
            if len(fields) != 2:
                continue
            name, pc = fields[0], int(fields[1], 16) // 8
            if name not in images:
                images[name] = (directory / f"vu1-{name}.code").read_bytes()
            entries.setdefault(name, set()).add(pc)
    return images, entries


def holds(code, packet):
    return all(code[f * 8:(f + c) * 8] == chunk for chunk, f, c in packet)


def inside(pc, packet):
    return any(f <= pc < f + c for _, f, c in packet)


def table_entries(code, packet):
    """The branches among the first six pairs of a program loaded at 0."""
    if packet[0][1] != 0:
        return set()
    return {pc for pc in range(6)
            if inside(pc, packet) and struct.unpack_from("<I", code, pc * 8)[0] >> 25 == B}


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--game", type=Path, required=True, help="the game's executable")
    parser.add_argument("--output", type=Path, required=True,
                        help="the profile directory to write; one this wrote before is written anew")
    parser.add_argument("--recorded", type=Path, action="append", default=[],
                        help="a recorded profile directory (repeatable)")
    args = parser.parse_args()
    if args.output.resolve() in [directory.resolve() for directory in args.recorded]:
        parser.error("--output must not be a recorded profile")
    # A recording looks the same and is not made again by running this.
    if (args.output / "entries.txt").exists() and not (args.output / MARK).is_file():
        parser.error(f"{args.output} holds a profile this did not write (no {MARK}); give another directory")

    packets = packets_in(args.game.read_bytes())
    images, entries = load_recorded(args.recorded)
    held, siblings = set(), {}
    for index, packet in enumerate(packets):
        for name in sorted(images):
            if holds(images[name], packet):
                held.add(index)
                siblings.setdefault(packet[0][1], []).append((name, packet))

    profile = {}

    def add(code, pcs):
        name = f"{manifest.fnv(code):016x}"
        profile.setdefault(name, (bytes(code), set()))[1].update(pcs)

    added = 0
    for name in sorted(images):
        code = images[name]
        new = set()
        for packet in packets:
            if holds(code, packet):
                new |= table_entries(code, packet)
        new -= entries[name]
        if new:
            added += len(new)
            add(code, new)

    found = 0
    for index, packet in enumerate(packets):
        if index in held:
            continue
        first = packet[0][1]
        family = siblings.get(first, [])
        code = bytearray(images[family[0][0]] if family else bytes(CODE_SIZE))
        if family:
            for _, f, c in family[0][1]:
                code[f * 8:(f + c) * 8] = bytes(c * 8)
        for chunk, f, c in packet:
            code[f * 8:(f + c) * 8] = chunk
        # A sibling's entry counts where both programs have the same pair:
        # programs of one kind share their entry code, others start elsewhere.
        pcs = {pc for name, sibling in family for pc in entries[name]
               if inside(pc, sibling) and inside(pc, packet)
               and (pc == first or images[name][pc * 8:pc * 8 + 8] == code[pc * 8:pc * 8 + 8])}
        pcs |= table_entries(code, packet) or ({first} if not pcs else set())
        add(code, pcs)
        found += 1

    # A file that would not change is left alone, so that a run that finds
    # the same programs does not make the build compile them again.
    def write(path, data):
        if not path.is_file() or path.read_bytes() != data:
            path.write_bytes(data)

    lines = [f"{name} {pc * 8:x}" for name, (_, pcs) in profile.items() for pc in sorted(pcs)]
    args.output.mkdir(parents=True, exist_ok=True)
    write(args.output / MARK, b"Written by find_vu_programs.py, and written anew by every run of it.\n")
    for old in args.output.glob("vu1-*.code"):
        if old.stem[4:] not in profile:
            old.unlink()
    for name, (code, _) in profile.items():
        write(args.output / f"vu1-{name}.code", code)
    write(args.output / "entries.txt", "".join(line + "\n" for line in lines).encode())
    print(f"find_vu_programs: {len(packets)} upload packets in {args.game.name}, {len(held)} recorded; "
          f"{found} found and {added} jump table entries added, {len(lines)} entries in {len(profile)} images")


if __name__ == "__main__":
    main()
