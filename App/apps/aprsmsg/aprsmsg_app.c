/* Bell 202 timing and TX sequencing adapted from the APRS TX overlay.
 * Original code copyright 2026 Armel F4HWN (https://github.com/armel).
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "../app_overlay.h"
#include "../aprs_profile.h"
#include "aprsmsg_frame.h"
#include "aprsmsg_radio.h"
#include "aprsmsg_ui.h"

static bool equal_bytes(const void *a, const void *b, uint8_t length);
#include "recent.h"

enum { TO, COMPOSE, CONFIRM, RESULT, RECIPIENTS };
enum { LOCK_QUERY = 0, LOCK_TOGGLE = 3, LOCKED = 1 };

typedef struct {
    const app_api_t *api;
    const gogu_api_t *gogu;
    uint16_t editor;
    uint8_t screen, selected, recent_count;
    bool running, from_rx;
    const char *notice;
    char to[RECIPIENT_MAX + 1u];
    char text[MESSAGE_MAX + 1u];
    recent_t recent;
    uint8_t profile[APRS_PROFILE_LEN];
} message_ui_t;


static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool equal_bytes(const void *a, const void *b, uint8_t length)
{
    const uint8_t *left = a, *right = b;
    while (length--)
        if (*left++ != *right++) return false;
    return true;
}

/* The TX overlay uses its local config for recipient history. */
static void load_profile(message_ui_t *ui)
{
    app_header_t header;
    for (uint8_t slot = 0; slot < APP_SLOT_COUNT; ++slot) {
        const uint32_t base = APP_SLOT_BASE(slot);
        ui->api->sys_storage_read(base, &header, sizeof(header));
        if (header.magic != APP_MAGIC || header.hdr_version != APP_HDR_VERSION ||
            header.abi_major != APP_ABI_MAJOR || !(header.flags & APP_FLAG_COMMITTED) ||
            header.asset_size < APRS_PROFILE_LEN || header.asset_size > APP_ASSET_MAX ||
            !equal_bytes(header.name, APRS_TX_APP_NAME, sizeof(APRS_TX_APP_NAME)))
            continue;
        ui->api->sys_storage_read(base + APP_ASSET_OFFSET, ui->profile, sizeof(ui->profile));
        if (read32(ui->profile) == APRS_PROFILE_MAGIC) return;
    }
}

static uint32_t profile_frequency(const message_ui_t *ui)
{
    const uint32_t freq = read32(ui->profile + APRS_PROFILE_FREQ_KHZ);
    return read32(ui->profile) == APRS_PROFILE_MAGIC &&
           freq >= APRS_FREQ_KHZ_MIN && freq <= APRS_FREQ_KHZ_MAX ? freq : 0u;
}

static void frequency_label(const app_api_t *api, uint32_t khz, char out[8])
{
    out[7] = '\0';
    for (uint8_t i = 7u; i > 0u;) {
        --i;
        if (i == 3u) out[i] = '.';
        else {
            const uint64_t divided = api->uidivmod(khz, 10u);
            out[i] = (char)('0' + (uint8_t)(divided >> 32));
            khz = (uint32_t)divided;
        }
    }
}

static void draw(const message_ui_t *ui)
{
    const gogu_api_t *g = ui->gogu;
    const app_api_t *a = ui->api;
    if (ui->screen <= COMPOSE) {
        const uint8_t mode = (uint8_t)(ui->editor >> 8);
        const bool compose = ui->screen == COMPOSE;
        uint8_t cursor = (uint8_t)ui->editor;
        const bool scroll = compose && cursor >= 51u;
        if (scroll) cursor -= 17u;
        g->set_text_editor_cursor(cursor);
        g->draw_text_editor(compose ? "COMPOSE" : "NEW CALL",
                            compose ? ui->text + (scroll ? 17u : 0u) : ui->to,
                            compose ? MESSAGE_MAX - (scroll ? 17u : 0u) : RECIPIENT_MAX,
                            compose ? "SEND" : "NEXT", mode == 2u ? "123" : mode == 1u ? "abc" : "ABC",
                            compose, ui->notice ? ui->notice : compose ? ui->to : "S1 RX / S2 -");
        a->blit_status();
        a->blit_full();
        return;
    }
    a->display_clear();
    a->draw_battery();
    if (ui->screen == RECIPIENTS) {
        message_list_header(g, "RECIPIENTS", ui->selected + 1u, ui->recent_count + 1u);
        char call[RECIPIENT_MAX + 1u];
        for (uint8_t i = 0; i < RECENT_COUNT; ++i) {
            const bool saved = i < ui->recent_count && recent_call(a, ui->recent.entry[i], call);
            g->print_small_y(saved ? call : "---", 1u, MSG_LIST_Y(i), saved && i == ui->selected);
        }
        g->print_small_y("NEW CALL", 1u, MSG_LIST_Y(RECENT_COUNT),
                         ui->selected == ui->recent_count);
        g->draw_footer("SELECT", ui->notice ? ui->notice : "S1 INBOX", "EXIT");
    } else {
        char frequency[8];
        const uint32_t khz = profile_frequency(ui);
        if (khz) frequency_label(a, khz, frequency);
        g->draw_header("SEND", ui->to);
        g->draw_dotted(9u);
        a->print_string(ui->notice ? ui->notice : "SEND MESSAGE?", 0, 127, 3u, 8u);
        g->draw_footer(ui->screen == CONFIRM ? "SEND" : "EDIT",
                       khz ? frequency : 0, "BACK");
    }
    a->blit_status();
    a->blit_full();
}

