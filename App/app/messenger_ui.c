#include <string.h>
#include <stdio.h>
#include "app/messenger_store.h"
#include "app/messenger.h"
#include "app/messenger_rf.h"
#include "app/text_input.h"
#include "app/messenger_packet.h"
#include "driver/st7565.h"
#include "external/printf/printf.h"
#include "font.h"
#include "fw_assets.h"
#include "ui/helper.h"
#include "ui/main.h"
#include "ui/ui.h"
#include "misc.h"
#include "radio.h"
#include "settings.h"

static const char *msg_footer_target(void)
{
    static char label[19];
    const VFO_Info_t *target = gTxVfo;
    label[0] = 'T'; label[1] = 'O'; label[2] = ':';
    if (IS_MR_CHANNEL(target->CHANNEL_SAVE) && target->Name[0] != '\0') {
        memcpy(label + 3u, target->Name, 16u);
    } else {
        UI_FormatFrequency(target->pTX->Frequency, label + 3u);
    }
    return label;
}

extern uint8_t gMsgHomeCursor;
extern uint8_t gMsgCursor;
extern uint8_t gMsgScroll;
extern uint8_t gMsgReadIndex;
extern uint8_t gMsgReadSource;
extern char gMsgComposeBuf[];
extern TEXT_INPUT_Editor_t gMsgEditor;
extern uint8_t gMsgScreen;

extern uint8_t gMsgRangeCount;
extern uint8_t gMsgRangeScroll;
extern uint8_t gMsgRangeStatus;
extern uint8_t gMsgTxLockNoticeTicks;

enum { MSG_SCREEN_HOME = 0, MSG_SCREEN_INBOX, MSG_SCREEN_OUTBOX, MSG_SCREEN_DRAFTS, MSG_SCREEN_COMPOSE, MSG_SCREEN_READ, MSG_SCREEN_RANGE, MSG_SCREEN_RANGE_MENU, MSG_SCREEN_RANGE_AUTO };

/* Seven-pixel small text centred between the shared y=9/y=46 separators. */
#define MSG_EMPTY_TEXT_Y 25u

/* HEARD row columns. Normal ID text occupies x=0..40; the remaining values
 * use the baseline-aligned 3x5 font. The fixed gaps keep all fields separate
 * even for a six-character ID and -128 dBm. */
enum {
    HEARD_ID_X      = 0u,
    HEARD_VOLT_X    = 43u,
    HEARD_RSSI_BAR_X = 60u,
    HEARD_RSSI_X    = 80u,
    HEARD_TYPE_X    = 99u,
};


static void format_age(uint16_t seconds, char *buf, uint8_t len)
{
    if (!buf || len == 0u) return;
    if (seconds < 60u) snprintf(buf, len, "NOW");
    else if (seconds < 3600u) snprintf(buf, len, "%um", (unsigned)(seconds / 60u));
    else snprintf(buf, len, "%uh", (unsigned)(seconds / 3600u));
}

static const char *packet_type_short(uint8_t type)
{
    switch (type) {
        case MSG_PKT_TYPE_TEXT: return "MSG";
        case MSG_PKT_TYPE_ACK:  return "ACK";
        case MSG_PKT_TYPE_PING: return "PNG";
        case MSG_PKT_TYPE_PONG: return "PON";
        default: return "---";
    }
}

static const char *tx_block_reason_text(void)
{
    switch (MSG_RF_LastSendBlockReason()) {
        case MSG_RF_BLOCK_NO_FSK:       return "NO FSK SELECTED";
        case MSG_RF_BLOCK_TX_FREQUENCY: return "TX FREQ BLOCKED";
        case MSG_RF_BLOCK_MODULATION:   return "FM MODE REQUIRED";
        case MSG_RF_BLOCK_CONFIG:       return "CONFIG IN PROGRESS";
        case MSG_RF_BLOCK_BATTERY:      return "BATTERY BLOCK";
        default:                        return "FSK NOT ALLOWED";
    }
}

static void draw_title(const char *s)
{
    UI_DisplayClear();
    UI_GOGU_DrawHeader(s, NULL);
}

