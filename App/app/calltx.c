#include "app/calltx.h"

#include "app/app.h"
#include "app/calltx_store.h"
#ifdef ENABLE_MESSENGER
#include "app/messenger_rf.h"
#endif
#include "audio.h"
#include "driver/bk4819.h"
#include "driver/system.h"
#include "functions.h"
#include "fw_assets.h"
#include "misc.h"
#include "radio.h"
#include "settings.h"
#include "ui/ui.h"

typedef struct __attribute__((packed)) {
    uint16_t hz;
    uint8_t on_10ms, off_10ms;
} CallNote;
typedef struct __attribute__((packed)) {
    uint8_t first, count;
} CallMelody;

static const CallNote notes[] FW_ASSET = {
    {1180,7,2}, {1580,7,3}, {1180,7,2}, {1580,7,5},
    {1800,4,1}, {1800,4,4}, {1350,4,1}, {1350,4,7},
    { 820,8,2}, {1080,8,2}, {1380,8,2}, {1760,12,6},
    {1850,9,2}, {1450,7,2}, {1050,9,5}, {1450,7,2},
    { 980,16,3}, {1650,5,2}, {1650,5,8},
};
static const CallMelody melodies[] FW_ASSET = {{0,4}, {4,4}, {8,4}, {12,4}, {16,3}};

bool gCallToneTxActive;

static uint16_t tone_reg(uint16_t hz)
{
    return (uint16_t)((((uint32_t)hz * 1353245u) + (1u << 16)) >> 17);
}

static void preview_begin(void)
{
    AUDIO_AudioPathOff();
    if (gCurrentFunction == FUNCTION_POWER_SAVE && gRxIdleMode)
        BK4819_RX_TurnOn();
    SYSTEM_DelayMs(20u);
    BK4819_PrepareToPlayTone(true);
    SYSTEM_DelayMs(2u);
    AUDIO_AudioPathOn();
    SYSTEM_DelayMs(60u);
}

typedef struct {
    KEY_Code_t previous;
    bool released;
} PreviewInput;

static KEY_Code_t preview_delay(uint16_t ms, PreviewInput *input)
{
    while (ms) {
        SYSTEM_DelayMs(10u);
        ms -= 10u;
        const KEY_Code_t key = KEYBOARD_Poll();
        if (key == input->previous) {
            if (key == KEY_INVALID)
                input->released = true;
            else if (input->released &&
                     (key == KEY_UP || key == KEY_DOWN || key == KEY_MENU || key == KEY_EXIT))
                return key;
        }
        input->previous = key;
    }
    return KEY_INVALID;
}

static KEY_Code_t preview_note(uint16_t hz, uint16_t ms, PreviewInput *input)
{
    BK4819_WriteRegister(BK4819_REG_71, tone_reg(hz));
    BK4819_ExitTxMute();
    const KEY_Code_t key = preview_delay(ms, input);
    BK4819_EnterTxMute();
    return key;
}

static void preview_end(KEY_Code_t key)
{
    AUDIO_AudioPathOff();
    BK4819_TurnsOffTones_TurnsOnRX();
    RADIO_SelectVfos();
    RADIO_SetupRegisters(true);
    if (key == KEY_MENU || key == KEY_EXIT) {
        uint8_t released = 0;
        do {
            SYSTEM_DelayMs(10u);
            released = KEYBOARD_Poll() == KEY_INVALID ? released + 1u : 0u;
        } while (released < 2u);
    }
}

KEY_Code_t CALLTX_Preview(uint8_t tone)
{
    if (tone >= 5u || gCurrentFunction == FUNCTION_TRANSMIT || FUNCTION_IsRx()) return KEY_INVALID;
    CallNote runtime_notes[sizeof(notes) / sizeof(notes[0])];
    CallMelody melody;
    FW_ASSETS_COPY(runtime_notes, notes);
    FW_ASSETS_Read(&melodies[tone], &melody, sizeof(melody));
#ifdef ENABLE_MESSENGER
    MSG_RF_HardRestoreVoicePath();
#endif
    preview_begin();
    PreviewInput input = {.previous = KEY_0};
    KEY_Code_t key;
    uint16_t elapsed = 0u;
    uint8_t i = 0u;
    do {
        const CallNote *n = &runtime_notes[melody.first + i];
        key = preview_note(n->hz, (uint16_t)n->on_10ms * 10u, &input);
        if (key != KEY_INVALID)
            break;
        key = preview_delay((uint16_t)n->off_10ms * 10u, &input);
        elapsed += (uint16_t)(n->on_10ms + n->off_10ms) * 10u;
        if (++i == melody.count)
            i = 0u;
    } while (key == KEY_INVALID && elapsed < 1200u);
    preview_end(key);
    return key;
}

