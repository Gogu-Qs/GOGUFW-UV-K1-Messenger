/* Copyright 2023 fagci
 * https://github.com/fagci
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 *     Unless required by applicable law or agreed to in writing, software
 *     distributed under the License is distributed on an "AS IS" BASIS,
 *     WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *     See the License for the specific language governing permissions and
 *     limitations under the License.
 */
#include "app/spectrum.h"
#include "audio.h"
#include "misc.h"

#if defined(ENABLE_UART) || defined(ENABLE_USB)
#include "app/uart.h"
#endif

#ifdef ENABLE_SCAN_RANGES
#include "chFrScanner.h"
#endif

#include "driver/backlight.h"
#include "app/action.h"
#include "frequencies.h"
#include "fw_assets.h"
#include "ui/battery.h"
#include "ui/helper.h"
#include "ui/main.h"

#ifdef ENABLE_FEAT_F4HWN_SCREENSHOT
#include "screenshot.h"
#endif

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
#include "driver/py25q16.h"
#endif

struct FrequencyBandInfo
{
    uint32_t lower;
    uint32_t upper;
    uint32_t middle;
};

#define F_MIN frequencyBandTable[0].lower
#define F_MAX frequencyBandTable[BAND_N_ELEM - 1].upper

const uint16_t RSSI_MAX_VALUE = 65535;

static uint32_t initialFreq;
static char String[32];

/* Scan lookup data is loaded once when Spectrum owns the foreground.  Keeping
 * the templates in the external firmware asset pack saves internal flash;
 * the resident copies avoid SPI reads in the time-critical sweep loop. */
typedef struct {
    uint8_t u8_rssi[10];
    uint16_t scan_step[15];
    uint16_t scan_bw[15];
    uint16_t listen_bw[3];
    RegisterSpec reg[4];
    int8_t lnas[4], lna[8], vga[8];
    uint8_t modulation_steps[3], modulation_reg47[3];
    char bw_options[3][5];
} SpectrumAssets;
static SpectrumAssets *spectrumAssets;
static const SpectrumAssets spectrumAssetsSource FW_ASSET = {
    .u8_rssi={121, 115, 109, 103, 97, 91, 85, 79, 73, 63},
    .scan_step={1, 10, 50, 100, 250, 500, 625, 833, 1000, 1250, 1500, 2000, 2500, 5000, 10000},
    .scan_bw={0x0058, 0x0058, 0x0058, 0x0058, 0x0058, 0x2458, 0x4858, 0x6c48,
              0x6c48, 0x7f08, 0x3628, 0x3628, 0x3628, 0x3628, 0x3628},
    .listen_bw={0x3628, 0x7f08, 0x4858},
    .reg={{}, {"LNAs", BK4819_REG_13, 8, 0b11, 1},
          {"LNA", BK4819_REG_13, 5, 0b111, 1},
          {"PGA", BK4819_REG_13, 0, 0b111, 1}},
    .lnas={-19, -16, -11, 0},
    .lna={-24, -19, -14, -9, -6, -4, -2, 0},
    .vga={-33, -27, -21, -15, -9, -6, -3, 0},
    .modulation_steps={100, 50, 10}, .modulation_reg47={1, 7, 5},
    .bw_options={"25", "12.5", "6.25"},
};
#define U8RssiMap spectrumAssets->u8_rssi
#define scanStepValues spectrumAssets->scan_step
#define scanStepBWRegValues spectrumAssets->scan_bw
#define listenBWRegValues spectrumAssets->listen_bw
#define registerSpecs spectrumAssets->reg
#define LNAsOptions spectrumAssets->lnas
#define LNAOptions spectrumAssets->lna
#define VGAOptions spectrumAssets->vga
#define modulationTypeTuneSteps spectrumAssets->modulation_steps
#define modTypeReg47Values spectrumAssets->modulation_reg47
#define bwOptions spectrumAssets->bw_options

static void LoadSpectrumAssets(void)
{
    FW_ASSETS_Read(&spectrumAssetsSource, spectrumAssets, sizeof(*spectrumAssets));
}

static bool isInitialized = false;
bool isListening = true;
bool monitorMode = false;
bool redrawStatus = true;
bool redrawScreen = false;
bool newScanStart = true;
bool preventKeypress = true;
bool audioState = true;
bool lockAGC = false;

State currentState = SPECTRUM, previousState = SPECTRUM;

PeakInfo peak;
ScanInfo scanInfo;
static KeyboardState kbd = {KEY_INVALID, KEY_INVALID, 0};
static bool menuKeyPendingShort = false;
static bool menuKeyLongHandled = false;
static bool peakPttArmed;
static bool peakExitPending;
static uint32_t selectedPeakFrequency;
static uint16_t selectedPeakIndex;

// MR Spectrum keeps only compact channel/modulation bitmaps in RAM. Channel
// frequencies and the selected name are fetched on demand; no large channel
// table or duplicate Spectrum history is retained.
#define SPECTRUM_MR_BITMAP_SIZE ((MR_CHANNEL_LAST - MR_CHANNEL_FIRST + 8u) / 8u)
#define SPECTRUM_MR_MANUAL_TRIGGER_RSSI 100
/* These arrays are needed only while APP_RunSpectrum() owns the foreground.
 * Keeping them in that function's stack gives overlay apps the same bytes back
 * as free runtime stack instead of permanently charging every app 832 bytes. */
typedef struct {
    uint8_t  validChannels[SPECTRUM_MR_BITMAP_SIZE];
    uint16_t rssi[128];
    uint16_t wideSweepRssi[128];
    uint8_t  peakY[128];
    uint8_t  peakAge[64];
} SpectrumScratch_t;
static SpectrumScratch_t *spectrumScratch;
#define spectrumValidChannels (spectrumScratch->validChannels)
#define rssiHistory           (spectrumScratch->rssi)
#define wideSweepRssi         (spectrumScratch->wideSweepRssi)
#define peakHoldY             (spectrumScratch->peakY)
#define peakHoldAge           (spectrumScratch->peakAge)

static bool spectrumChannelMode = false;
static uint16_t spectrumChannelCount = 0;
// Memory Spectrum only: 0 = every valid channel, 1..24 = scan list,
// MR_CHANNELS_LIST + 1 = channels assigned to any list. This never changes
// the radio's normal SCAN_LIST_DEFAULT setting.
static uint8_t spectrumList;
static uint16_t spectrumDisplayChannel;
static uint16_t spectrumDisplayOrdinal = 0;
static uint32_t spectrumDisplayFreq;
static char spectrumDisplayName[12];
static uint8_t spectrumDisplayModulation;
static uint8_t spectrumScanModulation;
static uint8_t spectrumScanListenBw;

static uint16_t blacklistFreqs[15];
static uint8_t blacklistFreqsWrite;
static uint8_t blacklistFreqsCount;

SpectrumSettings settings = {.stepsCount = STEPS_64,
                             .scanStepIndex = S_STEP_25_0kHz,
                             .frequencyChangeStep = 80000,
                             .scanDelay = 3200,
                             .rssiTriggerLevel = 150,
                             .backlightState = true,
                             .bw = BK4819_FILTER_BW_WIDE,
                             .listenBw = BK4819_FILTER_BW_WIDE,
                             .modulationType = false,
                             .dbMin = -130,
                             .dbMax = -50};

uint32_t fMeasure = 0;
uint32_t currentFreq, tempFreq;
// Peak hold: tracks the highest Y per column with timed decay
#define PEAK_HOLD_DELAY  15           // Sweeps before decay starts
#define PEAK_HOLD_INIT   0xFF         // "no peak" sentinel (same as SPECTRUM_TOPY_SKIP)
// DrawingEndY remains the original VFO bottom-axis row (y=40); Memory Spectrum
// is aligned to that same row. Keep the live graph one pixel above it so weak
// values do not disappear into the ruler.
#define SPECTRUM_GRAPH_BOTTOM_Y (DrawingEndY - 1u)

// Cached REG_30 value for scan steps: avoids re-reading it on every SetFScan()
// call (saves 1 SPI read per step = fewer SPI bus events = less SPI-induced audio interference).
static uint16_t scanReg30 = 0;

// Bidirectional sweep: true = left→right (fStart→fEnd), false = right→left.
static bool scanForward = true;
// Alternate sweep start side across full sweep cycles to reduce directional bias.
static bool scanStartFromLeft = true;
// True until the opposite half-sweep is completed.
static bool scanReturnPending = true;

// Optional interlaced progression for large scans (>128 steps).
// 1 = enabled, 0 = disabled.
#ifndef SPECTRUM_INTERLACE_LARGE_SWEEPS
#define SPECTRUM_INTERLACE_LARGE_SWEEPS 1
#endif
#if SPECTRUM_INTERLACE_LARGE_SWEEPS
static uint16_t interlaceStride = 1;
static uint16_t interlacePhase = 0;
#endif

// Incremental display: one framebuffer page sent per tick instead of a full
// BlitFullScreen burst.
static uint8_t renderPage = 0;

// Decoupled render timer: Render() fires every RENDER_PERIOD_TICKS ticks
// regardless of step count, keeping it above the ~9 Hz flutter-fusion
// threshold that would cause an audible "tac" if tied to the sweep rate.
static uint16_t renderTimer = 0;
#define RENDER_PERIOD_TICKS 20

// Disabling automatic DbMax and squelch trigger settings
static const bool manualSetFlag = true;
// Every fresh/reset Spectrum session starts with one RX-free reference cycle.
// MANUAL freezes the resulting scale/trigger; AUTO may adapt afterwards.
static bool initialCalibrationPending = false;
// Manual vertical scale is calibrated once per scan geometry, never per sweep.
static bool spectrumScaleReady = false;
// Accumulate one sweep's background so AUTO does not mistake a single
// unusually low bin for the noise floor and keep walking its trigger down.
static uint32_t sweepRssiSum = 0;
static uint16_t sweepRssiCount = 0;

typedef enum AutoSensitivityProfile
{
    AUTO_SENS_WEAK = 0,    // less sensitive (higher margin over noise)
    AUTO_SENS_NORMAL,      // default
    AUTO_SENS_STRONG,      // more sensitive (lower margin over noise)
    AUTO_SENS_N_ELEM
} AutoSensitivityProfile;

// Margin above the measured noise floor used by auto trigger.
// 1 RSSI unit ~= 0.5 dB.
static const uint8_t autoTriggerMarginRssi[AUTO_SENS_N_ELEM] = {
    60, // weak  : +30 dB
    40, // normal: +20 dB
    20, // strong: +10 dB
};
static const char *autoSensitivityLabel[AUTO_SENS_N_ELEM] = {"WEAK", "NORM", "STRG"};
static AutoSensitivityProfile autoSensitivity = AUTO_SENS_NORMAL;

// Hysteresis and debounce for listen state.
// 1 RSSI unit ~= 0.5 dB.
#define LISTEN_OPEN_HYST_RSSI    4   // +2 dB above trigger to open
#define LISTEN_CLOSE_HYST_RSSI   4   // -2 dB below trigger to keep listening
#define LISTEN_RELEASE_LOW_COUNT 4   // consecutive low reads before release
#define LISTEN_DROP_EXIT_RSSI   20   // 10 dB abrupt drop => leave RX
#ifndef LISTEN_FAST_CHECK_TICKS
#define LISTEN_FAST_CHECK_TICKS 32
#endif
static uint16_t listenFastMax;
static uint8_t listenLowCount = 0;
static uint16_t listenPrevRssi = RSSI_MAX_VALUE;
static uint16_t autoNoiseFloor = RSSI_MAX_VALUE;

// EMA-smoothed RSSI for STILL display only (peak.rssi stays raw for trigger)
static uint16_t rssiSmoothed = 0;

// Sweeps remaining before auto-scaling of dbMax resumes (0 = auto)
static uint8_t manualDbMaxTimer = 0;
#define MANUAL_DBMAX_SWEEPS 2
uint8_t vfo;
uint8_t freqInputIndex = 0;
uint8_t freqInputDotIndex = 0;
KEY_Code_t freqInputArr[10];
char freqInputString[11];

uint8_t menuState = 0;
uint16_t listenT = 0;

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
static int8_t RegOptionDb(uint8_t index, uint8_t value)
{
    return index == 1u ? LNAsOptions[value] :
           index == 2u ? LNAOptions[value] : VGAOptions[value];
}
#endif