static void msg_set_pixel(uint8_t x, uint8_t y, bool on)
{
    if (x >= 128U || y >= 64U) return;
    uint8_t mask = (uint8_t)(1U << (y & 7U));
    if (on) gFrameBuffer[y >> 3][x] |= mask;
    else    gFrameBuffer[y >> 3][x] &= (uint8_t)~mask;
}

static void msg_fill_rect(uint8_t x0, uint8_t y0, uint8_t x1, uint8_t y1, bool on)
{
    if (x1 > 127U) x1 = 127U;
    if (y1 > 63U) y1 = 63U;
    for (uint8_t y = y0; y <= y1; y++) {
        for (uint8_t x = x0; x <= x1; x++) msg_set_pixel(x, y, on);
    }
}

static uint8_t range_rssi_bars(int8_t rssi)
{
    /* Same visual scale as the UV-K5 GOGUFW Messenger UI. */
    if (rssi > -75)  return 5u;
    if (rssi > -88)  return 4u;
    if (rssi > -100) return 3u;
    if (rssi > -112) return 2u;
    if (rssi > -124) return 1u;
    return 0u;
}

static void draw_rssi_bars(uint8_t x, uint8_t y, int8_t rssi)
{
    uint8_t bars = range_rssi_bars(rssi);
    if (bars > 5u) bars = 5u;

    /* UV-K5-style five-step bar: inactive bars remain visible as a small
     * baseline tick, active bars are filled vertical columns. */
    for (uint8_t i = 0u; i < 5u; i++) {
        const uint8_t h = (uint8_t)(2u + i);
        const uint8_t bx = (uint8_t)(x + i * 4u);
        const uint8_t base = (uint8_t)(y + 6u);
        const uint8_t y0 = (uint8_t)(base - h);
        if (i < bars) msg_fill_rect(bx, y0, (uint8_t)(bx + 2u), base, true);
        else UI_DrawLineBuffer(gFrameBuffer, bx, base, (uint8_t)(bx + 2u), base, 1);
    }
}

static void msg_draw_small_at_y(const char *s, uint8_t x, uint8_t y, bool inverted)
{
    UI_GOGU_PrintSmallAtY(s, x, y, false);
    if (inverted)
        UI_GOGU_InvertBand(y > 0u ? (uint8_t)(y - 1u) : y, 9u);
}

/* UI_GOGU_PrintSmallAtY uses a six-pixel glyph followed by one blank column.
 * Starting at 128 - 7*n therefore puts the last glyph column at x=126 and
 * leaves exactly the requested one-pixel blank margin at x=127. */
static uint8_t msg_small_right_x(const char *s)
{
    const uint8_t width = (uint8_t)(strlen(s) * (FONT_SMALL_WIDTH + 1u));
    return width >= 128u ? 0u : (uint8_t)(128u - width);
}

static void print_line_y(const char *s, uint8_t y, bool sel)
{
    char safe[19];
    strncpy(safe, s, sizeof(safe) - 1U);
    safe[sizeof(safe) - 1U] = 0;
    msg_draw_small_at_y(safe, 1, y, sel);
}

static void print_wrapped_small_y(const char *s, uint8_t y, uint8_t max_lines)
{
    char linebuf[18];
    uint8_t line = 0;
    while (*s && line < max_lines) {
        uint8_t n = 0;
        while (s[n] && n < 17U) {
            linebuf[n] = s[n];
            n++;
        }
        linebuf[n] = 0;
        msg_draw_small_at_y(linebuf, 0, (uint8_t)(y + (line * 8U)), false);
        s += n;
        line++;
    }
}


/* Home artwork is data, not executable drawing code. Keeping it in the
 * per-firmware external asset pack preserves the GOGU icons and recovers
 * internal flash without turning Messenger into an overlay application. */
