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

#include "apps/app_overlay.h"
#include "apps/app_config_proxy.h"
#include "apps/aprs_profile.h"

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS

#include <string.h>
#include <stddef.h>   /* offsetof */
#include "py32f0xx.h"

#include "driver/bk4819.h"
#include "driver/bk4819-regs.h"
#ifdef ENABLE_FMRADIO
#include "driver/bk1080.h"
#include "app/fm.h"
#endif
#include "driver/keyboard.h"
#include "driver/mb_flash.h"
#include "driver/py25q16.h"
#include "driver/st7565.h"
#include "driver/system.h"
#include "driver/backlight.h"
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
#include "k5viewer.h"
#endif
#include "app/app.h"
#include "app/common.h"
#include "app/scanner.h"
#include "app/text_input.h"
#ifdef ENABLE_MESSENGER
#include "app/messenger_rf.h"
#include "app/messenger_store.h"
#endif
#include "ui/helper.h"
#include "ui/main.h"
#include "ui/status.h"
#include "ui/ui.h"
#include "board.h"
#include "audio.h"
#include "dcs.h"
#include "functions.h"
#include "frequencies.h"
#include "fw_assets.h"
#include "radio.h"
#include "scheduler.h"
#include "stack_usage.h"
#include "helper/battery.h"
#include "settings.h"
#include "misc.h"   /* dBmCorrTable */
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
#include "version.h"
#endif
#ifdef ENABLE_USB
#define APP_SERIAL 1
#include "app/uart.h"
#include "driver/vcp.h"
#endif

_Static_assert(sizeof(app_header_t) == 64u && _Alignof(app_header_t) == 4u,
               "app_header_t must stay 64 bytes with word alignment");
_Static_assert(offsetof(app_header_t, magic) == 0u &&
               offsetof(app_header_t, hdr_version) == 4u &&
               offsetof(app_header_t, abi_major) == 6u &&
               offsetof(app_header_t, api_min) == 7u &&
               offsetof(app_header_t, code_size) == 8u &&
               offsetof(app_header_t, code_crc32) == 12u &&
               offsetof(app_header_t, entry_off) == 16u &&
               offsetof(app_header_t, flags) == 18u &&
               offsetof(app_header_t, name) == 20u &&
               offsetof(app_header_t, version) == 36u &&
               offsetof(app_header_t, link_vma) == 52u &&
               offsetof(app_header_t, required_caps) == 56u &&
               offsetof(app_header_t, asset_size) == 60u &&
               offsetof(app_header_t, asset_crc) == 62u,
               "FAP1 field offsets must match existing apps and host tools");
_Static_assert(sizeof(app_api_t) <= UINT16_MAX, "app_api_t size field overflow");
_Static_assert(APP_ASSET_OFFSET + APP_ASSET_MAX == APP_CODE_OFFSET,
               "assets must end where the code sector starts");
_Static_assert(APP_ASSET_MAX <= APP_OVERLAY_MAX,
               "assets are CRC-checked through the overlay buffer");
_Static_assert(APP_SLOT_BASE(APP_SLOT_COUNT) == GOGU_APP_REGION_END &&
               GOGU_APP_REGION_END == GOGU_SYSTEM_A_BASE,
               "public overlay slots overlap GOGUFW private storage");

enum {
    APP_AVAILABLE_CAPS = APP_CAP_CFG_PROXY
                       | APP_CAP_GOGU_TEXT
                       | APP_CAP_GOGU_EXT
#ifdef ENABLE_FMRADIO
                       | APP_CAP_FM
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
                       | APP_CAP_BEAM2
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
                       | APP_CAP_SYSINFO
#endif
#ifdef APP_SERIAL
                       | APP_CAP_SERIAL
#endif
};

/* Keep the small zero-initialized state together so callbacks can address it
 * from one base. The nonzero RNG seed stays separate to keep this in .bss. */
static struct {
    VFO_Info_t *saved_rx;
    VFO_Info_t *saved_tx;
    VFO_Info_t *saved_current;
    uint16_t loaded_entry_off;
    uint16_t asset_size;
    uint16_t cfg_target_offset;
    uint32_t cfg_target_magic;
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    uint16_t beam_pending_channel;
#endif
    uint32_t pending_vfo; /* Memory index or a receive frequency in 10 Hz units. */
    uint8_t run_slot;
    uint8_t cfg_len;       /* staged length; 0 = nothing to commit */
    bool journal_ready, journal_pending;
    uint16_t journal_off;
    uint32_t journal_tick;
    bool allow_screen_saver;
    bool screen_saver_wake;
    bool saved_dual_watch_active;
    bool saved_schedule_dual_watch;
    uint16_t saved_dual_watch_countdown;
#ifdef ENABLE_FMRADIO
    bool fm_dirty;
    bool fm_names_erase;
    bool fm_name_pending;
    bool fm_suspended;
    bool fm_host_active;
    uint8_t fm_key;
    uint8_t fm_rx_f_ticks;
    uint8_t fm_resume_ticks;
    uint8_t fm_tune_guard_ticks;
    uint8_t fm_name_channel;
    char fm_name[16];
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    bool beam_dirty;
#endif
    bool mr_dirty;
    bool shortcuts_cached;
    uint8_t shortcut_mask;
    uint8_t shortcut_found;
    uint8_t shortcut_slots[8];
    uint8_t launch_shortcut;
    uint8_t chain_target;
    uint8_t slot_revision;
    uint8_t cfg_target;
    uint8_t cfg_proxy_len;
    bool cfg_proxy;
    bool gogu_ext_allowed;
    bool legacy_gogu_api;
#ifdef ENABLE_GOGUFW_SYSINFO_QR
    bool sysinfo_qr_override;
#endif
    uint8_t handoff_next;
    uint8_t handoff_from;
    uint8_t handoff_len;
    bool handoff_unread;
#ifdef APP_SERIAL
    uint32_t serial_read_total;
    uint8_t serial_evt;
    uint8_t serial_enum;
    bool serial_used;
#endif
    uint8_t saved_rx_vfo;
    /* Slot and length prefix, staged config bytes, then the journal CRC. */
    uint8_t cfg_record[2u + APP_CONFIG_PROXY_MAX + 2u];
} app_state;

static inline uint8_t *app_cfg_data(void)
{
    return app_state.cfg_record + 2u;
}

/* A staged official API-4 memory selection returns the Apps menu to MAIN. */
bool gAppVfoExit;

/* Keep the GOGU extension table at a stable internal-Flash address.  GOGU
 * overlays retain this pointer while they run; staging the table through the
 * external asset reader made those apps uniquely vulnerable to corruption. */
static const gogu_api_t gogu_api_asset FW_ASSET;
static gogu_api_t runtime_gogu_api;
static TEXT_INPUT_Editor_t app_text_editor;

static void app_set_text_editor_cursor(uint8_t cursor)
{
    UI_GOGU_TextEditorCursor = cursor;
}

static uint16_t app_text_editor_service(char *text, uint8_t max_len, uint8_t key, uint8_t action)
{
    if (action == APP_TEXT_START)
        TEXT_INPUT_Start(&app_text_editor, text, max_len);
    else if (action == APP_TEXT_SHORT)
        TEXT_INPUT_HandleKey(&app_text_editor, (KEY_Code_t)key);
    else if (action == APP_TEXT_LONG)
        TEXT_INPUT_HandleLongKey(&app_text_editor, (KEY_Code_t)key);
    else if (action == APP_TEXT_TICK_50MS)
        for (uint8_t i = 0u; i < 5u; i++) TEXT_INPUT_Tick(&app_text_editor);
    return (uint16_t)(TEXT_INPUT_GetDisplayCursor(&app_text_editor) |
                      ((uint16_t)app_text_editor.mode << 8));
}
extern uint64_t __aeabi_idivmod(int32_t n, int32_t d);
extern uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d);

static uint8_t app_read_validated_header(uint8_t slot, app_header_t *h);
static void app_journal_config(void);
static bool app_uses_legacy_gogu_api(const app_header_t *h);
static bool app_find_named_slot(const char *name, uint8_t name_len, uint8_t *slot_out);
static bool app_handoff(const char *name, const void *msg, uint8_t len);
static int16_t app_handoff_read(void *buf, uint8_t max, char *from);

/* ---- ABI wrappers: the few resident calls that are not a direct signature match ---- */

static void app_backlight_on(void)
{
    APP_ModalScreenSaverExit();
    BACKLIGHT_TurnOn();
}

static void app_blit_full(void);

static void app_backlight_update(void)
{
#ifdef ENABLE_FMRADIO
    if (app_state.fm_host_active && gNextTimeslice_500ms) {
        APP_AutoKeypadLockTick();
        if (gKeypadLocked && --gKeypadLocked == 0) {
            if (app_state.fm_suspended)
                gUpdateDisplay = true;
            else
                app_blit_full();
        }
    }
#endif
    APP_ModalBacklightTick(app_state.allow_screen_saver);
}

#ifdef ENABLE_FMRADIO
static uint8_t app_fm_key(KEY_Code_t key)
{
    const bool new_key = key != app_state.fm_key;
    app_state.fm_key = key;
    if (key == KEY_INVALID)
        return key;

    gKeyLockCountdown = gEeprom.AUTO_KEYPAD_LOCK * 30u;
    if (gEeprom.KEY_LOCK && !(key == KEY_PTT && !(gSetting_set_lck & SET_LCK_PTT))) {
        if (new_key) {
            gKeypadLocked = 4;
            if (app_state.fm_suspended)
                gUpdateDisplay = true;
            else
                app_blit_full();
        }
        if (key != KEY_F)
            return APP_KEY_INVALID;
    }
    if (app_state.fm_suspended && key == KEY_F) {
        if (new_key)
            app_state.fm_rx_f_ticks = 0;
        if (app_state.fm_rx_f_ticks < 8u && ++app_state.fm_rx_f_ticks == 8u)
            COMMON_KeypadLockToggle();
        return APP_KEY_INVALID;
    }
    return key;
}
#endif

static uint8_t app_get_key(void)
{
    app_journal_config();
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    /* Overlay apps run synchronously outside APP_Update(). Keep serial key
     * injection alive while an app owns the foreground loop. */
    K5VIEWER_ParseInput();
#endif
    const KEY_Code_t key = KEYBOARD_GetKey();

    if (app_state.screen_saver_wake) {
        if (key == KEY_INVALID)
            app_state.screen_saver_wake = false;
        return APP_KEY_INVALID;
    }

    if (!APP_IsScreenSaverDisplayed()) {
        if (key != KEY_INVALID)
            BACKLIGHT_TurnOn();   /* re-arm BLTime on activity, mirrors ProcessKey():
                                     overlay apps bypass the resident key handler, so
                                     the saver would otherwise fire mid-use. */
#ifdef ENABLE_FMRADIO
        if (app_state.fm_host_active)
            return app_fm_key(key);
#endif
        return (uint8_t)key;
    }

    if (key == KEY_INVALID)
        return APP_KEY_SAVER;

    app_backlight_on();
    if (key == KEY_PTT)
        return APP_KEY_PTT;

    app_state.screen_saver_wake = true;
    return APP_KEY_WAKE;
}

#ifdef ENABLE_FMRADIO
__attribute__((noinline))
static void app_fm_blit_notice(void)
{
    /* The shared notice touches pages 2 through 4. Keep those FM pages so
     * the screen can be restored even while the app is idle. */
    uint8_t under_popup[3][LCD_WIDTH];
    memcpy(under_popup, gFrameBuffer[2], sizeof(under_popup));
    UI_DisplayUnlockKeyboard(0);
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    K5VIEWER_Update(false);
#endif
    memcpy(gFrameBuffer[2], under_popup, sizeof(under_popup));
}
#endif

static void app_blit_full(void)
{
#ifdef ENABLE_FMRADIO
    if (app_state.fm_host_active && !app_state.fm_suspended && UI_UnlockNoticeActive()) {
        app_fm_blit_notice();
        return;
    }
#endif
    ST7565_BlitFullScreen();
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    /* Overlay apps bypass the main display loop that mirrors frames. */
    K5VIEWER_Update(false);
#endif
}

static void app_viewer_update(void)
{
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    K5VIEWER_Update(false);
#endif
}

static int8_t  app_nav_dir(uint8_t key)
{
    int8_t direction;

    if (key == KEY_UP)
        direction = 1;
    else if (key == KEY_DOWN)
        direction = -1;
    else
        return 0;

    return gEeprom.SET_NAV ? direction : -direction;
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
extern uint8_t _eflash_used;
extern uint8_t _ebss;
#endif
static void    app_led(bool on)        { BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, on); }

static void app_play_tone(uint16_t tone, uint16_t ms)
{
    BK4819_PrepareToPlayTone(true);
    AUDIO_AudioPathOn();
    BK4819_PlayToneRaw(tone, ms);
    AUDIO_AudioPathOff();
}

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
/* ---- optional BEAM radio/channel bridge -----------------------------------
 * The modal app owns the packet format, CRC, UI, state machine and the FSK
 * modem (plain BK4819 register sequences through bk_read/bk_write).  Resident
 * code only tunes the fixed channel and translates the stable ABI channel
 * structure, the parts which depend on VFO_Info_t. */
static VFO_Info_t app_beam_vfo;
static app_beam_channel_t app_beam_pending;

static void app_beam_prepare(void)
{
    const uint16_t channel = FREQ_CHANNEL_FIRST + BAND6_400MHz;
    RADIO_InitInfo(&app_beam_vfo, channel, DEFAULT_FREQ);
    app_beam_vfo.CHANNEL_BANDWIDTH = BANDWIDTH_NARROW;
    app_beam_vfo.OUTPUT_POWER = OUTPUT_POWER_LOW1;
    RADIO_ConfigureSquelchAndOutputPower(&app_beam_vfo);

    gRxVfo = &app_beam_vfo;
    gTxVfo = &app_beam_vfo;
    gCurrentVfo = &app_beam_vfo;
    RADIO_SetupRegisters(true);
}

