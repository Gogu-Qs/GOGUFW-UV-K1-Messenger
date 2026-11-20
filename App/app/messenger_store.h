#ifndef APP_MESSENGER_STORE_H
#define APP_MESSENGER_STORE_H

#include <stdbool.h>
#include <stdint.h>

#define MSG_CALLSIGN_LEN       8
#define MSG_CALLSIGN_EDIT_LEN  6
#define MSG_TEXT_LEN           36
#define MSG_INBOX_CAPACITY     64
#define MSG_OUTBOX_CAPACITY    32
#define MSG_DRAFT_CAPACITY     8
#define MSG_ACK_SOURCE_MAX     3
#define MSG_ACK_ID_LEN         MSG_CALLSIGN_EDIT_LEN

#define MSG_STATUS_NONE        0u
#define MSG_STATUS_PENDING     1u
#define MSG_STATUS_ACKED       2u
#define MSG_STATUS_FAILED      3u

typedef struct {
    bool     used;
    bool     unread;
    uint16_t id;
    uint16_t age_seconds;
    char     from[MSG_CALLSIGN_LEN + 1];
    char     text[MSG_TEXT_LEN + 1];
} MSG_InboxMessage_t;

typedef struct {
    bool     used;
    uint8_t  status;
    uint16_t id;
    uint16_t age_seconds;
    char     to[MSG_CALLSIGN_LEN + 1];
    char     text[MSG_TEXT_LEN + 1];
    uint8_t  ack_count;
    char     ack_from[MSG_ACK_SOURCE_MAX][MSG_ACK_ID_LEN];
} MSG_OutboxMessage_t;

_Static_assert(sizeof(MSG_InboxMessage_t) == 52u, "unexpected inbox record layout");
_Static_assert(sizeof(MSG_OutboxMessage_t) == 72u, "unexpected outbox record layout");

typedef struct {
    uint8_t msg_rx;
    uint8_t msg_ack;
    uint8_t msg_beep;
    uint8_t msg_led;
    uint16_t next_msg_id;
    char    callsign[MSG_CALLSIGN_LEN + 1];
    uint8_t rng_rsp;     // 0=OFF, 1=ON automatic Range Check PONG response
} MSG_Config_t;

_Static_assert(sizeof(MSG_Config_t) == 16u, "unexpected runtime config layout");

extern MSG_Config_t gMessengerConfig;
void MSG_STORE_Init(void);
void MSG_STORE_SaveConfig(void);
uint16_t MSG_STORE_NextMsgId(void);
bool MSG_STORE_IsDuplicateInbox(const char *from, uint16_t id);
void MSG_STORE_AddInboxMessage(const char *text, const char *from, const char *to, uint16_t id, uint8_t ttl_init, uint8_t ttl_remain, bool unread);
void MSG_STORE_AddOutboxMessage(const char *text, const char *from, const char *to, uint16_t id, uint8_t ttl_init, uint8_t ttl_remain);
void MSG_STORE_SetOutboxStatusById(uint16_t id, uint8_t status);
void MSG_STORE_AddOutboxAckSourceById(uint16_t id, const char *from);
void MSG_STORE_AddInboxDemo(const char *text);
void MSG_STORE_AddOutboxDemo(const char *text);
bool MSG_STORE_InjectNativePacket(const char *text);
void MSG_STORE_DeleteInbox(uint8_t index);
void MSG_STORE_DeleteOutbox(uint8_t index);
void MSG_STORE_MarkInboxRead(uint8_t index);
uint8_t MSG_STORE_CountInbox(void);
uint8_t MSG_STORE_CountOutbox(void);
uint8_t MSG_STORE_CountDrafts(void);
bool MSG_STORE_HasUnread(void);
void MSG_STORE_GetDraft(uint8_t index, char *out);
void MSG_STORE_SetDraft(uint8_t index, const char *text);
bool MSG_STORE_GetInbox(uint8_t index, MSG_InboxMessage_t *out);
bool MSG_STORE_GetOutbox(uint8_t index, MSG_OutboxMessage_t *out);
void MSG_STORE_AgeOneSecond(void);
void MSG_STORE_GetCallTx(uint8_t *tone, uint8_t *volume);
void MSG_STORE_SetCallTx(uint8_t tone, uint8_t volume);

#endif
