/* Bell 202 timing and TX sequencing adapted from the APRS TX overlay.
 * Original code copyright 2026 Armel F4HWN (https://github.com/armel).
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef APRSMSG_RADIO_H
#define APRSMSG_RADIO_H

#include "../app_api.h"
#include <stddef.h>

#define BIT_CYCLES (48000000u / 1200u)

typedef struct {
    const app_api_t *api;
    uint32_t next;
    uint8_t ones;
    bool space;
} afsk_t;

/* GCC emits this for zero-initialized local buffers in freestanding builds. */
#ifndef APRSMSG_HOST_TEST
__attribute__((used, externally_visible))
void *memset(void *dst, int value, size_t length)
{
    uint8_t *bytes = dst;
    while (length) bytes[--length] = (uint8_t)value;
    return dst;
}
__attribute__((used, externally_visible))
void *memcpy(void *dst, const void *src, size_t length)
{
    uint8_t *to = dst;
    const uint8_t *from = src;
    while (length) { --length; to[length] = from[length]; }
    return dst;
}
#endif

static void tx_wait(afsk_t *tx)
{
    while ((int32_t)(tx->api->cycles_48mhz() - tx->next) < 0) {}
}

static void tx_bit(afsk_t *tx, bool bit)
{
    tx_wait(tx);
    if (!bit) {
        tx->space = !tx->space;
        tx->api->bk_write(0x71u, tx->space ? 22714u : 12389u);
    }
    tx->next += BIT_CYCLES;
}

static void tx_byte(afsk_t *tx, uint8_t value, bool stuff)
{
    for (uint8_t i = 0; i < 8u; ++i, value >>= 1) {
        const bool bit = value & 1u;
        tx_bit(tx, bit);
        if (!stuff) continue;
        if (!bit) tx->ones = 0;
        else if (++tx->ones == 5u) {
            tx_bit(tx, false);
            tx->ones = 0;
        }
    }
}

static void transmit(const app_api_t *api, const uint8_t *frame, uint8_t length)
{
    api->tx_set_params();
    api->bk_write(0x51u, 0);             /* CTCSS/DCS off during data */
    api->tx_tone(1200u);
    api->bk_write(0x71u, 12389u);
    api->bk_write(0x70u, 0x8000u | (66u << 8));
    afsk_t tx = { .api = api, .next = api->cycles_48mhz() + BIT_CYCLES };
    for (uint8_t i = 0; i < 40u; ++i) tx_byte(&tx, 0x7eu, false);
    for (uint8_t i = 0; i < length; ++i) tx_byte(&tx, frame[i], true);
    for (uint8_t i = 0; i < 3u; ++i) tx_byte(&tx, 0x7eu, false);
    tx_wait(&tx);
    api->tx_mute(true);
    api->tx_end();
}

#endif
