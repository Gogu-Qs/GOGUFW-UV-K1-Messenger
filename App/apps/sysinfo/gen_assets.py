#!/usr/bin/env python3
import os, re, sys
from pathlib import Path
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from app_assets import Assets

a = Assets("SYSINFO")
a.text("T_TITLE", "SYSTEM INFO")
a.table("T_SECTION", ["FIRMWARE", "SYSTEM", "BATTERY", "MEMORY", "IDENTITY",
                      "CODE", "WIKI"])
a.table("T_KEY", ["EDITION", "VERSION", "BUILD", "TIME", "COMMIT",
                       "FLASH", "RAM STATIC", "FREQ", "OVERLAY", "LEVEL", "TYPE",
                       "CHANNELS", "LISTS", "HF", "VHF", "UHF", "AERO", "OTHER",
                       "UID1", "UID2", "UID3", "UPTIME", "AM/FM",
                       "WIDE/NARROW", "CTCSS/DCS", "CPUID", "MCU TEMP", "CPU",
                       "RESET", "SILICON REV", "CLOCK", "RDP", "VDD", "BOR",
                       "HW FLASH", "MEM MAP", "IWDG", "FLASH WS", "WWDG",
                       "NRST", "IWDG STOP", "SPI FLASH", "FREE NOW",
                       "FREE MIN", "STACK MAX"])
a.table("T_BATTERY", ["1600 mAh", "2200 mAh", "3500 mAh", "1400 mAh",
                             "2500 mAh", "UNKNOWN"])
a.text("T_CPU", "PY32F071")
a.table("T_RESET", ["POWER", "PIN", "SOFTWARE", "IWDG", "WWDG", "OPTION",
                    "UNKNOWN"])
a.table("T_CLOCK", ["HSI", "HSE", "PLL", "LSI", "LSE", "UNKNOWN"])
a.table("T_RDP", ["OPEN", "LOCKED", "UNKNOWN"])
a.table("T_BOR", ["OFF", "1.7-1.8V", "1.9-2.0V", "2.1-2.2V", "2.3-2.4V",
                  "2.5-2.6V", "2.7-2.8V", "2.9-3.0V", "3.1-3.2V"])
a.table("T_BOOT", ["FLASH", "SYSTEM", "SRAM", "UNKNOWN"])
a.table("T_WDG", ["HARDWARE", "SOFTWARE"])
a.table("T_NRST", ["RESET", "GPIO"])
a.table("T_IWDG_STOP", ["FREEZE", "ACTIVE"])
a.text("T_HW_FLASH", "128K")
a.text("T_SPI_FLASH", "PY25Q16 2M")
# Shared with the firmware asset override for stock SystemInfo 1.3.
qr_source = Path(__file__).with_name("qr_pages.inc").read_text()
qr_pages = bytes(int(value, 16) for value in re.findall(r"0x[0-9A-Fa-f]{2}", qr_source))
assert len(qr_pages) == 330
a.raw("QR_CODE", qr_pages[:165])
a.raw("QR_WIKI", qr_pages[165:])
_, layout, _ = a.build()
assert layout[-2:] == [("QR_CODE", 986, 165), ("QR_WIKI", 1151, 165)]
a.main()
