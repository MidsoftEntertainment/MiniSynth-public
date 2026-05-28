// =============================================================================
// Looper.h - RAM-buffered loop pedal.
//
// State machine + audio graph hooks for capturing layered loops and playing
// them back.
//
// Storage:
//   In-session loop content lives in a single 440 KB DMAMEM int16 buffer
//   in OCRAM (Looper.cpp).  No SD activity in the audio path.
//   Save writes the current loop to root-level /LOOP_NNN.WAV (44.1 kHz
//   mono 16-bit).
//
// Lifecycle:
//
//   IDLE -trigger-> ARMED -count-in-> RECORDING -trigger-> PLAYING
//                                                            |
//                                          trigger           |
//                                  ARMED_OVERDUB -wrap-> OVERDUB
//
//   long-hold trigger from PLAYING / OVERDUB -> END_PROMPT
//
// Trigger gesture = Oct+ & Oct- simultaneously
// (Controls::looperShortPressed() / looperLongHeld()).
// =============================================================================
#pragma once

#include "Config.h"

namespace Looper {

enum State : uint8_t {
    IDLE = 0,
    ARMED,          // 3/2/1/GO count-in before first record
    RECORDING,      // capturing first layer into the RAM buffer
    PLAYING,        // looping the RAM buffer, no recording
    ARMED_OVERDUB,  // waiting for next loop wrap to start overdub
    OVERDUB,        // destructive bounce: writing (synth + loop) over the buffer
    END_PROMPT      // user is choosing Save / Clear / Cancel
};

void begin();           // mount SD, write probe, reset state to IDLE
void tick();            // call from loop(); progresses state, drains queue

// User-triggered transport.
void trigger();         // short combo press (advance state)
void triggerLong();     // long combo hold (open END_PROMPT)

// END_PROMPT selection.
enum EndChoice : uint8_t { END_CANCEL = 0, END_SAVE = 1, END_CLEAR = 2 };
void endChoice(EndChoice c);

// State + observability for Display/HUD.
State    state();
bool     isActive();              // any state != IDLE
uint8_t  countdownDigit();        // for ARMED only: 3, 2, 1, 0 (=GO).  0xFF = N/A
bool     sdAvailable();           // true once SD.begin() succeeded

} // namespace Looper
