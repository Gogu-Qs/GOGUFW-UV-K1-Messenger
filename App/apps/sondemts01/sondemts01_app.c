/* Meteosis Sonde MTS01 for UV-K1 / UV-K5 v3, GPL-3.0-or-later.
 * Screen and discriminator setup follow the Apache-2.0 Sonde M20 by
 * Armel F4HWN. Telemetry follows projecthorus/radiosonde_auto_rx.
 */
#include "../app_api.h"
#include "../geonav_handoff.h"
#include "sondemts01_assets.h"
#include "decmts01.c"

#define SAMPLE_CYCLES 5000u                 /* 48 MHz / 9600 Hz */
#define KEY_EVERY 701u                      /* about 73 ms, not a divisor of 2 s */
#define SCAN_LO 40015000u
#define SCAN_HI 40600000u
#define SCAN_STEP 500u                      /* 5 kHz in 10 Hz units */
#define SCAN_THRESHOLD (-116)
#define PROBE_MS 3400u                      /* one entire burst after any phase */
#define LOST_MS 6500u
#define CFG_MAGIC 0x31u
#define SPK_X 59u                           /* F4HWN shared sonde status slot */

enum { MANUAL, AUTO, EDIT };
static struct {
    const app_api_t *api;
    const gogu_api_t *gogu;
    const char *ui;
    mts01_info_t info;
    uint32_t freq, manual, cursor, entry;
    uint16_t frames;
    int16_t rssi;
    uint8_t key, mode, prior_mode, digits;
    bool running, scanning, speaker;
} g;

#define LABEL(name) (g.ui + (name))

#if defined(__arm__) || defined(__thumb__)
uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d) { return g.api->uidivmod(n, d); }
uint64_t __aeabi_uidiv(uint32_t n, uint32_t d) __attribute__((alias("__aeabi_uidivmod")));
uint64_t __aeabi_idivmod(int32_t n, int32_t d) { return g.api->idivmod(n, d); }
uint64_t __aeabi_idiv(int32_t n, int32_t d) __attribute__((alias("__aeabi_idivmod")));
#endif

static char *put(char *dst, const char *s)
{
    while (*s) *dst++ = *s++;
    return dst;
}

static char *pos(char *dst, int32_t degrees_e5, char plus, char minus)
{
    uint32_t value = (uint32_t)(degrees_e5 < 0 ? -degrees_e5 : degrees_e5) / 10u;
    dst = g.api->append_u32(dst, value / 10000u);
    *dst++ = '.';
    for (uint32_t divisor = 1000u; divisor; divisor /= 10u)
        *dst++ = (char)('0' + (value / divisor) % 10u);
    *dst++ = degrees_e5 < 0 ? minus : plus;
    return dst;
}

static char *fixed1(char *dst, int32_t value)
{
    if (value < 0) { *dst++ = '-'; value = -value; }
    dst = g.api->append_u32(dst, (uint32_t)value / 10u);
    *dst++ = '.';
    *dst++ = (char)('0' + (uint32_t)value % 10u);
    return dst;
}

static void frequency(char *dst, uint32_t khz, uint8_t digits)
{
    for (uint8_t i = 0; i < 6u; i++) {
        if (i == 3u) *dst++ = '.';
        uint32_t divisor = 1;
        for (uint8_t j = i + 1u; j < digits; j++) divisor *= 10u;
        *dst++ = i < digits ? (char)('0' + khz / divisor % 10u) : '-';
    }
    *dst = '\0';
}

static void row(char *buf, char *end, uint8_t line)
{
    *end = '\0';
    g.api->print_normal(buf, 0, 0, line);
}

static void tiny_right(const char *str, uint8_t y)
{
    uint8_t x = 128u;
    for (const char *p = str; *p; p++) x -= 4u;
    g.api->print_tiny(str, x, y, false, true);
}

