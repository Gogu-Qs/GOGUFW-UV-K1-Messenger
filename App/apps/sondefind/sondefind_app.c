/* Sonde Find — fixed 400–406 MHz radiosonde activity spectrum. */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../app_api.h"

#define WIDTH          128u
#define FREQ_FIRST     40000000u  /* x10 Hz */
#define FREQ_LAST      40600000u
#define STEP_5KHZ      500u
#define STEP_10KHZ     1000u
#define SAMPLES_5KHZ   1201u
#define SAMPLES_10KHZ  601u
#define REFINE_STEP    500u       /* 5 kHz around each displayed candidate */
#define REFINE_RADIUS  2000u      /* +/-20 kHz */
#define PEAK_COUNT     3u
#define PEAK_SEPARATION 5000u     /* 50 kHz, x10 Hz */
#define PEAK_MARGIN    5u         /* dB above the first-sweep floor */
#define GRAPH_TOP      18u
#define GRAPH_BOTTOM   40u
#define GRAPH_RANGE    20u        /* keep modest signals clearly visible */

#define REG_FREQ_LO    0x38u
#define REG_FREQ_HI    0x39u
#define REG_CTRL       0x30u
#define REG_GLITCH     0x63u
#define REG_RSSI       0x67u
#define REG_RX_BW      0x43u
#define CTRL_AF_DAC    (1u << 9)
#define SCAN_BW_10KHZ  0x6c48u
#define SCAN_BW_5KHZ   0x2458u

typedef struct {
    const app_api_t *a;
    const gogu_api_t *gogu;
    uint8_t *work;
    uint8_t *shown;
    uint32_t *exact;
    uint32_t peak_freq[PEAK_COUNT];
    uint8_t peak_level[PEAK_COUNT];
    uint8_t peak_bin[PEAK_COUNT];
    uint8_t peak_count;
    uint8_t floor;
    uint8_t ceiling;
    uint8_t previous_key;
    uint16_t saved_bw;
    uint16_t scan_ctrl;
    bool scale_ready;
    bool running;
    bool step_5khz;
    bool restart;
} state_t;

static state_t s;
#define A (s.a)

void *memset(void *dst, int value, size_t size)
{
    uint8_t *p = dst;
    while (size--)
        *p++ = (uint8_t)value;
    return dst;
}

uint64_t __aeabi_uidivmod(uint32_t n, uint32_t d)
{
    return A->uidivmod(n, d);
}
uint64_t __aeabi_uidiv(uint32_t n, uint32_t d)
    __attribute__((alias("__aeabi_uidivmod")));

static uint32_t abs_diff(uint32_t a, uint32_t b)
{
    return a > b ? a - b : b - a;
}

static void tune(uint32_t frequency)
{
    void (*const write)(uint8_t, uint16_t) = A->bk_write;
    write(REG_FREQ_LO, (uint16_t)frequency);
    write(REG_FREQ_HI, (uint16_t)(frequency >> 16));
    write(REG_CTRL, 0u);
    write(REG_CTRL, s.scan_ctrl);
}

static uint8_t measure(void)
{
    for (uint8_t guard = 50u;
         guard && (A->bk_read(REG_GLITCH) & 0xffu) >= 200u; guard--)
        ;
    A->bk_read(REG_RSSI);
    const int16_t dbm = A->rssi_dbm();
    return (uint8_t)(dbm < -160 ? 0 : dbm > 95 ? 255 : dbm + 160);
}

static void poll_key(void)
{
    const uint8_t key = A->get_key();
    if (key == s.previous_key)
        return;
    s.previous_key = key;
    if (key == APP_KEY_EXIT) {
        s.running = false;
    } else if (key == APP_KEY_STAR) {
        s.step_5khz = !s.step_5khz;
        s.restart = true;
        s.scale_ready = false;
        s.peak_count = 0u;
        memset(s.shown, 0, WIDTH);
        A->bk_write(REG_RX_BW, s.step_5khz ? SCAN_BW_5KHZ : SCAN_BW_10KHZ);
        A->backlight_on();
    }
}

static bool separated(uint32_t frequency)
{
    for (uint8_t i = 0; i < s.peak_count; i++)
        if (abs_diff(frequency, s.peak_freq[i]) < PEAK_SEPARATION)
            return false;
    return true;
}