/* Wire<->VFO fields that are a plain one-byte copy in BOTH directions.  Fields
 * that differ in width (frequency, offset, band) or are enum-typed on the VFO
 * side (modulation, code types, PTT-id) are excluded: enums are int-sized here
 * (no -fshort-enums), so a byte copy would truncate them.  Those stay as the
 * explicit width-converting assignments below.  Driving the byte fields from one
 * table collapses two near-identical copy blocks into a single shared loop. */
#ifdef ENABLE_DTMF_CALLING
#define APP_BEAM_BYTE_FIELDS_DTMF(F) F(dtmf_decoding_enable, DTMF_DECODING_ENABLE)
#else
#define APP_BEAM_BYTE_FIELDS_DTMF(F)
#endif
#define APP_BEAM_BYTE_FIELDS(F)                                 \
    F(rx_code,             freq_config_RX.Code)                 \
    F(tx_code,             freq_config_TX.Code)                 \
    F(tx_offset_direction, TX_OFFSET_FREQUENCY_DIRECTION)       \
    F(tx_lock,             TX_LOCK)                             \
    F(busy_channel_lock,   BUSY_CHANNEL_LOCK)                   \
    F(output_power,        OUTPUT_POWER)                        \
    F(channel_bandwidth,   CHANNEL_BANDWIDTH)                   \
    F(scanlist,            SCANLIST_PARTICIPATION)              \
    F(compander,           Compander)                          \
    APP_BEAM_BYTE_FIELDS_DTMF(F)

typedef struct { uint8_t wire_off, vfo_off; } app_beam_byte_map_t;

#define APP_BEAM_MAP_ROW(w, v) { offsetof(app_beam_channel_t, w), offsetof(VFO_Info_t, v) },
static const app_beam_byte_map_t app_beam_byte_map[] = {
    APP_BEAM_BYTE_FIELDS(APP_BEAM_MAP_ROW)
};
#undef APP_BEAM_MAP_ROW

/* Widening either side of a mapped field must fail to compile here rather than
 * silently truncate through the byte copy. */
#define APP_BEAM_MAP_CHECK(w, v)                                    \
    _Static_assert(sizeof(((app_beam_channel_t *)0)->w) == 1u, #w); \
    _Static_assert(sizeof(((VFO_Info_t *)0)->v) == 1u, #v);
APP_BEAM_BYTE_FIELDS(APP_BEAM_MAP_CHECK)
#undef APP_BEAM_MAP_CHECK

_Static_assert(sizeof(VFO_Info_t) <= 256u && sizeof(app_beam_channel_t) <= 256u,
               "app_beam_byte_map offsets must fit in uint8_t");

/* Copy every mapped byte field in one direction (to_vfo = save, else export). */
static void app_beam_copy_bytes(app_beam_channel_t *wire, VFO_Info_t *vfo, bool to_vfo)
{
    for (unsigned i = 0; i < sizeof(app_beam_byte_map) / sizeof(app_beam_byte_map[0]); i++) {
        uint8_t *w = (uint8_t *)wire + app_beam_byte_map[i].wire_off;
        uint8_t *v = (uint8_t *)vfo  + app_beam_byte_map[i].vfo_off;
        if (to_vfo) *v = *w;
        else        *w = *v;
    }
}

static void app_beam_get(app_beam_channel_t *out)
{
    if (out == NULL)
        return;
    memset(out, 0, sizeof(*out));
    VFO_Info_t *vfo = &gEeprom.VfoInfo[gEeprom.TX_VFO];
    app_beam_copy_bytes(out, vfo, false);              /* plain one-byte fields */
    out->rx_frequency        = vfo->freq_config_RX.Frequency;
    out->tx_offset_frequency = vfo->TX_OFFSET_FREQUENCY;
    out->rx_codetype         = vfo->freq_config_RX.CodeType;
    out->tx_codetype         = vfo->freq_config_TX.CodeType;
    out->modulation          = vfo->Modulation;
    out->frequency_reverse   = vfo->FrequencyReverse;
    out->dtmf_ptt_id_mode    = vfo->DTMF_PTT_ID_TX_MODE;
    out->step_setting        = vfo->STEP_SETTING;
    out->band                = vfo->Band;
    if (IS_MR_CHANNEL(vfo->CHANNEL_SAVE))
        SETTINGS_FetchChannelName(out->name, vfo->CHANNEL_SAVE);
    else
        memcpy(out->name, vfo->Name, sizeof(out->name));
}

static uint16_t app_beam_save(const app_beam_channel_t *in)
{
    if (in == NULL)
        return 0xFFFFu;

    /* Only one external-flash write can be deferred per app run.  Preserve the
       first successfully received channel if an older app tries to queue more. */
    if (app_state.beam_dirty || app_state.mr_dirty)
        return 0xFFFFu;

    uint16_t channel = MR_CHANNEL_FIRST;
    while (IS_MR_CHANNEL(channel) && RADIO_CheckValidChannel(channel, false, 0))
        channel++;
    if (!IS_MR_CHANNEL(channel))
        return 0xFFFFu;

    /* External flash cannot be written while the overlay executes from its
       sector-cache RAM.  Keep the pointer-free payload separate from the radio
       VFO: app_beam_prepare() may reuse that VFO before the app returns. */
    memcpy(&app_beam_pending, in, sizeof(app_beam_pending));
    app_state.beam_pending_channel = channel;
    app_state.beam_dirty = true;
    return channel;
}

/* Called only after the overlay has returned and its code no longer executes
 * from the PY25Q16 sector cache. */
static bool app_vfo_stage(const app_beam_channel_t *in)
{
    if (in == NULL || app_state.beam_dirty || app_state.mr_dirty ||
        RX_freq_check(in->rx_frequency))
        return false;
    memcpy(&app_beam_pending, in, sizeof(app_beam_pending));
    app_state.beam_pending_channel = FREQ_CHANNEL_FIRST + FREQUENCY_GetBand(in->rx_frequency);
    app_state.beam_dirty = true;
    gAppVfoExit = true;
    return true;
}

static void app_beam_commit(void)
{
    if (!app_state.beam_dirty)
        return;
    app_state.beam_dirty = false;

    const uint16_t channel = app_state.beam_pending_channel;

    /* The overlay has returned, so the temporary radio VFO is now free to
       become the channel-save staging object. */
    RADIO_InitInfo(&app_beam_vfo, channel, app_beam_pending.rx_frequency);
    app_beam_copy_bytes(&app_beam_pending, &app_beam_vfo, true);
    app_beam_vfo.TX_OFFSET_FREQUENCY     = app_beam_pending.tx_offset_frequency;
    app_beam_vfo.freq_config_RX.CodeType = app_beam_pending.rx_codetype;
    app_beam_vfo.freq_config_TX.CodeType = app_beam_pending.tx_codetype;
    app_beam_vfo.Modulation              = app_beam_pending.modulation;
    app_beam_vfo.FrequencyReverse        = app_beam_pending.frequency_reverse;
    app_beam_vfo.DTMF_PTT_ID_TX_MODE     = app_beam_pending.dtmf_ptt_id_mode;
    app_beam_vfo.STEP_SETTING = app_beam_pending.step_setting < STEP_N_ELEM
                              ? app_beam_pending.step_setting : STEP_12_5kHz;
    app_beam_vfo.StepFrequency = gStepFrequencyTable[app_beam_vfo.STEP_SETTING];
    memcpy(app_beam_vfo.Name, app_beam_pending.name, sizeof(app_beam_vfo.Name));
    app_beam_vfo.Name[sizeof(app_beam_vfo.Name) - 1u] = '\0';

    SETTINGS_SaveChannel(channel, gEeprom.TX_VFO, &app_beam_vfo, 3);
#ifndef ENABLE_KEEP_MEM_NAME
    SETTINGS_SaveChannelName(channel, app_beam_vfo.Name);
#endif

    if (IS_MR_CHANNEL(channel)) {
        gEeprom.MrChannel[gEeprom.TX_VFO] = channel;
    } else {
        gEeprom.FreqChannel[gEeprom.TX_VFO] = channel;
        SETTINGS_SaveVfoIndices();
    }
    gEeprom.ScreenChannel[gEeprom.TX_VFO] = channel;
    RADIO_ConfigureChannel(gEeprom.TX_VFO, VFO_CONFIGURE_RELOAD);
    RADIO_SelectVfos();
    RADIO_SetupRegisters(true);
    PY25Q16_InvalidateCache();
}

static void app_beam_draw(const char *status)
{
    UI_DisplayStatus();
    UI_DisplayMain();
#ifdef ENABLE_FEAT_F4HWN
    const uint8_t line = (gEeprom.DUAL_WATCH == DUAL_WATCH_OFF &&
                          gEeprom.CROSS_BAND_RX_TX == CROSS_BAND_OFF) ? 5u : 3u;
#else
    const uint8_t line = 3u;
#endif
    memset(gFrameBuffer[line], 0, LCD_WIDTH);
    UI_PrintStringSmallBold(status, 2, LCD_WIDTH - 1u, line);
}
#endif

/* ---- official API level 4: memory channels and scan lists ---- */
_Static_assert(APP_MR_COUNT == MR_CHANNELS_MAX &&
               APP_MR_LISTS == MR_CHANNELS_LIST &&
               APP_MR_EVERY == MR_CHANNELS_LIST + 1u,
               "overlay memory API must match the resident memory layout");

static int app_mr_read(uint16_t channel, app_mr_channel_t *out)
{
    if (!IS_MR_CHANNEL(channel))
        return APP_MR_INVALID;

    const ChannelAttributes_t *const attributes = MR_GetChannelAttributes(channel);
    if (attributes == NULL || attributes->band > BAND7_470MHz)
        return APP_MR_INVALID;

    const uint32_t frequency = SETTINGS_FetchChannelFrequency(channel);
    if (frequency == 0u || frequency == UINT32_MAX)
        return APP_MR_INVALID;

    if (out != NULL) {
        out->rx_frequency = frequency;
        SETTINGS_FetchChannelName(out->name, channel);
    }

    return attributes->scanlist <= APP_MR_EVERY ? attributes->scanlist : 0;
}

static int app_mr(uint8_t op, uint16_t index, void *out)
{
    if (op == APP_MR_READ)
        return app_mr_read(index, out);

    if (op == APP_MR_LIST_NAME) {
        if (index < 1u || index > APP_MR_LISTS)
            return APP_MR_INVALID;
        const char *const name = gListName[index - 1u];
        uint8_t length = 0u;
        while (length < sizeof(gListName[0]) &&
               name[length] >= 32 && name[length] < 127)
            length++;
        while (length != 0u && name[length - 1u] == ' ')
            length--;
        if (out != NULL) {
            memcpy(out, name, length);
            ((char *)out)[length] = '\0';
        }
        return length;
    }

    if (op == APP_MR_STAGE) {
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
        if (app_state.beam_dirty)
            return APP_MR_INVALID;
#endif
        if (app_state.mr_dirty || app_mr_read(index, NULL) < 0)
            return APP_MR_INVALID;
        app_state.pending_vfo = index;
        app_state.mr_dirty = true;
        gAppVfoExit = true;
        return 0;
    }

    return APP_MR_INVALID;
}

#ifndef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
static bool app_stage_vfo_frequency(uint32_t frequency)
{
    if (app_state.mr_dirty || RX_freq_check(frequency))
        return false;
    app_state.pending_vfo = frequency;
    app_state.mr_dirty = true;
    gAppVfoExit = true;
    return true;
}
#endif

static void app_mr_commit(void)
{
    if (!app_state.mr_dirty)
        return;
    app_state.mr_dirty = false;
    const uint8_t vfo = gEeprom.TX_VFO;
#ifndef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    if (!IS_MR_CHANNEL(app_state.pending_vfo)) {
        VFO_Info_t *const info = &gEeprom.VfoInfo[vfo];
        info->Band = FREQUENCY_GetBand(app_state.pending_vfo);
        const uint16_t channel = FREQ_CHANNEL_FIRST + info->Band;
        info->freq_config_RX.Frequency = app_state.pending_vfo;
        info->STEP_SETTING = STEP_5kHz;
        info->FrequencyReverse = false;
        SETTINGS_SaveChannel(channel, vfo, info, 3);
        gEeprom.FreqChannel[vfo] = gEeprom.ScreenChannel[vfo] = channel;
    } else
#endif
    {
        gEeprom.MrChannel[vfo] = app_state.pending_vfo;
        gEeprom.ScreenChannel[vfo] = app_state.pending_vfo;
    }
#ifdef ENABLE_FEAT_F4HWN_RESCUE_OPS
    gRemoveOffset = false;
    gPowerHigh = false;
#endif
    RADIO_ConfigureChannel(vfo, VFO_CONFIGURE_RELOAD);
    SETTINGS_SaveVfoIndices();
    gFlagReconfigureVfos = true;
}

/* ---- radio wrappers ---- */
static int16_t  app_rssi_dbm(void)     { return BK4819_GetRSSI_dBm() + dBmCorrTable[gRxVfo->Band]; }
static uint16_t app_bk_read(uint8_t r) { return BK4819_ReadRegister((BK4819_REGISTER_t)r); }
static void     app_bk_write(uint8_t r, uint16_t v) { BK4819_WriteRegister((BK4819_REGISTER_t)r, v); }
static void     app_set_af(uint8_t m)  { BK4819_SetAF((BK4819_AF_Type_t)m); }
static void     app_audio_path(bool on){ if (on) AUDIO_AudioPathOn(); else AUDIO_AudioPathOff(); }
static void     app_prepare_tone(void) { BK4819_PrepareToPlayTone(true); }
static void     app_play_tone_raw(uint16_t hz, uint16_t ms) { BK4819_PlayToneRaw(hz, ms); }
static VFO_Info_t app_radio_vfo;
static uint32_t app_rx_freq(void)
{
    return gRxVfo->pRX->Frequency;
}

static void app_radio_tune_mode_power(uint32_t frequency, uint8_t power,
                                      uint8_t modulation)
{
    /* A private overlay RF target is sovereign for the lifetime of the app.
     * End any resident-channel RX state and cancel a pending dual-watch hop
     * before replacing the VFO pointers; otherwise a late SQL event from the
     * previously selected memory channel can briefly return to the main RX
     * screen while a decoder such as Sonde MTS01 owns the receiver. */
    if (gCurrentFunction != FUNCTION_FOREGROUND)
        FUNCTION_Select(FUNCTION_FOREGROUND);
    gDualWatchActive = false;
    gScheduleDualWatch = false;
    RADIO_InitInfo(&app_radio_vfo,
                   FREQ_CHANNEL_FIRST + FREQUENCY_GetBand(frequency), frequency);
    app_radio_vfo.Modulation = modulation;
    app_radio_vfo.CHANNEL_BANDWIDTH = BANDWIDTH_WIDE;
    if (power > APP_RADIO_POWER_HIGH)
        power = APP_RADIO_POWER_HIGH;
    app_radio_vfo.OUTPUT_POWER = (uint8_t)(OUTPUT_POWER_LOW1 + power);
    RADIO_ConfigureSquelchAndOutputPower(&app_radio_vfo);
    gRxVfo = gTxVfo = gCurrentVfo = &app_radio_vfo;
    RADIO_SetupRegisters(true);
}

static void app_radio_tune_power(uint32_t frequency, uint8_t power)
{
    app_radio_tune_mode_power(frequency, power, MODULATION_FM);
}

static void app_radio_tune(uint32_t frequency)
{
    app_radio_tune_power(frequency, APP_RADIO_POWER_HIGH);
}

static void app_radio_tune_am(uint32_t frequency)
{
    app_radio_tune_mode_power(frequency, APP_RADIO_POWER_HIGH, MODULATION_AM);
}

static void app_restore_vfos(void)
{
    gEeprom.RX_VFO = app_state.saved_rx_vfo;
    gRxVfo = app_state.saved_rx;
    gTxVfo = app_state.saved_tx;
    gCurrentVfo = app_state.saved_current;
}

static void app_radio_tune_aprs(void)
{
    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; slot++) {
        app_header_t h;
        if (app_read_validated_header(slot, &h) != APP_OK ||
            memcmp(h.name, APRS_TX_APP_NAME, sizeof(APRS_TX_APP_NAME)) ||
            h.asset_size < APRS_PROFILE_LEN ||
            (!(h.required_caps & APP_CAP_GOGU_EXT) && !app_uses_legacy_gogu_api(&h)))
            continue;
        uint32_t magic;
        struct {
            uint32_t frequency_khz;
            uint8_t power;
        } radio;
        const uint32_t base = APP_SLOT_BASE(slot) + APP_ASSET_OFFSET;
        PY25Q16_ReadBuffer(base, &magic, sizeof(magic));
        PY25Q16_ReadBuffer(base + APRS_PROFILE_FREQ_KHZ, &radio,
                           sizeof(radio.frequency_khz) + sizeof(radio.power));
        if (magic == APRS_PROFILE_MAGIC && radio.frequency_khz >= APRS_FREQ_KHZ_MIN &&
            radio.frequency_khz <= APRS_FREQ_KHZ_MAX && radio.power < APP_APRS_POWER_COUNT) {
            app_radio_tune_power(radio.frequency_khz * 100u, radio.power);
            return;
        }
    }
    app_radio_tune_power(14480000u, APP_RADIO_POWER_HIGH);
}