KEY_Code_t CALLTX_PreviewRoger(uint8_t mode)
{
    if (mode == ROGER_MODE_OFF || mode > ROGER_MODE_MDC ||
        gCurrentFunction == FUNCTION_TRANSMIT || FUNCTION_IsRx())
        return KEY_INVALID;
#ifdef ENABLE_MESSENGER
    MSG_RF_HardRestoreVoicePath();
#endif
    preview_begin();
    PreviewInput input = {.previous = KEY_0};
    KEY_Code_t key = KEY_INVALID;
    if (mode == ROGER_MODE_ROGER) {
        key = preview_note(1540u, 80u, &input);
        if (key == KEY_INVALID)
            key = preview_note(1310u, 80u, &input);
    } else {
        const uint32_t pattern = 0x2D6B5u;
        for (uint8_t i = 0; i < 18u && key == KEY_INVALID; i++)
            key = preview_note((pattern & (1u << i)) ? 1800u : 1200u, 10u, &input);
    }
    preview_end(key);
    return key;
}

void CALLTX_Send(void)
{
    if (gCurrentFunction == FUNCTION_TRANSMIT || FUNCTION_IsRx()) {
        gBeepToPlay = BEEP_500HZ_60MS_DOUBLE_BEEP_OPTIONAL;
        return;
    }

    CALLTX_STORE_Init();
    const uint8_t tone = gCallTxTone < 5u ? gCallTxTone : 0u;
    CallNote runtime_notes[sizeof(notes) / sizeof(notes[0])];
    CallMelody melody;
    FW_ASSETS_COPY(runtime_notes, notes);
    FW_ASSETS_Read(&melodies[tone], &melody, sizeof(melody));
    const uint8_t gain = gCallTxVol ? 66u : 4u;

#ifdef ENABLE_MESSENGER
    MSG_RF_PrepareManualVoiceTx();
#endif
    gCallToneTxActive = true;
    RADIO_PrepareTX();
    if (gCurrentFunction != FUNCTION_TRANSMIT) {
        gCallToneTxActive = false;
        return;
    }

    gUpdateStatus = gUpdateDisplay = true;
    GUI_DisplayScreen();
    BK4819_DisableScramble();
    BK4819_EnterTxMute();
    BK4819_SetAF(BK4819_AF_BEEP);
    AUDIO_AudioPathOn();
    gEnableSpeaker = true;
    BK4819_EnableTXLink();
    SYSTEM_DelayMs(80u);

    uint16_t elapsed = 0u;
    while (elapsed < 3000u) {
        for (uint8_t i = 0; i < melody.count; i++) {
            const CallNote *n = &runtime_notes[melody.first + i];
            BK4819_WriteRegister(BK4819_REG_71, tone_reg(n->hz));
            BK4819_WriteRegister(BK4819_REG_70,
                BK4819_REG_70_ENABLE_TONE1 |
                ((uint16_t)gain << BK4819_REG_70_SHIFT_TONE1_TUNING_GAIN));
            BK4819_ExitTxMute();
            SYSTEM_DelayMs((uint16_t)n->on_10ms * 10u);
            BK4819_WriteRegister(BK4819_REG_70, 0u);
            SYSTEM_DelayMs((uint16_t)n->off_10ms * 10u);
            elapsed += (uint16_t)(n->on_10ms + n->off_10ms) * 10u;
        }
    }

    AUDIO_AudioPathOff();
    gEnableSpeaker = false;
    BK4819_EnterTxMute();
    BK4819_WriteRegister(BK4819_REG_70, 0u);
    BK4819_SetRxAudioGain();
    APP_HandleEndTransmission();
    gCallToneTxActive = false;
    RADIO_SetVfoState(VFO_STATE_NORMAL);
    gRequestDisplayScreen = DISPLAY_MAIN;
    gUpdateStatus = gUpdateDisplay = true;
}
