/* SPDX-License-Identifier: Apache-2.0 */
#include "../app_api.h"
#include "../aprs_profile.h"
#include <string.h>

#define APRSMSG_DIAGNOSTIC
#include "incoming.h"
#include "demod.h"

#define SAMPLE_CYCLES 5000u
#define HOUSE_SAMPLES 480u

typedef struct {
    const app_api_t *api;
    const gogu_api_t *gogu;
    uint32_t fcs, messages, mine, late, last_frame;
    uint32_t profile_freq, hw_freq;
    uint16_t fingerprint, af_peak;
    int16_t rssi_peak;
    char own[RECIPIENT_MAX + 1u], target[RECIPIENT_MAX + 1u];
    uint8_t last_type, power;
    bool speaker, tuned, use_vfo;
} diagnostic_t;

#ifndef APRSMSG_HOST_TEST
__attribute__((used, externally_visible))
void *memset(void *dst, int value, size_t count)
{
    uint8_t *bytes = dst;
    while (count) bytes[--count] = (uint8_t)value;
    return dst;
}

__attribute__((used, externally_visible))
void *memcpy(void *dst, const void *src, size_t count)
{
    uint8_t *to = dst;
    const uint8_t *from = src;
    while (count) { --count; to[count] = from[count]; }
    return dst;
}
#endif

static bool load_profile(diagnostic_t *d)
{
    uint32_t words[(APRS_PROFILE_LEN + 3u) / 4u];
    const uint8_t *profile = (const uint8_t *)words;
    d->api->cfg_load((uint8_t *)words, APRS_PROFILE_LEN);
    const uint8_t *f = profile + APRS_PROFILE_FREQ_KHZ;
    const uint32_t freq = f[0] | ((uint32_t)f[1] << 8) |
                         ((uint32_t)f[2] << 16) | ((uint32_t)f[3] << 24);
    const uint8_t power = profile[APRS_PROFILE_POWER];
    uint8_t n = profile[APRS_PROFILE_CALL_LEN];
    if (words[0] != APRS_PROFILE_MAGIC || freq < APRS_FREQ_KHZ_MIN || freq > APRS_FREQ_KHZ_MAX ||
        power >= APP_APRS_POWER_COUNT || n > APRS_CALL_MAX) return false;
    if (n) memcpy(d->own, profile + APRS_PROFILE_CALL, n);
    else {
        d->api->boot_callsign(d->own, sizeof(d->own));
        while (n <= APRS_CALL_MAX && d->own[n]) ++n;
    }
    if (!n || n > APRS_CALL_MAX) return false;
    for (uint8_t i = 0; i < n; ++i)
        if (!callsign_char(d->own[i])) return false;
    add_ssid(d->own + n, profile[APRS_PROFILE_ROUTE] & 15u);
    d->profile_freq = freq * 100u;
    d->power = power;
    return true;
}

static void tune(diagnostic_t *d)
{
    if (d->use_vfo) d->gogu->fm_radio_service(0, 0, true);
    else d->gogu->radio_tune_power(d->profile_freq, d->power);
    const uint32_t low = d->api->bk_read(0x38u);
    const uint32_t high = d->api->bk_read(0x39u);
    d->hw_freq = (high << 16) | low;
    const uint32_t requested = d->use_vfo ? d->api->rx_freq() : d->profile_freq;
    d->tuned = d->hw_freq == requested;
}

static void receive_open(diagnostic_t *d)
{
    d->api->audio_path(d->speaker);
    d->api->af_capture_open();
    d->api->set_af(APP_AF_FM);
}

static void observe(diagnostic_t *d, const uint8_t *frame, uint16_t length)
{
    const uint16_t fingerprint = frame[length - 2u] | ((uint16_t)frame[length - 1u] << 8);
    const uint32_t now = d->api->ticks_ms();
    /* The three slicers can report the same packet within the same sample window. */
    if (d->fcs && d->fingerprint == fingerprint && now - d->last_frame < 25u) return;
    d->fingerprint = fingerprint;
    d->last_frame = now;
    ++d->fcs;
    incoming_t packet = {0};
    const uint8_t type = incoming_message(frame, length, 0, &packet);
    if (!type) return;
    ++d->messages;
    d->last_type = type;
    memcpy(d->target, packet.to, sizeof(d->target));
    if (same_text(d->target, d->own)) ++d->mine;
}

static char *label(char *out, const char *value)
{
    while (*value) *out++ = *value++;
    *out = '\0';
    return out;
}

