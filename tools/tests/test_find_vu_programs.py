"""Check which VU1 programs find_vu_programs.py finds in an executable, and where it enters them."""

import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FINDER = ROOT / "tools" / "find_vu_programs.py"
COMPILER = ROOT / "tools" / "compile_vu_programs.py"

LOWER_NOP = 0x8000033C
UPPER_NOP = 0x000002FF
E_BIT = 1 << 30
BASE = 0x00100000  # where the executable's one segment is loaded
HEADER = 0x60  # and where it starts in the file


def run(*arguments):
    return subprocess.run([sys.executable, *map(str, arguments)], check=True, capture_output=True, text=True)


def add(destination):
    """The pair of ADD.xyzw into a given VF register."""
    return struct.pack("<2I", LOWER_NOP, (0xF << 21) | (3 << 16) | (2 << 11) | (destination << 6) | 0x28)


END = struct.pack("<4I", LOWER_NOP, UPPER_NOP | E_BIT, LOWER_NOP, UPPER_NOP)


def program(destination):
    """Four pairs: two ADDs into a register, then the end of the program."""
    return add(destination) * 2 + END


def table_program(destination):
    """A program for pair 0 that starts with a jump table of two branches."""
    branch = struct.pack("<4I", (0x20 << 25) | 3, UPPER_NOP, LOWER_NOP, UPPER_NOP)
    return branch + branch + program(destination)


