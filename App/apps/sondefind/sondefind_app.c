/* Sonde Find — fixed 400–406 MHz radiosonde activity spectrum. */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../app_api.h"

#define WIDTH           128u
#define FREQ_FIRST      40000000u  /* x10 Hz */
#define FREQ_LAST       40600000u
#define SCAN_STEP       500u       /* 5 kHz */
#define SAMPLE_COUNT    ((FREQ_LAST - FREQ_FIRST) / SCAN_STEP + 1u)
#define PEAK_COUNT      6u
#define PEAK_SEPARATION 5000u      /* 50 kHz, x10 Hz */
#define CYCLES_PER_US   48u
#define SETTLE_MIN_US   1000u      /* give the receiver at least 1 ms after retuning */
#define SETTLE_MAX_US   1800u      /* bound the wait if the glitch reading stays high */
#define CONFIRM_US      160u       /* separation between the two survey RSSI readings */
#define VERIFY_MS       3u         /* settle before confirming a candidate frequency */
#define FLAT_TOP_DB     1u
#define MAX_PEAK_COLUMNS 6u        /* reject wide areas of elevated RSSI */
#define DISPLAY_MS      75u        /* refresh the graph even during a sweep */
#define NOISE_MIN_COLUMNS 16u
#define PEAK_MARGIN     6u         /* dB above the median across the band */
#define PEAK_CONTRAST   3u         /* dB above the spectrum on either side */
#define GRAPH_TOP       1u
#define TRACE_BOTTOM    20u
#define GRAPH_AXIS      22u
#define GRAPH_MIN_RANGE 20u
#define VFO_STEP_5KHZ   1u         /* STEP_5kHz in the resident channel ABI */

#define REG_FREQ_LO    0x38u
#define REG_FREQ_HI    0x39u
#define REG_CTRL       0x30u
#define REG_GLITCH     0x63u
#define REG_RX_BW      0x43u
#define CTRL_AF_DAC    (1u << 9)
#define SCAN_RX_BW     0x4048u    /* narrow FM filter, independent of the 5 kHz step */

typedef struct {
    uint16_t sample;
    uint8_t level;
} peak_t;