/* ---- v2 config (deferred, flash-backed) ----
 * Stored per app slot in the header sector, just after the 64-byte header. cfg_load
 * reads flash at launch (ReadBuffer bypasses the overlay cache). cfg_save only stages
 * into RAM - the app runs from the sector cache, so it cannot write flash itself; the
 * loader commits the staged bytes to flash after the app returns (RMW preserves the
 * slot header), tagged with the app's name. Updating an app erases its slot: the
 * tagged config is kept across that erase and handed back to the app of that name
 * only, so an update keeps the app's settings while another app installed in the
 * slot starts from its own defaults. */
#define APP_CFG_OFFSET  0x40u    /* config area within the header sector */
#define APP_CFG_OWNER   0x50u    /* name of the app the config belongs to */

static void app_cfg_load(uint8_t *buf, uint8_t len)
{
    if (app_state.cfg_proxy) {
        const uint8_t requested = len;
        if (app_state.cfg_target < APP_SLOT_COUNT && len <= app_state.cfg_proxy_len)
            PY25Q16_ReadBuffer(APP_SLOT_BASE(app_state.cfg_target) + APP_ASSET_OFFSET +
                               app_state.cfg_target_offset, buf, len);
        else
            memset(buf, 0xFF, requested);
        return;
    }
    if (len > 16u) len = 16u;
    const uint32_t base = APP_SLOT_BASE(app_state.run_slot);
    char name[APP_NAME_LEN], owner[APP_NAME_LEN];
    PY25Q16_ReadBuffer(base + offsetof(app_header_t, name), name, sizeof(name));
    PY25Q16_ReadBuffer(base + APP_CFG_OWNER, owner, sizeof(owner));
    /* This app's config, or an untagged one saved before the tag existed.
     * Another app's reads as erased flash, i.e. the app's defaults. */
    if ((uint8_t)owner[0] == 0xFFu || !memcmp(owner, name, sizeof(name)))
        PY25Q16_ReadBuffer(base + APP_CFG_OFFSET, buf, len);
    else
        memset(buf, 0xFF, len);
}
static void app_cfg_save(const uint8_t *buf, uint8_t len)
{
    if (app_state.cfg_proxy) {
        uint32_t magic;
        if (app_state.cfg_target >= APP_SLOT_COUNT || len != app_state.cfg_proxy_len ||
            len < sizeof(magic))
            return;
        memcpy(&magic, buf, sizeof(magic));
        if (magic != app_state.cfg_target_magic)
            return;
    } else if (len > APP_CONFIG_LOCAL_MAX) {
        len = APP_CONFIG_LOCAL_MAX;
    }
    if (len == app_state.cfg_len && !memcmp(app_cfg_data(), buf, len))
        return;
    memcpy(app_cfg_data(), buf, len);
    app_state.cfg_len = len;   /* mark dirty; the loader commits after the app returns */
    app_state.journal_pending = true;
}

_Static_assert(APP_CFG_OFFSET + APP_CONFIG_LOCAL_MAX <= APP_CFG_OWNER &&
               APP_CFG_OWNER + APP_NAME_LEN <= APP_ASSET_OFFSET,
               "config area overlaps its owner tag or the assets");

/* F4HWN's security-register journal can write without reusing overlay RAM. */
#define APP_JOURNAL_BASE     PY25Q16_SECURITY_ADDR(1)
#define APP_JOURNAL_MAGIC    0x314A5352u   /* "RSJ1", little endian */
#define APP_JOURNAL_IDLE     0xFEu
#define APP_JOURNAL_HANDOFF  0x40u         /* slot 0..63 | this: a hand-off launch */
_Static_assert(APP_SLOT_COUNT <= APP_JOURNAL_HANDOFF, "a slot must fit below the hand-off flag");
#define APP_JOURNAL_RESERVE  512u    /* 25 configs of 16 B, 4 of 117 B */
#define APP_JOURNAL_GAP_10MS 200u    /* 2 s */

/* Append a record with len bytes of data, erasing the register first when it
 * would leave less than reserve bytes, and signing a blank register. */
static void app_journal_write(uint8_t slot, uint8_t len, uint16_t reserve)
{
    if (!app_state.journal_ready)
        return;

    uint8_t *const rec = app_state.cfg_record;
    const uint16_t size = 4u + len;
    if (app_state.journal_off + size + reserve > PY25Q16_SECURITY_SIZE) {
        PY25Q16_Security(PY25Q16_SEC_ERASE, APP_JOURNAL_BASE, NULL, 0u);
        app_state.journal_off = 0;
    }
    if (!app_state.journal_off) {
        uint32_t magic = APP_JOURNAL_MAGIC;
        PY25Q16_Security(PY25Q16_SEC_PROGRAM, APP_JOURNAL_BASE, &magic, sizeof(magic));
        app_state.journal_off = sizeof(magic);
    }

    rec[0] = slot;
    rec[1] = len;
    const uint16_t crc = (uint16_t)MB_Crc32Bytes(rec, 2u + len);
    rec[2u + len] = (uint8_t)crc;
    rec[3u + len] = (uint8_t)(crc >> 8);
    PY25Q16_Security(PY25Q16_SEC_PROGRAM, APP_JOURNAL_BASE + app_state.journal_off, rec, size);
    app_state.journal_off += size;
}

/* Log the staged config unless the last one logged is too recent. Called by
 * every get_key: nothing else runs while no config waits. Never while the PA
 * is on: a program (1-2 ms) or an erase would stall a transmission that polls
 * keys (an SSTV picture, an APRS frame); it waits for the end.
 * Deep overlay callbacks also defer the write until the loader regains control. */
static void app_journal_config(void)
{
    if (!app_state.journal_pending || STACK_FreeNow() < 384u ||
        BK4819_IsGpioOutSet(BK4819_GPIO1_PIN29_PA_ENABLE))
        return;
    const uint32_t now = SCHEDULER_GetTick10ms();
    if (now - app_state.journal_tick < APP_JOURNAL_GAP_10MS)
        return;
    app_state.journal_pending = false;
    if (app_state.journal_off + 4u + app_state.cfg_len > PY25Q16_SECURITY_SIZE)
        return;   /* full: never erased under an app, the rest is kept on EXIT */
    app_state.journal_tick = now;
    app_journal_write(app_state.run_slot, app_state.cfg_len, 0u);
}

/* ---- API level 2: time, randomness, read-only assets ---- */
static uint32_t app_rng_state = 0x2545F491u;

static uint32_t app_ticks_ms(void)
{
    return SCHEDULER_GetTick10ms() * 10u;
}

static uint32_t app_rand32(void)
{
    uint32_t x = app_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    app_rng_state = x;
    return x;
}

/* Fold fresh entropy into the persistent state: RSSI noise LSBs, the SysTick
 * phase of the key press that launched the app, and the 10 ms counter. */
static void app_rng_mix(void)
{
    app_rng_state ^= ((uint32_t)BK4819_ReadRegister(BK4819_REG_67) << 16) ^
                     SysTick->VAL ^ SCHEDULER_GetTick10ms();
    if (app_rng_state == 0u)
        app_rng_state = 0x2545F491u;
    app_rand32();
}

#ifdef ENABLE_GOGUFW_SYSINFO_QR
enum { SYSINFO_QR_OFFSET = 986u, SYSINFO_QR_SIZE = 330u };
static const uint8_t sysinfo_qr[SYSINFO_QR_SIZE] FW_ASSET = {
#include "sysinfo/qr_pages.inc"
};
#endif

static uint16_t app_asset_read(uint16_t offset, void *buf, uint16_t len)
{
    if (offset == APP_GOGU_API_QUERY) {
        if (!app_state.gogu_ext_allowed || buf == NULL || len < sizeof(&runtime_gogu_api))
            return 0;
        const gogu_api_t *p = &runtime_gogu_api;
        memcpy(buf, &p, sizeof(p));
        return sizeof(p);
    }
    if (offset >= app_state.asset_size)
        return 0;
    if (len > app_state.asset_size - offset)
        len = app_state.asset_size - offset;
#ifdef ENABLE_GOGUFW_SYSINFO_QR
    if (app_state.sysinfo_qr_override && offset >= SYSINFO_QR_OFFSET) {
        FW_ASSETS_Read(sysinfo_qr + (offset - SYSINFO_QR_OFFSET), buf, len);
        return len;
    }
#endif
    PY25Q16_ReadBuffer(APP_SLOT_BASE(app_state.run_slot) + APP_ASSET_OFFSET + offset, buf, len);
    return len;
}

/* Official F4HWN API 3 services. */
static char *app_append_u32(char *dst, uint32_t u)
{
    char digits[10], *p = digits + sizeof(digits);
    do {
        const uint64_t qr = __aeabi_uidivmod(u, 10u);
        *--p = (char)('0' + (uint32_t)(qr >> 32));
        u = (uint32_t)qr;
    } while (u);
    while (p < digits + sizeof(digits)) *dst++ = *p++;
    return dst;
}

static char *app_append_i32(char *dst, int32_t v)
{
    uint32_t u = (uint32_t)v;
    if (v < 0) { *dst++ = '-'; u = 0u - u; }
    return app_append_u32(dst, u);
}

static void app_draw_frequency(uint32_t f, uint8_t x, uint8_t line)
{
    char text[16];
    UI_FormatFrequency(f, text);
    char *start = text;
    while (*start == ' ')
        start++;
    if (x > 33u)
        x = 33u;
    if (f >= 100000000u) {
        UI_PrintString(start, x, 0, line, 8);
        return;
    }
    UI_PrintStringSmallNormal(text + 7, (uint8_t)(x + (text + 6 - start) * 13 + 3),
                              0, (uint8_t)(line + 1u));
    text[7] = '\0';
    UI_DisplayFrequency(start, x, line, false);
}

static struct { uint32_t moder, rcc, dac, dhr, sqr3, smpr3; } app_afc;
static uint8_t app_handoff_buf[APP_HANDOFF_MAX];
static bool app_afc_open;
static void app_afc_pa4(void) { ADC1->SMPR3=(app_afc.smpr3&~(7u<<12))|(((app_afc.smpr3>>24)&7u)<<12); ADC1->SQR3=(app_afc.sqr3&~0x1fu)|4u; }
static void app_afc_battery(void) { ADC1->SQR3=app_afc.sqr3; ADC1->SMPR3=app_afc.smpr3; }
static void app_af_capture_open(void)
{
    if (app_afc_open) return;
    app_afc.moder=GPIOA->MODER; app_afc.rcc=RCC->APBENR1; app_afc.dac=DAC1->CR; app_afc.dhr=DAC1->DHR12R1; app_afc.sqr3=ADC1->SQR3; app_afc.smpr3=ADC1->SMPR3; app_afc_open=true;
    GPIOA->MODER=app_afc.moder|(3u<<8); RCC->APBENR1=app_afc.rcc|RCC_APBENR1_DACEN; DAC1->CR=(1u<<0)|(1u<<1)|(1u<<2)|(7u<<3); DAC1->DHR12R1=2048u; DAC1->SWTRIGR=1u; app_afc_pa4();
}
static uint16_t app_af_capture_sample(void) { ADC1->CR2|=ADC_CR2_SWSTART|ADC_CR2_EXTTRIG; for(uint16_t n=0;!(ADC1->SR&ADC_SR_EOC)&&n<2000u;n++){} return (uint16_t)(ADC1->DR&0xfffu); }
static void app_af_capture_close(void) { if(!app_afc_open)return; app_afc_open=false; app_afc_battery(); DAC1->CR=app_afc.dac; DAC1->DHR12R1=app_afc.dhr; RCC->APBENR1=app_afc.rcc; GPIOA->MODER=app_afc.moder; }
bool APP_AfCaptureYieldAdc(void) { if(!app_afc_open)return false; app_afc_battery(); return true; }
void APP_AfCaptureResumeAdc(void) { app_afc_pa4(); }