static const uint32_t home_icons[4][34] FW_ASSET = {
    {0x00000000u,0x00000000u,0x003ffff0u,0x00300050u,0x00280090u,0x00280090u,0x00240110u,0x00220110u,0x00210210u,0x00210410u,0x00208410u,0x00204810u,0x00205010u,0x00203010u,0x00202010u,0x00202010u,0x00204010u,0x00204010u,0x00202010u,0x00202010u,0x00203010u,0x00205010u,0x00204810u,0x00208410u,0x00210410u,0x00210210u,0x00220110u,0x00240110u,0x00280090u,0x00280090u,0x00300050u,0x003ffff0u,0x00000000u,0x00000000u},
    {0x00000000u,0x00000000u,0x00000000u,0x00000000u,0x04000000u,0x02000000u,0x01800000u,0x01e00000u,0x00e00000u,0x00f00000u,0x00380000u,0x001c0000u,0x000e0000u,0x08070000u,0x08038000u,0x0801c000u,0x0800e000u,0x08007000u,0x08003800u,0x08001c00u,0x08000e00u,0x08000700u,0x08000380u,0x080001c0u,0x080000e0u,0x08000078u,0x0800003cu,0x0800005au,0x08000022u,0x08000011u,0x08000012u,0x0800000au,0x08000004u,0x00000000u},
    {0x00000000u,0x00000000u,0x00000000u,0x00000000u,0x00000000u,0x00000000u,0x08000000u,0x08000000u,0x08000000u,0x08000200u,0x08000300u,0x08000380u,0x080003c0u,0x080003e0u,0x08fffff0u,0x08fffff8u,0x08fffffcu,0x08fffffeu,0x08fffffcu,0x08fffff8u,0x08fffff0u,0x080003e0u,0x080003c0u,0x08000380u,0x08000300u,0x08000200u,0x08000000u,0x08000000u,0x08000000u,0x00000000u,0x00000000u,0x00000000u,0x00000000u,0x00000000u},
    {0x03fffffcu,0x02000004u,0x02000004u,0x02000004u,0x02000fe4u,0x02000824u,0x03ff0824u,0x03010824u,0x03010824u,0x03290824u,0x03290824u,0x03290824u,0x03290824u,0x03290824u,0x03290824u,0x03290824u,0x03290824u,0x03290be4u,0x03290be4u,0x03290be4u,0x03290be4u,0x03290824u,0x03290824u,0x03290fe4u,0x03290004u,0x03010004u,0x03010004u,0x03ff0004u,0x02000004u,0x02000004u,0x02000008u,0x02000010u,0x02000020u,0x03ffffc0u},
};

static void draw_home_icon(uint8_t idx)
{
    uint32_t columns[34];
    FW_ASSETS_Read(home_icons[idx & 3u], columns, sizeof(columns));
    for (uint8_t x = 0u; x < 34u; x++)
        for (uint8_t y = 0u; y < 28u; y++)
            if (columns[x] & ((uint32_t)1u << y))
                msg_set_pixel((uint8_t)(86u + x), (uint8_t)(13u + y), true);
}

static void draw_home(void)
{
    static const char *items[] = { "INBOX", "COMPOSE", "SENT", "DRAFTS" };
    draw_title("MESSENGER");
    UI_GOGU_DrawDottedSeparator(UI_GOGU_TOP_SEPARATOR_Y);
    for (uint8_t i = 0; i < 4; i++) {
        print_line_y(items[i], UI_GOGU_CONTENT_ROW_Y(i), false);
        if (gMsgHomeCursor == i)
            UI_GOGU_InvertArea(0u, 63u, (uint8_t)(UI_GOGU_CONTENT_ROW_Y(i) - 1u), 9u);
    }
    draw_home_icon(gMsgHomeCursor);

    UI_GOGU_DrawFooter("SELECT", NULL, "EXIT");
}

static void current_list_info(uint8_t *count, const char **title)
{
    if (gMsgScreen == MSG_SCREEN_INBOX) { *count = MSG_STORE_CountInbox(); *title = "INBOX"; return; }
    if (gMsgScreen == MSG_SCREEN_OUTBOX) { *count = MSG_STORE_CountOutbox(); *title = "SENT"; return; }
    *count = MSG_DRAFT_CAPACITY;
    *title = "DRAFTS";
}

