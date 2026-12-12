#ifndef APRSMSG_INCOMING_H
#define APRSMSG_INCOMING_H

#include "../aprsmsg/aprsmsg_frame.h"

enum { MESSAGE_TEXT = 1, MESSAGE_ACK, MESSAGE_REJ };

typedef struct {
    char from[RECIPIENT_MAX + 1u];
    char id[MSG_ID_MAX + 1u];
    char text[MESSAGE_MAX + 1u];
#ifdef APRSMSG_DIAGNOSTIC
    char to[RECIPIENT_MAX + 1u];
#endif
} incoming_t;

static bool same_text(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static void add_ssid(char *end, uint8_t ssid)
{
    if (ssid) {
        *end++ = '-';
        if (ssid >= 10u) { *end++ = '1'; ssid -= 10u; }
        *end++ = (char)('0' + ssid);
    }
    *end = '\0';
}

/* APRS message IDs may also have a reply-ack suffix after '}'. */
static bool incoming_id(const uint8_t *p, const uint8_t *end, char *id)
{
    uint8_t n = 0;
    for (; p < end && *p != '}'; ++p) {
        if (n == MSG_ID_MAX || !callsign_char(uppercase((char)*p))) return false;
        id[n++] = (char)*p;
    }
    id[n] = '\0';
    return n != 0;
}

/* The demodulator has already checked FCS. Validate the address chain and
 * the UI/PID before looking at APRS, including an iGate third-party wrapper. */
static uint8_t incoming_message(const uint8_t *f, uint16_t length,
                                const char *ours, incoming_t *out)
{
    if (length < 18u || (f[6] & 1u)) return 0;
    const uint8_t *end = f + length - 2u;
    const uint8_t *p = f + 13u;
    for (uint8_t hops = 0; !(*p & 1u); ++hops) {
        if (hops == 8u || end - p <= 7) return 0;
        p += 7;
    }
    if (end - p < 4 || p[1] != 0x03u || p[2] != 0xf0u) return 0;
    p += 3;
    uint8_t n = 0;
    if (*p == '}') {
        ++p;
        while (p < end && callsign_char(uppercase((char)*p))) {
            if (n == 6u) return 0;
            out->from[n++] = uppercase((char)*p++);
        }
        uint8_t ssid = 0;
        if (p < end && *p == '-') {
            ++p;
            if (p == end || *p < '0' || *p > '9') return 0;
            ssid = *p++ - '0';
            if (p < end && *p >= '0' && *p <= '9') ssid = ssid * 10u + *p++ - '0';
        }
        if (!n || ssid > 15u || p == end || *p != '>') return 0;
        add_ssid(out->from + n, ssid);
        while (p < end && *p != ':') ++p;
        if (p == end) return 0;
        ++p;
    } else {
        while (n < 6u && f[7u + n] != (' ' << 1)) {
            const uint8_t c = f[7u + n] >> 1;
            if ((f[7u + n] & 1u) || !callsign_char((char)c)) return 0;
            out->from[n++] = (char)c;
        }
        if (!n) return 0;
        add_ssid(out->from + n, (f[13] >> 1) & 15u);
    }
    if (end - p < 12 || p[0] != ':' || p[10] != ':') return 0;
#ifdef APRSMSG_DIAGNOSTIC
    if (!ours) {
        uint8_t end_address = RECIPIENT_MAX;
        while (end_address && p[end_address] == ' ') --end_address;
        for (uint8_t i = 0; i < end_address; ++i) out->to[i] = uppercase((char)p[i + 1u]);
        out->to[end_address] = '\0';
    } else
#endif
    {
        for (uint8_t i = 1; i <= RECIPIENT_MAX; ++i) {
            const char expected = *ours ? *ours++ : ' ';
            if (uppercase((char)p[i]) != expected) return 0;
        }
    }
    p += 11;
    while (end > p && end[-1] == ' ') --end;
    out->id[0] = '\0';
    if (end - p > 3) {
        const bool ack = p[0] == 'a' && p[1] == 'c' && p[2] == 'k';
        const bool rej = p[0] == 'r' && p[1] == 'e' && p[2] == 'j';
        if ((ack || rej) && incoming_id(p + 3, end, out->id))
            return ack ? MESSAGE_ACK : MESSAGE_REJ;
        out->id[0] = '\0';
    }
    n = 0;
    for (; p < end && *p != '{'; ++p) {
        if (n == MESSAGE_MAX) return 0;
        out->text[n++] = *p >= ' ' && *p <= '~' ? (char)*p : '?';
    }
    if (!n) return 0;
    out->text[n] = '\0';
    if (p < end && !incoming_id(p + 1, end, out->id)) out->id[0] = '\0';
    return MESSAGE_TEXT;
}

#endif