static uint32_t app_cycles_raw(void)
{
    uint32_t tick,val; do { tick=SCHEDULER_GetTick10ms(); val=SysTick->VAL; } while(tick!=SCHEDULER_GetTick10ms());
    if(SCB->ICSR&SCB_ICSR_PENDSTSET_Msk){val=SysTick->VAL;tick++;}
    return tick*(SysTick->LOAD+1u)+(SysTick->LOAD-val);
}
static uint32_t app_cycles_48mhz(void) { return app_cycles_raw(); }

#ifdef APP_SERIAL
#define APP_SERIAL_WRITE_CYC (48000000u / 20u)
_Static_assert(sizeof(VCP_RxBuf) == 256u, "serial ring must use byte indexes");

static void app_serial_flush(void)
{
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    VCP_ReadIndex = (uint8_t)VCP_RxBufPointer;
    app_state.serial_read_total = cdc_acm_rx_total;
    __set_PRIMASK(primask);
}

static bool app_serial_claim(uint8_t port)
{
    if (port != APP_SERIAL_USB)
        return false;
    if (!app_state.serial_used) {
        app_state.serial_used = true;
        app_serial_flush();
        app_state.serial_enum = cdc_acm_config_count;
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
        gUART_LockK5Viewer = K5VIEWER_LOCK_HELD;
#endif
    }
    return true;
}

static uint16_t app_serial_read(uint8_t port, void *buf, uint16_t len)
{
    if (!app_serial_claim(port))
        return 0;
    const uint32_t total = cdc_acm_rx_total;
    if (total - app_state.serial_read_total >= sizeof(VCP_RxBuf)) {
        app_serial_flush();
        app_state.serial_evt |= APP_SERIAL_LOST;
    }
    const uint8_t w = (uint8_t)VCP_RxBufPointer;
    uint8_t r = (uint8_t)VCP_ReadIndex;
    uint8_t *p = buf;
    uint16_t n = 0;
    while (n < len && r != w)
        p[n++] = VCP_RxBuf[r++];
    VCP_ReadIndex = r;
    app_state.serial_read_total += n;
    return n;
}

static bool app_serial_write(uint8_t port, const void *buf, uint16_t len)
{
    if (!app_serial_claim(port) || !dtr_enable)
        return false;
    if (!len)
        return true;
    if (cdc_acm_start_send(buf, len)) {
        const uint32_t t0 = app_cycles_raw();
        while (ep_tx_busy_flag)
            if (app_cycles_raw() - t0 >= APP_SERIAL_WRITE_CYC)
                goto timeout;
        return true;
    }
timeout:
    cdc_acm_cancel_send();
    app_state.serial_evt |= APP_SERIAL_TIMEOUT;
    return false;
}

static uint8_t app_serial_ctl(uint8_t port, uint32_t baud)
{
    (void)baud;
    if (!app_serial_claim(port))
        return 0;
    uint8_t st = APP_SERIAL_OK | app_state.serial_evt;
    app_state.serial_evt = 0;
    if (dtr_enable)
        st |= APP_SERIAL_HOST;
    const uint8_t count = cdc_acm_config_count;
    if (count != app_state.serial_enum) {
        app_state.serial_enum = count;
        st |= APP_SERIAL_ENUM;
    }
    return st;
}

static void app_serial_release(void)
{
    if (!app_state.serial_used)
        return;
    app_state.serial_used = false;
    app_state.serial_evt = 0;
    app_serial_flush();
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    VCP_K5ViewerSync();
    gUART_LockK5Viewer = 0;
#endif
}
#endif

/* ---- API level 2: integer division ----
 * The run-time helpers the firmware links anyway (App/compact_div.S over
 * libgcc's unsigned division), served as they are: their {quotient, remainder}
 * register pair is declared as one 64-bit return value (low word = r0). */
extern uint64_t __aeabi_idivmod(int32_t n, int32_t d);
extern uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d);

/* ---- v2 battery / backlight ---- */
static void app_draw_battery(void)
{
    char t[8];
    UI_DrawStatusBattery(gStatusLine, t);
}
static void app_battery_sample(void)
{
    BATTERY_Sample(false);
}

enum { APP_KEY_STATE_QUERY, APP_KEY_STATE_F_OFF, APP_KEY_STATE_F_TOGGLE,
       APP_KEY_STATE_LOCK_TOGGLE };
static uint8_t app_key_state(uint8_t action)
{
    if (action == APP_KEY_STATE_LOCK_TOGGLE) {
        gWasFKeyPressed = false;
        COMMON_KeypadLockToggle();
    } else if (action == APP_KEY_STATE_F_OFF) {
        gWasFKeyPressed = false;
    } else if (action == APP_KEY_STATE_F_TOGGLE && !gEeprom.KEY_LOCK) {
        gWasFKeyPressed = !gWasFKeyPressed;
    } else {
        return (gEeprom.KEY_LOCK ? 1u : 0u) | (gWasFKeyPressed ? 2u : 0u);
    }

    UI_DisplayStatus();
    ST7565_BlitStatusLine();
    return (gEeprom.KEY_LOCK ? 1u : 0u) | (gWasFKeyPressed ? 2u : 0u);
}

/* ---- v2 TX (beacon) ---- */
static uint8_t app_tx_state(void)
{
    if (TX_freq_check(gTxVfo->pTX->Frequency) != 0 && gTxVfo->TX_LOCK) return 1; /* TX disable */
    if (gBatteryDisplayLevel == 0) return 2;  /* battery low */
    if (gBatteryDisplayLevel > 6)  return 3;  /* voltage high */
    if (gTxVfo->Modulation != MODULATION_FM) return 1;
    return 0;
}
static void     app_tx_tone(uint16_t hz) { BK4819_TransmitTone(false, hz); }
static void     app_tx_mute(bool on)     { if (on) BK4819_EnterTxMute(); else BK4819_ExitTxMute(); }
static void     app_tx_end(void)         { BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, false); RADIO_SetupRegisters(true); }
static void     app_tx_carrier(bool on)  { BK4819_ToggleGpioOut(BK4819_GPIO1_PIN29_PA_ENABLE, on); }
static uint32_t app_tx_freq(void)
{
    return gTxVfo->pTX->Frequency;
}

static uint8_t app_tx_power(uint8_t level)
{
    VFO_Info_t *const vfo = gTxVfo;
    const uint8_t own = vfo->OUTPUT_POWER;
    if (level <= OUTPUT_POWER_HIGH) {
        vfo->OUTPUT_POWER = level;
        RADIO_ConfigureSquelchAndOutputPower(vfo);
        vfo->OUTPUT_POWER = own;
    }
    return own;
}

static bool app_gps_position(app_gps_position_t *out)
{
    (void)out;
    /* The official API-4 slot is present and safe to call. GOGUFW does not
     * retain a live host GPS fix yet because the Fusion RAM image has only a
     * few bytes of headroom; apps therefore use their persisted fallback. */
    return false;
}

static bool app_voice_tx(bool on)
{
    if (!on) {
        app_tx_end();
        return true;
    }
    if (app_tx_state() != 0u)
        return false;
    /* Use the resident voice path verbatim.  Besides the carrier setup this
     * clears every DTMF/live-decoder state that can keep the BK4829 TX audio
     * filters selected, applies PTT-ID policy and establishes TX function
     * ownership exactly as a normal physical-PTT press does. */
    FUNCTION_Select(FUNCTION_TRANSMIT);
    return true;
}

static void app_boot_callsign(char *buf, uint8_t len)
{
    if (!len) return;
#ifdef ENABLE_MESSENGER
    uint8_t msg_n = 0;
    uint8_t kinds = 0;
    bool valid = len > 1u;
    while (valid && msg_n < MSG_CALLSIGN_EDIT_LEN && gMessengerConfig.callsign[msg_n]) {
        char c = gMessengerConfig.callsign[msg_n];
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c >= 'A' && c <= 'Z') kinds |= 1u;
        else if (c >= '0' && c <= '9') kinds |= 2u;
        else {
            valid = false;
            break;
        }
        if ((uint8_t)(msg_n + 1u) >= len) { valid = false; break; }
        buf[msg_n++] = c;
    }
    if (valid && msg_n >= 3u && kinds == 3u) {
        buf[msg_n] = '\0';
        return;
    }
#endif

    char raw[12]; uint8_t n = 0;
    PY25Q16_ReadBuffer(SETTINGS_BOOT_MESSAGE_LINE1_ADDR, raw, sizeof(raw));
    for (uint8_t i = 0; i < sizeof(raw) && (uint8_t)(n + 1) < len; i++) {
        char c = raw[i];
        if (c == '\0' || (uint8_t)c == 0xFFu) break;
        if (c >= 'a' && c <= 'z') c -= 32;
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/') buf[n++] = c;
    }
    buf[n] = '\0';
}

#ifdef ENABLE_FMRADIO
/* ---- v2 broadcast FM bridge (BK1080; shared with the resident FM radio) ---- */
#if 0 /* GOGU FM is resident again; keep no FM-specific overlay ABI/state. */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t version;
    uint8_t count;
    uint8_t reserved[10];
} app_fm_names_header_t;

static void app_fm_enter(uint16_t f, uint8_t b)
{
    BK1080_Init(f, b);
    BK4819_PickRXFilterPathBasedOnFrequency(10320000);   /* FM band antenna filter */
    AUDIO_AudioPathOn();
    gEnableSpeaker = true;
}
static void app_fm_exit(void)
{
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    BK1080_Init0();
    BK4819_PickRXFilterPathBasedOnFrequency(gRxVfo->pRX->Frequency);   /* restore RX filter */
}
static int8_t   app_fm_valid(uint16_t f, uint16_t lo) { return (int8_t)FM_CheckFrequencyLock(f, lo); }
static uint8_t app_fm_rssi_raw(void)
{
    return (uint8_t)BK1080_REG_10_GET_RSSI(BK1080_ReadRegister(BK1080_REG_10));
}

static bool app_fm_names_valid(void)
{
    app_fm_names_header_t h;
    PY25Q16_ReadBuffer(APP_FM_NAMES_ADDR, &h, sizeof(h));
    return h.magic == APP_FM_NAMES_MAGIC && h.version == 1u && h.count == APP_FM_CH_MAX;
}

static void app_fm_name_load(uint8_t channel, char *name, uint8_t len)
{
    if (!name || len == 0u) return;
    name[0] = '\0';
    if (channel >= APP_FM_CH_MAX) return;
    for (uint8_t i = 0; i < app_state.fm_name_count; i++) {
        if (app_state.fm_name_channel[i] == channel) {
            strncpy(name, app_state.fm_name[i], (size_t)(len - 1u));
            name[len - 1u] = '\0';
            return;
        }
    }
    if (app_state.fm_names_erase || !app_fm_names_valid()) return;
    const uint8_t n = len < APP_FM_NAME_LEN ? len : APP_FM_NAME_LEN;
    PY25Q16_ReadBuffer(APP_FM_NAMES_ADDR + sizeof(app_fm_names_header_t) +
                       (uint32_t)channel * APP_FM_NAME_LEN, name, n);
    if ((uint8_t)name[0] == 0xFFu) name[0] = '\0';
    name[n - 1u] = '\0';
}

static void app_fm_name_save(uint8_t channel, const char *name, uint8_t len)
{
    if (channel >= APP_FM_CH_MAX || !name) return;
    uint8_t i;
    for (i = 0; i < app_state.fm_name_count; i++)
        if (app_state.fm_name_channel[i] == channel) break;
    if (i == app_state.fm_name_count) {
        if (i >= APP_FM_CH_MAX) return;
        app_state.fm_name_channel[i] = channel;
        app_state.fm_name_count++;
    }
    memset(app_state.fm_name[i], 0, APP_FM_NAME_LEN);
    if (len >= APP_FM_NAME_LEN) len = APP_FM_NAME_LEN - 1u;
    memcpy(app_state.fm_name[i], name, len);
}

static void app_fm_names_erase(void)
{
    app_state.fm_names_erase = true;
    app_state.fm_name_count = 0u;
}

static void app_fm_names_commit(void)
{
    if (!app_state.fm_names_erase && app_state.fm_name_count == 0u) return;
    if (app_state.fm_names_erase || !app_fm_names_valid()) {
        app_fm_names_header_t h = { APP_FM_NAMES_MAGIC, 1u, APP_FM_CH_MAX, {0} };
        PY25Q16_SectorErase(APP_FM_NAMES_ADDR);
        PY25Q16_WriteBuffer(APP_FM_NAMES_ADDR, &h, sizeof(h), false);
    }
    for (uint8_t i = 0; i < app_state.fm_name_count; i++)
        PY25Q16_WriteBuffer(APP_FM_NAMES_ADDR + sizeof(app_fm_names_header_t) +
                           (uint32_t)app_state.fm_name_channel[i] * APP_FM_NAME_LEN,
                           app_state.fm_name[i], APP_FM_NAME_LEN, false);
    app_state.fm_names_erase = false;
    app_state.fm_name_count = 0u;
}
#endif

#define APP_FM_NAMES_ADDR 0x00013000u
#define APP_FM_NAMES_MAGIC 0x4747464Du
#define APP_FM_NAME_LEN 16u

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t version;
    uint8_t count;
    uint8_t reserved[10];
} app_fm_names_store_t;

static bool app_fm_names_valid(void)
{
    app_fm_names_store_t h;
    PY25Q16_ReadBuffer(APP_FM_NAMES_ADDR, &h, sizeof(h));
    return h.magic == APP_FM_NAMES_MAGIC && h.version == 1u &&
           h.count == APP_FM_CH_MAX;
}

