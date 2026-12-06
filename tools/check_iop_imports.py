#!/usr/bin/env python3
"""Say which of a game's IOP modules call into the IOP's kernel where the fork has nothing.

usage: tools/check_iop_imports.py <the game's MODULE folder, or .irx files>... [--all]

A game's IRX modules run as they are on the fork's IOP interpreter
(ps2xIOP), and every function they import from a library is one of three:

  - the kernel's (sysmem, thbase, intrman, sifcmd, cdvdman ...): answered
    by ps2xIOP's own code, a switch on the function's number in each
    library's dispatcher (ps2xIOP/src/emulator), read here from the source;
  - another module's (libsd from LIBSD.IRX, sksound from SKSOUND.IRX ...):
    found through that module's export table once it is loaded, so it is
    there when the module that exports it is among those given;
  - neither: the call does nothing, returns 0, and the log says
    "[IOP] unhandled import <library>:<number>".

This lists the calls of the third kind for each module, from the modules'
import tables, before the game is ever run. --all also lists what each
module imports and from where. The exit status is 1 when something is
missing, else 0.

What it cannot see: a case that is there but does too little, a library a
module finds by a name built at run time, or a module the game loads from
memory (sceSifLoadModuleBuffer) rather than from the folder.
"""
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EMULATOR = ROOT / "ps2xIOP" / "src" / "emulator"

IMPORT_MAGIC = 0x41E00000
EXPORT_MAGIC = 0x41C00000
JR_RA = 0x03E00008

# The kernel's libraries and where ps2xIOP answers them: the file and the
# start of the dispatcher's definition (its first match in the file).
DISPATCHERS = {
    "sysmem": ("imports/iop_sysmem.cpp", "bool IopSysmem::dispatchImport("),
    "cdvdman": ("imports/iop_cdvd.cpp", "bool dispatchImport("),
    "loadcore": ("imports/iop_loadcore.cpp", "bool IopLoadcore::dispatchImport("),
    "thbase": ("core/iop_kernel.cpp", "bool IopKernel::dispatchThreadImport("),
    "threadman": ("core/iop_kernel.cpp", "bool IopKernel::dispatchThreadImport("),
    "thsemap": ("core/iop_kernel.cpp", "bool IopKernel::dispatchSemaphoreImport("),
    "thevent": ("core/iop_kernel.cpp", "bool IopKernel::dispatchEventImport("),
    "sifcmd": ("services/iop_rpc.cpp", "bool IopRpcBridge::dispatchSifCmdImport("),
    "sifman": ("services/iop_rpc.cpp", "bool IopRpcBridge::dispatchSifManImport("),
    "intrman": ("imports/iop_intrman.cpp", "bool IopIntrman::dispatchImport("),
    "ioman": ("imports/iop_ioman.cpp", "bool IopIoman::dispatchImport("),
    "vblank": ("imports/iop_vblank.cpp", "bool IopVblank::dispatchImport("),
    "timrman": ("imports/iop_timrman.cpp", "bool IopTimrman::dispatchImport("),
    "stdio": ("imports/iop_stdio.cpp", "bool IopStdio::dispatchImport("),
    "sysclib": ("imports/iop_sysclib.cpp", "bool IopSysclib::dispatchImport("),
    "heaplib": ("imports/iop_heaplib.cpp", "bool IopHeaplib::dispatchImport("),
}
# Answered in iop_emulator.cpp itself, without a dispatcher of their own.
INLINE = {
    "secrman": {4, 5},  # SecrSetMcCommandHandler, SecrSetMcDevIDHandler
    "modload": {13},  # SetCheckKelfPathCallback
}
EVERY_FUNCTION = {"dmacman"}  # every call answered 0


def function_body(text, signature):
    """The text between the braces of the first definition that starts with `signature`."""
    at = text.find(signature)
    if at < 0:
        return None
    open_at = text.find("{", at)
    depth = 0
    for i in range(open_at, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[open_at:i + 1]
    return None


def kernel_functions(emulator=EMULATOR):
    """{library: set of function numbers ps2xIOP answers}, from the source."""
    known = {}
    for library, (name, signature) in DISPATCHERS.items():
        path = emulator / name
        body = function_body(path.read_text(encoding="utf-8"), signature) if path.exists() else None
        if body is None:
            raise SystemExit(f"check_iop_imports: no {signature} in {path}: the table at the top needs updating")
        known[library] = {int(n) for n in re.findall(r"\bcase\s+(\d+)\s*:", body)}
    for library, numbers in INLINE.items():
        known[library] = set(numbers)
    return known


def module_tables(data):
    """(imports {(library, version): [numbers]}, exports [library]) of an IRX file's bytes."""
    imports, exports = {}, []
    for at in range(0, len(data) - 24, 4):
        word, = struct.unpack_from("<I", data, at)
        if word not in (IMPORT_MAGIC, EXPORT_MAGIC):
            continue
        version, = struct.unpack_from("<H", data, at + 8)
        raw = data[at + 12:at + 20].split(b"\0")[0]
        if not raw or not all(32 < c < 127 for c in raw):
            continue
        library = raw.decode("ascii")
        if word == EXPORT_MAGIC:
            exports.append(library)
            continue
        numbers = []
        stub = at + 20
        while stub + 8 <= len(data):
            first, second = struct.unpack_from("<II", data, stub)
            if first != JR_RA or (second & 0xFFFF0000) != 0x24000000:
                break
            numbers.append(second & 0xFFFF)
            stub += 8
        if numbers:
            imports.setdefault((library, version), []).extend(numbers)
    return imports, exports


def modules_of(arguments):
    files = []
    for argument in arguments:
        path = Path(argument)
        if path.is_dir():
            files += sorted(p for p in path.iterdir() if p.suffix.lower() == ".irx")
        else:
            files.append(path)
    return files


def check(files, known, show_all=False, out=sys.stdout):
    tables = {f: module_tables(f.read_bytes()) for f in files}
    exported = {}
    for f, (_, exports) in tables.items():
        for library in exports:
            exported.setdefault(library.lower(), f.name)
    missing_any = False
    for f, (imports, _) in tables.items():
        lines = []
        for (library, version), numbers in sorted(imports.items()):
            key = library.lower()
            numbers = sorted(set(numbers))
            if key in exported:
                if show_all:
                    lines.append(f"  {library} {numbers}: from {exported[key]}")
                continue
            if key in EVERY_FUNCTION:
                if show_all:
                    lines.append(f"  {library} {numbers}: the fork's IOP (every call answered 0)")
                continue
            have = known.get(key)
            lacking = [n for n in numbers if have is None or n not in have]
            if lacking:
                missing_any = True
                where = "no module given exports it and the fork's IOP has no such library" if have is None \
                    else "not in the fork's IOP"
                lines.append(f"  {library} {' '.join(map(str, lacking))}: {where} (the call returns 0)")
            elif show_all:
                lines.append(f"  {library} {numbers}: the fork's IOP")
        if lines:
            print(f.name, file=out)
            for line in lines:
                print(line, file=out)
    if not missing_any:
        print("every import is answered", file=out)
    return missing_any


def main(argv):
    show_all = "--all" in argv
    arguments = [a for a in argv if a != "--all"]
    if not arguments:
        print(__doc__)
        return 2
    files = modules_of(arguments)
    if not files:
        print("check_iop_imports: no .irx files there", file=sys.stderr)
        return 2
    return 1 if check(files, kernel_functions(), show_all) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