static void draw_list(void)
{
    uint8_t count; const char *title;
    current_list_info(&count, &title);
    char buf[24];
    snprintf(buf, sizeof(buf), "%u/%u", count ? (gMsgCursor + 1) : 0, count);
    UI_DisplayClear();
    UI_GOGU_DrawHeader(title, buf);
    UI_GOGU_DrawDottedSeparator(UI_GOGU_TOP_SEPARATOR_Y);
    if (!count) {
        if (gMsgScreen == MSG_SCREEN_DRAFTS)
            msg_draw_small_at_y("EMPTY", 47u, MSG_EMPTY_TEXT_Y, false);
        else
            msg_draw_small_at_y("NO MESSAGE", 29u, MSG_EMPTY_TEXT_Y, false);
        UI_GOGU_DrawFooter(gMsgScreen == MSG_SCREEN_DRAFTS ? "EDIT" : "READ",
                           gMsgScreen == MSG_SCREEN_DRAFTS ? NULL : "F:DEL", "EXIT");
        return;
    }
    for (uint8_t row = 0; row < UI_GOGU_CONTENT_ROWS; row++) {
        uint8_t idx = gMsgScroll + row;
        char age[5] = { 0 };
        if (idx >= count) break;
        if (gMsgScreen == MSG_SCREEN_DRAFTS) {
            char draft[MSG_TEXT_LEN + 1];
            MSG_STORE_GetDraft(idx, draft);
            snprintf(buf, sizeof(buf), "%u %.18s", idx + 1, draft);
        }
        else if (gMsgScreen == MSG_SCREEN_OUTBOX) {
            MSG_OutboxMessage_t message;
            if (!MSG_STORE_GetOutbox(idx, &message)) break;
            char st = '?';
            format_age(message.age_seconds, age, sizeof(age));
            if (message.status == MSG_STATUS_ACKED) st = '+';
            else if (message.status == MSG_STATUS_FAILED) st = 'x';
            buf[0] = st;
            buf[1] = ' ';
            uint8_t n = 0u;
            while (n < sizeof(buf) - 3u && message.text[n]) {
                buf[2u + n] = message.text[n];
                ++n;
            }
            buf[2u + n] = '\0';
        } else {
            MSG_InboxMessage_t message;
            if (!MSG_STORE_GetInbox(idx, &message)) break;
            format_age(message.age_seconds, age, sizeof(age));
            memset(buf, 0, sizeof(buf));
            buf[0] = message.unread ? '*' : ' ';
            uint8_t pos = 1u;
            while (pos < 7u && message.from[pos - 1u]) {
                buf[pos] = message.from[pos - 1u];
                ++pos;
            }
            while (pos < 8u) buf[pos++] = ' ';
            for (uint8_t j = 0u; pos < sizeof(buf) - 1u && message.text[j]; j++)
                buf[pos++] = message.text[j];
            buf[pos] = '\0';
        }
        const uint8_t y = UI_GOGU_CONTENT_ROW_Y(row);
        if (age[0]) {
            const uint8_t age_x = msg_small_right_x(age);
            const uint8_t max_chars = age_x > 2u ? (uint8_t)((age_x - 2u) / (FONT_SMALL_WIDTH + 1u)) : 0u;
            if (max_chars < sizeof(buf))
                buf[max_chars] = '\0';
        }
        msg_draw_small_at_y(buf, 1u, y, false);
        if (age[0]) {
            msg_draw_small_at_y(age, msg_small_right_x(age), y, false);
        }
        if (idx == gMsgCursor)
            UI_GOGU_InvertBand(y > 0u ? (uint8_t)(y - 1u) : y, 9u);
    }
    UI_GOGU_DrawFooter(gMsgScreen == MSG_SCREEN_DRAFTS ? "EDIT" : "READ",
                       gMsgScreen == MSG_SCREEN_DRAFTS ? NULL : "F:DEL", "EXIT");
}