static uint8_t app_fm_rssi_raw(void)
{
    return (uint8_t)BK1080_REG_10_GET_RSSI(BK1080_ReadRegister(BK1080_REG_10));
}

static void app_fm_name_load(uint8_t channel, char *name, uint8_t len)
{
    if (name == NULL || len == 0u)
        return;
    name[0] = '\0';
    if (channel >= APP_FM_CH_MAX)
        return;

    const uint8_t n = len < APP_FM_NAME_LEN ? len : APP_FM_NAME_LEN;
    if (app_state.fm_name_pending && app_state.fm_name_channel == channel) {
        memcpy(name, app_state.fm_name, n);
    } else if (!app_state.fm_names_erase && app_fm_names_valid()) {
        PY25Q16_ReadBuffer(APP_FM_NAMES_ADDR + sizeof(app_fm_names_store_t) +
                           (uint32_t)channel * APP_FM_NAME_LEN, name, n);
        if ((uint8_t)name[0] == 0xFFu)
            name[0] = '\0';
    }
    name[n - 1u] = '\0';
}

static void app_fm_name_save(uint8_t channel, const char *name, uint8_t len)
{
    if (channel >= APP_FM_CH_MAX || name == NULL)
        return;
    memset(app_state.fm_name, 0, APP_FM_NAME_LEN);
    if (len >= APP_FM_NAME_LEN)
        len = APP_FM_NAME_LEN - 1u;
    memcpy(app_state.fm_name, name, len);
    app_state.fm_name_channel = channel;
    app_state.fm_name_pending = true;
}

static void app_fm_names_erase(void)
{
    app_state.fm_names_erase = true;
    app_state.fm_name_pending = false;
}

static void app_fm_names_commit(void)
{
    if (!app_state.fm_names_erase && !app_state.fm_name_pending)
        return;

    if (app_state.fm_names_erase || !app_fm_names_valid()) {
        const app_fm_names_store_t h = {
            APP_FM_NAMES_MAGIC, 1u, APP_FM_CH_MAX, {0}
        };
        PY25Q16_SectorErase(APP_FM_NAMES_ADDR);
        PY25Q16_WriteBuffer(APP_FM_NAMES_ADDR, &h, sizeof(h), false);
    }
    if (app_state.fm_name_pending)
        PY25Q16_WriteBuffer(APP_FM_NAMES_ADDR + sizeof(app_fm_names_store_t) +
                           (uint32_t)app_state.fm_name_channel * APP_FM_NAME_LEN,
                           app_state.fm_name, APP_FM_NAME_LEN, false);
    app_state.fm_names_erase = false;
    app_state.fm_name_pending = false;
}

static void app_fm_enter(uint16_t f, uint8_t b)
{
    if (!app_state.fm_host_active) {
        /* A modal FM overlay pins BK4819 to the selected VFO instead of
         * running the resident dual-watch alternator.  Expose that hold in
         * the status bar (><), exactly as the former resident FM screen did. */
        app_state.fm_host_active = true;
        gUpdateStatus = true;
    }
    /* BK1080 retuning can momentarily leave BK4819's squelch-open state set,
     * notably with a 439.400 MHz transceiver VFO.  The service below bounds
     * this guard to 1.5 s and releases it early once SQL is stably closed. */
    app_state.fm_tune_guard_ticks = 30u;
    BK1080_Init(f, b);
    BK4819_PickRXFilterPathBasedOnFrequency(10320000u);
    AUDIO_AudioPathOn();
    gEnableSpeaker = true;
}

static void app_fm_exit(void)
{
    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    BK1080_Init0();
    BK4819_PickRXFilterPathBasedOnFrequency(gRxVfo->pRX->Frequency);
}

bool APP_FmOverlayActive(void)
{
    return app_state.fm_host_active;
}

static void app_fm_set_freq(uint16_t f, uint8_t b)
{
    app_state.fm_tune_guard_ticks = 30u;
    BK1080_SetFrequency(f, b);
}

static int8_t app_fm_valid(uint16_t f, uint16_t lo)
{
    return (int8_t)FM_CheckFrequencyLock(f, lo);
}

static void app_fm_live_rssi(bool *enabled, bool write)
{
    static bool live_rssi;
    if (enabled == NULL)
        return;
    if (write) {
        live_rssi = *enabled;
        app_state.fm_dirty = true;
    } else {
        *enabled = live_rssi;
    }
}

static bool app_fm_radio_service(uint16_t fm_freq, uint8_t fm_band, bool fm_scanning)
{
    /* A zero FM frequency is the single-receiver APRS voice probe. The same
     * voice UI and 100 x 50 ms tail apply, without touching the BK1080. */
    if (!fm_freq && fm_scanning) {
        app_restore_vfos();
        RADIO_SetupRegisters(true);
        return false;
    }
    if (fm_freq && (fm_scanning || app_state.fm_tune_guard_ticks)) {
        APP_OverlayRadioService();
        if (app_state.fm_tune_guard_ticks && --app_state.fm_tune_guard_ticks < 26u &&
            !g_SquelchLost)
            app_state.fm_tune_guard_ticks = 0u;
        return false;
    }

    APP_ModalRadioService();
    if (FUNCTION_IsRx()) {
        app_state.fm_resume_ticks = 100u;
        if (!app_state.fm_suspended) {
            if (fm_freq) app_fm_exit();
            app_state.fm_suspended = true;
            GUI_SelectNextDisplay(DISPLAY_MAIN);
            gUpdateDisplay = true;
        }
    } else if (!app_state.fm_suspended) {
        return false;
    } else if (!app_state.fm_resume_ticks) {
        if (fm_freq) app_fm_enter(fm_freq, fm_band);
        app_state.fm_suspended = false;
        return false;
    } else {
        --app_state.fm_resume_ticks;
    }

    if (gUpdateDisplay) {
        UI_DisplayMain();
        ST7565_BlitFullScreen();
        gUpdateDisplay = false;
    }
    return true;
}

static void app_fm_state(app_fm_state_t *s, bool write)
{
    if (write) {
        gEeprom.FM_FrequencyPlaying  = s->freq_playing;
        gEeprom.FM_SelectedFrequency = s->sel_freq;
        gEeprom.FM_Band              = s->band & 3u;
        gEeprom.FM_IsMrMode          = s->is_mr ? true : false;
        gEeprom.FM_SelectedChannel   = s->sel_ch;
    } else {
        s->freq_playing = gEeprom.FM_FrequencyPlaying;
        s->sel_freq     = gEeprom.FM_SelectedFrequency;
        s->band         = gEeprom.FM_Band;
        s->is_mr        = gEeprom.FM_IsMrMode;
        s->sel_ch       = gEeprom.FM_SelectedChannel;
    }
}
#if 0
static void app_fm_live_rssi(bool *enabled, bool write)
{
    if (write) { FM_SetLiveRssiEnabled(*enabled); app_state.fm_dirty = true; }
    else *enabled = FM_IsLiveRssiEnabled();
}

static uint8_t app_fm_tiny_width(const char *s)
{
    return s ? (uint8_t)(strlen(s) * 4u) : 0u;
}

static uint8_t app_fm_big_width(const char *s)
{
    uint8_t width = 0u;
    bool started = false;
    while (s && *s) {
        const char c = *s++;
        if (!started && c == ' ') continue;
        started = true;
        width = (uint8_t)(width + (c == '.' ? 3u : 13u));
    }
    return width;
}

static uint8_t app_fm_big_x(const char *s)
{
    const uint8_t width = app_fm_big_width(s);
    return width >= 128u ? 0u : (uint8_t)((128u - width) / 2u);
}

static void app_fm_draw_scale(uint16_t freq, uint8_t band)
{
    const uint16_t lo = BK1080_GetFreqLoLimit(band);
    const uint16_t hi = BK1080_GetFreqHiLimit(band);
    const uint8_t x1 = 12u, x2 = 116u, y = 35u;
    for (uint8_t i = 0u; i <= 6u; i++) {
        const uint8_t x = (uint8_t)(x1 + ((uint16_t)(x2 - x1) * i) / 6u);
        UI_DrawLineBuffer(gFrameBuffer, x, (i == 0u || i == 6u) ? y - 4u : y - 2u,
                          x, y + 2u, true);
    }
    UI_DrawLineBuffer(gFrameBuffer, x1, y, x2, y, true);
    if (freq < lo) freq = lo;
    if (freq > hi) freq = hi;
    const uint8_t x = hi > lo
        ? (uint8_t)(x1 + ((uint32_t)(freq - lo) * (x2 - x1)) / (hi - lo)) : x1;
    UI_DrawLineBuffer(gFrameBuffer, x, y - 6u, x, y + 5u, true);
    if (x > 0u) UI_DrawLineBuffer(gFrameBuffer, x - 1u, y - 4u, x - 1u, y - 1u, true);
    if (x < 127u) UI_DrawLineBuffer(gFrameBuffer, x + 1u, y - 4u, x + 1u, y - 1u, true);
    char text[8];
    snprintf(text, sizeof(text), "%u.%u", lo / 10u, lo % 10u);
    GUI_DisplaySmallest(text, x1, 39u, false, true);
    snprintf(text, sizeof(text), "%u.%u", hi / 10u, hi % 10u);
    const uint8_t width = app_fm_tiny_width(text);
    GUI_DisplaySmallest(text, width >= x2 ? 0u : (uint8_t)(x2 - width + 2u), 39u, false, true);
}

static void app_fm_draw_gogu(const app_fm_view_t *v)
{
    char text[20] = {0}, center[20] = {0}, badge[8] = {0}, band[16] = {0};
    const bool ask_save = (v->flags & APP_FM_VIEW_ASK_SAVE) != 0u;
    const bool ask_delete = (v->flags & APP_FM_VIEW_ASK_DELETE) != 0u;

    UI_DisplayClear();
    UI_StatusClear();
    app_draw_battery();
    if (v->f_arm) GUI_DisplaySmallest("F", 72u, 0u, true, true);

    if (v->flags & APP_FM_VIEW_NAME_EDIT) {
        UI_GOGU_DrawTextEditor("CH-NAME", v->name, 15u, "SAVE",
                               v->editor_mode == 2u ? "123" :
                               ((v->flags & APP_FM_VIEW_EDITOR_UPPER) ? "ABC" : "abc"), false, "F:DEL");
        return;
    }
    if (v->flags & APP_FM_VIEW_AUTO_CONFIRM) {
        UI_GOGU_DrawHeader("AUTO SCAN", NULL);
        UI_GOGU_DrawDottedSeparator(9u);
        GUI_DisplaySmallest("SAVED CHANNELS", 36u, 17u, false, true);
        GUI_DisplaySmallest("WILL BE ERASED", 36u, 27u, false, true);
        GUI_DisplaySmallest("SURE?", 54u, 37u, false, true);
        UI_GOGU_DrawFooter("SCAN", NULL, "EXIT");
        return;
    }
    if (v->flags & APP_FM_VIEW_LIVE_EDIT) {
        UI_GOGU_DrawHeader("LIVE RSSI", NULL);
        UI_GOGU_DrawDottedSeparator(9u);
        UI_PrintString((v->flags & APP_FM_VIEW_LIVE_CHOICE) ? "ON" : "OFF", 0u, 127u, 3u, 10u);
        UI_GOGU_DrawFooter("SAVE", "UP/DN", "EXIT");
        return;
    }

    const char *label;
    if (ask_save) { strcpy(badge, "SAVE"); label = "SAVE?"; }
    else if (v->menu_mode != 0u) {
        if (v->is_mr) snprintf(badge, sizeof(badge), "CH%02u", v->sel_ch + 1u);
        else strcpy(badge, "VFO");
        label = v->menu_mode == 3u ? "LIVE RSSI" :
                v->menu_mode == 2u ? "CH-NAME" :
                v->menu_mode == 1u ? "CH-DEL?" : "SAVE?";
    } else if (ask_delete) { strcpy(badge, "DEL"); label = "DEL?"; }
    else if (v->scan_state != 0) {
        strcpy(badge, "SCAN");
        if (v->auto_scan) { snprintf(center, sizeof(center), "A-SCAN %u", v->ch_pos); label = center; }
        else label = "M-SCAN";
    } else if (v->is_mr) {
        snprintf(badge, sizeof(badge), "CH%02u", v->sel_ch + 1u);
        label = v->name[0] ? v->name : badge;
    } else { strcpy(badge, "VFO"); label = "VFO"; }

    UI_GOGU_DrawHeader("FM RADIO", badge);
    if (v->input_len != 0u) {
        if (v->is_mr || ask_save) {
            snprintf(text, sizeof(text), "CH-%u%c", v->input_digits[0],
                     v->input_len > 1u ? (char)('0' + v->input_digits[1]) : '-');
            UI_PrintString(text, 0u, 127u, 1u, 10u);
        } else {
            for (uint8_t i = 0u; i < 4u; i++) text[i + (i == 3u)] = i < v->input_len ? (char)('0' + v->input_digits[i]) : '-';
            text[3] = '.'; text[5] = '\0';
            UI_DisplayFrequency(text, app_fm_big_x(text), 1u, false);
        }
    } else if (ask_save || ask_delete) {
        snprintf(text, sizeof(text), "CH-%02u", (ask_save ? v->save_pos : v->sel_ch) + 1u);
        UI_PrintString(text, 0u, 127u, 1u, 10u);
    } else {
        snprintf(text, sizeof(text), "%u.%u", v->freq_playing / 10u, v->freq_playing % 10u);
        UI_DisplayFrequency(text, app_fm_big_x(text), 1u, false);
    }
    for (uint8_t x = 0u; x < 128u; x++) {
        const uint16_t bits = (uint16_t)gFrameBuffer[1][x] | ((uint16_t)gFrameBuffer[2][x] << 8u);
        gFrameBuffer[1][x] = (uint8_t)(bits << 4u);
        gFrameBuffer[2][x] = (uint8_t)(bits >> 4u);
        gFrameBuffer[3][x] = (uint8_t)(bits >> 12u);
    }

    if (v->is_mr || v->menu_mode || ask_save || ask_delete || (v->scan_state && v->auto_scan)) {
        UI_DrawRectangleBuffer(gFrameBuffer, 8, 29, 119, 43, true);
        UI_PrintStringSmallBold(label, 10u, 117u, 4u);
        for (uint8_t x = 10u; x <= 117u; x++) gFrameBuffer[4][x] <<= 1u;
    } else app_fm_draw_scale(v->freq_playing, v->band);

    const uint16_t lo = BK1080_GetFreqLoLimit(v->band), hi = BK1080_GetFreqHiLimit(v->band);
    snprintf(band, sizeof(band), "%u.%u-%u.%u", lo / 10u, lo % 10u, hi / 10u, hi % 10u);
    UI_GOGU_DrawDottedSeparator(UI_GOGU_TOP_SEPARATOR_Y);
    UI_GOGU_DrawFooter("MENU", band, "EXIT");
    for (uint8_t i = 0u; i < 5u; i++) {
        const uint8_t h = (uint8_t)(2u + i), x = (uint8_t)(1u + i * 4u), top = (uint8_t)(6u - h);
        if (v->rssi_level > i)
            for (uint8_t xx = x; xx <= x + 2u; xx++) UI_DrawLineBuffer(gFrameBuffer, xx, top, xx, 6u, true);
        else UI_DrawLineBuffer(gFrameBuffer, x, 6u, x + 2u, 6u, true);
    }
    if (v->flags & APP_FM_VIEW_LIVE_RSSI) GUI_DisplaySmallest("LIVE", 1u, 11u, false, true);
}
#endif

