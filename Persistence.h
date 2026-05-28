// =============================================================================
// Persistence.h - non-volatile settings + per-factory-instrument envelopes.
// Stored in the Teensy 4.0's emulated EEPROM (flash-backed).
// =============================================================================
#pragma once

#include "Config.h"

namespace Persistence {

void  begin();
void  load();
void  save();
void  saveIfDirty();   // call from loop(); commits 2 s after last mutation
void  reset();         // wipe main blob, re-apply defaults, save

// --- setters (mark dirty; coalesced) ---
// Master volume is NOT persisted -- it tracks the live VOL pot every boot
// (see Menu::begin()).
void  setVoiceCount(uint8_t n);
void  setConcertPitchHz(float hz);
void  setScale(uint8_t s);
void  setRootNote(uint8_t n);
void  setEffectEnabled(uint8_t fx_id, bool on);
void  setLastInstrument(uint8_t kind, uint8_t idx);
void  setEnvelope(uint8_t inst_idx, const ADSR& env);

// --- getters ---
uint8_t voiceCount();
float   concertPitchHz();
uint8_t scale();
uint8_t rootNote();
uint8_t fxEnabledBits();           // bit i set => effect i enabled
uint8_t lastInstrumentKind();
uint8_t lastInstrumentIdx();
ADSR    envelope(uint8_t inst_idx);

// 6 math waveforms + room for up to 18 wavetables (currently 17 in use).
constexpr uint8_t FACTORY_INST_SLOTS = 24;

// ---------------------------------------------------------------------------
// Looper / tempo config -- separate EEPROM blob at its own offset.
//
// Split from the main blob so adding looper fields doesn't force a bump on
// the main blob's VERSION (which would wipe stored envelopes on first boot
// of new firmware).  Independent magic + version bytes.
// ---------------------------------------------------------------------------
void     setTempoBpm(uint16_t bpm);
uint16_t tempoBpm();
void     setMetronomeEnabled(bool on);
bool     metronomeEnabled();
void     setMetronomeVolume(uint8_t pct);     // 0..100, default 30
uint8_t  metronomeVolume();

} // namespace Persistence
