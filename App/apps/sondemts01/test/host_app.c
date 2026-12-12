/* Run the real overlay entry point against a timed ADC and display mock. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define _Static_assert(...)
#include "../../app_api.h"
#undef _Static_assert
#include "../sondemts01_app.c"

static uint8_t pixels[7][128], status_line[128], assets[512];
static uint16_t registers[128];
static uint64_t cycles, capture_start;
static uint32_t tuned, first_tune, exit_ms;
static uint32_t vfo_frequency = 40396200u;
static unsigned tune_count, lcd_calls, good_rows, bad_rows, frames_seen;
static bool capture, use_keys, exact_fixture, heard_auto, edited, retuned;
static uint16_t *recording;
static size_t recording_count;
static char lines[6][33], footer[33];
static uint8_t packet[MTS01_FRAME_LEN];

static uint32_t clock_now(void) { cycles += 192u; return cycles; }
static uint32_t ms(void) { return cycles / 48000u; }
static void delay(uint32_t millis) { cycles += (uint64_t)millis * 48000u; }
static void no_op(void) {}
static void audio(bool on) { (void)on; }
static void led(bool on) { if (on) frames_seen++; }
static void set_af(uint8_t mode) { (void)mode; }
static void tune(uint32_t f)
{
    tuned = f;
    if (!tune_count++) first_tune = f;
    if (f == 40155000u) retuned = true;
}
static int16_t rssi(void) { return tuned == 40155000u || tuned == vfo_frequency ? -91 : -125; }
static uint32_t rx_freq(void) { return vfo_frequency; }
static void start(void) { assert(!capture); capture = true; if (!capture_start) capture_start = cycles; }
static void stop(void) { assert(capture); capture = false; }
static uint16_t adc(void)
{
    assert(capture);
    if (use_keys) return 2048u;
    const size_t i = (cycles - capture_start) / SAMPLE_CYCLES;
    if (recording) return i < recording_count ? recording[i] : 2048u;
    const unsigned bit = (i % 19200u) / 8u;
    if (bit < 24u) return 2048u;
    if (bit < 88u) return bit & 1u ? 1680u : 2450u;
    if (bit < 104u) return (0xB42Bu >> (103u - bit)) & 1u ? 2450u : 1680u;
    const unsigned pos = bit - 104u;
    if (pos >= 8u * sizeof packet) return 2048u;
    return (packet[pos / 8u] >> (7u - pos % 8u)) & 1u ? 2450u : 1680u;
}
static uint8_t get_key(void)
{
    const uint32_t now = ms();
    cycles += 7200u;                         /* 150 us matrix scan */
    if (now >= exit_ms) return APP_KEY_EXIT;
    if (use_keys) {
        static const uint8_t sequence[] = {
            APP_KEY_F, APP_KEY_4, APP_KEY_0, APP_KEY_1, APP_KEY_5, APP_KEY_5,
            APP_KEY_0, APP_KEY_MENU, APP_KEY_MENU, APP_KEY_MENU,
        };
        if (now >= 300u && now < 4300u) {
            unsigned tick = (now - 300u) / 200u;
            if (!(tick & 1u)) return sequence[tick / 2u];
        }
    }
    return APP_KEY_INVALID;
}
static void cfg_load(uint8_t *d, uint8_t n) { memset(d, 0, n); }
static void cfg_save(const uint8_t *d, uint8_t n) { assert(n == 2 && d[0] == CFG_MAGIC); }
static uint16_t read_reg(uint8_t reg) { return registers[reg]; }
static void write_reg(uint8_t reg, uint16_t value) { registers[reg] = value; }
static void clear(void) { memset(lines, 0, sizeof lines); memset(footer, 0, sizeof footer); }
static void print_row(const char *s, uint8_t start_x, uint8_t end_x, uint8_t line)
{
    (void)start_x; (void)end_x;
    assert(line < 6 && strlen(s) < sizeof lines[line]);
    strcpy(lines[line], s);
}
static void print_tiny(const char *s, uint8_t x, uint8_t y, bool status, bool fill)
{
    (void)status; (void)fill;
    assert(x + strlen(s) * 4u <= 128u);
    if (y == 49u && x) strcpy(footer, s);
}
static void print_inverse(const char *s, uint8_t x, uint8_t line, bool status,
                          bool fill, uint8_t end)
{
    assert(!strcmp(s, "Sonde MTS01") && x == 2u && line == 0u && status && fill && end == 46u);
}
static void blit(void)
{
    lcd_calls++;
    if (!strcmp(lines[0], "FREQUENCY") && strchr(lines[1], '-')) edited = true;
    if (!strcmp(footer, "AUTO")) heard_auto = true;
    if (!strcmp(lines[0], "10010365") && !strncmp(lines[2], "ALT ", 4)) {
        good_rows++;
        if (!strstr(lines[1], "N ") || !strchr(lines[1], 'E') ||
            strncmp(lines[3], "HS ", 3) || !strstr(lines[4], "BAT 4.8V"))
            bad_rows++;
        if (exact_fixture && good_rows == 1) {
            assert(!strcmp(lines[1], "40.9231N 29.3021E"));
            assert(!strcmp(lines[2], "ALT 125m"));
        }
    }
    cycles += 240000u;                    /* simulated LCD transfer */
}
static char *u32(char *d, uint32_t v) { return d + sprintf(d, "%u", (unsigned)v); }
static char *i32(char *d, int32_t v) { return d + sprintf(d, "%d", (int)v); }
static uint64_t udiv(uint32_t a, uint32_t b) { return ((uint64_t)(a % b) << 32) | (a / b); }
static uint64_t idiv(int32_t a, int32_t b) { return ((uint64_t)(uint32_t)(a % b) << 32) | (uint32_t)(a / b); }
static bool handoff(const char *name, const void *data, uint8_t length)
{ (void)name; (void)data; (void)length; return false; }
static const gogu_api_t provider = { .radio_tune = tune };
static uint16_t asset(uint16_t offset, void *d, uint16_t n)
{
    if (offset == APP_GOGU_API_QUERY) {
        const gogu_api_t *p = &provider;
        assert(n == sizeof p);
        memcpy(d, &p, n);
    } else {
        assert(offset + n <= sizeof assets);
        memcpy(d, assets + offset, n);
    }
    return n;
}