static void draw_read(void)
{
    const bool sent = gMsgReadSource == MSG_SCREEN_OUTBOX;
    MSG_OutboxMessage_t outbox_record;
    MSG_InboxMessage_t inbox_record;
    const MSG_OutboxMessage_t *outbox = sent && MSG_STORE_GetOutbox(gMsgReadIndex, &outbox_record) ? &outbox_record : 0;
    const MSG_InboxMessage_t *inbox = !sent && MSG_STORE_GetInbox(gMsgReadIndex, &inbox_record) ? &inbox_record : 0;
    if ((!outbox && sent) || (!inbox && !sent)) return;
    const char *text = sent ? outbox->text : inbox->text;
    char buf[32];
    {
        uint8_t total = sent ? MSG_STORE_CountOutbox() : MSG_STORE_CountInbox();
        snprintf(buf, sizeof(buf), "%u/%u", total ? (uint8_t)(gMsgReadIndex + 1U) : 0U, total);
        UI_DisplayClear();
        UI_GOGU_DrawHeader(sent ? "SENT" : "READ", buf);
    }

    char age[5];
    format_age(sent ? outbox->age_seconds : inbox->age_seconds, age, sizeof(age));
    if (sent) {
        char st = '?';
        if (outbox->status == MSG_STATUS_ACKED) st = '+';
        else if (outbox->status == MSG_STATUS_FAILED) st = 'x';

        const char stbuf[2] = { st, 0 };
        UI_GOGU_PrintSmallAtY(stbuf, 1u, 1u, false);
        snprintf(buf, sizeof(buf), "TO:%s", outbox->to);
    } else {
        snprintf(buf, sizeof(buf), "FROM:%s", inbox->from);
    }

    UI_GOGU_DrawDottedSeparator(UI_GOGU_TOP_SEPARATOR_Y);
    GUI_DisplaySmallest(buf, 0u, 12u, false, true);
    {
        const uint8_t age_width = (uint8_t)(strlen(age) * 4u);
        GUI_DisplaySmallest(age, age_width >= 128u ? 0u : (uint8_t)(128u - age_width),
                            12u, false, true);
    }
    if (sent && outbox->ack_count > 0u) {
        print_wrapped_small_y(text, 20, 2);
        char ackbuf[32];
        uint8_t pos = 0u;
        pos += (uint8_t)snprintf(ackbuf + pos, sizeof(ackbuf) - pos, "ACK:");
        for (uint8_t i = 0u; i < outbox->ack_count && i < MSG_ACK_SOURCE_MAX && pos < sizeof(ackbuf); i++) {
            pos += (uint8_t)snprintf(ackbuf + pos, sizeof(ackbuf) - pos, "%s%.*s", i ? " " : "", MSG_ACK_ID_LEN, outbox->ack_from[i]);
        }
        GUI_DisplaySmallest(ackbuf, 0, 40, false, true);
    } else {
        print_wrapped_small_y(text, 20, 3);
    }
    UI_GOGU_DrawFooter(sent ? "RESEND" : "REPLY", msg_footer_target(), "EXIT");
}

static void draw_compose(void)
{
    UI_GOGU_TextEditorCursor = TEXT_INPUT_GetDisplayCursor(&gMsgEditor);
    UI_GOGU_DrawTextEditor("COMPOSE", gMsgComposeBuf, MSG_TEXT_LEN, "SEND",
                           (gMsgEditor.mode == 2U) ? "123" : (gMsgEditor.upper ? "ABC" : "abc"),
                           true, msg_footer_target());
}

static uint8_t range_window_start(uint8_t count, uint8_t cursor)
{
    if (count <= UI_GOGU_CONTENT_ROWS || cursor < 2u)
        return 0u;
    if (cursor + 1u >= count)
        return (uint8_t)(count - UI_GOGU_CONTENT_ROWS);
    return (uint8_t)(cursor - 1u);
}

