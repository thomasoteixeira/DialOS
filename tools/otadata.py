#!/usr/bin/env python3
"""Write an otadata image (0x2000 bytes) that boots ota_<slot>.

Used for the USB recovery of DialOS: write it at 0xF000 together with the
app at that slot's offset, and the bootloader starts the new app while NVS
(Wi-Fi, Home Assistant token), the factory recovery and the files stay.
"""
import argparse
import binascii
import struct

ap = argparse.ArgumentParser()
ap.add_argument("--slot", type=int, default=0)
ap.add_argument("out")
a = ap.parse_args()
seq = struct.pack("<I", a.slot + 1)  # bootloader: slot = (seq - 1) % ota_count
entry = seq + b"\xff" * 20 + b"\xff" * 4  # label, state (undefined = valid)
entry += struct.pack("<I", binascii.crc32(seq, 0xFFFFFFFF) & 0xFFFFFFFF)
with open(a.out, "wb") as f:
    f.write(entry + b"\xff" * (0x2000 - len(entry)))
