"""The .text section of a PE32+ image (test-only), read with the standard library.

The F1c host-stack tests disassemble a linked driver's code. They need three facts of the image: its preferred
base, the .text section's RVA and the section's bytes as stored in the file. This module reads exactly those from
the headers (Microsoft PE/COFF specification: DOS header e_lfanew, "PE\0\0", COFF file header, optional header
PE32+ with ImageBase at +24, the section table of 40-byte rows), so the tests need no third-party PE package.
A file that is not such an image is refused with what is wrong; nothing is guessed.
"""
from __future__ import annotations

import struct
from pathlib import Path
from typing import NamedTuple

PE32_PLUS = 0x20B
SECTION_ROW = 40


class TextSection(NamedTuple):
    image_base: int        # optional header ImageBase (the address the map's "Rva+Base" column is based on)
    virtual_address: int   # the section's RVA
    data: bytes            # SizeOfRawData bytes from PointerToRawData (file content, padding included)


class PeError(ValueError):
    pass


def text_section(path: Path, name: bytes = b".text") -> TextSection:
    image = Path(path).read_bytes()

    def need(offset: int, size: int, what: str) -> None:
        if offset < 0 or offset + size > len(image):
            raise PeError(f"{path}: {what} at 0x{offset:x}+{size} is outside the file ({len(image)} bytes)")

    need(0, 0x40, "the DOS header")
    if image[:2] != b"MZ":
        raise PeError(f"{path}: not a PE image (no MZ signature)")
    pe = struct.unpack_from("<I", image, 0x3C)[0]
    need(pe, 24, "the PE signature and COFF header")
    if image[pe:pe + 4] != b"PE\0\0":
        raise PeError(f"{path}: not a PE image (no PE signature at e_lfanew 0x{pe:x})")
    sections, optional_size = struct.unpack_from("<H", image, pe + 6)[0], struct.unpack_from("<H", image, pe + 20)[0]
    optional = pe + 24
    need(optional, optional_size, "the optional header")
    if optional_size < 32 or struct.unpack_from("<H", image, optional)[0] != PE32_PLUS:
        raise PeError(f"{path}: not a PE32+ (x64) image")
    image_base = struct.unpack_from("<Q", image, optional + 24)[0]
    table = optional + optional_size
    need(table, sections * SECTION_ROW, "the section table")
    for index in range(sections):
        row = table + index * SECTION_ROW
        if image[row:row + 8].rstrip(b"\0") != name:
            continue
        virtual_address, raw_size, raw_offset = struct.unpack_from("<III", image, row + 12)
        need(raw_offset, raw_size, f"the {name.decode()} section's data")
        return TextSection(image_base, virtual_address, image[raw_offset:raw_offset + raw_size])
    raise PeError(f"{path}: no {name.decode()} section among {sections}")
