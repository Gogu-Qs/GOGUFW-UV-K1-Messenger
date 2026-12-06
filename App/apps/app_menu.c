/* Copyright 2026 Armel F4HWN
 * https://github.com/armel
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

#include "apps/app_overlay.h"

#ifdef ENABLE_FEAT_F4HWN_OVERLAY_APPS

#include <string.h>
#include "apps/app_menu.h"
#include "app/app.h"
#include "app/uart.h"
#include "driver/backlight.h"
#include "driver/st7565.h"
#include "driver/keyboard.h"
#include "driver/system.h"
#include "scheduler.h"
#include "ui/helper.h"
#include "ui/status.h"
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
#include "k5viewer.h"
#endif

/* Standard GoGuFW chrome used by Messenger, Heard and the other GoGu screens. */
static void app_status_bar(uint8_t selected, uint8_t total)
{
    char counter[6];
    const uint8_t n = total ? (uint8_t)(selected + 1u) : 0u;
    counter[0] = (char)('0' + n / 10u);
    counter[1] = (char)('0' + n % 10u);
    counter[2] = '/';
    counter[3] = (char)('0' + total / 10u);
    counter[4] = (char)('0' + total % 10u);
    counter[5] = '\0';
    UI_DisplayStatus();
    UI_GOGU_DrawHeader("GOGUFW APPS", counter);
    UI_GOGU_DrawDottedSeparator(UI_GOGU_TOP_SEPARATOR_Y);
}

/* Fixed selection capsule around the primary information (the app name).
 * Slot number stays in the normal font; size is plain 3x5 metadata. */
#define APP_NAME_BOX_START 19u
#define APP_NAME_BOX_END   102u
#define APP_NAME_TEXT_X    21u

static void app_invert_name(uint8_t y)
{
    UI_GOGU_InvertArea(APP_NAME_BOX_START, APP_NAME_BOX_END,
                       y > 0u ? (uint8_t)(y - 1u) : y, 9u);
}

/* UP / DOWN repeat while held: 10 ms units before the first repeat and between
 * the next ones (the debounce and the redraw add ~45 ms to each). */
#define APP_KEY_REPEAT_FIRST 40u
#define APP_KEY_REPEAT_NEXT  5u

/* Debounced blocking key read, then wait for release (mirrors mb_get_key).
 * UP and DOWN held past the repeat delay are returned without waiting for the
 * release, again and again: a held key scrolls the list. The release that ends
 * such a hold returns nothing. */
__attribute__((noinline))
static KEY_Code_t app_get_key(uint32_t *pressed_at)
{
    static bool held;   /* the last key was returned by the repeat delay */
#if defined(ENABLE_UART) || defined(ENABLE_USB)
    const uint8_t slot_revision = APP_SlotRevision();
#endif

    for (;;)
    {
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
        /* APP_MenuOpen() is modal and does not return to APP_Update(). Keep
         * serial key injection and the viewer connection alive while waiting. */
        K5VIEWER_ParseInput();
#endif
#if defined(ENABLE_UART) || defined(ENABLE_USB)
        UART_ServiceCommands();
        if (APP_SlotRevision() != slot_revision)
            return KEY_INVALID;
#endif
        APP_ModalBacklightTick(true);
        APP_ModalRadioService();

        if (APP_IsScreenSaverDisplayed())
        {
            if (KEYBOARD_GetKey() != KEY_INVALID)
            {
                APP_ModalScreenSaverExit();
                BACKLIGHT_TurnOn();
                APP_WaitKeyRelease();
                return KEY_INVALID;
            }

            SYSTEM_DelayMs(10);
            continue;
        }

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
        K5VIEWER_Update(false);
#endif
        KEY_Code_t key = KEYBOARD_Poll();
        if (key != KEY_INVALID)
        {
            SYSTEM_DelayMs(30);
            if (KEYBOARD_Poll() == key)
            {
                BACKLIGHT_TurnOn();
                /* Date the accepted press, not its eventual release. */
                if (pressed_at)
                    *pressed_at = SCHEDULER_GetTick10ms();
                uint8_t wait = 0u;       /* 0: no repeat, wait for the release */
                if (key == KEY_UP || key == KEY_DOWN)
                    wait = held ? APP_KEY_REPEAT_NEXT : APP_KEY_REPEAT_FIRST;
                while (KEYBOARD_Poll() != KEY_INVALID)
                {
                    SYSTEM_DelayMs(10);
                    APP_ModalBacklightTick(false);
                    APP_ModalRadioService();
                    if (wait && --wait == 0u)
                    {
                        held = true;
                        return key;
                    }
                }
                if (held)
                    continue;            /* end of a hold: reset by the idle poll below */
                return key;
            }
        }
        else
            held = false;
        SYSTEM_DelayMs(10);
    }
}