static void find_peaks(void)
{
    s.peak_count = 0u;
    const uint8_t threshold = (uint8_t)(s.floor + PEAK_MARGIN);
    while (s.peak_count < PEAK_COUNT) {
        uint8_t best = 0u;
        uint8_t best_bin = 0xffu;
        for (uint8_t x = 0u; x < WIDTH; x++) {
            const uint8_t value = s.work[x];
            const uint8_t left = x ? s.work[x - 1u] : 0u;
            const uint8_t right = x + 1u < WIDTH ? s.work[x + 1u] : 0u;
            if (value < threshold || value < left || value < right ||
                value <= best || !separated(s.exact[x]))
                continue;
            best = value;
            best_bin = x;
        }
        if (best_bin == 0xffu)
            break;
        const uint8_t n = s.peak_count++;
        s.peak_level[n] = best;
        s.peak_freq[n] = s.exact[best_bin];
        s.peak_bin[n] = best_bin;
    }
}

/* The 601-point sweep finds a candidate without ever deriving its frequency
 * from the compressed LCD column. Re-scan its immediate neighbourhood at
 * 5 kHz, then choose the centre sample of the quantised RSSI plateau. */
static void refine_peak(uint8_t index)
{
    uint8_t level[9];
    uint8_t count = 0u;
    uint8_t best_index = 0u;
    uint8_t best = 0u;
    uint32_t start = s.peak_freq[index] > FREQ_FIRST + REFINE_RADIUS
                   ? s.peak_freq[index] - REFINE_RADIUS : FREQ_FIRST;
    uint32_t stop = s.peak_freq[index] + REFINE_RADIUS;
    if (stop > FREQ_LAST)
        stop = FREQ_LAST;

    for (uint32_t frequency = start; frequency <= stop;
         frequency += REFINE_STEP) {
        tune(frequency);
        level[count] = measure();
        if (level[count] > best) {
            best = level[count];
            best_index = count;
        }
        count++;
    }

    const uint8_t near = best ? (uint8_t)(best - 1u) : 0u;
    uint8_t first = best_index;
    uint8_t last = best_index;
    while (first && level[first - 1u] >= near)
        first--;
    while (last + 1u < count && level[last + 1u] >= near)
        last++;
    const uint8_t centre = (uint8_t)((first + last) >> 1);
    s.peak_freq[index] = start + (uint32_t)centre * REFINE_STEP;
    s.peak_level[index] = best;
}

static void publish_sweep(void)
{
    uint8_t low = 255u;
    for (uint8_t x = 0u; x < WIDTH; x++)
        if (s.work[x] < low)
            low = s.work[x];

    if (!s.scale_ready) {
        s.floor = low;
        s.ceiling = s.floor > 255u - GRAPH_RANGE
                  ? 255u : (uint8_t)(s.floor + GRAPH_RANGE);
        s.scale_ready = true;
    }

    for (uint8_t x = 0u; x < WIDTH; x++) {
        const uint8_t now = s.work[x];
        const uint8_t old = s.shown[x];
        s.shown[x] = now >= old ? now
                   : old > now + 2u ? (uint8_t)(old - 2u) : now;
    }
    find_peaks();
    for (uint8_t i = 0u; i < s.peak_count; i++)
        refine_peak(i);
}

static char *append_frequency(char *out, uint32_t frequency)
{
    const uint32_t mhz = frequency / 100000u;
    const uint16_t khz = (uint16_t)((frequency / 100u) % 1000u);
    out = A->append_u32(out, mhz);
    *out++ = '.';
    *out++ = (char)('0' + khz / 100u);
    *out++ = (char)('0' + (khz / 10u) % 10u);
    *out++ = (char)('0' + khz % 10u);
    return out;
}

static void draw_peak_row(uint8_t index, uint8_t y)
{
    char text[24];
    char *out = text;
    if (index >= s.peak_count) {
        *out++ = '-';
        *out = '\0';
    } else {
        *out++ = (char)('1' + index);
        *out++ = ' ';
        out = append_frequency(out, s.peak_freq[index]);
        *out++ = ' ';
        out = A->append_i32(out, (int16_t)s.peak_level[index] - 160);
        *out++ = 'd';
        *out++ = 'B';
        *out = '\0';
    }
    A->print_tiny(text, 2u, y, false, true);
}