static const char *send_message(message_ui_t *ui)
{
    const uint8_t *profile = ui->profile;
    uint8_t frame[FRAME_MAX];
    char source[12] = {0};
    const app_api_t *api = ui->api;
    const uint32_t freq = profile_frequency(ui);
    const uint8_t power = profile[APRS_PROFILE_POWER];
    const uint8_t call_len = profile[APRS_PROFILE_CALL_LEN];
    const uint8_t route = profile[APRS_PROFILE_ROUTE];
    if (!freq || (route >> 4) > 3u ||
        power >= APP_APRS_POWER_COUNT || call_len > APRS_CALL_MAX)
        return "NEED APRS TX";
    if (call_len) {
        for (uint8_t i = 0; i < call_len; ++i) {
            source[i] = (char)profile[APRS_PROFILE_CALL + i];
            if (!callsign_char(source[i])) return "CHECK TX CALL";
        }
    } else api->boot_callsign(source, sizeof(source));
    if (!source[0]) return "CHECK TX CALL";
    message_receipt_t receipt = {0};
    if (!recipient_address(ui->to, receipt.peer)) return "CHECK CALL / TEXT";
    uint32_t random = api->rand32();
    for (uint8_t i = 0; i < MSG_ID_MAX; ++i, random >>= 4)
        receipt.id[i] = "0123456789ABCDEF"[random & 15u];
    const uint8_t length = message_frame(frame, source, route, receipt.peer, ui->text, receipt.id);
    if (!length) return "CHECK CALL / TEXT";

    ui->gogu->radio_tune_power(freq * 100u, power);
    api->battery_sample();
    if (api->tx_state()) return "TX BLOCKED";
    ui->notice = "TRANSMITTING";
    draw(ui);
    transmit(api, frame, length);
    recent_record(&ui->recent, receipt.peer);
    api->cfg_save((const uint8_t *)&ui->recent, sizeof(ui->recent));
    char saved[RECIPIENT_MAX + 1u];
    if (ui->recent_count < RECENT_COUNT &&
        recent_call(api, ui->recent.entry[ui->recent_count], saved))
        ++ui->recent_count;
    ui->selected = 0;
    if (api->handoff(MESSAGE_RX_NAME, &receipt, sizeof(receipt))) {
        ui->running = false;
        return "WAIT ACK";
    }
    return "SENT / ADD MSG RX";
}

static void edit(message_ui_t *ui, uint8_t key, uint8_t action)
{
    const bool compose = ui->screen == COMPOSE;
    ui->editor = ui->gogu->text_editor(compose ? ui->text : ui->to,
                                      compose ? MESSAGE_MAX : RECIPIENT_MAX,
                                      key, action);
}

static void open_editor(message_ui_t *ui, uint8_t screen)
{
    ui->screen = screen;
    ui->notice = 0;
    edit(ui, APP_KEY_INVALID, APP_TEXT_START);
}