/* Display the code payload rounded up to 0.1 KiB, so the compact value never
 * understates the space occupied by the app.  The space before "KB" is omitted
 * because this secondary value is rendered in the tiny 3x5 font. */
static void app_format_size(char out[6], uint32_t bytes)
{
    if (bytes > APP_OVERLAY_MAX)
    {
        memcpy(out, "--KB", 5u);
        return;
    }

    const uint16_t tenths = (uint16_t)((bytes * 10u + 1023u) / 1024u);
    out[0] = (char)('0' + tenths / 10u);
    out[1] = '.';
    out[2] = (char)('0' + tenths % 10u);
    out[3] = 'K';
    out[4] = 'B';
    out[5] = '\0';
}

/* Human-readable action for an APP_LaunchOverlay / APP_ValidateSlot failure. */
static UI_Text_t app_err_text(const app_header_t *header, uint8_t rc)
{
    switch (rc)
    {
        case APP_ERR_SLOT:          return UI_TEXT_BAD_SLOT;
        case APP_ERR_MAGIC:         return UI_TEXT_NO_APP;
        case APP_ERR_ABI:
            /* api_min == 0 also identifies pre-reset development blobs whose
             * former uint16_t ABI value occupies these two bytes. */
            if (header->api_min == 0u || header->abi_major < APP_ABI_MAJOR)
                return UI_TEXT_UPDATE_APP;
            return UI_TEXT_UPDATE_FIRMWARE;
        case APP_ERR_NOT_COMMITTED: return UI_TEXT_REINSTALL_APP;
        case APP_ERR_SIZE:          return UI_TEXT_UPDATE_APP;
        case APP_ERR_CRC:           return UI_TEXT_REINSTALL_APP;
        case APP_ERR_VMA:           return UI_TEXT_UPDATE_APP;
        case APP_ERR_AUTH:          return UI_TEXT_AUTH;
        case APP_ERR_CAP:           return UI_TEXT_NOT_SUPPORTED;
        default:                    return UI_TEXT_ERROR;
    }
}

/* A launch failed: name the app and the action to take, then wait for a key. Without this
 * an incompatible app would silently "do nothing" when selected. */
static void app_show_error(const app_header_t *header, uint8_t rc)
{
    char nm[APP_NAME_LEN + 1u];
    char text[UI_TEXT_SIZE];
    memcpy(nm, header->name, APP_NAME_LEN);
    nm[APP_NAME_LEN] = '\0';

    UI_DisplayClear();
    UI_StatusClear();
    UI_LoadText(text, sizeof(text), UI_TEXT_APP_ERROR);
    GUI_DisplaySmallestInverse(text, 46, 0, true, true, 82);
    UI_PrintStringSmallNormal(nm, 2, 0, 2);                 /* which app */
    UI_LoadText(text, sizeof(text), app_err_text(header, rc));
    UI_PrintStringSmallNormal(text, 2, 0, 4);               /* action */
    UI_LoadText(text, sizeof(text), UI_TEXT_PRESS_ANY_KEY);
    UI_PrintStringSmallNormal(text, 2, 0, 6);
    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();

    app_get_key(NULL);   /* blocking: dismiss on any key */
}

/* Four content rows between the GoGuFW header and footer separators. */
#define APP_MENU_ROWS 4u
#define APP_MENU_SLOT_COUNT APP_SLOT_COUNT
#define APP_MENU_DIGIT_TIMEOUT 100u  /* 10 ms ticks: one second */

_Static_assert(APP_MENU_SLOT_COUNT <= APP_SLOT_COUNT,
               "APP_MENU_SLOT_COUNT exceeds the physical app slot count");
_Static_assert(APP_MENU_SLOT_COUNT <= UINT8_MAX,
               "app menu slot indexes exceed uint8_t");

static uint8_t app_scan_slots(uint8_t slots[APP_MENU_SLOT_COUNT])
{
    uint8_t count = 0u;
    for (uint8_t slot = 0; slot < APP_MENU_SLOT_COUNT; slot++)
    {
        app_header_t hdr;
        if (APP_SlotInfo(slot, &hdr) == APP_OK &&
            (hdr.flags & APP_FLAG_COMMITTED))
            slots[count++] = slot;
    }
    return count;
}

