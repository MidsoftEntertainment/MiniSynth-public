// =============================================================================
// Tempo.cpp - beat clock + metronome.
//
// Metronome path: AudioSynthWaveform -> AudioEffectEnvelope -> master.port 1
// (downstream of the looper record tap in AudioEngine, so audible but
// never recorded).
//
// Beat clock is a plain millis()-driven scheduler -- no audio-block-level
// precision needed for a visual dot + audible blip.  +/- 1 ms jitter is
// below human perception at any musically useful BPM.
// =============================================================================

#include "Tempo.h"
#include "AudioEngine.h"   // brings `extern AudioMixer4 master` into scope
#include "Persistence.h"

#include <Arduino.h>
#include <Audio.h>

namespace Tempo {

// ---- audio path ----
// Both AudioConnections are default-constructed (unconnected) and wired in
// begin() to dodge the cross-TU static-init order trap.  pc_metro_mas
// crosses TUs (master lives in AudioEngine.cpp); a connection set at
// constructor time would get silently zeroed when master's AudioStream
// constructor later assigned destination_list = NULL.
//   Symptom: connection appears made, no audio flows.  Same fix in
//   Looper.cpp.
static AudioSynthWaveform  metro_osc;
static AudioEffectEnvelope metro_env;
static AudioConnection     pc_metro_osc;
static AudioConnection     pc_metro_mas;

// ---- state ----
static uint16_t bpm_val        = DEFAULT_BPM;
static bool     metro_on       = false;
static bool     force_metro    = false;     // looper-override: play clicks even when metro_on is false
static uint8_t  metro_vol_pct  = 30;        // 0..100
static bool     audio_muted    = false;
static uint32_t next_beat_ms   = 0;
static uint32_t beat_count     = 0;
static bool     beat_pending   = false;
static uint32_t period_ms_cached = 600;     // DEFAULT_BPM=100 -> 600 ms

static inline float pctToGain(uint8_t pct) {
    // Linear taper.  100 % == 0.5 gain on master.port 1 (matches the
    // previous fixed value).  Tweak the scale factor if max feels off
    // relative to the synth.
    if (pct > 100) pct = 100;
    return (float)pct * 0.005f;     // 0..0.5
}

static inline uint32_t computePeriodMs(uint16_t b) {
    return (b == 0) ? 1000UL : (60000UL / b);
}

// =============================================================================
void begin() {
    // Wire the metronome path now that all globals (metro_osc, metro_env,
    // master in AudioEngine.cpp) have run their constructors.  See the
    // comment above the AudioConnection decls.
    pc_metro_osc.connect(metro_osc, 0, metro_env, 0);
    pc_metro_mas.connect(metro_env, 0, master,    1);

    // Short bright blip: 2 kHz sine with snappy attack / decay so the
    // metronome never overlaps the next beat (max BPM = 250 ms period).
    // Amplitude is set once; the env's noteOn() per beat re-triggers it.
    metro_osc.begin(WAVEFORM_SINE);
    metro_osc.frequency(2000.0f);
    metro_osc.amplitude(0.35f);

    metro_env.attack(2);
    metro_env.hold(0);
    metro_env.decay(40);
    metro_env.sustain(0.0f);
    metro_env.release(5);

    bpm_val       = Persistence::tempoBpm();
    metro_on      = Persistence::metronomeEnabled();
    metro_vol_pct = Persistence::metronomeVolume();
    if (bpm_val < MIN_BPM) bpm_val = MIN_BPM;
    if (bpm_val > MAX_BPM) bpm_val = MAX_BPM;
    period_ms_cached = computePeriodMs(bpm_val);

    // Apply user's saved metronome volume to master.port 1 (overrides
    // the 0.5 default AudioEngine::begin wrote earlier).
    master.gain(1, pctToGain(metro_vol_pct));

    reset();
}

void reset() {
    // Schedule the FIRST beat one full period away instead of firing
    // immediately, otherwise turning the metronome on (or booting with
    // it persisted on) emits a blip on the same tick the page hasn't
    // redrawn yet, which looks like an artifact.
    next_beat_ms = millis() + period_ms_cached;
    beat_count   = 0;
    beat_pending = false;
}

// 4/4 downbeat detection -- every 4th beat (beat_count = 1, 5, 9, ...) is
// the "1" of a bar.  Higher pitch on downbeats for an FL Studio-style
// accent.  Hard-coded 4/4 (signature isn't configurable).
static constexpr uint8_t  BEATS_PER_BAR     = 4;
static constexpr float    CLICK_FREQ_NORMAL = 2000.0f;
static constexpr float    CLICK_FREQ_DOWNBT = 3000.0f;

static inline bool isDownbeat() {
    // beat_count == 0 means no beats fired yet; treat the first beat as
    // the downbeat so the very first click after enabling the metronome
    // is always the accent.
    if (beat_count == 0) return true;
    return ((beat_count - 1) % BEATS_PER_BAR) == 0;
}

void tick() {
    const uint32_t now = millis();
    if ((int32_t)(now - next_beat_ms) >= 0) {
        next_beat_ms += period_ms_cached;
        beat_count++;
        beat_pending = true;
        // Fire on each beat if the user enabled the metronome OR the
        // looper has force-engaged it (ARMED / RECORDING / OVERDUB need
        // an audible tempo reference).
        if ((metro_on || force_metro) && !audio_muted) {
            metro_osc.frequency(isDownbeat() ? CLICK_FREQ_DOWNBT : CLICK_FREQ_NORMAL);
            metro_env.noteOn();
        }
    }
}

void setBPM(uint16_t b) {
    if (b < MIN_BPM) b = MIN_BPM;
    if (b > MAX_BPM) b = MAX_BPM;
    if (b == bpm_val) return;
    bpm_val = b;
    period_ms_cached = computePeriodMs(b);
    Persistence::setTempoBpm(b);
    // Anchor the next beat at "from now" so a BPM change doesn't double-
    // fire or starve.  Perceived effect: "tempo changes apply from the
    // next beat onward" -- matches every metronome on the market.
    next_beat_ms = millis() + period_ms_cached;
}

uint16_t bpm() { return bpm_val; }

void setMetronomeEnabled(bool on) {
    if (on == metro_on) return;
    metro_on = on;
    Persistence::setMetronomeEnabled(on);
    if (!on) metro_env.noteOff();   // cut any in-flight blip
}

bool metronomeEnabled() { return metro_on; }

bool beatJustFired() {
    if (beat_pending) { beat_pending = false; return true; }
    return false;
}

float beatPhase() {
    const uint32_t now = millis();
    const uint32_t until_next = (int32_t)(next_beat_ms - now) > 0
                                ? (next_beat_ms - now) : 0;
    if (period_ms_cached == 0) return 0.0f;
    if (until_next >= period_ms_cached) return 0.0f;
    return 1.0f - (float)until_next / (float)period_ms_cached;
}

uint32_t beatCount() { return beat_count; }

void setAudioMuted(bool muted) {
    audio_muted = muted;
    if (muted) metro_env.noteOff();
}

void triggerClick() {
    // Honour audio_muted (hard kill) but bypass metronome_on so the
    // looper count-in always beeps.  Downbeat accent applies here too --
    // the count-in's first click lands on the bar downbeat (looper bar-
    // aligns the anchor).
    if (!audio_muted) {
        metro_osc.frequency(isDownbeat() ? CLICK_FREQ_DOWNBT : CLICK_FREQ_NORMAL);
        metro_env.noteOn();
    }
}

uint8_t beatInBar() {
    if (beat_count == 0) return 0;
    return (uint8_t)((beat_count - 1) % BEATS_PER_BAR);
}

void setMetronomeVolume(uint8_t pct) {
    if (pct > 100) pct = 100;
    metro_vol_pct = pct;
    Persistence::setMetronomeVolume(pct);
    master.gain(1, pctToGain(pct));
}
uint8_t metronomeVolume() { return metro_vol_pct; }

void setForceMetronome(bool on) { force_metro = on; }

uint32_t bytesPerBeat() {
    // 60 * 44100 * 2 = 5292000.  Integer division is exact at all
    // supported BPMs (40..240): 240 -> 22050, 100 -> 52920, 40 -> 132300.
    if (bpm_val == 0) return 5292000u / 100u;   // defensive
    return 5292000u / (uint32_t)bpm_val;
}

} // namespace Tempo
