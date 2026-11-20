#include <stddef.h>
#include <string.h>

#include "app/messenger_store.h"
#include "app/messenger_packet.h"
#include "audio.h"
#include "driver/py25q16.h"
#include "misc.h"

/* The vault uses the unused tail of the active, banked F4HWN config area. */
#define BANK_MAGIC 0x474D4235u
#define REC_MAGIC 0x474D5235u
#define BANK_A 0x0000B000u
#define BANK_B 0x0000D000u
#define BANK_SIZE 0x2000u
#define SECTOR_SIZE 0x1000u
#define LEGACY_CFG 0x00012000u
#define REC_INBOX 1u
#define REC_OUTBOX 2u
#define REC_CONFIG 3u
#define REC_DRAFT 4u
#define REC_DELETED 1u

typedef struct __attribute__((packed)) {
    uint8_t msg_rx, msg_ack, msg_beep, msg_led, rng_rsp, reserved;
    uint16_t next_msg_id;
    char callsign[MSG_CALLSIGN_LEN + 1];
    uint8_t call_tone, call_vol;
} ConfigPayload;
typedef struct __attribute__((packed)) {
    uint32_t magic, generation, generation_inv, reserved;
} BankHeader;
typedef struct __attribute__((packed)) {
    uint32_t magic, object_id;
    uint16_t sequence;
    uint8_t kind, flags, length, reserved;
    uint16_t crc;
} RecordHeader;
typedef struct __attribute__((packed)) { uint32_t address; uint16_t age; } MsgIndex;
typedef struct __attribute__((packed)) {
    uint8_t magic, version, msg_rx, callsign_tx, msg_ack, msg_hop, msg_beep,
            msg_led, msg_debug, pad;
    uint16_t next_msg_id;
    char callsign[MSG_CALLSIGN_LEN + 1];
    char drafts[8][MSG_TEXT_LEN + 1];
    uint8_t call_tone, call_vol, rng_rsp;
} LegacyConfig;

#define REC_SIZE(n) ((sizeof(RecordHeader) + (n) + 3u) & ~3u)
_Static_assert(sizeof(RecordHeader) == 16u, "vault record header");
_Static_assert(sizeof(ConfigPayload) <= UINT8_MAX, "vault config record");
_Static_assert(sizeof(BankHeader) + REC_SIZE(sizeof(ConfigPayload)) +
               MSG_DRAFT_CAPACITY * REC_SIZE(MSG_TEXT_LEN + 1u) +
               MSG_INBOX_CAPACITY * REC_SIZE(sizeof(MSG_InboxMessage_t)) +
               MSG_OUTBOX_CAPACITY * REC_SIZE(sizeof(MSG_OutboxMessage_t)) +
               REC_SIZE(sizeof(MSG_OutboxMessage_t)) <= BANK_SIZE,
               "vault live set must leave room for one update");

MSG_Config_t gMessengerConfig;
static ConfigPayload cfg;
static char drafts[MSG_DRAFT_CAPACITY][MSG_TEXT_LEN + 1];
static MsgIndex inbox[MSG_INBOX_CAPACITY], outbox[MSG_OUTBOX_CAPACITY];
static uint8_t inbox_count, outbox_count, draft_mask;
static uint32_t bank_base, bank_gen, write_addr, next_object;
static uint16_t next_seq;
static bool initialized, config_seen;

static uint16_t crc_add(uint16_t crc, const void *data, uint32_t size)
{
    const uint8_t *p = data;
    while (size--) {
        crc ^= (uint16_t)*p++ << 8;
        for (uint8_t i = 0; i < 8u; i++)
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
    }
    return crc;
}
static uint16_t rec_crc(const RecordHeader *h, const void *payload)
{
    uint16_t c = crc_add(0xFFFFu, &h->object_id,
                         offsetof(RecordHeader, crc) - offsetof(RecordHeader, object_id));
    return crc_add(c, payload, h->length);
}
static uint32_t rec_size(uint8_t len) { return REC_SIZE(len); }
static bool newer(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }

