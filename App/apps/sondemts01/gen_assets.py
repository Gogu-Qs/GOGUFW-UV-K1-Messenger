#!/usr/bin/env python3
"""Sonde screen labels and status icons."""
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from app_assets import Assets

title = "Sonde MTS01"
assets = Assets("SONDE_MTS01")
labels = {
    "T_TITLE": title, "T_WAIT": "WAITING", "T_SCAN": "SCANNING",
    "T_NOPOS": "no position", "T_ALT": "ALT ", "T_HS": "HS ", "T_HDG": "m/s HDG ",
    "T_TEMP": "T ", "T_BATT": "BAT ", "T_FRAME": "FRAME ", "T_DBM": "dBm",
    "T_AUTO": "AUTO", "T_MAN": "MANUAL", "T_EDIT": "FREQUENCY",
    "T_KEYS": "MENU OK   EXIT CANCEL",
}
size = 0
for name, label in labels.items():
    text = label + "\0" * (4 - len(label) % 4)
    assets.text(name, text)
    size += len(text)
assets.const("UI_SIZE", size)
assets.const("T_TITLE_CHARS", len(title))
assets.u8("BMP_SPK", [0x1C, 0x1C, 0x3E, 0x7F, 0x00, 0x22, 0x1C, 0x41, 0x22, 0x1C])
assets.u8("BMP_F", [0x3E, 0x7F, 0x41, 0x75, 0x75, 0x75, 0x7D, 0x7F, 0x3E, 0x00])
assets.const("ICON_W", 10)
assets.main()