static void app_fm_commit(void) { app_state.fm_dirty = true; }
#endif

#if defined(ENABLE_GOGUFW_MARINE_COMPAT) && !defined(ENABLE_FEAT_F4HWN_OVERLAY_BEAM)
/* CRC of the catalog's Marine VHF 1.3 executable. It only tests the VFO's
 * mode, bandwidth, code types and compander before drawing its screen. */
#define APP_MARINE_13_CRC 0xf36daa23u

static void app_marine_get(app_beam_channel_t *out)
{
    /* The loader supplies a fresh FM/WIDE VFO, with codes and compander off. */
    _Static_assert(MODULATION_FM == 0 && BANDWIDTH_WIDE == 0 && CODE_TYPE_OFF == 0,
                   "Marine VHF expects zero for FM, wide and disabled codes");
    memset(out, 0, sizeof(*out));
}
#endif

/* Internal callers discard the header on failure, so read directly into their
 * aligned object without another 64-byte stack object and copy. */
static bool app_uses_legacy_gogu_api(const app_header_t *h)
{
    if (h->required_caps & APP_CAP_GOGU_EXT)
        return false;
    for (uint8_t i = 0; i + 5u <= APP_VERSION_LEN && h->version[i]; i++)
        if (!memcmp(h->version + i, "-gogu", 5u))
            return true;
    return false;
}

static uint8_t app_read_validated_header(uint8_t slot, app_header_t *h)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;

    PY25Q16_ReadBuffer(APP_SLOT_BASE(slot), h, sizeof(*h));

    if (h->magic != APP_MAGIC)               return APP_ERR_MAGIC;
    if (h->hdr_version != APP_HDR_VERSION)    return APP_ERR_MAGIC;
    if (h->abi_major != APP_ABI_MAJOR || h->api_min == 0u ||
        (h->api_min > APP_API_LEVEL &&
         (h->api_min > 9u || !app_uses_legacy_gogu_api(h)))) return APP_ERR_ABI;
    if (!(h->flags & APP_FLAG_COMMITTED))     return APP_ERR_NOT_COMMITTED;
    const uint32_t missing_caps = h->required_caps & ~APP_AVAILABLE_CAPS;
    if (missing_caps) {
#if defined(ENABLE_GOGUFW_MARINE_COMPAT) && !defined(ENABLE_FEAT_F4HWN_OVERLAY_BEAM)
        if (missing_caps != APP_CAP_BEAM2 || h->code_crc32 != APP_MARINE_13_CRC)
#endif
            return APP_ERR_CAP;
    }
    if (h->code_size < 2u || h->code_size > APP_OVERLAY_MAX ||
        (uint32_t)h->entry_off > h->code_size - 2u ||   /* leave room for a 2-byte Thumb insn */
        (h->entry_off & 1u) != 0u ||                   /* entry must be Thumb-aligned (even) */
        h->asset_size > APP_ASSET_MAX)
        return APP_ERR_SIZE;

    return APP_OK;
}

/* Resolve the bounded cross-app configuration descriptor used by current
 * upstream APRS Edit/TX. A recognized but invalid descriptor stays read-only
 * and never falls back to the editor's own config sector. */
static void app_config_proxy_resolve(void)
{
    app_state.cfg_proxy = false;
    app_state.cfg_target = 0xFFu;
    app_state.cfg_proxy_len = 0u;
    app_state.cfg_target_offset = 0u;
    app_state.cfg_target_magic = 0u;
    if (app_state.asset_size < sizeof(app_config_proxy_t))
        return;

    app_config_proxy_t proxy;
    PY25Q16_ReadBuffer(APP_SLOT_BASE(app_state.run_slot) + APP_ASSET_OFFSET,
                       &proxy, sizeof(proxy));
    if (proxy.magic != APP_CONFIG_PROXY_MAGIC)
        return;
    app_state.cfg_proxy = true;
    if (proxy.reserved != 0u || proxy.target_len == 0u ||
        proxy.target_len > APP_CONFIG_PROXY_MAX)
        return;

    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; slot++) {
        app_header_t target;
        if (slot == app_state.run_slot ||
            app_read_validated_header(slot, &target) != APP_OK ||
            memcmp(target.name, proxy.target_name, APP_NAME_LEN) != 0 ||
            proxy.target_offset > target.asset_size ||
            proxy.target_len > target.asset_size - proxy.target_offset)
            continue;
        /* Official APRS clients can edit the 117-byte prefix of the GOGU
         * profile. The extra frequency/power bytes stay owned by GOGU. */
        if (proxy.target_magic == APRS_PROFILE_MAGIC &&
            proxy.target_len == APRS_PROFILE_LEN &&
            !(target.required_caps & APP_CAP_GOGU_EXT) &&
            !app_uses_legacy_gogu_api(&target))
            continue;
        uint32_t magic;
        PY25Q16_ReadBuffer(APP_SLOT_BASE(slot) + APP_ASSET_OFFSET +
                           proxy.target_offset, &magic, sizeof(magic));
        if (magic != proxy.target_magic)
            continue;
        app_state.cfg_target = slot;
        app_state.cfg_target_offset = proxy.target_offset;
        app_state.cfg_target_magic = proxy.target_magic;
        app_state.cfg_proxy_len = proxy.target_len;
        return;
    }
}

uint8_t APP_ValidateSlot(uint8_t slot, app_header_t *out_header)
{
    app_header_t h;
    const uint8_t rc = app_read_validated_header(slot, &h);
    /* Preserve the public API: a failed validation leaves out_header intact. */
    if (rc == APP_OK && out_header)
        *out_header = h;
    return rc;
}

uint8_t APP_SlotRevision(void)
{
    return app_state.slot_revision;
}

void APP_NotifySlotChanged(void)
{
    app_state.shortcuts_cached = false;
    app_state.slot_revision++;
}

static int8_t app_shortcut_index(uint8_t shortcut)
{
    if (shortcut == APP_SHORTCUT_SEARCH_FREQ) return 0;
    if (shortcut == APP_SHORTCUT_FOXHUNT) return 1;
    if (shortcut == APP_SHORTCUT_BEACON)  return 2;
    if (shortcut == APP_SHORTCUT_SEARCH_TONE) return 3;
    if (shortcut == APP_SHORTCUT_FM)      return 4;
    if (shortcut == APP_SHORTCUT_BEAM)    return 5;
    if (shortcut == APP_SHORTCUT_FM_MEMORY) return 6;
    if (shortcut == APP_SHORTCUT_TONECALL) return 7;
    return -1;
}

static void app_cache_shortcuts(void)
{
    if (app_state.shortcuts_cached)
        return;

    app_state.shortcut_mask = 0;
    app_state.shortcut_found = 0;
    const uint32_t overlay_vma = (uint32_t)PY25Q16_OverlayBuffer();

    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; slot++) {
        app_header_t h;
        if (app_read_validated_header(slot, &h) != APP_OK || h.link_vma != overlay_vma)
            continue;

        const uint8_t shortcuts = (uint8_t)((h.flags & APP_FLAG_SHORTCUT_MASK) >>
                                            APP_FLAG_SHORTCUT_SHIFT);
        const uint8_t known[] = { APP_SHORTCUT_SEARCH_FREQ, APP_SHORTCUT_FOXHUNT,
                                  APP_SHORTCUT_BEACON, APP_SHORTCUT_SEARCH_TONE,
                                  APP_SHORTCUT_FM, APP_SHORTCUT_BEAM,
                                  APP_SHORTCUT_FM_MEMORY, APP_SHORTCUT_TONECALL };
        for (uint8_t i = 0; i < sizeof(known); i++) {
            const uint8_t shortcut = known[i];
            const int8_t index = app_shortcut_index(shortcut);
            /* Current upstream apps store one shortcut ID, not a bit mask.
             * Search is our intentional exception: ID 9 owns both F+4 and F+*.
             * Let that combined Search binding override an earlier FM/Beam app,
             * while all other IDs remain exact matches. */
            const bool matches = shortcuts == shortcut ||
                                 (shortcuts == APP_SHORTCUT_SEARCH &&
                                  (shortcut == APP_SHORTCUT_SEARCH_FREQ ||
                                   shortcut == APP_SHORTCUT_SEARCH_TONE));
            const uint8_t found = (uint8_t)(1u << index);
            if (matches && (!(app_state.shortcut_found & found) ||
                            shortcuts == APP_SHORTCUT_SEARCH)) {
                app_state.shortcut_found |= found;
                if (shortcut == APP_SHORTCUT_SEARCH_FREQ ||
                    shortcut == APP_SHORTCUT_FOXHUNT ||
                    shortcut == APP_SHORTCUT_BEACON ||
                    shortcut == APP_SHORTCUT_SEARCH_TONE)
                    app_state.shortcut_mask |= shortcut;
                app_state.shortcut_slots[index] = slot;
            }
        }
    }

    app_state.shortcuts_cached = true;
}

uint8_t APP_OverlayShortcutMask(void)
{
    app_cache_shortcuts();
    return app_state.shortcut_mask;
}

bool APP_OverlayShortcutInstalled(uint8_t shortcut)
{
    const int8_t index = app_shortcut_index(shortcut);
    if (index < 0)
        return false;
    app_cache_shortcuts();
    return (app_state.shortcut_found & (uint8_t)(1u << index)) != 0u;
}

uint8_t APP_LaunchOverlayShortcut(uint8_t shortcut)
{
    const int8_t index = app_shortcut_index(shortcut);
    if (index < 0)
        return APP_ERR_MAGIC;

    app_cache_shortcuts();
    if (!(app_state.shortcut_found & (uint8_t)(1u << index)))
        return APP_ERR_MAGIC;
    app_state.launch_shortcut = shortcut;
    const uint8_t rc = APP_LaunchOverlay(app_state.shortcut_slots[index]);
    app_state.launch_shortcut = 0u;
    return rc;
}

static uint8_t app_launch_shortcut(void) { return app_state.launch_shortcut; }
static void app_chain_app(uint8_t target)
{
    if (target == APP_CHAIN_APRS_EDIT || target == APP_CHAIN_APRS_TX ||
        target == APP_CHAIN_FM_VFO || target == APP_CHAIN_FM_MEMORY)
        app_state.chain_target = target;
}

uint8_t APP_SlotInfo(uint8_t slot, app_header_t *out_header)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    app_header_t local;
    app_header_t *h = out_header ? out_header : &local;
    /* Slot info returns the raw header even when its magic is invalid. */
    PY25Q16_ReadBuffer(APP_SLOT_BASE(slot), h, sizeof(*h));
    return (h->magic == APP_MAGIC) ? APP_OK : APP_ERR_MAGIC;
}

/* The immutable template is part of the matched firmware asset pack.  Before
 * launch it is copied into resident MCU RAM: overlay code can dereference it
 * normally, while the 408-byte table does not consume scarce internal flash.
 * The same resident image is patched for the legacy GOGU ABI when required. */
