# GOGUFW 5.0.0 release candidate

GOGUFW 5.0.0 ports the GOGUFW feature set to the F4HWN 7.0 codebase for the
Quansheng UV-K1 / UV-K5 V3 (PY32F071 + BK4829).

## Included fixes

- Preserves the installed applications, radio settings, and Messenger records
  when updating from a compatible GOGUFW layout.
- Keeps the persistent Messenger store at the same physical address, with 32
  Inbox, 16 Sent, and 8 Draft records.
- Reduces overlay settings-journal stack use and initializes Messenger before
  overlay startup.
- Restores overlay recovery and RX-mode state handling.
- Bounds Search channel-name copies to the destination buffer.
- Increases the calculated Temp433 AUTO sampling stack margin from 36 to 296
  bytes by releasing startup and main-loop temporary data before overlay calls.
- Adds the CHIRP 5.0.0-r2 driver, which writes only explicitly edited Messenger
  fields and preserves neighboring records in the radio's live mirror.

## Release package

The release archive contains:

- `GOGUFW-5.0.0.bin` — firmware with its matching asset pack embedded;
- `GOGUFW-5.0.0.assets.bin` — matching assets for manual recovery;
- `GOGUFW_5.0.0_chirp_module.py` — CHIRP driver v5.0.0-r2;
- matching APRS Edit, APRS RX, APRS TX, and Search overlay applications;
- `SHA256SUMS.txt` for integrity verification.

## Verification

- clean `GOGUFW-5.0.0` CMake configure and build;
- multiboot RAM-stub isolation check;
- firmware size: 120,700 bytes of 120,832 bytes (99.89%);
- asset pack: 12,448 bytes;
- APRS Edit model tests;
- APRS RX history, scrolling, rendering, and Mic-E tests;
- APRS TX frame and demodulation tests;
- CHIRP module Python syntax check;
- archive integrity and Git whitespace checks.

This candidate has not yet been validated by a live UV Studio flash, physical
radio RF test, battery-consumption test, or on-device stack low-water
measurement. Back up the radio before installing it.