static void draw_range(void)
{
    char buf[28];
    const uint8_t count = gMsgRangeCount;

    if (count == 0u)
        gMsgRangeScroll = 0u;
    else if (gMsgRangeScroll >= count)
        gMsgRangeScroll = (uint8_t)(count - 1u);

    snprintf(buf, sizeof(buf), "%u/%u", count ? (uint8_t)(gMsgRangeScroll + 1u) : 0u, count);
    UI_DisplayClear();
    UI_GOGU_DrawHeader("HEARD", buf);
    if (gMsgRangeStatus == 1u)
        GUI_DisplaySmallest("WAIT", 1u, 2u, false, true);
    UI_GOGU_DrawDottedSeparator(UI_GOGU_TOP_SEPARATOR_Y);

    if (count == 0u)
        msg_draw_small_at_y("NO HEARD", 36u, MSG_EMPTY_TEXT_Y, false);
    else {
        const uint8_t first = range_window_start(count, gMsgRangeScroll);
        for (uint8_t row = 0u; row < UI_GOGU_CONTENT_ROWS; row++) {
            const uint8_t position = (uint8_t)(first + row);
            if (position >= count)
                break;
            const uint8_t idx = position;
            const uint8_t y = UI_GOGU_CONTENT_ROW_Y(row);
            const uint8_t tiny_y = (uint8_t)(y + 1u); // align 3x5 text to the ID baseline

            msg_draw_small_at_y(gMsgRangeFound[idx].callsign, HEARD_ID_X, y, false);

            if (gMsgRangeFound[idx].battery_cv != 0u) {
                snprintf(buf, sizeof(buf), "%u.%uV",
                         (unsigned)(gMsgRangeFound[idx].battery_cv / 100u),
                         (unsigned)((gMsgRangeFound[idx].battery_cv / 10u) % 10u));
                GUI_DisplaySmallest(buf, HEARD_VOLT_X, tiny_y, false, true);
            }

            draw_rssi_bars(HEARD_RSSI_BAR_X, y, gMsgRangeFound[idx].rssi);
            snprintf(buf, sizeof(buf), "%d", (int)gMsgRangeFound[idx].rssi);
            GUI_DisplaySmallest(buf, HEARD_RSSI_X, tiny_y, false, true);
            GUI_DisplaySmallest(packet_type_short(gMsgRangeFound[idx].packet_type), HEARD_TYPE_X, tiny_y, false, true);

            char age[5];
            format_age(gMsgRangeFound[idx].age_seconds, age, sizeof(age));
            const uint8_t age_width = (uint8_t)(strlen(age) * 4u);
            GUI_DisplaySmallest(age,
                                age_width >= 128u ? 0u : (uint8_t)(128u - age_width),
                                tiny_y, false, true);

            if (position == gMsgRangeScroll)
                UI_GOGU_InvertBand((uint8_t)(y - 1u), 9u);
        }
    }

    UI_GOGU_DrawFooter("MENU", msg_footer_target(), "EXIT");
}

static void draw_range_menu(void)
{
    const char *items[] = { "SEND PING", "AUTO CHECK" };
    draw_title("HEARD MENU");
    UI_GOGU_DrawDottedSeparator(UI_GOGU_TOP_SEPARATOR_Y);
    for (uint8_t i = 0u; i < 2u; i++)
        print_line_y(items[i], UI_GOGU_CONTENT_ROW_Y(i + 1u), i == gMsgCursor);
    UI_GOGU_DrawFooter("SELECT", NULL, "EXIT");
}

static void draw_range_auto(void)
{
    const char *items[] = { "OFF", "30 SECONDS", "1 MINUTE", "5 MINUTES", "10 MINUTES" };
    draw_title("AUTO CHECK");
    UI_GOGU_DrawDottedSeparator(UI_GOGU_TOP_SEPARATOR_Y);
    for (uint8_t i = 0u; i < 5u; i++) {
        const uint8_t y = (uint8_t)(11u + i * 7u);
        GUI_DisplaySmallest(items[i], 2u, y, false, true);
        if (i == gMsgCursor)
            UI_GOGU_InvertBand(y > 0u ? (uint8_t)(y - 1u) : y, 7u);
    }
    UI_GOGU_DrawFooter("SELECT", NULL, "EXIT");
}

void UI_DisplayMessenger(void)
{
#ifdef ENABLE_FEAT_F4HWN_ACTION_PICKER
    if (UI_DisplayActionPicker())
        return;
#endif

    switch (gMsgScreen) {
        case MSG_SCREEN_HOME: draw_home(); break;
        case MSG_SCREEN_INBOX:
        case MSG_SCREEN_OUTBOX:
        case MSG_SCREEN_DRAFTS: draw_list(); break;
        case MSG_SCREEN_READ: draw_read(); break;
        case MSG_SCREEN_COMPOSE: draw_compose(); break;
        case MSG_SCREEN_RANGE: draw_range(); break;
        case MSG_SCREEN_RANGE_MENU: draw_range_menu(); break;
        case MSG_SCREEN_RANGE_AUTO: draw_range_auto(); break;
        default: draw_home(); break;
    }

    if (gMsgTxLockNoticeTicks > 0u) {
        /* Floating modal: retain the current screen and cover only its centre. */
        UI_GOGU_DrawFloatingPopup("TX BLOCKED", tx_block_reason_text());
    }

    ST7565_BlitFullScreen();
}