static const app_api_t app_api FW_ASSET = {
    .abi_major        = APP_ABI_MAJOR,
    .api_level        = APP_API_LEVEL,
    .api_size         = sizeof(app_api_t),
    .fb               = gFrameBuffer,
    .display_clear    = UI_DisplayClear,
    .status_clear     = UI_StatusClear,
    .draw_line        = UI_DrawLineBuffer,
    .draw_rect        = UI_DrawRectangleBuffer,
    .print_bold       = UI_PrintStringSmallBold,
    .print_tiny       = GUI_DisplaySmallest,
    .blit_full        = app_blit_full,
    .blit_line        = ST7565_BlitLine,
    .blit_status      = ST7565_BlitStatusLine,
    .get_key          = app_get_key,
    .delay_ms         = SYSTEM_DelayMs,
    .play_tone        = app_play_tone,
    .led              = app_led,
    .print_normal     = UI_PrintStringSmallNormal,
    .print_inverse    = GUI_DisplaySmallestInverse,
    .display_freq     = UI_DisplayFrequency,
    .rssi_dbm         = app_rssi_dbm,
    .bk_read          = app_bk_read,
    .bk_write         = app_bk_write,
    .set_agc          = BK4819_SetAGC,
    .set_af           = app_set_af,
    .audio_path       = app_audio_path,
    .prepare_tone     = app_prepare_tone,
    .play_tone_raw    = app_play_tone_raw,
    .tones_off_rx     = BK4819_TurnsOffTones_TurnsOnRX,
    .rx_freq          = app_rx_freq,
    .cfg_load         = app_cfg_load,
    .cfg_save         = app_cfg_save,
    .draw_battery     = app_draw_battery,
    .battery_sample   = app_battery_sample,
    .backlight_on     = app_backlight_on,
    .backlight_update = app_backlight_update,
    .audio_scope      = UI_DisplayAudioScopeOverlay,
    .status_line      = gStatusLine,
    .tx_state         = app_tx_state,
    .tx_set_params    = RADIO_SetTxParameters,
    .tx_tone          = app_tx_tone,
    .tx_mute          = app_tx_mute,
    .tx_end           = app_tx_end,
    .tx_carrier       = app_tx_carrier,
    .tx_freq          = app_tx_freq,
    .boot_callsign    = app_boot_callsign,
    .print_string     = UI_PrintString,
#ifdef ENABLE_FMRADIO
    .fm_enter         = app_fm_enter,
    .fm_exit          = app_fm_exit,
    .fm_set_freq      = app_fm_set_freq,
    .fm_lo            = BK1080_GetFreqLoLimit,
    .fm_hi            = BK1080_GetFreqHiLimit,
    .fm_mute          = BK1080_Mute,
    .fm_valid         = app_fm_valid,
    .fm_channels      = gFM_Channels,
    .fm_state         = app_fm_state,
    .fm_commit        = app_fm_commit,
#endif
    .nav_dir          = app_nav_dir,
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    .beam_prepare     = app_beam_prepare,
    /* APP_CAP_BEAM2: beam_leave, beam_send, beam_rx and beam_rx_poll stay
     * NULL, the app drives the FSK modem through bk_read/bk_write. */
    .beam_get         = app_beam_get,
    .beam_save        = app_beam_save,
    .beam_draw        = app_beam_draw,
#elif defined(ENABLE_GOGUFW_MARINE_COMPAT)
    .beam_get         = app_marine_get,
#endif
    .ticks_ms         = app_ticks_ms,
    .rand32           = app_rand32,
    .asset_read       = app_asset_read,
    .idivmod          = __aeabi_idivmod,
    .uidivmod         = __aeabi_uidivmod,
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_INFO
    .sys_edition         = Edition,
    .sys_version         = Version,
    .sys_build_date      = BuildDate,
    .sys_build_time      = BuildTime,
    .sys_build_commit    = BuildCommit,
    .sys_flash_end       = &_eflash_used,
    .sys_ram_end         = &_ebss,
    .sys_battery_voltage = &gBatteryVoltageAverage,
    .sys_battery_type    = &gEeprom.BATTERY_TYPE,
    .sys_battery_percent = BATTERY_VoltsToPercent,
    .sys_storage_read    = PY25Q16_ReadBuffer,
    .sys_stack_free_now  = STACK_FreeNow,
    .sys_stack_free_min  = STACK_FreeMinimum,
#endif
    .append_i32       = app_append_i32,
    .af_capture_open  = app_af_capture_open,
    .af_capture_sample= app_af_capture_sample,
    .af_capture_close = app_af_capture_close,
    .cycles_48mhz     = app_cycles_48mhz,
    .draw_frequency   = app_draw_frequency,
    .append_u32       = app_append_u32,
    .handoff          = app_handoff,
    .handoff_read     = app_handoff_read,
    .tx_prepare       = RADIO_PrepareTx,
#ifdef APP_SERIAL
    .serial_read      = app_serial_read,
    .serial_write     = app_serial_write,
    .serial_ctl       = app_serial_ctl,
#endif
    .blit_page        = ST7565_BlitScreen,
    .lcd_feed         = ST7565_Feed,
    .viewer_update    = app_viewer_update,
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    .vfo_stage        = app_vfo_stage,
#endif
    .mr               = app_mr,
    .tx_power         = app_tx_power,
    .gps_position     = app_gps_position,
};

static const gogu_api_t gogu_api_asset FW_ASSET = {
    .magic=APP_GOGU_API_MAGIC, .major=APP_GOGU_API_MAJOR,
    .level=APP_GOGU_API_LEVEL, .size=sizeof(gogu_api_t),
    .launch_shortcut=app_launch_shortcut, .print_small_y=UI_GOGU_PrintSmallAtY,
    .radio_service=APP_OverlayRadioService,
    .search_default_channel=SCANNER_OverlayDefaultChannel,
    .search_channel_info=SCANNER_OverlayChannelInfo, .search_save=SCANNER_OverlaySave,
    .radio_tune=app_radio_tune, .chain_app=app_chain_app,
    .radio_tune_power=app_radio_tune_power, .radio_tune_aprs=app_radio_tune_aprs,
#ifdef ENABLE_FMRADIO
    .fm_rssi_raw=app_fm_rssi_raw, .fm_name_load=app_fm_name_load,
    .fm_name_save=app_fm_name_save, .fm_names_erase=app_fm_names_erase,
    .fm_live_rssi=app_fm_live_rssi, .draw_header=UI_GOGU_DrawHeader,
    .draw_dotted=UI_GOGU_DrawDottedSeparator, .draw_footer=UI_GOGU_DrawFooter,
    .draw_text_editor=UI_GOGU_DrawTextEditor, .fm_radio_service=app_fm_radio_service,
#endif
    .set_text_editor_cursor=app_set_text_editor_cursor,
    .text_editor=app_text_editor_service,
    .voice_tx=app_voice_tx, .key_state=app_key_state,
    .radio_tune_am=app_radio_tune_am,
#ifndef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    .stage_vfo_frequency=app_stage_vfo_frequency,
#endif
};

/* Old GOGU apps use the first 20 extension services at base API byte 328. */
enum { LEGACY_TAIL_OFFSET = 328, LEGACY_TAIL_SIZE = 80 };
_Static_assert(offsetof(app_api_t, append_i32) == LEGACY_TAIL_OFFSET &&
               offsetof(gogu_api_t, set_text_editor_cursor) -
               offsetof(gogu_api_t, launch_shortcut) == LEGACY_TAIL_SIZE &&
               sizeof(app_api_t) == LEGACY_TAIL_OFFSET + LEGACY_TAIL_SIZE,
               "legacy GOGU API layout changed");
static const app_api_t *app_load_api(void)
{
#if defined(ENABLE_UART) || defined(ENABLE_USB)
    app_api_t *const runtime = UART_OverlayApiWorkspace();
#else
    static app_api_t standalone;
    app_api_t *const runtime = &standalone;
#endif
    FW_ASSETS_Read(&app_api, runtime, sizeof(*runtime));
    if (app_state.gogu_ext_allowed)
        FW_ASSETS_Read(&gogu_api_asset, &runtime_gogu_api, sizeof(runtime_gogu_api));
    if (app_state.legacy_gogu_api) {
        runtime->api_level = 9u;
        FW_ASSETS_Read(&gogu_api_asset.launch_shortcut,
                       (uint8_t *)runtime + LEGACY_TAIL_OFFSET,
                       LEGACY_TAIL_SIZE);
    }
    return runtime;
}

/* Preparation and cleanup deliberately live in separate non-inlined calls.
 * This keeps their headers/proxy temporaries off the stack while app code is
 * running; unlike switching SP to RAM top, it cannot overwrite a suspended
 * caller frame. */
__attribute__((noinline))
static uint8_t app_prepare_overlay(uint8_t slot)
{
#ifdef ENABLE_FEAT_F4HWN_FW_ASSETS
    if (!FW_ASSETS_IsValid())
        return APP_ERR_CRC;
#endif
    app_header_t h;
    uint8_t rc = app_read_validated_header(slot, &h);
    if (rc != APP_OK)
        return rc;

    /* The app's absolute data references only resolve if it runs at the exact
     * VMA it was linked for. The overlay VMA varies with the firmware's RAM
     * layout (per preset/features), so the app records its link VMA and we
     * refuse a mismatch cleanly instead of jumping into misaddressed code. */
    uint8_t *ws = PY25Q16_OverlayBuffer();
    if (h.link_vma != (uint32_t)ws)
        return APP_ERR_VMA;

    app_state.loaded_entry_off = h.entry_off;

    /* Repurpose the sector cache: drop any cached config sector, load the code
     * straight in (ReadBuffer bypasses the cache), and verify it in RAM before
     * trusting it. Zeroing first leaves the app's .bss clean. The assets are
     * verified first through the same buffer: a slot written by a host that
     * does not know the asset area (older UV Studio) is refused here instead of
     * handing the app unprogrammed flash. */
    PY25Q16_InvalidateCache();
    bool assets_ok = true;
    if (h.asset_size) {
        PY25Q16_ReadBuffer(APP_SLOT_BASE(slot) + APP_ASSET_OFFSET, ws, h.asset_size);
        assets_ok = (uint16_t)MB_Crc32Bytes(ws, h.asset_size) == h.asset_crc;
    }
    memset(ws, 0, APP_OVERLAY_MAX);
    PY25Q16_ReadBuffer(APP_SLOT_BASE(slot) + APP_CODE_OFFSET, ws, h.code_size);

    if (!assets_ok || MB_Crc32Bytes(ws, h.code_size) != h.code_crc32) {
        PY25Q16_InvalidateCache();
        return APP_ERR_CRC;
    }

    /* Ensure every store to the overlay is visible before we branch into it. */
    __DSB();
    __ISB();

    app_state.run_slot   = slot;   /* for cfg_load / cfg_save / asset_read */
    app_state.asset_size = h.asset_size;
#ifdef ENABLE_GOGUFW_SYSINFO_QR
    /* Stock SystemInfo 1.3 and our build share this asset layout. */
    app_state.sysinfo_qr_override = h.asset_size == SYSINFO_QR_OFFSET + SYSINFO_QR_SIZE &&
        (h.required_caps & APP_CAP_SYSINFO) && !memcmp(h.name, "SystemInfo", sizeof("SystemInfo"));
#endif
    app_state.gogu_ext_allowed = (h.required_caps & APP_CAP_GOGU_EXT) != 0u;
    app_state.legacy_gogu_api = app_uses_legacy_gogu_api(&h);
    app_state.cfg_len    = 0;
    app_config_proxy_resolve();
    app_rng_mix();
#ifdef ENABLE_FMRADIO
    app_state.fm_dirty = false;
    app_state.fm_names_erase = false;
    app_state.fm_name_pending = false;
    app_state.fm_suspended = false;
    app_state.fm_host_active = false;
    app_state.fm_key = KEY_INVALID;
    app_state.fm_resume_ticks = 0u;
    app_state.fm_tune_guard_ticks = 0u;
#endif
#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    app_state.beam_dirty = false;
#endif
    app_state.mr_dirty = false;

    app_state.allow_screen_saver = (h.flags & APP_FLAG_SCREEN_SAVER) != 0;
    app_state.screen_saver_wake = false;
    APP_ModalScreenSaverExit();
    BACKLIGHT_TurnOn();

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    /* The caller enters from a debounced key event, so the resident key state
     * still contains that trigger while the modal app is running. Clear it so
     * K5Viewer is allowed to mirror overlay frames immediately. */
    gKeyReading0 = KEY_INVALID;
    gKeyReading1 = KEY_INVALID;
#endif

    /* Pin RX to the user-selected VFO before the app runs. Under dual watch
     * gRxVfo is whichever VFO the receiver was parked on when F+7 was pressed,
     * so an RF app (FoxHunt, a future S-meter, ...) would measure and display a
     * VFO the user did not pick - sometimes A, sometimes B. Point RX at the
     * selected (TX) VFO and retune so rx_freq(), rssi_dbm() and the tuned
     * hardware all agree on the selected channel. gCurrentVfo follows too:
     * RADIO_SetTxParameters keys it, and dual watch may have left it on the
     * other VFO, so a TX app (APRS TX, Beacon, SSTV) would transmit there while
     * tx_freq() shows the selected one. Save all three pointers:
     * radio apps such as BEAM temporarily replace them while they run. */
    app_state.saved_rx_vfo = gEeprom.RX_VFO;
    app_state.saved_rx      = gRxVfo;
    app_state.saved_tx      = gTxVfo;
    app_state.saved_current = gCurrentVfo;
    app_state.saved_dual_watch_active = gDualWatchActive;
    app_state.saved_schedule_dual_watch = gScheduleDualWatch;
    app_state.saved_dual_watch_countdown = gDualWatchCountdown_10ms;
    /* Every modal RF app owns only the selected VFO.  Show the normal
     * dual-watch hold marker (><) while it runs; the exact pre-app DW/DR/FW
     * runtime phase is restored below instead of being guessed. */
    gDualWatchActive = false;
    gUpdateStatus = true;
    gEeprom.RX_VFO = gEeprom.TX_VFO;
    gRxVfo         = gTxVfo;
    gCurrentVfo    = gTxVfo;

    /* Tune the shared APRS profile before these overlays start their decoders. */
    uint32_t name_prefix, name_suffix;
    memcpy(&name_prefix, h.name, sizeof(name_prefix));
    memcpy(&name_suffix, h.name + sizeof(name_prefix), sizeof(name_suffix));
    if (name_prefix == 0x5353494bu || /* "KISS" */
        (name_prefix == 0x53525041u && /* "APRS" */
         (name_suffix == 0x00585220u || name_suffix == 0x50414d20u))) /* " RX", " MAP" */
        app_radio_tune_aprs();
#if defined(ENABLE_GOGUFW_MARINE_COMPAT) && !defined(ENABLE_FEAT_F4HWN_OVERLAY_BEAM)
    /* Only the known Marine VHF build can pass the BEAM2 check on this preset. */
    else if (h.required_caps & APP_CAP_BEAM2)
        app_radio_tune(15680000u);
#endif
    else
        RADIO_SetupRegisters(true);

    return APP_OK;
}

static void app_commit_config(uint8_t slot)
{
    if (!app_state.cfg_len)
        return;
    uint8_t *const ws = PY25Q16_OverlayBuffer();
    if (app_state.cfg_proxy) {
        if (app_state.cfg_target >= APP_SLOT_COUNT ||
            app_state.cfg_len != app_state.cfg_proxy_len)
            return;
        const uint32_t base = APP_SLOT_BASE(app_state.cfg_target);
        PY25Q16_ReadBuffer(base, ws, APP_SECTOR_SIZE);
        app_header_t *const h = (app_header_t *)ws;
        uint8_t *const assets = ws + APP_ASSET_OFFSET;
        if (h->magic != APP_MAGIC || h->asset_size > APP_ASSET_MAX ||
            app_state.cfg_target_offset + app_state.cfg_len > h->asset_size ||
            !memcmp(assets + app_state.cfg_target_offset, app_cfg_data(), app_state.cfg_len))
            return;
        memcpy(assets + app_state.cfg_target_offset, app_cfg_data(), app_state.cfg_len);
        h->asset_crc = (uint16_t)MB_Crc32Bytes(assets, h->asset_size);
        PY25Q16_OverlayWriteSector(base);
    } else if (app_state.cfg_len <= APP_CONFIG_LOCAL_MAX) {
        const uint32_t base = APP_SLOT_BASE(slot);
        char owner[APP_NAME_LEN];
        PY25Q16_ReadBuffer(base + offsetof(app_header_t, name), owner, sizeof(owner));
        PY25Q16_WriteBuffer(base + APP_CFG_OFFSET, app_cfg_data(), app_state.cfg_len, false);
        PY25Q16_WriteBuffer(base + APP_CFG_OWNER, owner, APP_NAME_LEN, false);
        PY25Q16_InvalidateCache();
    }
}

