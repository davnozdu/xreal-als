#!/usr/bin/env python3
"""Safe 8-byte patcher for XREAL One Pro /lib/libcamera_service.so.

Patches (firmware 2.0.0.20260920102250, original md5 951d024099687912a5a9c966ac8b6d9f):
  1. 0x28d9c (Stream::runtime):
       bl camera_led_on (0x97ffac39) -> nop (0xd503201f)
     Prevents the front camera LED from blinking during ambient light probes.
     Manual LED control via NRLedSetEnable(1) still works.
  2. 0x2c10c (Stream::processor_looper):
       mov w2, #15 (0x528001e2) -> mov w2, #2 (0x52800042)
     Cuts startup frame discard from 15 frames (500 ms) to 2 frames (66 ms),
     reducing active camera time per probe from ~865 ms to ~396 ms (-54% energy).
"""
import argparse
import hashlib
import shutil
import struct
import sys
from pathlib import Path

PATCHES = [
    ("disable_stream_led",  0x28d9c, 0x97ffac39, 0xd503201f),
    ("fast_start_2frames",  0x2c10c, 0x528001e2, 0x52800042),
]

def md5_bytes(b: bytes) -> str:
    return hashlib.md5(b).hexdigest()

def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("input", type=Path, help="Path to original libcamera_service.so")
    ap.add_argument("-o", "--output", type=Path, help="Output path for patched .so")
    ap.add_argument("--check", action="store_true", help="Only inspect current patch state")
    args = ap.parse_args()

    data = bytearray(args.input.read_bytes())
    print(f"File: {args.input} ({len(data)} bytes, md5={md5_bytes(data)})")

    all_orig = True
    all_patched = True
    for name, off, orig, patched in PATCHES:
        cur = struct.unpack("<I", data[off:off + 4])[0]
        state = "ORIGINAL" if cur == orig else ("PATCHED" if cur == patched else f"UNKNOWN(0x{cur:08x})")
        print(f"  {name:20s} @ 0x{off:05x}: {state}")
        if cur != orig:
            all_orig = False
        if cur != patched:
            all_patched = False

    if args.check:
        return 0

    if all_patched:
        print("Already patched.")
        return 0
    if not all_orig:
        print("ERROR: unexpected instruction bytes — firmware version mismatch!", file=sys.stderr)
        return 1

    for _, off, _, patched in PATCHES:
        data[off:off + 4] = struct.pack("<I", patched)

    out = args.output or args.input.with_suffix(".so.patched")
    out.write_bytes(data)
    print(f"Wrote patched library: {out} (md5={md5_bytes(data)})")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
