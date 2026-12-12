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
 * Overlay-app ABI (POC).
 *
 * A leaf, modal "overlay app" is a self-contained code blob stored in the
 * external SPI flash and copied into the 4 KiB overlay RAM (the PY25Q16 sector
 * cache) to run, then discarded. It is linked with NOCROSSREFS and must not
 * reference resident firmware symbols: every service it needs is reached through
 * this table, which the loader fills and passes to the entry point.
 *
 *   void app_main(const app_api_t *api);   // entry, at blob offset 0
 *
 * Both the firmware loader and the app include THIS header.  Within one ABI
 * major, app_api_t is append-only: existing fields may never move, disappear or
 * change signature.  Append a service and bump APP_API_LEVEL; only apps using
 * that service need the new level.  A breaking layout change bumps
 * APP_ABI_MAJOR and resets APP_API_LEVEL to 1.
 */

#ifndef APPS_APP_API_H
#define APPS_APP_API_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* API levels within ABI major 1, one per published release (what a release
 * ships is frozen; services added before the next release join its level):
 *   1  v6.0.0 baseline: every service up to and including beam_draw
 *   2  ticks_ms, rand32, asset_read (+ app_header_t asset_size / asset_crc),
 *      idivmod, uidivmod (the resident division helpers), Labs system info,
 *      current and minimum-since-boot free stack/RAM margin
 *   3  official F4HWN v6.3.0 services: number formatting, direct RX-audio
 *      capture, 48 MHz timing, frequency drawing, app hand-off, quiet TX
 *      preparation, USB serial, paced LCD output and deferred VFO staging.
 *
 *   4  official F4HWN v7 services: memory-channel query/list/staging,
 *      application TX power and fresh K5Viewer GPS position.
 *
 * GOGUFW-specific services are capability-gated extensions outside the
 * official table. They do not consume private API-level numbers. */
#define APP_ABI_MAJOR  1u
#define APP_API_LEVEL  4u

#define APP_NAME_LEN    16
#define APP_HANDOFF_MAX 32u

/* Minimum API level of an app that ships read-only assets (pack_app.py). */
#define APP_API_ASSETS 2u
#define APP_API_MEMORY 4u
#define APP_API_GPS    4u

/* KEY codes mirrored from driver/keyboard.h (enum KEY_Code_e). Kept in sync by
 * value so the app stays independent of the firmware headers. */
enum {
    APP_KEY_0       = 0,
    APP_KEY_1       = 1,
    APP_KEY_2       = 2,
    APP_KEY_3       = 3,
    APP_KEY_4       = 4,
    APP_KEY_5       = 5,
    APP_KEY_6       = 6,
    APP_KEY_7       = 7,
    APP_KEY_8       = 8,
    APP_KEY_9       = 9,
    APP_KEY_MENU    = 10,
    APP_KEY_UP      = 11,
    APP_KEY_DOWN    = 12,
    APP_KEY_EXIT    = 13,
    APP_KEY_STAR    = 14,
    APP_KEY_F       = 15,
    APP_KEY_PTT     = 16,
    APP_KEY_SIDE2   = 17,
    APP_KEY_SIDE1   = 18,
    APP_KEY_INVALID = 19,
    APP_KEY_SAVER   = 0xFD, /* virtual: saver active, skip this app frame       */
    APP_KEY_WAKE    = 0xFE, /* virtual: saver dismissed, redraw without action */
};

enum {
    APP_TEXT_START,
    APP_TEXT_SHORT,
    APP_TEXT_LONG,
    APP_TEXT_TICK_50MS,
};

enum {
    APP_CHAIN_NONE      = 0,
    APP_CHAIN_APRS_EDIT = 1,
    APP_CHAIN_APRS_TX   = 2,
    APP_CHAIN_FM_VFO    = 3,
    APP_CHAIN_FM_MEMORY = 4,
};

/* launch_shortcut() context used only for an app-to-app hand-off. */
#define APP_LAUNCH_FROM_APRS_TX 0x80u

/* The framebuffer is the resident gFrameBuffer[FRAME_LINES][128]; the app draws
 * into it and calls a blit_* to push it to the LCD. */
typedef uint8_t (*app_fb_t)[128];

typedef struct {
    int32_t lat_cas;
    int32_t lon_cas;
} app_gps_position_t;

_Static_assert(sizeof(app_gps_position_t) == 8u,
               "app GPS position layout must stay stable");