static void draw(void)
{
    const app_api_t *a = g.api;
    const mts01_info_t *in = &g.info;
    char buf[32], *end;
    a->display_clear();
    a->status_clear();
    a->draw_battery();
    a->print_inverse(LABEL(T_TITLE), 2, 0, true, true, 2u + T_TITLE_CHARS * 4u);
    if (g.mode == EDIT || g.speaker)
        a->asset_read(g.mode == EDIT ? BMP_F : BMP_SPK, a->status_line + SPK_X, ICON_W);

    if (g.mode == EDIT) {
        a->print_bold(LABEL(T_EDIT), 0, 0, 0);
        frequency(buf, g.digits ? g.entry : g.freq / 100u, g.digits ? g.digits : 6u);
        a->print_bold(buf, 0, 0, 1);
    } else if (!g.frames || g.scanning) {
        a->print_bold(LABEL(g.scanning ? T_SCAN : T_WAIT), 0, 0, 0);
    } else {
        a->print_bold(in->id, 0, 0, 0);
        if (in->flags & MTS01_HAS_POS) {
            end = pos(buf, in->lat_e5, 'N', 'S');
            *end++ = ' ';
            row(buf, pos(end, in->lon_e5, 'E', 'W'), 1);
        } else a->print_normal(LABEL(T_NOPOS), 0, 0, 1);
        if (in->flags & MTS01_HAS_ALT) {
            end = g.api->append_i32(put(buf, LABEL(T_ALT)), in->alt_m);
            *end++ = 'm';
            row(buf, end, 2);
        }
        if (in->flags & MTS01_HAS_VEL) {
            end = g.api->append_u32(put(buf, LABEL(T_HS)), (in->speed_10 + 5u) / 10u);
            row(buf, g.api->append_u32(put(end, LABEL(T_HDG)), in->heading_10 / 10u), 3);
        }
        end = buf;
        if (in->flags & MTS01_HAS_TEMP) {
            end = fixed1(put(end, LABEL(T_TEMP)), in->temp_10);
            *end++ = 'C'; *end++ = ' ';
        }
        if (in->batt_mv) {
            end = fixed1(put(end, LABEL(T_BATT)), (in->batt_mv + 50u) / 100u);
            *end++ = 'V';
        }
        row(buf, end, 4);
    }

    for (uint8_t x = 0; x < 128u; x += 2u) a->fb[5][x] = 1u;
    frequency(buf, g.freq / 100u, 6u);
    a->print_tiny(buf, 0, 43, false, true);
    *put(a->append_i32(buf, g.rssi), LABEL(T_DBM)) = '\0';
    tiny_right(buf, 43);
    *a->append_u32(put(buf, LABEL(T_FRAME)), g.frames) = '\0';
    if (g.mode == EDIT)
        a->print_tiny(LABEL(T_KEYS), 0, 49, false, true);
    else {
        a->print_tiny(buf, 0, 49, false, true);
        tiny_right(LABEL(g.mode == AUTO ? T_AUTO : T_MAN), 49);
    }
    a->blit_status();
    a->blit_full();
}

static void start_rx(uint32_t freq)
{
    g.freq = freq;
    g.scanning = false;
    g.gogu->radio_tune(freq);
    g.api->bk_write(0x43, 0x7E2Cu);
    g.api->bk_write(0x2B, (uint16_t)((g.api->bk_read(0x2B) | 0x0700u) & ~0x0007u));
    g.api->bk_write(0x73, g.api->bk_read(0x73) | 0x0010u);
    g.api->bk_write(0x47, 0x6942u);
    g.api->audio_path(g.speaker);
    g.api->delay_ms(30);
}

static bool key(void)
{
    const uint8_t code = g.api->get_key();
    if (code == g.key) return false;
    g.key = code;

    if (g.mode == EDIT) {
        if (code <= APP_KEY_9 && g.digits < 6u) {
            g.entry = g.entry * 10u + code;
            g.digits++;
        } else if (code == APP_KEY_EXIT) {
            g.mode = g.prior_mode;
        } else if (code == APP_KEY_MENU && g.digits == 6u &&
                   g.entry >= SCAN_LO / 100u && g.entry <= SCAN_HI / 100u) {
            g.manual = g.entry * 100u;
            g.frames = 0;
            g.mode = MANUAL;
        } else return false;
        return true;
    }

    switch (code) {
    case APP_KEY_EXIT: g.running = false; break;
    case APP_KEY_F:
        g.digits = 0; g.entry = 0; g.prior_mode = g.mode; g.mode = EDIT;
        break;
    case APP_KEY_MENU:
        g.mode = g.mode == AUTO ? MANUAL : AUTO;
        g.frames = 0;
        g.cursor = g.manual >= SCAN_LO && g.manual <= SCAN_HI
                 ? SCAN_LO + (g.manual - SCAN_LO) / SCAN_STEP * SCAN_STEP : SCAN_LO;
        break;
    case APP_KEY_1:
        g.speaker = !g.speaker;
        if (!g.scanning) g.api->audio_path(g.speaker);
        break;
    case APP_KEY_7: {
        if (!g.frames || !(g.info.flags & MTS01_HAS_POS)) return false;
        geonav_handoff_t msg;
        for (unsigned i = 0; i < sizeof msg; i++) ((uint8_t *)&msg)[i] = 0;
        *put(msg.label, g.info.id) = '\0';
        msg.lat_cas = g.info.lat_e5 * 18 / 5;
        msg.lon_cas = g.info.lon_e5 * 18 / 5;
        msg.alt_m = g.info.alt_m;
        msg.flags = GEONAV_HAS_POS | ((g.info.flags & MTS01_HAS_ALT) ? GEONAV_HAS_ALT : 0u);
        if (g.api->handoff(GEONAV_APP_NAME, &msg, sizeof msg)) g.running = false;
        break;
    }
    default: return false;
    }
    return true;
}

