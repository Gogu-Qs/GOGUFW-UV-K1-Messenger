#include <stddef.h>
#include <string.h>

#include "app/messenger_store.h"
#include "audio.h"
#include "driver/py25q16.h"
#include "fw_assets.h"
#include "gogufw_storage.h"
#include "misc.h"

/* Shared 64 KiB GoGu Message Vault, outside F4HWN config/firmware/app/assets. */
#define BANK_MAGIC 0x474D4235u
#define REC_MAGIC 0x474D5235u
#define BANK_A GOGU_MSG_VAULT_BASE
#define BANK_B 0x001B4000u
#define BANK_SIZE 0x2000u
#define SECTOR_SIZE 0x1000u
#define BANK_FORMAT 2u
#define BANK_META_PREFIX ((uint32_t)BANK_FORMAT << 24 | (uint32_t)(BANK_SIZE / SECTOR_SIZE) << 16)
#define LEGACY_CFG 0x00012000u
#define LEGACY_VERSION 7u
#define LEGACY_MANAGED 0xA5u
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
_Static_assert(BANK_A + BANK_SIZE == BANK_B &&
               BANK_B + BANK_SIZE <= GOGU_MSG_VAULT_END &&
               GOGU_MIGRATION_END == GOGU_MSG_VAULT_BASE &&
               GOGU_MSG_VAULT_END == GOGU_GUARD_BASE,
               "message vault banks exceed their reserved partition");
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
/* Drafts stay persistent in the vault; this small cache avoids a flash read
 * and a temporary record buffer every time the compose screen is opened. */
static char drafts[MSG_DRAFT_CAPACITY][MSG_TEXT_LEN + 1u];
static MsgIndex inbox[MSG_INBOX_CAPACITY], outbox[MSG_OUTBOX_CAPACITY];
static uint8_t inbox_count, outbox_count;
static uint32_t bank_base, bank_gen, write_addr, next_object;
static uint16_t next_seq;
static bool initialized, config_seen, vault_conflict;
static uint32_t append(uint32_t object, uint8_t kind, uint8_t flags,
                       const void *payload, uint8_t len);

/* Store initialization is already held until FW_ASSETS_IsValid(), so the
 * first-boot templates can live in the matching external asset pack. */
static const char default_drafts[MSG_DRAFT_CAPACITY][16] FW_ASSET = {
    "OK", "NEED HELP", "WHERE ARE YOU?", "ON THE WAY",
    "ARRIVED SAFE", "CALL ME", "NEGATIVE", "BATTERY LOW"
};

/* Keep the small bitwise CRC; GCC 15's table form costs 512 resident bytes. */
__attribute__((optimize("Oz", "no-tree-loop-optimize")))
static uint16_t crc_add(uint16_t crc, const void *data, uint32_t size)
{
    const uint8_t *p = data;
    while (size--) {
        crc ^= (uint16_t)*p++ << 8;
        for (uint8_t i = 0; i < 8u; i++)
            crc = (uint16_t)((crc << 1) ^
                  (0x1021u & (uint16_t)(0u - (crc >> 15))));
    }
    return crc;
}
static uint16_t rec_crc(const RecordHeader *h, const void *payload)
{
    uint16_t c = crc_add(0xFFFFu, &h->object_id,
                         offsetof(RecordHeader, crc) - offsetof(RecordHeader, object_id));
    return crc_add(c, payload, h->length);
}
static uint32_t bank_meta(uint32_t generation)
{
    const struct __attribute__((packed)) {
        uint32_t magic, generation, generation_inv;
        uint16_t size;
        uint8_t format, sectors;
    } signed_fields = {
        BANK_MAGIC, generation, ~generation, BANK_SIZE,
        BANK_FORMAT, BANK_SIZE / SECTOR_SIZE
    };
    return BANK_META_PREFIX | crc_add(0xFFFFu, &signed_fields, sizeof(signed_fields));
}
static uint32_t rec_size(uint8_t len) { return REC_SIZE(len); }
static bool newer(uint32_t a, uint32_t b) { return (int32_t)(a - b) > 0; }