/* Broadcast FM shared state (mirrors gEeprom.FM_*), read/written via fm_state. */
#define APP_FM_CH_MAX 48
typedef struct {
    uint16_t freq_playing;   /* current tuned frequency (0.1 MHz) */
    uint16_t sel_freq;       /* last VFO frequency                */
    uint8_t  band;           /* 0..3                              */
    uint8_t  is_mr;          /* memory mode                       */
    uint8_t  sel_ch;         /* selected memory channel 0..47     */
} app_fm_state_t;

/* Pointer-free BEAM channel description.  The resident bridge translates this
 * stable ABI type to/from feature-dependent VFO_Info_t. */
typedef struct {
    uint32_t rx_frequency;
    uint32_t tx_offset_frequency;
    uint8_t  rx_code;
    uint8_t  tx_code;
    uint8_t  rx_codetype;
    uint8_t  tx_codetype;
    uint8_t  modulation;
    uint8_t  tx_offset_direction;
    uint8_t  tx_lock;
    uint8_t  busy_channel_lock;
    uint8_t  output_power;
    uint8_t  channel_bandwidth;
    uint8_t  frequency_reverse;
    uint8_t  dtmf_ptt_id_mode;
    uint8_t  dtmf_decoding_enable;
    uint8_t  step_setting;
    uint8_t  scrambling_type;
    uint8_t  band;
    uint8_t  scanlist;
    uint8_t  compander;
    char     name[16]; /* fixed-width wire field; NUL termination is not required */
} app_beam_channel_t;

typedef struct {
    uint32_t rx_frequency;
    char     name[11];
} app_mr_channel_t;

_Static_assert(offsetof(app_mr_channel_t, name) == 4u &&
               sizeof(app_mr_channel_t) == 16u,
               "memory-channel ABI layout changed");

enum {
    APP_MR_READ      = 0,
    APP_MR_LIST_NAME = 1,
    APP_MR_STAGE     = 2,
};
#define APP_MR_LISTS 24u
#define APP_MR_COUNT 1024u
#define APP_MR_EVERY (APP_MR_LISTS + 1u)
#define APP_MR_INVALID (-1)

_Static_assert(sizeof(app_beam_channel_t) == 44u,
               "BEAM ABI/wire channel layout changed");

enum {
    APP_BEAM_RX_WAIT  = 0,
    APP_BEAM_RX_READY = 1,
    APP_BEAM_RX_ERROR = 2,
};

/* CRITICAL PERSISTENCE RULE
 *
 * The app executes from the RAM buffer also used as PY25Q16's sector cache.
 * Therefore no API callback may erase or write external flash while app_main()
 * is running: a read-modify-write would overwrite the executing app.  Services
 * such as cfg_save, fm_commit and beam_save must only stage resident RAM state;
 * APP_LaunchOverlay commits it after app_main() returns. */

