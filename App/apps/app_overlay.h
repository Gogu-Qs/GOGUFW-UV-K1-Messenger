/* Copyright 2026 Armel F4HWN
 * https://github.com/armel
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */

/*
 * Overlay-app loader (POC).
 *
 * A leaf, modal app is a self-contained blob held in the external SPI flash. To
 * run it the loader validates the header + code CRC, copies the code into the
 * 4 KiB overlay (the PY25Q16 sector cache, shared VMA with the multiboot RAM
 * stub), and calls its entry point. The blob runs from RAM and reaches every
 * resident service through app_api_t. The loader never touches the internal
 * application flash, so a corrupt or incompatible blob is only refused (header/CRC
 * mismatch) or crashes into a watchdog reset.
 *
 * This is NOT a security sandbox. The CRC is an integrity check, not authentication,
 * and a launched app is TRUSTED NATIVE CODE: it runs privileged with full access to
 * memory and peripherals (no MPU, no crypto auth), so a malicious or buggy app CAN
 * brick the radio - e.g. by driving the internal-flash controller itself. Only
 * install apps you trust.
 *
 * External-flash "Apps" region (carved from the free space in the PY25Q16 map,
 * after the multiboot markers and before the Sonic 4K reserve):
 *
 *   0x102000  slot 0   ]  48 slots x 8 KiB = 384 KiB
 *   0x104000  slot 1   ]  each slot: 4 KiB header sector + 4 KiB code
 *     ...              ]
 *   0x160000  slot 47  ]
 *
 * Header sector layout (slot-relative):
 *
 *   0x000  app_header_t (64 B)
 *   0x040  per-app config staged by cfg_save (16 B)
 *   0x050  name of the app that config belongs to (16 B, reserved up to 0x0FF);
 *          kept with the config when the slot is erased for an update
 *   0x100  read-only assets (API level 2, up to 3840 B, CRC-checked at launch)
 *   0x1000 code (<= 4 KiB, copied into the overlay RAM)
 *
 * Host tooling (APP_SlotErase/Write/Info) touches the external flash only and is
 * never brick-critical; a bad slot is simply refused at launch by the CRC check.
 */

#ifndef APPS_APP_OVERLAY_H
#define APPS_APP_OVERLAY_H

#include <stdint.h>
#include <stdbool.h>
#include "app_api.h"
#include "gogufw_storage.h"

/* ---- external-flash Apps region ---- */
#define APP_REGION_BASE   GOGU_APP_REGION_BASE /* first app slot                  */
#define APP_SLOT_STRIDE   0x00002000u   /* 8 KiB per slot                        */
#define APP_CODE_OFFSET   0x00001000u   /* code starts after the 4 KiB header sector */
#define APP_SECTOR_SIZE   0x00001000u   /* external NOR erase granularity        */
#define APP_SLOT_COUNT    64u
#define APP_SLOT_BASE(s)  (APP_REGION_BASE + (uint32_t)(s) * APP_SLOT_STRIDE)

/* ---- overlay RAM budget: the PY25Q16 4 KiB sector cache reused as workspace.
 * The link VMA itself is pinned in Core/py32f071xb.ld (ORIGIN+0x280) and passed
 * via compile-app.sh; the loader checks each blob's link_vma against it. ---- */
#define APP_OVERLAY_MAX   0x00001000u   /* 4 KiB                                 */

/* ---- read-only assets, served by api->asset_read (API level 2) ----
 * Literal values so pack_app.py can parse them; checked against the slot
 * geometry by static asserts in app_overlay.c. */
#define APP_ASSET_OFFSET  0x00000100u   /* assets start in the header sector     */
#define APP_ASSET_MAX     0x00000F00u   /* up to the end of the header sector    */

/* ---- blob header (64 bytes, little-endian; see App/apps/pack_app.py) ---- */
#define APP_MAGIC         0x31504146u   /* "FAP1"                                */
#define APP_HDR_VERSION   1u
#define APP_FLAG_COMMITTED   0x0001u
#define APP_FLAG_SCREEN_SAVER 0x0002u
#define APP_FLAG_EXIT_TO_MAIN 0x0004u   /* leave the Apps menu when the app returns */
#define APP_FLAG_SAVE_SCREEN 0x0008u
#define APP_SCREEN_SAVE_LEN  1024u
#define APP_FLAG_SHORTCUT_SHIFT 8u
#define APP_FLAG_SHORTCUT_MASK  0x0F00u
#define APP_NAME_LEN      16
#define APP_VERSION_LEN   16

#if defined(ENABLE_FEAT_F4HWN_OVERLAY_APPS) && defined(ENABLE_FMRADIO)
/* True while a Broadcast FM overlay owns BK1080/audio.  The resident receive
 * path uses this to give the selected transceiver channel priority. */
bool APP_FmOverlayActive(void);
#endif

#define APP_SHORTCUT_SEARCH_FREQ 0x01u
#define APP_SHORTCUT_FOXHUNT  0x02u
#define APP_SHORTCUT_BEACON   0x04u
#define APP_SHORTCUT_SEARCH_TONE 0x08u
#define APP_SHORTCUT_SEARCH   0x09u
#define APP_SHORTCUT_TONECALL 0x03u
/* Dedicated IDs: FM/BEAM must not steal Search Freq/Tone's quick keys. */
#define APP_SHORTCUT_FM       0x0Au
#define APP_SHORTCUT_BEAM     0x0Bu
#define APP_SHORTCUT_FM_MEMORY 0x0Cu