static void defaults(void)
{
    memset(&cfg, 0, sizeof(cfg));
    memset(drafts, 0, sizeof(drafts));
    cfg.msg_rx = cfg.msg_beep = cfg.msg_led = cfg.rng_rsp = 1u;
    cfg.call_vol = 1u;
    cfg.next_msg_id = 1u;
    strncpy(cfg.callsign, "UVK1", MSG_CALLSIGN_EDIT_LEN);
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

static void mirror_legacy(void)
{
    LegacyConfig old;
    PY25Q16_ReadBuffer(LEGACY_CFG, &old, sizeof(old));
    if (old.magic != 0x47u || old.version != LEGACY_VERSION)
        memset(&old, 0, sizeof(old));
    old.magic = 0x47u;
    old.version = LEGACY_VERSION;
    old.msg_rx = cfg.msg_rx; old.msg_ack = cfg.msg_ack;
    old.msg_beep = cfg.msg_beep; old.msg_led = cfg.msg_led;
    old.rng_rsp = cfg.rng_rsp; old.next_msg_id = cfg.next_msg_id;
    old.call_tone = cfg.call_tone; old.call_vol = cfg.call_vol;
    old.pad = LEGACY_MANAGED;
    memset(old.callsign, 0, sizeof(old.callsign));
    memcpy(old.callsign, cfg.callsign, sizeof(old.callsign));
    memcpy(old.drafts, drafts, sizeof(old.drafts));
    PY25Q16_WriteBuffer(LEGACY_CFG, &old, sizeof(old), false);
}

/* CHIRP writes the managed flat mirror. Import only mirrors marked by this
 * firmware; an old pre-vault sector must never overwrite saved v5 drafts. */
static void import_managed_legacy(void)
{
    LegacyConfig old;
    PY25Q16_ReadBuffer(LEGACY_CFG, &old, sizeof(old));
    if (old.magic != 0x47u || old.version != LEGACY_VERSION ||
        old.pad != LEGACY_MANAGED)
        return;

    bool config_changed = false;
#define IMPORT_CFG(field, valid) do { \
        if ((valid) && cfg.field != old.field) { cfg.field = old.field; config_changed = true; } \
    } while (0)
    IMPORT_CFG(msg_rx, old.msg_rx <= 1u);
    IMPORT_CFG(msg_ack, old.msg_ack <= 1u);
    IMPORT_CFG(msg_beep, old.msg_beep <= 1u);
    IMPORT_CFG(msg_led, old.msg_led <= 2u);
    IMPORT_CFG(rng_rsp, old.rng_rsp <= 1u);
    IMPORT_CFG(call_tone, old.call_tone <= 4u);
    IMPORT_CFG(call_vol, old.call_vol <= 1u);
#undef IMPORT_CFG
    old.callsign[MSG_CALLSIGN_EDIT_LEN] = 0;
    if (old.callsign[0] && memcmp(cfg.callsign, old.callsign, sizeof(cfg.callsign))) {
        memcpy(cfg.callsign, old.callsign, sizeof(cfg.callsign)); config_changed = true;
    }
    if (config_changed)
        append(0u, REC_CONFIG, 0u, &cfg, sizeof(cfg));

    for (uint8_t i = 0; i < MSG_DRAFT_CAPACITY; i++) {
        old.drafts[i][MSG_TEXT_LEN] = 0;
        if (memcmp(drafts[i], old.drafts[i], sizeof(drafts[i]))) {
            memcpy(drafts[i], old.drafts[i], sizeof(drafts[i]));
            append(i, REC_DRAFT, 0u, drafts[i], sizeof(drafts[i]));
        }
    }
}
// Preserve the old Messenger identity/settings on the first 5.0.0 boot, but
// deliberately do not migrate drafts: a fresh vault gets the new defaults.
static void load_legacy_config(void)
{
    LegacyConfig old;
    PY25Q16_ReadBuffer(LEGACY_CFG, &old, sizeof(old));
    if (old.magic != 0x47u) return;
    cfg.msg_rx = old.msg_rx; cfg.msg_ack = old.msg_ack;
    cfg.msg_beep = old.msg_beep; cfg.msg_led = old.msg_led;
    cfg.rng_rsp = old.rng_rsp <= 1u ? old.rng_rsp : 1u;
    cfg.next_msg_id = old.next_msg_id ? old.next_msg_id : 1u;
    cfg.call_tone = old.call_tone <= 4u ? old.call_tone : 0u;
    cfg.call_vol = old.call_vol <= 1u ? old.call_vol : 1u;
    memcpy(cfg.callsign, old.callsign, sizeof(cfg.callsign));
}
static void erase_bank(uint32_t base)
{
    for (uint32_t o = 0; o < BANK_SIZE; o += SECTOR_SIZE) PY25Q16_SectorErase(base + o);
}
static bool valid_bank(uint32_t base, BankHeader *h)
{
    PY25Q16_ReadBuffer(base, h, sizeof(*h));
    if (h->magic != BANK_MAGIC || h->generation_inv != ~h->generation)
        return false;
    /* Accept the r10 header so an update never destroys existing messages.
     * Every newly created/compacted bank uses the stronger v2 metadata. */
    return h->reserved == 0xFFFFFFFFu || h->reserved == bank_meta(h->generation);
}
static bool bank_is_blank(uint32_t base)
{
    uint32_t words[8];
    for (uint32_t off = 0; off < BANK_SIZE; off += sizeof(words)) {
        PY25Q16_ReadBuffer(base + off, words, sizeof(words));
        for (uint8_t i = 0; i < ARRAY_SIZE(words); i++)
            if (words[i] != 0xFFFFFFFFu) return false;
    }
    return true;
}
static bool bank_is_ours_or_blank(uint32_t base)
{
    BankHeader h;
    PY25Q16_ReadBuffer(base, &h, sizeof(h));
    if (h.magic == BANK_MAGIC)
        return true;
    /* Interrupted creation/compaction: the commit marker is still erased but
     * the complemented generation and v2 metadata identify our bank. */
    if (h.magic == 0xFFFFFFFFu && h.generation_inv == ~h.generation &&
        h.reserved == bank_meta(h.generation))
        return true;
    return bank_is_blank(base);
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
static void index_rec(const RecordHeader *h, uint32_t address, uint16_t age)
{
    MsgIndex *idx = h->kind == REC_INBOX ? inbox : outbox;
    uint8_t *count = h->kind == REC_INBOX ? &inbox_count : &outbox_count;
    const uint8_t cap = h->kind == REC_INBOX ? MSG_INBOX_CAPACITY : MSG_OUTBOX_CAPACITY;
    int pos = find_obj(idx, *count, h->object_id);
    if (h->flags & REC_DELETED) { if (pos >= 0) remove_idx(idx, count, (uint8_t)pos); return; }
    if (pos >= 0) { idx[pos].address = address; return; }
    if (*count == cap) --*count;
    for (int i = *count; i > 0; i--) idx[i] = idx[i - 1];
    idx[0].address = address; idx[0].age = age; ++*count;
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
    const uint32_t generation = bank_gen + 1u;
    BankHeader bh = {0xFFFFFFFFu, generation, ~generation, bank_meta(generation)};
    erase_bank(target); PY25Q16_WriteBuffer(target, &bh, sizeof(bh), false);
    uint32_t address = target + sizeof(bh); RecordHeader h; MSG_OutboxMessage_t payload;
    write_record(address, 0u, REC_CONFIG, 0u, &cfg, sizeof(cfg)); address += rec_size(sizeof(cfg));
    for (uint8_t i = 0; i < MSG_DRAFT_CAPACITY; i++) {
        write_record(address, i, REC_DRAFT, 0u, drafts[i], sizeof(drafts[i]));
        address += rec_size(sizeof(drafts[i]));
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
    inbox_count = outbox_count = 0u; config_seen = false; next_object = next_seq = 1u;
    while (address + sizeof(RecordHeader) <= end) {
        RecordHeader h; MSG_OutboxMessage_t payload;
        PY25Q16_ReadBuffer(address, &h, sizeof(h));
        if (h.magic == 0xFFFFFFFFu) break;
        if (!valid_kind_length(&h) || address + rec_size(h.length) > end ||
            !read_record(address, &h, &payload, sizeof(payload))) break;
        if (h.kind == REC_CONFIG) { memcpy(&cfg, &payload, sizeof(cfg)); config_seen = true; }
        else if (h.kind == REC_DRAFT) memcpy(drafts[h.object_id], &payload, sizeof(drafts[0]));
        else { index_rec(&h, address, MSG_AGE_OLD); if (h.object_id >= next_object) next_object = h.object_id + 1u; }
        if ((uint16_t)(h.sequence + 1u) > next_seq) next_seq = h.sequence + 1u;
        address += rec_size(h.length);
    }
    write_addr = address;
}
// Returns true only when the external-flash vault did not exist yet.  The
// bank header is the persistent "defaults already installed" marker: an
// existing vault with empty drafts must stay empty across firmware updates.
static bool load_bank(void)
{
    BankHeader a, b; const bool va = valid_bank(BANK_A, &a), vb = valid_bank(BANK_B, &b);
    const bool created = !va && !vb;
    if ((va && !vb && !bank_is_ours_or_blank(BANK_B)) ||
        (vb && !va && !bank_is_ours_or_blank(BANK_A))) {
        vault_conflict = true;
        return false;
    }
    if (!va && !vb) {
        /* These ranges are reserved to GOGUFW, but another firmware may have
         * used them. Never erase an unknown signature automatically. */
        if (!bank_is_ours_or_blank(BANK_A) || !bank_is_ours_or_blank(BANK_B)) {
            vault_conflict = true;
            return false;
        }
        erase_bank(BANK_A); BankHeader h = {0xFFFFFFFFu, 1u, ~1u, bank_meta(1u)};
        PY25Q16_WriteBuffer(BANK_A, &h, sizeof(h), false);
        bank_base = BANK_A; bank_gen = 1u;
    } else if (!vb || (va && newer(a.generation, b.generation))) { bank_base = BANK_A; bank_gen = a.generation; }
    else { bank_base = BANK_B; bank_gen = b.generation; }
    memset(drafts, 0, sizeof(drafts));
    scan();
    return created;
}
static void save_cfg(void)
{
    from_runtime(); append(0u, REC_CONFIG, 0u, &cfg, sizeof(cfg)); mirror_legacy();
}

void MSG_STORE_Init(void)
{
    if (initialized) return;
    /* A fresh vault needs sector erases. During a combined UV Studio install
     * the new firmware runs before its matching asset pack has been written;
     * no background external-flash mutation is allowed in that window. The
     * asset pack becomes valid on the next boot after the upload completes. */
    if (!FW_ASSETS_IsValid()) return;
    defaults();
    const bool new_vault = load_bank();
    if (vault_conflict) return;
    if (new_vault)
        load_legacy_config();
    else
        import_managed_legacy();
    to_runtime(); initialized = true;
    if (!config_seen) save_cfg();
    if (new_vault) {
        for (uint8_t i = 0; i < MSG_DRAFT_CAPACITY; i++) {
            FW_ASSETS_Read(default_drafts[i], drafts[i], sizeof(default_drafts[0]));
            append(i, REC_DRAFT, 0u, drafts[i], sizeof(drafts[i]));
        }
        const uint32_t magic = BANK_MAGIC;
        PY25Q16_WriteBuffer(bank_base, &magic, sizeof(magic), false);
    }
    mirror_legacy();
    /* The RF retry timer is volatile. An interrupted transmission must not
     * occupy a pending slot forever after a cold boot. */
    MSG_OutboxMessage_t message;
    for (uint8_t i = 0; i < outbox_count; i++)
        if (MSG_STORE_GetOutbox(i, &message) && message.status == MSG_STATUS_PENDING)
            MSG_STORE_SetOutboxStatusById(message.id, MSG_STATUS_FAILED);
}
bool MSG_STORE_IsInitialized(void) { return initialized; }
void MSG_STORE_SaveConfig(void) { MSG_STORE_Init(); if (initialized) save_cfg(); }
uint16_t MSG_STORE_NextMsgId(void)
{
    MSG_STORE_Init(); if (!initialized) return 0u;
    uint16_t id = gMessengerConfig.next_msg_id++;
    if (!id) id = gMessengerConfig.next_msg_id++;
    if (!gMessengerConfig.next_msg_id) gMessengerConfig.next_msg_id = 1u;
    cfg.next_msg_id = gMessengerConfig.next_msg_id;
    append(0u, REC_CONFIG, 0u, &cfg, sizeof(cfg));
    return id;
}
bool MSG_STORE_GetInbox(uint8_t i, MSG_InboxMessage_t *m)
{
    MSG_STORE_Init(); RecordHeader h;
    if (!initialized) return false;
    if (!m || i >= inbox_count || !read_record(inbox[i].address, &h, m, sizeof(*m))) return false;
    m->age_seconds = inbox[i].age; return true;
}
bool MSG_STORE_GetOutbox(uint8_t i, MSG_OutboxMessage_t *m)
{
    MSG_STORE_Init(); RecordHeader h;
    if (!initialized) return false;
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
bool MSG_STORE_AddInboxMessage(const char *text, const char *from, const char *to, uint16_t id, uint8_t ti, uint8_t tr, bool unread)
{
    (void)to; (void)ti; (void)tr; MSG_STORE_Init();
    if (!initialized) return false;
    if (inbox_count == MSG_INBOX_CAPACITY) {
        MSG_InboxMessage_t old; int victim = -1;
        for (int i = (int)inbox_count - 1; i >= 0; i--)
            if (MSG_STORE_GetInbox((uint8_t)i, &old) && !old.unread) { victim = i; break; }
        /* Never silently evict an unread message. */
        if (victim < 0) return false;
        MSG_STORE_DeleteInbox((uint8_t)victim);
    }
    MSG_InboxMessage_t m; memset(&m, 0, sizeof(m)); m.used = true; m.unread = unread; m.id = id;
    strncpy(m.from, from && from[0] ? from : "UVK1", MSG_CALLSIGN_LEN); strncpy(m.text, text ? text : "TEST", MSG_TEXT_LEN);
    const uint32_t object = next_object++, address = append(object, REC_INBOX, 0u, &m, sizeof(m));
    RecordHeader h = {REC_MAGIC, object, 0u, REC_INBOX, 0u, sizeof(m), 0u, 0u}; index_rec(&h, address, 0u);
    gUpdateStatus = gUpdateDisplay = true; if (unread && gMessengerConfig.msg_beep) gBeepToPlay = BEEP_MESSAGE_ALERT_FORCE;
    return true;
}
bool MSG_STORE_AddOutboxMessage(const char *text, const char *from, const char *to, uint16_t id, uint8_t ti, uint8_t tr)
{
    (void)from; (void)ti; (void)tr; MSG_STORE_Init();
    if (!initialized || !id) return false;
    if (outbox_count == MSG_OUTBOX_CAPACITY) {
        MSG_OutboxMessage_t old; int victim = -1;
        for (int i = (int)outbox_count - 1; i >= 0; i--)
            if (MSG_STORE_GetOutbox((uint8_t)i, &old) && old.status != MSG_STATUS_PENDING) { victim = i; break; }
        /* A message still awaiting ACK is durable state, not an eviction
         * candidate. */
        if (victim < 0) return false;
        MSG_STORE_DeleteOutbox((uint8_t)victim);
    }
    MSG_OutboxMessage_t m; memset(&m, 0, sizeof(m));
    m.used = true; m.status = MSG_STATUS_PENDING; m.id = id;
    strncpy(m.to, to && to[0] ? to : "ALL", MSG_CALLSIGN_LEN); strncpy(m.text, text ? text : "TEST", MSG_TEXT_LEN);
    const uint32_t object = next_object++, address = append(object, REC_OUTBOX, 0u, &m, sizeof(m));
    RecordHeader h = {REC_MAGIC, object, 0u, REC_OUTBOX, 0u, sizeof(m), 0u, 0u}; index_rec(&h, address, 0u);
    return true;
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
uint8_t MSG_STORE_CountInbox(void) { MSG_STORE_Init(); return initialized ? inbox_count : 0u; }
uint8_t MSG_STORE_CountOutbox(void) { MSG_STORE_Init(); return initialized ? outbox_count : 0u; }
uint8_t MSG_STORE_CountDrafts(void) { return MSG_DRAFT_CAPACITY; }
void MSG_STORE_GetDraft(uint8_t i, char *out)
{
    MSG_STORE_Init(); if (!out) return; memset(out, 0, MSG_TEXT_LEN + 1u);
    if (!initialized) return;
    if (i < MSG_DRAFT_CAPACITY) memcpy(out, drafts[i], MSG_TEXT_LEN + 1u);
    out[MSG_TEXT_LEN] = 0;
}
void MSG_STORE_SetDraft(uint8_t i, const char *text)
{
    MSG_STORE_Init(); if (!initialized || i >= MSG_DRAFT_CAPACITY) return;
    memset(drafts[i], 0, sizeof(drafts[i]));
    if (text) strncpy(drafts[i], text, MSG_TEXT_LEN);
    append(i, REC_DRAFT, 0u, drafts[i], sizeof(drafts[i])); gUpdateDisplay = true;
    mirror_legacy();
}
bool MSG_STORE_HasUnread(void)
{
    MSG_InboxMessage_t m; for (uint8_t i = 0; i < inbox_count; i++) if (MSG_STORE_GetInbox(i, &m) && m.unread) return true; return false;
}
void MSG_STORE_AgeOneSecond(void)
{
    for (uint8_t i = 0; i < inbox_count; i++) if (inbox[i].age < MSG_AGE_OLD - 1u) ++inbox[i].age;
    for (uint8_t i = 0; i < outbox_count; i++) if (outbox[i].age < MSG_AGE_OLD - 1u) ++outbox[i].age;
}
void MSG_STORE_GetCallTx(uint8_t *tone, uint8_t *volume)
{
    MSG_STORE_Init();
    if (!initialized) return;
    if (tone) *tone = cfg.call_tone;
    if (volume) *volume = cfg.call_vol;
}
void MSG_STORE_SetCallTx(uint8_t tone, uint8_t volume)
{
    MSG_STORE_Init(); if (!initialized) return;
    cfg.call_tone = tone <= 4u ? tone : 0u; cfg.call_vol = volume <= 1u ? volume : 1u; save_cfg();
}