static uint8_t app_find_slot(const uint8_t slots[APP_MENU_SLOT_COUNT],
                             uint8_t count, uint8_t slot)
{
    for (uint8_t index = 0; index < count; index++)
    {
        if (slots[index] == slot)
            return index;
    }
    return count;
}

bool gAppMenuRequested;

static void app_draw_menu(const uint8_t *installed_slots, uint8_t installed_count,
                          uint8_t sel, uint8_t top, bool show_version)
{
    UI_DisplayClear();
    app_status_bar(sel, installed_count);

    if (installed_count == 0u)
    {
        char text[UI_TEXT_SIZE];
        UI_LoadText(text, sizeof(text), UI_TEXT_NO_APPS);
        UI_GOGU_PrintSmallAtY(text, 39u, 25u, false);
    }
    else
    {
        for (uint8_t index = top;
             index < installed_count && (uint8_t)(index - top) < APP_MENU_ROWS;
             index++)
        {
            const uint8_t slot = installed_slots[index];
            const uint8_t visible_number = (uint8_t)(slot + 1u);
            const uint8_t y = UI_GOGU_CONTENT_ROW_Y((uint8_t)(index - top));
            char number[3];
            char name[14];
            char size[6];

            number[0] = (char)('0' + visible_number / 10u);
            number[1] = (char)('0' + visible_number % 10u);
            number[2] = '\0';

            UI_GOGU_PrintSmallAtY(number, 2u, y, false);
            app_header_t hdr;
            APP_SlotInfo(slot, &hdr);
            memcpy(name, hdr.name, sizeof(name) - 1u);
            name[sizeof(name) - 1u] = '\0';
            if (show_version)
            {   /* "v1.5": as wide as a size, so a long version is cut */
                size[0] = 'v';
                memcpy(size + 1, hdr.version, sizeof(size) - 2u);
                size[sizeof(size) - 1u] = '\0';
            }
            else
                app_format_size(size, hdr.code_size);
            UI_GOGU_PrintSmallAtY(name, APP_NAME_TEXT_X, y, false);
            GUI_DisplaySmallest(size,
                                (uint8_t)(LCD_WIDTH - 2u - strlen(size) * 4u),
                                (uint8_t)(y + 1u), false, true);

            if (index == sel)
                app_invert_name(y);
        }
    }

    UI_GOGU_DrawFooter(installed_count > 0u ? "SELECT" : "", NULL, "EXIT");

    ST7565_BlitStatusLine();
    ST7565_BlitFullScreen();
#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    K5VIEWER_Update(false);
#endif
}