def inline(code, first):
    """A DMA ret tag whose VIF codes, NOP and MPG, load the code that follows it."""
    code += bytes(-len(code) % 16)
    mpg = (0x4A << 24) | (len(code) // 8 << 16) | first
    return lambda at: struct.pack("<4I", (6 << 28) | len(code) // 16, 0, 0, mpg) + code


def behind_ref_tag(code, first):
    """A DMA ref tag, and after it the data it names: NOP, MPG and the code."""
    data = struct.pack("<2I", 0, (0x4A << 24) | (len(code) // 8 << 16) | first) + code
    data += bytes(-len(data) % 16)
    return lambda at: struct.pack("<4I", (3 << 28) | len(data) // 16, BASE + at + 16, 0, 0) + data


def executable(*parts):
    """An ELF with one loaded segment made of these parts."""
    data = b""
    for part in parts:
        data += part(len(data))
    header = bytearray(HEADER)
    header[:4] = b"\x7fELF"
    struct.pack_into("<I", header, 0x1C, 0x34)
    struct.pack_into("<2H", header, 0x2A, 32, 1)
    struct.pack_into("<8I", header, 0x34, 1, HEADER, BASE, BASE, len(data), len(data), 7, 16)
    return bytes(header) + data


class FindVuProgramsTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.game = self.root / "GAME.ELF"
        self.output = self.root / "found"

    def tearDown(self):
        self.directory.cleanup()

    def record(self, code, first, entries, name="a0", rest=()):
        """A recording of a program, with other code elsewhere in micro memory."""
        recording = self.root / f"recording-{name}"
        recording.mkdir()
        image = bytearray(16384)
        for other, pair in ((code, first), *rest):
            image[pair * 8:pair * 8 + len(other)] = other
        (recording / f"vu1-{name}.code").write_bytes(image)
        (recording / "entries.txt").write_text("".join(f"{name} {entry:x}\n" for entry in entries))
        return recording

    def find(self, *recordings):
        options = [option for recording in recordings for option in ("--recorded", recording)]
        return run(FINDER, "--game", self.game, "--output", self.output, *options).stdout

    def found(self):
        """Each image written, as its code and the entries listed for it."""
        entries = {}
        for line in (self.output / "entries.txt").read_text().splitlines():
            name, entry = line.split()
            entries.setdefault(name, []).append(int(entry, 16))
        return [((self.output / f"vu1-{name}.code").read_bytes(), listed) for name, listed in entries.items()]

    def test_programs_inline_and_behind_ref_tags_stand_alone_without_recordings(self):
        self.game.write_bytes(executable(inline(program(1), 16), lambda at: bytes(range(64)),
                                         behind_ref_tag(program(4), 16)))
        self.assertIn("2 upload packets in GAME.ELF, 0 recorded; 2 found", self.find())
        expected = []
        for destination in (1, 4):
            image = bytearray(16384)
            image[16 * 8:20 * 8] = program(destination)
            expected.append((bytes(image), [0x80]))
        self.assertEqual(self.found(), expected)
        # The directory compiles like a recording: one routine for each program.
        compiled = self.root / "compiled"
        run(COMPILER, "--output", compiled / "vu_programs.inc", "--shards", "2", self.output)
        routines = [line for line in (compiled / "vu_programs.inc").read_text().splitlines()
                    if line.startswith("{0x0080u")]
        self.assertEqual(len(routines), 2)

    def test_a_found_program_takes_a_recorded_ones_place_and_entries(self):
        # Entered at each of its pairs; the callee at pair 100 is not part of the upload.
        recording = self.record(program(1), 16, (0x80, 0x88, 0x90), rest=((program(2), 100),))
        self.game.write_bytes(executable(inline(program(1), 16), behind_ref_tag(program(4), 16)))
        self.assertIn("2 upload packets in GAME.ELF, 1 recorded; 1 found and 0 jump table entries added, "
                      "2 entries in 1 images", self.find(recording))
        image = bytearray(16384)
        image[16 * 8:20 * 8] = program(4)
        image[100 * 8:104 * 8] = program(2)
        # Where it is loaded, and where it has the recorded program's pair: not at its second ADD.
        self.assertEqual(self.found(), [(bytes(image), [0x80, 0x90])])

    def test_a_program_loaded_elsewhere_stands_alone(self):
        recording = self.record(program(1), 16, (0x80,))
        self.game.write_bytes(executable(inline(program(1), 16), behind_ref_tag(program(4), 512)))
        self.find(recording)
        image = bytearray(16384)
        image[512 * 8:516 * 8] = program(4)
        self.assertEqual(self.found(), [(bytes(image), [0x1000])])

    def test_a_jump_table_gives_the_entries_no_run_took(self):
        recorded = table_program(1)
        recording = self.record(recorded, 0, (0,))
        self.game.write_bytes(executable(inline(recorded, 0), behind_ref_tag(table_program(4), 0)))
        self.assertIn("1 found and 1 jump table entries added, 3 entries in 2 images", self.find(recording))
        images = [bytearray(16384), bytearray(16384)]
        images[0][:len(recorded)] = recorded
        images[1][:len(recorded)] = table_program(4)
        self.assertEqual(self.found(), [(bytes(images[0]), [0x10]), (bytes(images[1]), [0, 0x10])])

    def test_a_program_held_twice_is_found_once(self):
        self.game.write_bytes(executable(behind_ref_tag(program(4), 16), behind_ref_tag(program(4), 16)))
        self.assertIn("1 upload packets in GAME.ELF, 0 recorded; 1 found", self.find())
        self.assertEqual(len(self.found()), 1)

    def test_a_file_that_is_no_executable_gives_its_inline_packets(self):
        # A ref tag's address means nothing without the segments of an ELF.
        game = executable(inline(program(1), 16), behind_ref_tag(program(4), 16))
        self.game.write_bytes(b"GAME" + game[4:])
        self.assertIn("1 upload packets in GAME.ELF, 0 recorded; 1 found", self.find())

    def test_a_second_run_leaves_the_files_alone(self):
        self.game.write_bytes(executable(inline(program(1), 16), behind_ref_tag(program(4), 16)))
        self.find()
        files = sorted(self.output.iterdir())
        self.assertEqual(len(files), 4)
        for path in files:
            os.utime(path, (1_000_000_000, 1_000_000_000))
        self.find()
        self.assertEqual([path.stat().st_mtime for path in sorted(self.output.iterdir())], [1_000_000_000] * 4)

    def test_a_program_recorded_since_is_dropped(self):
        self.game.write_bytes(executable(inline(program(1), 16), behind_ref_tag(program(4), 16)))
        self.find()
        self.assertEqual(len(self.found()), 2)
        self.find(self.record(program(1), 16, (0x80,)))
        image = bytearray(16384)
        image[16 * 8:20 * 8] = program(4)
        self.assertEqual(self.found(), [(bytes(image), [0x80])])
        self.assertEqual(len(list(self.output.glob("vu1-*.code"))), 1)

    def test_a_recording_is_not_written_over(self):
        recording = self.record(program(1), 16, (0x80,))
        before = {path.name: path.read_bytes() for path in recording.iterdir()}
        self.game.write_bytes(executable(behind_ref_tag(program(4), 16)))
        for options in ((), ("--recorded", recording)):
            with self.subTest(options=len(options)):
                with self.assertRaises(subprocess.CalledProcessError):
                    run(FINDER, "--game", self.game, "--output", recording, *options)
                self.assertEqual({path.name: path.read_bytes() for path in recording.iterdir()}, before)


if __name__ == "__main__":
    unittest.main()
