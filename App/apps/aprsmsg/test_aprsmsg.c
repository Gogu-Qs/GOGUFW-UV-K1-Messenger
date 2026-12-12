#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static unsigned clock_reads;
#define APRSMSG_HOST_TEST 1
#include "aprsmsg_app.c"
#define app_main rx_app_main
#define load_profile rx_load_profile
#include "../aprsmsgrx/aprsmsgrx_app.c"
#undef load_profile
#undef app_main

static char bits[2048];
static unsigned keyed, unkeyed, muted;
static uint32_t tuned;
static uint8_t power, tx_denial;
static message_receipt_t handed;
static recent_t saved_recent;
static uint8_t radio_profile[APRS_PROFILE_LEN];
static uint8_t last_key = APP_KEY_INVALID;
static bool opened_tx;

static uint32_t host_systick(void)
{
    return clock_reads++ * BIT_CYCLES;
}

static uint32_t random32(void) { return 0x12345u; }
static bool handoff(const char *name, const void *msg, uint8_t len)
{
    if (!strcmp(name, MESSAGE_TX_NAME)) {
        assert(!len);
        opened_tx = true;
        return true;
    }
    assert(!strcmp(name, MESSAGE_RX_NAME) && len == sizeof(handed));
    memcpy(&handed, msg, len);
    return true;
}

static uint64_t divide(uint32_t value, uint32_t divisor)
{
    return ((uint64_t)(value % divisor) << 32) | (value / divisor);
}
static void save_recent(const uint8_t *bytes, uint8_t length)
{
    assert(length == sizeof(saved_recent));
    memcpy(&saved_recent, bytes, length);
}
static void storage_read(uint32_t address, void *buffer, uint32_t size)
{
    if (address == APP_SLOT_BASE(5u) + APP_ASSET_OFFSET) {
        assert(size == sizeof(radio_profile));
        memcpy(buffer, radio_profile, size);
        return;
    }
    assert(size == sizeof(app_header_t));
    app_header_t h = {0};
    if (address == APP_SLOT_BASE(2u) || address == APP_SLOT_BASE(5u)) {
        h.magic = APP_MAGIC;
        h.hdr_version = APP_HDR_VERSION;
        h.abi_major = APP_ABI_MAJOR;
        h.asset_size = APRS_PROFILE_LEN;
        h.flags = address == APP_SLOT_BASE(5u) ? APP_FLAG_COMMITTED : 0u;
        memcpy(h.name, APRS_TX_APP_NAME, sizeof(APRS_TX_APP_NAME));
    }
    memcpy(buffer, &h, sizeof(h));
}

static void load_radio_profile(uint8_t *bytes, uint8_t length)
{
    assert(length == sizeof(radio_profile));
    memcpy(bytes, radio_profile, length);
}

static uint8_t get_key(void) { return last_key; }
static uint32_t ticks_ms(void) { return 1000u; }

static uint16_t capture_audio[96000];
static size_t capture_count;
static uint32_t capture_cycles;
static unsigned beeps, wakes, key_polls, voice_calls, voice_ms;
static bool capture_idle, channel_busy;
static dem_t capture_init;
static uint32_t capture_clock(void) { return capture_cycles += 100u; }
static uint16_t capture_sample(void)
{
    const size_t index = capture_cycles / 5000u;
    return !capture_idle && index < capture_count ? capture_audio[index] : 2048u;
}
static uint8_t capture_key(void)
{
    capture_cycles += 48000u; /* 1 ms for keys and USB polling */
    ++key_polls;
    return capture_cycles / 5000u > capture_count + 480u ? APP_KEY_EXIT : APP_KEY_INVALID;
}
static void capture_tone(uint16_t hz, uint16_t ms)
{
    assert(hz == 1200u && ms == 65u);
    capture_cycles += 48000u * ms;
    ++beeps;
}
static uint32_t capture_ms(void) { return capture_cycles / 48000u; }
static void capture_delay(uint32_t ms) { capture_cycles += 48000u * ms; }
static uint16_t capture_bk_read(uint8_t reg)
{
    assert(reg == 0x0cu);
    return channel_busy ? 2u : 0u;
}
static bool capture_vfo(uint16_t fm_freq, uint8_t band, bool start)
{
    assert(!fm_freq && !band && start == (voice_calls == 0u));
    if (start) voice_ms = capture_ms();
    ++voice_calls;
    return false;
}