static void defaults(void)
{
    static const char *const d[MSG_DRAFT_CAPACITY] = {
        "OK", "NEED HELP", "WHERE ARE YOU?", "ON THE WAY",
        "ARRIVED SAFE", "CALL ME", "NEGATIVE", "BATTERY LOW"
    };
    memset(&cfg, 0, sizeof(cfg));
    memset(drafts, 0, sizeof(drafts));
    cfg.msg_rx = cfg.msg_beep = cfg.msg_led = cfg.rng_rsp = 1u;
    cfg.call_vol = 1u;
    cfg.next_msg_id = 1u;
    strncpy(cfg.callsign, "UVK1", MSG_CALLSIGN_EDIT_LEN);
    for (uint8_t i = 0; i < MSG_DRAFT_CAPACITY; i++) strncpy(drafts[i], d[i], MSG_TEXT_LEN);
}
static void to_runtime(void)
{
    memset(&gMessengerConfig, 0, sizeof(gMessengerConfig));
    gMessengerConfig.msg_rx = cfg.msg_rx; gMessengerConfig.msg_ack = cfg.msg_ack;
    gMessengerConfig.msg_beep = cfg.msg_beep; gMessengerConfig.msg_led = cfg.msg_led;
    gMessengerConfig.rng_rsp = cfg.rng_rsp;
    gMessengerConfig.next_msg_id = cfg.next_msg_id ? cfg.next_msg_id : 1u;
    memcpy(gMessengerConfig.callsign, cfg.callsign, sizeof(gMessengerConfig.callsign));
    gMessengerConfig.callsign[MSG_CALLSIGN_EDIT_LEN] = 0;
}
static void from_runtime(void)
{
    cfg.msg_rx = gMessengerConfig.msg_rx; cfg.msg_ack = gMessengerConfig.msg_ack;
    cfg.msg_beep = gMessengerConfig.msg_beep; cfg.msg_led = gMessengerConfig.msg_led;
    cfg.rng_rsp = gMessengerConfig.rng_rsp; cfg.next_msg_id = gMessengerConfig.next_msg_id;
    memset(cfg.callsign, 0, sizeof(cfg.callsign));
    strncpy(cfg.callsign, gMessengerConfig.callsign, MSG_CALLSIGN_EDIT_LEN);
}
static void load_legacy(void)
{
    LegacyConfig old;
    defaults();
    PY25Q16_ReadBuffer(LEGACY_CFG, &old, sizeof(old));
    if (old.magic != 0x47u) return;
    cfg.msg_rx = old.msg_rx; cfg.msg_ack = old.msg_ack; cfg.msg_beep = old.msg_beep; cfg.msg_led = old.msg_led;
    cfg.rng_rsp = old.rng_rsp <= 1u ? old.rng_rsp : 1u;
    cfg.next_msg_id = old.next_msg_id ? old.next_msg_id : 1u;
    cfg.call_tone = old.call_tone <= 4u ? old.call_tone : 0u;
    cfg.call_vol = old.call_vol <= 1u ? old.call_vol : 1u;
    memcpy(cfg.callsign, old.callsign, sizeof(cfg.callsign));
    for (uint8_t i = 0; i < MSG_DRAFT_CAPACITY; i++) memcpy(drafts[i], old.drafts[i], MSG_TEXT_LEN + 1u);
}
static void erase_bank(uint32_t base)
{
    for (uint32_t o = 0; o < BANK_SIZE; o += SECTOR_SIZE) PY25Q16_SectorErase(base + o);
}
static bool valid_bank(uint32_t base, BankHeader *h)
{
    PY25Q16_ReadBuffer(base, h, sizeof(*h));
    return h->magic == BANK_MAGIC && h->generation_inv == ~h->generation;
}
static bool read_record(uint32_t address, RecordHeader *h, void *payload, uint8_t max)
{
    PY25Q16_ReadBuffer(address, h, sizeof(*h));
    if (h->magic != REC_MAGIC || h->length > max) return false;
    if (h->length) PY25Q16_ReadBuffer(address + sizeof(*h), payload, h->length);
    return h->crc == rec_crc(h, payload);
}
static int find_obj(MsgIndex *idx, uint8_t count, uint32_t object)
{
    RecordHeader h;
    for (uint8_t i = 0; i < count; i++) {
        PY25Q16_ReadBuffer(idx[i].address, &h, sizeof(h));
        if (h.object_id == object) return i;
    }
    return -1;
}
static void remove_idx(MsgIndex *idx, uint8_t *count, uint8_t pos)
{
    if (pos >= *count) return;
    for (uint8_t i = pos; i + 1u < *count; i++) idx[i] = idx[i + 1u];
    --*count;
}
static void index_rec(const RecordHeader *h, uint32_t address)
{
    MsgIndex *idx = h->kind == REC_INBOX ? inbox : outbox;
    uint8_t *count = h->kind == REC_INBOX ? &inbox_count : &outbox_count;
    const uint8_t cap = h->kind == REC_INBOX ? MSG_INBOX_CAPACITY : MSG_OUTBOX_CAPACITY;
    int pos = find_obj(idx, *count, h->object_id);
    if (h->flags & REC_DELETED) { if (pos >= 0) remove_idx(idx, count, (uint8_t)pos); return; }
    if (pos >= 0) { idx[pos].address = address; return; }
    if (*count == cap) --*count;
    for (int i = *count; i > 0; i--) idx[i] = idx[i - 1];
    idx[0].address = address; idx[0].age = 0u; ++*count;
}
static uint32_t write_record(uint32_t address, uint32_t object, uint8_t kind,
                             uint8_t flags, const void *payload, uint8_t len)
{
    RecordHeader h;
    memset(&h, 0xFF, sizeof(h));
    h.object_id = object; h.sequence = next_seq++; h.kind = kind; h.flags = flags;
    h.length = len; h.reserved = 0; h.crc = rec_crc(&h, payload);
    PY25Q16_WriteBuffer(address, &h, sizeof(h), false);
    if (len) PY25Q16_WriteBuffer(address + sizeof(h), payload, len, false);
    const uint32_t magic = REC_MAGIC;
    PY25Q16_WriteBuffer(address, &magic, sizeof(magic), false);
    return address;
}
static void compact(void)
{
    const uint32_t target = bank_base == BANK_A ? BANK_B : BANK_A;
    BankHeader bh = {0xFFFFFFFFu, bank_gen + 1u, ~(bank_gen + 1u), 0xFFFFFFFFu};
    erase_bank(target); PY25Q16_WriteBuffer(target, &bh, sizeof(bh), false);
    uint32_t address = target + sizeof(bh); RecordHeader h; MSG_OutboxMessage_t payload;
    write_record(address, 0u, REC_CONFIG, 0u, &cfg, sizeof(cfg)); address += rec_size(sizeof(cfg));
    for (uint8_t i = 0; i < MSG_DRAFT_CAPACITY; i++) {
        write_record(address, i, REC_DRAFT, 0u, drafts[i], MSG_TEXT_LEN + 1u);
        address += rec_size(MSG_TEXT_LEN + 1u);
    }
    for (int i = (int)inbox_count - 1; i >= 0; i--)
        if (read_record(inbox[i].address, &h, &payload, sizeof(payload))) {
            inbox[i].address = write_record(address, h.object_id, REC_INBOX, 0u, &payload, sizeof(MSG_InboxMessage_t));
            address += rec_size(sizeof(MSG_InboxMessage_t));
        }
    for (int i = (int)outbox_count - 1; i >= 0; i--)
        if (read_record(outbox[i].address, &h, &payload, sizeof(payload))) {
            outbox[i].address = write_record(address, h.object_id, REC_OUTBOX, 0u, &payload, sizeof(MSG_OutboxMessage_t));
            address += rec_size(sizeof(MSG_OutboxMessage_t));
        }
    const uint32_t magic = BANK_MAGIC;
    PY25Q16_WriteBuffer(target, &magic, sizeof(magic), false);
    bank_base = target; bank_gen = bh.generation; write_addr = address;
}
static uint32_t append(uint32_t object, uint8_t kind, uint8_t flags, const void *payload, uint8_t len)
{
    const uint32_t size = rec_size(len);
    if (write_addr + size > bank_base + BANK_SIZE) compact();
    const uint32_t address = write_record(write_addr, object, kind, flags, payload, len);
    write_addr += size;
    return address;
}
static bool valid_kind_length(const RecordHeader *h)
{
    if (h->kind == REC_INBOX) return h->length == 0u || h->length == sizeof(MSG_InboxMessage_t);
    if (h->kind == REC_OUTBOX) return h->length == 0u || h->length == sizeof(MSG_OutboxMessage_t);
    if (h->kind == REC_CONFIG) return h->length == sizeof(ConfigPayload);
    if (h->kind == REC_DRAFT) return h->length == MSG_TEXT_LEN + 1u && h->object_id < MSG_DRAFT_CAPACITY;
    return false;
}
static void scan(void)
{
    uint32_t address = bank_base + sizeof(BankHeader), end = bank_base + BANK_SIZE;
    inbox_count = outbox_count = draft_mask = 0u; config_seen = false; next_object = next_seq = 1u;
    while (address + sizeof(RecordHeader) <= end) {
        RecordHeader h; MSG_OutboxMessage_t payload;
        PY25Q16_ReadBuffer(address, &h, sizeof(h));
        if (h.magic == 0xFFFFFFFFu) break;
        if (!valid_kind_length(&h) || address + rec_size(h.length) > end ||
            !read_record(address, &h, &payload, sizeof(payload))) break;
        if (h.kind == REC_CONFIG) { memcpy(&cfg, &payload, sizeof(cfg)); config_seen = true; }
        else if (h.kind == REC_DRAFT) { memcpy(drafts[h.object_id], &payload, MSG_TEXT_LEN + 1u); draft_mask |= (uint8_t)(1u << h.object_id); }
        else { index_rec(&h, address); if (h.object_id >= next_object) next_object = h.object_id + 1u; }
        if ((uint16_t)(h.sequence + 1u) > next_seq) next_seq = h.sequence + 1u;
        address += rec_size(h.length);
    }
    write_addr = address;
}
static void load_bank(void)
{
    BankHeader a, b; const bool va = valid_bank(BANK_A, &a), vb = valid_bank(BANK_B, &b);
    if (!va && !vb) {
        erase_bank(BANK_A); BankHeader h = {0xFFFFFFFFu, 1u, ~1u, 0xFFFFFFFFu};
        PY25Q16_WriteBuffer(BANK_A, &h, sizeof(h), false);
        const uint32_t magic = BANK_MAGIC; PY25Q16_WriteBuffer(BANK_A, &magic, sizeof(magic), false);
        bank_base = BANK_A; bank_gen = 1u;
    } else if (!vb || (va && newer(a.generation, b.generation))) { bank_base = BANK_A; bank_gen = a.generation; }
    else { bank_base = BANK_B; bank_gen = b.generation; }
    scan();
}
static void save_cfg(void)
{
    from_runtime(); append(0u, REC_CONFIG, 0u, &cfg, sizeof(cfg));
}

