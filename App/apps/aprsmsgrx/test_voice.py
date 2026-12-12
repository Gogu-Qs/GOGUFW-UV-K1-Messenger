#!/usr/bin/env python3
"""Exercise the resident priority service with a simulated 50 ms caller."""
import os
from pathlib import Path
import subprocess

source = Path(__file__).resolve().parents[1] / "app_overlay.c"
function = source.read_text().split("static bool app_fm_radio_service(", 1)[1]
function = "static bool app_fm_radio_service(" + function.split("\nstatic void app_fm_state(", 1)[0]

stubs = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
struct { unsigned fm_tune_guard_ticks, fm_resume_ticks; bool fm_suspended; } app_state;
static bool gUpdateDisplay, g_SquelchLost, receiving;
static unsigned restored, tuned, entered, exited, screen;
enum { DISPLAY_MAIN };
static void app_restore_vfos(void) { ++restored; }
static void RADIO_SetupRegisters(bool enabled) { assert(enabled); ++tuned; }
static void APP_OverlayRadioService(void) {}
static void APP_ModalRadioService(void) {}
static bool FUNCTION_IsRx(void) { return receiving; }
static void app_fm_exit(void) { ++exited; }
static void app_fm_enter(uint16_t freq, uint8_t band) { assert(freq && band == 1); ++entered; }
static void GUI_SelectNextDisplay(int display) { assert(display == DISPLAY_MAIN); }
static void UI_DisplayMain(void) { ++screen; }
static void ST7565_BlitFullScreen(void) {}
"""

checks = r"""
int main(void)
{
    assert(!app_fm_radio_service(0, 0, true));
    assert(restored == 1 && tuned == 1);
    assert(!app_fm_radio_service(0, 0, false));
    receiving = true;
    assert(app_fm_radio_service(0, 0, false));
    assert(screen == 1 && exited == 0 && entered == 0);
    receiving = false;
    for (int i = 0; i < 100; ++i) assert(app_fm_radio_service(0, 0, false));
    assert(!app_fm_radio_service(0, 0, false));
    assert(exited == 0 && entered == 0);
    receiving = true;
    assert(app_fm_radio_service(900, 1, false));
    assert(exited == 1);
    receiving = false;
    for (int i = 0; i < 100; ++i) assert(app_fm_radio_service(900, 1, false));
    assert(!app_fm_radio_service(900, 1, false));
    assert(entered == 1);
}
"""

from tempfile import TemporaryDirectory

with TemporaryDirectory() as tmp:
    binary = Path(tmp) / "test_voice"
    subprocess.run([os.environ.get("CC", "cc"), "-x", "c", "-std=c11", "-Werror", "-o", str(binary), "-"],
                   input=stubs + function + checks, text=True, check=True)
    subprocess.run([str(binary)], check=True)
print("PASS: voice VFO entry, five-second hold, and ordinary FM resume")
