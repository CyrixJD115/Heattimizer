#!/usr/bin/env python3
"""Static checks on the built dxgi.dll. Runs on the host; needs no Wine.

  python3 tests/check_binary.py build/mingw-release/dist/dxgi.dll

Verifies what "a correct proxy" means before anything is executed:
  * exactly the exports of src/proxy/dxgi_exports.h, no more and no less;
  * every export is a bare `jmp [rip+disp32]` through a pointer in data;
  * only Windows system DLLs are imported (nothing has to ship beside the DLL);
  * x64, ASLR + DEP, Heattimizer's marker and version resource are present.
"""
import argparse
import pathlib
import re
import struct
import sys

# Anything Heattimizer may import. Everything else (libstdc++, libgcc, a MinHook
# DLL, ... ) would be a file that has to sit next to the game exe.
ALLOWED_IMPORTS = {
    "kernel32.dll", "ntdll.dll", "user32.dll", "advapi32.dll", "version.dll",
    "msvcrt.dll", "ucrtbase.dll",
}
ALLOWED_IMPORT_PREFIXES = ("api-ms-win-crt-",)
IMAGE_SCN_MEM_EXECUTE = 0x20000000


class Pe:
    def __init__(self, data):
        self.data = data
        if data[:2] != b"MZ":
            raise ValueError("not an MZ image")
        pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
        if data[pe_offset:pe_offset + 4] != b"PE\0\0":
            raise ValueError("no PE signature")
        coff = pe_offset + 4
        (self.machine, section_count, _timestamp, _symbols, _symbol_count,
         optional_size, self.characteristics) = struct.unpack_from("<HHIIIHH", data, coff)
        optional = coff + 20
        self.magic = struct.unpack_from("<H", data, optional)[0]
        self.dll_characteristics = struct.unpack_from("<H", data, optional + 70)[0]
        self.image_base = struct.unpack_from("<Q", data, optional + 24)[0]
        directory_count = struct.unpack_from("<I", data, optional + 108)[0]
        self.directories = [
            struct.unpack_from("<II", data, optional + 112 + 8 * i) for i in range(directory_count)
        ]
        self.sections = []
        table = optional + optional_size
        for i in range(section_count):
            at = table + 40 * i
            name = data[at:at + 8].rstrip(b"\0").decode("ascii", "replace")
            virtual_size, rva, raw_size, raw_pointer = struct.unpack_from("<IIII", data, at + 8)
            section_flags = struct.unpack_from("<I", data, at + 36)[0]
            self.sections.append((name, rva, virtual_size or raw_size, raw_pointer, section_flags))

    def offset(self, rva):
        """File offset of an RVA."""
        for _name, base, size, raw_pointer, _flags in self.sections:
            if base <= rva < base + size:
                return raw_pointer + (rva - base)
        raise ValueError(f"RVA 0x{rva:x} is outside every section")

    def is_executable(self, rva):
        for _name, base, size, _raw, flags in self.sections:
            if base <= rva < base + size:
                return bool(flags & IMAGE_SCN_MEM_EXECUTE)
        return False

    def cstring(self, rva):
        at = self.offset(rva)
        return self.data[at:self.data.index(b"\0", at)].decode("ascii", "replace")

    def exports(self):
        rva, size = self.directories[0]
        if not rva:
            return {}
        at = self.offset(rva)
        (_flags, _timestamp, _major, _minor, _name, _base, function_count, name_count,
         functions, names, ordinals) = struct.unpack_from("<IIHHIIIIIII", self.data, at)
        del size
        result = {}
        for i in range(name_count):
            name_rva = struct.unpack_from("<I", self.data, self.offset(names) + 4 * i)[0]
            ordinal = struct.unpack_from("<H", self.data, self.offset(ordinals) + 2 * i)[0]
            function_rva = struct.unpack_from("<I", self.data, self.offset(functions) + 4 * ordinal)[0]
            result[self.cstring(name_rva)] = function_rva
        return result

    def imports(self):
        rva, _size = self.directories[1]
        result = {}
        if not rva:
            return result
        at = self.offset(rva)
        while True:
            lookup, _timestamp, _chain, name_rva, thunk = struct.unpack_from("<IIIII", self.data, at)
            if not (lookup or name_rva or thunk):
                break
            dll = self.cstring(name_rva)
            names = []
            table = self.offset(lookup or thunk)
            while True:
                entry = struct.unpack_from("<Q", self.data, table)[0]
                if not entry:
                    break
                names.append(f"#{entry & 0xFFFF}" if entry >> 63 else self.cstring(entry & 0x7FFFFFFF)[2:])
                table += 8
            result[dll] = names
            at += 20
        return result


def expected_exports():
    text = (pathlib.Path(__file__).resolve().parent.parent / "src" / "proxy" / "dxgi_exports.h").read_text()
    names = []
    for line in text.split("#define HT_DXGI_EXPORTS(X)", 1)[1].splitlines()[1:]:
        match = re.match(r"\s*X\((\w+)\)", line)
        if not match:
            break  # first line after the macro body
        names.append(match.group(1))
    return names


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("dll", type=pathlib.Path)
    args = parser.parse_args()

    failures = []

    def check(condition, message):
        print(("PASS " if condition else "FAIL ") + message)
        if not condition:
            failures.append(message)

    pe = Pe(args.dll.read_bytes())
    check(pe.machine == 0x8664 and pe.magic == 0x20B, f"x64 PE32+ image (machine=0x{pe.machine:x})")
    check(bool(pe.characteristics & 0x2000), "DLL, not an executable")
    check(bool(pe.dll_characteristics & 0x0040) and bool(pe.dll_characteristics & 0x0100),
          f"ASLR and DEP enabled (DllCharacteristics=0x{pe.dll_characteristics:04x})")

    exports = pe.exports()
    expected = expected_exports()
    check(sorted(exports) == sorted(expected),
          f"exports are exactly the {len(expected)} names of dxgi_exports.h"
          + ("" if sorted(exports) == sorted(expected)
             else f" (extra: {sorted(set(exports) - set(expected))}, "
                  f"missing: {sorted(set(expected) - set(exports))})"))

    thunks = 0
    for name, rva in sorted(exports.items()):
        at = pe.offset(rva)
        if pe.data[at:at + 2] == b"\xff\x25":
            displacement = struct.unpack_from("<i", pe.data, at + 2)[0]
            slot = rva + 6 + displacement
            if not pe.is_executable(slot):
                thunks += 1
    check(thunks == len(exports), f"every export is a 6-byte jmp through a data pointer ({thunks}/{len(exports)})")

    imports = pe.imports()
    bad = sorted(dll for dll in imports
                 if dll.lower() not in ALLOWED_IMPORTS
                 and not dll.lower().startswith(ALLOWED_IMPORT_PREFIXES))
    check(not bad, "imports only Windows system DLLs"
          + (f" - unexpected: {bad}" if bad else f" ({', '.join(sorted(imports))})"))
    check(not any("libstdc" in name or "libgcc" in name or "minhook" in name.lower()
                  for dll in imports for name in imports[dll]),
          "no runtime-library helper DLL functions")

    check(b"HEATTIMIZER_PROXY_MARKER/" in pe.data, "Heattimizer marker string present")
    check(b"Heattimizer (dxgi.dll proxy for Need for Speed Heat)" in pe.data.replace(b"\0", b""),
          "version resource identifies the file")

    if failures:
        print(f"\n{len(failures)} check(s) FAILED")
        return 1
    print(f"\nall checks passed: {args.dll} ({args.dll.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