void MSG_STORE_Init(void)
{
    if (initialized) return;
    load_legacy(); load_bank(); to_runtime(); initialized = true;
    if (!config_seen) save_cfg();
    for (uint8_t i = 0; i < MSG_DRAFT_CAPACITY; i++)
        if (!(draft_mask & (1u << i))) append(i, REC_DRAFT, 0u, drafts[i], MSG_TEXT_LEN + 1u);
}
void MSG_STORE_SaveConfig(void) { MSG_STORE_Init(); save_cfg(); }
uint16_t MSG_STORE_NextMsgId(void)
{
    MSG_STORE_Init(); uint16_t id = gMessengerConfig.next_msg_id++;
    if (!id) id = gMessengerConfig.next_msg_id++;
    if (!gMessengerConfig.next_msg_id) gMessengerConfig.next_msg_id = 1u;
    save_cfg(); return id;
}
bool MSG_STORE_GetInbox(uint8_t i, MSG_InboxMessage_t *m)
{
    MSG_STORE_Init(); RecordHeader h;
    if (!m || i >= inbox_count || !read_record(inbox[i].address, &h, m, sizeof(*m))) return false;
    m->age_seconds = inbox[i].age; return true;
}
bool MSG_STORE_GetOutbox(uint8_t i, MSG_OutboxMessage_t *m)
{
    MSG_STORE_Init(); RecordHeader h;
    if (!m || i >= outbox_count || !read_record(outbox[i].address, &h, m, sizeof(*m))) return false;
    m->age_seconds = outbox[i].age; return true;
}
bool MSG_STORE_IsDuplicateInbox(const char *from, uint16_t id)
{
    MSG_InboxMessage_t m; const char *f = from && from[0] ? from : "UVK1";
    if (!id) return false;
    for (uint8_t i = 0; i < inbox_count; i++)
        if (MSG_STORE_GetInbox(i, &m) && m.id == id && !strncmp(m.from, f, MSG_CALLSIGN_LEN)) return true;
    return false;
}
void MSG_STORE_AddInboxMessage(const char *text, const char *from, const char *to, uint16_t id, uint8_t ti, uint8_t tr, bool unread)
{
    (void)to; (void)ti; (void)tr; MSG_STORE_Init(); if (MSG_STORE_IsDuplicateInbox(from, id)) return;
    MSG_InboxMessage_t m; memset(&m, 0, sizeof(m)); m.used = true; m.unread = unread; m.id = id;
    strncpy(m.from, from && from[0] ? from : "UVK1", MSG_CALLSIGN_LEN); strncpy(m.text, text ? text : "TEST", MSG_TEXT_LEN);
    const uint32_t object = next_object++, address = append(object, REC_INBOX, 0u, &m, sizeof(m));
    RecordHeader h = {REC_MAGIC, object, 0u, REC_INBOX, 0u, sizeof(m), 0u, 0u}; index_rec(&h, address);
    gUpdateStatus = gUpdateDisplay = true; if (unread && gMessengerConfig.msg_beep) gBeepToPlay = BEEP_MESSAGE_ALERT_FORCE;
}
void MSG_STORE_AddOutboxMessage(const char *text, const char *from, const char *to, uint16_t id, uint8_t ti, uint8_t tr)
{
    (void)from; (void)ti; (void)tr; MSG_STORE_Init(); MSG_OutboxMessage_t m; memset(&m, 0, sizeof(m));
    m.used = true; m.status = MSG_STATUS_PENDING; m.id = id;
    strncpy(m.to, to && to[0] ? to : "ALL", MSG_CALLSIGN_LEN); strncpy(m.text, text ? text : "TEST", MSG_TEXT_LEN);
    const uint32_t object = next_object++, address = append(object, REC_OUTBOX, 0u, &m, sizeof(m));
    RecordHeader h = {REC_MAGIC, object, 0u, REC_OUTBOX, 0u, sizeof(m), 0u, 0u}; index_rec(&h, address);
}
void MSG_STORE_SetOutboxStatusById(uint16_t id, uint8_t status)
{
    MSG_OutboxMessage_t m; RecordHeader h;
    for (uint8_t i = 0; i < outbox_count; i++) if (MSG_STORE_GetOutbox(i, &m) && m.id == id) {
        PY25Q16_ReadBuffer(outbox[i].address, &h, sizeof(h)); m.status = status;
        outbox[i].address = append(h.object_id, REC_OUTBOX, 0u, &m, sizeof(m)); gUpdateDisplay = true; return;
    }
}
void MSG_STORE_AddOutboxAckSourceById(uint16_t id, const char *from)
{
    MSG_OutboxMessage_t m; RecordHeader h; if (!from || !from[0]) return;
    for (uint8_t i = 0; i < outbox_count; i++) if (MSG_STORE_GetOutbox(i, &m) && m.id == id) {
        for (uint8_t j = 0; j < m.ack_count; j++) if (!strncmp(m.ack_from[j], from, MSG_ACK_ID_LEN)) return;
        if (m.ack_count >= MSG_ACK_SOURCE_MAX) return;
        strncpy(m.ack_from[m.ack_count++], from, MSG_ACK_ID_LEN);
        PY25Q16_ReadBuffer(outbox[i].address, &h, sizeof(h));
        outbox[i].address = append(h.object_id, REC_OUTBOX, 0u, &m, sizeof(m)); gUpdateDisplay = true; return;
    }
}
void MSG_STORE_AddInboxDemo(const char *t) { MSG_STORE_AddInboxMessage(t, "DEMO", "ALL", MSG_STORE_NextMsgId(), 1u, 1u, true); }
void MSG_STORE_AddOutboxDemo(const char *t) { MSG_STORE_AddOutboxMessage(t, gMessengerConfig.callsign, "ALL", MSG_STORE_NextMsgId(), 1u, 1u); }
bool MSG_STORE_InjectNativePacket(const char *text)
{
    uint8_t frame[MSG_PKT_WIRE_LEN]; MSG_Packet_t p;
    if (!MSG_PACKET_BuildText(frame, sizeof(frame), MSG_STORE_NextMsgId(), "NODE2", text ? text : "NATIVE TEST", 1u)) return false;
    if (!MSG_PACKET_Parse(frame, sizeof(frame), &p) || p.type != MSG_PKT_TYPE_TEXT) return false;
    MSG_STORE_AddInboxMessage(p.payload, p.from, p.to, p.id, p.ttl_init, p.ttl_remain, true); return true;
}
void MSG_STORE_DeleteInbox(uint8_t i)
{
    RecordHeader h; if (i >= inbox_count) return; PY25Q16_ReadBuffer(inbox[i].address, &h, sizeof(h));
    append(h.object_id, REC_INBOX, REC_DELETED, NULL, 0u); remove_idx(inbox, &inbox_count, i); gUpdateStatus = gUpdateDisplay = true;
}
void MSG_STORE_DeleteOutbox(uint8_t i)
{
    RecordHeader h; if (i >= outbox_count) return; PY25Q16_ReadBuffer(outbox[i].address, &h, sizeof(h));
    append(h.object_id, REC_OUTBOX, REC_DELETED, NULL, 0u); remove_idx(outbox, &outbox_count, i);
}
void MSG_STORE_MarkInboxRead(uint8_t i)
{
    MSG_InboxMessage_t m; RecordHeader h; if (!MSG_STORE_GetInbox(i, &m) || !m.unread) return;
    PY25Q16_ReadBuffer(inbox[i].address, &h, sizeof(h)); m.unread = false;
    inbox[i].address = append(h.object_id, REC_INBOX, 0u, &m, sizeof(m)); gUpdateStatus = gUpdateDisplay = true;
}
uint8_t MSG_STORE_CountInbox(void) { MSG_STORE_Init(); return inbox_count; }
uint8_t MSG_STORE_CountOutbox(void) { MSG_STORE_Init(); return outbox_count; }
uint8_t MSG_STORE_CountDrafts(void) { return MSG_DRAFT_CAPACITY; }
void MSG_STORE_GetDraft(uint8_t i, char *out)
{
    MSG_STORE_Init(); if (!out) return; memset(out, 0, MSG_TEXT_LEN + 1u);
    if (i < MSG_DRAFT_CAPACITY)
        memcpy(out, drafts[i], MSG_TEXT_LEN + 1u);
    out[MSG_TEXT_LEN] = 0;
}
void MSG_STORE_SetDraft(uint8_t i, const char *text)
{
    MSG_STORE_Init(); if (i >= MSG_DRAFT_CAPACITY) return; memset(drafts[i], 0, MSG_TEXT_LEN + 1u);
    if (text) strncpy(drafts[i], text, MSG_TEXT_LEN);
    append(i, REC_DRAFT, 0u, drafts[i], MSG_TEXT_LEN + 1u); gUpdateDisplay = true;
}
bool MSG_STORE_HasUnread(void)
{
    MSG_InboxMessage_t m; for (uint8_t i = 0; i < inbox_count; i++) if (MSG_STORE_GetInbox(i, &m) && m.unread) return true; return false;
}
void MSG_STORE_AgeOneSecond(void)
{
    for (uint8_t i = 0; i < inbox_count; i++) if (inbox[i].age != 0xFFFFu) ++inbox[i].age;
    for (uint8_t i = 0; i < outbox_count; i++) if (outbox[i].age != 0xFFFFu) ++outbox[i].age;
}
void MSG_STORE_GetCallTx(uint8_t *tone, uint8_t *volume)
{
    MSG_STORE_Init(); if (tone) *tone = cfg.call_tone; if (volume) *volume = cfg.call_vol;
}
void MSG_STORE_SetCallTx(uint8_t tone, uint8_t volume)
{
    MSG_STORE_Init(); cfg.call_tone = tone <= 4u ? tone : 0u; cfg.call_vol = volume <= 1u ? volume : 1u; save_cfg();
}
