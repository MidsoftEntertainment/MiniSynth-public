// =============================================================================
// Keyboard.h - 25-key scanner over 4x SN74HC165 (bit-banged GPIO).
// =============================================================================
#pragma once

#include "Config.h"

namespace Keyboard {

using NoteEventCallback = void(*)(uint8_t midi_note, bool pressed);

void begin();
void scan();                              // call ~every 2 ms from loop()
void setCallback(NoteEventCallback cb);
void allNotesOff();                       // synthesise releases for held keys
void setScanEnabled(bool en);             // disable while in menu mode

} // namespace Keyboard
