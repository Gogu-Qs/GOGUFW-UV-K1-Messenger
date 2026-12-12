# Sonde MTS01

Receive-only Meteosis MTS01 overlay for GOGUFW 5.1.0 on the UV-K1 / UV-K5 V3.
It opens in manual receive at the radio's selected VFO or memory frequency.
For a frequency found by Sonde Find, select it there and press **MENU** to
set the selected VFO before opening Sonde MTS01. The firmware restores that
VFO after the app exits.

## Keys

- **F** opens six-digit frequency entry (`xxx.xxx` MHz). The first digit
  clears the displayed value. **MENU** confirms a complete frequency from
  400.150 to 406.000 MHz, and **EXIT** cancels entry.
- Outside the editor, **MENU** switches between manual listening and AUTO.
  AUTO starts at the manual frequency, then scans the band in 5 kHz steps.
  It stays on a candidate after a valid MTS01 packet and resumes scanning
  when no valid packets arrive for 6.5 seconds.
- **1** toggles the speaker. **7** sends a valid position to GeoNav when it
  is installed. **EXIT** closes the app.

The screen follows Armel F4HWN's Sonde M20 layout. It shows the sonde ID,
coordinates, altitude, horizontal speed, heading and available sensor data
above the divider. Frequency, RSSI, valid-frame count and mode are below it.
The MTS01 stream supplies no vertical-speed field. Temperature, when shown,
is an estimate derived from the transmitted thermistor value.

## Build and test

`./compile-app.sh sondemts01` writes `build/Apps/SondeMTS01.app`.
Install this file from **Apps** in UV Studio with the radio running normally.

`App/apps/sondemts01/test/run_tests.sh` tests the decoder and application
entry point. For an off-air replay, supply the 9.6 kHz unsigned 12-bit ADC
stream (16-bit little-endian samples) as an additional argument. Add `reject`
after the path when testing a different sonde type. The release was checked
using the [MTS01 and DFM09 IQ recordings](https://github.com/airframesio/xng/releases/tag/bench-fixtures-v1)
after software FM discrimination. The raw MTS01 stream uses 1200 baud NRZ
GFSK, either polarity, sync `AA AA B4 2B`, an `80` byte, 128 ASCII bytes
and CRC-16. The application accepts only MTS01 frames.

The MTS01 decoder follows
[radiosonde_auto_rx](https://github.com/projecthorus/radiosonde_auto_rx/blob/master/demod/mod/mts01mod.c)
(GPL-3.0-or-later). The application shell and layout follow the Apache-2.0
Sonde M20 overlay by Armel F4HWN. The combined MTS01 app is GPL-3.0-or-later.
