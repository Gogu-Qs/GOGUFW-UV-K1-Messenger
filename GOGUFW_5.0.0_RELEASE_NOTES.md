# GOGUFW 5.0.0

Based on [F4HWN 7.0.0 Fusion](https://github.com/armel/uv-k1-k5v3-firmware-custom/releases/tag/v7.0.0) for Quansheng UV-K1 / UV-K5 V3 (PY32F071 + BK4829).

## Download and install

- Download **GOGUFW-5.0.0.zip** for the combined firmware, matching assets,
  CHIRP 5.0.0-r2, Search and APRS apps, and SHA-256 checksums.
- Back up your radio. Start it in DFU mode by holding PTT at power-on.
  In [UV Studio → Flash Firmware](https://armel.github.io/uvstudio/#flash),
  choose the local **GOGUFW-5.0.0.bin**, flash it, and leave the cable connected
  during the restart and normal-mode asset installation. Wait for verification,
  then restart the radio normally. The firmware file already contains its assets.
- If the asset stage was interrupted, start normally and select the same
  combined file for **Install firmware assets**. The separate
  **GOGUFW-5.0.0.assets.bin** is for manual asset recovery.
- Full instructions and app/CHIRP guidance are in the
  [GOGUFW 5.0.0 README](https://github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger/blob/v5.0.0/README.md).

## What's changed

This release moves GOGUFW from its 6.3-based line to **F4HWN 7.0.0 Fusion**
and includes the firmware and app fixes validated for RC1, plus the
**5.0.0-r2** CHIRP driver.

### F4HWN 7.0.0 and firmware assets

- Ported Messenger, HEARD and Range Check, CALLTX, RF Log Lite, Memory Spectrum,
  Scrambler and named FM memory support onto the v7 firmware tree and dedicated
  GOGUFW build preset.
- Uses the v7 categorized menus, Multiboot and configuration banks, and the
  64-slot overlay app layout. The v7 asset layout gives Main and each Multiboot
  firmware slot its own asset area.
- Packages the executable and its build-matched asset pack in one `.bin`.
  UV Studio writes the executable in DFU mode and installs the assets in
  normal mode after reboot. The release also provides the matching standalone
  assets for manual recovery.

### Messenger and persistent storage

- Stores up to 32 received messages, 16 sent messages and 8 drafts in the
  external-flash Message Vault. Preserves supported records and settings across
  compatible updates and power cycles.
- Retains read state, delivery state and ACK sources. An outgoing message
  left pending by a power cut is marked failed in Sent at the next startup.
- Initializes Messenger before starting overlays so the first-use setup does
  not overlap their stack use. The existing 5.0.0 vault location and record
  format are retained across the late candidate fixes.

### Overlay compatibility, radio state and memory

- Keeps the core overlay API table in internal flash and includes compatibility
  handling for supported older GOGUFW overlays.
- Restores the selected RX mode and the previous watch/respond state on overlay
  exit. Reloads CTCSS/DCS data from the firmware assets after the overlay releases
  shared memory.
- Tightens overlay recovery and reduces settings-journal stack use. Startup and
  main-loop work releases temporary stack space before calling into overlays.
- Moves key-action table reads to the firmware assets as needed. The calculated
  Temp433 0.5 AUTO sampling stack margin rose from 36 to 296 bytes before
  firmware calls. These figures come from binary analysis.

### Search and APRS applications

- **Search 1.6** returns to the radio screen in one EXIT action when launched by
  Search Frequency or Search Tone. Channel names are copied within the
  destination buffer.
- **APRS Edit 1.3** uses the corrected application version label and edits the
  frequency and power in the shared GOGUFW APRS TX profile.
- **APRS RX 1.2** uses the saved frequency when a compatible profile is
  available. Its three-frame history reduces peak stack use. The receiver keeps
  Mic-E and position rendering.
- **APRS TX 1.9** reads frequency and power from the shared profile at startup
  and before sending. The bundled APRS applications and Search were checked
  against the RC1 app binaries.

### CHIRP 5.0.0-r2

- Aligns programmable-key settings with the firmware's stored action IDs.
- Reads the destination radio's Messenger settings mirror and merges only
  explicitly edited settings or drafts. Writes only changed aligned blocks and
  preserves neighbouring data in the radio's live mirror.
- Checks that the Messenger mirror is initialized before applying Messenger
  edits. Channel settings, FM names and optional calibration keep their own
  upload regions.

### Verification

- Clean Release build, multiboot RAM-stub isolation check and reproducible
  firmware/asset hashes against RC1. The image uses 120,700 of 120,832 bytes
  of internal flash. The packed assets occupy 12,448 bytes.
- APRS Edit model, APRS RX history/rendering and Mic-E, APRS TX frame and
  demodulation checks passed. CHIRP passed a Python syntax check.
- Physical-radio RF and live UV Studio flashing were not part of the recorded
  validation.
