#!/usr/bin/env python3
"""Rebuild/check the self-authored LX106 ROM bridges with an installed toolchain.

Run from any directory: python tests/esp/build_esp8266_rom.py
Use --update after changing the bridge source to update its checked-in bytes and
entry offsets. No silicon ROM or network access is required. Build products and
compiler/source provenance are written to build/esp8266-rom-bridge/.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[2]
BASE = 0x40010000
SOURCES = ["src/esp8266/esp8266_rom_i2c.S",
           "src/esp8266/esp8266_rom_calibration.c"]
HEADER = ROOT / "src/esp8266/esp8266_rom_phy.h"
ALIASES = {"MASK_READ": "read_mask", "MASK_WRITE": "write_mask",
           "RX_INIT": "chip_v5_rx_init", "TX_INIT": "chip_v5_tx_init",
           "PBUS_ENTER_DEBUG": "pbus_enter_debugmode",
           "PBUS_EXIT_DEBUG": "pbus_exit_debugmode",
           "PBUS_DEBUG": "pbus_debugmode"}


def elf_text_and_symbols(path):
    """Read ELF32 directly; no disassembler or third-party Python package needed."""
    data = path.read_bytes()

    def span(offset, size):
        if offset < 0 or size < 0 or offset + size > len(data):
            raise ValueError("ELF section extends beyond file")
        return data[offset:offset + size]

    def name(table, offset):
        if offset >= len(table) or b"\0" not in table[offset:]:
            raise ValueError("invalid ELF string offset")
        return table[offset:].split(b"\0", 1)[0].decode("ascii")

    if len(data) < 52 or data[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("expected a little-endian ELF32 image")
    header = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    if header[1] != 2 or header[2] != 94 or header[11] != 40:
        raise ValueError("expected an executable Xtensa ELF with standard sections")
    sections = [struct.unpack("<10I", span(header[6] + i * 40, 40))
                for i in range(header[12])]
    if header[13] >= len(sections):
        raise ValueError("invalid ELF section-name table")
    names_section = sections[header[13]]
    names = span(names_section[4], names_section[5])
    text = None
    symbols = {}
    for section in sections:
        section_name = name(names, section[0])
        if section_name == ".text":
            if section[3] != BASE or section[2] & 6 != 6:
                raise ValueError("bridge .text must be executable at 0x40010000")
            text = span(section[4], section[5])
        elif section[2] & 2 and section[5]:
            raise ValueError("unexpected allocated section: " + section_name)
        if section[1] != 2:
            continue
        if section[9] != 16 or section[5] % 16 or section[6] >= len(sections):
            raise ValueError("invalid ELF symbol table")
        strings_section = sections[section[6]]
        strings = span(strings_section[4], strings_section[5])
        for offset in range(section[4], section[4] + section[5], 16):
            symbol = struct.unpack("<IIIBBH", span(offset, 16))
            if symbol[3] >> 4 == 1 and symbol[5] != 0:
                symbols[name(strings, symbol[0])] = symbol[1]
    if not text:
        raise ValueError("ELF has no bridge code")
    return text, symbols


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--toolchain", type=Path,
                        default=Path.home() / ".platformio/packages/toolchain-xtensa",
                        help="installed PlatformIO LX106 toolchain directory")
    parser.add_argument("--update", action="store_true",
                        help="write generated code and offsets to esp8266_rom_phy.h")
    args = parser.parse_args()
    compiler = args.toolchain.resolve() / "bin" / (
        "xtensa-lx106-elf-gcc.exe" if os.name == "nt" else "xtensa-lx106-elf-gcc")
    output = ROOT / "build/esp8266-rom-bridge"
    output.mkdir(parents=True, exist_ok=True)
    elf = output / "bridge.elf"
    flags = ["-Os", "-std=gnu99", "-ffreestanding", "-fno-builtin",
             "-mtext-section-literals", "-nostdlib", "-Wl,-Ttext=0x40010000",
             "-Wl,--entry=read_mask"]
    version = subprocess.check_output([str(compiler), "--version"], text=True)
    subprocess.run([str(compiler), *flags, *SOURCES, "-o", str(elf)],
                   cwd=ROOT, check=True)
    code, symbols = elf_text_and_symbols(elf)
    (output / "bridge.bin").write_bytes(code)
    old = HEADER.read_text(encoding="utf-8")
    entries = {}

    def update_entry(match):
        constant = match[1]
        symbol = ALIASES.get(constant, constant.lower())
        if symbol not in symbols or not BASE <= symbols[symbol] < BASE + len(code):
            raise ValueError("missing/invalid bridge entry: " + symbol)
        offset = symbols[symbol] - BASE
        entries[constant] = {"symbol": symbol, "address": symbols[symbol]}
        return constant + "=BRIDGE_BASE+0x%xu" % offset

    new = re.sub(r"\b([A-Z][A-Z0-9_]+)=BRIDGE_BASE\+(?:0x[0-9a-fA-F]+|[0-9]+)u?",
                 update_entry, old)
    if not entries:
        raise ValueError("header contains no bridge entries")
    array = "\n" + "\n".join(
        "        " + ",".join("0x%02x" % b for b in code[i:i + 12]) + ","
        for i in range(0, len(code), 12)) + "\n    "
    new, count = re.subn(r"(?<=static const u8 code\[\]=\{)[\s\S]*?(?=\};)",
                        lambda _: array, new)
    if count != 1:
        raise ValueError("expected exactly one bridge byte array")
    provenance = {"compiler": str(compiler), "version": version.strip(),
                  "flags": flags, "sources": {
                      source: hashlib.sha256((ROOT / source).read_bytes()).hexdigest()
                      for source in SOURCES},
                  "size": len(code), "sha256": hashlib.sha256(code).hexdigest(),
                  "entries": entries}
    (output / "provenance.json").write_text(
        json.dumps(provenance, indent=2) + "\n", encoding="utf-8", newline="\n")
    # Compare semantics as well as formatting: old offsets can use decimal and
    # omit the unsigned suffix. --update canonicalizes both representations.
    old_code_match = re.search(r"static const u8 code\[\]=\{([\s\S]*?)\};", old)
    old_code = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})",
                                                 old_code_match[1]))
    old_entries = {k: BASE + int(v, 0) for k, v in re.findall(
        r"\b([A-Z][A-Z0-9_]+)=BRIDGE_BASE\+(0x[0-9a-fA-F]+|[0-9]+)u?", old)}
    matches = old_code == code and all(
        old_entries[key] == entry["address"] for key, entry in entries.items())
    if args.update:
        HEADER.write_bytes(new.encode("utf-8"))
    elif not matches:
        print("Bridge code/entry offsets differ; inspect the build products then use --update.",
              file=sys.stderr)
        return 1
    print("%s: %d bytes, %d entry points, SHA256 %s" % (
        "Updated" if args.update else "Verified", len(code), len(entries), provenance["sha256"]))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print("ROM bridge build failed: " + str(error), file=sys.stderr)
        sys.exit(2)