__attribute__((noinline))
static uint8_t app_select_slot(uint8_t run_slot)
{
    APP_ModalScreenSaverExit();
    BACKLIGHT_TurnOn();

#ifdef ENABLE_FEAT_F4HWN_K5VIEWER
    /* Detach the modal selector from the key state that triggered F+7. The
     * normal K5Viewer updater suppresses frames while a key is held; without
     * clearing this stale state, the selector could never publish its first
     * frame to the viewer. */
    gKeyReading0 = KEY_INVALID;
    gKeyReading1 = KEY_INVALID;
#endif

    /* Apps are installed from UV Studio (0x073x) into physical slots 0..N-1.
     * The radio is a launcher, so list only committed apps while preserving
     * their physical slot numbers for diagnostics and host-tool consistency. */
    uint8_t installed_slots[APP_MENU_SLOT_COUNT];
    uint8_t slot_revision = APP_SlotRevision();
    uint8_t installed_count = app_scan_slots(installed_slots);

    /* Remember the physical slot across menu openings, even when gaps exist. */
    static uint8_t selected_slot = 0u;
    if (run_slot < APP_SLOT_COUNT)
        selected_slot = run_slot;
    uint8_t sel = app_find_slot(installed_slots, installed_count, selected_slot);
    APP_WaitKeyRelease();
    if (sel < installed_count && selected_slot == run_slot)
        return run_slot;
    if (sel >= installed_count)
        sel = 0u;
    uint8_t top = sel >= APP_MENU_ROWS ? (uint8_t)(sel - APP_MENU_ROWS + 1u) : 0u;
    if (installed_count > 0u)
        selected_slot = installed_slots[sel];
    /* Right column: the code size, or the version after KEY_STAR. Kept across
     * menu openings, back to the size at power-on. */
    static bool show_version = false;
    uint8_t digit = KEY_INVALID;
    uint32_t digit_tick = 0u;

    for (;;)
    {
        const uint8_t current_revision = APP_SlotRevision();
        if (current_revision != slot_revision)
        {
            digit = KEY_INVALID;
            const uint8_t previous_index = sel;
            const uint8_t previous_slot = installed_count > 0u
                ? installed_slots[sel]
                : selected_slot;
            installed_count = app_scan_slots(installed_slots);
            sel = app_find_slot(installed_slots, installed_count, previous_slot);
            if (sel >= installed_count)
                sel = installed_count == 0u
                    ? 0u
                    : (previous_index < installed_count ? previous_index
                                                        : (uint8_t)(installed_count - 1u));
            if (installed_count == 0u)
                top = 0u;
            else
            {
                selected_slot = installed_slots[sel];
                top = sel >= APP_MENU_ROWS
                    ? (uint8_t)(sel - APP_MENU_ROWS + 1u)
                    : 0u;
            }
            slot_revision = current_revision;
        }

        uint32_t key_tick = 0u;

        if (installed_count > 0u) {
        /* Slide [top, top+APP_MENU_ROWS) so it contains the selected app. */
        if (sel < top)
            top = sel;
        else if (sel >= (uint8_t)(top + APP_MENU_ROWS))
            top = (uint8_t)(sel - APP_MENU_ROWS + 1u);
        }
        app_draw_menu(installed_slots, installed_count, sel, top, show_version);

        const KEY_Code_t key = app_get_key(&key_tick);
        if (key > KEY_9)
            digit = KEY_INVALID;
        if (key == KEY_EXIT)
            return 0xFFu;

        switch (key)
        {
            case KEY_0 ... KEY_9:
            {
                const uint32_t now = key_tick;
                uint8_t index = installed_count;
                if (digit != KEY_INVALID &&
                    (uint32_t)(now - digit_tick) < APP_MENU_DIGIT_TIMEOUT)
                {
                    const uint8_t number = (uint8_t)(digit * 10u + key);
                    if (number > 0u)
                        index = app_find_slot(installed_slots, installed_count,
                                              (uint8_t)(number - 1u));
                }
                if (index < installed_count)
                    digit = KEY_INVALID;  /* A successful pair is complete. */
                else
                {
                    if (key != KEY_0)
                        index = app_find_slot(installed_slots, installed_count,
                                              (uint8_t)(key - KEY_1));
                    /* Even an empty single-digit slot can prefix an installed pair. */
                    digit = (uint8_t)key;
                    digit_tick = now;
                }
                if (index < installed_count)
                    sel = index;
                break;
            }
            case KEY_UP:
                if (installed_count > 0u)
                    sel = sel == 0u ? (uint8_t)(installed_count - 1u)
                                   : (uint8_t)(sel - 1u);
                break;
            case KEY_DOWN:
                if (installed_count > 0u)
                    sel = (uint8_t)((sel + 1u) % installed_count);
                break;
            case KEY_STAR:
                show_version = !show_version;
                break;
            case KEY_MENU:
            {
                if (installed_count == 0u)
                    break;

                selected_slot = installed_slots[sel];
                return selected_slot;
            }
            default:
                break;
        }

        if (installed_count > 0u)
            selected_slot = installed_slots[sel];
    }
}

__attribute__((noinline))
static bool app_return_to_main(uint8_t rc)
{
    /* The final app in a chain supplies the error name and exit flags. */
    app_header_t hdr;
    APP_SlotInfo(gAppLastSlot, &hdr);
    if (rc != APP_OK && rc != APP_CHAIN_ABORTED)
        app_show_error(&hdr, rc);
    if (rc == APP_OK && ((hdr.flags & APP_FLAG_EXIT_TO_MAIN) || gAppVfoExit)) {
        APP_WaitKeyRelease();
        gAppVfoExit = false;
        return true;
    }
    return false;
}

__attribute__((noinline))
void APP_MenuOpen(uint8_t run_slot)
{
    uint8_t slot = app_select_slot(run_slot);
    while (slot < APP_SLOT_COUNT) {
        if (app_return_to_main(APP_LaunchOverlay(slot)))
            return;
        slot = app_select_slot(0xFFu);
    }
}

#endif /* ENABLE_FEAT_F4HWN_OVERLAY_APPS */