static void receive(void)
{
    decmts01_t d;
    decmts01_init(&d);
    const app_api_t *a = g.api;
    uint32_t (*const clock)(void) = a->cycles_48mhz;
    uint16_t (*const adc)(void) = a->af_capture_sample;
    const uint8_t mode = g.mode;
    bool locked = false;
    uint16_t slot = KEY_EVERY;
    uint32_t last = a->ticks_ms(), next = clock(), refresh = last;

    a->af_capture_open();
    while (g.running && g.mode == mode) {
        while ((int32_t)(clock() - next) < 0) {}
        next += SAMPLE_CYCLES;
        const uint16_t sample = adc();
        if (decmts01_push(&d, sample)) {
            if (decmts01_parse(&d, &g.info)) {
                g.frames++;
                locked = true;
                last = refresh = a->ticks_ms();
                a->led(true);
                g.rssi = a->rssi_dbm();
                draw();
                a->backlight_on();
                a->led(false);
                next = clock() + SAMPLE_CYCLES;
            }
            decmts01_rearm(&d);
        }
        /* Polling keypad/SPI/LCD services can miss samples. Leave a
         * synchronized frame alone until its full payload and CRC arrive. */
        if (decmts01_busy(&d) || --slot) continue;
        slot = KEY_EVERY;

        const uint32_t now = a->ticks_ms();
        if (mode == AUTO && now - last >= (locked ? LOST_MS : PROBE_MS)) break;

        /* Bursts repeat about every two seconds. The previous frame ended
         * about one second before the next preamble. */
        if (locked && now - last >= 950u && now - last <= 1160u) continue;
        const bool changed = key();
        if (!g.running || g.mode != mode) break;
        if (changed || now - refresh >= 1303u) {
            refresh = now;
            g.rssi = a->rssi_dbm();
            a->battery_sample();
            draw();
            decmts01_rearm(&d);
            next = clock() + SAMPLE_CYCLES;
        } else {
            /* Bridge an isolated missed ADC slot with the previous sample. */
            while ((int32_t)(clock() - next) >= 0) {
                decmts01_push(&d, sample);
                next += SAMPLE_CYCLES;
            }
        }
    }
    a->af_capture_close();
}

static void scan(void)
{
    int16_t best = SCAN_THRESHOLD - 1;
    uint32_t peak = 0;
    g.scanning = true;
    g.api->audio_path(false);
    for (uint16_t step = 0; step <= (SCAN_HI - SCAN_LO) / SCAN_STEP; step++) {
        g.freq = g.cursor;
        g.cursor += SCAN_STEP;
        if (g.cursor > SCAN_HI) g.cursor = SCAN_LO;

        g.gogu->radio_tune(g.freq);
        g.api->delay_ms(15);
        g.rssi = g.api->rssi_dbm();
        if (g.rssi > best) { best = g.rssi; peak = g.freq; }
        const bool changed = key();
        if (!g.running || g.mode != AUTO) return;
        if (changed || !(step & 15u)) draw();
        if (peak && g.rssi < SCAN_THRESHOLD) break;
    }
    if (peak) {
        g.frames = 0;
        g.rssi = best;
        start_rx(peak);
        draw();
        receive();
    }
}

#if defined(__arm__) || defined(__thumb__)
__attribute__((section(".text.entry"), used))
#endif
void app_main(const app_api_t *api)
{
    char ui[UI_SIZE];
    g.api = api;
    g.gogu = APP_GoguApi(api);
    if (!g.gogu || !g.gogu->radio_tune ||
        api->asset_read(0, ui, sizeof ui) != sizeof ui) return;
    g.ui = ui;
    uint8_t cfg[2] = {0};
    api->cfg_load(cfg, sizeof cfg);
    g.speaker = cfg[0] == CFG_MAGIC && cfg[1] == 1u;
    g.key = APP_KEY_EXIT;                /* tolerate inherited key from GeoNav */
    g.freq = g.manual = api->rx_freq();
    g.running = true;
    api->backlight_on();
    while (g.running) {
        if (g.mode == EDIT) {
            key();
            if (g.mode == EDIT) { draw(); api->delay_ms(30); }
        } else if (g.mode == AUTO) {
            scan();
        } else {
            start_rx(g.manual);
            g.rssi = api->rssi_dbm();
            draw();
            receive();
        }
    }
    api->set_af(APP_AF_MUTE);
    api->audio_path(false);
    api->led(false);
    cfg[0] = CFG_MAGIC;
    cfg[1] = g.speaker;
    api->cfg_save(cfg, sizeof cfg);
}
