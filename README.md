# GOGUFW 5.1.0

GOGUFW is a custom firmware for the Quansheng UV-K1 / UV-K5 V3 based on
**F4HWN 7.0.0 Fusion**. It keeps
the F4HWN radio feature set and adds an integrated
radio-to-radio Messenger, HEARD list, multi-radio Range Check, CALLTX melodies,
RF Log Lite, named FM memories and a multiboot environment.

## Firmware at a glance

| Statistic | Project status |
| --- | --- |
| 📦 **Current stable release** | GOGUFW 5.1.0 |
| 👁️ **Repository views** | [![Repository views](https://hits.sh/github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger.svg?style=flat-square&label=views&color=2ea44f)](https://hits.sh/github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger/) |
| ⬇️ **Release downloads** | [![Total release downloads](https://img.shields.io/github/downloads/Gogu-Qs/GOGUFW-UV-K1-Messenger/total?style=flat-square&label=downloads&color=blue)](https://github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger/releases) |
| ⭐ **GitHub stars** | [![GitHub stars](https://img.shields.io/github/stars/Gogu-Qs/GOGUFW-UV-K1-Messenger?style=flat-square&label=stars&color=yellow)](https://github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger/stargazers) |
| 🍴 **GitHub forks** | [![GitHub forks](https://img.shields.io/github/forks/Gogu-Qs/GOGUFW-UV-K1-Messenger?style=flat-square&label=forks&color=orange)](https://github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger/forks) |
| 🧩 **Firmware base** | **F4HWN 7.0.0 Fusion** |
| 📻 **Supported radios** | Quansheng UV-K1 / UV-K5 V3 |
| ⚙️ **Hardware** | PY32F071 MCU · BK4829 RF IC |
| 🛠️ **Build preset** | GOGUFW-5.1.0 · Release · ARM GNU Embedded |
| 💾 **Firmware image** | 120,604 / 120,832 bytes · **99.81%** · 228 bytes free, including the 920-byte multiboot load image |
| 🧠 **Runtime stack** | 4,096-byte linker reservation · live/current and high-water values reported by `SystemInfo.app` |
| ✉️ **GOGUFW tools** | Messenger · HEARD · Auto Check · Range Check · CALLTX · RF Log Lite · Full Watch · FM names/RSSI |
| 🔌 **CHIRP support** | Matching 5.1.0 module with 1024 memories, Messenger settings, FM names and all channel policies |

## Compatibility and downloads

GOGUFW is intended only for Quansheng **UV-K1 / UV-K5 V3** radios built around the **PY32F071 MCU and BK4829 RF IC**. Do not install it on UV-K5 V1/V2 or other BK4819-based radios.

[GOGUFW 5.1.0 downloads](https://github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger/releases/tag/v5.1.0) include `GOGUFW-5.1.0.bin` with its matching assets embedded and the CHIRP module `GOGUFW_5.1.0_chirp_module.py`.

The 3.6.3 release contains:

- `GOGUFW-v3.6.3.bin` — firmware image;
- `Gogufw_3.6.3_chirp_module.py` — the matching custom CHIRP module;
- `Apps.zip` — the requested Search/FM VFO/FM Memory overlay bundle;
- `ACARS-APRS-Apps.zip` — ACARS RX fixed at 131.725 MHz AM plus the matching
  APRS Edit/RX/TX/Digi application set. APRS RX uses the frequency saved in
  APRS Edit; APRS TX and APRS Digi use both its saved frequency and
  transmit-power setting without changing the resident VFO;
- GitHub's **Source code (zip)** and **Source code (tar.gz)** archives generated
  from the exact `v3.6.3` release tag.

> [!CAUTION]
> GOGUFW 3.3.1 replaced the former experimental GOGUFW API levels 4–9 with
> F4HWN's official ABI 1 / API 3 layout. **Old GOGUFW overlay binaries
> built for API 4–9 will not run and are intentionally rejected as
> incompatible.** GOGUFW 3.6.0 now appends the official F4HWN API 4 services;
> API-3 apps built for GOGUFW 3.3.1 and later remain compatible. GOGU-only
> services use a separately versioned capability extension.

**Broadcast FM is not a resident screen. Install the matching
`FMVFO.app` and `FMMemory.app` after flashing 5.1.0; installing only one leaves mode
switching incomplete. Install this release's `Search.app` for F+4/F+STAR.**

`FMVFO.app` and `FMMemory.app` changed in 3.6.0 and should be reinstalled
together. `Search.app` remains byte-for-byte identical to 3.3.5; if Search is
already installed, it does not need to be reinstalled.

[Download GOGUFW releases](https://github.com/Gogu-Qs/GOGUFW-UV-K1-Messenger/releases)

Back up the radio with CHIRP before updating and keep a known-good DFU recovery image available.

See [CHANGELOG.md](CHANGELOG.md) for the complete list of changes since 2.3.1.

## Main features

### Messenger

Messenger sends and receives short text messages directly between compatible GOGUFW radios over FSK. It works as a sidecar to normal analog operation, so receiving messages does not require leaving the Messenger screen open.

New messages use a distinct monophonic classic-phone alert measured from the
requested Nokia reference: four equal 932 Hz, 200 ms notes in two close pairs,
with a longer pause between the pairs. ACK uses the same short single
confirmation chirp as a manual PONG instead of the message rhythm. Both still
follow the Messenger `MsgBeep` setting.

- 36-character messages with T9-style text entry;
- 16-message Inbox, 8-message Sent list and 8 editable quick-message Drafts;
- delivery acknowledgements, retry status and up to three responding callsigns;
- Reply, Resend and Delete controls;
- duplicate-message protection;
- a shared `CllSgn` station callsign used by Messenger and compatible APRS TX/Beacon apps, plus receive, ACK, alert-beep and LED settings;
- a short wake frame before the first normal message attempt to improve reception while the destination radio is idle;
- per-channel **No FSK TX** protection for channels where Messenger transmission must remain disabled;
- TX-frequency, F Lock, modulation and channel-policy checks before every message, retry, ACK, PING or PONG;
- a clear TX-blocked popup that identifies No FSK, frequency, modulation, configuration or battery restrictions.

Open Messenger with **F + MENU**, or assign **MESSENGER** to a side key. The assigned Messenger action is a toggle: use it again on the Messenger home screen to return to the radio.

| Messenger hub | Messaging preferences |
| --- | --- |
| ![Messenger feature menu](docs/screenshots/messenger_mainpage.png) | ![Messenger configuration screen](docs/screenshots/messenger_settings.png) |

| New message editor | Message ready to send |
| --- | --- |
| ![Blank message composition screen](docs/screenshots/messenger_compose.png) | ![Composed Messenger text](docs/screenshots/messenger_compose2.png) |

| Quick-message drafts | Received message view |
| --- | --- |
| ![Saved quick-message list](docs/screenshots/messenger_drafts.png) | ![Opened Inbox message](docs/screenshots/inbox_read.png) |

| Delivery overview | Sent message details |
| --- | --- |
| ![Outgoing message list](docs/screenshots/sent_messages.png) | ![Opened Sent message](docs/screenshots/sent.png) |

#### Messenger controls

| Screen | Controls |
| --- | --- |
| Home | **UP/DOWN** selects Inbox, Compose, Sent or Drafts; **MENU** opens; **EXIT** returns to the radio. |
| Inbox / Sent | Four visible rows; **UP/DOWN** selects; **MENU** reads; **F** deletes; **EXIT** returns. Inbox rows show unread state, sender, preview and age; Sent rows show delivery state, preview and age. |
| Read | **UP/DOWN** changes message; **MENU** replies or resends; **F** deletes; **EXIT** returns. |
| Compose / Draft edit | Number keys enter text; hold a number for the digit; **STAR** cycles `B`/`b`/`2`; **F** deletes; **MENU** sends; **EXIT** returns. |

### HEARD and Range Check

HEARD records recently received Messenger packets with callsign, battery voltage when available, RSSI bar and numeric RSSI, packet type and age. Range Check now runs directly inside the same list instead of opening a separate result view.

- Open HEARD with **F + 7**, or assign **HEARD** to a side key.
- Press **MENU** on HEARD to open **SEND PING** and **AUTO CHECK**. SEND PING starts the normal 12-second Range Check.
- If a manual or automatic PING is blocked by channel/frequency/modulation or
  battery policy, the same visible TX-blocked warning and dedicated short/long
  error tone are produced. A blocked automatic attempt also cancels AUTO CHECK
  instead of appearing to remain active.
- AUTO CHECK offers **OFF**, **30 seconds, 1 minute, 5 minutes and 10 minutes** and can repeat the check on every normal firmware screen. A received PONG updates HEARD silently; a cycle with no replies gives a restrained 450-to-320 Hz descending two-tone immediately from the background service rather than waiting for a key press. Active voice TX/RX and scanning defer the check until the RF path is free.
- Selecting a timed AUTO CHECK sends the first PING immediately. Its VOX status-bar slot remains empty until that first result is known. A chain-link icon stays fixed after a PONG; the same icon blinks at one-second intervals if the 12-second reply window expires unanswered. Later checks keep the last completed result visible until a new result replaces it. If VOX is enabled, the VOX icon takes priority and the AUTO CHECK mark is hidden.
- The Messenger envelope is independent of AUTO CHECK: it appears only while at least one Inbox message is unread and clears immediately after the last unread message is read or deleted.
- Existing MSG, ACK, PNG and PON rows remain visible during the check. Each responding station is moved to the top with its voltage and RSSI details.
- Each row uses four separated groups: station ID with voltage, RSSI bar with numeric RSSI, packet type, and age. Voltage, numeric RSSI, packet type and age use a compact font aligned to the bottom of the normal-font station ID.
- Use **UP/DOWN** to move through entries and **EXIT** to return to the radio.
- `RngRsp` controls automatic PONG replies.
- Randomized ACK and PONG timing reduces collisions when several radios answer together.

The assigned HEARD action also behaves as a toggle.

| AUTO CHECK status on the radio screen | HEARD activity and PONG result |
| --- | --- |
| ![Chain-link AUTO CHECK result in the status bar](docs/screenshots/auto_check_status.png) | ![HEARD activity list with a PONG result](docs/screenshots/heard_auto_result.png) |

| HEARD action menu | AUTO CHECK interval selection |
| --- | --- |
| ![SEND PING and AUTO CHECK menu](docs/screenshots/heard_menu.png) | ![AUTO CHECK interval menu](docs/screenshots/heard_auto_menu.png) |

### RF Log Lite

RF Log Lite is GOGUFW's compact, low-memory activity history. It keeps the latest 20 completed analog RX/TX events and shows the channel name or VFO frequency, direction, `MM:SS` duration and age. The list is stored only in RAM and is cleared when the radio restarts, avoiding external-flash writes.

Assign **RF LOG** directly to a programmable side-key action. Use **UP/DOWN** to browse one entry at a time, **MENU / SELECT** to load the selected memory channel or frequency into the active VFO, and **EXIT** to return without changing it.

![Recent radio activity](docs/screenshots/rf_log.png)

### CALLTX

CALLTX transmits one of five selectable alert melodies using the existing radio TX path.

- **F + 9** transmits the selected melody.
- `CllTon` selects the melody and provides a preview.
- `CllVol` selects low or high tone-generator level.
- The melody completes its current phrase without clipping the final note.
- CALLTX does not append the normal Roger beep or MDC tail.
- Assign **CALLTX** to a side key for direct access.

![Call melody selection](docs/screenshots/call_tone.png)

### FM broadcast radio

GOGUFW 3.2.0 keeps the BK1080 driver and storage bridge resident, but runs the
interface from two required overlays. Install both `FMVFO.app` and
`FMMemory.app` from UV Studio's **Apps** page. The split is transparent during
normal use and makes room in the firmware without changing saved FM data.

- **F + 0** opens the last-used FM mode from the normal radio screen.
- Hold **3** to switch between FM VFO and FM Memory.
- **EXIT** or **F + 0** closes FM and returns to the radio screen and VFO/MR
  state from which it was opened.
- If the selected radio channel receives a signal, FM temporarily yields to the
  normal RX screen and audio. Five seconds after RX ends, the same FM mode,
  band and frequency/channel resume automatically.
- **MENU** opens the GOGUFW FM menu. **STAR** starts manual scan and
  **F + STAR** starts confirmed automatic scan. During manual scan, UP/DOWN
  continues in either direction and EXIT returns to normal VFO operation.
- The radio retains 48 named FM memories, rename/delete controls, channel save,
  four configurable bands and **LIVE RSSI**. Existing settings, memories and
  names are reused without conversion.
- In the 3.6.0 overlays the complete resident status bar remains continuously
  visible during tuning and menu actions. Holding **F** toggles the normal
  keypad lock, and the resident F/lock indicators remain synchronized.

| Saved broadcast station | Manual FM tuning |
| --- | --- |
| ![FM station memory with custom name](docs/screenshots/fm_radio_name.png) | ![FM frequency tuning scale](docs/screenshots/fm_radio_vfo.png) |

### Search Frequency and Search Tone

Open **Search Frequency** with **F + 4**, or **Search Tone** with **F + STAR**. Both screens use the same header, status, frequency/tone rows and footer controls as the other GOGUFW tools.

Install the release's `Search.app` to use these shortcuts. Search v1.5 uses the
corrected append-only overlay API, follows the displayed Full Watch A/B/C/D
channel after watch rotations, and centres the status, frequency and tone rows
between the dotted separators.

After a result is found, press **MENU / SAVE**, choose a destination memory with **UP/DOWN** or the number keys, then press **MENU** and confirm `SAVE?`. Empty targets are marked `CH-xxxx`; occupied targets show the channel number and name, shortened with `..` when necessary. A saved result opens directly in MR mode without also opening the main menu.

Scanner-created memories preserve the power setting that was active before the search, use **NARROW** bandwidth, and store airband results as **AM** rather than FM.

| Frequency discovery | Tone identification |
| --- | --- |
| ![Active frequency search](docs/screenshots/search_freq.png) | ![Detected signalling tone](docs/screenshots/search_tone.png) |

### Overlay apps

GOGUFW provides 48 external-Flash app slots. Empty slots are hidden; hold UP/DOWN to move quickly through the list and press `*` to toggle the right column between app size and version. Install `.app` files from the **Apps** page in Armel's UV Studio while the radio is running normally.

GOGUFW 3.6.0 exposes F4HWN's append-only official ABI 1 / API 4 contract,
including memory-channel access/staging, app TX power and the GPS-position
service slot. GOGUFW-only services use `APP_CAP_GOGU_EXT` and a separately
versioned extension table. GOGUFW 3.6.3 advances that extension to level 5 with
a private, non-persistent AM receive target used by ACARS RX 0.2.
This replaces the experimental GOGUFW API 4–9 layout: older custom GOGUFW app
binaries from the old experimental API 4–9 layout are not compatible. Existing
apps built for GOGUFW 3.3.1–3.3.5's official API-3 prefix remain compatible with
3.6.3 and do not need to be reinstalled for a firmware-only update. Official
API-3 apps work when their declared resident capabilities are available; Beam
remains unsupported.

### Channel policies and main-screen indicators

- **No FSK TX** blocks Messenger and Range Check transmission on an individual memory channel while leaving ordinary voice TX and FSK reception available.
- **No Roger** suppresses the selected Roger beep or MDC tail on an individual memory channel.
- The radio-wave icon indicates that FSK TX is permitted on that memory channel.
- The musical-note icon indicates that the global Roger/MDC selection is active and permitted on that memory channel.

These settings appear as normal memory-list columns and under **Properties → Extra** in the custom CHIRP module.

![FSK and Roger status symbols on the radio screen](docs/screenshots/radio_main_fsk_roger_signs.png)

### Spectrum

Open Spectrum with **F + 5**.

- From MR mode it scans valid stored memories and displays the selected channel name and frequency.
- From VFO mode it scans a continuous frequency range.
- VFO mode offers 16, 32, 64, 128, 256, 512 and 1024 samples. Up to 128 it
  keeps Armel's one-measurement-per-column behaviour. Wider modes collect the
  current sweep in a hidden buffer and publish complete 128-column snapshots,
  so partial scans and older noise peaks cannot flatten or perforate the graph.
- Memory Spectrum uses the same manual scale depth and complete-sweep buffering
  when more than 128 stored channels are scanned.
- Press **PTT** on a peak to stop and listen.
- Press **MENU** while listening to inspect or adjust LNA/PGA controls.
- Press **PTT** again to open the stored MR channel or transfer a VFO peak to the active VFO; this does not transmit.
- **UP/DOWN** resumes scanning, **EXIT** returns and **SIDE1** temporarily excludes the current peak.

![Stored-channel spectrum activity](docs/screenshots/memory_spectrum.png)

### Multiboot

Hold **MENU while powering on** to open the firmware-slot selector.

- On first use, GOGUFW creates a one-time backup of the Main firmware in slot 0. Do not interrupt `Init Main`.
- Slot images are completely CRC-checked before internal Flash is erased.
- Each slot uses a private settings bank by default, including Messenger settings/drafts and FM station names.
- `SetCfg` can deliberately pair a slot with a compatible settings bank.
- Calibration and the boot logo remain shared.
- GOGUFW can run as Main or from a slot and uses the official F4HWN multiboot image format.

## Quick shortcuts

| Function | Shortcut |
| --- | --- |
| Messenger | **F + MENU** |
| HEARD / Range Check | **F + 7** |
| CALLTX | **F + 9** |
| Broadcast FM | **F + 0**; requires both `FMVFO.app` and `FMMemory.app` |
| Search Frequency | **F + 4**; requires the release's `Search.app` |
| Search Tone | **F + STAR**; requires the release's `Search.app` |
| Spectrum | **F + 5** |
| Backlight override cycle | **F + 8**: always on → always off → saved strategy |
| Keypad lock | Hold **F** |
| RF Log Lite | Assign **RF LOG** to a side key |
| Multiboot | Hold **MENU** while powering on |

## CHIRP

Use the module that matches the firmware release. For GOGUFW 5.1.0:

1. Start CHIRP and choose **File → Load Module**.
2. Select `GOGUFW_5.1.0_chirp_module.py`.
3. Download the radio using **Quansheng → UV-K1 / UV-K5 V3 GOGUFW Messenger**.
4. Edit channels, side-key actions, Messenger/Call settings, FM names,
   `No FSK TX`, `No Roger`, `Scrambler` and `Compander` as required.
5. Upload the completed image to the radio.

The firmware and module support the radio's 1024 memory-channel layout. Do not use an older GOGUFW module with this release: an older module may not understand newer key-action or channel fields and can overwrite them.

## Build from source

The GOGUFW-5.1.0 preset requires CMake, Ninja and the ARM GNU Embedded toolchain (`arm-none-eabi-gcc`):

```bash
cmake --preset GOGUFW-5.1.0 --fresh
cmake --build --preset GOGUFW-5.1.0
```

The build emits `build/GOGUFW-5.1.0/gogufw.5.1.0.bin` with its matching firmware assets. Build the paired FM apps by running `build.sh` in
`App/apps/fm` and `App/apps/fmmemory`; they produce `FMVFO.app` and
`FMMemory.app` respectively. See `BUILD_VSCODE_MAC.md` or
`BUILD_WITH_VSCODE.md` for environment setup.

## Credits and license

GOGUFW is not a clean-room firmware. It builds on several generations of
Quansheng community work, and the attribution below describes the parts that
directly reached this project or served as a documented design reference.

| Project / contributor | Contribution used by GOGUFW |
| --- | --- |
| [Dual Tachyon](https://github.com/DualTachyon/uv-k5-firmware) | Original open UV-K5 firmware foundation, hardware drivers and AirCopy/FSK plumbing that GOGUFW's Messenger RF layer adapts on the BK4829 platform. |
| [OneOfEleven](https://github.com/OneOfEleven/uv-k5-firmware-custom) | Core custom-radio work inherited through the firmware lineage, including the AM-fix and low-level radio foundations. |
| [fagci](https://github.com/fagci/uv-k5-firmware-fagci-mod) | Original Spectrum Analyzer implementation inherited and further adapted through egzumer and F4HWN. |
| [egzumer](https://github.com/egzumer/uv-k5-firmware-custom) | The custom-firmware base that brought together the OneOfEleven modifications, fagci Spectrum and the broader extended radio feature set. |
| [Armel / F4HWN](https://github.com/armel/uv-k1-k5v3-firmware-custom) | The direct Fusion base for GOGUFW, including the UV-K1/UV-K5 V3 integration, radio/UI improvements, Action Picker, official multiboot implementation and the original RF Log feature that inspired GOGUFW's compact RF Log Lite. |
| [muzkr](https://github.com/muzkr/uv-k1-k5v3-firmware-custom) | Joint UV-K1/UV-K5 V3 PY32F071 port, board support, drivers and external SPI-flash/settings work used by the current platform. |
| [mrkusypl](https://github.com/mrkusypl/uv-k1-k5v3-firmware-custom) and [Tunas1337](https://github.com/Tunas1337) | Upstream optimization, FM/UI/Spectrum and hardware-support work incorporated through the F4HWN base. |
| [joaquimorg](https://github.com/joaquimorg/UV-KX-firmware) and [Kamil / NUNU](https://github.com/kamilsss655/uv-k5-firmware-custom) | Earlier UV-K5 radio-to-radio Messenger work that helped establish the feature and provided comparison material. NUNU's manual Spectrum behavior also served as a reference while correcting GOGUFW's manual mode. GOGUFW uses its own packet format, storage, UI, wake/ACK logic and multi-radio Range Check implementation. |
| [Gogu-Qs](https://github.com/Gogu-Qs) | GOGUFW-specific Messenger, HEARD, multi-radio Range Check, wake/ACK/PONG reliability work, the CALLTX feature and melodies, FM names and Live RSSI, channel policies, UI adaptations and CHIRP integration. CALLTX uses the inherited low-level tone/TX audio path, but its feature design, melodies, selection/preview behavior and user interface are GOGUFW work. RF Log Lite was inspired by Armel's RF Log and independently reimplemented as a smaller 20-entry RAM-only version for GOGUFW. |

Special thanks to [lohtse](https://github.com/lohtse),
[mkalin22](https://github.com/mkalin22), Konstantin Leibovitch and
[Robby69](https://github.com/robby69), as well as the other community members
who supplied reproducible real-radio reports, build-configuration feedback and
regression testing for Messenger, Range Check, Spectrum, FM and radio safety.

The main firmware is distributed under the
[Apache License 2.0](LICENSE). Copyright and license headers already present in
individual source files remain in force. Bundled third-party components retain
their own licenses, including Arm CMSIS (Apache-2.0), CherryUSB (Apache-2.0) and
mpaland's embedded printf (MIT). See [NOTICE](NOTICE) and the license files in
the respective component directories for details.

This firmware is provided as-is. Users are responsible for complying with the licensing, frequency, power and emission rules applicable in their jurisdiction.
