/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <stdio.h>

#define APRSMSG_HOST_TEST 1
#define app_main diagnostic_app_main
#include "../aprsmsgrx/aprsmsgrx_diag.c"
#undef app_main

static uint32_t samples;
static uint32_t tuned;
static uint32_t milliseconds(void) { return samples * 10u / 96u; }

static void set_radio(uint32_t frequency, uint8_t power)
{
    assert(power == APP_APRS_POWER_LOW3);
    tuned = frequency;
}
static uint32_t vfo_frequency(void) { return 14480000u; }
static bool restore_vfo(uint16_t freq, uint8_t band, bool scanning)
{
    assert(freq == 0u && band == 0u && scanning);
    tuned = vfo_frequency();
    return false;
}
static uint16_t bk_read(uint8_t reg)
{
    assert(reg == 0x38u || reg == 0x39u);
    return reg == 0x38u ? (uint16_t)tuned : (uint16_t)(tuned >> 16);
}
static void cfg_load(uint8_t *profile, uint8_t length)
{
    assert(length == APRS_PROFILE_LEN);
    memset(profile, 0, length);
    memcpy(profile, "APC7", 4u);
    profile[APRS_PROFILE_ROUTE] = 0x23u;
    profile[APRS_PROFILE_CALL_LEN] = 6u;
    memcpy(profile + APRS_PROFILE_CALL, "TA2XYZ", 6u);
    uint32_t khz = 144880u;
    for (uint8_t i = 0; i < 4u; ++i, khz >>= 8)
        profile[APRS_PROFILE_FREQ_KHZ + i] = (uint8_t)khz;
    profile[APRS_PROFILE_POWER] = APP_APRS_POWER_LOW3;
}

int main(void)
{
    const app_api_t api = { .ticks_ms = milliseconds, .cfg_load = cfg_load, .bk_read = bk_read,
                            .rx_freq = vfo_frequency };
    const gogu_api_t gogu = { .radio_tune_power = set_radio, .fm_radio_service = restore_vfo };
    diagnostic_t d = { .api = &api, .gogu = &gogu };
    assert(load_profile(&d));
    tune(&d);
    assert(d.tuned && d.hw_freq == 14488000u && tuned == d.hw_freq);
    d.use_vfo = true;
    tune(&d);
    assert(d.tuned && d.hw_freq == 14480000u && tuned == d.hw_freq);
    d.use_vfo = false;
    tune(&d);
    assert(d.tuned && d.hw_freq == 14488000u && tuned == d.hw_freq);
    assert(!strcmp(d.own, "TA2XYZ-3"));
    dem_t dem;
    sl_t sl[3] = { { .wa = 2, .wb = 3 }, { .wa = 1, .wb = 1 }, { .wa = 3, .wb = 2 } };
    assert(fread(&dem, sizeof(dem), 1u, stdin) == 1u);
    uint8_t input[2];
    while (fread(input, sizeof(input), 1u, stdin) == 1u) {
        int32_t mark, space;
        ++samples;
        front(&dem, input[0] | (input[1] << 8), &mark, &space);
        for (uint8_t i = 0; i < 3u; ++i) {
            slice(&sl[i], mark, space);
            if (!sl[i].ready_len) continue;
            observe(&d, sl[i].buf, sl[i].ready_len);
            sl[i].ready_len = 0;
        }
    }
    assert(d.fcs == 5u && d.messages == 5u && d.mine == 4u);
    assert(!strcmp(d.target, "TA2XYZ-3") && d.last_type == MESSAGE_TEXT);
    return 0;
}
