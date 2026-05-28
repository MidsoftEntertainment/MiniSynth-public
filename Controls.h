// =============================================================================
// Controls.h - octave buttons, joystick, pots, jack detect, battery sense.
// =============================================================================
#pragma once

#include "Config.h"

namespace Controls {

enum JoystickEdge {
    JE_NONE = 0,
    JE_UP,
    JE_DOWN,
    JE_LEFT,
    JE_RIGHT
};

void begin();
void tick();

// --- octave shift ---
int8_t octaveShift();
void   resetOctaveShift();

// --- joystick (continuous) ---
float  joystickX();   // -1..+1 with deadzone applied
float  joystickY();   // -1..+1 with deadzone applied
float  modDepth();    // 0..1 from |joystickY|

// --- joystick events (one-shot) ---
bool         joystickClicked();      // single edge per press
JoystickEdge joystickEdge();         // pops latest direction edge
bool         joystickLeftHeld();     // fires once when >MENU_HOLD_EXIT_MS

// --- Oct+ & Oct- combo (looper transport) ---
// Both octave buttons pressed within COMBO_WINDOW_MS suppresses the per-
// button shifts and emits a looper transport event instead:
//   short press (released before COMBO_LONG_MS) -> looperShortPressed()
//   long hold   (>= COMBO_LONG_MS)              -> looperLongHeld()
// Single-button presses still apply octave_shift; they're just deferred by
// COMBO_WINDOW_MS so the combo detector can see them coming.
bool looperShortPressed();
bool looperLongHeld();

// --- potentiometers ---
float volPot();      // 0..1, smoothed (continuous; use for live audio params)
float fxPot();       // 0..1, smoothed
bool  volPotMoved(float threshold = 0.02f);
bool  fxPotMoved (float threshold = 0.02f);
// Marks current pot positions as the new baseline.  Used on the menu-exit
// transition so a pot the user twisted in a menu doesn't bleed into PLAY
// volume / FX changes the next tick.
void  resyncPotTracking();
// Hysteretic 0..100 integer view.  Updates only when the smoothed raw value
// moves at least 0.3 % past the current bin's natural [N-0.5, N+0.5] range,
// so ADC dither doesn't flicker the on-screen percent.
uint8_t volPotPct();
uint8_t fxPotPct();

// --- jack detection ---
bool jackHpInserted();
bool jackGuitarInserted();
bool anyJackInserted();

// --- battery ---
float   batteryVoltage();
uint8_t batteryPercent();

} // namespace Controls
