"""Check prepare_function_map.py on a small executable of one segment, code and data together."""

import struct
import subprocess
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools" / "prepare_function_map.py"
BASE = 0x00100000
HEADER = 0x60
JR_RA = 0x03E00008
NOP = 0


def elf(segment):
    """An ELF of one loadable, executable segment at BASE, with no section headers."""
    head = bytearray(HEADER)
    head[0:4] = b"\x7fELF"
    struct.pack_into("<I", head, 0x1C, 0x34)  # e_phoff
    struct.pack_into("<HH", head, 0x2A, 32, 1)  # e_phentsize, e_phnum
    struct.pack_into("<8I", head, 0x34, 1, HEADER, BASE, BASE, len(segment), len(segment), 7, 0x10)
    return bytes(head) + segment


def words(*values):
    return b"".join(struct.pack("<I", v) for v in values)


class OneSegment(unittest.TestCase):
    def run_tool(self, segment, functions, *options):
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder)
            (folder / "game.elf").write_bytes(elf(segment))
            with (folder / "functions.csv").open("w") as f:
                f.write("Name,Start,End,Size\n")
                for name, start, end in functions:
                    f.write(f"{name},0x{start:08X},0x{end:08X},{end - start}\n")
            subprocess.run([sys.executable, TOOL, folder / "game.elf", folder / "functions.csv",
                            folder / "entry_points.toml", folder / "fixed.csv", *options],
                           check=True, capture_output=True, text=True)
            entries = tomllib.loads((folder / "entry_points.toml").read_text())
            fixed = (folder / "fixed.csv").read_text()
            return entries, fixed

    def segment(self):
        # 0x00: a function (jr $ra; nop), 0x08: a second one nobody calls by
        # jal, 0x10: data holding a pointer to the second, then data that
        # would decode as anything.
        code = words(JR_RA, NOP, JR_RA, NOP)
        data = words(BASE + 0x08, 0x12345678, 0xDEADBEEF, 0)
        return code + data

    def test_the_given_ranges_split_code_from_data(self):
        entries, fixed = self.run_tool(self.segment(), [("FUN_first", BASE, BASE + 8)],
                                       "--code-range", f"0x{BASE:X}-0x{BASE + 0x10:X}")
        self.assertIn(f"0x{BASE + 8:08X}", entries["entry_points"])  # found through the pointer in data
        self.assertEqual(entries["skip_data"], [f"data_{BASE + 0x10:08x}@0x{BASE + 0x10:08X}"])
        self.assertIn(f"data_{BASE + 0x10:08x},0x{BASE + 0x10:08X},0x{BASE + 0x20:08X}", fixed)

    def test_ranges_are_read_from_the_map_when_none_are_given(self):
        entries, _ = self.run_tool(self.segment(), [("FUN_first", BASE, BASE + 8), ("FUN_second", BASE + 8, BASE + 0x10)])
        self.assertEqual(entries["skip_data"], [f"data_{BASE + 0x10:08x}@0x{BASE + 0x10:08X}"])
        self.assertNotIn(f"0x{BASE + 0x14:08X}", entries["entry_points"])  # nothing seeded in the data


if __name__ == "__main__":
    unittest.main()
