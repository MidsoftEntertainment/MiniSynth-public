// =============================================================================
// Tempo.h - master tempo clock + optional metronome.
//
// Drives the audible metronome (short sine blip per beat, mixed into
// master.port 1 so it is NEVER recorded by the looper) and the visual
// "beat dot" in the play HUD.
//
// BPM + metronome on/off persist in the looper-config EEPROM blob, so they
// survive reboots without disturbing the main settings blob.
// =============================================================================
#pragma once

#include "Config.h"

namespace Tempo {

constexpr uint16_t MIN_BPM      = 40;
constexpr uint16_t MAX_BPM      = 240;
constexpr uint16_t DEFAULT_BPM  = 100;

void  begin();
void  tick();             // poll from loop(); fires beats on schedule

void     setBPM(uint16_t bpm);
uint16_t bpm();

void  setMetronomeEnabled(bool on);
bool  metronomeEnabled();

// Metronome volume 0..100 %, persisted in the looper-config blob.  Master
// volume does NOT scale the metronome (it taps master.port 1, downstream
// of the master_vol gain on port 0) -- this setter gives the user direct
// control instead.
void    setMetronomeVolume(uint8_t pct);
uint8_t metronomeVolume();

// Hard override: while true, the metronome plays beat clicks regardless
// of the persisted metronome-on flag.  Used by the looper to force the
// click on during ARMED/RECORDING/OVERDUB so the player gets a steady
// timing reference even when they normally play without a metronome.
void  setForceMetronome(bool on);

// True exactly once for each beat fired since the previous call.  Multiple
// consumers (visual dot, looper countdown) would race here, so the looper
// uses beatCount() for its count-in arithmetic instead and this latch is
// reserved for the visual.
bool  beatJustFired();

// 0..1, fractional position within the current beat.  Used by Display for
// the visual dot's flash decay envelope.
float beatPhase();

// Monotonic beat counter that increments once per beat since reset().  The
// looper uses this to schedule "fire at beat 3" / "fire at beat 4" without
// race conditions.
uint32_t beatCount();

// Position within the current 4/4 bar (0 = downbeat, 1..3 = off-beats).
// Returned for the play HUD's wiper marker; the audible downbeat accent
// is handled internally in Tempo (no caller action needed).  Returns 0
// before the first beat has fired.
uint8_t  beatInBar();

// Reset the beat clock so the next beat fires "now" with beatCount() = 0.
// Called by the looper when entering ARMED state so the count-in lines up
// with beat boundaries.
void  reset();

// Hard-mute the metronome audio without changing the persisted enable.
// Currently unused -- the metronome is wired to master.port 1 (post-tap)
// so it's already not recorded -- but exposed for future routing changes.
void  setAudioMuted(bool muted);

// Fire a single metronome click NOW, ignoring the metronome_on setting.
// Used by the looper during the ARMED count-in: even if the user has the
// metronome turned off for normal play, the count-in needs audible timing
// cues so they know when to start playing.
void  triggerClick();

// Bytes of raw 16-bit mono PCM @ 44.1 kHz spanning exactly one beat at
// the current BPM.  Looper uses this to round first-layer recording
// length up to a whole-beat multiple so loop and metronome grid stay
// phase-locked (visual dot lines up with each loop wrap).
//
//   60 * 44100 * 2 / BPM = 5292000 / BPM
//
// Exact integer; at 40 / 240 BPM the relative error vs. the float ideal
// is < 0.01 %, below audible drift.
uint32_t bytesPerBeat();

} // namespace Tempo