/* Optional resident facilities an app may require.  Requirements live in the
 * previously reserved header bytes, so app_header_t remains 64 bytes. */
#define APP_CAP_FM            0x00000001u
/* Retired: the v6.0.0 BEAM bridge (resident FSK send/receive).  No longer
 * advertised, so a v6.0.0 Beam.app is refused with APP_ERR_CAP. */
#define APP_CAP_BEAM          0x00000004u
#define APP_CAP_SYSINFO       0x00000008u
/* BEAM channel bridge only (beam_prepare/get/save/draw); the app drives the
 * FSK modem itself through bk_read/bk_write. */
#define APP_CAP_BEAM2         0x00000010u
/* Declarative cross-app configuration bridge used by current APRS Edit/TX. */
#define APP_CAP_CFG_PROXY     0x00000020u
#define APP_CAP_SERIAL        0x00000040u
/* GOGU extension level 2: shared insertion text editor and visible caret. */
#define APP_CAP_GOGU_TEXT     0x40000000u
/* GOGUFW's separately versioned extension table. It is discovered through the
 * official asset_read service and never occupies future F4HWN API offsets. */
#define APP_CAP_GOGU_EXT      0x80000000u

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS
bool APP_AfCaptureYieldAdc(void);
void APP_AfCaptureResumeAdc(void);
#endif

/* Aligned RAM objects; app_overlay.c pins every serialized field offset. */
typedef struct {
    uint32_t magic;                    /* APP_MAGIC                              */
    uint16_t hdr_version;              /* APP_HDR_VERSION                        */
    uint8_t  abi_major;                /* required ABI family                    */
    uint8_t  api_min;                  /* minimum append-only API level          */
    uint32_t code_size;               /* bytes of code, <= APP_OVERLAY_MAX      */
    uint32_t code_crc32;              /* CRC-32 (zlib) over code_size bytes     */
    uint16_t entry_off;               /* entry offset within the code (0)       */
    uint16_t flags;                   /* APP_FLAG_COMMITTED, ...                */
    char     name[APP_NAME_LEN];      /* human-readable, NUL-terminated         */
    char     version[APP_VERSION_LEN];/* app version string                     */
    uint32_t link_vma;                /* RAM VMA the code was linked at         */
    uint32_t required_caps;           /* APP_CAP_* required by this app         */
    uint16_t asset_size;              /* bytes at APP_ASSET_OFFSET, 0 = none    */
    uint16_t asset_crc;               /* low 16 bits of the assets' CRC-32      */
} app_header_t;

enum {
    APP_OK = 0,
    APP_ERR_SLOT,           /* slot index out of range                */
    APP_ERR_MAGIC,          /* no/invalid header                      */
    APP_ERR_ABI,            /* ABI family/API level mismatch          */
    APP_ERR_NOT_COMMITTED,  /* image not marked complete              */
    APP_ERR_SIZE,           /* code_size or asset_size out of range   */
    APP_ERR_CRC,            /* code or asset CRC mismatch             */
    APP_ERR_VMA,            /* overlay buffer not at the link VMA     */
    APP_ERR_AUTH,           /* host write refused: timestamp mismatch */
    APP_ERR_CAP,            /* required firmware capability missing   */
    APP_CHAIN_ABORTED,      /* compatibility result for guarded chains */
};

/* Read + validate a slot header (no CRC of the code). */
uint8_t APP_ValidateSlot(uint8_t slot, app_header_t *out_header);

/* Validate, load into the overlay, verify the code CRC, and run the app.
 * Returns when the app exits; the internal flash is never touched. */
uint8_t APP_LaunchOverlay(uint8_t slot);
void APP_RecoverOverlayConfig(void);

/* Set when an app stages a VFO or memory selection for the main radio. */
extern bool gAppVfoExit;

/* Launch the installed app advertising this shortcut ID. */
uint8_t APP_LaunchOverlayShortcut(uint8_t shortcut);

/* Cached availability of apps exposed as resident quick actions. */
uint8_t APP_OverlayShortcutMask(void);
bool APP_OverlayShortcutInstalled(uint8_t shortcut);

/* Shared modal launcher helpers used by the Apps menu. */
extern uint8_t gAppLastSlot;
bool APP_WaitKeyRelease(void);

/* Host-tool slot management (external flash only, never brick-critical). */
uint8_t APP_SlotInfo(uint8_t slot, app_header_t *out_header);
uint8_t APP_SlotErase(uint8_t slot, bool preserve_config);
uint8_t APP_SlotTransfer(uint8_t slot, uint32_t offset, void *data, uint16_t len, bool read);

/* Change token used by the modal Apps selector.  A completed host install is
 * published after validation; erasing a slot publishes directly. */
uint8_t APP_SlotRevision(void);
void APP_NotifySlotChanged(void);


#endif /* APPS_APP_OVERLAY_H */