static const app_api_t api = {
    .fb = pixels, .status_line = status_line, .display_clear = clear, .status_clear = no_op,
    .print_bold = print_row, .print_normal = print_row, .print_inverse = print_inverse,
    .print_tiny = print_tiny, .blit_full = blit, .blit_status = no_op, .get_key = get_key,
    .delay_ms = delay, .led = led, .rssi_dbm = rssi, .bk_read = read_reg, .bk_write = write_reg,
    .set_af = set_af, .rx_freq = rx_freq, .audio_path = audio, .cfg_load = cfg_load, .cfg_save = cfg_save,
    .draw_battery = no_op, .battery_sample = no_op, .backlight_on = no_op, .ticks_ms = ms,
    .asset_read = asset, .idivmod = idiv, .uidivmod = udiv, .append_i32 = i32, .append_u32 = u32,
    .af_capture_open = start, .af_capture_sample = adc, .af_capture_close = stop,
    .cycles_48mhz = clock_now, .handoff = handoff,
};

static void run(bool keys, uint32_t duration)
{
    memset(&g, 0, sizeof g);
    capture = retuned = edited = heard_auto = false;
    cycles = capture_start = first_tune = tune_count = lcd_calls = good_rows = bad_rows = frames_seen = 0;
    use_keys = keys;
    exit_ms = duration;
    app_main(&api);
    assert(first_tune == vfo_frequency && !capture && lcd_calls > 0);
}

int main(int argc, char **argv)
{
    FILE *file = fopen(argv[1], "rb");
    assert(file && fread(assets, 1, sizeof assets, file) >= UI_SIZE);
    fclose(file);

    const char *payload = "10010365,3,1251,221110201227,4800,40.923183,29.302128,125,0.0,0.0,9,7.25";
    packet[0] = 0x80u;
    strcpy((char *)packet + 1, payload);
    const uint16_t crc = crc16_re(packet + 1, 128u);
    packet[129] = (uint8_t)crc;
    packet[130] = (uint8_t)(crc >> 8);

    run(false, 6500);
    assert(frames_seen >= 3 && frames_seen <= 4 && good_rows >= frames_seen && !bad_rows);
    packet[129] ^= 1u;
    run(false, 6500);
    assert(!frames_seen && !good_rows);
    packet[129] ^= 1u;
    run(true, 6500);
    assert(edited && retuned && heard_auto && g.mode == MANUAL && tuned == 40155000u);
    vfo_frequency = 40576500u;
    run(false, 2200);
    assert(first_tune == 40576500u);
    vfo_frequency = 40396200u;
    puts("Overlay selected VFO startup, manual entry, AUTO, RF-to-display and invalid CRC: OK.");

    if (argc >= 3) {
        file = fopen(argv[2], "rb");
        assert(file);
        fseek(file, 0, SEEK_END);
        recording_count = (size_t)ftell(file) / sizeof *recording;
        recording = malloc(recording_count * sizeof *recording);
        rewind(file);
        assert(recording && fread(recording, sizeof *recording, recording_count, file) == recording_count);
        fclose(file);
        /* Keep the host clock absolute, while the app still sees the
         * same wrapping 32-bit cycle counter as on the radio. */
        const uint32_t duration = (uint32_t)(recording_count * 1000u / 9600u + 2000u);
        if (argc >= 4 && !strcmp(argv[3], "reject")) {
            run(false, duration);
            assert(!frames_seen);
            puts("Off-air DFM recording: no frame accepted.");
        } else {
            exact_fixture = true;
            run(false, duration);
            printf("Off-air MTS01 replay: %u valid frames, %u decoded LCD rows.\n", frames_seen, good_rows);
            assert(frames_seen == 54u && good_rows >= frames_seen && !bad_rows);
        }
        free(recording);
    }
    return 0;
}
