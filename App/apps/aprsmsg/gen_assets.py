#!/usr/bin/env python3
"""Point cfg_load at the configured GOGUFW APRS TX profile."""
import math
import struct
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from app_assets import cdefine

rx = len(sys.argv) > 2 and sys.argv[2] in ("rx", "diag")
descriptor = struct.pack(
    "<I16sHBBI",
    cdefine("app_config_proxy.h", "APP_CONFIG_PROXY_MAGIC"),
    b"APRS TX", 0,
    cdefine("aprs_profile.h", "APRS_PROFILE_LEN"), 0,
    cdefine("aprs_profile.h", "APRS_PROFILE_MAGIC"),
) if rx else b""
if rx:
    descriptor += struct.pack("<29I", 2048 << 4, *([0] * 8), 64, 64, *([0] * 18))
    for freq in (1200, 2200):
        length = 9600 // math.gcd(9600, freq)
        descriptor += bytes(round(127 * math.cos(2 * math.pi * freq * n / 9600)) & 255
                            for n in range(length))
Path(sys.argv[1]).write_bytes(descriptor)