static void draw(diagnostic_t *d)
{
    const app_api_t *a = d->api;
    char text[33];
    a->display_clear();
    d->gogu->draw_header(d->tuned ? "APRS DIAG" : "TUNE ERR", d->own);
    uint64_t divided = a->uidivmod(d->hw_freq, 100000u);
    char *end = a->append_u32(label(text, d->use_vfo ? "VFO " : "EDIT "), (uint32_t)divided);
    *end++ = '.';
    uint32_t fraction = divided >> 32;
    end += 5u;
    *end = '\0';
    for (uint8_t i = 1; i <= 5u; ++i) {
        divided = a->uidivmod(fraction, 10u);
        end[-i] = (char)('0' + (divided >> 32));
        fraction = (uint32_t)divided;
    }
    a->print_tiny(text, 1u, 10u, false, true);
    end = a->append_i32(label(text, "RF PEAK "), d->rssi_peak);
    end = a->append_u32(label(end, "  AF PP "), d->af_peak);
    *end = '\0';
    a->print_tiny(text, 1u, 17u, false, true);
    end = a->append_u32(label(text, "FCS "), d->fcs);
    end = a->append_u32(label(end, "  LATE "), d->late);
    *end = '\0';
    a->print_tiny(text, 1u, 24u, false, true);
    end = a->append_u32(label(text, "MSG "), d->messages);
    end = a->append_u32(label(end, "  ME "), d->mine);
    *end = '\0';
    a->print_tiny(text, 1u, 31u, false, true);
    end = label(text, "TO ");
    end = label(end, d->messages ? d->target : "--");
    if (d->messages) label(end, d->last_type == MESSAGE_ACK ? " ACK" :
                              d->last_type == MESSAGE_REJ ? " REJ" : " TEXT");
    a->print_tiny(text, 1u, 38u, false, true);
    d->gogu->draw_footer("1 RESET", d->speaker ? "2 SPK ON" : "2 SPK OFF", "3 SOURCE");
    a->blit_full();
}

static void reset_measurements(diagnostic_t *d)
{
    d->fcs = d->messages = d->mine = d->late = d->af_peak = 0;
    d->rssi_peak = -200;
}

static void reset_decoder(const app_api_t *a, dem_t *dem, sl_t sl[3])
{
    memset(sl, 0, 3u * sizeof(*sl));
    a->asset_read(28u, dem, sizeof(*dem));
    sl[0].wa = 2; sl[0].wb = 3;
    sl[1].wa = 1; sl[1].wb = 1;
    sl[2].wa = 3; sl[2].wb = 2;
}

static void listen(diagnostic_t *d)
{
    const app_api_t *a = d->api;
    dem_t dem;
    sl_t sl[3];
    reset_decoder(a, &dem, sl);
    uint32_t (*const clock)(void) = a->cycles_48mhz;
    uint16_t (*const sample)(void) = a->af_capture_sample;
    uint32_t next = clock();
    uint16_t count = 0, minimum = 4095u, maximum = 0;
    uint8_t refresh = 0, held = APP_KEY_INVALID;
    for (;;) {
        uint32_t now;
        do { now = clock(); } while ((int32_t)(now - next) < 0);
        if (now - next >= SAMPLE_CYCLES) ++d->late;
        next += SAMPLE_CYCLES;
        const uint16_t adc = sample();
        if (adc < minimum) minimum = adc;
        if (adc > maximum) maximum = adc;
        int32_t mark, space;
        front(&dem, adc, &mark, &space);
        for (uint8_t i = 0; i < 3u; ++i) {
            slice(&sl[i], mark, space);
            if (sl[i].ready_len) {
                observe(d, sl[i].buf, sl[i].ready_len);
                sl[i].ready_len = 0;
            }
        }
        if (++count < HOUSE_SAMPLES) continue;
        count = 0;
        if (maximum - minimum > d->af_peak) d->af_peak = maximum - minimum;
        minimum = 4095u;
        maximum = 0;
        if (sl[0].inframe | sl[1].inframe | sl[2].inframe) continue;
        const int16_t rssi = a->rssi_dbm();
        if (rssi > d->rssi_peak) d->rssi_peak = rssi;
        const uint8_t key = a->get_key();
        if (key == APP_KEY_EXIT) return;
        if (held != key) {
            if (key == APP_KEY_1) {
                reset_measurements(d);
                refresh = 19u;
            } else if (key == APP_KEY_2) {
                d->speaker = !d->speaker;
                a->audio_path(d->speaker);
                refresh = 19u;
            } else if (key == APP_KEY_3) {
                d->use_vfo = !d->use_vfo;
                a->af_capture_close();
                tune(d);
                receive_open(d);
                reset_measurements(d);
                reset_decoder(a, &dem, sl);
                refresh = 19u;
            }
            held = key;
        }
        if (++refresh == 20u) {
            refresh = 0;
            draw(d);
        }
        a->backlight_update();
        next = clock();
    }
}

#ifndef APRSMSG_HOST_TEST
__attribute__((section(".text.entry"), used))
#endif
void app_main(const app_api_t *api)
{
    const gogu_api_t *gogu = APP_GoguApi(api);
    if (!gogu || gogu->level < 6u) return;
    diagnostic_t d = { .api = api, .gogu = gogu };
    reset_measurements(&d);
    api->backlight_on();
    if (!load_profile(&d)) {
        api->display_clear();
        gogu->draw_header("NO APRS PROFILE", 0);
        api->blit_full();
        while (api->get_key() != APP_KEY_EXIT) api->delay_ms(20u);
        return;
    }
    tune(&d);
    receive_open(&d);
    draw(&d);
    listen(&d);
    api->af_capture_close();
    api->audio_path(false);
}