typedef struct {
    const app_api_t *a;
    const gogu_api_t *gogu;
    uint8_t *levels;
    uint16_t *first_sample;
    uint16_t *last_sample;
    uint16_t peak_sample[PEAK_COUNT];
    uint8_t peak_bin[PEAK_COUNT];
    uint8_t peak_count;
    uint8_t checked[WIDTH / 8u];
    uint8_t confirmed[WIDTH / 8u];
    uint8_t previous_noise_floor;
    peak_t history[PEAK_COUNT];
    uint8_t history_count;
    uint8_t floor;
    uint16_t graph_scale;
    uint8_t previous_key;
    uint8_t selected;
    uint16_t scan_ctrl;
    uint32_t last_frame;
    bool complete_trace;
    bool stage_frequency;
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

static uint8_t read_level(void)
{
    const int16_t dbm = A->rssi_dbm();
    return (uint8_t)(dbm < -160 ? 0 : dbm > 95 ? 255 : dbm + 160);
}

static void wait_cycles(uint32_t start, uint32_t duration)
{
    while (A->cycles_48mhz() - start < duration)
        ;
}

static uint8_t measure(void)
{
    const uint32_t tuned_at = A->cycles_48mhz();
    wait_cycles(tuned_at, SETTLE_MIN_US * CYCLES_PER_US);
    while ((A->bk_read(REG_GLITCH) & 0xffu) >= 200u &&
           A->cycles_48mhz() - tuned_at < SETTLE_MAX_US * CYCLES_PER_US)
        ;

    const uint8_t first = read_level();
    wait_cycles(A->cycles_48mhz(), CONFIRM_US * CYCLES_PER_US);
    const uint8_t second = read_level();
    return first < second ? first : second;
}

static bool same_signal(uint16_t a, uint16_t b)
{
    return abs_diff(a, b) < PEAK_SEPARATION / SCAN_STEP;
}

static bool remember_peak(uint16_t sample, uint8_t level)
{
    if (s.history_count == PEAK_COUNT && level <= s.history[PEAK_COUNT - 1u].level)
        return false;

    /* A weaker or equally strong observation of a known signal leaves its
     * measured frequency and position in the list intact. */
    for (uint8_t i = 0; i < s.history_count; i++)
        if (same_signal(sample, s.history[i].sample) && level <= s.history[i].level)
            return false;

    uint8_t kept = 0;
    for (uint8_t i = 0; i < s.history_count; i++)
        if (!same_signal(sample, s.history[i].sample))
            s.history[kept++] = s.history[i];

    uint8_t position = 0;
    while (position < kept && s.history[position].level >= level)
        position++;
    s.history_count = kept < PEAK_COUNT ? kept + 1u : PEAK_COUNT;
    for (uint8_t i = s.history_count - 1u; i > position; i--)
        s.history[i] = s.history[i - 1u];
    s.history[position] = (peak_t){sample, level};
    return true;
}

static uint8_t sweep_noise_floor(uint8_t columns)
{
    uint8_t histogram[256];
    memset(histogram, 0, sizeof(histogram));
    for (uint8_t x = 0u; x < columns; x++)
        histogram[s.levels[x]]++;
    unsigned count = 0;
    for (uint16_t level = 0u; level < 255u; level++) {
        count += histogram[level];
        if (count > columns / 2u)
            return (uint8_t)level;
    }
    return 255u;
}

static bool peak_centre(uint8_t x, uint8_t columns, uint16_t *sample)
{
    const uint8_t value = s.levels[x];
    uint8_t left = x;
    uint8_t right = x;
    while (left && s.levels[left - 1u] + FLAT_TOP_DB >= value) {
        left--;
        if (s.levels[left] >= value)
            return false; /* use only the first highest column of a flat top */
    }
    while (right + 1u < columns && s.levels[right + 1u] + FLAT_TOP_DB >= value) {
        right++;
        if (s.levels[right] > value)
            return false;
    }
    if ((columns < WIDTH && right + 2u >= columns) ||
        right - left + 1u > MAX_PEAK_COLUMNS)
        return false;

    const uint8_t lower = left >= 2u ? s.levels[left - 2u] : 0u;
    const uint8_t upper = right + 2u < columns ? s.levels[right + 2u] : 0u;
    const uint16_t shoulder = lower > upper ? lower : upper;
    if (value < shoulder + PEAK_CONTRAST)
        return false;

    *sample = (s.first_sample[left] + s.last_sample[right]) / 2u;
    return true;
}

static bool find_peaks(uint8_t columns)
{
    if (columns < NOISE_MIN_COLUMNS)
        return false;

    const uint16_t selected_sample = s.history_count ? s.history[s.selected].sample : UINT16_MAX;
    const uint8_t noise = sweep_noise_floor(columns);
    if (columns == WIDTH)
        s.previous_noise_floor = noise;
    const uint16_t threshold = (noise > s.previous_noise_floor ? noise : s.previous_noise_floor)
                             + PEAK_MARGIN;
    uint8_t candidates[WIDTH];
    uint16_t centres[WIDTH];
    /* At the end of the sweep, retry peaks that faded during their first
     * verification. Successful peaks need only one check per sweep. */
    const uint8_t *const seen = columns == WIDTH ? s.confirmed : s.checked;
    for (uint8_t x = 0u; x < columns; x++) {
        const bool checked = (seen[x >> 3] & (1u << (x & 7u))) != 0u;
        candidates[x] = !checked && s.levels[x] >= threshold &&
                        peak_centre(x, columns, &centres[x]) ? s.levels[x] : 0u;
    }

    bool changed = false;
    for (;;) {
        uint8_t best = 0u;
        uint8_t best_bin = 0u;
        for (uint8_t x = 0u; x < columns; x++)
            if (candidates[x] > best) {
                best = candidates[x];
                best_bin = x;
            }
        if (!best)
            break;
        candidates[best_bin] = 0u;
        if (s.peak_count == PEAK_COUNT && s.history_count == PEAK_COUNT &&
            best <= s.history[PEAK_COUNT - 1u].level)
            break;

        const uint16_t sample = centres[best_bin];
        s.checked[best_bin >> 3] |= 1u << (best_bin & 7u);
        tune(FREQ_FIRST + (uint32_t)sample * SCAN_STEP);
        A->delay_ms(VERIFY_MS);
        const uint8_t verified = read_level();
        if (verified < threshold)
            continue;
        s.confirmed[best_bin >> 3] |= 1u << (best_bin & 7u);

        bool distinct = true;
        for (uint8_t i = 0u; i < s.peak_count; i++)
            if (same_signal(sample, s.peak_sample[i])) {
                distinct = false;
                break;
            }
        if (distinct && s.peak_count < PEAK_COUNT) {
            s.peak_sample[s.peak_count] = sample;
            s.peak_bin[s.peak_count++] = ((uint32_t)sample * (WIDTH - 1u)) / (SAMPLE_COUNT - 1u);
        }
        changed |= remember_peak(sample, verified < best ? verified : best);
    }

    if (changed) {
        s.selected = 0u;
        for (uint8_t i = 0u; i < s.history_count; i++)
            if (same_signal(selected_sample, s.history[i].sample)) {
                s.selected = i;
                break;
            }
    }
    return changed;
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

static uint32_t peak_frequency(uint8_t index)
{
    return FREQ_FIRST + (uint32_t)s.history[index].sample * SCAN_STEP;
}

static void draw_peaks(void)
{
    for (uint8_t x = 0u; x < WIDTH; x++)
        A->fb[4][x] &= 0x03u; /* preserve the divider */
    memset(A->fb[5], 0, 2u * WIDTH);
    for (uint8_t y = 35u; y <= 53u; y += 3u)
        A->draw_line(A->fb, 63u, y, 63u, y, true);

    for (uint8_t index = 0u; index < PEAK_COUNT; index++) {
        const uint8_t x = index & 1u ? 69u : 4u;
        const uint8_t y = 35u + (index >> 1) * 7u;
        const bool occupied = index < s.history_count;
        const bool selected = occupied && index == s.selected;
        const char rank[] = {(char)('1' + index), '\0'};
        char frequency[8];
        const char *label = "---.---";
        if (occupied) {
            *append_frequency(frequency, peak_frequency(index)) = '\0';
            label = frequency;
            if (selected)
                for (uint8_t row = y - 1u; row < y + 6u; row++)
                    A->draw_line(A->fb, x - 2u, row, x + 43u, row, true);
        }
        A->print_tiny(rank, x, y, false, !selected);
        A->print_tiny(label, x + 12u, y, false, !selected);
    }
}

static void scale_graph(uint8_t columns)
{
    uint8_t low = 255u;
    uint8_t high = 0u;
    for (uint8_t x = 0u; x < columns; x++) {
        const uint8_t level = s.levels[x];
        if (level < low) low = level;
        if (level > high) high = level;
    }
    s.floor = low;
    const uint8_t range = high - low;
    const uint8_t span = range < GRAPH_MIN_RANGE ? GRAPH_MIN_RANGE : range;
    s.graph_scale = ((TRACE_BOTTOM - GRAPH_TOP) << 8) / span;
}

static uint8_t graph_y(uint8_t level)
{
    return TRACE_BOTTOM - (((uint16_t)(level - s.floor) * s.graph_scale) >> 8);
}

static void draw_trace(uint8_t first, uint8_t end)
{
    uint8_t previous_y = graph_y(s.levels[first]);
    A->draw_line(A->fb, first, previous_y, first, previous_y, true);
    for (uint8_t x = first + 1u; x < end; x++) {
        const uint8_t y = graph_y(s.levels[x]);
        /* Adjacent points can differ by many pixels. Connect that step in
         * the higher column so a narrow peak has a visible rise and fall. */
        const uint8_t edge = previous_y < y ? x - 1u : x;
        A->draw_line(A->fb, edge, previous_y, edge, y, true);
        A->draw_line(A->fb, x, y, x, y, true);
        previous_y = y;
    }
}

static void draw_spectrum(uint8_t columns)
{
    for (uint8_t x = 0; x < WIDTH; x += 3u)
        A->fb[GRAPH_AXIS / 8u][x] |= 1u << (GRAPH_AXIS % 8u);
    A->draw_line(A->fb, 0, GRAPH_AXIS, 0, GRAPH_AXIS + 2u, true);
    A->draw_line(A->fb, WIDTH - 1u, GRAPH_AXIS,
                 WIDTH - 1u, GRAPH_AXIS + 2u, true);
    for (uint8_t mhz = 1u; mhz < 6u; mhz++) {
        const uint8_t x = mhz * (WIDTH - 1u) / 6u;
        A->draw_line(A->fb, x, GRAPH_AXIS, x,
                     GRAPH_AXIS + (mhz & 1u ? 1u : 2u), true);
        if (!(mhz & 1u))
            for (uint8_t y = GRAPH_TOP; y < GRAPH_AXIS; y += 4u)
                A->draw_line(A->fb, x, y, x, y, true);
    }
    A->print_tiny("400", 0u, 25u, false, true);
    A->print_tiny("402", 37u, 25u, false, true);
    A->print_tiny("404", 79u, 25u, false, true);
    A->print_tiny("406", 117u, 25u, false, true);

    if (!columns) {
        A->print_tiny("SCANNING", 48u, 9u, false, true);
        return;
    }

    scale_graph(s.complete_trace ? WIDTH : columns);
    draw_trace(0u, columns);
    if (s.complete_trace && columns < WIDTH)
        draw_trace(columns, WIDTH); /* No synthetic edge across two different sweeps. */

    if (columns < WIDTH) {
        /* Keep the scan position on the axis, outside the RSSI trace. */
        const uint8_t cursor = columns - 1u;
        A->draw_line(A->fb, cursor, GRAPH_AXIS - 1u, cursor, GRAPH_AXIS + 2u, true);
        return;
    }

    for (uint8_t i = 0u; i < s.peak_count; i++) {
        const uint8_t x = s.peak_bin[i];
        const uint8_t y = graph_y(s.levels[x]);
        A->draw_line(A->fb, x > 1u ? x - 2u : 0u, y - 1u,
                     x < 126u ? x + 2u : 127u, y - 1u, true);
    }
}

static void draw(uint8_t columns)
{
    A->display_clear();
    A->status_clear();
    A->draw_battery();
    A->print_inverse("SONDE FIND", 2u, 0u, true, true, 42u);
    A->print_tiny("5 kHz", 62u, 1u, true, true);
    draw_spectrum(columns);

    /* Dotted divider, as on the other sonde screens. */
    for (uint8_t x = 0u; x < WIDTH; x += 2u)
        A->fb[4][x] = 1u;
    draw_peaks();

    A->blit_status();
    A->blit_full();
}

static void draw_live_spectrum(uint8_t columns, bool peaks_changed)
{
    memset(A->fb[0], 0, 4u * WIDTH);
    draw_spectrum(columns);
    if (peaks_changed)
        draw_peaks();
    const uint8_t last_page = peaks_changed ? 7u : 4u;
    for (uint8_t page = 1u; page <= last_page; page++)
        A->blit_page(page);
    if (A->viewer_update)
        A->viewer_update();
    A->backlight_update();
    s.last_frame = A->cycles_48mhz();
}

static bool continue_scan(void)
{
    const uint8_t key = A->get_key();
    if (key == s.previous_key)
        return true;
    s.previous_key = key;
    if (key == APP_KEY_EXIT)
        return false;
    if (!s.history_count)
        return true;

    if (key == APP_KEY_MENU) {
        const uint32_t frequency = peak_frequency(s.selected);
        if (s.stage_frequency) {
            if (s.gogu->stage_vfo_frequency(frequency))
                return false;
        } else {
            app_beam_channel_t channel;
            A->beam_get(&channel);
            channel.rx_frequency = frequency;
            channel.step_setting = VFO_STEP_5KHZ;
            channel.frequency_reverse = false;
            if (A->vfo_stage(&channel))
                return false;
        }
    } else if (key == APP_KEY_4 || key == APP_KEY_UP) {
        s.selected = s.selected ? s.selected - 1u : s.history_count - 1u;
    } else if (key == APP_KEY_6 || key == APP_KEY_DOWN) {
        s.selected = s.selected + 1u < s.history_count ? s.selected + 1u : 0u;
    } else {
        return true;
    }

    A->backlight_on();
    draw_peaks();
    A->blit_full();
    return true;
}

static bool sweep(void)
{
    uint8_t previous_bin = WIDTH;
    s.peak_count = 0u;
    memset(s.checked, 0, sizeof(s.checked));
    memset(s.confirmed, 0, sizeof(s.confirmed));
    for (uint16_t sample = 0u; sample < SAMPLE_COUNT; sample++) {
        if ((sample & 15u) == 0u) {
            if (!continue_scan())
                return false;
            if (sample && A->cycles_48mhz() - s.last_frame >=
                          DISPLAY_MS * 1000u * CYCLES_PER_US)
                /* The cursor's column may still receive another sample. */
                draw_live_spectrum(previous_bin + 1u, find_peaks(previous_bin));
        }

        const uint32_t frequency = FREQ_FIRST + (uint32_t)sample * SCAN_STEP;
        tune(frequency);
        const uint8_t level = measure();
        const uint8_t bin = (uint8_t)(((uint32_t)sample * (WIDTH - 1u)) /
                                      (SAMPLE_COUNT - 1u));
        /* Collect the strongest reading in each measured column. */
        if (bin != previous_bin || level > s.levels[bin]) {
            s.levels[bin] = level;
            s.first_sample[bin] = sample;
            s.last_sample[bin] = sample;
        } else if (level == s.levels[bin]) {
            s.last_sample[bin] = sample;
        }
        previous_bin = bin;
    }
    find_peaks(WIDTH);
    s.complete_trace = true;
    return true;
}

__attribute__((section(".text.entry"), used))
void app_main(const app_api_t *api)
{
    uint8_t levels[WIDTH];
    uint16_t first_sample[WIDTH];
    uint16_t last_sample[WIDTH];
    s.a = api;
    s.gogu = APP_GoguApi(api);
    if (!s.gogu || !s.gogu->radio_tune || !api->cycles_48mhz || !api->blit_page)
        return;
    s.stage_frequency = s.gogu->level >= 7u &&
        s.gogu->size >= offsetof(gogu_api_t, stage_vfo_frequency) + sizeof(s.gogu->stage_vfo_frequency) &&
        s.gogu->stage_vfo_frequency;
    if (!s.stage_frequency && (!api->beam_get || !api->vfo_stage))
        return;
    s.levels = levels;
    s.first_sample = first_sample;
    s.last_sample = last_sample;
    s.previous_noise_floor = 0u;
    s.complete_trace = false;
    s.selected = 0u;
    s.peak_count = 0u;
    s.history_count = 0u;

    s.gogu->radio_tune(FREQ_FIRST);
    const uint16_t saved_bw = api->bk_read(REG_RX_BW);
    s.scan_ctrl = (uint16_t)(api->bk_read(REG_CTRL) & ~CTRL_AF_DAC);
    api->audio_path(false);
    api->set_af(APP_AF_MUTE);
    api->set_agc(false);
    api->bk_write(REG_RX_BW, SCAN_RX_BW);
    s.previous_key = api->get_key();
    api->backlight_on();
    draw(0u);
    s.last_frame = api->cycles_48mhz();

    while (sweep()) {
        api->battery_sample();
        draw(WIDTH);
        api->backlight_update();
        s.last_frame = api->cycles_48mhz();
    }

    api->set_agc(true);
    api->bk_write(REG_RX_BW, saved_bw);
}
