# Sonde Find

Sonde Find scans 400–406 MHz to locate likely active radiosondes. Every
complete sweep covers 1,201 frequencies at fixed 5 kHz spacing, with two RSSI
readings per frequency after at least 1 ms of receiver settling with the
narrow FM receive filter. Candidates
are checked again at their centre frequency with a 3 ms settling delay.
A candidate that fails verification mid-sweep gets one more check at the
end of that sweep.

The graph updates column by column during each sweep. Columns ahead of the
cursor keep their values from the previous sweep until remeasured. The cursor
on the frequency axis marks the scan position.
The ranked list updates as soon as a peak and its nearby frequencies have
been measured and the peak is confirmed. The six slots start
with dashes on every launch. The list fills with distinct peaks at least
6 dB above the band noise estimate and 3 dB above the nearby shoulders.
The verification reading must still clear the 6 dB margin. The strongest
confirmed signal ranks first. A stronger detection can promote a record or
displace the lowest-ranked one. Weaker or equal readings leave the current
session's records in place. Peaks within 50 kHz are treated as the same signal.

- Use **4 / 6** or **UP / DOWN** to move between recorded frequencies.
- **MENU** stores the highlighted frequency in the radio's selected A/B VFO
  and returns to the main screen. It sets a 5 kHz step to keep the measured
  frequency exact and turns off reverse so that frequency is used for RX.
- **EXIT** closes the application without changing the VFO.

The spectrum detects likely signals. It does not decode or identify a radiosonde.
