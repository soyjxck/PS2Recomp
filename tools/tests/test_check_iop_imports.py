"""Check what check_iop_imports.py reads from modules and from ps2xIOP's source."""

import io
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import check_iop_imports  # noqa: E402

JR_RA = 0x03E00008


def import_table(library, numbers, version=0x0101):
    """An import table as a module's stubs hold it: magic, 0, version, name, then jr $ra + li $zero,<n>."""
    head = struct.pack("<IIHH8s", check_iop_imports.IMPORT_MAGIC, 0, version, 0,
                       library.encode().ljust(8, b"\0"))
    stubs = b"".join(struct.pack("<II", JR_RA, 0x24000000 | n) for n in numbers)
    return head + stubs + struct.pack("<II", 0, 0)


def export_table(library, entries=2, version=0x0101):
    head = struct.pack("<IIHH8s", check_iop_imports.EXPORT_MAGIC, 0, version, 0, library.encode().ljust(8, b"\0"))
    return head + b"".join(struct.pack("<I", 0x100 + 4 * i) for i in range(entries)) + struct.pack("<I", 0)


class ModuleTables(unittest.TestCase):
    def test_reads_imports_and_exports(self):
        data = b"\0" * 16 + import_table("thbase", [4, 6]) + export_table("mylib") + import_table("mylib", [5])
        imports, exports = check_iop_imports.module_tables(data)
        self.assertEqual(imports[("thbase", 0x0101)], [4, 6])
        self.assertEqual(imports[("mylib", 0x0101)], [5])
        self.assertEqual(exports, ["mylib"])


class KernelFunctions(unittest.TestCase):
    def test_reads_the_cases_of_each_dispatcher(self):
        known = check_iop_imports.kernel_functions()
        self.assertIn(4, known["thbase"])  # CreateThread
        self.assertIn(4, known["sysmem"])  # AllocSysMemory
        self.assertIn(6, known["cdvdman"])  # sceCdRead
        self.assertEqual(known["modload"], {13})


class Check(unittest.TestCase):
    def run_check(self, modules):
        with tempfile.TemporaryDirectory() as folder:
            files = []
            for name, data in modules.items():
                path = Path(folder) / name
                path.write_bytes(data)
                files.append(path)
            out = io.StringIO()
            known = {"thbase": {4, 6}}
            missing = check_iop_imports.check(files, known, out=out)
            return missing, out.getvalue()

    def test_a_number_the_kernel_lacks_is_named(self):
        missing, text = self.run_check({"A.IRX": import_table("thbase", [4, 99])})
        self.assertTrue(missing)
        self.assertIn("thbase 99", text)
        self.assertNotIn(" 4 ", text.split("thbase", 1)[1].split(":")[0] + " ")

    def test_a_library_another_module_exports_is_answered(self):
        missing, text = self.run_check({"A.IRX": import_table("mylib", [7]), "B.IRX": export_table("mylib")})
        self.assertFalse(missing)
        self.assertIn("every import is answered", text)

    def test_an_unknown_library_is_named(self):
        missing, text = self.run_check({"A.IRX": import_table("nolib", [4])})
        self.assertTrue(missing)
        self.assertIn("no module given exports it", text)


if __name__ == "__main__":
    unittest.main()
