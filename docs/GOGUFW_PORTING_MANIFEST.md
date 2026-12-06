# GOGUFW 5.0.0 porting manifest

GOGUFW 5.0.0 is based on the unmodified F4HWN v7.0.0 Fusion architecture.
The port is feature-based: an older GOGUFW file is never copied wholesale over
its v7 counterpart when that would remove newer upstream behavior.

## Upstream baseline that must remain

- Fusion's categorized menu and action picker.
- Firmware UI assets, `SetFnt`, the packaged FWAT/FWA1 release format and all
  per-firmware asset validation.
- Overlay ABI major 1 and upstream API levels 1 through 4 at their exact
  published offsets.
- 64 public overlay-app slots, direct numeric selection, app hand-off, config
  proxy, power-off resume and the v7 app collection.
- Multiboot, hot configuration-bank switching and separate firmware assets for
  every firmware slot.
- Full Watch, mixed/named scan lists, v7 scanning changes and channel layout.
- K5Viewer/USB improvements, live GPS services and the Tab5/Cardputer protocol
  behavior present in the firmware.
- v7 LTO, RAM-stub checks, alignment/volatile fixes and safety hardening.
- Every v7 radio, UI, application and decoder fix unless a GOGUFW change is a
  deliberate correction of the same behavior and remains valid on v7.

## GOGUFW features to port

### Core user features

- Messenger UI, packet format and RF sidecar.
- Persistent Messenger configuration plus the new Message Vault for inbox,
  outbox, ACK state, read/delete state and drafts.
- CALLTX with its validated modulation levels, non-blocking/interruption-safe
  previews and Messenger coexistence.
- F4HWN's full RX/TX Log is the preferred implementation. GOGUFW RF Log Lite
  is the size-pressure fallback; the two implementations are never enabled at
  the same time.
- GOGUFW scrambler behavior and the Sonic-compatible BK4829 register mapping.
- Live DTMF display/handling.
- GOGUFW action-picker entries and shortcuts.
- Memory Spectrum, scan-list filtering and the GOGUFW spectrum layout/RF
  recalibration fixes.
- GoGu UI alignment, status, unlock-notice and battery-label fixes.
- FM RSSI/update fixes, station-name persistence and FM overlay workflow.
- REGA/CALLTX support and shared text-input/editor helpers.

### Radio and safety corrections

- Missed squelch-close recovery after Messenger FSK receive.
- Forced safety beeps when TX is blocked.
- Channel-policy and CALLTX fixes.
- FM cleanup when leaving custom applications.
- Spectrum recalibration after RF-profile changes.
- Any later hardware-tested RF, audio-level, interrupt or state-restoration fix
  not already superseded by v7.

### Overlay applications and workflows

- GOGUFW Search workflow only where it adds behavior not supplied by the v7
  memory/VFO/handoff APIs.
- Broadcast FM and FM Memory custom behavior, rebased on the v7 overlay API.
- Sonde Find including 5/10 kHz modes and visible step labels.
- Sonde MTS01 and the uncommitted decoder work from the preserved working tree,
  after its source state is captured without changing that tree.
- GOGUFW APRS callsign, tuning, editor landing page and shared-editor behavior
  where v7 has not already implemented an equivalent or better solution.
- ACARS identification/catalog fixes and other GoGu-specific app metadata.

### Platform work

- Protected atomic A/B system modules at the new non-overlapping addresses.
- A new system-bundle command family that does not collide with v7 firmware
  assets (`0x0750..0x0757`).
- GOGUFW loader support for FWAT/FWA1, 64 apps, protected system modules and
  Message Vault backup/restore.
- Matching CHIRP driver/settings support.

## Conflict-resolution rules

1. Preserve the v7 public ABI byte-for-byte; append a GOGUFW API level only for
   services that cannot be expressed through upstream API 4.
2. Prefer v7 hand-off, memory query/stage, VFO stage, serial and config-proxy
   services over older private equivalents.
3. Do not restore deleted resident implementations when v7 intentionally moved
   the same feature to a maintained overlay app, unless GOGUFW requires a
   documented always-resident behavior.
4. Keep upstream menu categorization. GOGUFW items are inserted into the proper
   existing category rather than reintroducing the flat legacy menu.
5. Keep upstream assets in external flash. New GOGUFW static UI tables use
   `FW_ASSET` where appropriate; hot ISR/DMA tables remain resident.
6. A behavior is considered superseded only after source comparison and a build
   or focused test demonstrates that the v7 implementation covers the GoGu
   intent.
7. No source or generated artifact is taken from the old working directories by
   modifying them. They remain read-only references throughout the port.

## RF log selection gate

The initial GOGUFW 5.0.0 builds keep F4HWN's complete RX/TX Log, including its
K5Viewer/export integration. On the clean v7-based preset, enabling the full log
costs 5,616 bytes of internal flash and 248 bytes of statically allocated RAM:

| Build | Internal flash | Static RAM |
| --- | ---: | ---: |
| Full F4HWN RX/TX Log | 107,484 B | 12,528 B |
| RX/TX Log disabled | 101,868 B | 12,280 B |

The final choice is made only after all intended GOGUFW features have been
ported. The full log remains if the release configuration:

- links with at least 2 KiB internal-flash headroom;
- passes runtime stack-watermark and high-load Messenger/RX/TX tests;
- fits the firmware-asset partition; and
- does not overlap the Message Vault or any protected external-flash region.

If any of these conditions fails, the full log is replaced by RF Log Lite and
the shared K5Viewer/export path is adapted where practical. Reducing Message
Vault capacity or using its partition as RF-log overflow is not an acceptable
way to retain the full log.

## Explicitly retired features

- Survival Mode was deliberately removed from the working GOGUFW line. Its
  feature code, menu entries, settings and documentation must not be restored
  during the v7 port. Independent TX-safety fixes that are used outside
  Survival Mode remain eligible for porting.

## Verification gate for every port batch

- The current GOGUFW firmware preset builds with the v7 asset pack.
- Relevant host/unit tests pass.
- Flash, RAM and firmware-asset usage are recorded.
- Published overlay API offsets and v7 app compatibility remain unchanged.
- External-flash partition assertions pass.
- The categorized menu remains enabled in the preset.