static void draw(void)
{
    A->display_clear();
    A->status_clear();
    A->print_inverse("SONDE FIND", 2u, 0u, true, true, 43u);
    A->draw_battery();

    A->print_normal("400-406", 0u, 0u, 1u);
    if (s.step_5khz)
        A->print_normal("5 KHZ", 93u, 0u, 1u);
    else
        A->print_normal("10 KHZ", 86u, 0u, 1u);
    s.gogu->draw_dotted(16u);
    A->draw_line(A->fb, 0, GRAPH_BOTTOM, 127, GRAPH_BOTTOM, true);

    if (s.scale_ready) {
        uint8_t previous_y = GRAPH_BOTTOM;
        const uint8_t range = s.ceiling - s.floor;
        for (uint8_t x = 0u; x < WIDTH; x++) {
            uint8_t value = s.shown[x];
            if (value < s.floor) value = s.floor;
            if (value > s.ceiling) value = s.ceiling;
            const uint8_t y = (uint8_t)(GRAPH_BOTTOM -
                ((uint32_t)(value - s.floor) * (GRAPH_BOTTOM - GRAPH_TOP)) / range);
            if (y < GRAPH_BOTTOM - 1u)
                A->draw_line(A->fb, x, y + 1u, x, GRAPH_BOTTOM - 1u, true);
            if (x)
                A->draw_line(A->fb, x - 1u, previous_y, x, y, true);
            previous_y = y;
        }
        for (uint8_t i = 0u; i < s.peak_count; i++) {
            const uint8_t x = s.peak_bin[i];
            A->draw_line(A->fb, x > 1u ? x - 2u : 0u, GRAPH_TOP,
                         x < 126u ? x + 2u : 127u, GRAPH_TOP, true);
            A->draw_line(A->fb, x, GRAPH_TOP, x, GRAPH_TOP + 2u, true);
        }
    } else {
        A->print_tiny("SCANNING", 48u, 28u, false, true);
    }

    draw_peak_row(0u, 44u);
    draw_peak_row(1u, 50u);
    draw_peak_row(2u, 56u);
    A->blit_full();
}

static bool sweep(void)
{
    const uint16_t sample_count = s.step_5khz ? SAMPLES_5KHZ : SAMPLES_10KHZ;
    const uint16_t step = s.step_5khz ? STEP_5KHZ : STEP_10KHZ;
    memset(s.work, 0, WIDTH);
    memset(s.exact, 0, WIDTH * sizeof(*s.exact));
    for (uint16_t sample = 0u; sample < sample_count; sample++) {
        const uint32_t frequency = FREQ_FIRST + (uint32_t)sample * step;
        tune(frequency);
        const uint8_t level = measure();
        const uint8_t bin = (uint8_t)(((uint32_t)sample * (WIDTH - 1u)) /
                                      (sample_count - 1u));
        if (level >= s.work[bin]) {
            s.work[bin] = level;
            s.exact[bin] = frequency;
        }
        if ((sample & 15u) == 0u) {
            poll_key();
            if (!s.running || s.restart)
                return false;
        }
    }
    publish_sweep();
    return true;
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    uint8_t work[WIDTH];
    uint8_t shown[WIDTH];
    uint32_t exact[WIDTH];
    s.a = api;
    s.gogu = APP_GoguApi(api);
    if (!s.gogu || !s.gogu->radio_tune)
        return;
    s.work = work;
    s.shown = shown;
    s.exact = exact;
    memset(shown, 0, sizeof(shown));

    s.gogu->radio_tune(FREQ_FIRST);
    s.saved_bw = api->bk_read(REG_RX_BW);
    s.scan_ctrl = (uint16_t)(api->bk_read(REG_CTRL) & ~CTRL_AF_DAC);
    api->audio_path(false);
    api->set_af(APP_AF_MUTE);
    api->set_agc(false);
    api->bk_write(REG_RX_BW, SCAN_BW_10KHZ);
    s.previous_key = api->get_key();
    s.running = true;
    api->backlight_on();
    draw();

    while (s.running) {
        s.restart = false;
        if (!sweep()) {
            if (!s.running)
                break;
            draw();
            continue;
        }
        api->battery_sample();
        draw();
        api->backlight_update();
    }

    api->set_agc(true);
    api->bk_write(REG_RX_BW, s.saved_bw);
}