static void handle_key(message_ui_t *ui, uint8_t key, bool long_press)
{
    if (key == APP_KEY_F && long_press) {
        ui->gogu->key_state(LOCK_TOGGLE);
        return;
    }
    if (key == APP_KEY_EXIT && !long_press) {
        if (ui->screen == RECIPIENTS) {
            if (ui->from_rx) ui->api->handoff(MESSAGE_RX_NAME, 0, 0);
            ui->running = false;
        } else if (ui->screen <= COMPOSE) {
            ui->screen = RECIPIENTS;
            ui->notice = 0;
        } else open_editor(ui, COMPOSE);
        return;
    }
    if (ui->gogu->key_state(LOCK_QUERY) & LOCKED) return;
    if (long_press) {
        if (ui->screen <= COMPOSE && key <= APP_KEY_9)
            edit(ui, key, APP_TEXT_LONG);
        return;
    }
    if (ui->screen == RECIPIENTS) {
        ui->notice = 0;
        if (key == APP_KEY_UP || key == APP_KEY_4)
            ui->selected = ui->selected ? ui->selected - 1u : ui->recent_count;
        else if (key == APP_KEY_DOWN || key == APP_KEY_6)
            ui->selected = ui->selected == ui->recent_count ? 0u : ui->selected + 1u;
        else if (key == APP_KEY_MENU) {
            if (ui->selected < ui->recent_count &&
                recent_call(ui->api, ui->recent.entry[ui->selected], ui->to))
                open_editor(ui, COMPOSE);
            else {
                ui->to[0] = 0;
                open_editor(ui, TO);
            }
        } else if (key == APP_KEY_SIDE1) {
            if (ui->api->handoff(MESSAGE_RX_NAME, 0, 0)) ui->running = false;
            else ui->notice = "ADD MSG RX";
        }
        return;
    }
    if (ui->screen <= COMPOSE) ui->notice = 0;
    if (key == APP_KEY_MENU) {
        if (ui->screen == TO) {
            char normalized[RECIPIENT_MAX + 1u];
            if (!recipient_address(ui->to, normalized)) { ui->notice = "CHECK CALL/SSID"; return; }
            uint8_t i = 0;
            do { ui->to[i] = normalized[i]; } while (normalized[i++]);
            open_editor(ui, COMPOSE);
        } else if (ui->screen == COMPOSE) {
            const char *text = ui->text;
            while (*text == ' ') ++text;
            if (*text) ui->screen = CONFIRM;
            else ui->notice = "EMPTY MESSAGE";
        } else if (ui->screen == CONFIRM) {
            ui->screen = RESULT;
            ui->notice = send_message(ui);
        } else open_editor(ui, COMPOSE);
    } else if (ui->screen == TO && key == APP_KEY_SIDE1) {
        if (ui->api->handoff(MESSAGE_RX_NAME, 0, 0)) ui->running = false;
        else ui->notice = "ADD MSG RX";
    } else if (ui->screen == TO && key == APP_KEY_SIDE2) {
        uint8_t i = 0;
        while (ui->to[i] && ui->to[i] != '-') ++i;
        if (i && i <= APRS_CALL_MAX && ui->to[i] == '\0') {
            ui->to[i] = '-';
            ui->to[i + 1u] = '\0';
            edit(ui, APP_KEY_INVALID, APP_TEXT_START);
        }
    } else if (ui->screen <= COMPOSE &&
               (key <= APP_KEY_9 || key == APP_KEY_UP || key == APP_KEY_DOWN ||
                key == APP_KEY_STAR || key == APP_KEY_F)) {
        edit(ui, key, APP_TEXT_SHORT);
    }
}

#ifndef APRSMSG_HOST_TEST
__attribute__((section(".text.entry"), used))
#endif
void app_main(const app_api_t *api)
{
    const gogu_api_t *gogu = APP_GoguApi(api);
    if (!gogu || gogu->level < 4u || !gogu->text_editor || !gogu->set_text_editor_cursor ||
        !gogu->draw_text_editor || !gogu->key_state || !gogu->radio_tune_power) return;
    message_ui_t ui = { .api = api, .gogu = gogu, .running = true };
    ui.from_rx = api->handoff_read(0, 0, 0) == 0;
    uint8_t held = APP_KEY_INVALID;
    uint8_t duration = 0;
    bool ready = false;
    bool long_press = false;
    uint8_t tick = 0;
    load_profile(&ui);
    api->cfg_load((uint8_t *)&ui.recent, sizeof(ui.recent));
    if (ui.recent.version != RECENT_VERSION)
        ui.recent = (recent_t){.version = RECENT_VERSION};
    while (ui.recent_count < RECENT_COUNT &&
           recent_call(api, ui.recent.entry[ui.recent_count], ui.to))
        ++ui.recent_count;
    ui.to[0] = 0;
    ui.screen = RECIPIENTS;
    api->backlight_on();
    draw(&ui);
    while (ui.running) {
        const uint8_t key = api->get_key();
        if (key == APP_KEY_WAKE || key == APP_KEY_SAVER) {
            ready = false;
            held = APP_KEY_INVALID;
            if (key == APP_KEY_WAKE) draw(&ui);
        } else if (!ready) {
            ready = key == APP_KEY_INVALID;
        } else if (key != held) {
            if (key == APP_KEY_INVALID && held != APP_KEY_INVALID && !long_press) {
                handle_key(&ui, held, false);
                if (ui.running) draw(&ui);
            }
            held = key;
            duration = 0;
            long_press = false;
            if (key != APP_KEY_INVALID) api->backlight_on();
        } else if (key != APP_KEY_INVALID && !long_press && ++duration >= 50u &&
                   (key <= APP_KEY_9 || key == APP_KEY_F)) {
            long_press = true;
            handle_key(&ui, key, true);
            draw(&ui);
        }
        if (++tick == 5u) {
            tick = 0;
            if (ui.screen <= COMPOSE) {
                const uint16_t before = ui.editor;
                edit(&ui, APP_KEY_INVALID, APP_TEXT_TICK_50MS);
                if (ui.editor != before && ready && ui.running) draw(&ui);
            }
        }
        api->delay_ms(10u);
        api->backlight_update();
    }
}
