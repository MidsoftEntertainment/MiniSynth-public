// =============================================================================
// Menu.cpp - UI state machine for the menu hierarchy.  Owns the active
// instrument, envelope edit target, and live routing from joystick + pots
// to AudioEngine + Persistence.
// =============================================================================

#include "Menu.h"
#include "Controls.h"
#include "Keyboard.h"
#include "AudioEngine.h"
#include "Display.h"
#include "Persistence.h"
#include "Tempo.h"
#include "Looper.h"

#include <Audio.h>
#include <Arduino.h>
#include <string.h>
#include <math.h>

#include "src/instruments/BrightSawStack_samples.h"
#include "src/instruments/CP80EP_samples.h"
#include "src/instruments/Celeste_samples.h"
#include "src/instruments/GrandPiano_samples.h"
#include "src/instruments/Kalimba_samples.h"
#include "src/instruments/MysteryPad_samples.h"
#include "src/instruments/RhodesP_samples.h"
#include "src/instruments/SoloVox_2_samples.h"
#include "src/instruments/SynthBrass3_samples.h"
#include "src/instruments/SpaceVoice_samples.h"
#include "src/instruments/SynthMallet_1_samples.h"
#include "src/instruments/SynthStrings1_samples.h"
#include "src/instruments/TinklingBells_samples.h"
#include "src/instruments/TR808_samples.h"
#include "src/instruments/Trumpet_samples.h"
#include "src/instruments/Vibraphone_samples.h"
#include "src/instruments/Violin_samples.h"

