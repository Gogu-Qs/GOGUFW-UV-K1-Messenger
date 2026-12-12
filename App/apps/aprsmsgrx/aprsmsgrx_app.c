/* SPDX-License-Identifier: Apache-2.0 */
#include "../aprsmsg/aprsmsg_radio.h"
#include "../aprsmsg/aprsmsg_ui.h"
#include "../aprs_profile.h"
#include "incoming.h"
#include "demod.h"

enum { IDLE, WAIT_ACK, TIMEOUT };

#define INBOX_COUNT MSG_LIST_ROWS
#define VFO_INTERVAL_MS 4000u

typedef struct {
    const app_api_t *api;
    const gogu_api_t *gogu;
    uint32_t frequency, wait_start, ack_start;
    uint8_t route, power, delivery, count, selected, last_key;
    bool running, dirty, reading, notify, vfo_off;
    message_receipt_t expected, reply;
    char source[12], ours[RECIPIENT_MAX + 1u];
    incoming_t inbox[INBOX_COUNT];
} receiver_t;

__attribute__((noinline))
static bool load_profile(receiver_t *r)
{
    uint32_t words[(APRS_PROFILE_LEN + 3u) / 4u];
    uint8_t *p = (uint8_t *)words;
    r->api->cfg_load(p, APRS_PROFILE_LEN);
    if (words[0] != APRS_PROFILE_MAGIC) return false;
    const uint32_t khz = (words[APRS_PROFILE_FREQ_KHZ / 4u] >> 8) |
                         ((uint32_t)p[APRS_PROFILE_FREQ_KHZ + 3u] << 24);
    r->route = p[APRS_PROFILE_ROUTE];
    r->power = p[APRS_PROFILE_POWER];
    uint8_t n = p[APRS_PROFILE_CALL_LEN];
    if ((r->route >> 4) > 3u || r->power >= APP_APRS_POWER_COUNT ||
        n > APRS_CALL_MAX || khz < APRS_FREQ_KHZ_MIN || khz > APRS_FREQ_KHZ_MAX) return false;
    if (n) memcpy(r->source, p + APRS_PROFILE_CALL, n);
    else r->api->boot_callsign(r->source, sizeof(r->source));
    for (n = 0; r->source[n]; ++n) {
        if (n >= APRS_CALL_MAX || !callsign_char(r->source[n])) return false;
        r->ours[n] = r->source[n];
    }
    if (!n) return false;
    add_ssid(r->ours + n, r->route & 15u);
    r->frequency = khz * 100u;
    return true;
}

static void receive_open(receiver_t *r)
{
    r->api->audio_path(false);
    r->api->af_capture_open();
    r->api->set_af(APP_AF_FM);
}

static void accept_frame(receiver_t *r, const uint8_t *frame, uint16_t length)
{
    incoming_t incoming = {0};
    const uint8_t type = incoming_message(frame, length, r->ours, &incoming);
    if (!type) return;
    if (type == MESSAGE_TEXT) {
        if (incoming.id[0] && !r->reply.id[0] && !same_text(incoming.from, r->ours)) {
            memcpy(&r->reply, &incoming, sizeof(r->reply));
            r->ack_start = r->api->ticks_ms();
        }
    } else {
        if (same_text(incoming.from, r->expected.peer) &&
            same_text(incoming.id, r->expected.id))
            r->delivery = IDLE;
        memcpy(incoming.text, type == MESSAGE_ACK ? "ACK " : "REJ ", 4u);
        memcpy(incoming.text + 4u, incoming.id, sizeof(incoming.id));
    }
    for (uint8_t i = 0; i < r->count; ++i) {
        const incoming_t *entry = &r->inbox[i];
        if (same_text(entry->from, incoming.from) && same_text(entry->id, incoming.id) &&
            same_text(entry->text, incoming.text)) return;
    }
    if (r->count < INBOX_COUNT) ++r->count;
    for (uint8_t i = r->count - 1u; i; --i)
        memcpy(&r->inbox[i], &r->inbox[i - 1u], sizeof(incoming));
    memcpy(r->inbox, &incoming, sizeof(incoming));
    if (r->reading && r->selected + 1u < r->count) ++r->selected;
    if (type == MESSAGE_TEXT) r->notify = true;
    r->dirty = true;
}

