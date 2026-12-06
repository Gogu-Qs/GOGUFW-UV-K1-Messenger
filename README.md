# GOGUFW 5.0.0

GOGUFW is custom firmware for the **Quansheng UV-K1 and UV-K5 V3** with a
PY32F071 MCU and BK4829 radio chip. Version 5.0.0 is built on
[F4HWN 7.0.0 Fusion](https://github.com/armel/uv-k1-k5v3-firmware-custom/releases/tag/v7.0.0).
It combines the v7 firmware-asset, Multiboot and overlay-app architecture with
GOGUFW Messenger, HEARD, Range Check, CALLTX, RF Log Lite, named FM memories
and Memory Spectrum. The UV-K5 V1/V2 and other BK4819-based radios are incompatible.

[Download GOGUFW 5.0.0](https://github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger/releases/tag/v5.0.0) · [Detailed changelog](CHANGELOG.md) · [GOGUFW 3.6.3 archive](https://github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger/tree/v3.6.3)

## Install with UV Studio

**Keep the cable connected until UV Studio reports that firmware assets were
installed and verified.** The first stage writes the executable to internal
flash in DFU mode. The second stage writes the matching assets to external flash
after the radio restarts in normal mode. Menus, fonts and other interface
resources depend on these assets.

1. Back up your channels, settings and calibration. Open
   [UV Studio → Flash Firmware](https://armel.github.io/uvstudio/#flash) in a
   desktop browser with Web Serial support, such as Chrome or Edge.
2. Switch the radio off. Hold **PTT** while switching it on, then release PTT.
   Connect or reconnect the programming cable. The radio is now in DFU mode.
3. Choose the local **`GOGUFW-5.0.0.bin`** file. Click **Flash firmware** and
   select the cable's serial port. This single file contains both the firmware
   image and its matching asset pack.
4. Leave the cable connected during the restart. Let UV Studio reconnect to
   the radio in normal mode, then wait for the asset write and verification to
   finish. Restart the radio normally once the asset stage is complete.
5. If the second stage was interrupted, start the radio normally, select the
   same `GOGUFW-5.0.0.bin` again and use **Install firmware assets**. The separate
   `GOGUFW-5.0.0.assets.bin` is provided for manual asset recovery. Use assets
   from the same release and build.

The two-stage workflow is documented in the
[F4HWN UV Studio guide](https://github.com/armel/uv-k1-k5v3-firmware-custom/wiki/UV-Studio).

## Apps and CHIRP

- The release ZIP contains Search 1.6, APRS Edit 1.3, APRS RX 1.2 and APRS TX 1.9.
  In UV Studio's **Apps** view, upload a matching `.app` to its existing slot
  when updating it. Install APRS TX before APRS Edit so the editor can find its
  profile. The firmware assets and the optional `.app` files serve different
  purposes and are installed in their respective views.
- In CHIRP, load the included `GOGUFW_5.0.0_chirp_module.py` (driver
  **5.0.0-r2**) using **File → Load Module** in developer mode. Download a fresh
  image from the radio after the firmware and assets are in place. When migrating
  from an older version, copy channel rows into the fresh image. Keep the
  original backup.
- Messenger keeps up to **32 Inbox, 16 Sent and 8 Drafts** in its external-flash
  journal. The CHIRP driver edits the supported Messenger settings and drafts.
  A CHIRP channel/settings image does not back up the persistent Inbox or Sent
  history. A full external-flash erase or factory restore can remove this data
  and installed apps.

## Build from source

With CMake, Ninja, Python 3 and the ARM GNU embedded toolchain installed:

```sh
cmake --preset GOGUFW-5.0.0
cmake --build --preset GOGUFW-5.0.0
```

The UV Studio package is `build/GOGUFW-5.0.0/gogufw.5.0.0.bin`. Release
archives include SHA-256 checksums.

## Credits and license

GOGUFW builds on the F4HWN port by Armel Fauveau and muzkr, with the earlier
Egzumer and DualTachyon firmware work. See [LICENSE](LICENSE) and [NOTICE](NOTICE).