/* Recover the last staged settings without starting any native app on boot. */
__attribute__((noinline))
void APP_RecoverOverlayConfig(void)
{
    if (PY25Q16_SecurityLocked(1))
        return;
    uint8_t rec[4u + APP_CONFIG_PROXY_MAX];
    uint32_t magic;
    uint16_t off = sizeof(magic);
    PY25Q16_Security(PY25Q16_SEC_READ, APP_JOURNAL_BASE, &magic, sizeof(magic));
    if (magic != APP_JOURNAL_MAGIC) {
        if (magic != UINT32_MAX)
            return;
        while (off < PY25Q16_SECURITY_SIZE) {
            uint16_t n = PY25Q16_SECURITY_SIZE - off;
            if (n > sizeof(rec)) n = sizeof(rec);
            PY25Q16_Security(PY25Q16_SEC_READ, APP_JOURNAL_BASE + off, rec, n);
            for (uint16_t i = 0; i < n; i++)
                if (rec[i] != 0xFFu) return;
            off += n;
        }
        app_state.journal_ready = true;
        return;
    }
    uint8_t slot = APP_JOURNAL_IDLE;
    while (off + 4u <= PY25Q16_SECURITY_SIZE) {
        const uint16_t left = PY25Q16_SECURITY_SIZE - off;
        PY25Q16_Security(PY25Q16_SEC_READ, APP_JOURNAL_BASE + off, rec,
                         left < sizeof(rec) ? left : sizeof(rec));
        const uint8_t len = rec[1];
        if (rec[0] == 0xFFu && len == 0xFFu)
            break;
        uint16_t crc;
        if (len > APP_CONFIG_PROXY_MAX || len + 4u > left) {
            off = PY25Q16_SECURITY_SIZE;
            break;
        }
        memcpy(&crc, rec + 2u + len, sizeof(crc));
        if (crc != (uint16_t)MB_Crc32Bytes(rec, 2u + len)) {
            off = PY25Q16_SECURITY_SIZE;
            break;
        }
        slot = rec[0];
        app_state.cfg_len = len;
        memcpy(app_cfg_data(), rec + 2u, len);
        off += len + 4u;
    }
    app_state.journal_off = off;
    app_state.journal_ready = true;
    app_header_t h;
    if (slot < APP_SLOT_COUNT && app_state.cfg_len &&
        app_read_validated_header(slot, &h) == APP_OK) {
        app_state.run_slot = slot;
        app_state.asset_size = h.asset_size;
        app_config_proxy_resolve();
        PY25Q16_InvalidateCache();
        app_commit_config(slot);
    }
    if (slot != APP_JOURNAL_IDLE)
        app_journal_write(APP_JOURNAL_IDLE, 0u, 0u);
}

static void app_screen_save(uint32_t base, uint16_t asset_size, uint8_t *ws)
{
    if (asset_size < APP_SCREEN_SAVE_LEN)
        return;
    uint8_t *const assets = ws + APP_ASSET_OFFSET;
    uint8_t *const screen = assets + asset_size - APP_SCREEN_SAVE_LEN;
    PY25Q16_InvalidateCache();           /* the overlay held app code */
    PY25Q16_ReadBuffer(base, ws, APP_SECTOR_SIZE);
    if (!memcmp(screen, gStatusLine, sizeof(gStatusLine)) &&
        !memcmp(screen + sizeof(gStatusLine), gFrameBuffer, sizeof(gFrameBuffer)))
        return;
    memcpy(screen, gStatusLine, sizeof(gStatusLine));
    memcpy(screen + sizeof(gStatusLine), gFrameBuffer, sizeof(gFrameBuffer));
    const uint16_t crc = (uint16_t)MB_Crc32Bytes(assets, asset_size);
    memcpy(ws + offsetof(app_header_t, asset_crc), &crc, sizeof(crc));
    PY25Q16_OverlayWriteSector(base);
}

__attribute__((noinline))
static void app_finish_overlay(uint8_t slot)
{
    app_header_t h;
    if (app_read_validated_header(slot, &h) == APP_OK && (h.flags & APP_FLAG_SAVE_SCREEN))
        app_screen_save(APP_SLOT_BASE(slot), h.asset_size, PY25Q16_OverlayBuffer());
    APP_ModalScreenSaverExit();
    BACKLIGHT_TurnOn();
    app_state.allow_screen_saver = false;
    app_state.screen_saver_wake = false;
    gWasFKeyPressed = false;
    gUpdateStatus = true;

#ifdef ENABLE_FMRADIO
    if (app_state.fm_host_active) {
        app_state.fm_host_active = false;
        gKeypadLocked = 0;
    }
#endif

    /* Restore the resident RX/dual-watch tuning the app ran on top of. */
    app_restore_vfos();
    gDualWatchActive = app_state.saved_dual_watch_active;
    gScheduleDualWatch = app_state.saved_schedule_dual_watch;
    gDualWatchCountdown_10ms = app_state.saved_dual_watch_countdown;
    /* CTCSS/DCS lookup tables are external-asset-backed RAM caches.  Refresh
     * them at the overlay trust boundary before both UI and radio setup use
     * them, preventing a transient cache overwrite from appearing as 0.0 Hz
     * until reboot. */
    DCS_Init();
    /* Apps may program AGC through the raw API, bypassing RADIO_SetupAGC's
     * memoized state. Force the resident profile to be written again. */
    RADIO_InvalidateAGCCache();
    RADIO_ConfigureSquelchAndOutputPower(gTxVfo);
    RADIO_SetupRegisters(true);

    /* The overlay held app code, not a valid config sector. */
    PY25Q16_InvalidateCache();

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_BEAM
    app_beam_commit();
#endif
    app_mr_commit();

    app_commit_config(slot);
    app_journal_write(APP_JOURNAL_IDLE, 0u, 0u);
#ifdef ENABLE_FMRADIO
    app_fm_names_commit();
    if (app_state.fm_dirty) {
        app_state.fm_dirty = false;
        SETTINGS_SaveFM();
        PY25Q16_InvalidateCache();
    }
#endif

    /* SysTick keeps advancing the idle timer while an overlay owns the main
     * loop, but the overlay cannot service a pending power-save request.
     * Treat returning from the app as user activity so that a request which
     * expired inside the overlay cannot put the radio to sleep immediately. */
    gBatterySaveCountdown_10ms = battery_save_count_10ms;
    gSchedulePowerSave = false;
    gPowerSaveCountdownExpired = false;
}

static bool app_find_named_slot(const char *name, uint8_t name_len, uint8_t *slot_out)
{
    app_header_t h;
    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; slot++) {
        if (app_read_validated_header(slot, &h) == APP_OK &&
            !memcmp(h.name, name, name_len) && h.name[name_len] == '\0') {
            *slot_out = slot;
            return true;
        }
    }
    return false;
}

static bool app_handoff(const char *name, const void *msg, uint8_t len)
{
    app_state.handoff_next=0; app_state.handoff_len=0; app_state.handoff_unread=false;
    uint8_t slot;
    uint8_t n=0; while(n<APP_NAME_LEN && name[n]) n++;
    if (n==APP_NAME_LEN || !app_find_named_slot(name,n,&slot)) return false;
    if(len>APP_HANDOFF_MAX) len=APP_HANDOFF_MAX;
    if(len && msg) memcpy(app_handoff_buf,msg,len);
    app_state.handoff_len=len; app_state.handoff_from=app_state.run_slot; app_state.handoff_next=slot+1u;
    return true;
}

static int16_t app_handoff_read(void *buf, uint8_t max, char *from)
{
    if(!app_state.handoff_unread) return -1;
    app_state.handoff_unread=false;
    const uint8_t n=app_state.handoff_len<max?app_state.handoff_len:max;
    if(n && buf) memcpy(buf,app_handoff_buf,n);
    if(from){ PY25Q16_ReadBuffer(APP_SLOT_BASE(app_state.handoff_from)+offsetof(app_header_t,name),from,APP_NAME_LEN); from[APP_NAME_LEN]='\0'; }
    return app_state.handoff_len;
}

bool APP_WaitKeyRelease(void)
{
    uint8_t stable = 0u;
    uint8_t exit_left = 100u;
    while (stable < 10u) {
        const KEY_Code_t key = KEYBOARD_Poll();
        if (!GPIO_IsPttPressed() && key == KEY_INVALID)
            stable++;
        else
            stable = 0u;
        SYSTEM_DelayMs(10u);
        APP_ModalBacklightTick(true);
        if (key == KEY_EXIT && --exit_left == 0u)
            return true;
    }
    return false;
}

uint8_t gAppLastSlot;

uint8_t APP_LaunchOverlay(uint8_t slot)
{
#ifdef ENABLE_MESSENGER
    /* Vault initialization can use the sector cache. Finish it before loading
     * overlay code so the callsign callback only needs to read. */
    MSG_STORE_Init();
#endif
    const uint8_t saved_context = app_state.launch_shortcut;
    uint8_t fast_hops = 0u;
    gAppVfoExit = false;
    app_state.handoff_next = 0u;
    app_state.handoff_unread = false;
    uint8_t rc;
    for (;;) {
        gAppLastSlot = slot;
        const uint32_t started = SCHEDULER_GetTick10ms();
        app_state.chain_target = APP_CHAIN_NONE;
#ifdef ENABLE_MESSENGER
        /* Release only Messenger's FSK ownership here.  Do not call the full
         * voice restore: it reselects A/B and would destroy a promoted Full
         * Watch RX target before app_prepare_overlay() saves it.  The prepare
         * step below performs the authoritative analog register setup. */
        MSG_RF_PrepareVoxVoiceTx();
#endif
        rc = app_prepare_overlay(slot);
        if (rc == APP_OK) {
            app_state.journal_pending = false;
            app_journal_write(slot, 0u, APP_JOURNAL_RESERVE);
            uint8_t *const ws = PY25Q16_OverlayBuffer();
            app_entry_t entry = (app_entry_t)(
                ((uint32_t)ws + app_state.loaded_entry_off) | 1u);
            entry(app_load_api());
#ifdef APP_SERIAL
            app_serial_release();
#endif
            app_af_capture_close();
            app_finish_overlay(slot);
        }
        const uint8_t target = app_state.chain_target;
        if (rc != APP_OK)
            break;

        if (!app_state.handoff_next && target == APP_CHAIN_NONE)
            break;
        fast_hops = SCHEDULER_GetTick10ms() - started < 30u ? fast_hops + 1u : 0u;
        if (APP_WaitKeyRelease() || fast_hops >= 8u) {
            rc = APP_CHAIN_ABORTED;
            break;
        }

        if (app_state.handoff_next) {
            slot = app_state.handoff_next - 1u;
            app_state.handoff_next = 0u;
            app_state.handoff_unread = true;
            continue;
        }

        const char *name;
        uint8_t len;
        if (target == APP_CHAIN_APRS_EDIT) { name = "APRS Edit"; len = 9u; }
        else if (target == APP_CHAIN_APRS_TX) { name = "APRS TX"; len = 7u; }
        else if (target == APP_CHAIN_FM_VFO) { name = "FM VFO"; len = 6u; }
        else { name = "FM Memory"; len = 9u; }
        if (!app_find_named_slot(name, len, &slot))
            break;
        app_state.launch_shortcut = target == APP_CHAIN_APRS_EDIT
                                  ? APP_LAUNCH_FROM_APRS_TX : 0u;
    }
    app_state.launch_shortcut = saved_context;
    return rc;
}

uint8_t APP_SlotErase(uint8_t slot, bool preserve_config)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    uint32_t base = APP_SLOT_BASE(slot);
    /* An update erases the slot before the host rewrites it: keep the config
     * and its owner tag across the erase (an untagged config is given the
     * installed app's name), so that the same app finds its settings again. */
    uint8_t keep[APP_CFG_OWNER + APP_NAME_LEN - APP_CFG_OFFSET];
    uint8_t *const owner = keep + (APP_CFG_OWNER - APP_CFG_OFFSET);
    *owner = 0xFFu;
    if (preserve_config) {
        app_header_t h;
        PY25Q16_ReadBuffer(base + APP_CFG_OFFSET, keep, sizeof(keep));
        if (*owner == 0xFFu && app_read_validated_header(slot, &h) == APP_OK)
            memcpy(owner, h.name, APP_NAME_LEN);
    }
    for (uint32_t off = 0; off < APP_SLOT_STRIDE; off += APP_SECTOR_SIZE)
        PY25Q16_SectorErase(base + off);
    if (*owner != 0xFFu)
        PY25Q16_WriteBuffer(base + APP_CFG_OFFSET, keep, sizeof(keep), false);
    APP_NotifySlotChanged();
    return APP_OK;
}

uint8_t APP_SlotTransfer(uint8_t slot, uint32_t offset, void *data, uint16_t len, bool read)
{
    if (slot >= APP_SLOT_COUNT)
        return APP_ERR_SLOT;
    if (len > APP_SLOT_STRIDE || offset > APP_SLOT_STRIDE - len)
        return APP_ERR_SIZE;

    const uint32_t address = APP_SLOT_BASE(slot) + offset;
    if (read) {
        PY25Q16_ReadBuffer(address, data, len);
    } else {
        PY25Q16_WriteBuffer(address, data, len, false);
        app_state.shortcuts_cached = false;
    }
    return APP_OK;
}

#endif /* ENABLE_FEAT_F4HWN_OVERLAY_APPS */
