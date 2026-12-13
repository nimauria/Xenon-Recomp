#!/usr/bin/env python3
"""Turn a run's frame dumps (BMP) into one PNG contact sheet, using only the
standard library, so a run can be looked at without opening the game.

    py tools/development/frames_sheet.py <frames folder> [--every N] [--columns C]
                                         [--width W] [--first I] [--count K] [--out sheet.png]

Frames are taken in file order, every Nth one, scaled to W pixels wide
(default 320) and laid out C to a row (default 4). Each tile is labelled by its
position in the listing in the console output, left to right, top to bottom.
"""
from __future__ import annotations

import argparse
import struct
import sys
import zlib
from pathlib import Path


def read_bmp(path: Path) -> tuple[int, int, bytes]:
    """(width, height, RGB rows top to bottom) of a 24- or 32-bit BMP."""
    data = path.read_bytes()
    if data[:2] != b"BM":
        raise ValueError(f"{path.name}: not a BMP")
    offset, = struct.unpack_from("<I", data, 10)
    width, height, _planes, bits, compression = struct.unpack_from("<iiHHI", data, 18)
    if bits not in (24, 32) or compression not in (0, 3):
        raise ValueError(f"{path.name}: unsupported BMP ({bits} bits, compression {compression})")
    bottom_up = height > 0
    height = abs(height)
    step = bits // 8
    stride = (width * step + 3) & ~3
    rows = []
    for y in range(height):
        row_at = offset + (height - 1 - y if bottom_up else y) * stride
        row = data[row_at:row_at + width * step]
        rgb = bytearray(width * 3)
        rgb[0::3] = row[2::step]
        rgb[1::3] = row[1::step]
        rgb[2::3] = row[0::step]
        rows.append(bytes(rgb))
    return width, height, b"".join(rows)


def scale(width: int, height: int, rgb: bytes, target_width: int) -> tuple[int, int, bytes]:
    factor = max(1, width // target_width)
    new_width, new_height = width // factor, height // factor
    out = bytearray()
    for y in range(new_height):
        base = y * factor * width * 3
        for x in range(new_width):
            at = base + x * factor * 3
            out += rgb[at:at + 3]
    return new_width, new_height, bytes(out)


def write_png(path: Path, width: int, height: int, rgb: bytes) -> None:
    def chunk(kind: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    raw = b"".join(b"\x00" + rgb[y * width * 3:(y + 1) * width * 3] for y in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder")
    parser.add_argument("--every", type=int, default=1)
    parser.add_argument("--columns", type=int, default=4)
    parser.add_argument("--width", type=int, default=320)
    parser.add_argument("--first", type=int, default=0)
    parser.add_argument("--count", type=int, default=16)
    parser.add_argument("--out", default="")
    args = parser.parse_args()

    def frame_number(path: Path) -> int:
        parts = path.stem.split("_")
        return int(parts[-1]) if parts[-1].isdigit() else 0
    files = sorted(Path(args.folder).glob("*.bmp"), key=lambda p: p.stat().st_mtime)[args.first::args.every][:args.count]
    if not files:
        print("no frames", file=sys.stderr)
        return 1
    tiles = [scale(*read_bmp(f), args.width) for f in files]
    tile_w, tile_h = max(t[0] for t in tiles), max(t[1] for t in tiles)
    rows = (len(tiles) + args.columns - 1) // args.columns
    sheet_w, sheet_h = tile_w * args.columns, tile_h * rows
    sheet = bytearray(sheet_w * sheet_h * 3)
    for index, (w, h, rgb) in enumerate(tiles):
        ox, oy = (index % args.columns) * tile_w, (index // args.columns) * tile_h
        for y in range(h):
            start = ((oy + y) * sheet_w + ox) * 3
            sheet[start:start + w * 3] = rgb[y * w * 3:(y + 1) * w * 3]
    out = Path(args.out) if args.out else Path(args.folder).parent / "sheet.png"
    write_png(out, sheet_w, sheet_h, bytes(sheet))
    print(f"{out} ({sheet_w}x{sheet_h}), tiles in order:")
    for index, f in enumerate(files):
        print(f"  {index:2}: {f.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