typedef struct app_api {
    /* Fixed four-byte prefix; services remain naturally pointer-aligned. */
    uint8_t   abi_major;            /* == APP_ABI_MAJOR                         */
    uint8_t   api_level;            /* == APP_API_LEVEL                         */
    uint16_t  api_size;             /* sizeof(app_api_t), for optional probing  */

    app_fb_t  fb;                   /* -> gFrameBuffer                          */

    /* ---- display ---- */
    void (*display_clear)(void);                                   /* UI_DisplayClear      */
    void (*status_clear)(void);                                    /* UI_StatusClear       */
    void (*draw_line)(app_fb_t fb, int16_t x1, int16_t y1,
                      int16_t x2, int16_t y2, bool black);         /* UI_DrawLineBuffer    */
    void (*draw_rect)(app_fb_t fb, int16_t x1, int16_t y1,
                      int16_t x2, int16_t y2, bool black);         /* UI_DrawRectangleBuffer */
    void (*print_bold)(const char *s, uint8_t start,
                       uint8_t end, uint8_t line);                 /* UI_PrintStringSmallBold */
    void (*print_tiny)(const char *s, uint8_t x, uint8_t y,
                       bool statusbar, bool fill);                 /* GUI_DisplaySmallest  */
    void (*blit_full)(void);                                       /* ST7565_BlitFullScreen */
    void (*blit_line)(unsigned line);                              /* ST7565_BlitLine      */
    void (*blit_status)(void);                                     /* ST7565_BlitStatusLine */

    /* ---- input / system ---- */
    uint8_t (*get_key)(void);       /* KEYBOARD_GetKey, returns an APP_KEY_* code */
    void    (*delay_ms)(uint32_t ms);                              /* SYSTEM_DelayMs        */
    /* ---- audio / indicator ---- */
    void (*play_tone)(uint16_t tone, uint16_t ms);  /* full BK4819 tone burst + AF path */
    void (*led)(bool on);                           /* green GPIO indicator             */

    /* ---- extra text drawing ---- */
    void (*print_normal)(const char *s, uint8_t start, uint8_t end, uint8_t line); /* UI_PrintStringSmallNormal */
    void (*print_inverse)(const char *s, uint8_t x, uint8_t line,
                          bool statusbar, bool fill, uint8_t endX);                /* GUI_DisplaySmallestInverse */
    void (*display_freq)(const char *s, uint8_t x, uint8_t y, bool statusbar);     /* UI_DisplayFrequency (big font) */

    /* ---- BK4819 radio access ---- */
    int16_t  (*rssi_dbm)(void);                  /* corrected RSSI of the RX VFO, dBm      */
    uint16_t (*bk_read)(uint8_t reg);            /* BK4819_ReadRegister                    */
    void     (*bk_write)(uint8_t reg, uint16_t v);/* BK4819_WriteRegister                  */
    void     (*set_agc)(bool on);                /* BK4819_SetAGC                          */
    void     (*set_af)(uint8_t mode);            /* BK4819_SetAF (APP_AF_* below)          */
    void     (*audio_path)(bool on);             /* AUDIO_AudioPathOn/Off                  */
    void     (*prepare_tone)(void);              /* BK4819_PrepareToPlayTone(true)         */
    void     (*play_tone_raw)(uint16_t hz, uint16_t ms); /* BK4819_PlayToneRaw             */
    void     (*tones_off_rx)(void);              /* BK4819_TurnsOffTones_TurnsOnRX         */
    uint32_t (*rx_freq)(void);                   /* current RX VFO frequency (x10 Hz)      */

    /* ---- config persistence (deferred: staged now, committed on exit) ---- */
    void (*cfg_load)(uint8_t *buf, uint8_t len); /* read the app's saved config bytes      */
    void (*cfg_save)(const uint8_t *buf, uint8_t len); /* stage bytes; resident commits after the app returns */

    /* ---- battery + backlight ---- */
    void (*draw_battery)(void);      /* UI_DrawStatusBattery into the status line */
    void (*battery_sample)(void);    /* periodic ADC sample so the level stays live */
    void (*backlight_on)(void);      /* BACKLIGHT_TurnOn                          */
    void (*backlight_update)(void);  /* resident fade + BLTime service            */
    void (*audio_scope)(uint8_t line, bool active); /* shared MAIN microphone scope */

    uint8_t *status_line;            /* -> gStatusLine (for status-bar icons)     */

    /* ---- TX (beacon) ---- */
    uint8_t  (*tx_state)(void);      /* 0 = OK to transmit, else a denial code    */
    void     (*tx_set_params)(void); /* RADIO_SetTxParameters (key up: carrier+PA) */
    void     (*tx_tone)(uint16_t hz);/* BK4819_TransmitTone prime (MCW tone)       */
    void     (*tx_mute)(bool on);    /* key the tone on(false)/off(true) via TxMute */
    void     (*tx_end)(void);        /* PA off + RADIO_SetupRegisters (back to RX) */
    void     (*tx_carrier)(bool on); /* gate the PA on/off (beacon CARR carrier keying) */
    uint32_t (*tx_freq)(void);       /* current TX VFO frequency (x10 Hz)          */
    void     (*boot_callsign)(char *buf, uint8_t len); /* CllSgn first, sanitised boot-message fallback */
    void     (*print_string)(const char *s, uint8_t start, uint8_t end,
                             uint8_t line, uint8_t width);   /* UI_PrintString (big font) */

    /* ---- broadcast FM (BK1080) ---- */
    void     (*fm_enter)(uint16_t freq, uint8_t band);  /* BK1080_Init + antenna filter + audio on */
    void     (*fm_exit)(void);                          /* audio off + BK1080_Init0 + restore filter */
    void     (*fm_set_freq)(uint16_t freq, uint8_t band);/* BK1080_SetFrequency (freq in 0.1 MHz) */
    uint16_t (*fm_lo)(uint8_t band);                    /* band low  limit (0.1 MHz) */
    uint16_t (*fm_hi)(uint8_t band);                    /* band high limit (0.1 MHz) */
    void     (*fm_mute)(bool mute);                     /* BK1080_Mute                */
    int8_t   (*fm_valid)(uint16_t freq, uint16_t lo);   /* FM_CheckFrequencyLock: 0 = station */
    uint16_t *fm_channels;                              /* -> gFM_Channels[APP_FM_CH_MAX], shared RAM r/w */
    void     (*fm_state)(app_fm_state_t *s, bool write);/* read/write the resident gEeprom.FM_* */
    void     (*fm_commit)(void);                        /* deferred SETTINGS_SaveFM (config + channels) */

    /* ---- navigation (API level 1 baseline) ----
     * Convert a raw APP_KEY_UP/DOWN into a semantic value direction:
     *   UV-K5 UP/DOWN    -> +1/-1
     *   UV-K1 LEFT/RIGHT -> -1/+1
     * Returns 0 for any other key. Keep get_key() raw for spatial controls. */
    int8_t (*nav_dir)(uint8_t key);

    /* ---- BEAM channel transfer ----
     * APP_CAP_BEAM (v6.0.0, retired): every service below, FSK included.
     * APP_CAP_BEAM2: only beam_prepare (tunes the channel, no FSK setup),
     * beam_get, beam_save and beam_draw; the app drives the FSK modem through
     * bk_read/bk_write, and beam_leave/send/rx/rx_poll are NULL. */
    void     (*beam_prepare)(void); /* tune the fixed narrow-band FSK channel */
    void     (*beam_leave)(void); /* defensively stop FSK before app return */
    void     (*beam_get)(app_beam_channel_t *channel); /* export selected VFO */
    uint16_t (*beam_save)(const app_beam_channel_t *channel); /* first free MR, or 0xffff */
    void     (*beam_send)(uint16_t *packet); /* transmit one 36-word FSK packet */
    void     (*beam_rx)(bool start);         /* arm or stop FSK reception */
    uint8_t  (*beam_rx_poll)(uint16_t *packet); /* APP_BEAM_RX_* */
    void     (*beam_draw)(const char *status); /* MAIN display with one BEAM center line */

    /* ---- API level 2: time, randomness, read-only assets ---- */
    /* Free-running millisecond clock with 10 ms resolution (SysTick).  Compare
     * with unsigned subtraction: (api->ticks_ms() - start) >= period. */
    uint32_t (*ticks_ms)(void);
    /* xorshift32 PRNG, never 0.  The resident state persists across launches
     * and is re-mixed with RSSI noise and SysTick jitter at each launch, so apps
     * need no seed of their own. */
    uint32_t (*rand32)(void);
    /* Copy len bytes of this app's assets, starting at offset, into buf.  The
     * read is clamped to the packed asset size; returns the byte count copied
     * (0 past the end or when the app has no assets).  The loader verified the
     * assets' CRC before launch.  buf may live in the overlay (.bss) or on the
     * stack. */
    uint16_t (*asset_read)(uint16_t offset, void *buf, uint16_t len);

    /* ---- API level 2: integer division ---- */
    /* The resident run-time helpers (the Cortex-M0+ has no divide
     * instruction), so an app needs no libgcc division of its own: its
     * __aeabi_idivmod / __aeabi_uidivmod (and the __aeabi_idiv / __aeabi_uidiv
     * aliases) just forward here.  C division (truncated toward zero), the
     * quotient in the low word (r0) and the remainder in the high word (r1), as
     * the AEABI helpers return them; x / 0 gives 0, remainder x. */
    uint64_t (*idivmod)(int32_t n, int32_t d);
    uint64_t (*uidivmod)(uint32_t n, uint32_t d);

    /* ---- API level 2: zero-code Labs system information ---- */
    const char *sys_edition;
    const char *sys_version;
    const char *sys_build_date;
    const char *sys_build_time;
    const char *sys_build_commit;
    const void *sys_flash_end;
    const void *sys_ram_end;
    const uint16_t *sys_battery_voltage;
    const void *sys_battery_type;
    unsigned int (*sys_battery_percent)(unsigned int voltage_10mV);
    void (*sys_storage_read)(uint32_t address, void *buffer, uint32_t size);

    /* ---- API level 2: stack watermark diagnostics ---- */
    uint32_t (*sys_stack_free_now)(void);
    uint32_t (*sys_stack_free_min)(void);

    /* ---- official F4HWN API level 3 (v6.3.0; offsets 328..395) ---- */
    char *(*append_i32)(char *dst, int32_t v);
    void     (*af_capture_open)(void);
    uint16_t (*af_capture_sample)(void);
    void     (*af_capture_close)(void);
    uint32_t (*cycles_48mhz)(void);
    void (*draw_frequency)(uint32_t f_10hz, uint8_t x, uint8_t line);
    char *(*append_u32)(char *dst, uint32_t u);
    bool    (*handoff)(const char *name, const void *msg, uint8_t len);
    int16_t (*handoff_read)(void *buf, uint8_t max, char *from);
    void    (*tx_prepare)(void);
    uint16_t (*serial_read)(uint8_t port, void *buf, uint16_t len);
    bool     (*serial_write)(uint8_t port, const void *buf, uint16_t len);
    uint8_t  (*serial_ctl)(uint8_t port, uint32_t baud);
    void     (*blit_page)(uint8_t page);
    bool     (*lcd_feed)(unsigned n);
    void     (*viewer_update)(void);
    bool     (*vfo_stage)(const app_beam_channel_t *ch);

    /* ---- official API level 4 ---- */
    int      (*mr)(uint8_t op, uint16_t index, void *out);
    uint8_t  (*tx_power)(uint8_t level);
    bool     (*gps_position)(app_gps_position_t *out);

} app_api_t;

