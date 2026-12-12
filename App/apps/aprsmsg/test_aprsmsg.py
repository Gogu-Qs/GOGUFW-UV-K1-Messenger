#!/usr/bin/env python3
"""Run the actual overlay code against a fake radio and the AX.25 reference."""
import os
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

here = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(here.parent / "aprsrx" / "test"))
from ax25 import build, hdlc_bits
from model_rx import channel, sine_wave

bad_fcs = bytearray(build("TA4ERR-1", info=":TA2XYZ-3 :Bad FCS{404"))
bad_fcs[-1] ^= 1
direct_text = "0123456789" * 6 + "ABCDEFG"
rf_frames = [
    build("TA1ABC-7", info=":TA2XYZ-3 :ack54321"),
    build("TA1ABC-7", info=":TA2XYZ-2 :Ignored{10"),
    build("TA0GAT-1", info="}TA3DEF-4>APRS,TCPIP,TA0GAT-1*::TA2XYZ-3 :Via iGate{B12"),
    build("TA1ABC-7", info=":TA2XYZ-3 :rejABCDE"),
    build("TA4DIR-1", info=f":TA2XYZ-3 :{direct_text}{{M65"),
    bytes(bad_fcs),
]
samples = [s for frame in rf_frames for s in channel(sine_wave(frame))]
audio = struct.pack(f"<{len(samples)}H", *samples)

with TemporaryDirectory() as tmp:
    executable = Path(tmp) / "test_aprsmsg"
    assets = Path(tmp) / "rx_assets.bin"
    subprocess.run([sys.executable, str(here / "gen_assets.py"), str(assets), "rx"], check=True)
    # The ARM firmware build checks the ABI offsets. Host pointers are wider.
    flags = [
        os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-D_Static_assert(x,y)=",
        "-I", str(here.parents[1]),
    ]
    subprocess.run([*flags, str(here / "test_aprsmsg.c"), "-o", str(executable)], check=True)
    init = assets.read_bytes()[28:]
    frame, bits, *received, ack_bits = subprocess.check_output(
        [str(executable)], input=init + audio
    ).decode().splitlines()
    diag = Path(tmp) / "test_aprsmsg_diag"
    subprocess.run([*flags, str(here / "test_aprsmsg_diag.c"), "-o", str(diag)], check=True)
    std_samples = [s for frame in rf_frames for s in channel(sine_wave(frame), mode="std")]
    std_audio = struct.pack(f"<{len(std_samples)}H", *std_samples)
    for recording in (audio, std_audio):
        subprocess.run([str(diag)], input=init + recording, check=True)

expected = build("TA2XYZ-3", path=["WIDE1-1", "WIDE2-1"], info=":TA1ABC-7 :Merhaba!{54321")
assert bytes.fromhex(frame) == expected, frame
assert bits == "".join(map(str, hdlc_bits(expected))), "HDLC bit stream differs"
assert received == [
    "2 TA1ABC-7 54321 ",
    "1 TA3DEF-4 B12 Via iGate",
    "3 TA1ABC-7 ABCDE ",
    f"1 TA4DIR-1 M65 {direct_text}",
], received
ack = build("TA2XYZ-3", path=["WIDE1-1", "WIDE2-1"], info=":TA3DEF-4 :ackB12")
assert ack_bits == "".join(map(str, hdlc_bits(ack))), "Automatic ACK bit stream differs"
print("PASS: Automatic ACK on idle channel and exact AX.25/AFSK bit stream")
print("PASS: Recent calls, Compose, numbered Bell 202 TX/RX with key polling and notification, direct/iGate inbox, ACK/REJ, SSID/FCS filters and VFO polling")