static void capture_wake(void) { ++wakes; }
static void ignore_af(uint8_t mode) { (void)mode; }
static void ignore_path(bool on) { (void)on; }
static bool trace_screen;
static const char *screen_title;
static struct {
    char text[MESSAGE_MAX + 1u];
    uint8_t x, y;
    bool inverted;
} printed[12];
static uint8_t printed_count;

static void print_small(const char *s, uint8_t x, uint8_t y, bool inverted)
{
    if (!trace_screen) return;
    assert(printed_count < sizeof(printed) / sizeof(printed[0]));
    assert(strlen(s) < sizeof(printed[0].text));
    strcpy(printed[printed_count].text, s);
    printed[printed_count].x = x;
    printed[printed_count].y = y;
    printed[printed_count++].inverted = inverted;
}
static uint16_t capture_asset(uint16_t offset, void *buf, uint16_t size)
{
    assert(offset == 28u && size == sizeof(capture_init));
    memcpy(buf, &capture_init, size);
    return size;
}

static void nothing(void) {}
static void display(const char *s, uint8_t start, uint8_t end, uint8_t line, uint8_t width)
{
    (void)s; (void)start; (void)end; (void)line; (void)width;
}
static void header(const char *title, const char *badge)
{
    (void)badge;
    if (trace_screen) screen_title = title;
}
static void separator(uint8_t y) { (void)y; }
static void footer(const char *left, const char *center, const char *right)
{
    (void)left; (void)center; (void)right;
}
static uint8_t lock(uint8_t action) { (void)action; return 0; }
static uint16_t editor(char *s, uint8_t n, uint8_t key, uint8_t action)
{
    (void)s; (void)n; (void)key; (void)action;
    return 0;
}
static void tune(uint32_t freq, uint8_t output_power) { tuned = freq; power = output_power; }
static uint8_t tx_state(void) { return tx_denial; }
static void tx_begin(void) { ++keyed; }
static void tx_end(void) { ++unkeyed; }
static void tx_mute(bool enabled) { assert(enabled); ++muted; }
static void tx_tone(uint16_t hz) { assert(hz == 1200u); }

static void bk_write(uint8_t reg, uint16_t data)
{
    if (reg == 0x71u) {
        assert(data == 12389u || data == 22714u);
        if (clock_reads >= 2u) {
            assert(clock_reads - 2u < sizeof(bits));
            bits[clock_reads - 2u] = '0';
        }
    }
}

static void put32(uint8_t *p, uint32_t value)
{
    for (uint8_t i = 0; i < 4u; ++i, value >>= 8) p[i] = (uint8_t)value;
}

