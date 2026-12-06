# GOGUFW 5.0.0 external-flash layout

This document fixes the private external-flash allocation used by GOGUFW
5.0.0. The base firmware is F4HWN v7.0.0. All addresses are physical PY25Q16
addresses and all partitions are aligned to the 4 KiB erase-sector size.

## Goals

- Preserve all F4HWN v7 firmware slots, configuration banks, 64 overlay-app
  slots, per-firmware asset zones, and the Sonic 4K interoperability reserve.
- Keep GOGUFW system modules outside public overlay-app slots.
- Preserve Messenger inbox, outbox, acknowledgement state, read state, deletes,
  and drafts across resets, power loss, firmware updates, and multiboot changes.
- Refuse to overwrite an unknown or foreign partition signature.
- Detect future upstream map growth at build time instead of silently
  overlapping it.

## Physical map

| Start | End | Size | Owner / purpose |
| --- | --- | ---: | --- |
| `0x000000` | `0x101FFF` | 1032 KiB | F4HWN configuration, calibration, firmware slots and multiboot state |
| `0x102000` | `0x181FFF` | 512 KiB | F4HWN v7 public overlay apps, 64 x 8 KiB |
| `0x182000` | `0x191FFF` | 64 KiB | GOGUFW System Bundle A |
| `0x192000` | `0x1A1FFF` | 64 KiB | GOGUFW System Bundle B |
| `0x1A2000` | `0x1B1FFF` | 64 KiB | Reserved for GOGUFW migration / future formats |
| `0x1B2000` | `0x1C1FFF` | 64 KiB | GOGUFW Message Vault |
| `0x1C2000` | `0x1C9FFF` | 32 KiB | Reserved guard / future GOGUFW data |
| `0x1CA000` | `0x1DDFFF` | 80 KiB | F4HWN v7 per-firmware UI assets, 5 x 16 KiB |
| `0x1DE000` | `0x1FFFFF` | 136 KiB | Sonic 4K interoperability reserve; never use |

The read-only `FlashMapGOGU.app` overlay shows five separate GOGUFW
cards between the public app slots and the firmware assets. Key **9** jumps
directly to **MESSENGER**, the full Message Vault allocation.

The private area begins exactly after the current 64 public app slots. The
firmware must pin the public app count to 64 and statically assert that the end
of the GOGUFW guard area is no higher than `MB_ASSET_REGION_BASE`.

No address can be guaranteed safe from an arbitrary third-party firmware or a
full-chip restore. The guarantees here are instead:

1. F4HWN v7.0.0 normal app, firmware-slot and firmware-asset operations do not
   touch the GOGUFW partitions.
2. GOGUFW recognizes its message banks by magic, format version, declared
   sector count, complemented generation and header CRC before writing them.
3. GOGUFW refuses a non-erased partition with an unknown signature.
4. UV Studio/GOGUFW loader shows the private ranges and preserves them during
   normal update operations.
5. Factory restore and explicit full-chip restore remain destructive operations
   and must warn that messages and GOGUFW modules will be erased.

## System bundles

The existing atomic A/B design is retained. Each 64 KiB bank contains one
8 KiB manifest/reserved slot followed by seven normal 8 KiB FAP1 module slots.
The current bundle addresses at `0x122000` and `0x132000` must not be reused:
they overlap F4HWN v7 public app slots.

The old GOGUFW `0x0750..0x0757` command family also must not be reused because
F4HWN v7 assigns it to firmware-asset management. A new, audited command range
will be assigned to system-bundle info, erase, write and validation.

## Message Vault

The Message Vault is shared user data, not firmware-slot data. Messages should
therefore survive switching firmware slots and configuration banks. Every
record includes the sender/recipient identity (and, where needed, a profile or
callsign key), so the UI can filter records for the active Messenger identity.

The vault is an append-only journal. Existing records are never rewritten in
place. Logical changes append events:

- inbox message received;
- outbox message queued;
- outbox status changed (pending/acked/failed);
- acknowledgement source added;
- inbox read/unread state changed;
- inbox or outbox message deleted;
- draft slot set or cleared;
- checkpoint/compaction record.

### Sector layout

- `0x1B2000..0x1B3FFF`: journal bank A (8 KiB).
- `0x1B4000..0x1B5FFF`: journal bank B (8 KiB).
- `0x1B6000..0x1C1FFF`: reserved expansion/wear-leveling space.

The newest valid superblock is selected by generation. A superblock is valid
only when its magic, format version, partition size, generation complement and
CRC match. A new superblock is written and verified before the older one is
retired.

Each journal record has a fixed header, bounded payload, sequence number and
CRC. Its commit marker is programmed last. An interrupted write is ignored at
boot. Garbage collection copies the live state to an erased destination sector,
commits the destination, and only then erases obsolete sectors.

The GOGUFW 5.0.0 default retention limits are deliberately higher than the
legacy RAM-only implementation:

- 32 inbox messages;
- 16 outbox messages including status and up to three ACK sources;
- 8 drafts;
- duplicate detection keys (`from` + message ID);
- unread and deleted state.

These limits are policy, not the physical journal limit. They must be named
compile-time constants so a later release can change retention without changing
the on-flash format. When a category reaches its limit, garbage collection
retains the newest live records and drops the oldest deleted/read records first;
unread inbox entries and pending outbox entries are never silently evicted.

The firmware must not expand the current RAM arrays to these capacities. A full
128-entry inbox plus 64-entry outbox would consume most of the 16 KiB MCU RAM.
Instead, boot builds a compact index containing record address, sequence, ID and
state. Message text and ACK details are fetched from external flash only for the
currently displayed/listed page. A small page cache may be used, but the vault
remains the source of truth.

The two 8 KiB banks hold the configured live set with update workspace.
Compaction copies it to the inactive erased bank and commits its generation
before it becomes active. The remaining partition is kept for a later format.

`age_seconds` is not a durable timestamp: the radio has no reliable real-time
clock while powered off. Ordering and message sequence are durable; displayed
age after a cold boot must be described as session age unless a trusted host
timestamp is added later.

## Migration

The current firmware stores Messenger configuration and drafts in the logical
`0x012000` sector (banked for multiconfig banks 1..4), while inbox and outbox
records exist only in RAM.

On first GOGUFW 5.0.0 boot:

1. If no valid Message Vault exists, initialize it atomically.
2. Seed eight English default drafts; legacy drafts are deliberately not
   imported.
3. Import the legacy Messenger identity/settings only.
4. Treat the valid vault bank header as the one-time initialization marker, so
   saved or deliberately cleared drafts are never reset by a firmware update.
5. Never erase the legacy sector automatically; removal is a later explicit
   migration step.

There are no old persistent inbox/outbox records to migrate because the current
implementation stores those arrays only in RAM.

## Required build and host checks

- Compile-time assertions for every partition boundary and sector alignment.
- Tests for torn records at every byte boundary and interrupted compaction.
- Tests for generation wrap, corrupt CRCs, duplicate messages and message-ID
  wrap.
- Tests proving app slot 63, firmware asset slot 0/4 and both GOGUFW system
  banks do not overlap.
- Loader support for backing up and restoring the Message Vault separately.
- Loader warnings before factory/full-flash restore.
- Real-radio power-cut tests during inbox append, outbox status update, draft
  save and garbage collection.