static void draw_rx(receiver_t *r)
{
    const app_api_t *a = r->api;
    const gogu_api_t *g = r->gogu;
    void (*print)(const char *, uint8_t, uint8_t, bool) = g->print_small_y;
    const incoming_t *entry = &r->inbox[r->selected];
    a->display_clear();
    g->draw_header(r->reading ? "READ" : "INBOX", r->reading ? entry->from : r->ours);
    g->draw_dotted(9u);
    if (r->reading) {
        const char *text = entry->text;
        for (uint8_t i = 0; i < INBOX_COUNT && *text; ++i) {
            char row[19];
            uint8_t n = 0;
            while (n < 18u && *text) row[n++] = *text++;
            row[n] = 0;
            print(row, 1u, MSG_LIST_Y(i), false);
        }
    } else {
        if (!r->count) print("NO MESSAGE", 29u, 24u, false);
        const incoming_t *item = r->inbox;
        for (uint8_t i = 0; i < r->count; ++i, ++item) {
            const uint8_t y = MSG_LIST_Y(i);
            print(item->from, 1u, y, false);
            print(item->text, 72u, y, false);
            if (i == r->selected) print("", 1u, y, true);
        }
    }
    g->draw_footer(r->vfo_off ? "VFO OFF" : "VFO ON", !r->frequency ? "NO PROFILE" :
                   r->delivery == WAIT_ACK ? "WAIT ACK" : r->delivery == TIMEOUT ? "NO ACK" : "S1 TX",
                   "EXIT");
    a->blit_status();
    a->blit_full();
    r->dirty = false;
}

static void keys(receiver_t *r)
{
    const uint8_t key = r->api->get_key();
    if (key == r->last_key) return;
    r->last_key = key;
    if (key == APP_KEY_EXIT) {
        if (r->reading) r->reading = false;
        else r->running = false;
    } else if (key == APP_KEY_1) r->vfo_off = !r->vfo_off;
    else if (key == APP_KEY_SIDE1) {
        if (r->api->handoff(MESSAGE_TX_NAME, 0, 0)) r->running = false;
    } else if (key == APP_KEY_MENU) r->reading = r->count != 0u;
    else if (r->count && (key == APP_KEY_UP || key == APP_KEY_4))
        r->selected = r->selected ? r->selected - 1u : r->count - 1u;
    else if (r->count && (key == APP_KEY_DOWN || key == APP_KEY_6))
        r->selected = r->selected + 1u == r->count ? 0u : r->selected + 1u;
    else if (key != APP_KEY_WAKE) return;
    r->dirty = true;
}

__attribute__((noinline))
static bool answer(receiver_t *r, uint32_t now)
{
    if (!r->reply.id[0]) return false;
    const uint32_t age = now - r->ack_start;
    if (age < 800u) return false;
    if (r->api->bk_read(0x0cu) & 2u) {
        if (age > 8000u) r->reply.id[0] = 0;
        return false;
    }
    r->api->battery_sample();
    if (r->api->tx_state()) { r->reply.id[0] = 0; return false; }
    uint8_t frame[FRAME_MAX];
    char ack[3u + MSG_ID_MAX];
    memcpy(ack, "ack", 3u);
    uint8_t n = 0;
    while (r->reply.id[n]) { ack[3u + n] = r->reply.id[n]; ++n; }
    r->reply.id[0] = 0;
    const uint8_t length = addressed_frame(frame, r->source, r->route, r->reply.peer, ack, 3u + n, 0);
    r->api->af_capture_close();
    transmit(r->api, frame, length);
    receive_open(r);
    return true;
}

static void reset_decoder(dem_t *dem, sl_t *sl, const app_api_t *a)
{
    memset(sl, 0, 3u * sizeof(*sl));
    a->asset_read(28u, dem, sizeof(*dem));
    sl[0].wa = 2; sl[0].wb = 3;
    sl[1].wa = 1; sl[1].wb = 1;
    sl[2].wa = 3; sl[2].wb = 2;
}

