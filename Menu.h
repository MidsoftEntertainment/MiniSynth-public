// =============================================================================
// Menu.h - top-level UI state machine for Mini Synth.
//
// Owns "what's on screen", "what instrument is active", and the editing of
// envelopes, effects and settings.  Reads input from Controls, renders via
// Display, drives AudioEngine, and persists choices through Persistence.
// =============================================================================
#pragma once

#include "Config.h"

namespace Menu {

void begin();          // load persisted state, install default instrument
void tick();           // call from loop(): drives nav, pot edits, redraw

bool isPlayMode();     // true while the play HUD is shown
bool wantsMute();      // true when amps should be in shutdown (e.g. jack inserted)

// Scale-aware note transform applied by the keyboard event handler before
// forwarding to AudioEngine.  Returns the (possibly-snapped) MIDI note.
uint8_t applyScale(uint8_t midi_note);

} // namespace Menu
