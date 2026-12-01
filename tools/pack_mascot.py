#!/usr/bin/env python3
"""Pack mascot frames into the device's mascot.bin (see src/sprite_sheet.cpp).

    python3 tools/pack_mascot.py <art-dir> [out.bin]
    python3 tools/pack_mascot.py --boot <art-dir> [boot.bin]

The mascot (format version 3): <art-dir>/frames/<action>/*.png, one folder per
action, named in lower case (a-z, 0-9, _; at most 15 characters).  The firmware
asks for actions by name (ui_mascot.cpp: each role, such as listening or
talking, names the actions it can use, best first), so any set of actions
works; at most 32 actions of at most 8 frames, each 32x32 RGBA.  Optional
<art-dir>/animation.json: states.<action>.durations_ms (default 200) and
states.<action>.loop (default true; false plays the action once and goes back).
Actions are packed in animation.json's order, then the other folders by name.

--boot packs the boot screen's states (enter_left, enter_right, enter_top,
enter_bottom: the mascot entering from that side, played once; wait: the loop
while the device boots) into format version 2: fixed state order, plus each
frame's offset from where the mascot lands (animation.json
states.<state>.offsets_px, [dx, dy] in art pixels, -128..127).  The art lives
in assets/boot.

Fully transparent pixels become palette index 0; every other pixel must be
opaque; at most 63 colours in a file.

The art lives in assets/mascot (fan art, not under the MIT license; see its
NOTICE.md).  `make mascot-upload` packs it and copies it to the card, or by hand:

    curl -F "file=@mascot.bin" "$VAT_DEVICE/api/upload?path=/vat/assets/mascot.bin"
"""
from __future__ import annotations

import json
import re
import struct
import sys
from pathlib import Path

from PIL import Image

BOOT_STATES = ["enter_left", "enter_right", "enter_top", "enter_bottom", "wait"]
SIZE = 32
MAX_FRAMES = 8
MAX_COLORS = 64
MAX_ACTIONS = 32
DEFAULT_MS = 200
NAME = re.compile(r"^[a-z0-9_]{1,15}$")


def rgb565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


class Palette:
    def __init__(self) -> None:
        self.colors = [0]  # index 0: transparent
        self.index: dict[int, int] = {}

    def frame(self, path: Path) -> bytes:
        image = Image.open(path).convert("RGBA")
        if image.size != (SIZE, SIZE):
            raise SystemExit(f"{path}: {image.size}, expected {SIZE}x{SIZE}")
        data = bytearray()
        raw = image.tobytes()
        for i in range(0, len(raw), 4):
            r, g, b, a = raw[i:i + 4]
            if a == 0:
                data.append(0)
                continue
            if a != 255:
                raise SystemExit(f"{path}: semi-transparent pixel (alpha {a})")
            c = rgb565(r, g, b)
            if c not in self.index:
                if len(self.colors) >= MAX_COLORS:
                    raise SystemExit(f"more than {MAX_COLORS - 1} colours")
                self.index[c] = len(self.colors)
                self.colors.append(c)
            data.append(self.index[c])
        return bytes(data)

    def packed(self) -> bytes:
        return struct.pack(f"<{MAX_COLORS}H", *(self.colors + [0] * (MAX_COLORS - len(self.colors))))


def frames_of(art: Path, state: str) -> list[Path]:
    files = sorted((art / "frames" / state).glob("*.png"))
    if not 1 <= len(files) <= MAX_FRAMES:
        raise SystemExit(f"{state}: need 1-{MAX_FRAMES} frames, found {len(files)}")
    return files