static void listen(receiver_t *r)
{
    const app_api_t *a = r->api;
    dem_t dem;
    sl_t sl[3];
    reset_decoder(&dem, sl, a);
    uint32_t (*const clock)(void) = a->cycles_48mhz;
    uint16_t (*const sample)(void) = a->af_capture_sample;
    uint32_t next = clock();
    uint32_t probe_at = a->ticks_ms() + VFO_INTERVAL_MS;
    uint16_t count = 0;
    while (r->running) {
        while ((int32_t)(clock() - next) < 0) {}
        next += 5000u;
        int32_t mark, space;
        front(&dem, sample(), &mark, &space);
        for (uint8_t i = 0; i < 3u; ++i) {
            slice(&sl[i], mark, space);
            if (sl[i].ready_len) {
                accept_frame(r, sl[i].buf, sl[i].ready_len);
                sl[i].ready_len = 0;
            }
        }
        if (++count < 480u) continue;
        count = 0;
        /* Key scanning and LCD updates stall sampling. Defer them and voice
         * probes until the slicers are out of the packet. */
        if ((sl[0].inframe | sl[1].inframe | sl[2].inframe) != 0u) continue;
        const uint32_t now = a->ticks_ms();
        if (r->delivery == WAIT_ACK && now - r->wait_start >= 60000u) {
            r->delivery = TIMEOUT;
            r->dirty = true;
        }
        keys(r);
        if (!r->running) break;
        if (answer(r, now)) reset_decoder(&dem, sl, a);
        const bool notify = r->notify;
        if (notify || (!r->vfo_off && (int32_t)(now - probe_at) >= 0 && !r->reply.id[0] &&
                      (now - probe_at >= 1500u || !(a->bk_read(0x0cu) & 2u)))) {
            r->api->af_capture_close();
            if (notify) {
                r->notify = false;
                a->backlight_on();
                a->play_tone(1200u, 65u);
            } else {
                r->gogu->fm_radio_service(0, 0, true);
                uint8_t probe = 2u;
                do {
                    a->delay_ms(50u);
                    if (a->get_key() == APP_KEY_EXIT) return;
                    if (r->gogu->fm_radio_service(0, 0, false)) probe = 2u;
                } while (--probe);
                probe_at = a->ticks_ms() + VFO_INTERVAL_MS;
            }
            r->gogu->radio_tune_power(r->frequency, r->power);
            receive_open(r);
            reset_decoder(&dem, sl, a);
            r->dirty = true;
        }
        if (r->dirty) draw_rx(r);
        a->backlight_update();
        next = clock();
    }
    r->api->af_capture_close();
}

#ifndef APRSMSG_HOST_TEST
__attribute__((section(".text.entry"), used))
#endif
void app_main(const app_api_t *api)
{
    const gogu_api_t *gogu = APP_GoguApi(api);
    if (!gogu || gogu->level < 6u) return;
    receiver_t r = { .api = api, .gogu = gogu, .running = true, .last_key = APP_KEY_INVALID };
    if (api->handoff_read(&r.expected, sizeof(r.expected), 0) == sizeof(r.expected) &&
        r.expected.peer[0] && r.expected.id[0]) {
        r.expected.peer[RECIPIENT_MAX] = 0;
        r.expected.id[MSG_ID_MAX] = 0;
        r.delivery = WAIT_ACK;
        r.wait_start = api->ticks_ms();
    }
    api->backlight_on();
    if (load_profile(&r)) {
        /* On the same frequency, a voice probe could mistake APRS for voice. */
        r.vfo_off = api->rx_freq() == r.frequency;
        gogu->radio_tune_power(r.frequency, r.power);
        receive_open(&r);
        draw_rx(&r);
        listen(&r);
    } else {
        draw_rx(&r);
        while (api->get_key() != APP_KEY_EXIT) { api->delay_ms(20u); api->backlight_update(); }
    }
}
