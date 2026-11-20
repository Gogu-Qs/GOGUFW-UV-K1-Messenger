# Sonde Find

Sonde Find is a single-purpose 400–406 MHz spectrum display for locating
likely active radiosondes.

- Press `*` to select 5 or 10 kHz spacing. The selected `5 KHZ` / `10 KHZ`
  mode is shown in the full-size row above the graph, beside `400-406`.
- 10 kHz mode takes 601 real RSSI measurements per complete sweep; 5 kHz
  mode takes 1,201.
- Measurements are compressed into the LCD's 128 graph columns, but every
  column retains the exact sample frequency that produced its maximum.
- The three strongest separated peaks are automatically rescanned locally at
  5 kHz spacing and listed below the graph using those refined frequencies,
  never approximate display-column centres.
- The receiver uses fixed gain and publishes only complete sweeps so AGC
  pumping or a partially drawn scan cannot flatten or perforate the graph.

Press `*` to change spacing and **EXIT** to close the application. The resident
VFO is restored without changing the selected channel.
