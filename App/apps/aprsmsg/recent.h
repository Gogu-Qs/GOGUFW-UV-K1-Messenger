/* SPDX-License-Identifier: Apache-2.0 */
#ifndef APRSMSG_RECENT_H
#define APRSMSG_RECENT_H

#define RECENT_COUNT 3u
#define RECENT_VERSION 0x51u

/* Six base-37 digits fit in 32 bits. Use one more byte for the SSID. */
typedef struct {
    uint8_t version;
    uint8_t entry[RECENT_COUNT][5];
} recent_t;

_Static_assert(sizeof(recent_t) == 16u, "local app config size");

static bool recent_call(const app_api_t *api, const uint8_t entry[5], char call[RECIPIENT_MAX + 1u])
{
    uint32_t value = entry[0] | ((uint32_t)entry[1] << 8) |
                     ((uint32_t)entry[2] << 16) | ((uint32_t)entry[3] << 24);
    uint8_t ssid = entry[4];
    uint8_t len = 0;
    while (value && len < 6u) {
        const uint64_t divided = api->uidivmod(value, 37u);
        const uint8_t digit = divided >> 32;
        if (!digit) return false;
        call[len++] = digit <= 26u ? 'A' + digit - 1u : '0' + digit - 27u;
        value = (uint32_t)divided;
    }
    if (!len || value || ssid > 15u) return false;
    if (ssid) {
        call[len++] = '-';
        if (ssid >= 10u) { call[len++] = '1'; ssid -= 10u; }
        call[len++] = '0' + ssid;
    }
    call[len] = '\0';
    return true;
}

static void recent_record(recent_t *recent, const char *call)
{
    const char *end = call;
    while (callsign_char(*end)) ++end;
    const char *p = end;
    uint32_t value = 0;
    while (p != call) {
        --p;
        value = value * 37u + (*p >= 'A' ? *p - 'A' + 1u : *p - '0' + 27u);
    }
    uint8_t ssid = 0;
    if (*end == '-') {
        ssid = end[1] - '0';
        if (end[2]) ssid = ssid * 10u + end[2] - '0';
    }
    const uint8_t packed[] = {value, value >> 8, value >> 16, value >> 24, ssid};
    uint8_t i = 0;
    for (; i < RECENT_COUNT - 1u; ++i)
        if (equal_bytes(recent->entry[i], packed, sizeof(packed))) break;
    while (i) {
        memcpy(recent->entry[i], recent->entry[i - 1u], sizeof(packed));
        --i;
    }
    memcpy(recent->entry[0], packed, sizeof(packed));
}

#endif