namespace Menu {

// ----------------------------- pages ---------------------------------------
enum Page : uint8_t {
    PAGE_PLAY = 0,
    PAGE_ROOT,
    PAGE_INSTRUMENTS,
    PAGE_WAVEFORMS,
    PAGE_PIANO,
    PAGE_STRINGS,
    PAGE_BRASS,
    PAGE_MALLETS,
    PAGE_SYNTH,
    PAGE_DRUMS,
    PAGE_ENVELOPE,
    PAGE_EFFECTS,
    PAGE_TEMPO,
    PAGE_SETTINGS,
    PAGE_TUNING,
    PAGE_BATTERY,
    PAGE_RESET_CONFIRM,
    PAGE_LOOP_END    // Looper's Save / Clear / Cancel prompt (3-row menu).
                     // Entered when Looper::triggerLong() puts the looper
                     // into END_PROMPT state.
};

// ----------------------------- nav state -----------------------------------
constexpr uint8_t STACK_MAX = 8;
static Page     page_stack[STACK_MAX];
static uint8_t  cursor_stack[STACK_MAX];
static uint8_t  scroll_stack[STACK_MAX];
static uint8_t  stack_depth = 0;

static Page    current_page = PAGE_PLAY;
static uint8_t cursor       = 0;
static uint8_t scroll       = 0;

// ---- joystick-driven numeric editor ----
// All numeric parameters (ADSR, Voice Count, Concert Pitch, Scale, Root)
// are edited with the joystick now, not the VOL pot.  Workflow:
//   1. Cursor on a numeric row, joystick CLICK enters edit mode.
//   2. Joystick LEFT / RIGHT decrement / increment the value (auto-repeat
//      with acceleration when held).
//   3. Joystick CLICK again confirms and exits edit mode.
//   4. UP / DOWN exits edit mode and moves the cursor to a sibling row.
// LEFT-as-back and long-hold-LEFT-exit are disabled while edit_mode is
// true so a held decrement isn't interpreted as a navigation gesture.
static bool     edit_mode             = false;
static uint32_t edit_repeat_start_ms  = 0;   // when current LEFT / RIGHT hold began
static uint32_t edit_last_step_ms     = 0;   // when last repeat step fired
static int8_t   edit_repeat_dir       = 0;   // -1 = left, +1 = right, 0 = none

// Per-parameter step + repeat tuning.  Single tap = `step` units.  Held
// past INITIAL_DELAY_MS = repeat at slow_repeat_ms with `step`.  Past
// ACCEL_THRESHOLD_MS = repeat at fast_repeat_ms with `step_fast`.  Lets
// single taps stay precise (5 ms for ADSR) while held sweeps cover the
// full range in a couple of seconds.
struct EditStep {
    int32_t  step;
    int32_t  step_fast;
    uint16_t slow_repeat_ms;
    uint16_t fast_repeat_ms;
};
constexpr uint16_t INITIAL_DELAY_MS    = 400;
constexpr uint16_t ACCEL_THRESHOLD_MS  = 800;
constexpr EditStep STEP_TIME    = { 5,  50,  80, 25 };   // attack/decay/release (ms)
constexpr EditStep STEP_PERCENT = { 1,   5,  80, 30 };   // sustain (%)
constexpr EditStep STEP_VC      = { 1,   1, 200, 80 };   // voice count
constexpr EditStep STEP_HZ      = { 1,   1, 100, 40 };   // concert pitch (Hz)
constexpr EditStep STEP_ENUM    = { 1,   1, 200, 80 };   // scale, root note
constexpr EditStep STEP_BPM     = { 1,   5,  80, 30 };   // tempo (BPM)

// Current playing instrument (mirror of AudioEngine; used for the envelope
// edit target default and the "*" indicator in the instrument list).
//   kind = 0 (waveform 0..5)  /  1 (wavetable 0..N-1)
static uint8_t cur_inst_kind = 0;
static uint8_t cur_inst_idx  = 0;

// 0xFF -> envelope page targets the currently-active instrument.
// Otherwise -> targets the (kind, idx) tuple set by a right-click shortcut.
static uint8_t env_target_kind = 0xFF;
static uint8_t env_target_idx  = 0;

// String formatting buffers for value column
static char    value_buf[Display::MAX_VISIBLE_MENU_ITEMS][12];

// ----------------------- factory instrument tables -------------------------
enum WtCat : uint8_t { WT_PIANO = 0, WT_STRINGS, WT_BRASS, WT_MALLETS, WT_SYNTH, WT_DRUMS, WT_CAT_COUNT };

struct WavetableEntry {
    const char* name;
    const AudioSynthWavetable::instrument_data* data;
    uint8_t category;
};
// Order here determines envelope-slot index (slot = 6 + WAVETABLES index).
// Bump Persistence::VERSION whenever this order changes -- stale envelopes
// from a previous layout would land on the wrong instrument.
static const WavetableEntry WAVETABLES[] = {
    { "Grand Piano",   &GrandPiano,    WT_PIANO   },
    { "CP-80 EP",      &CP80EP,        WT_PIANO   },
    { "Rhodes EP",     &RhodesP,       WT_PIANO   },
    { "Violin",        &Violin,        WT_STRINGS },
    { "Synth Strings", &SynthStrings1, WT_STRINGS },
    { "Trumpet",       &Trumpet,       WT_BRASS   },
    { "Synth Brass",   &SynthBrass3,   WT_BRASS   },
    { "Celeste",       &Celeste,       WT_MALLETS },
    { "Vibraphone",    &Vibraphone,    WT_MALLETS },
    { "Kalimba",       &Kalimba,       WT_MALLETS },
    { "Tinkling Bells",&TinklingBells, WT_MALLETS },
    { "Synth Mallet",  &SynthMallet_1, WT_MALLETS },
    { "Bright Saw",    &BrightSawStack,WT_SYNTH   },
    { "Mystery Pad",   &MysteryPad,    WT_SYNTH   },
    { "Solo Vox",      &SoloVox_2,     WT_SYNTH   },
    { "Space Voice",   &SpaceVoice,    WT_SYNTH   },
    // TR-808 is a drum kit zoned across the keyboard by the wavetable
    // per-sample MIDI range table (Kick / Snare / Clap / Closed Hat /
    // Open Hat / Cymbal).  Best with Scale = Chromatic so the scale-snap
    // doesn't push a key into a neighbouring zone.
    { "TR-808",        &TR808,         WT_DRUMS   }
};
constexpr uint8_t WAVETABLE_COUNT = sizeof(WAVETABLES) / sizeof(WAVETABLES[0]);

static const char* WAVE_NAMES[6] = {
    "Sine", "Sawtooth", "Square", "Triangle", "Pulse", "Noise"
};

static const char* SCALE_NAMES[SCALE_COUNT] = {
    "Chromatic", "Major", "Minor", "Pentatonic", "Blues", "Dorian"
};

static const char* NOTE_NAMES[12] = {
    "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
};

// Effects display order: Reverb first, Filter last (it's the tone-shaping
// effect driven by the dedicated FX pot, so it sits apart).
static const EffectId FX_DISPLAY_ORDER[FX_COUNT] = {
    FX_REVERB, FX_DELAY, FX_CHORUS, FX_FLANGER, FX_BITCRUSH, FX_DISTORTION,
    FX_FILTER
};
static const char* EFFECT_NAMES[FX_COUNT] = {
    "Reverb", "Delay", "Chorus", "Flanger", "Bitcrush", "Distortion", "Filter"
};

// Map FX pot 0..1 to log frequency 20 Hz..20 kHz.  Used at boot and live
// in PAGE_PLAY so the cutoff stays in sync with the knob.
static inline float fxPotToCutoff(float p) {
    constexpr float lo = 2.9957323f;   // logf(20)
    constexpr float hi = 9.9034876f;   // logf(20000)
    return expf(lo + p * (hi - lo));
}

// scale-quantisation intervals (semitones from root; -1 sentinel)
static const int8_t SCALE_INTERVALS[SCALE_COUNT][8] = {
    {  0,  1,  2,  3,  4,  5,  6,  7 },  // chromatic - bypassed
    {  0,  2,  4,  5,  7,  9, 11, -1 },  // major
    {  0,  2,  3,  5,  7,  8, 10, -1 },  // minor
    {  0,  2,  4,  7,  9, -1, -1, -1 },  // pentatonic
    {  0,  3,  5,  6,  7, 10, -1, -1 },  // blues
    {  0,  2,  3,  5,  7,  9, 10, -1 }   // dorian
};

// -------------------- envelope storage indexing ----------------------------
// Layout in Persistence::envelopes[]:
//   slots  0..5  -> 6 math waveforms
//   slots  6..(6 + WAVETABLE_COUNT - 1) -> wavetables in WAVETABLES[] order
static inline uint8_t envSlot(uint8_t kind, uint8_t idx) {
    if (kind == 0) return idx;
    if (kind == 1) return (uint8_t)(6 + idx);
    return 0xFF;
}

// ----------------------- wavetable category lookup -------------------------
static uint8_t wavetableCount(WtCat cat) {
    uint8_t n = 0;
    for (uint8_t i = 0; i < WAVETABLE_COUNT; i++) {
        if (WAVETABLES[i].category == cat) n++;
    }
    return n;
}

static uint8_t wavetableAt(WtCat cat, uint8_t local_idx) {
    uint8_t n = 0;
    for (uint8_t i = 0; i < WAVETABLE_COUNT; i++) {
        if (WAVETABLES[i].category == cat) {
            if (n == local_idx) return i;
            n++;
        }
    }
    return 0;
}

// ---------------------- nav-stack helpers ----------------------------------
// On any page transition, drop edit mode and clear repeat state -- no page
// should inherit a half-finished value adjustment from its predecessor.
static void leaveEditMode() {
    edit_mode             = false;
    edit_repeat_start_ms  = 0;
    edit_last_step_ms     = 0;
    edit_repeat_dir       = 0;
}

static void enterPage(Page p) {
    if (stack_depth < STACK_MAX) {
        page_stack[stack_depth]   = current_page;
        cursor_stack[stack_depth] = cursor;
        scroll_stack[stack_depth] = scroll;
        stack_depth++;
    }
    current_page = p;
    cursor = 0; scroll = 0;
    leaveEditMode();
}

static void popPage() {
    if (stack_depth > 0) {
        stack_depth--;
        current_page = page_stack[stack_depth];
        cursor       = cursor_stack[stack_depth];
        scroll       = scroll_stack[stack_depth];
    } else {
        current_page = PAGE_PLAY;
        cursor = 0; scroll = 0;
    }
    leaveEditMode();
}

static void exitToPlay() {
    current_page = PAGE_PLAY;
    cursor = 0; scroll = 0;
    stack_depth = 0;
    leaveEditMode();
    Keyboard::setScanEnabled(true);
    // The user might have touched the VOL pot while in the menu.  Resync
    // so "moved" only fires for movements made AFTER we're back in PLAY
    // mode -- otherwise master volume would snap to wherever the pot is.
    Controls::resyncPotTracking();
}

static void clampScroll(uint8_t count) {
    if (count == 0) { cursor = 0; scroll = 0; return; }
    if (cursor >= count) cursor = count - 1;
    if (cursor < scroll) scroll = cursor;
    if (cursor >= scroll + Display::MAX_VISIBLE_MENU_ITEMS) {
        scroll = (uint8_t)(cursor - Display::MAX_VISIBLE_MENU_ITEMS + 1);
    }
}

// Signed delta to apply this tick from the joystick X axis.
//   Initial JE_LEFT / JE_RIGHT edge always produces one step.
//   After INITIAL_DELAY_MS held: auto-repeat at slow_repeat_ms.
//   After ACCEL_THRESHOLD_MS held: repeat at fast_repeat_ms with step_fast.
//   Releasing or crossing direction resets the repeat clock.
// Call once per Menu::tick from each numeric-editing page; caller clamps.
static int32_t editDelta(const EditStep& s, Controls::JoystickEdge e) {
    const uint32_t now = millis();
    const float    x   = Controls::joystickX();
    const int8_t   dir = (x > 0.55f) ? 1 : (x < -0.55f) ? -1 : 0;

    // Direction changed (or released): reset the repeat clock.
    if (dir != edit_repeat_dir) {
        edit_repeat_dir      = dir;
        edit_repeat_start_ms = (dir != 0) ? now : 0;
        edit_last_step_ms    = now;
    }

    // Initial threshold crossing: fire one step immediately.
    if (e == Controls::JE_LEFT) {
        edit_last_step_ms = now;
        return -s.step;
    }
    if (e == Controls::JE_RIGHT) {
        edit_last_step_ms = now;
        return s.step;
    }

    // Held: auto-repeat after the initial delay.  After ACCEL_THRESHOLD_MS
    // the per-step amount grows too, so long sweeps cover the full range
    // in a couple of seconds even with a tiny single-tap step (5 ms for
    // ADSR times).
    if (dir != 0 && edit_repeat_start_ms != 0) {
        const uint32_t held = now - edit_repeat_start_ms;
        if (held < INITIAL_DELAY_MS) return 0;
        const bool accel  = held >= ACCEL_THRESHOLD_MS;
        const uint16_t period = accel ? s.fast_repeat_ms : s.slow_repeat_ms;
        const int32_t step    = accel ? s.step_fast      : s.step;
        if (now - edit_last_step_ms >= period) {
            edit_last_step_ms = now;
            return (dir > 0) ? step : -step;
        }
    }
    return 0;
}

// Clamped integer apply: returns the new value (within [lo, hi]).
static inline int32_t clampDelta(int32_t cur, int32_t delta, int32_t lo, int32_t hi) {
    int32_t v = cur + delta;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v;
}

// ------------------------ instrument selection ------------------------------
static void selectWaveform(uint8_t idx) {
    if (idx >= 6) return;
    Instrument inst = {};
    strncpy(inst.name, WAVE_NAMES[idx], sizeof(inst.name) - 1);
    inst.type          = INST_WAVEFORM;
    inst.shape         = (WaveShape)idx;
    inst.wt_data       = nullptr;
    inst.envelope      = Persistence::envelope(envSlot(0, idx));
    AudioEngine::setInstrument(inst);
    cur_inst_kind = 0;
    cur_inst_idx  = idx;
    Persistence::setLastInstrument(0, idx);
}

static void selectWavetable(uint8_t wt_idx) {
    if (wt_idx >= WAVETABLE_COUNT) return;
    Instrument inst = {};
    strncpy(inst.name, WAVETABLES[wt_idx].name, sizeof(inst.name) - 1);
    inst.type          = INST_WAVETABLE;
    inst.shape         = SHAPE_SINE;
    inst.wt_data       = WAVETABLES[wt_idx].data;
    inst.envelope      = Persistence::envelope(envSlot(1, wt_idx));
    AudioEngine::setInstrument(inst);
    cur_inst_kind = 1;
    cur_inst_idx  = wt_idx;
    Persistence::setLastInstrument(1, wt_idx);
}

// ----------------------------- envelope I/O --------------------------------
// Convert wavetable per-sample envelope counts back to ms / percent for the
// Envelope menu.  The SoundFont decoder bakes one envelope per sample
// block; we use sample[0] as representative -- accurate for pitched
// instruments (samples share timing), but kit instruments like TR-808
// only show the first zone's envelope here.
//
// Library encoding (synth_wavetable.cpp, STATE_DECAY -> STATE_SUSTAIN):
//   count = ms * SAMPLES_PER_MSEC / ENVELOPE_PERIOD
//   env_mult during sustain = UNITY_GAIN - SUSTAIN_MULT
// so SUSTAIN_MULT is the *attenuation*, not the held level.
static ADSR wavetableEnvelope(const AudioSynthWavetable::instrument_data* d) {
    using WT = AudioSynthWavetable;
    if (d == nullptr || d->sample_count == 0) return DEFAULT_ADSR;
    const WT::sample_data& s = d->samples[0];
    constexpr float ms_per_count = (float)WT::ENVELOPE_PERIOD / WT::SAMPLES_PER_MSEC;
    auto toMs = [&](uint32_t count) -> uint16_t {
        float ms = (float)count * ms_per_count + 0.5f;
        if (ms > 65535.0f) return 65535;
        return (uint16_t)ms;
    };
    ADSR env;
    env.attack_ms  = toMs(s.ATTACK_COUNT);
    env.decay_ms   = toMs(s.DECAY_COUNT);
    env.release_ms = toMs(s.RELEASE_COUNT);
    int64_t held = (int64_t)WT::UNITY_GAIN - (int64_t)s.SUSTAIN_MULT;
    if (held < 0)               held = 0;
    if (held > WT::UNITY_GAIN)  held = WT::UNITY_GAIN;
    env.sustain_pct = (uint8_t)((held * 100) / WT::UNITY_GAIN);
    return env;
}

static ADSR loadEnvelopeFor(uint8_t kind, uint8_t idx) {
    if (kind == 0)              return Persistence::envelope(envSlot(0, idx));
    if (kind == 1) {
        if (idx >= WAVETABLE_COUNT) return DEFAULT_ADSR;
        return wavetableEnvelope(WAVETABLES[idx].data);
    }
    return DEFAULT_ADSR;
}

static void saveEnvelopeFor(uint8_t kind, uint8_t idx, const ADSR& env) {
    if (kind == 0) {
        Persistence::setEnvelope(envSlot(0, idx), env);
    }
    // kind == 1 (wavetable): no-op.  The envelope is baked into the
    // SoundFont sample_data and can't be overridden from outside the
    // AudioSynthWavetable object, so the Envelope page is read-only for
    // wavetable instruments (see updateEnvelope's gate on edit_mode).
}

static void applyEnvelopeEdit(const ADSR& env) {
    uint8_t k = (env_target_kind == 0xFF) ? cur_inst_kind : env_target_kind;
    uint8_t i = (env_target_kind == 0xFF) ? cur_inst_idx  : env_target_idx;
    saveEnvelopeFor(k, i, env);
    if (k == cur_inst_kind && i == cur_inst_idx) {
        AudioEngine::applyEnvelopeToActive(env);
    }
}

// ============================ page handlers ================================
static void cursorUp(uint8_t n)   { cursor = (cursor == 0) ? (n - 1) : (cursor - 1); }
static void cursorDown(uint8_t n) { cursor = (uint8_t)((cursor + 1) % n); }

// ----- ROOT --------------------------------------------------------------
static const char* ROOT_LABELS[5] = {
    "Instruments", "Envelope", "Effects", "Tempo", "Settings"
};

static void updateRoot(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = 5;
    if (e == Controls::JE_UP)        cursorUp(N);
    else if (e == Controls::JE_DOWN) cursorDown(N);
    else if (e == Controls::JE_RIGHT || click) {
        switch (cursor) {
            case 0: enterPage(PAGE_INSTRUMENTS); break;
            case 1: env_target_kind = 0xFF; enterPage(PAGE_ENVELOPE); break;
            case 2: enterPage(PAGE_EFFECTS); break;
            case 3: enterPage(PAGE_TEMPO); break;
            case 4: enterPage(PAGE_SETTINGS); break;
        }
    }
    clampScroll(N);
}

static void renderRoot() {
    Display::MenuItemView v[5];
    for (int i = 0; i < 5; i++) {
        v[i] = { ROOT_LABELS[i], nullptr, false, false, false };
    }
    Display::showMenu("Mini Synth", v, 5, cursor, scroll);
}

// ----- INSTRUMENTS -------------------------------------------------------
static const char* INST_CAT_LABELS[7] = {
    "Waveforms", "Piano", "Strings", "Brass", "Mallets", "Synth", "Drums"
};

static void updateInstruments(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = 7;
    if (e == Controls::JE_UP)        cursorUp(N);
    else if (e == Controls::JE_DOWN) cursorDown(N);
    else if (e == Controls::JE_RIGHT || click) {
        switch (cursor) {
            case 0: enterPage(PAGE_WAVEFORMS); break;
            case 1: enterPage(PAGE_PIANO);     break;
            case 2: enterPage(PAGE_STRINGS);   break;
            case 3: enterPage(PAGE_BRASS);     break;
            case 4: enterPage(PAGE_MALLETS);   break;
            case 5: enterPage(PAGE_SYNTH);     break;
            case 6: enterPage(PAGE_DRUMS);     break;
        }
    }
    clampScroll(N);
}

static void renderInstruments() {
    Display::MenuItemView v[7];
    for (int i = 0; i < 7; i++) {
        v[i] = { INST_CAT_LABELS[i], nullptr, false, false, false };
    }
    Display::showMenu("Instruments", v, 7, cursor, scroll);
}

// ----- WAVEFORMS ---------------------------------------------------------
static void updateWaveforms(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = 6;
    if (e == Controls::JE_UP)        cursorUp(N);
    else if (e == Controls::JE_DOWN) cursorDown(N);
    else if (click) {
        selectWaveform(cursor);
    } else if (e == Controls::JE_RIGHT) {
        env_target_kind = 0;
        env_target_idx  = cursor;
        enterPage(PAGE_ENVELOPE);
    }
    clampScroll(N);
}

static void renderWaveforms() {
    Display::MenuItemView v[6];
    for (int i = 0; i < 6; i++) {
        bool here = (cur_inst_kind == 0 && cur_inst_idx == i);
        v[i] = { WAVE_NAMES[i], here ? "*" : nullptr, false, false, false };
    }
    Display::showMenu("Waveforms", v, 6, cursor, scroll);
}

// ----- WAVETABLE CATEGORIES (Piano / Strings / Brass) --------------------
static void updateWavetableCategory(WtCat cat, Controls::JoystickEdge e, bool click) {
    uint8_t N = wavetableCount(cat);
    if (N == 0) return;
    if (e == Controls::JE_UP)        cursorUp(N);
    else if (e == Controls::JE_DOWN) cursorDown(N);
    else if (click) {
        selectWavetable(wavetableAt(cat, cursor));
    } else if (e == Controls::JE_RIGHT) {
        env_target_kind = 1;
        env_target_idx  = wavetableAt(cat, cursor);
        enterPage(PAGE_ENVELOPE);
    }
    clampScroll(N);
}

static void renderWavetableCategory(WtCat cat, const char* title) {
    uint8_t N = wavetableCount(cat);
    if (N == 0) {
        Display::MenuItemView v[1] = { { "(empty)", nullptr, false, false, false } };
        Display::showMenu(title, v, 1, 0, 0);
        return;
    }
    // Sized for the worst-case category (if every wavetable ended up in one
    // category we'd still fit).  Display::showMenu does its own scrolling
    // via scroll_offset, so this just needs to be >= N for safety.
    Display::MenuItemView v[WAVETABLE_COUNT];
    for (uint8_t i = 0; i < N; i++) {
        uint8_t wt = wavetableAt(cat, i);
        bool here = (cur_inst_kind == 1 && cur_inst_idx == wt);
        v[i] = { WAVETABLES[wt].name, here ? "*" : nullptr, false, false, false };
    }
    Display::showMenu(title, v, N, cursor, scroll);
}

// ----- ENVELOPE ----------------------------------------------------------
static const char* ENV_LABELS[4] = { "Attack", "Decay", "Sustain", "Release" };

static void updateEnvelope(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = 4;
    // Wavetable envelopes are baked into the SoundFont sample_data and
    // can't be overridden from outside AudioSynthWavetable, so the
    // Envelope page is read-only for that kind -- the user can still
    // navigate to see attack/decay/sustain/release but click no longer
    // enters edit_mode.
    const uint8_t target_kind = (env_target_kind == 0xFF) ? cur_inst_kind : env_target_kind;
    const bool    read_only   = (target_kind == 1);

    if (edit_mode) {
        // CLICK confirms and exits edit mode.
        if (click) { leaveEditMode(); clampScroll(N); return; }
        // UP / DOWN exits edit mode and moves the cursor.
        if (e == Controls::JE_UP)   { leaveEditMode(); cursorUp(N);   clampScroll(N); return; }
        if (e == Controls::JE_DOWN) { leaveEditMode(); cursorDown(N); clampScroll(N); return; }

        // LEFT / RIGHT adjust the highlighted parameter.
        const EditStep& s = (cursor == 2) ? STEP_PERCENT : STEP_TIME;
        int32_t delta = editDelta(s, e);
        if (delta != 0) {
            uint8_t k = (env_target_kind == 0xFF) ? cur_inst_kind : env_target_kind;
            uint8_t i = (env_target_kind == 0xFF) ? cur_inst_idx  : env_target_idx;
            ADSR env = loadEnvelopeFor(k, i);
            switch (cursor) {
                case 0: env.attack_ms   = (uint16_t)clampDelta(env.attack_ms,   delta, 0, 5000); break;
                case 1: env.decay_ms    = (uint16_t)clampDelta(env.decay_ms,    delta, 0, 5000); break;
                case 2: env.sustain_pct = (uint8_t) clampDelta(env.sustain_pct, delta, 0, 100);  break;
                case 3: env.release_ms  = (uint16_t)clampDelta(env.release_ms,  delta, 0, 5000); break;
            }
            applyEnvelopeEdit(env);
        }
    } else {
        if (e == Controls::JE_UP)        cursorUp(N);
        else if (e == Controls::JE_DOWN) cursorDown(N);
        else if (click && !read_only)    edit_mode = true;
    }
    clampScroll(N);
}

static void renderEnvelope() {
    uint8_t k = (env_target_kind == 0xFF) ? cur_inst_kind : env_target_kind;
    uint8_t i = (env_target_kind == 0xFF) ? cur_inst_idx  : env_target_idx;
    ADSR env  = loadEnvelopeFor(k, i);
    // Brackets around the edited value make it visually clear that
    // LEFT / RIGHT will change it -- the row highlight alone could be
    // mistaken for plain cursor selection.
    auto fmt = [](char* dst, size_t cap, bool editing, const char* unit, int v) {
        if (editing) snprintf(dst, cap, "<%d%s>", v, unit);
        else         snprintf(dst, cap,  "%d%s",  v, unit);
    };
    fmt(value_buf[0], 12, edit_mode && cursor == 0, "ms", env.attack_ms);
    fmt(value_buf[1], 12, edit_mode && cursor == 1, "ms", env.decay_ms);
    fmt(value_buf[2], 12, edit_mode && cursor == 2, "%",  env.sustain_pct);
    fmt(value_buf[3], 12, edit_mode && cursor == 3, "ms", env.release_ms);
    Display::MenuItemView v[4];
    for (int j = 0; j < 4; j++) {
        v[j] = { ENV_LABELS[j], value_buf[j], false, false, false };
    }
    // Title cues which envelopes can be edited.  Waveforms store theirs in
    // Persistence (editable); wavetables (Piano / Strings / Brass /
    // Mallets / Synth / Drums) get them from the SoundFont sample_data
    // (read-only).
    const char* title = (k == 1) ? "Envelope (Read-Only)" : "Envelope";
    Display::showMenu(title, v, 4, cursor, scroll);
}

// ----- EFFECTS -----------------------------------------------------------
static void updateEffects(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = FX_COUNT;
    if (e == Controls::JE_UP)        cursorUp(N);
    else if (e == Controls::JE_DOWN) cursorDown(N);
    else if (click) {
        EffectId id = FX_DISPLAY_ORDER[cursor];
        bool on = !AudioEngine::isEffectEnabled(id);
        AudioEngine::setEffectEnabled(id, on);
        Persistence::setEffectEnabled((uint8_t)id, on);
        // Filter is the only effect with no bypass mixer -- on/off is
        // realised by pushing the FX-pot cutoff or 20 kHz (wide open).
        // Apply the pot position immediately on enable; otherwise the
        // cutoff stays at whatever it last had, which the user can't see
        // from here.
        if (id == FX_FILTER && on) {
            AudioEngine::setFilterCutoff(fxPotToCutoff(Controls::fxPot()));
        }
    }
    clampScroll(N);
}

static void renderEffects() {
    Display::MenuItemView v[FX_COUNT];
    for (int i = 0; i < FX_COUNT; i++) {
        v[i].label        = EFFECT_NAMES[i];
        v[i].value        = nullptr;
        v[i].is_toggle    = true;
        v[i].toggle_state = AudioEngine::isEffectEnabled(FX_DISPLAY_ORDER[i]);
        v[i].is_back      = false;
    }
    Display::showMenu("Effects", v, FX_COUNT, cursor, scroll);
}

// ----- TEMPO -------------------------------------------------------------
// Three rows: BPM (joystick-edit, 40..240), Metronome (toggle), Volume
// (joystick-edit, 0..100 %).  All persist via the looper-config EEPROM
// blob -- separate from the main blob so adding fields here doesn't wipe
// envelopes.
static const char* TEMPO_LABELS[3] = { "BPM", "Metronome", "Volume" };
constexpr EditStep STEP_VOL_PCT    = { 5,  10,  80, 30 };

static void updateTempo(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = 3;
    // BPM editing is locked while a loop is in flight -- the loop was
    // recorded at the previous BPM and would no longer match the grid.
    // Metronome on/off and Volume stay editable.
    const bool bpm_locked = Looper::isActive();

    if (edit_mode) {
        if (click)                  { leaveEditMode(); clampScroll(N); return; }
        if (e == Controls::JE_UP)   { leaveEditMode(); cursorUp(N);   clampScroll(N); return; }
        if (e == Controls::JE_DOWN) { leaveEditMode(); cursorDown(N); clampScroll(N); return; }

        if (cursor == 0 && !bpm_locked) {
            int32_t d = editDelta(STEP_BPM, e);
            if (d != 0) {
                int32_t v = clampDelta((int32_t)Tempo::bpm(), d,
                                       Tempo::MIN_BPM, Tempo::MAX_BPM);
                Tempo::setBPM((uint16_t)v);
            }
        } else if (cursor == 2) {
            int32_t d = editDelta(STEP_VOL_PCT, e);
            if (d != 0) {
                int32_t v = clampDelta((int32_t)Tempo::metronomeVolume(),
                                       d, 0, 100);
                Tempo::setMetronomeVolume((uint8_t)v);
            }
        }
    } else {
        if (e == Controls::JE_UP)        cursorUp(N);
        else if (e == Controls::JE_DOWN) cursorDown(N);
        else if (click) {
            if (cursor == 0 && !bpm_locked) {
                edit_mode = true;
            } else if (cursor == 1) {
                Tempo::setMetronomeEnabled(!Tempo::metronomeEnabled());
            } else if (cursor == 2) {
                edit_mode = true;
            }
        } else if (e == Controls::JE_RIGHT) {
            if      (cursor == 0 && !bpm_locked) edit_mode = true;
            else if (cursor == 2)                edit_mode = true;
        }
    }
    clampScroll(N);
}

static void renderTempo() {
    const bool bpm_locked = Looper::isActive();
    const bool edit_bpm   = edit_mode && cursor == 0 && !bpm_locked;
    const bool edit_vol   = edit_mode && cursor == 2;

    if (edit_bpm)         snprintf(value_buf[0], 12, "<%u>", Tempo::bpm());
    else if (bpm_locked)  snprintf(value_buf[0], 12,  "%u*", Tempo::bpm());
    else                  snprintf(value_buf[0], 12,  "%u",  Tempo::bpm());

    if (edit_vol) snprintf(value_buf[2], 12, "<%u%%>", Tempo::metronomeVolume());
    else          snprintf(value_buf[2], 12,  "%u%%",  Tempo::metronomeVolume());

    Display::MenuItemView v[3];
    v[0] = { TEMPO_LABELS[0], value_buf[0], false, false, false };
    v[1].label        = TEMPO_LABELS[1];
    v[1].value        = nullptr;
    v[1].is_toggle    = true;
    v[1].toggle_state = Tempo::metronomeEnabled();
    v[1].is_back      = false;
    v[2] = { TEMPO_LABELS[2], value_buf[2], false, false, false };
    Display::showMenu("Tempo", v, 3, cursor, scroll);
}

// ----- SETTINGS ----------------------------------------------------------
// Master Volume removed -- the VOL pot already controls it live in
// PAGE_PLAY, a Settings row was redundant.  Now: Voice Count (edit),
// Tuning (submenu), Battery (submenu), Reset (factory reset with confirm).
static const char* SETTINGS_LABELS[4] = {
    "Voice Count", "Tuning", "Battery", "Reset"
};

static void updateSettings(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = 4;

    if (edit_mode) {
        // Only Voice Count (cursor 0) is editable here.
        if (click) { leaveEditMode(); clampScroll(N); return; }
        if (e == Controls::JE_UP)   { leaveEditMode(); cursorUp(N);   clampScroll(N); return; }
        if (e == Controls::JE_DOWN) { leaveEditMode(); cursorDown(N); clampScroll(N); return; }

        int32_t delta = editDelta(STEP_VC, e);
        if (delta != 0) {
            int32_t vc = clampDelta(Persistence::voiceCount(), delta, 1, MAX_VOICES);
            AudioEngine::setVoiceCount((uint8_t)vc);
            Persistence::setVoiceCount((uint8_t)vc);
        }
    } else {
        if (e == Controls::JE_UP)        cursorUp(N);
        else if (e == Controls::JE_DOWN) cursorDown(N);
        else if (e == Controls::JE_RIGHT || click) {
            switch (cursor) {
                case 0: edit_mode = true; break;                  // Voice Count
                case 1: enterPage(PAGE_TUNING); break;
                case 2: enterPage(PAGE_BATTERY); break;
                case 3: enterPage(PAGE_RESET_CONFIRM); break;
            }
        }
    }
    clampScroll(N);
}

static void renderSettings() {
    const bool editing_vc = edit_mode && cursor == 0;
    if (editing_vc) snprintf(value_buf[0], 12, "<%u>", Persistence::voiceCount());
    else            snprintf(value_buf[0], 12,  "%u",  Persistence::voiceCount());
    Display::MenuItemView v[4];
    v[0] = { SETTINGS_LABELS[0], value_buf[0], false, false, false };
    v[1] = { SETTINGS_LABELS[1], nullptr,      false, false, false };
    v[2] = { SETTINGS_LABELS[2], nullptr,      false, false, false };
    v[3] = { SETTINGS_LABELS[3], nullptr,      false, false, false };
    Display::showMenu("Settings", v, 4, cursor, scroll);
}

// ----- TUNING ------------------------------------------------------------
static const char* TUNING_LABELS[3] = { "Concert Pitch", "Scale", "Root" };

static void updateTuning(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = 3;

    if (edit_mode) {
        if (click) { leaveEditMode(); clampScroll(N); return; }
        if (e == Controls::JE_UP)   { leaveEditMode(); cursorUp(N);   clampScroll(N); return; }
        if (e == Controls::JE_DOWN) { leaveEditMode(); cursorDown(N); clampScroll(N); return; }

        switch (cursor) {
            case 0: {
                // Concert pitch (432..448 Hz, 1 Hz step)
                int32_t hz = (int32_t)(Persistence::concertPitchHz() + 0.5f);
                int32_t d  = editDelta(STEP_HZ, e);
                if (d != 0) {
                    hz = clampDelta(hz, d, 432, 448);
                    AudioEngine::setConcertPitchHz((float)hz);
                    Persistence::setConcertPitchHz((float)hz);
                }
                break;
            }
            case 1: {
                // Scale (0..SCALE_COUNT-1, clamped, no wrap)
                int32_t d = editDelta(STEP_ENUM, e);
                if (d != 0) {
                    int32_t s = clampDelta(Persistence::scale(), d,
                                           0, SCALE_COUNT - 1);
                    Persistence::setScale((uint8_t)s);
                }
                break;
            }
            case 2: {
                // Root note (0..11, clamped)
                int32_t d = editDelta(STEP_ENUM, e);
                if (d != 0) {
                    int32_t r = clampDelta(Persistence::rootNote(), d, 0, 11);
                    Persistence::setRootNote((uint8_t)r);
                }
                break;
            }
        }
    } else {
        if (e == Controls::JE_UP)        cursorUp(N);
        else if (e == Controls::JE_DOWN) cursorDown(N);
        else if (e == Controls::JE_RIGHT || click) edit_mode = true;
    }
    clampScroll(N);
}

static void renderTuning() {
    const bool e0 = edit_mode && cursor == 0;
    const bool e1 = edit_mode && cursor == 1;
    const bool e2 = edit_mode && cursor == 2;
    if (e0) snprintf(value_buf[0], 12, "<%.0fHz>", Persistence::concertPitchHz());
    else    snprintf(value_buf[0], 12,  "%.0fHz",  Persistence::concertPitchHz());
    const char* scale_n = SCALE_NAMES[Persistence::scale() % SCALE_COUNT];
    const char* root_n  = NOTE_NAMES[Persistence::rootNote() % 12];
    if (e1) snprintf(value_buf[1], 12, "<%s>", scale_n);
    else    snprintf(value_buf[1], 12,  "%s",  scale_n);
    if (e2) snprintf(value_buf[2], 12, "<%s>", root_n);
    else    snprintf(value_buf[2], 12,  "%s",  root_n);
    Display::MenuItemView v[3];
    v[0] = { TUNING_LABELS[0], value_buf[0], false, false, false };
    v[1] = { TUNING_LABELS[1], value_buf[1], false, false, false };
    v[2] = { TUNING_LABELS[2], value_buf[2], false, false, false };
    Display::showMenu("Tuning", v, 3, cursor, scroll);
}

// ----- BATTERY -----------------------------------------------------------
static void updateBattery(Controls::JoystickEdge e, bool click) {
    // Both rows are read-only displays, but the cursor still navigates
    // between them so the user can see which row is "selected".
    constexpr uint8_t N = 2;
    if (e == Controls::JE_UP)        cursorUp(N);
    else if (e == Controls::JE_DOWN) cursorDown(N);
    (void)click;
    clampScroll(N);
}

static void renderBattery() {
    snprintf(value_buf[0], 12, "%.2fV", Controls::batteryVoltage());
    snprintf(value_buf[1], 12, "%u%%",  Controls::batteryPercent());
    Display::MenuItemView v[2];
    v[0] = { "Voltage", value_buf[0], false, false, false };
    v[1] = { "Charge",  value_buf[1], false, false, false };
    Display::showMenu("Battery", v, 2, cursor, scroll);
}

// ----- RESET CONFIRM ------------------------------------------------------
// Two-option prompt: "Cancel" (cursor 0, default) and "Reset" (cursor 1).
// LEFT also cancels via the normal popPage path in tick().  Cursor defaults
// to Cancel because enterPage() always sets cursor = 0 -- the safe row.
static const char* RESET_LABELS[2] = { "Cancel", "Reset" };

static void doFactoryReset() {
    AudioEngine::allNotesOff();
    Persistence::reset();

    // Re-push fresh defaults to the live AudioEngine state.  Master volume
    // is not persisted, so it stays wherever the VOL pot currently sits.
    AudioEngine::setVoiceCount(Persistence::voiceCount());
    AudioEngine::setConcertPitchHz(Persistence::concertPitchHz());
    for (int i = 0; i < FX_COUNT; i++) {
        AudioEngine::setEffectEnabled((EffectId)i, false);
    }
    AudioEngine::setFilterCutoff(20000.0f);

    // Default instrument is the first math waveform (sine).
    selectWaveform(0);

    exitToPlay();
}

static void updateResetConfirm(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = 2;
    if (e == Controls::JE_UP)        cursorUp(N);
    else if (e == Controls::JE_DOWN) cursorDown(N);
    else if (click) {
        if (cursor == 1) doFactoryReset();
        else             popPage();
    }
    clampScroll(N);
}

static void renderResetConfirm() {
    Display::MenuItemView v[2];
    v[0] = { RESET_LABELS[0], nullptr, false, false, false };
    v[1] = { RESET_LABELS[1], nullptr, false, false, false };
    Display::showMenu("Reset defaults?", v, 2, cursor, scroll);
}

// ----- LOOP END PROMPT ---------------------------------------------------
// Three-row menu: Cancel (resumes playback) / Save (writes WAV to SD) /
// Clear (discards loop).  Save's WAV-encoding lives in Looper::endChoice().
static const char* LOOP_END_LABELS[3] = { "Cancel", "Save", "Clear" };

static void updateLoopEnd(Controls::JoystickEdge e, bool click) {
    constexpr uint8_t N = 3;
    if (e == Controls::JE_UP)        cursorUp(N);
    else if (e == Controls::JE_DOWN) cursorDown(N);
    else if (click) {
        switch (cursor) {
            case 0: Looper::endChoice(Looper::END_CANCEL); break;
            case 1: Looper::endChoice(Looper::END_SAVE);   break;
            case 2: Looper::endChoice(Looper::END_CLEAR);  break;
        }
        // endChoice() moves looper out of END_PROMPT; return to PLAY HUD.
        exitToPlay();
        return;
    }
    clampScroll(N);
}

static void renderLoopEnd() {
    Display::MenuItemView v[3];
    for (int i = 0; i < 3; i++) {
        v[i] = { LOOP_END_LABELS[i], nullptr, false, false, false };
    }
    Display::showMenu("End looper?", v, 3, cursor, scroll);
}

// ============================ public API ===================================
void begin() {
    Persistence::load();

    // Master volume + FX (filter cutoff) are NOT persistent -- they pick
    // up the live pot positions at boot.  setMasterVolume() refuses to
    // touch master.gain() until boot_ready, so this is safe even though
    // Controls has already populated pot_vol_smooth in Controls::begin().
    AudioEngine::setMasterVolume(Controls::volPot());
    AudioEngine::setVoiceCount(Persistence::voiceCount());
    AudioEngine::setConcertPitchHz(Persistence::concertPitchHz());

    uint8_t fx = Persistence::fxEnabledBits();
    for (int i = 0; i < FX_COUNT; i++) {
        AudioEngine::setEffectEnabled((EffectId)i, (fx >> i) & 1u);
    }

    // Filter cutoff at boot: pot-derived if FX_FILTER was persisted enabled,
    // otherwise wide open.  AudioEngine::setEffectEnabled(FX_FILTER, false)
    // has already pushed 20 kHz, so the explicit setFilterCutoff(20000) is
    // belt-and-braces.
    if (AudioEngine::isEffectEnabled(FX_FILTER)) {
        AudioEngine::setFilterCutoff(fxPotToCutoff(Controls::fxPot()));
    } else {
        AudioEngine::setFilterCutoff(20000.0f);
    }

    uint8_t k = Persistence::lastInstrumentKind();
    uint8_t i = Persistence::lastInstrumentIdx();
    bool restored = false;
    if (k == 0 && i < 6)                    { selectWaveform(i);  restored = true; }
    else if (k == 1 && i < WAVETABLE_COUNT) { selectWavetable(i); restored = true; }
    if (!restored) selectWaveform(0);

    current_page = PAGE_PLAY;
    stack_depth = 0;
    leaveEditMode();
}

bool isPlayMode() { return current_page == PAGE_PLAY; }
bool wantsMute()  { return Controls::anyJackInserted(); }

uint8_t applyScale(uint8_t midi_note) {
    uint8_t scale = Persistence::scale();
    if (scale == SCALE_CHROMATIC) return midi_note;
    if (scale >= SCALE_COUNT)     return midi_note;
    int root = Persistence::rootNote();
    int n = (int)midi_note - root;
    int oct;
    if (n >= 0) oct = n / 12;
    else        oct = -((-n + 11) / 12);
    int interval = ((n - oct * 12) % 12 + 12) % 12;
    const int8_t* intervals = SCALE_INTERVALS[scale];
    int best_int  = intervals[0];
    int best_dist = abs(interval - intervals[0]);
    for (int i = 1; i < 8 && intervals[i] >= 0; i++) {
        int d = abs(interval - (int)intervals[i]);
        if (d < best_dist) { best_dist = d; best_int = intervals[i]; }
    }
    int snapped = root + oct * 12 + best_int;
    if (snapped < 0)   snapped = 0;
    if (snapped > 127) snapped = 127;
    return (uint8_t)snapped;
}

void tick() {
    // -------------------- amp mute follows jack-detect ---------------------
    // Never enable amps before silent I2S blocks have flushed --
    // AudioEngine::isReady().
    bool mute = Controls::anyJackInserted() || !AudioEngine::isReady();
    AudioEngine::setAmpsEnabled(!mute);

    // ---------- looper transport (Oct+ & Oct- combo) ---------------------
    // Acted on regardless of current page, so a user navigating menus while
    // a loop is playing can still stop or save it.  Always read both events
    // so the latched flags never persist across mode transitions.
    const bool loop_short = Controls::looperShortPressed();
    const bool loop_long  = Controls::looperLongHeld();
    if (loop_short) Looper::trigger();
    if (loop_long)  Looper::triggerLong();
    // If the trigger started the count-in, force the UI to PLAY so the
    // user actually sees the 3/2/1/GO overlay (rendered in PAGE_PLAY only).
    if (Looper::state() == Looper::ARMED && current_page != PAGE_PLAY) {
        exitToPlay();
    }
    // If the long-hold opened the end prompt, force the UI to its page so
    // the user can pick Save / Clear / Cancel.
    if (Looper::state() == Looper::END_PROMPT &&
        current_page != PAGE_LOOP_END) {
        Keyboard::setScanEnabled(false);
        AudioEngine::allNotesOff();
        stack_depth   = 0;
        current_page  = PAGE_LOOP_END;
        cursor = 0; scroll = 0;
        leaveEditMode();
    }

    // ------------------------ PLAY MODE ------------------------------------
    if (current_page == PAGE_PLAY) {
        // Master volume is non-persistent -- tracks the live VOL pot only.
        if (Controls::volPotMoved(0.005f)) {
            AudioEngine::setMasterVolume(Controls::volPot());
        }
        // FX pot - log filter cutoff 20 Hz .. 20 kHz, but only while the
        // user has enabled the Filter effect.  When Filter is disabled the
        // cutoff is pinned at 20 kHz (transparent) and the pot is inert.
        // Also stamp last_fx_move_ms so the bottom HUD bar swaps to the
        // filter-position bar for FX_BAR_HOLD_MS after the last twist.
        static uint32_t last_fx_move_ms = 0;
        constexpr uint32_t FX_BAR_HOLD_MS = 2000;
        if (AudioEngine::isEffectEnabled(FX_FILTER) &&
            Controls::fxPotMoved(0.005f)) {
            AudioEngine::setFilterCutoff(fxPotToCutoff(Controls::fxPot()));
            last_fx_move_ms = millis();
        }
        AudioEngine::setPitchBend(Controls::joystickX() * PITCH_BEND_RANGE_SEMI);
        AudioEngine::setModulation(Controls::modDepth());

        Display::HudData h = {};
        h.instrument_name = AudioEngine::currentInstrument().name;
        h.octave_shift    = Controls::octaveShift();
        h.battery_pct     = Controls::batteryPercent();
        h.battery_volts   = Controls::batteryVoltage();
        h.jack_inserted   = mute;
        h.vol_pct         = Controls::volPotPct();         // live pot, not EEPROM
        h.active_voices   = AudioEngine::activeVoiceCount();
        h.pitch_bend_semi = AudioEngine::pitchBendSemi();
        h.mod_depth       = AudioEngine::modDepth();
        h.fx_bits         = 0;
        for (int i = 0; i < FX_COUNT; i++) {
            if (AudioEngine::isEffectEnabled((EffectId)i)) h.fx_bits |= (1u << i);
        }
        // Swap the bottom-row bar to LPF position while the user is
        // actively adjusting the FX pot (within FX_BAR_HOLD_MS of the
        // last twist), provided the Filter effect is enabled.  Otherwise
        // the bar continues to show the master volume.
        h.show_fx_bar = AudioEngine::isEffectEnabled(FX_FILTER) &&
                        last_fx_move_ms != 0 &&
                        (millis() - last_fx_move_ms) < FX_BAR_HOLD_MS;
        h.fx_pct      = Controls::fxPotPct();

        // ---- tempo dot + looper visuals ----
        // Show the dot whenever either the metronome OR the looper wants a
        // beat reference (either provides a use for it).
        const Looper::State ls = Looper::state();
        h.tempo_dot_visible = Tempo::metronomeEnabled() ||
                              (ls != Looper::IDLE);
        // Solid (always-on) dot during the active record states.
        h.tempo_dot_solid   = (ls == Looper::RECORDING) ||
                              (ls == Looper::OVERDUB);
        // Latch each beat into an 80 ms flash window.  Using beatJustFired
        // (instead of beatPhase) guarantees the pulse is captured even
        // when HUD_REFRESH_MS is wider than the flash window at fast BPMs
        // (e.g. 240 BPM = 250 ms period, narrower than 3 HUD refreshes).
        static uint32_t flash_until_ms = 0;
        constexpr uint32_t FLASH_MS = 80;
        if (Tempo::beatJustFired()) {
            flash_until_ms = millis() + FLASH_MS;
        }
        h.tempo_dot_flash = (int32_t)(flash_until_ms - millis()) > 0;
        h.bar_position    = Tempo::beatInBar();
        // Countdown overlay during ARMED.  countdownDigit() returns 0xFF
        // in every other state, so unconditionally calling it is safe
        // and saves a state-check here.
        h.countdown_digit   = Looper::countdownDigit();
        Display::showPlayHUD(h);

        if (Controls::joystickClicked()) {
            Keyboard::setScanEnabled(false);
            AudioEngine::allNotesOff();
            stack_depth = 0;
            current_page = PAGE_ROOT;
            cursor = 0; scroll = 0;
            leaveEditMode();
        }
        return;
    }

    // ------------------------ MENU MODE ------------------------------------
    // Consume joystick events unconditionally so latched flags (left-held,
    // pending edge, click) don't leak across edit-mode transitions and
    // fire spuriously next tick.
    const bool                   left_held = Controls::joystickLeftHeld();
    const Controls::JoystickEdge e         = Controls::joystickEdge();
    const bool                   click     = Controls::joystickClicked();

    // While edit_mode is on, LEFT means "decrement value", so neither the
    // long-hold-LEFT exit-menu gesture nor the LEFT-as-back shortcut
    // should fire -- they'd misread an in-progress value adjustment.
    if (!edit_mode) {
        // LOOP_END prompt: LEFT (or LEFT-held) acts as Cancel.  Must go
        // through Looper::endChoice() -- otherwise the looper stays in
        // END_PROMPT while the UI quietly returned to PLAY, and the next
        // combo-trigger would land on a stale prompt.
        if (current_page == PAGE_LOOP_END &&
            (left_held || e == Controls::JE_LEFT)) {
            Looper::endChoice(Looper::END_CANCEL);
            exitToPlay();
            return;
        }
        if (left_held) { exitToPlay(); return; }
        if (e == Controls::JE_LEFT) {
            if (current_page == PAGE_ROOT && stack_depth == 0) exitToPlay();
            else                                                popPage();
            return;
        }
    }

    switch (current_page) {
        case PAGE_ROOT:           updateRoot(e, click); break;
        case PAGE_INSTRUMENTS:    updateInstruments(e, click); break;
        case PAGE_WAVEFORMS:      updateWaveforms(e, click); break;
        case PAGE_PIANO:          updateWavetableCategory(WT_PIANO,   e, click); break;
        case PAGE_STRINGS:        updateWavetableCategory(WT_STRINGS, e, click); break;
        case PAGE_BRASS:          updateWavetableCategory(WT_BRASS,   e, click); break;
        case PAGE_MALLETS:        updateWavetableCategory(WT_MALLETS, e, click); break;
        case PAGE_SYNTH:          updateWavetableCategory(WT_SYNTH,   e, click); break;
        case PAGE_DRUMS:          updateWavetableCategory(WT_DRUMS,   e, click); break;
        case PAGE_ENVELOPE:       updateEnvelope(e, click); break;
        case PAGE_EFFECTS:        updateEffects(e, click); break;
        case PAGE_TEMPO:          updateTempo(e, click); break;
        case PAGE_SETTINGS:       updateSettings(e, click); break;
        case PAGE_TUNING:         updateTuning(e, click); break;
        case PAGE_BATTERY:        updateBattery(e, click); break;
        case PAGE_RESET_CONFIRM:  updateResetConfirm(e, click); break;
        case PAGE_LOOP_END:       updateLoopEnd(e, click); break;
        default: break;
    }

    switch (current_page) {
        case PAGE_ROOT:           renderRoot(); break;
        case PAGE_INSTRUMENTS:    renderInstruments(); break;
        case PAGE_WAVEFORMS:      renderWaveforms(); break;
        case PAGE_PIANO:          renderWavetableCategory(WT_PIANO,   "Piano");   break;
        case PAGE_STRINGS:        renderWavetableCategory(WT_STRINGS, "Strings"); break;
        case PAGE_BRASS:          renderWavetableCategory(WT_BRASS,   "Brass");   break;
        case PAGE_MALLETS:        renderWavetableCategory(WT_MALLETS, "Mallets"); break;
        case PAGE_SYNTH:          renderWavetableCategory(WT_SYNTH,   "Synth");   break;
        case PAGE_DRUMS:          renderWavetableCategory(WT_DRUMS,   "Drums");   break;
        case PAGE_ENVELOPE:       renderEnvelope(); break;
        case PAGE_EFFECTS:        renderEffects(); break;
        case PAGE_TEMPO:          renderTempo(); break;
        case PAGE_SETTINGS:       renderSettings(); break;
        case PAGE_TUNING:         renderTuning(); break;
        case PAGE_BATTERY:        renderBattery(); break;
        case PAGE_RESET_CONFIRM:  renderResetConfirm(); break;
        case PAGE_LOOP_END:       renderLoopEnd(); break;
        default: break;
    }
}

} // namespace Menu