def pack_boot(art: Path, meta: dict, out: Path) -> None:
    """Version 2: the five boot states in order, durations and offsets per frame."""
    palette = Palette()
    counts, durations, offsets, frames = [], [], [], []
    for state in BOOT_STATES:
        files = frames_of(art, state)
        ms = list(meta.get(state, {}).get("durations_ms", []))
        ms = (ms + [DEFAULT_MS] * MAX_FRAMES)[:len(files)]
        moves = [tuple(m) for m in meta.get(state, {}).get("offsets_px", [])]
        moves = (moves + [(0, 0)] * MAX_FRAMES)[:len(files)]
        if any(not -128 <= v <= 127 for m in moves for v in m):
            raise SystemExit(f"{state}: offsets_px out of -128..127")
        offsets.append(moves + [(0, 0)] * (MAX_FRAMES - len(files)))
        counts.append(len(files))
        durations.append(ms + [0] * (MAX_FRAMES - len(files)))
        frames += [palette.frame(p) for p in files]
    header = bytearray(b"VATM")
    header += bytes([2, SIZE, len(BOOT_STATES), len(palette.colors)])
    header += bytes(counts + [0] * (8 - len(counts)))
    for state_ms in durations + [[0] * MAX_FRAMES] * (8 - len(durations)):
        header += struct.pack("<8H", *[min(int(v), 0xFFFF) for v in state_ms])
    header += palette.packed()
    assert len(header) == 272, len(header)
    for state_moves in offsets + [[(0, 0)] * MAX_FRAMES] * (8 - len(offsets)):
        for dx, dy in state_moves:
            header += struct.pack("<bb", int(dx), int(dy))
    assert len(header) == 400, len(header)
    out.write_bytes(bytes(header) + b"".join(frames))
    print(f"{out}: {len(frames)} frames, {len(palette.colors) - 1} colours, {out.stat().st_size} bytes")


def pack_mascot(art: Path, meta: dict, out: Path) -> None:
    """Version 3: named actions.

        0    "VATM", 3, frame size, action count, colour count
        8    palette, uint16 RGB565 [64]
        136  per action, 28 bytes: name (16, NUL-padded), frame count,
             flags (bit 0: loop), durations in 10 ms units [8], 2 spare
        then the frames, action by action, one palette index per pixel
    """
    folders = sorted(p.name for p in (art / "frames").iterdir() if p.is_dir())
    order = [s for s in meta if s in folders] + [s for s in folders if s not in meta]
    if not order or len(order) > MAX_ACTIONS:
        raise SystemExit(f"need 1-{MAX_ACTIONS} actions, found {len(order)}")
    palette = Palette()
    records, frames = bytearray(), []
    for name in order:
        if not NAME.match(name):
            raise SystemExit(f"{name}: action names are a-z, 0-9 and _, at most 15 characters")
        files = frames_of(art, name)
        info = meta.get(name, {})
        ms = (list(info.get("durations_ms", [])) + [DEFAULT_MS] * MAX_FRAMES)[:len(files)]
        ticks = [max(1, min(255, round(int(v) / 10))) for v in ms] + [0] * (MAX_FRAMES - len(files))
        records += name.encode().ljust(16, b"\0")
        records += bytes([len(files), 1 if info.get("loop", True) else 0]) + bytes(ticks) + b"\0\0"
        frames += [palette.frame(p) for p in files]
    header = bytearray(b"VATM") + bytes([3, SIZE, len(order), len(palette.colors)]) + palette.packed()
    assert len(header) == 136
    out.write_bytes(bytes(header) + bytes(records) + b"".join(frames))
    print(f"{out}: {len(order)} actions, {len(frames)} frames, {len(palette.colors) - 1} colours, "
          f"{out.stat().st_size} bytes")


def main() -> int:
    args = sys.argv[1:]
    boot = bool(args) and args[0] == "--boot"
    if boot:
        args = args[1:]
    if not args:
        print(__doc__)
        return 2
    art = Path(args[0])
    out = Path(args[1] if len(args) > 1 else ("boot.bin" if boot else "mascot.bin"))
    meta = {}
    if (art / "animation.json").exists():
        meta = json.loads((art / "animation.json").read_text(encoding="utf-8")).get("states", {})
    (pack_boot if boot else pack_mascot)(art, meta, out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