int main(void)
{
    char call[RECIPIENT_MAX + 1u];
    char longest[MESSAGE_MAX + 2u];
    uint8_t frame[FRAME_MAX];
    memset(longest, 'X', sizeof longest);
    longest[MESSAGE_MAX + 1u] = '\0';
    assert(!recipient_address("ABCDEF-16", call));
    assert(!recipient_address("ABCDEFG", call));
    assert(!recipient_address("TA1ABC-", call));
    assert(recipient_address("ta1abc-07", call) && !strcmp(call, "TA1ABC-7"));
    assert(recipient_address("TA1ABC-0", call) && !strcmp(call, "TA1ABC"));
    assert(!message_frame(frame, "TA2XYZ", 0, "TA1ABC", longest, 0));
    assert(!message_frame(frame, "TA2XYZ", 0, "TA1ABC", "  ", 0));
    assert(!message_frame(frame, "TA2XYZ", 0, "TA1ABC", "bad{12", 0));
    longest[MESSAGE_MAX] = '\0';
    assert(message_frame(frame, "TA2XYZ", 0x2fu, "TA1ABC-15", longest, "ABCDE") == FRAME_MAX);

    const app_api_t api = {
        .display_clear = nothing, .draw_battery = nothing, .print_string = display,
        .blit_full = nothing, .blit_status = nothing, .battery_sample = nothing,
        .tx_state = tx_state, .tx_set_params = tx_begin, .tx_tone = tx_tone,
        .bk_write = bk_write, .tx_mute = tx_mute, .tx_end = tx_end,
        .cycles_48mhz = host_systick, .rand32 = random32, .handoff = handoff,
        .uidivmod = divide, .cfg_save = save_recent, .cfg_load = load_radio_profile, .ticks_ms = ticks_ms,
        .get_key = get_key, .backlight_on = nothing, .sys_storage_read = storage_read,
    };
    const gogu_api_t gogu = {
        .radio_tune_power = tune, .draw_header = header, .draw_dotted = separator,
        .draw_footer = footer, .key_state = lock, .text_editor = editor, .print_small_y = print_small,
    };
    message_ui_t ui = { .api = &api, .gogu = &gogu, .screen = RECIPIENTS, .running = true,
                        .recent = { .version = RECENT_VERSION }, .text = "Merhaba!" };
    handle_key(&ui, APP_KEY_MENU, false);
    assert(ui.screen == TO && !ui.to[0]);
    memcpy(ui.to, "ta1abc-07", sizeof("ta1abc-07"));
    assert(!strcmp(send_message(&ui), "NEED APRS TX"));
    assert(!keyed && !tuned);
    put32(radio_profile, APRS_PROFILE_MAGIC);
    put32(radio_profile + APRS_PROFILE_FREQ_KHZ, 144880u);
    radio_profile[APRS_PROFILE_POWER] = APP_APRS_POWER_LOW3;
    radio_profile[APRS_PROFILE_ROUTE] = 0x23u;
    radio_profile[APRS_PROFILE_CALL_LEN] = 6u;
    memcpy(radio_profile + APRS_PROFILE_CALL, "TA2XYZ", 6);
    load_profile(&ui);
    char label[8];
    frequency_label(&api, profile_frequency(&ui), label);
    assert(!strcmp(label, "144.880"));
    handle_key(&ui, APP_KEY_MENU, false);
    assert(ui.screen == COMPOSE && !strcmp(ui.to, "TA1ABC-7"));
    handle_key(&ui, APP_KEY_MENU, false);
    assert(ui.screen == CONFIRM && !keyed);
    handle_key(&ui, APP_KEY_PTT, false);
    assert(ui.screen == CONFIRM && !keyed);
    tx_denial = 1;
    handle_key(&ui, APP_KEY_MENU, false);
    assert(ui.screen == RESULT && !strcmp(ui.notice, "TX BLOCKED"));
    assert(tuned == 14488000u && power == APP_APRS_POWER_LOW3 && !keyed);
    assert(!saved_recent.version);

    put32(radio_profile + APRS_PROFILE_FREQ_KHZ, 144800u);
    load_profile(&ui);
    tx_denial = 0;
    memset(bits, '1', sizeof bits);
    handle_key(&ui, APP_KEY_MENU, false);
    handle_key(&ui, APP_KEY_MENU, false);
    handle_key(&ui, APP_KEY_MENU, false);
    assert(ui.screen == RESULT && !strcmp(ui.notice, "WAIT ACK") && !ui.running);
    assert(same_text(handed.peer, "TA1ABC-7") && same_text(handed.id, "54321"));
    assert(tuned == 14480000u && keyed == 1u && unkeyed == 1u && muted == 1u);

    const uint8_t length = message_frame(frame, "TA2XYZ", 0x23u, ui.to, ui.text, handed.id);
    for (uint8_t i = 0; i < length; ++i) {
        putchar("0123456789abcdef"[frame[i] >> 4]);
        putchar("0123456789abcdef"[frame[i] & 15u]);
    }
    putchar('\n');
    assert(clock_reads > 2u && clock_reads - 2u < sizeof(bits));
    bits[clock_reads - 2u] = '\0';
    puts(bits);

    assert(saved_recent.version == RECENT_VERSION);
    assert(recent_call(&api, saved_recent.entry[0], call) && !strcmp(call, "TA1ABC-7"));
    recent_record(&saved_recent, "AB1CD-15");
    recent_record(&saved_recent, "ZZZZZZ");
    recent_record(&saved_recent, "AB1CD-15");
    assert(recent_call(&api, saved_recent.entry[0], call) && !strcmp(call, "AB1CD-15"));
    assert(recent_call(&api, saved_recent.entry[1], call) && !strcmp(call, "ZZZZZZ"));
    assert(recent_call(&api, saved_recent.entry[2], call) && !strcmp(call, "TA1ABC-7"));
    ui.recent = saved_recent;
    ui.recent_count = RECENT_COUNT;
    ui.screen = RECIPIENTS;
    handle_key(&ui, APP_KEY_6, false);
    trace_screen = true;
    printed_count = 0;
    draw(&ui);
    assert(!strcmp(screen_title, "RECIPIENTS") && printed_count == 4u);
    assert(!strcmp(printed[0].text, "AB1CD-15") && !printed[0].inverted);
    assert(!strcmp(printed[1].text, "ZZZZZZ") && printed[1].inverted);
    assert(!strcmp(printed[2].text, "TA1ABC-7") && !printed[2].inverted);
    assert(!strcmp(printed[3].text, "NEW CALL") && !printed[3].inverted);
    for (uint8_t i = 0; i < printed_count; ++i)
        assert(printed[i].x == 1u && printed[i].y == MSG_LIST_Y(i));
    ui.recent_count = 1u;
    printed_count = 0;
    draw(&ui);
    assert(!strcmp(printed[1].text, "---") && !strcmp(printed[2].text, "---"));
    assert(!strcmp(printed[3].text, "NEW CALL") && printed[3].inverted);
    ui.recent_count = RECENT_COUNT;
    trace_screen = false;
    handle_key(&ui, APP_KEY_MENU, false);
    assert(ui.screen == COMPOSE && !strcmp(ui.to, "ZZZZZZ"));
    handle_key(&ui, APP_KEY_EXIT, false);
    handle_key(&ui, APP_KEY_4, false);
    handle_key(&ui, APP_KEY_4, false);
    handle_key(&ui, APP_KEY_MENU, false);
    assert(ui.screen == TO && !ui.to[0]);

    receiver_t rx = { .api = &api, .gogu = &gogu, .delivery = WAIT_ACK,
                      .expected = handed, .ours = "TA2XYZ-3", .running = true,
                      .last_key = APP_KEY_INVALID };
    assert(fread(&capture_init, sizeof(capture_init), 1, stdin) == 1);
    dem_t dem = capture_init;
    sl_t slicer = { .wa = 1, .wb = 1 };
    uint8_t sample[2];
    while (fread(sample, 1, sizeof(sample), stdin) == sizeof(sample)) {
        int32_t mark, space;
        assert(capture_count < sizeof(capture_audio) / sizeof(capture_audio[0]));
        capture_audio[capture_count++] = sample[0] | (sample[1] << 8);
        front(&dem, capture_audio[capture_count - 1u], &mark, &space);
        slice(&slicer, mark, space);
        if (slicer.ready_len) {
            incoming_t incoming = {0};
            uint8_t type = incoming_message(slicer.buf, slicer.ready_len, "TA2XYZ-3", &incoming);
            accept_frame(&rx, slicer.buf, slicer.ready_len);
            accept_frame(&rx, slicer.buf, slicer.ready_len);
            slicer.ready_len = 0;
            if (type) printf("%u %s %s %s\n", (unsigned)type, incoming.from, incoming.id, incoming.text);
        }
    }
    assert(rx.delivery == IDLE && rx.count == 4u);
    assert(!strcmp(rx.inbox[0].from, "TA4DIR-1") && strlen(rx.inbox[0].text) == MESSAGE_MAX);
    assert(!strcmp(rx.inbox[1].text, "REJ ABCDE"));
    assert(!strcmp(rx.inbox[2].text, "Via iGate"));
    assert(!strcmp(rx.inbox[3].text, "ACK 54321"));
    assert(!strcmp(rx.reply.peer, "TA3DEF-4") && !strcmp(rx.reply.id, "B12"));
    trace_screen = true;
    printed_count = 0;
    draw_rx(&rx);
    assert(!strcmp(screen_title, "INBOX") && printed_count == 9u);
    assert(!strcmp(printed[0].text, "TA4DIR-1") && printed[0].y == MSG_LIST_Y(0));
    assert(printed[1].x == 72u && !printed[1].inverted);
    assert(printed[2].inverted && printed[2].y == printed[1].y);
    assert(!strcmp(printed[8].text, "ACK 54321") && printed[8].y == MSG_LIST_Y(3));
    last_key = APP_KEY_MENU;
    keys(&rx);
    printed_count = 0;
    draw_rx(&rx);
    assert(!strcmp(screen_title, "READ") && printed_count == 4u);
    unsigned chars = 0;
    for (uint8_t i = 0; i < printed_count; ++i) {
        assert(printed[i].y == MSG_LIST_Y(i) && !printed[i].inverted);
        chars += strlen(printed[i].text);
    }
    assert(chars == MESSAGE_MAX);
    last_key = APP_KEY_EXIT;
    keys(&rx);
    trace_screen = false;
    last_key = APP_KEY_6;
    keys(&rx);
    assert(rx.selected == 1u);
    last_key = APP_KEY_MENU;
    keys(&rx);
    assert(rx.reading && rx.running);
    last_key = APP_KEY_EXIT;
    keys(&rx);
    assert(!rx.reading && rx.running);
    last_key = APP_KEY_SIDE1;
    keys(&rx);
    assert(opened_tx && !rx.running);

    app_api_t timed_api = api;
    timed_api.cycles_48mhz = capture_clock;
    timed_api.get_key = capture_key;
    timed_api.af_capture_sample = capture_sample;
    timed_api.af_capture_open = nothing;
    timed_api.af_capture_close = nothing;
    timed_api.asset_read = capture_asset;
    timed_api.audio_path = ignore_path;
    timed_api.set_af = ignore_af;
    timed_api.play_tone = capture_tone;
    timed_api.backlight_on = capture_wake;
    timed_api.backlight_update = nothing;
    gogu_api_t timed_gogu = gogu;
    timed_gogu.print_small_y = print_small;
    receiver_t timed = { .api = &timed_api, .gogu = &timed_gogu, .frequency = 14480000u,
                         .delivery = WAIT_ACK, .expected = handed, .ours = "TA2XYZ-3",
                         .running = true, .last_key = APP_KEY_INVALID };
    listen(&timed);
    assert(key_polls > 2 && timed.delivery == IDLE && timed.count == 4u);
    assert(!strcmp(timed.inbox[0].from, "TA4DIR-1") && !strcmp(timed.inbox[3].text, "ACK 54321"));
    assert(beeps == 2u && wakes == 2u);

    put32(radio_profile + APRS_PROFILE_FREQ_KHZ, 145175u);
    timed_api.ticks_ms = capture_ms;
    timed_api.delay_ms = capture_delay;
    timed_api.bk_read = capture_bk_read;
    timed_gogu.fm_radio_service = capture_vfo;
    receiver_t idle = { .api = &timed_api, .gogu = &timed_gogu, .running = true };
    assert(rx_load_profile(&idle));
    assert(idle.frequency == 14517500u && !strcmp(idle.ours, "TA2XYZ-3"));
    capture_idle = true;
    capture_count = 48000u;
    capture_cycles = 0;
    listen(&idle);
    assert(voice_calls == 3u && voice_ms >= 4000u && voice_ms < 4100u);
    assert(tuned == 14517500u && power == APP_APRS_POWER_LOW3);
    idle.api = &api;
    last_key = APP_KEY_1;
    keys(&idle);
    assert(idle.vfo_off);
    idle.api = &timed_api;
    idle.running = true;
    capture_cycles = 0;
    voice_calls = 0;
    listen(&idle);
    assert(!voice_calls);

    app_api_t ack_api = timed_api;
    ack_api.cycles_48mhz = host_systick;
    rx.api = &ack_api;
    assert(rx_load_profile(&rx));
    assert(!answer(&rx, rx.ack_start + 799u) && keyed == 1u);
    channel_busy = true;
    assert(!answer(&rx, rx.ack_start + 800u) && keyed == 1u);
    channel_busy = false;
    clock_reads = 0;
    memset(bits, '1', sizeof(bits));
    assert(answer(&rx, rx.ack_start + 900u));
    assert(keyed == 2u && unkeyed == 2u && !rx.reply.id[0]);
    assert(!answer(&rx, rx.ack_start + 1000u));
    assert(clock_reads > 2u && clock_reads - 2u < sizeof(bits));
    bits[clock_reads - 2u] = '\0';
    puts(bits);

    memcpy(rx.reply.id, "B12", sizeof("B12"));
    channel_busy = true;
    assert(!answer(&rx, rx.ack_start + 8001u) && !rx.reply.id[0] && keyed == 2u);
    memcpy(rx.reply.id, "B12", sizeof("B12"));
    channel_busy = false;
    tx_denial = 1u;
    assert(!answer(&rx, rx.ack_start + 900u) && !rx.reply.id[0] && keyed == 2u);
    return 0;
}