_Static_assert(offsetof(app_api_t, sys_edition) == 276u &&
               offsetof(app_api_t, append_i32) == 328u &&
               offsetof(app_api_t, handoff) == 356u &&
               offsetof(app_api_t, tx_prepare) == 364u &&
               offsetof(app_api_t, serial_read) == 368u &&
               offsetof(app_api_t, blit_page) == 380u &&
               offsetof(app_api_t, vfo_stage) == 392u &&
               offsetof(app_api_t, mr) == 396u &&
               offsetof(app_api_t, tx_power) == 400u &&
               offsetof(app_api_t, gps_position) == 404u &&
               sizeof(app_api_t) == 408u,
               "official F4HWN append-only API layout changed");

/* GOGUFW services deliberately live outside app_api_t.  APP_GoguApi() discovers
 * this table through asset_read's otherwise-invalid 0xffff offset, so future
 * official API levels remain free to append fields after byte 408. */
#define APP_GOGU_API_MAGIC 0x55474F47u /* "GOGU" little-endian */
#define APP_GOGU_API_MAJOR 1u
#define APP_GOGU_API_LEVEL 7u
#define APP_GOGU_API_QUERY 0xFFFFu

typedef struct gogu_api {
    uint32_t magic;
    uint8_t  major;
    uint8_t  level;
    uint16_t size;

    uint8_t (*launch_shortcut)(void);
    void (*print_small_y)(const char *text, uint8_t x, uint8_t y, bool inverted);
    void (*radio_service)(void);
    uint16_t (*search_default_channel)(void);
    bool (*search_channel_info)(uint16_t channel, char *name, uint8_t name_size);
    bool (*search_save)(uint32_t frequency, uint16_t tone,
                        uint8_t tone_type, bool single_frequency, uint16_t channel);

    /* Temporary private RF target.
     * Builds a non-persistent FM VFO at frequency (x10 Hz). The loader restores
     * the user's selected Full Watch/A/B target when the app returns. */
    void (*radio_tune)(uint32_t frequency);

    /* Legacy numeric deferred app-to-app chaining.
     * The request is acted on only after the current overlay has returned and
     * its staged configuration has been committed. */
    void (*chain_app)(uint8_t target);

    /* Private RF target with explicit output power.
     * Power is APP_RADIO_POWER_LOW1..HIGH. Like radio_tune(), the user's VFO
     * is restored automatically when the app returns. */
    void (*radio_tune_power)(uint32_t frequency, uint8_t power);

    /* Shared APRS profile radio target.
     * Tunes the private app VFO to APRS TX's persistent profile frequency and
     * output power, falling back to 144.800 MHz/HIGH if it is invalid. */
    void (*radio_tune_aprs)(void);

    /* GOGUFW Broadcast-FM extensions.
     * Name writes are staged in resident RAM and committed only after the
     * overlay returns, because the app executes from the flash cache buffer. */
    uint8_t (*fm_rssi_raw)(void);
    void (*fm_name_load)(uint8_t channel, char *name, uint8_t len);
    void (*fm_name_save)(uint8_t channel, const char *name, uint8_t len);
    void (*fm_names_erase)(void);
    void (*fm_live_rssi)(bool *enabled, bool write);
    void (*draw_header)(const char *title, const char *badge);
    void (*draw_dotted)(uint8_t y);
    void (*draw_footer)(const char *left, const char *center, const char *right);
    void (*draw_text_editor)(const char *title, const char *text, uint8_t max_len,
                             const char *primary_action, const char *mode,
                             bool multiline, const char *footer_center);

    /* Resident-channel priority while Broadcast FM runs.
     * Returns true while main-channel RX owns the audio/display, including the
     * same five-second post-RX hold used by the former resident FM screen.
     * Level 6: frequency zero runs this service without the FM chip. Pass
     * fm_scanning=true once to tune to the saved voice VFO, then poll every
     * 50 ms with false. Pause the app's audio capture before probing. */
    bool (*fm_radio_service)(uint16_t fm_freq, uint8_t fm_band, bool fm_scanning);

    /* API level 2: lets overlay editors use the resident text-editor caret
     * without changing the level-1 draw_text_editor signature. */
    void (*set_text_editor_cursor)(uint8_t cursor);
    /* Runs the same insertion editor as resident screens. The return value is
     * cursor in bits 0..7 and input mode in bits 8..15. */
    uint16_t (*text_editor)(char *text, uint8_t max_len, uint8_t key, uint8_t action);

    /* API level 3: normal analog voice PTT for split-frequency overlays. */
    bool (*voice_tx)(bool on);

    /* API level 4: resident F/key-lock state for modal overlays. Action 0
     * queries, 1 hides F, 2 toggles F and 3 toggles the persistent lock.
     * State-changing actions redraw the complete resident status bar. */
    uint8_t (*key_state)(uint8_t action);

    /* API level 5: non-persistent AM receive target at frequency (x10 Hz).
     * The selected resident VFO is restored when the overlay returns. */
    void (*radio_tune_am)(uint32_t frequency);

    /* API level 7: stage a 5 kHz receive frequency for the selected A/B VFO.
     * The firmware saves it and returns to the main screen on overlay exit. */
    bool (*stage_vfo_frequency)(uint32_t frequency);

} gogu_api_t;