uint16_t statuslineUpdateTimer = 0;

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
static void LoadSettings()
{
    uint8_t Data[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    PY25Q16_ReadBuffer(0x00A148, Data, sizeof(Data));

    // Data[0]: scanStepIndex (7:4), legacy stepsCount (3:2), listenBw (1:0)
    // Data[1]: settings layout version
    // Data[4]: v2 stepsCount (0..6 => 16..1024 samples)
    settings.scanStepIndex = (Data[0] >> 4) & 0x0F;
    if (settings.scanStepIndex > 14)
        settings.scanStepIndex = S_STEP_25_0kHz;

    if (Data[1] >= 2u && Data[4] <= 7u)
    {
        // v3.6.2 briefly exposed 2048 samples as value 7. Preserve that saved
        // setting at the supported 1024 maximum.
        settings.stepsCount = (Data[4] > STEPS_1024)
                                  ? STEPS_1024
                                  : (StepsCount)Data[4];
    }
    else
    {
        // v1 stored the count in reverse order: 0/1/2/3 = 128/64/32/16.
        const uint8_t legacySteps = (Data[0] >> 2) & 0x03;
        settings.stepsCount = (StepsCount)(STEPS_128 - legacySteps);
    }

    settings.listenBw = Data[0] & 0x03;
    if (settings.listenBw > 2)
        settings.listenBw = BK4819_FILTER_BW_WIDE;

    // Data[2]: dbMax encoded as (dbMax + 130) / 5
    if (Data[2] <= 28)
        settings.dbMax = (int)Data[2] * 5 - 130;

    // Data[3]: rssiTriggerLevel as uint8_t (0xFF = auto)
    settings.rssiTriggerLevel = (Data[3] == 0xFF) ? RSSI_MAX_VALUE : Data[3];

    // Data[5] ~ Data[7] are free (for the moment...)
}

static void SaveSettings()
{
    uint8_t Data[8] = {0};
    PY25Q16_ReadBuffer(0x00A148, Data, sizeof(Data));

    // Keep a sensible legacy count in Data[0] for downgrade compatibility.
    // Counts above 128 appear as 128 to older firmware; v2 reads the full
    // three-bit value from Data[4].
    uint8_t legacySteps = 0u;
    if (settings.stepsCount < STEPS_128)
        legacySteps = (uint8_t)(STEPS_128 - settings.stepsCount);
    Data[0] = (settings.scanStepIndex << 4) | (legacySteps << 2) | settings.listenBw;

    Data[1] = 2u;

    // Data[2]: dbMax encoded as (dbMax + 130) / 5
    Data[2] = (uint8_t)((settings.dbMax + 130) / 5);

    // Data[3]: rssiTriggerLevel as uint8_t (0xFF = auto)
    Data[3] = (settings.rssiTriggerLevel == RSSI_MAX_VALUE) ? 0xFF : (uint8_t)settings.rssiTriggerLevel;

    Data[4] = (uint8_t)settings.stepsCount;

    PY25Q16_WriteBuffer(0x00A148, Data, sizeof(Data), false);
}
#endif

static uint8_t DBm2S(int dbm)
{
    uint8_t i = 0;
    dbm *= -1;
    for (i = 0; i < ARRAY_SIZE(U8RssiMap); i++)
    {
        if (dbm >= U8RssiMap[i])
        {
            return i;
        }
    }
    return i;
}

static int Rssi2DBm(uint16_t rssi)
{
    return (rssi / 2) - 160 + dBmCorrTable[gRxVfo->Band];
}

static uint16_t GetRegMenuValue(uint8_t st)
{
    RegisterSpec s = registerSpecs[st];
    return (BK4819_ReadRegister(s.num) >> s.offset) & s.mask;
}

void LockAGC()
{
    //RADIO_SetupAGC(settings.modulationType == MODULATION_AM, lockAGC);
    RADIO_SetupAGC(false, lockAGC);
    //lockAGC = true;
    lockAGC = false;
}

static void SetRegMenuValue(uint8_t st, bool add)
{
    uint16_t v = GetRegMenuValue(st);
    RegisterSpec s = registerSpecs[st];

    if (s.num == BK4819_REG_13)
        LockAGC();

    uint16_t reg = BK4819_ReadRegister(s.num);
    if (add && v <= s.mask - s.inc)
    {
        v += s.inc;
    }
    else if (!add && v >= 0 + s.inc)
    {
        v -= s.inc;
    }
    // TODO: use max value for bits count in max value, or reset by additional
    // mask in spec
    reg &= ~(s.mask << s.offset);
    BK4819_WriteRegister(s.num, reg | (v << s.offset));
    redrawScreen = true;
}

// GUI functions

#ifndef ENABLE_FEAT_F4HWN
static void PutPixel(uint8_t x, uint8_t y, bool fill)
{
    UI_DrawPixelBuffer(gFrameBuffer, x, y, fill);
}
static void PutPixelStatus(uint8_t x, uint8_t y, bool fill)
{
    UI_DrawPixelBuffer(&gStatusLine, x, y, fill);
}
#endif

#ifndef ENABLE_FEAT_F4HWN
static void GUI_DisplaySmallest(const char *pString, uint8_t x, uint8_t y,
                                bool statusbar, bool fill)
{
    uint8_t c;
    uint8_t pixels;
    const uint8_t *p = (const uint8_t *)pString;

    while ((c = *p++) && c != '\0')
    {
        c -= 0x20;
        for (int i = 0; i < 3; ++i)
        {
            pixels = gFont3x5[c][i];
            for (int j = 0; j < 6; ++j)
            {
                if (pixels & 1)
                {
                    if (statusbar)
                        PutPixelStatus(x + i, y + j, fill);
                    else
                        PutPixel(x + i, y + j, fill);
                }
                pixels >>= 1;
            }
        }
        x += 4;
    }
}
#endif

// Utility functions

static int clamp(int v, int min, int max)
{
    return v <= min ? min : (v >= max ? max : v);
}

static uint16_t my_abs(int16_t v) { return v < 0 ? (uint16_t)(-v) : (uint16_t)v; }

void SetState(State state)
{
    previousState = currentState;
    currentState = state;
    redrawScreen = true;
    redrawStatus = true;
}

// Radio functions

static void ToggleAFBit(bool on)
{
    uint16_t reg = BK4819_ReadRegister(BK4819_REG_47);
    reg &= ~(1 << 8);
    if (on)
        reg |= on << 8;
    BK4819_WriteRegister(BK4819_REG_47, reg);
}

static const BK4819_REGISTER_t registers_to_save[] = {
    BK4819_REG_30,
    BK4819_REG_37,
    BK4819_REG_3D,
    BK4819_REG_43,
    BK4819_REG_47,
    BK4819_REG_48,
    BK4819_REG_7E,
};

static uint16_t registers_stack[ARRAY_SIZE(registers_to_save)];

static void BackupRegisters()
{
    for (uint32_t i = 0; i < ARRAY_SIZE(registers_to_save); i++)
    {
        registers_stack[i] = BK4819_ReadRegister(registers_to_save[i]);
    }
}

static void RestoreRegisters()
{

    for (uint32_t i = 0; i < ARRAY_SIZE(registers_to_save); i++)
    {
        BK4819_WriteRegister(registers_to_save[i], registers_stack[i]);
    }

#ifdef ENABLE_FEAT_F4HWN
    gVfoConfigureMode = VFO_CONFIGURE;
#endif
}

static void ToggleAFDAC(bool on)
{
    uint32_t Reg = BK4819_ReadRegister(BK4819_REG_30);
    Reg &= ~(1 << 9);
    if (on)
        Reg |= (1 << 9);
    BK4819_WriteRegister(BK4819_REG_30, Reg);
}

static uint32_t NormalizeScanFrequency(uint32_t f)
{
    if (spectrumChannelMode)
        return f;
    const uint16_t step = scanStepValues[settings.scanStepIndex];
    return (step == 833) ? FREQUENCY_RoundToStep(f, step) : f;
}

static void SetF(uint32_t f)
{
    f = NormalizeScanFrequency(f);
    fMeasure = f;

    BK4819_SetFrequency(fMeasure);
    BK4819_PickRXFilterPathBasedOnFrequency(fMeasure);
    uint16_t reg = BK4819_ReadRegister(BK4819_REG_30);
    BK4819_WriteRegister(BK4819_REG_30, 0);
    BK4819_WriteRegister(BK4819_REG_30, reg);
}

// Lightweight frequency-set used during scanning.
// Skips the band-select GPIO writes (band does not change within a sweep)
// and uses a cached REG_30 value (read once in InitScan) instead of reading
// it on every step.  Reduces per-step SPI transactions from ~7 to 4,
// cutting the SPI bus activity that causes SPI-induced audio interference.
static void SetFScan(uint32_t f)
{
    f = NormalizeScanFrequency(f);

    // Refresh RF path only when crossing the VHF/UHF boundary (280 MHz)
    if ((f < 28000000) != (fMeasure < 28000000))
        BK4819_PickRXFilterPathBasedOnFrequency(f);
    fMeasure = f;
    BK4819_SetFrequency(f);
    BK4819_WriteRegister(BK4819_REG_30, 0);
    BK4819_WriteRegister(BK4819_REG_30, scanReg30);
}

// Spectrum related

static uint16_t GetOpenLevel()
{
    uint16_t openLevel = settings.rssiTriggerLevel;
    if (openLevel <= (uint16_t)(RSSI_MAX_VALUE - LISTEN_OPEN_HYST_RSSI))
        openLevel += LISTEN_OPEN_HYST_RSSI;
    else
        openLevel = RSSI_MAX_VALUE;

    return openLevel;
}

static bool IsPeakOverOpenLevel()
{
    return peak.rssi >= GetOpenLevel();
}

static bool IsListeningSignalPresent(uint16_t rssi)
{
    return rssi + LISTEN_CLOSE_HYST_RSSI >= settings.rssiTriggerLevel;
}

static void ResetPeak()
{
    peak.t = 0;
    peak.rssi = 0;
    peak.f = 0;
    peak.i = 0;
}

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
    static void setTailFoundInterrupt()
    {
        BK4819_WriteRegister(BK4819_REG_3F, BK4819_REG_3F_CxCSS_TAIL);
    }

    static bool checkIfTailFound()
    {
      uint16_t interrupt_status_bits;
      // if interrupt waiting to be handled
      if(BK4819_ReadRegister(BK4819_REG_0C) & 1u) {
        // reset the interrupt
        BK4819_WriteRegister(BK4819_REG_02, 0);
        // fetch the interrupt status bits
        interrupt_status_bits = BK4819_ReadRegister(BK4819_REG_02);
        // End listen on CSS tail.
        if (interrupt_status_bits & BK4819_REG_02_CxCSS_TAIL)
        {
            listenT = 0;
            // disable interrupts
            BK4819_WriteRegister(BK4819_REG_3F, 0);
            // reset the interrupt
            BK4819_WriteRegister(BK4819_REG_02, 0);
            return true;
        }
      }
      return false;
    }
#endif

bool IsCenterMode()
{
#ifdef ENABLE_SCAN_RANGES
    if (gScanRangeStart)
        return false;
#endif
    return settings.scanStepIndex < S_STEP_2_5kHz;
}
// scan step in 0.01khz
uint16_t GetScanStep() { return scanStepValues[settings.scanStepIndex]; }

uint16_t GetStepsCount()
{
    if (spectrumChannelMode)
        return spectrumChannelCount;
#ifdef ENABLE_SCAN_RANGES
    if (gScanRangeStart)
    {
        uint32_t range = gScanRangeStop - gScanRangeStart;
        uint16_t step = GetScanStep();
        return (range / step) + 1;  // +1 to include up limit
    }
#endif
    return (uint16_t)(16u << settings.stepsCount);
}

#ifdef ENABLE_SCAN_RANGES
static uint16_t GetStepsCountDisplay()
{
    if (gScanRangeStart)
    {
        return (gScanRangeStop - gScanRangeStart) / GetScanStep();
    }
    return GetStepsCount();
}
#endif

uint32_t GetBW() { return GetStepsCount() * GetScanStep(); }

static void ClampVfoScanWindow()
{
    if (spectrumChannelMode)
        return;
#ifdef ENABLE_SCAN_RANGES
    if (gScanRangeStart)
        return;
#endif

    const uint32_t bw = GetBW();
    const uint32_t fullRange = F_MAX - F_MIN;
    if (bw >= fullRange)
    {
        currentFreq = IsCenterMode() ? F_MIN + (fullRange >> 1) : F_MIN;
        return;
    }

    if (IsCenterMode())
    {
        const uint32_t half = bw >> 1;
        const uint32_t minCenter = F_MIN + half;
        const uint32_t maxCenter = F_MAX - half;
        if (currentFreq < minCenter)
            currentFreq = minCenter;
        else if (currentFreq > maxCenter)
            currentFreq = maxCenter;
    }
    else
    {
        const uint32_t maxStart = F_MAX - bw;
        if (currentFreq < F_MIN)
            currentFreq = F_MIN;
        else if (currentFreq > maxStart)
            currentFreq = maxStart;
    }
}

static uint16_t SpectrumChannelAt(uint16_t ordinal)
{
    for (uint16_t channel = MR_CHANNEL_FIRST; IS_MR_CHANNEL(channel); channel++)
    {
        const uint16_t index = channel - MR_CHANNEL_FIRST;
        if (spectrumValidChannels[index >> 3] & (1u << (index & 7)))
        {
            if (ordinal == 0)
                return channel;
            ordinal--;
        }
    }
    return 0xFFFF;
}

static uint32_t SpectrumChannelFrequencyAt(uint16_t ordinal)
{
    const uint16_t channel = SpectrumChannelAt(ordinal);
    return IS_MR_CHANNEL(channel) ? SETTINGS_FetchChannelFrequency(channel) : initialFreq;
}

static uint16_t SpectrumChannelOrdinal(uint16_t wantedChannel)
{
    uint16_t ordinal = 0;
    for (uint16_t channel = MR_CHANNEL_FIRST; IS_MR_CHANNEL(channel); channel++)
    {
        const uint16_t index = channel - MR_CHANNEL_FIRST;
        if (spectrumValidChannels[index >> 3] & (1u << (index & 7)))
        {
            if (channel == wantedChannel)
                return ordinal;
            ordinal++;
        }
    }
    return 0;
}

// Rebuild Memory Spectrum's compact channel bitmap for the selected list.
// Priority watch is irrelevant here and would otherwise hide its priority
// channels from the graph, so disable it only for this read-only pass.
static uint16_t FillSpectrumChannels(void)
{
    const bool priorityEnabled = gEeprom.SCAN_LIST_ENABLED;
    const bool checkList = spectrumList != 0;
    gEeprom.SCAN_LIST_ENABLED = false;

    spectrumChannelCount = 0;
    memset(spectrumValidChannels, 0, sizeof(spectrumValidChannels));
    for (uint16_t channel = MR_CHANNEL_FIRST; IS_MR_CHANNEL(channel); channel++)
    {
        if (!RADIO_CheckValidChannel(channel, checkList, spectrumList))
            continue;

        const uint16_t index = channel - MR_CHANNEL_FIRST;
        spectrumValidChannels[index >> 3] |= 1u << (index & 7);
        spectrumChannelCount++;
    }

    gEeprom.SCAN_LIST_ENABLED = priorityEnabled;
    return spectrumChannelCount;
}

// Empty selections fall back to ALL, then to every valid memory channel.
static void LoadSpectrumChannels(void)
{
    while (!FillSpectrumChannels() && spectrumList)
        spectrumList = spectrumList > MR_CHANNELS_LIST
                           ? 0
                           : MR_CHANNELS_LIST + 1;
}

static void CacheSpectrumChannel(uint16_t ordinal)
{
    if (!spectrumChannelMode)
        return;

    const uint16_t channel = SpectrumChannelAt(ordinal);
    if (!IS_MR_CHANNEL(channel) || channel == spectrumDisplayChannel)
        return;

    spectrumDisplayChannel = channel;
    spectrumDisplayOrdinal = ordinal;
    spectrumDisplayName[0] = '\0';
    SETTINGS_FetchChannelName(spectrumDisplayName, channel);
    if (spectrumDisplayName[0] == '\0')
        sprintf(spectrumDisplayName, "M:%u", channel + 1);

    ChannelScanDisplayInfo_t info;
    if (SETTINGS_FetchChannelScanDisplayInfo(channel, &info))
        spectrumDisplayModulation = info.modulation;
    redrawStatus = true;
}

uint32_t GetFStart()
{
    if (spectrumChannelMode)
        return SpectrumChannelFrequencyAt(0);
    return IsCenterMode() ? currentFreq - (GetBW() >> 1) : currentFreq;
}

uint32_t GetFEnd()
{
    if (spectrumChannelMode)
        return SpectrumChannelFrequencyAt(spectrumChannelCount - 1);
#ifdef ENABLE_SCAN_RANGES
    if (gScanRangeStart)
    {
        return gScanRangeStart +
               (uint32_t)(GetStepsCount() - 1u) * GetScanStep();
    }
#endif
    // N measurements contain N-1 intervals. Derive the right edge from the
    // actual left-edge scan position so right-to-left sweeps visit exactly
    // the same frequencies as left-to-right sweeps.
    return GetFStart() + (uint32_t)(GetStepsCount() - 1u) * GetScanStep();
}

uint8_t GetBWRegValueForScan(void);

static void TuneToPeak()
{
    scanInfo.f = peak.f;
    scanInfo.rssi = peak.rssi;
    scanInfo.i = peak.i;
    if (spectrumChannelMode)
    {
        ChannelScanDisplayInfo_t info;
        const uint16_t channel = SpectrumChannelAt(peak.i);
        if (IS_MR_CHANNEL(channel) &&
            SETTINGS_FetchChannelScanDisplayInfo(channel, &info))
        {
            settings.modulationType = info.modulation;
            settings.listenBw = info.channelBandwidth;
            RADIO_SetModulation(settings.modulationType);
            BK4819_SetFilterBandwidth(settings.listenBw, false);
        }
    }
    SetF(scanInfo.f);
}

static void RestoreSpectrumScanRf(bool applyRadio)
{
    if (!spectrumChannelMode)
        return;

    settings.modulationType = spectrumScanModulation;
    settings.listenBw = spectrumScanListenBw;
    if (applyRadio)
    {
        RADIO_SetModulation(settings.modulationType);
        BK4819_WriteRegister(BK4819_REG_43, GetBWRegValueForScan());
    }
}

static void DeInitSpectrum()
{
    SetF(initialFreq);
    RestoreRegisters();
    isInitialized = false;
}

uint8_t GetBWRegValueForScan()
{
    return scanStepBWRegValues[settings.scanStepIndex];
}

uint16_t GetRssi()
{
    // Wait for glitch to settle below threshold (not just < 255)
    uint8_t guard = 50;
    while (guard-- && (BK4819_ReadRegister(0x63) & 0xFF) >= 200)
    {
        SYSTICK_DelayUs(1);
    }
    // Discard first read (AGC may still be transitioning), keep second
    BK4819_GetRSSI();
    uint16_t rssi = BK4819_GetRSSI();
#ifdef ENABLE_AM_FIX
    if (settings.modulationType == MODULATION_AM && gSetting_AM_fix)
        rssi += AM_fix_get_gain_diff() * 2;
#endif
    return rssi;
}

static void ToggleAudio(bool on)
{
    if (on == audioState)
    {
        return;
    }
    audioState = on;
    if (on)
    {
        AUDIO_AudioPathOn();
    }
    else
    {
        AUDIO_AudioPathOff();
    }
}

static void ToggleRX(bool on)
{
    #ifdef ENABLE_FEAT_F4HWN_SPECTRUM
    if (isListening == on) {
        return;
    }
    #endif
    isListening = on;

    //RADIO_SetupAGC(settings.modulationType == MODULATION_AM, lockAGC);
    RADIO_SetupAGC(false, lockAGC);

    BK4819_ToggleGpioOut(BK4819_GPIO6_PIN2_GREEN, on);

    ToggleAudio(on);
    ToggleAFDAC(on);
    ToggleAFBit(on);

    if (on)
    {
        BACKLIGHT_TurnOn();
        listenLowCount = 0;
        listenFastMax = 0;
        // Seed with the RSSI that opened the squelch so the very first measure
        // can already detect an abrupt drop (quick-PTT case where the operator
        // released before listen was actually engaged).
        // listenPrevRssi = RSSI_MAX_VALUE; // previous behavior
        listenPrevRssi = peak.rssi;
    #ifdef ENABLE_FEAT_F4HWN_SPECTRUM
        listenT = 25;
        BK4819_WriteRegister(0x43, listenBWRegValues[settings.listenBw]);
        setTailFoundInterrupt();
    #else
        listenT = 1000;
        BK4819_WriteRegister(0x43, listenBWRegValues[settings.listenBw]);
    #endif
    }
    else
    {
        listenLowCount = 0;
        listenPrevRssi = RSSI_MAX_VALUE;
        BK4819_WriteRegister(0x43, GetBWRegValueForScan());
    }
}

static STEP_Setting_t SpectrumNearestStep(uint16_t step)
{
    STEP_Setting_t best = 0;
    uint16_t bestDiff = 0xFFFF;
    for (STEP_Setting_t i = 0; i < STEP_N_ELEM; i++)
    {
        const uint16_t candidate = gStepFrequencyTable[i];
        const uint16_t diff = candidate > step ? candidate - step : step - candidate;
        if (diff < bestDiff)
        {
            best = i;
            bestDiff = diff;
        }
    }
    return best;
}

// Called only after the second PTT has physically been released, preventing
// the main radio screen from interpreting the held key as a transmit request.
static void ExitToSpectrumPeak()
{
    if (selectedPeakFrequency == 0)
        return;

    const uint8_t targetVfo = gEeprom.TX_VFO;
    ToggleRX(false);
    RestoreRegisters();

    if (spectrumChannelMode)
    {
        const uint16_t channel = SpectrumChannelAt(selectedPeakIndex);
        if (!IS_MR_CHANNEL(channel))
            return;
        gEeprom.MrChannel[targetVfo] = channel;
        gEeprom.ScreenChannel[targetVfo] = channel;
        gRequestSaveVFO = true;
        gVfoConfigureMode = VFO_CONFIGURE_RELOAD;
    }
    else
    {
        const uint16_t channel = FREQ_CHANNEL_FIRST + FREQUENCY_GetBand(selectedPeakFrequency);
        gEeprom.FreqChannel[targetVfo] = channel;
        gEeprom.ScreenChannel[targetVfo] = channel;
        RADIO_ConfigureChannel(targetVfo, VFO_CONFIGURE_RELOAD);

        VFO_Info_t *target = &gEeprom.VfoInfo[targetVfo];
        target->FrequencyReverse = false;
        target->pRX = &target->freq_config_RX;
        target->pTX = &target->freq_config_TX;
        target->freq_config_RX.Frequency = selectedPeakFrequency;
        target->Modulation = settings.modulationType;
        target->CHANNEL_BANDWIDTH = settings.listenBw;
        target->STEP_SETTING = SpectrumNearestStep(GetScanStep());
        target->StepFrequency = gStepFrequencyTable[target->STEP_SETTING];
        RADIO_ApplyOffset(target);

        gRequestSaveVFO = true;
        gRequestSaveChannel = 1;
        gVfoConfigureMode = VFO_CONFIGURE;
    }

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
    if (!spectrumChannelMode)
        SaveSettings();
#endif
#ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
    // Peak selection exits Spectrum and returns to the normal radio screen.
    // Do not leave the persisted Spectrum resume state active, otherwise the
    // next power-on opens Spectrum again instead of the main screen.
    gEeprom.CURRENT_STATE = 0;
    SETTINGS_WriteCurrentState();
#endif
    isInitialized = false;
}

// Scan info

static void ResetScanStats()
{
    scanInfo.rssi = 0;
    scanInfo.rssiMax = 0;
    scanInfo.rssiMin = RSSI_MAX_VALUE;
    scanInfo.iPeak = 0;
    scanInfo.fPeak = 0;
    sweepRssiSum = 0;
    sweepRssiCount = 0;
}

static void ResetManualSpectrumScale(void)
{
    settings.dbMin = -128;
    settings.dbMax = -97;
    spectrumScaleReady = false;
}

// Resets scan position and stats without touching the radio — safe to call
// on every sweep restart because scanReg30 and the RF filter path remain
// valid as long as the scan range hasn't changed.
static void InitScanPosition()
{
    ResetScanStats();
    // A normal sweep restart completes any pending MR seek.
    scanInfo.seekSkip = 0;
    scanInfo.scanStep = GetScanStep();
    scanInfo.measurementsCount = GetStepsCount();
    if (scanInfo.measurementsCount > ARRAY_SIZE(rssiHistory))
        memset(wideSweepRssi, 0, sizeof(wideSweepRssi));
    bool startFromLeft = scanStartFromLeft;
#if SPECTRUM_INTERLACE_LARGE_SWEEPS
    interlacePhase = 0;
    interlaceStride = 1;
    if (scanInfo.measurementsCount > ARRAY_SIZE(rssiHistory))
    {
        // Keep interlaced scans deterministic from the left edge.
        startFromLeft = true;
        interlaceStride =
            (scanInfo.measurementsCount + ARRAY_SIZE(rssiHistory) - 1) /
            ARRAY_SIZE(rssiHistory);
    }
#endif
    if (!startFromLeft && scanInfo.measurementsCount > 1)
    {
        scanInfo.i = scanInfo.measurementsCount - 1;
        scanInfo.f = spectrumChannelMode ? SpectrumChannelFrequencyAt(scanInfo.i)
                                         : GetFEnd();
        scanForward = false;
    }
    else
    {
        scanInfo.i = 0;
        scanInfo.f = spectrumChannelMode ? SpectrumChannelFrequencyAt(0)
                                         : GetFStart();
        scanForward = true;
    }
    scanReturnPending = scanInfo.measurementsCount > 1;
}

static void InitScan()
{
    InitScanPosition();

    // Cache the band-select LNA and REG_30 for the upcoming sweep.
    // SetFScan() will use these cached values, saving 3 SPI ops per step.
    // Mask bit 9 (AF DAC enable) so the cached value is always correct for
    // scanning regardless of whether audio was on when InitScan() was called
    // (RelaunchScan calls InitScan before ToggleRX(false)).
    BK4819_PickRXFilterPathBasedOnFrequency(scanInfo.f);
    scanReg30 = BK4819_ReadRegister(BK4819_REG_30) & ~(1u << 9);
}

static void ResetBlacklist()
{
    for (int i = 0; i < 128; ++i)
    {
        if (rssiHistory[i] == RSSI_MAX_VALUE)
            rssiHistory[i] = 0;
    }
    memset(blacklistFreqs, 0, sizeof(blacklistFreqs));
    blacklistFreqsWrite = 0;
    blacklistFreqsCount = 0;
}

static void RelaunchScan()
{
    InitScan();
    ResetPeak();
    ToggleRX(false);
    /* ToggleRX(false) intentionally returns early when RX is already off.
     * On entry/reset, however, RADIO_SetModulation()/listenBw may have left
     * REG_43 in listening bandwidth.  Force the scan filter here so the
     * initial noise reference is measured under the same conditions as every
     * post-RX sweep. */
    BK4819_WriteRegister(BK4819_REG_43, GetBWRegValueForScan());
#ifdef SPECTRUM_AUTOMATIC_SQUELCH
    if (!manualSetFlag)
        settings.rssiTriggerLevel = RSSI_MAX_VALUE;
#endif
    preventKeypress = true;
    scanInfo.rssiMin = RSSI_MAX_VALUE;
    memset(peakHoldY,   PEAK_HOLD_INIT, sizeof(peakHoldY));
    memset(peakHoldAge, 0,              sizeof(peakHoldAge));

}

static void UpdateScanInfo()
{
    if (scanInfo.rssi > scanInfo.rssiMax)
    {
        scanInfo.rssiMax = scanInfo.rssi;
        scanInfo.fPeak = NormalizeScanFrequency(scanInfo.f);
        scanInfo.iPeak = scanInfo.i;
    }

    if (scanInfo.rssi < scanInfo.rssiMin)
        scanInfo.rssiMin = scanInfo.rssi;

    sweepRssiSum += scanInfo.rssi;
    sweepRssiCount++;
}

static void UpdateCompletedSweepScale()
{
    if (initialCalibrationPending || manualSetFlag ||
        sweepRssiCount == 0)
        return;

    // AUTO may adapt once per completed pass. MANUAL never changes its scale
    // implicitly: entering/leaving RX must preserve exactly what the user saw.
    settings.dbMin = Rssi2DBm(scanInfo.rssiMin);
    const int dbMax = settings.dbMax - 10;
    if (settings.dbMin > dbMax)
        settings.dbMin = dbMax;
    redrawStatus = true;
}

static uint16_t GetAutoNoiseEstimate()
{
    if (sweepRssiCount == 0)
        return RSSI_MAX_VALUE;

    // The strongest bin is normally the wanted carrier. Excluding it leaves
    // a representative background level instead of F4HWN's single minimum,
    // which could drag the trigger below ordinary neighbouring bins.
    if (sweepRssiCount > 1 && sweepRssiSum >= scanInfo.rssiMax)
        return (uint16_t)((sweepRssiSum - scanInfo.rssiMax) /
                          (sweepRssiCount - 1));

    return (uint16_t)(sweepRssiSum / sweepRssiCount);
}

static void AutoTriggerLevel()
{
    if (initialCalibrationPending || manualSetFlag)
        return;

    const uint16_t noiseEstimate = GetAutoNoiseEstimate();
    if (noiseEstimate == RSSI_MAX_VALUE)
        return; // no valid measurement yet

    if (autoNoiseFloor == RSSI_MAX_VALUE || settings.rssiTriggerLevel == RSSI_MAX_VALUE)
        autoNoiseFloor = noiseEstimate;
    else
        autoNoiseFloor = (uint16_t)((3u * autoNoiseFloor + noiseEstimate + 2u) >> 2);

    const uint16_t target = autoNoiseFloor + autoTriggerMarginRssi[autoSensitivity];
    const uint16_t oldTrigger = settings.rssiTriggerLevel;
    if (settings.rssiTriggerLevel == RSSI_MAX_VALUE)
    {
        settings.rssiTriggerLevel = target;
        redrawStatus = true;
        return;
    }

    const int16_t diff = (int16_t)target - (int16_t)settings.rssiTriggerLevel;
    const uint16_t absDiff = my_abs(diff);
    if (absDiff > 4)
    {
        const uint16_t step = (absDiff > 12) ? 4 : ((absDiff > 6) ? 2 : 1);
        settings.rssiTriggerLevel += diff < 0 ? -step : step;
    }
    if (settings.rssiTriggerLevel != oldTrigger)
        redrawStatus = true;
}

static void UpdatePeakInfoForce()
{
    peak.t = 0;
    peak.rssi = scanInfo.rssiMax;
    peak.f = scanInfo.fPeak;
    peak.i = scanInfo.iPeak;
    if (peak.f != 0)
        spectrumDisplayFreq = peak.f;
    if (spectrumChannelMode)
        CacheSpectrumChannel(peak.i);
    AutoTriggerLevel();
}

static void UpdatePeakInfo()
{
    if (peak.f == 0 || peak.t >= 1024 || peak.rssi < scanInfo.rssiMax)
        UpdatePeakInfoForce();
}

static uint8_t GetHistorySlot(uint16_t idx)
{
    if (scanInfo.measurementsCount > ARRAY_SIZE(rssiHistory))
    {
        uint32_t slot = (uint32_t)idx * ARRAY_SIZE(rssiHistory) / scanInfo.measurementsCount;
        if (slot >= ARRAY_SIZE(rssiHistory))
            slot = ARRAY_SIZE(rssiHistory) - 1;
        return (uint8_t)slot;
    }
    return (uint8_t)idx;
}

static bool IsWideBufferedSweep(void)
{
    return scanInfo.measurementsCount > ARRAY_SIZE(rssiHistory);
}

static void PublishWideSweep(void)
{
    if (!IsWideBufferedSweep())
        return;

    /* Publish a complete 128-column snapshot at the phase boundary. Zero
     * means the exact representative sample was blacklisted; retain the last
     * valid displayed column instead of creating a moving hole. */
    for (uint8_t slot = 0; slot < ARRAY_SIZE(rssiHistory); slot++)
        if (wideSweepRssi[slot] != 0u)
            rssiHistory[slot] = wideSweepRssi[slot];
}

static void SetRssiHistory(uint16_t idx, uint16_t rssi)
{
    uint8_t slot = GetHistorySlot(idx);

    if (IsWideBufferedSweep())
    {
        /* Wide VFO and Memory scans share a hidden current-sweep buffer. Never
         * feed the displayed history back into the next sweep. */
        if (rssi != RSSI_MAX_VALUE && rssi > wideSweepRssi[slot])
            wideSweepRssi[slot] = rssi;
        return;
    }

    if (rssi == RSSI_MAX_VALUE)
    {
        rssiHistory[slot] = RSSI_MAX_VALUE;
        return;
    }

    uint16_t prev = rssiHistory[slot];

    if (scanInfo.measurementsCount > ARRAY_SIZE(rssiHistory))
    {
        if (prev == RSSI_MAX_VALUE)
            return;
        // Memory/range scans may still exceed the 128-column history.
        if (rssi >= prev)
            rssiHistory[slot] = rssi;
        else
            rssiHistory[slot] = prev - ((prev - rssi) >> 4);
        return;
    }
    // Armel VFO behaviour: instant attack, fast fall for a stable display.
    if (rssi >= prev)
        rssiHistory[slot] = rssi;
    else
        rssiHistory[slot] = (prev + rssi) >> 1;
}

static void Measure()
{
    const bool statusRssiWasInvalid =
        scanInfo.rssi == 0 || scanInfo.rssi == RSSI_MAX_VALUE;
    uint16_t rssi = scanInfo.rssi = GetRssi();
    SetRssiHistory(scanInfo.i, rssi);

    // ResetScanStats() deliberately marks the current RSSI as unavailable
    // while RX hands control back to the sweep. Refresh the status line on
    // the first new measurement; otherwise M--- can remain visible until the
    // slow periodic refresh or a manual trigger adjustment.
    if (statusRssiWasInvalid)
        redrawStatus = true;
}

static void RequestAutoTriggerRecalibration()
{
    if (!manualSetFlag)
    {
        settings.rssiTriggerLevel = RSSI_MAX_VALUE;
        autoNoiseFloor = RSSI_MAX_VALUE;
    }
}

static void RearmRuntimeState()
{
    /* Start from Armel's manual depth; lock the exact floor after the first
     * complete sweep so the whole graph cannot breathe once per cycle. */
    ResetManualSpectrumScale();
    memset(rssiHistory, 0, sizeof(rssiHistory));
    memset(wideSweepRssi, 0, sizeof(wideSweepRssi));
    memset(peakHoldY,   PEAK_HOLD_INIT, sizeof(peakHoldY));
    memset(peakHoldAge, 0,              sizeof(peakHoldAge));
    rssiSmoothed = 0;
    manualDbMaxTimer = 0;

    /* VFO and Memory both begin measuring/displaying immediately. */
    initialCalibrationPending = false;
    
    RelaunchScan();

    redrawScreen = true;
    redrawStatus = true;
}

static void SetScanGeometry(ScanStep step, StepsCount count)
{
    const bool wasCenter = IsCenterMode();
    const uint32_t oldHalf = GetBW() >> 1;
    settings.scanStepIndex = step;
    settings.stepsCount = count;
    const uint32_t half = GetBW() >> 1;
    settings.frequencyChangeStep = half;
    if (wasCenter != IsCenterMode())
        currentFreq = wasCenter ? (currentFreq > half ? currentFreq - half : F_MIN)
                                : currentFreq + oldHalf;
    ClampVfoScanWindow();
}

// Reset spectrum runtime/config to defaults while keeping current frequency
// context (center/range). Persist only fields that are normally saved.
static void ResetSpectrumToDefaults()
{
    monitorMode = false;
    menuState = 0;
    lockAGC = false;

    SetScanGeometry(S_STEP_25_0kHz, STEPS_64);
    settings.listenBw = BK4819_FILTER_BW_WIDE;
    settings.modulationType = gTxVfo->Modulation;
    settings.rssiTriggerLevel = RSSI_MAX_VALUE;
    if (spectrumChannelMode)
        settings.rssiTriggerLevel = SPECTRUM_MR_MANUAL_TRIGGER_RSSI;

    RADIO_SetModulation(settings.modulationType);
    BK4819_SetFilterBandwidth(settings.listenBw, false);

    listenLowCount = 0;
    listenPrevRssi = RSSI_MAX_VALUE;
    scanStartFromLeft = true;

    RearmRuntimeState();
    ResetBlacklist();

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
    if (!spectrumChannelMode)
        SaveSettings();
#endif
}

// Update things by keypress

static uint16_t dbm2rssi(int dBm)
{
    return (dBm + 160 - dBmCorrTable[gRxVfo->Band]) * 2;
}

static void ClampRssiTriggerLevel()
{
    settings.rssiTriggerLevel =
        clamp(settings.rssiTriggerLevel, dbm2rssi(settings.dbMin),
              dbm2rssi(settings.dbMax));
}

static void UpdateDbMax(bool inc)
{
    settings.dbMax = clamp(settings.dbMax + (inc ? 5 : -5),
                           settings.dbMin + 10, 10);
    ClampRssiTriggerLevel();
    manualDbMaxTimer = MANUAL_DBMAX_SWEEPS;
    redrawScreen = true;
    redrawStatus = true;
}

static void UpdateAutoSensitivity(bool inc)
{
    if (inc)
    {
        if (autoSensitivity < AUTO_SENS_STRONG)
            autoSensitivity++;
    }
    else
    {
        if (autoSensitivity > AUTO_SENS_WEAK)
            autoSensitivity--;
    }

    // Force immediate re-calibration to the new profile margin.
    settings.rssiTriggerLevel = RSSI_MAX_VALUE;
    redrawScreen = true;
    redrawStatus = true;
}

static void UpdateRssiTriggerLevel(bool inc)
{
    if (inc)
        settings.rssiTriggerLevel += 2;
    else
        settings.rssiTriggerLevel -= 2;

    if (settings.rssiTriggerLevel > dbm2rssi(settings.dbMax))
        UpdateDbMax(true);
    else
        ClampRssiTriggerLevel();

    redrawScreen = true;
    redrawStatus = true;
}


static void UpdateScanStep(bool inc)
{
    ScanStep step = settings.scanStepIndex;
    if (inc)
        step = step != S_STEP_100_0kHz ? step + 1 : 0;
    else
        step = step != 0 ? step - 1 : S_STEP_100_0kHz;
    SetScanGeometry(step, settings.stepsCount);
    /* Treat every step change as new Armel-style manual scan geometry. */
    settings.rssiTriggerLevel = RSSI_MAX_VALUE;
    RearmRuntimeState();
    ResetBlacklist();
    redrawScreen = true;
}

static void UpdateCurrentFreq(bool inc)
{
    if (inc && currentFreq < F_MAX)
    {
        currentFreq += settings.frequencyChangeStep;
    }
    else if (!inc && currentFreq > F_MIN)
    {
        currentFreq = currentFreq - F_MIN > settings.frequencyChangeStep
                          ? currentFreq - settings.frequencyChangeStep
                          : F_MIN;
    }
    else
    {
        return;
    }
    ClampVfoScanWindow();
    ResetManualSpectrumScale();
    RelaunchScan();
    ResetBlacklist();
    redrawScreen = true;
}

static void UpdateCurrentFreqStill(bool inc)
{
    uint8_t offset = modulationTypeTuneSteps[settings.modulationType];
    uint32_t f = fMeasure;
    if (inc && f < F_MAX)
    {
        f += offset;
    }
    else if (!inc && f > F_MIN)
    {
        f -= offset;
    }
    SetF(f);
    if (!spectrumChannelMode)
        selectedPeakFrequency = f;
    redrawScreen = true;
}

static void ResumeSweepInDirection(bool forward)
{
    // In Memory Spectrum, UP/DOWN during reception seeks from the channel
    // heard and excludes it until the one-cycle search has wrapped.
    const uint16_t heard = (spectrumChannelMode && isListening) ? peak.i + 1u : 0u;

    ToggleRX(false);
    RestoreSpectrumScanRf(true);
    ResetScanStats();
    ResetPeak();
    InitScanPosition();

    if (forward || scanInfo.measurementsCount <= 1)
    {
        scanForward = true;
        scanInfo.i = 0;
        scanInfo.f = spectrumChannelMode ? SpectrumChannelFrequencyAt(0)
                                         : GetFStart();
    }
    else
    {
        scanForward = false;
        scanInfo.i = scanInfo.measurementsCount - 1;
        scanInfo.f = spectrumChannelMode ? SpectrumChannelFrequencyAt(scanInfo.i)
                                         : GetFStart() +
                                               (uint32_t)scanInfo.i * scanInfo.scanStep;
    }

    if (heard)
    {
        scanInfo.seekSkip = heard;
        scanForward = forward;
        scanInfo.i = heard - 1u;
        scanInfo.f = SpectrumChannelFrequencyAt(scanInfo.i);
#if SPECTRUM_INTERLACE_LARGE_SWEEPS
        // A seek follows memory-list order even when the list exceeds 128.
        interlaceStride = 1;
#endif
    }

    newScanStart = false;
    preventKeypress = false;
    redrawScreen = true;
    redrawStatus = true;
}

static void UpdateFreqChangeStep(bool inc)
{
    uint16_t diff = GetScanStep() * 4;
    if (inc && settings.frequencyChangeStep < 200000)
    {
        settings.frequencyChangeStep += diff;
    }
    else if (!inc && settings.frequencyChangeStep > 10000u &&
             settings.frequencyChangeStep > diff)
    {
        settings.frequencyChangeStep -= diff;
    }
    SYSTEM_DelayMs(100);
    redrawScreen = true;
}

static void ToggleModulation()
{
    // Always leave listen mode before changing demod path.
    // This prevents carrying a stale "locked RX" state across modulation
    // changes (notably USB -> FM).
    ToggleRX(false);

    if (settings.modulationType < MODULATION_UKNOWN - 1)
    {
        settings.modulationType++;
    }
    else
    {
        settings.modulationType = MODULATION_FM;
    }
    RADIO_SetModulation(settings.modulationType);

    // Re-arm the Armel-style manual scale for the new modulation profile.
    settings.rssiTriggerLevel = RSSI_MAX_VALUE;

    RearmRuntimeState();
    ResetBlacklist();
}

static void ToggleListeningBW()
{
    if (settings.listenBw == BK4819_FILTER_BW_NARROWER)
    {
        settings.listenBw = BK4819_FILTER_BW_WIDE;
    }
    else
    {
        settings.listenBw++;
    }
    redrawScreen = true;
}

static void ToggleStepsCount()
{
    SetScanGeometry(settings.scanStepIndex,
                    (settings.stepsCount == STEPS_1024)
                        ? STEPS_16
                        : (StepsCount)(settings.stepsCount + 1));
    ResetManualSpectrumScale();
    RelaunchScan();
    ResetBlacklist();
    redrawScreen = true;
}

static void ResetFreqInput()
{
    tempFreq = 0;
    for (int i = 0; i < 10; ++i)
    {
        freqInputString[i] = '-';
    }
}

static void FreqInput()
{
    freqInputIndex = 0;
    freqInputDotIndex = 0;
    ResetFreqInput();
    SetState(FREQ_INPUT);
}

static void UpdateFreqInput(KEY_Code_t key)
{
    if (key != KEY_EXIT && freqInputIndex >= 10)
    {
        return;
    }
    if (key == KEY_STAR)
    {
        if (freqInputIndex == 0 || freqInputDotIndex)
        {
            return;
        }
        freqInputDotIndex = freqInputIndex;
    }
    if (key == KEY_EXIT)
    {
        freqInputIndex--;
        if (freqInputDotIndex == freqInputIndex)
            freqInputDotIndex = 0;
    }
    else
    {
        freqInputArr[freqInputIndex++] = key;
    }

    ResetFreqInput();

    uint8_t dotIndex =
        freqInputDotIndex == 0 ? freqInputIndex : freqInputDotIndex;

    KEY_Code_t digitKey;
    for (int i = 0; i < 10; ++i)
    {
        if (i < freqInputIndex)
        {
            digitKey = freqInputArr[i];
            freqInputString[i] = digitKey <= KEY_9 ? '0' + digitKey - KEY_0 : '.';
        }
        else
        {
            freqInputString[i] = '-';
        }
    }

    uint32_t base = 100000; // 1MHz in BK units
    for (int i = dotIndex - 1; i >= 0; --i)
    {
        tempFreq += (freqInputArr[i] - KEY_0) * base;
        base *= 10;
    }

    base = 10000; // 0.1MHz in BK units
    if (dotIndex < freqInputIndex)
    {
        for (int i = dotIndex + 1; i < freqInputIndex; ++i)
        {
            tempFreq += (freqInputArr[i] - KEY_0) * base;
            base /= 10;
        }
    }
    redrawScreen = true;
}

static void Blacklist()
{
    // Immediately after a restart no peak exists; do not accidentally exclude
    // the first position of the newly selected list.
    if (peak.f == 0)
        return;

    blacklistFreqs[blacklistFreqsWrite] = peak.i;
    blacklistFreqsWrite = (blacklistFreqsWrite + 1u) % ARRAY_SIZE(blacklistFreqs);
    if (blacklistFreqsCount < ARRAY_SIZE(blacklistFreqs))
        blacklistFreqsCount++;

    // A history slot represents several exact frequencies above 128 samples.
    // Blank it only in 1:1 modes; otherwise a single blacklist action would
    // hide and skip up to eight adjacent frequencies at 1024 samples.
    if (scanInfo.measurementsCount <= ARRAY_SIZE(rssiHistory))
        SetRssiHistory(peak.i, RSSI_MAX_VALUE);
    ResetPeak();
    ToggleRX(false);
    RestoreSpectrumScanRf(true);
    ResetScanStats();
}

static bool IsBlacklisted(uint16_t idx)
{
    for (uint8_t i = 0; i < blacklistFreqsCount; i++)
        if (blacklistFreqs[i] == idx)
            return true;
    return false;
}

// Draw things

// Integer square root (for sugar map non-linear compression)
static uint8_t iSqrt(uint16_t n)
{
    if (n == 0) return 0;
    uint16_t x = n;
    uint16_t y = (x + 1) >> 1;
    while (y < x) { x = y; y = (x + n / x) >> 1; }
    return (uint8_t)x;
}

static bool IsRssiHistoryInvalid(uint16_t rssi)
{
    // rssiHistory is cleared to 0 on (re)entry; treat it as "not measured yet"
    // so the renderer does not draw an artificial horizontal baseline.
    return rssi == 0 || rssi == RSSI_MAX_VALUE;
}

// applied x2 to prevent initial rounding.
// A mild square-root compression (sugar map) is applied so that weak signals
// occupy more of the display height while strong peaks are not clipped.
uint8_t Rssi2PX(uint16_t rssi, uint8_t pxMin, uint8_t pxMax)
{
    const int DB_MIN = settings.dbMin * 2;
    // A corrupt/partially migrated scale must not collapse the divisor or
    // push the trace outside the graph. Keep at least the normal 10 dB span.
    const int DB_MAX = (settings.dbMax >= settings.dbMin + 10)
                           ? settings.dbMax * 2
                           : DB_MIN + 20;
    const int DB_RANGE = DB_MAX - DB_MIN;

    const uint8_t PX_RANGE = pxMax - pxMin;

    int dbm = clamp(Rssi2DBm(rssi) * 2, DB_MIN, DB_MAX);

    // Linear 0..PX_RANGE position
    uint8_t linear = (uint8_t)(((dbm - DB_MIN) * PX_RANGE + DB_RANGE / 2) / DB_RANGE);

    // Square-root compression: sqrt(linear * PX_RANGE) rescaled to PX_RANGE
    uint8_t compressed = iSqrt((uint16_t)linear * PX_RANGE);

    // Blend 50/50 between linear and compressed for a subtle effect
    return ((uint16_t)linear + compressed) / 2 + pxMin;
}

uint8_t Rssi2Y(uint16_t rssi)
{
    // Reserve DrawingEndY for the bottom axis. Mapping the weakest value to
    // the preceding row keeps the crest visible instead of merging it with
    // the axis/ticks. The top still cannot overdraw the frequency display in
    // gFrameBuffer[0] (pixels 0-7).
    const uint8_t graphHeight = SPECTRUM_GRAPH_BOTTOM_Y - DrawingTopY;
    uint8_t height = Rssi2PX(rssi, 0, graphHeight);
    if (height > graphHeight)
        height = graphHeight;
    return SPECTRUM_GRAPH_BOTTOM_Y - height;
}

// Resolve the RSSI value at fractional sample index (Q8 fixed-point) using
// linear interpolation. Blacklisted samples (RSSI_MAX_VALUE) are skipped by
// falling back to the other neighbour; if both are blacklisted, returns
// RSSI_MAX_VALUE so the caller can skip the column.
static uint16_t InterpolateRssi(uint8_t bars, uint16_t pos256)
{
    uint8_t i = pos256 >> 8;
    uint8_t frac = pos256 & 0xFF;

    if (i >= bars - 1)
    {
        i = bars - 1;
        frac = 0;
    }

    uint16_t rssiA = rssiHistory[i];
    uint16_t rssiB = rssiHistory[(i + 1 < bars) ? (i + 1) : i];

    if (IsRssiHistoryInvalid(rssiA) && IsRssiHistoryInvalid(rssiB))
        return RSSI_MAX_VALUE;
    if (IsRssiHistoryInvalid(rssiA))
        return rssiB;
    if (IsRssiHistoryInvalid(rssiB))
        return rssiA;

    return ((uint32_t)rssiA * (256 - frac) + (uint32_t)rssiB * frac) >> 8;
}

// Sentinel value in topY[] to mark a column that should not be drawn
// (blacklisted RSSI sample on both neighbours).
#define SPECTRUM_TOPY_SKIP 0xFF

// Half-step bridging helper: compute crestTop/crestBot for column x
// from a topY-like array.
static void CalcCrest(const uint8_t *yArr, uint8_t x,
                      uint8_t *crestTop, uint8_t *crestBot)
{
    uint8_t y0 = yArr[x];
    *crestTop = y0;
    *crestBot = y0;

    bool goBack = true;
    uint8_t n = 0;

    if (x > 0) {
        n = yArr[x - 1];
        goto Start;
    }

Back:
    goBack = false;

    if (x + 1 < 128) {
        n = yArr[x + 1];
        goto Start;
    }

    return;

Start:
    if (n != SPECTRUM_TOPY_SKIP && n <= SPECTRUM_GRAPH_BOTTOM_Y) {
        uint8_t mid = (y0 + n + 1) >> 1;
        if (mid < *crestTop) *crestTop = mid;
        if (mid > *crestBot) *crestBot = mid;
    }

    if (goBack)
        goto Back;
}

// Draw the spectrum curve (solid crest + checkerboard body) and the peak hold
// dotted trace.  Both use the same half-step bridging so the peak hold crest
// shape mirrors the live crest exactly, just rendered with a dotted pattern.
static void DrawSpectrumCurve(const uint8_t *topY)
{
    // Pass 1: update peakHoldY[] from topY[] before rendering so that the
    // bridging in Pass 2 already sees fully-updated neighbour values.
    for (uint8_t x = 0; x < 128; x++)
    {
        uint8_t y0 = topY[x];
        if (y0 == SPECTRUM_TOPY_SKIP || y0 > SPECTRUM_GRAPH_BOTTOM_Y) {
            peakHoldY[x] = PEAK_HOLD_INIT;
            continue;
        }

        uint8_t ph = peakHoldY[x];
        if (ph == PEAK_HOLD_INIT || y0 <= ph)
        {
            peakHoldY[x]        = y0;
            peakHoldAge[x >> 1] = 0;
        }
        else
        {
            if (peakHoldAge[x >> 1] < PEAK_HOLD_DELAY) {
                if (!(x & 1)) peakHoldAge[x >> 1]++;
            } else {
                ph += 2;
                peakHoldY[x] = (ph <= SPECTRUM_GRAPH_BOTTOM_Y) ? ph : PEAK_HOLD_INIT;
            }
        }
    }

    // Pass 2: draw live curve (solid) then peak hold (dotted).
    for (uint8_t x = 0; x < 128; x++)
    {
        // --- Live spectrum crest + body ---
        uint8_t y0 = topY[x];
        if (y0 != SPECTRUM_TOPY_SKIP && y0 <= SPECTRUM_GRAPH_BOTTOM_Y)
        {
            uint8_t crestTop, crestBot;
            CalcCrest(topY, x, &crestTop, &crestBot);

            // Solid crest contour.
            for (uint8_t y = crestTop; y <= crestBot; y++)
                PutPixel(x, y, true);

            // Checkerboard body below the crest.
            for (uint8_t y = crestBot + 1; y <= SPECTRUM_GRAPH_BOTTOM_Y; y++)
                if (((x + y) & 1) == 0)
                    PutPixel(x, y, true);
        }

        // --- Peak hold dotted crest ---
        uint8_t ph = peakHoldY[x];
        if (ph != PEAK_HOLD_INIT && ph <= SPECTRUM_GRAPH_BOTTOM_Y)
        {
            uint8_t phTop, phBot;
            CalcCrest(peakHoldY, x, &phTop, &phBot);

            // Dotted crest: checkerboard pattern over the full crest range.
            for (uint8_t y = phTop; y <= phBot; y++)
                if (((x + y) & 1) == 0)
                    PutPixel(x, y, true);
        }
    }
}

// Spatial smoothing: 3-bin moving average on topY for a cleaner curve.
// Only averages valid (non-SKIP) neighbours.
static void SmoothTopY(uint8_t *topY)
{
    uint8_t prev = topY[0];
    for (uint8_t x = 1; x < 127; x++)
    {
        uint8_t cur = topY[x];
        uint8_t next = topY[x + 1];
        if (cur == SPECTRUM_TOPY_SKIP) {
            prev = cur;
            continue;
        }
        uint16_t sum = cur;
        uint8_t n = 1;
        if (prev != SPECTRUM_TOPY_SKIP) { sum += prev; n++; }
        if (next != SPECTRUM_TOPY_SKIP) { sum += next; n++; }
        prev = cur;                       // save unsmoothed value for next iteration
        topY[x] = (sum + n / 2) / n;     // rounded average
    }
}

// Fill topY[0..127] by linear interpolation of `bars` RSSI samples across the
// 128 display columns. Invalid (blacklisted) samples become SPECTRUM_TOPY_SKIP.
static void BuildSpectrumTopY(uint8_t *topY, uint8_t bars)
{
    if (bars == 0)
    {
        for (uint8_t x = 0; x < 128; x++)
            topY[x] = SPECTRUM_TOPY_SKIP;
        return;
    }

    if (bars == 1)
    {
        uint16_t rssi = rssiHistory[0];
        uint8_t y = IsRssiHistoryInvalid(rssi) ? SPECTRUM_TOPY_SKIP : Rssi2Y(rssi);
        for (uint8_t x = 0; x < 128; x++)
            topY[x] = y;
        return;
    }

    // Exact at both endpoints; the old truncated per-column step placed the
    // rightmost column between the last two samples.
    const uint32_t span256 = (uint32_t)(bars - 1) << 8;

    for (uint8_t x = 0; x < 128; x++)
    {
        uint16_t rssi = InterpolateRssi(
            bars, (uint16_t)(((x * 129u + 1u) * span256) >> 14));
        topY[x] = (rssi == RSSI_MAX_VALUE) ? SPECTRUM_TOPY_SKIP : Rssi2Y(rssi);
    }
}

static void BuildCurrentSpectrumTopY(uint8_t *topY)
{
#ifdef ENABLE_FEAT_F4HWN
    uint16_t steps = GetStepsCount();
    // max bars at 128 to correctly draw larger numbers of samples
    uint8_t bars = (steps > 128) ? 128 : steps;
#else
    uint16_t stepCount = GetStepsCount();
    uint8_t bars = (stepCount > 128u) ? 128u : (uint8_t)stepCount;
    if (bars == 0)
        bars = 1;
#endif

    BuildSpectrumTopY(topY, bars);
    // Skip cosmetic smoothing in manual mode so the rendered curve matches
    // the raw RSSI used by the squelch detector — narrow peaks must visibly
    // cross the trigger line when the radio opens the squelch.
    if (!manualSetFlag)
        SmoothTopY(topY);
}

static void DrawStatus()
{
    if (manualSetFlag)
    {
        char curStr[6];
        char trigStr[6];

        if (IsRssiHistoryInvalid(scanInfo.rssi))
            sprintf(curStr, "--");
        else
            sprintf(curStr, "%d", Rssi2DBm(scanInfo.rssi));

        if (monitorMode || settings.rssiTriggerLevel == RSSI_MAX_VALUE)
            sprintf(trigStr, "--");
        else
            sprintf(trigStr, "%d", Rssi2DBm(settings.rssiTriggerLevel));

        sprintf(String, "M%s/%s", curStr, trigStr);
    }
    else
    {
        // In AUTO, keep mode/profile display only (no current/trigger pair).
        sprintf(String, "A:%s %c", autoSensitivityLabel[autoSensitivity],
                scanForward ? '>' : '<');
    }
    
    GUI_DisplaySmallest(String, 0, 1, true, true);

    if (spectrumChannelMode && spectrumDisplayName[0])
        UI_PrintStringSmallBufferNormal(spectrumDisplayName, gStatusLine + 40);

    // Use the exact same battery outline, level bars and low-battery blink as
    // the normal radio status bar. Spectrum intentionally omits the optional
    // voltage/percentage text and shows only the icon.
    UI_DrawBattery(gStatusLine + LCD_WIDTH - sizeof(BITMAP_BatteryLevel1),
                   gBatteryDisplayLevel, gLowBatteryBlink);
}

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
static void ShowChannelName(uint32_t f)
{
    static uint32_t channelF = 0;
    static char channelName[12]; 
    f = NormalizeScanFrequency(f);

    // Channel name starts at x=40, leaving room for the dBm string on
    // the left and the normal-radio battery icon on the right. Clear only up
    // to the battery's actual first column; clearing to the old x=116 custom
    // icon position erased five columns of the 17-pixel standard battery and
    // made its left edge blink whenever the VFO channel name was refreshed.
    const uint8_t batteryX = LCD_WIDTH - sizeof(BITMAP_BatteryLevel1);
    memset(&gStatusLine[40], 0, batteryX - 40u);

    if (isListening)
    {
        if (f != channelF) {
            channelF = f;
            unsigned int i;
            channelName[0] = 0;
            for (i = 0; IS_MR_CHANNEL(i); i++)
            {
                if (RADIO_CheckValidChannel(i, false, 0))
                {
                    if (SETTINGS_FetchChannelFrequency(i) == channelF)
                    {
                        SETTINGS_FetchChannelName(channelName, i);
                        break;
                    }
                }
            }
        }
        if (channelName[0] != 0) {
            UI_PrintStringSmallBufferNormal(channelName, gStatusLine + 40);
        }
    }

    ST7565_BlitStatusLine();
}
#endif

static int FormatFrequency(uint32_t freq, char *buffer) {
    return sprintf(buffer, "%u.%05u", freq / 100000, freq % 100000);
}

static void DrawF(uint32_t f)
{
    f = NormalizeScanFrequency(f);
    FormatFrequency(f, String);
    if (spectrumChannelMode)
        GUI_DisplaySmallest(String, 41, 1, false, true);
    else
        UI_PrintStringSmallNormal(String, 41, 41, 0);

    const uint8_t modulation = spectrumChannelMode
                                   ? spectrumDisplayModulation
                                   : settings.modulationType;
    sprintf(String, "%3s", gModulationStr[modulation]);
    GUI_DisplaySmallest(String, 116, 1, false, true);
    if (!spectrumChannelMode)
    {
        sprintf(String, "%4sk", bwOptions[settings.listenBw]);
        GUI_DisplaySmallest(String, 108, 7, false, true);
    }

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
    if (!spectrumChannelMode)
        ShowChannelName(f);
#endif
}

static void DrawNums()
{

    if (currentState == SPECTRUM)
    {
        if (spectrumChannelMode)
        {
            char *p = String;
            if (spectrumList == 0)
            {
                *p++ = 'O'; *p++ = 'F'; *p++ = 'F';
            }
            else if (spectrumList > MR_CHANNELS_LIST)
            {
                *p++ = 'A'; *p++ = 'L'; *p++ = 'L';
            }
            else
            {
                const char *name = gListName[spectrumList - 1u];
                if (IsEmptyName(name, sizeof(gListName[0])))
                {
                    *p++ = (char)('0' + spectrumList / 10u);
                    *p++ = (char)('0' + spectrumList % 10u);
                }
                else
                    for (uint8_t i = 0; i < 3u && name[i]; i++)
                        *p++ = name[i];
            }
            *p++ = ' ';
            sprintf(p, "%u", GetStepsCount());
            GUI_DisplaySmallest(String, 0, 1, false, true);
        }
        else
        {
#ifdef ENABLE_SCAN_RANGES
        sprintf(String, "%ux", gScanRangeStart ? GetStepsCountDisplay() : GetStepsCount());
#else
        sprintf(String, "%ux", GetStepsCount());
#endif
        GUI_DisplaySmallest(String, 0, 1, false, true);
        sprintf(String, "%u.%02uk", GetScanStep() / 100, GetScanStep() % 100);
        GUI_DisplaySmallest(String, 0, 7, false, true);
        }

    }

    if (spectrumChannelMode)
    {
        // Positions inside the selected list, matching KleanFW's Memory
        // Spectrum rather than showing unrelated absolute MR numbers.
        GUI_DisplaySmallest("M:1", 0, 49, false, true);
        const int len = sprintf(String, "M:%u", spectrumChannelCount);
        GUI_DisplaySmallest(String, 128 - len * 4, 49, false, true);
        return;
    }

    if (IsCenterMode())
    {
        sprintf(String, "%u.%05u \x7F%u.%02uk", currentFreq / 100000,
                currentFreq % 100000, settings.frequencyChangeStep / 100,
                settings.frequencyChangeStep % 100);
        GUI_DisplaySmallest(String, 36, 49, false, true);
    }
    else
    {
        FormatFrequency(GetFStart(), String);
        GUI_DisplaySmallest(String, 0, 49, false, true);

#ifdef ENABLE_SCAN_RANGES
        if (gScanRangeStart)
        {
            // Scan-range mode: UP/DOWN are blocked, frequencyChangeStep is unused.
            // Show the visible bandwidth instead, which is meaningful here.
            uint32_t bw = gScanRangeStop - gScanRangeStart;
            sprintf(String, "%u.%02uk", bw / 100, bw % 100);
        }
        else
#endif
        {
            sprintf(String, "\x7F%u.%02uk", settings.frequencyChangeStep / 100,
                    settings.frequencyChangeStep % 100);
        }
        GUI_DisplaySmallest(String, 48, 49, false, true);

        const int len = FormatFrequency(GetFEnd(), String);
        GUI_DisplaySmallest(String, 129 - 4 * len, 49, false, true);
    }
}

static bool SpectrumColumnAtOrAboveY(const uint8_t *topY, uint8_t x, uint8_t y)
{
    int8_t start = (x > 0) ? -1 : 0;
    int8_t end = (x < 127) ? 1 : 0;

    for (int8_t dx = start; dx <= end; dx++)
    {
        uint8_t n = x + dx;
        if (topY[n] != SPECTRUM_TOPY_SKIP && topY[n] <= y + 1)
            return true;
        if (peakHoldY[n] != PEAK_HOLD_INIT && peakHoldY[n] <= y + 1)
            return true;
    }

    return false;
}

static void DrawRssiTriggerLevel(const uint8_t *topY)
{
    if (settings.rssiTriggerLevel == RSSI_MAX_VALUE || monitorMode)
        return;
    // Both VFO's widest step label and MR's three-character list plus count
    // fit before this point, so the dotted trigger never crosses their text.
    const uint8_t leftTextX = 34u;
    uint8_t y = Rssi2Y(GetOpenLevel());
    for (uint8_t x = 0; x < 128; x += 2)
    {
        if (SpectrumColumnAtOrAboveY(topY, x, y))
            continue;
        if (y <= 12 && (x < leftTextX || x >= 114))
            continue;
        if (gFrameBuffer[y / 8][x] & (1 << (y % 8)))
            continue;
        PutPixel(x, y, true);
    }
}

static void DrawTicks()
{
    if (spectrumChannelMode)
    {
        for (uint8_t x = 0; x < 128; x += 8)
            gFrameBuffer[5][x] |= 0b00000011;
        gFrameBuffer[5][0] = 0xff;
        gFrameBuffer[5][127] = 0xff;
        return;
    }
    uint32_t f = GetFStart();
    uint32_t span = GetFEnd() - GetFStart();
    uint32_t step = span / 128;
    const uint16_t sampleCount = GetStepsCount();

    // At 512+ samples the frequency-per-pixel interval is large enough that
    // the old modulo tests turn almost every LCD column into a tall tick. Use
    // an increasingly sparse, screen-relative ruler instead: 32 ticks at
    // 512x and 16 at 1024x. 16x..256x retain the original look.
    if (sampleCount >= 512u)
    {
        const uint8_t sparseStride = (uint8_t)(sampleCount / 128u);
        for (uint8_t i = 0; i < 128; i += sparseStride)
        {
            uint8_t barValue = 0b00000001;
            if ((i & 31u) == 0u)
                barValue = 0b00000111;
            else if ((i & 15u) == 0u)
                barValue = 0b00000011;
            gFrameBuffer[5][i] |= barValue;
        }
    }
    else
    {
        const uint8_t pixelStride = sampleCount >= 128u
                                        ? 1u
                                        : (uint8_t)(128u / sampleCount);
        for (uint8_t i = 0; i < 128; i += pixelStride)
        {
            f = GetFStart() + span * i / 128;
            uint8_t barValue = 0b00000001;
            (f % 10000) < step && (barValue |= 0b00000010);
            (f % 50000) < step && (barValue |= 0b00000100);
            (f % 100000) < step && (barValue |= 0b00011000);

            gFrameBuffer[5][i] |= barValue;
        }
    }

    // center
    if (IsCenterMode())
    {
        memset(gFrameBuffer[5] + 62, 0x80, 5);
        gFrameBuffer[5][64] = 0xff;
    }
    else
    {
        memset(gFrameBuffer[5] + 1, 0x80, 3);
        memset(gFrameBuffer[5] + 124, 0x80, 3);

        gFrameBuffer[5][0] = 0xff;
        gFrameBuffer[5][127] = 0xff;
    }
}

static void DrawArrow(uint8_t x)
{
    // Dense wide-span rulers can otherwise join the marker to neighbouring
    // ticks. Clear only the marker's lower five-column field; the y=40 axis
    // and the spectrum graph above it remain untouched.
    if (!spectrumChannelMode && GetStepsCount() >= 512u)
    {
        for (signed i = -2; i <= 2; ++i)
        {
            signed v = x + i;
            if (!(v & 128))
                gFrameBuffer[5][v] &= (uint8_t)~0b01111000;
        }
    }

    for (signed i = -2; i <= 2; ++i)
    {
        signed v = x + i;
        if (!(v & 128))
        {
            gFrameBuffer[5][v] |= (0b01111000 << my_abs(i)) & 0b01111000;
        }
    }
}

static bool GetDirection(KEY_Code_t key) {
    return (key == KEY_UP) ? gEeprom.SET_NAV : !gEeprom.SET_NAV;
}

// Returns true if the key was handled (stop state-specific processing).
static bool OnKeyDownCommon(uint8_t key) {
    bool isTrue = (key == KEY_3 || key == KEY_STAR);

    switch (key)
    {
    case KEY_3:
    case KEY_9:
        if (manualSetFlag)
            UpdateDbMax(isTrue);
        else
            UpdateAutoSensitivity(isTrue);
        return true;
    case KEY_STAR:
    case KEY_F:
        UpdateRssiTriggerLevel(isTrue);
        return true;
    case KEY_0:
        if (!spectrumChannelMode)
            ToggleModulation();
        return true;
    case KEY_6:
        ToggleListeningBW();
        return true;
    case KEY_SIDE2:
        ACTION_BackLightOnDemand();
        redrawStatus = true;
        return true;
    }
    return false;
}

static void OnKeyDown(uint8_t key) {
    bool isTrue = (key == KEY_1 || key == KEY_2);

    switch (key)
    {
    case KEY_1:
    case KEY_7:
        if (!spectrumChannelMode)
            UpdateScanStep(isTrue);
        break;
    case KEY_2:
    case KEY_8:
        if (!spectrumChannelMode)
            UpdateFreqChangeStep(isTrue);
        break;
    case KEY_UP:
    case KEY_DOWN:
        // In MR, a press while receiving seeks the next active channel and
        // wraps around the selected list. Ignore repeats until it finds one.
        if (isListening || spectrumChannelMode) {
            if (isListening || !scanInfo.seekSkip)
                ResumeSweepInDirection(GetDirection(key));
            break;
        }
#ifdef ENABLE_SCAN_RANGES
        if (!gScanRangeStart) {
#endif
        UpdateCurrentFreq(GetDirection(key));
#ifdef ENABLE_SCAN_RANGES
        }
#endif
        break;
    case KEY_SIDE1:
        Blacklist();
        break;
    case KEY_5:
        if (spectrumChannelMode)
            break;
#ifdef ENABLE_SCAN_RANGES
        if (!gScanRangeStart)
#endif
            FreqInput();
        break;
    case KEY_4:
        if (spectrumChannelMode)
        {
            if (isListening)
                RestoreSpectrumScanRf(true);
            // ALL -> each non-empty list -> OFF (every valid channel) -> ALL.
            // This selection is local to Memory Spectrum.
            do
                spectrumList = spectrumList > MR_CHANNELS_LIST ? 1
                             : spectrumList == 0 ? MR_CHANNELS_LIST + 1
                             : (spectrumList + 1) % (MR_CHANNELS_LIST + 1);
            while (spectrumList - 1u < MR_CHANNELS_LIST &&
                   !(RADIO_CheckValidList(spectrumList) && FillSpectrumChannels()));

            LoadSpectrumChannels();
            spectrumDisplayChannel = 0xFFFF;
            CacheSpectrumChannel(0);
            currentFreq = SpectrumChannelFrequencyAt(0);
            RearmRuntimeState();
            ResetBlacklist();
            break;
        }
#ifdef ENABLE_SCAN_RANGES
        if (!gScanRangeStart)
#endif
            ToggleStepsCount();
        break;
    case KEY_PTT:
        if (peak.f == 0)
            break;
        SetState(STILL);
        peakPttArmed = false;
        selectedPeakFrequency = peak.f;
        selectedPeakIndex = peak.i;
        TuneToPeak();
        break;
    case KEY_MENU:
        if (spectrumChannelMode)
            break;
        break;
    case KEY_EXIT:
        if (menuState)
        {
            menuState = 0;
            break;
        }
#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
        if (!spectrumChannelMode)
            SaveSettings();
#endif
#ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
        gEeprom.CURRENT_STATE = 0;
        SETTINGS_WriteCurrentState();
#endif
        DeInitSpectrum();
        break;
    default:
        break;
    }
}

static void OnKeyDownFreqInput(KEY_Code_t key)
{
    switch (key)
    {
    case KEY_0...KEY_9:
    case KEY_STAR:
    case KEY_EXIT:
        if (freqInputIndex == 0 && key == KEY_EXIT)
        {
            SetState(previousState);
            break;
        }
        UpdateFreqInput(key);
        break;
    case KEY_MENU:
        if (tempFreq < F_MIN || tempFreq > F_MAX)
        {
            break;
        }
        SetState(previousState);
        currentFreq = tempFreq;
        if (currentState == SPECTRUM)
        {
            ClampVfoScanWindow();
            ResetBlacklist();
            ResetManualSpectrumScale();
            RelaunchScan();
        }
        else
        {
            SetF(currentFreq);
        }
        break;
    default:
        break;
    }
}

static void OnKeyDownStill(KEY_Code_t key) {
    switch (key)
    {
    case KEY_UP:
    case KEY_DOWN:
        if (menuState) {
            SetRegMenuValue(menuState, GetDirection(key));
            break;
        }
        UpdateCurrentFreqStill(GetDirection(key));
        break;
    case KEY_5:
        if (!spectrumChannelMode)
            FreqInput();
        break;
    case KEY_SIDE1:
        monitorMode = !monitorMode;
        break;
    case KEY_PTT:
        if (peakPttArmed)
            peakExitPending = true;
        break;
    case KEY_MENU:
        menuState = (menuState == ARRAY_SIZE(registerSpecs) - 1) ? 1 : menuState + 1;
        redrawScreen = true;
        break;
    case KEY_EXIT:
        if (!menuState)
        {
            SetState(SPECTRUM);
            lockAGC = false;
            monitorMode = false;
            RestoreSpectrumScanRf(true);
            RelaunchScan();
            break;
        }
        menuState = 0;
        break;
    default:
        break;
    }
}

static void RenderFreqInput() { UI_PrintString(freqInputString, 2, 127, 0, 8); }

static void RenderStatus()
{
    UI_StatusClear();
    DrawStatus();
    ST7565_BlitStatusLine();
}

static void RenderSpectrum()
{
    uint16_t steps = GetStepsCount();
    const uint16_t displayIndex = spectrumChannelMode ? spectrumDisplayOrdinal : peak.i;
    uint8_t arrowX = (steps > 1) ? (uint8_t)(127u * displayIndex / (steps - 1)) : 0;
    uint8_t topY[128];

    BuildCurrentSpectrumTopY(topY);
    DrawTicks();
    DrawArrow(arrowX);
    DrawSpectrumCurve(topY);
    DrawF(spectrumChannelMode ? SpectrumChannelFrequencyAt(displayIndex)
                              : spectrumDisplayFreq);
    DrawNums();
    DrawRssiTriggerLevel(topY);
}

static void RenderStill()
{
    DrawF(fMeasure);

    const uint8_t METER_PAD_LEFT = 3;

    memset(&gFrameBuffer[2][METER_PAD_LEFT], 0b00010000, 121);

    for (int i = 0; i < 121; i += 5)
    {
        gFrameBuffer[2][i + METER_PAD_LEFT] = 0b00110000;
    }

    for (int i = 0; i < 121; i += 10)
    {
        gFrameBuffer[2][i + METER_PAD_LEFT] = 0b01110000;
    }

    uint8_t x = Rssi2PX(rssiSmoothed, 0, 121);
    for (int i = 0; i < x; ++i)
    {
        if (i % 5)
        {
            gFrameBuffer[2][i + METER_PAD_LEFT] |= 0b00000111;
        }
    }

    int dbm = Rssi2DBm(rssiSmoothed);
    uint8_t s = DBm2S(dbm);
    sprintf(String, "S: %u", s);
    GUI_DisplaySmallest(String, 4, 25, false, true);
    sprintf(String, "%d dBm", dbm);
    GUI_DisplaySmallest(String, 28, 25, false, true);

    if (!monitorMode)
    {
        uint8_t x = Rssi2PX(GetOpenLevel(), 0, 121);
        gFrameBuffer[2][METER_PAD_LEFT + x] = 0b11111111;
    }

    const uint8_t PAD_LEFT = 4;
    const uint8_t CELL_WIDTH = 30;
    uint8_t offset = PAD_LEFT;
    uint8_t row = 4;

    for (int i = 0, idx = 1; idx <= 3; ++i, ++idx)
    {
        if (idx == 4)
        {
            row += 2;
            i = 0;
        }
        offset = PAD_LEFT + i * CELL_WIDTH;
        if (menuState == idx)
        {
            for (int j = 0; j < CELL_WIDTH; ++j)
            {
                gFrameBuffer[row][j + offset] = 0xFF;
                gFrameBuffer[row + 1][j + offset] = 0xFF;
            }
        }
        sprintf(String, "%s", registerSpecs[idx].name);
        GUI_DisplaySmallest(String, offset + 2, row * 8 + 2, false,
                            menuState != idx);

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
        sprintf(String, "%ddB", RegOptionDb(idx, GetRegMenuValue(idx)));

        /*
        if(idx == 1)
        {
            sprintf(String, "%ddB", LNAsOptions[GetRegMenuValue(idx)]);
        }
        else if(idx == 2)
        {
            sprintf(String, "%ddB", LNAOptions[GetRegMenuValue(idx)]);
        }
        else if(idx == 3)
        {
            sprintf(String, "%ddB", VGAOptions[GetRegMenuValue(idx)]);
        }
        else if(idx == 4)
        {
            sprintf(String, "%skHz", BPFOptions[(GetRegMenuValue(idx) / 0x2aaa)]);
        }
        */
#else
        sprintf(String, "%u", GetRegMenuValue(idx));
#endif
        GUI_DisplaySmallest(String, offset + 2, (row + 1) * 8 + 1, false,
                            menuState != idx);
    }
}

static void Render()
{
    UI_DisplayClear();

    switch (currentState)
    {
    case SPECTRUM:
        RenderSpectrum();
        break;
    case FREQ_INPUT:
        RenderFreqInput();
        break;
    case STILL:
        RenderStill();
        break;
    }

    // Display blit is done incrementally (one page per tick) — see Tick().
}

static bool HandleUserInput()
{
    kbd.prev = kbd.current;
    kbd.current = KEYBOARD_GetKey();

    if (peakExitPending && kbd.current != KEY_PTT && kbd.prev == KEY_PTT)
    {
        peakExitPending = false;
        ExitToSpectrumPeak();
        return true;
    }

    // The release of the first PTT only arms peak selection. A later PTT is
    // therefore unambiguously the user's second-PTT action.
    if (currentState == STILL && !peakPttArmed &&
        kbd.current != KEY_PTT && kbd.prev == KEY_PTT)
    {
        peakPttArmed = true;
        return true;
    }

    if (kbd.current != KEY_INVALID && kbd.current == kbd.prev)
    {
        if (kbd.counter < 16)
            kbd.counter++;
        else
            kbd.counter -= 3;
        SYSTEM_DelayMs(20);
    }
    else
    {
        kbd.counter = 0;
    }

    // Spectrum MENU key handling:
    // - short press => action on release
    // - long press  => one-shot at counter==16
    if (currentState == SPECTRUM)
    {
        if (kbd.current == KEY_INVALID && kbd.prev == KEY_MENU)
        {
            if (menuKeyPendingShort && !menuKeyLongHandled)
                OnKeyDown(KEY_MENU);
            menuKeyPendingShort = false;
            menuKeyLongHandled = false;
        }
        else if (kbd.current != KEY_MENU && kbd.prev != KEY_MENU)
        {
            menuKeyPendingShort = false;
            menuKeyLongHandled = false;
        }
    }

    if (kbd.counter == 3 || kbd.counter == 16)
    {
        // Follow the normal BLTime rules. EXIT on a dark screen only wakes
        // the display; every other accepted key restarts the countdown.
        if (kbd.current == KEY_EXIT && !BACKLIGHT_IsOn() &&
            gEeprom.BACKLIGHT_TIME > 0)
        {
            BACKLIGHT_TurnOn();
            return true;
        }
        BACKLIGHT_TurnOn();

        if (currentState == SPECTRUM && kbd.current == KEY_MENU)
        {
            if (kbd.counter == 3)
            {
                menuKeyPendingShort = true;
                menuKeyLongHandled = false;
            }
            else if (kbd.counter == 16 && !menuKeyLongHandled)
            {
                menuKeyPendingShort = false;
                menuKeyLongHandled = true;
                ResetSpectrumToDefaults();
            }
            return true;
        }

        if (currentState == FREQ_INPUT)
            OnKeyDownFreqInput(kbd.current);

        else if (!OnKeyDownCommon(kbd.current)) {
            if (currentState == SPECTRUM)
                OnKeyDown(kbd.current);
            else if (currentState == STILL)
                OnKeyDownStill(kbd.current);
        }
    }

    return true;
}

static void Scan()
{
    uint8_t slot = GetHistorySlot(scanInfo.i);

    if (scanInfo.i + 1u != scanInfo.seekSkip
        && (scanInfo.measurementsCount > ARRAY_SIZE(rssiHistory) ||
            rssiHistory[slot] != RSSI_MAX_VALUE)
        && !IsBlacklisted(scanInfo.i)
    )
    {
        SetFScan(scanInfo.f);
        // Stored memories may jump hundreds of MHz between adjacent entries.
        // Give the PLL/AGC a short settling window before reading RSSI.
        if (spectrumChannelMode)
            SYSTICK_DelayUs(1000);
        Measure();
        UpdateScanInfo();
    }
}

static void NextScanStep()
{
    ++peak.t;
    if (scanForward) {
        ++scanInfo.i;
        scanInfo.f = spectrumChannelMode ? SpectrumChannelFrequencyAt(scanInfo.i)
                                         : scanInfo.f + scanInfo.scanStep;
    } else {
        --scanInfo.i;
        scanInfo.f = spectrumChannelMode ? SpectrumChannelFrequencyAt(scanInfo.i)
                                         : scanInfo.f - scanInfo.scanStep;
    }
}

#if SPECTRUM_INTERLACE_LARGE_SWEEPS
static bool UseInterlacedSweep()
{
    return scanInfo.measurementsCount > ARRAY_SIZE(rssiHistory) &&
           interlaceStride > 1;
}

static bool NextScanStepInterlaced()
{
    uint16_t next = scanInfo.i + interlaceStride;

    if (next < scanInfo.measurementsCount)
    {
        scanInfo.i = next;
        scanInfo.f = spectrumChannelMode ? SpectrumChannelFrequencyAt(scanInfo.i)
                                         : scanInfo.f + (uint32_t)interlaceStride * scanInfo.scanStep;
        return false;
    }

    for (uint16_t phase = interlacePhase + 1; phase < interlaceStride; ++phase)
    {
        if (phase < scanInfo.measurementsCount)
        {
            interlacePhase = phase;
            scanInfo.i = phase;
            scanInfo.f = spectrumChannelMode ? SpectrumChannelFrequencyAt(phase)
                                             : GetFStart() + (uint32_t)phase * scanInfo.scanStep;
            return false;
        }
    }

    interlacePhase = 0;
    return true;
}
#endif

static void FinalizeCompletedSweep()
{
    const bool wasInitialCalibration = initialCalibrationPending;

    if (! (scanInfo.measurementsCount >> 7)) // if (scanInfo.measurementsCount < 128)
        memset(&rssiHistory[scanInfo.measurementsCount], 0,
               sizeof(rssiHistory) - scanInfo.measurementsCount * sizeof(rssiHistory[0]));

    if (!spectrumScaleReady && scanInfo.rssiMin != RSSI_MAX_VALUE)
    {
        settings.dbMin = Rssi2DBm(scanInfo.rssiMin);
        const int highestFloor = settings.dbMax - 10;
        if (settings.dbMin > highestFloor)
            settings.dbMin = highestFloor;
        spectrumScaleReady = true;
        redrawScreen = true;
        redrawStatus = true;
    }

    if (initialCalibrationPending)
    {
        // Build a useful initial view from the representative background, not
        // from the strongest bin (which may already contain a real carrier).
        const uint16_t noise = GetAutoNoiseEstimate();
        if (noise != RSSI_MAX_VALUE)
        {
            const int noiseDbm = Rssi2DBm(noise);
            // Anchor the bottom below the weakest value actually seen in the
            // reference sweep. Average noise alone can put quieter bins below
            // dbMin, especially for MR channels spanning different bands.
            int floorDbm = noiseDbm - 5;
            if (scanInfo.rssiMin != RSSI_MAX_VALUE)
            {
                const int measuredFloorDbm = Rssi2DBm(scanInfo.rssiMin) - 3;
                if (measuredFloorDbm < floorDbm)
                    floorDbm = measuredFloorDbm;
            }
            settings.dbMin = floorDbm;
            settings.dbMax = noiseDbm + 45;
            if (settings.dbMax < settings.dbMin + 10)
                settings.dbMax = settings.dbMin + 10;
            if (settings.dbMax > 10)
                settings.dbMax = 10;

            // NORMAL is +20 dB over the measured background. The existing
            // +2 dB open hysteresis means RX actually opens about 22 dB above
            // noise. dbMax remains another 25 dB above the trigger so the
            // threshold line is clearly separated from the top of the graph.
            settings.rssiTriggerLevel =
                noise + autoTriggerMarginRssi[AUTO_SENS_NORMAL];
        }
        initialCalibrationPending = false;
        preventKeypress = false;
        redrawScreen = true;
        redrawStatus = true;
    }

    // Auto-adjust dbMax unless the user has overridden it manually.
    if (manualDbMaxTimer > 0) {
        if (--manualDbMaxTimer == 0)
            redrawStatus = true;
    } else if (!manualSetFlag && !wasInitialCalibration) {
        int newMax = Rssi2DBm(scanInfo.rssiMax) + 5;
        int dbMin = settings.dbMin + 10;
        if (newMax < dbMin)
            newMax = dbMin;
        if (newMax > 10)
            newMax = 10;
        settings.dbMax = newMax;
    }

    // Next full sweep starts from the opposite side to avoid directional bias.
    scanStartFromLeft = !scanStartFromLeft;
    newScanStart = true;
}

static void UpdateScan()
{
    Scan();

#if SPECTRUM_INTERLACE_LARGE_SWEEPS
    if (UseInterlacedSweep())
    {
        bool atEnd = (scanInfo.i + interlaceStride >= scanInfo.measurementsCount);

        if (!atEnd)
        {
            ++peak.t;
            (void)NextScanStepInterlaced();
            return;
        }

        preventKeypress = initialCalibrationPending;

        UpdateCompletedSweepScale();
        UpdatePeakInfo();
        if (!initialCalibrationPending && IsPeakOverOpenLevel())
        {
            ToggleRX(true);
            TuneToPeak();
            return;
        }

        ++peak.t;
        if (!NextScanStepInterlaced())
            return;

        /* All phases are complete: replace the displayed trace atomically.
         * Keeping the previous full trace during acquisition avoids both
         * moving gaps and the phase-by-phase flattening of max aggregation. */
        PublishWideSweep();
        FinalizeCompletedSweep();
        return;
    }
#endif

    // A seek ends as soon as a channel crosses the same threshold that opens
    // RX. Mark its pass partial so auto scale/trigger retain their values.
    bool atEnd = (scanInfo.seekSkip && scanInfo.rssi >= GetOpenLevel() &&
                  (sweepRssiCount = 0, true)) ||
                 (scanForward ? (scanInfo.i >= scanInfo.measurementsCount - 1)
                              : (scanInfo.i == 0));

    if (!atEnd)
    {
        NextScanStep();
        return;
    }

    // End of half-sweep: unlock keypad; Render() fires on its own timer.
    preventKeypress = initialCalibrationPending;

    UpdateCompletedSweepScale();
    UpdatePeakInfo();
    if (!initialCalibrationPending && IsPeakOverOpenLevel())
    {
        ToggleRX(true);
        TuneToPeak();
        return;
    }

    if (scanReturnPending)
    {
        // Finish the opposite half-sweep before finalizing this cycle.
        scanReturnPending = false;
        if (scanInfo.seekSkip)
            scanInfo.i = scanForward ? (uint16_t)-1 : scanInfo.measurementsCount;
        else
            scanForward = !scanForward;
        NextScanStep();
        return;
    }

    // Full round trip done.
    FinalizeCompletedSweep();
}

static void UpdateStill()
{
    Measure();
    redrawScreen = true;
    preventKeypress = false;

    peak.rssi = scanInfo.rssi;
    // EMA α=0.25 for display only; seed on first sample
    rssiSmoothed = rssiSmoothed ? (rssiSmoothed * 3 + scanInfo.rssi) >> 2
                                : scanInfo.rssi;
    AutoTriggerLevel();

    if (IsPeakOverOpenLevel() || monitorMode) {
        ToggleRX(true);
    }
}

static void UpdateListening()
{
    preventKeypress = false;

    // A lightweight listen-filter RSSI watch detects carrier end between the
    // full checks without changing REG_43 or disturbing received audio.
    if (listenT)
    {
        listenT--;
#if LISTEN_FAST_CHECK_TICKS
        if (!(listenT & (LISTEN_FAST_CHECK_TICKS - 1)) &&
            currentState == SPECTRUM)
        {
            const uint16_t rssi = BK4819_GetRSSI();
            if (rssi > listenFastMax)
                listenFastMax = rssi;
            else if (rssi + LISTEN_DROP_EXIT_RSSI <= listenFastMax)
            {
                listenFastMax = rssi;
                listenT = 0;
            }
        }
#endif
        SYSTEM_DelayMs(1);
        return;
    }

    // --- Single SPI burst: all BK4819 accesses happen here, once per
    // listenT expiry (every 320 ms).  SPI repeats at ~3 Hz — below the
    // audible range.  Between bursts the bus is completely silent.

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
    bool tailFound = checkIfTailFound();
    if (tailFound)
    {
        ToggleRX(false);
        RestoreSpectrumScanRf(true);
        ResetScanStats();
        ResetPeak();
        RequestAutoTriggerRecalibration();
        newScanStart = true;
        redrawStatus = true;
        return;
    }
#endif

#ifndef ENABLE_FEAT_F4HWN_SPECTRUM
    if (currentState == STILL)
    {
        ToggleRX(false);
        ResetScanStats();
        ResetPeak();
        RequestAutoTriggerRecalibration();
        newScanStart = true;
        redrawStatus = true;
        return;
    }
#endif

    // First read using the active listen filter. If it still clearly shows
    // the carrier, keep that filter in place and avoid the audible periodic
    // tic caused by swapping REG_43 while audio is open. Only a weak/drop
    // reading is verified once with the sweep filter.
    Measure();
    if (currentState == SPECTRUM)
    {
        if (!IsListeningSignalPresent(scanInfo.rssi) ||
            scanInfo.rssi + LISTEN_DROP_EXIT_RSSI <= listenPrevRssi)
        {
            BK4819_WriteRegister(0x43, GetBWRegValueForScan());
            Measure();
            BK4819_SetFilterBandwidth(settings.listenBw, false);
        }
    }
    else if (scanInfo.rssi > listenPrevRssi)
    {
        listenPrevRssi = scanInfo.rssi;
    }

    peak.rssi = scanInfo.rssi;
    rssiSmoothed = rssiSmoothed ? (rssiSmoothed * 3 + scanInfo.rssi) >> 2
                                : scanInfo.rssi;
    redrawScreen = true;
    redrawStatus = true;

    // Compare with the strongest listening sample, not only the immediately
    // preceding one, so a gradual AGC fall after carrier loss also releases.
    bool abruptDrop = !monitorMode && listenPrevRssi != RSSI_MAX_VALUE &&
        scanInfo.rssi + LISTEN_DROP_EXIT_RSSI <= listenPrevRssi;

    bool keepListening = monitorMode;
    if (!keepListening)
    {
        if (abruptDrop)
        {
            listenLowCount = 0;
            keepListening = false;
        }
        else if (IsListeningSignalPresent(scanInfo.rssi))
        {
            listenLowCount = 0;
            keepListening = true;
        }
        else if (++listenLowCount < LISTEN_RELEASE_LOW_COUNT)
        {
            keepListening = true;
        }
        else
        {
            listenLowCount = 0;
            keepListening = false;
        }
    }

    if (keepListening)
    {
        listenT = 320;
        return;
    }

    ToggleRX(false);
    RestoreSpectrumScanRf(true);
    ResetScanStats();
    ResetPeak();
    RequestAutoTriggerRecalibration();
    newScanStart = true;
    redrawStatus = true;
}

static void Tick()
{
#ifdef ENABLE_FEAT_F4HWN_SCREENSHOT
    // Parse incoming packets on every tick so serial keys are never missed,
    // regardless of whether the screen needs redrawing.
    SCREENSHOT_ParseInput();
#endif

    if (gNextTimeslice)
    {
        gNextTimeslice = false;
#ifdef ENABLE_AM_FIX
        if (settings.modulationType == MODULATION_AM && !lockAGC)
        {
            AM_fix_10ms(vfo); // allow AM_Fix to apply its AGC action
        }
#endif
        BACKLIGHT_Update();
    }

#ifdef ENABLE_SCAN_RANGES
    if (gNextTimeslice_500ms)
    {
        gNextTimeslice_500ms = false;

        // For large scans (>128 steps), refresh display periodically but
        // wait for the full sweep to complete before triggering listen mode.
        // This avoids showing stale rssiHistory data from a previous sweep.
        if (GetStepsCount() > 128 && !isListening)
        {
            redrawScreen = true;
            preventKeypress = false;
        }
    }
#endif

    if (!preventKeypress)
    {
        HandleUserInput();
        if (!isInitialized)
            return;
    }
    if (newScanStart)
    {
        InitScanPosition();
        newScanStart = false;
    }
    if (isListening && currentState != FREQ_INPUT)
    {
        UpdateListening();
    }
    else
    {
        if (currentState == SPECTRUM)
        {
            UpdateScan();
        }
        else if (currentState == STILL)
        {
            UpdateStill();
        }
    }
    if (redrawStatus || ++statuslineUpdateTimer > 4096)
    {
        RenderStatus();
        redrawStatus = false;
        statuslineUpdateTimer = 0;
    }
    // Render at a fixed rate (RENDER_PERIOD_TICKS) independent of step count,
    // so the CPU burst from Render() never falls below the ~9 Hz flutter-fusion
    // threshold regardless of how many steps the scan uses.  redrawScreen can
    // still force an immediate repaint (key presses, settings changes, etc.).
    if (redrawScreen || ++renderTimer >= RENDER_PERIOD_TICKS)
    {
        Render();
        // For screenshot
        #ifdef ENABLE_FEAT_F4HWN_SCREENSHOT
            SCREENSHOT_Update(false);
        #endif
        redrawScreen = false;
        renderTimer = 0;
    }

    // Send one framebuffer page to the display per tick (~47 Hz full refresh).
    ST7565_BlitLine(renderPage);
    if (++renderPage >= FRAME_LINES)
        renderPage = 0;
}

void APP_RunSpectrum()
{
    SpectrumScratch_t scratch;
    SpectrumAssets assets;
    spectrumScratch = &scratch;
    spectrumAssets = &assets;
    LoadSpectrumAssets();
    settings.backlightState = gEeprom.BACKLIGHT_TIME == 0 ? false : true;

    // TX here coz it always? set to active VFO
    vfo = gEeprom.TX_VFO;
#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
    LoadSettings();
#endif
    spectrumScanListenBw = settings.listenBw;
    spectrumScanModulation = gTxVfo->Modulation;
    spectrumDisplayModulation = gTxVfo->Modulation;
    currentState = previousState = SPECTRUM;
    monitorMode = false;
    menuState = 0;
    peakPttArmed = false;
    peakExitPending = false;
    selectedPeakFrequency = 0;
    selectedPeakIndex = 0;
    kbd.current = kbd.prev = KEY_INVALID;
    kbd.counter = 0;
    spectrumDisplayChannel = 0xFFFF;
    spectrumDisplayName[0] = '\0';
    spectrumDisplayFreq = gTxVfo->pRX->Frequency;

    spectrumChannelMode = IS_MR_CHANNEL(gTxVfo->CHANNEL_SAVE);
#ifdef ENABLE_SCAN_RANGES
    if (gScanRangeStart)
        spectrumChannelMode = false;
#endif

    if (spectrumChannelMode)
    {
        // Start with the list assigned to the channel currently on screen.
        spectrumList = gTxVfo->SCANLIST_PARTICIPATION;
        LoadSpectrumChannels();
        if (spectrumChannelCount == 0)
            spectrumChannelMode = false;
    }

    if (spectrumChannelMode)
    {
        if (settings.rssiTriggerLevel == RSSI_MAX_VALUE)
            settings.rssiTriggerLevel = SPECTRUM_MR_MANUAL_TRIGGER_RSSI;
        initialFreq = gTxVfo->pRX->Frequency;
        currentFreq = SpectrumChannelFrequencyAt(0);
        spectrumDisplayOrdinal = SpectrumChannelOrdinal(gTxVfo->CHANNEL_SAVE);
        CacheSpectrumChannel(spectrumDisplayOrdinal);
        #ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
            gEeprom.CURRENT_STATE = 4;
        #endif
    }
#ifdef ENABLE_SCAN_RANGES
    else if (gScanRangeStart)
    {
        currentFreq = initialFreq = gScanRangeStart;
        // Keep saved spectrum step/count in scan-range mode.
        // Previously this branch forced scanStepIndex from VFO step and
        // stepsCount to STEPS_128 on every entry, which made the user think
        // spectrum settings were not persisted.
        #ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
            gEeprom.CURRENT_STATE = 5;
        #endif
    }
#endif
    else
    {
        initialFreq = gTxVfo->pRX->Frequency;
        const uint32_t halfSpan = (GetStepsCount() / 2u) * GetScanStep();
        if (IsCenterMode())
            currentFreq = initialFreq;
        else
            currentFreq = initialFreq > halfSpan ? initialFreq - halfSpan : F_MIN;
        ClampVfoScanWindow();
        #ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
            gEeprom.CURRENT_STATE = 4;
        #endif
    }

    #ifdef ENABLE_FEAT_F4HWN_RESUME_STATE
        SETTINGS_WriteCurrentState();
    #endif

    BackupRegisters();

    isListening = true; // to turn off RX later
    newScanStart = true;
    scanStartFromLeft = true;

    ToggleRX(true), ToggleRX(false); // hack to prevent noise when squelch off
    RADIO_SetModulation(settings.modulationType = gTxVfo->Modulation);

#ifdef ENABLE_FEAT_F4HWN_SPECTRUM
    BK4819_SetFilterBandwidth(settings.listenBw, false);
#else
    BK4819_SetFilterBandwidth(settings.listenBw = BK4819_FILTER_BW_WIDE, false);
#endif

    // VFO and Memory both use Armel's manual path immediately.
    initialCalibrationPending = false;
    RearmRuntimeState();

    isInitialized = true;

    while (isInitialized)
    {
#if defined(ENABLE_UART) || defined(ENABLE_USB)
        UART_ServiceCommands();
#endif
        Tick();
    }

    BACKLIGHT_TurnOn();
    /* Spectrum is modal while the scheduler still sees FOREGROUND, so its
     * inactivity countdown can expire without the main loop servicing it.
     * Treat returning from Spectrum as user activity, just like overlay exit. */
    gBatterySaveCountdown_10ms = battery_save_count_10ms;
    gSchedulePowerSave = false;
    gPowerSaveCountdownExpired = false;
    spectrumScratch = NULL;
}
