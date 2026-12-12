#ifndef APRSMSG_FRAME_H
#define APRSMSG_FRAME_H

#include <stdbool.h>
#include <stdint.h>

#define MESSAGE_MAX 67u
#define RECIPIENT_MAX 9u
#define MSG_ID_MAX 5u
#define FRAME_MAX (7u * 4u + 2u + 11u + MESSAGE_MAX + 1u + MSG_ID_MAX + 2u)
#define MESSAGE_RX_NAME "APRS MSG RX"
#define MESSAGE_TX_NAME "APRS MSG TX"

typedef struct {
    char peer[RECIPIENT_MAX + 1u];
    char id[MSG_ID_MAX + 1u];
} message_receipt_t;

static char uppercase(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool callsign_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

/* Parse and normalize the APRS addressee, independently of the AX.25 tocall. */
static bool recipient_address(const char *input, char out[RECIPIENT_MAX + 1u])
{
    uint8_t n = 0;
    while (callsign_char(uppercase(*input))) {
        if (n == 6u) return false;
        out[n++] = uppercase(*input++);
    }
    if (!n) return false;
    if (*input == '-') {
        uint8_t ssid = 0;
        uint8_t digits = 0;
        ++input;
        while (*input >= '0' && *input <= '9') {
            if (++digits > 2u) return false;
            ssid = (uint8_t)(ssid * 10u + (uint8_t)(*input++ - '0'));
        }
        if (!digits || ssid > 15u) return false;
        if (ssid) {
            out[n++] = '-';
            if (ssid >= 10u) { out[n++] = '1'; ssid -= 10u; }
            out[n++] = (char)('0' + ssid);
        }
    }
    out[n] = '\0';
    return *input == '\0';
}

static uint8_t *ax25_address(uint8_t *out, const char *call, uint8_t ssid)
{
    for (uint8_t i = 0; i < 6u; ++i) {
        const char c = *call ? *call++ : ' ';
        *out++ = (uint8_t)c << 1;
    }
    *out++ = (uint8_t)(0x60u | (ssid << 1));
    return out;
}

__attribute__((noinline))
static uint16_t ax25_crc_byte(uint16_t crc, uint8_t value)
{
    crc ^= value;
    for (uint8_t bit = 0; bit < 8u; ++bit)
        crc = (uint16_t)((crc >> 1) ^ ((crc & 1u) ? 0x8408u : 0u));
    return crc;
}

static uint8_t addressed_frame(uint8_t frame[FRAME_MAX], const char *source,
                               uint8_t route, const char *address, const char *text,
                               uint8_t length, const char *id)
{
    uint8_t *out = ax25_address(frame, "APZK5", 0);
    out = ax25_address(out, source, route & 15u);
    const uint8_t path = route >> 4;
    if (path == 3u) out = ax25_address(out, "ARISS", 0);
    else {
        if (path >= 1u) out = ax25_address(out, "WIDE1", 1);
        if (path == 2u) out = ax25_address(out, "WIDE2", 1);
    }
    out[-1] |= 1u;
    *out++ = 0x03u;
    *out++ = 0xf0u;
    *out++ = ':';
    const char *addressee = address;
    for (uint8_t i = 0; i < RECIPIENT_MAX; ++i)
        *out++ = *addressee ? (uint8_t)*addressee++ : ' ';
    *out++ = ':';
    for (uint8_t i = 0; i < length; ++i) *out++ = (uint8_t)text[i];
    if (id && *id) {
        *out++ = '{';
        while (*id) *out++ = (uint8_t)*id++;
    }

    uint16_t crc = 0xffffu;
    for (const uint8_t *p = frame; p != out; ++p) crc = ax25_crc_byte(crc, *p);
    crc ^= 0xffffu;
    *out++ = (uint8_t)crc;
    *out++ = (uint8_t)(crc >> 8);
    return (uint8_t)(out - frame);
}

static inline uint8_t message_frame(uint8_t frame[FRAME_MAX], const char *source,
                                    uint8_t route, const char *to, const char *text,
                                    const char *id)
{
    uint8_t call_len = 0;
    while (call_len < 6u && callsign_char(source[call_len])) ++call_len;
    if (!call_len || source[call_len] || (route >> 4) > 3u) return 0;
    char address[RECIPIENT_MAX + 1u];
    if (!recipient_address(to, address)) return 0;
    uint8_t length = 0;
    bool visible = false;
    while (text[length]) {
        const char c = text[length];
        if (length == MESSAGE_MAX || c < ' ' || c > '~' || c == '{' || c == '|') return 0;
        visible |= c != ' ';
        ++length;
    }
    if (!visible) return 0;
    if (id) for (uint8_t i = 0; id[i]; ++i)
        if (i == MSG_ID_MAX || !callsign_char(uppercase(id[i]))) return 0;
    return addressed_frame(frame, source, route, address, text, length, id);
}

#endif
