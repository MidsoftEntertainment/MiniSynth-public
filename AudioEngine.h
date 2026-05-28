// =============================================================================
// AudioEngine.h - 8-voice poly engine + effects chain, on the Teensy Audio
// Library.
// =============================================================================
#pragma once

#include <Arduino.h>
#include <Audio.h>
#include "Config.h"

// Cross-TU audio nodes (defined in AudioEngine.cpp):
//   masterMix : Looper wires loop playback in + taps it for recording.
//   master    : Tempo wires metronome envelope to port 1.
extern AudioMixer4 masterMix;
extern AudioMixer4 master;

// One selectable instrument.  Same struct for math waveforms and wavetables.
struct Instrument {
    char                 name[20];
    InstrumentType       type;
    WaveShape            shape;            // INST_WAVEFORM
    const AudioSynthWavetable::instrument_data* wt_data; // INST_WAVETABLE
    ADSR                 envelope;
};

namespace AudioEngine {

void  begin();

// ---- transport ----
void  noteOn (uint8_t midi_note, uint8_t velocity);
void  noteOff(uint8_t midi_note);
void  allNotesOff();

// ---- instrument selection ----
void  setInstrument(const Instrument& inst);
const Instrument& currentInstrument();

// ---- envelope update for the active instrument ----
void  applyEnvelopeToActive(const ADSR& env);

// ---- live performance parameters ----
void  setPitchBend(float semitones);   // +/- PITCH_BEND_RANGE_SEMI
void  setModulation(float depth01);    // 0..1, vibrato depth
void  setMasterVolume(float v01);      // 0..1
void  setVoiceCount(uint8_t n);        // 1..8
void  setFilterCutoff(float hz);       // FX pot mapping

// ---- live readouts (HUD / menu) ----
float masterVolume();
float pitchBendSemi();
float modDepth();

// ---- effects ----
void  setEffectEnabled(EffectId id, bool on);
bool  isEffectEnabled(EffectId id);

// ---- amps ----
void  setAmpsEnabled(bool on);         // drives MAX98357A SD_MODE pins
bool  ampsEnabled();

// ---- tuning ----
void  setConcertPitchHz(float hz);     // default 440 Hz
float concertPitchHz();

// Call every few ms from loop(); runs vibrato modulation and the boot gate.
void  tick();

// True once I2S has flushed valid silent blocks after begin().  Amps must
// NOT be enabled until this returns true.
bool  isReady();

// ---- diagnostics ----
uint8_t activeVoiceCount();
float   cpuUsage();      // %  (Audio library figure of merit)

} // namespace AudioEngine