_Static_assert(sizeof(gogu_api_t) == 112u,
               "GOGUFW extension ABI changed");

static inline const gogu_api_t *APP_GoguApi(const app_api_t *api)
{
    const gogu_api_t *gogu = NULL;
    /* APP_CAP_GOGU_EXT made the loader validate this provider before launch;
     * keep the app-side discovery tiny enough for the 4 KiB overlay. */
    if (api->asset_read(APP_GOGU_API_QUERY, &gogu, sizeof(gogu)) != sizeof(gogu))
        return NULL;
    return gogu;
}

enum { APP_SERIAL_USB = 0, APP_SERIAL_KPLUG = 1 };
#define APP_SERIAL_OK      0x01u
#define APP_SERIAL_HOST    0x02u
#define APP_SERIAL_LOST    0x04u
#define APP_SERIAL_TIMEOUT 0x08u
#define APP_SERIAL_ENUM    0x10u

static inline bool app_cycles_before(uint32_t now, uint32_t deadline)
{
    return (int32_t)(now - deadline) < 0;
}

static inline bool app_cycles_reached(uint32_t now, uint32_t deadline)
{
    return !app_cycles_before(now, deadline);
}

/* BK4819 AF modes for set_af (mirror driver/bk4819.h values). */
enum { APP_AF_MUTE = 0, APP_AF_FM = 1, APP_AF_AM = 7 };

enum {
    APP_RADIO_POWER_LOW1 = 0,
    APP_RADIO_POWER_LOW2,
    APP_RADIO_POWER_LOW3,
    APP_RADIO_POWER_LOW4,
    APP_RADIO_POWER_LOW5,
    APP_RADIO_POWER_MID,
    APP_RADIO_POWER_HIGH
};

/* Register ids the apps use (mirror driver/bk4819-regs.h). */
enum { APP_BK_REG_13 = 0x13 };

/* Entry point every app blob exports, placed at blob offset 0. */
typedef void (*app_entry_t)(const app_api_t *api);

#endif /* APPS_APP_API_H */
