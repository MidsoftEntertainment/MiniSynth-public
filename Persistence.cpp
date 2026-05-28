// =============================================================================
// Persistence.cpp - flash-backed EEPROM storage for global settings and
// per-factory-instrument envelopes.
// =============================================================================

#include "Persistence.h"
#include <Arduino.h>
#include <EEPROM.h>
#include <string.h>

namespace Persistence {

static const char    MAGIC[4] = { 'M', 'N', 'S', 'Y' };
// Bump VERSION whenever the on-disk Data layout changes OR the WAVETABLES[]
// order in Menu.cpp changes -- a mismatch reinitialises the blob.
//   VERSION 2: dropped persisted master_vol_pct (now follows the live VOL
//              pot), expanded FACTORY_INST_SLOTS 16 -> 24.
//   VERSION 3: WAVETABLES[] reshuffled (SolarWind2 -> SoloVox_2,
//              SynthMallet_1 appended to Mallets).
//   VERSION 4: replaced Calliope with Space Voice.
static const uint8_t VERSION  = 4;
static const int     EEPROM_ADDR = 0;

struct Data {
    char     magic[4];
    uint8_t  version;
    uint8_t  voice_count;
    uint16_t concert_pitch_x10;
    uint8_t  scale;
    uint8_t  root_note;
    uint8_t  fx_enabled_bits;
    uint8_t  last_instrument_kind;
    uint8_t  last_instrument_idx;
    uint8_t  reserved[3];
    ADSR     envelopes[FACTORY_INST_SLOTS];
};

// ----- looper-config blob (separate offset, magic, version) -----
// Lives high in EEPROM so adding looper fields doesn't force a main-blob
// VERSION bump (which would wipe envelopes).  Offset 512 gives the main
// blob plenty of room to grow (it's currently <300 bytes).
//
//   LOOPER_VERSION 1: tempo_bpm + metronome_on.
//   LOOPER_VERSION 2: + metronome_volume (0..100, default 30).  Bumping
//     re-initialises the blob on first boot of the new firmware, so
//     existing users lose their saved BPM / metronome-on once.
static const char    LOOPER_MAGIC[4] = { 'L', 'P', 'C', 'F' };
static const uint8_t LOOPER_VERSION  = 2;
static const int     LOOPER_ADDR     = 512;

struct LooperData {
    char     magic[4];
    uint8_t  version;
    uint8_t  metronome_on;          // 0 / 1
    uint16_t tempo_bpm;             // clamped to [Tempo::MIN_BPM, Tempo::MAX_BPM]
    uint8_t  metronome_volume;      // 0..100, default 30 (synth is loud)
    uint8_t  reserved[7];
};

static Data       data;
static LooperData lp_data;
static bool       dirty       = false;
static uint32_t   dirty_ms    = 0;
static bool       lp_dirty    = false;
static uint32_t   lp_dirty_ms = 0;

static void markDirty() {
    dirty    = true;
    dirty_ms = millis();
}

static void markLooperDirty() {
    lp_dirty    = true;
    lp_dirty_ms = millis();
}

static void initDefaults() {
    memset(&data, 0, sizeof(data));
    memcpy(data.magic, MAGIC, 4);
    data.version              = VERSION;
    data.voice_count          = MAX_VOICES;
    data.concert_pitch_x10    = 4400;
    data.scale                = SCALE_CHROMATIC;
    data.root_note            = 0;
    data.fx_enabled_bits      = 0;
    data.last_instrument_kind = 0;
    data.last_instrument_idx  = 0;
    for (int i = 0; i < FACTORY_INST_SLOTS; i++) {
        data.envelopes[i] = DEFAULT_ADSR;
    }
}

static void initLooperDefaults() {
    memset(&lp_data, 0, sizeof(lp_data));
    memcpy(lp_data.magic, LOOPER_MAGIC, 4);
    lp_data.version          = LOOPER_VERSION;
    lp_data.tempo_bpm        = 100;
    lp_data.metronome_on     = 0;
    lp_data.metronome_volume = 30;   // quiet by default
}

static void saveLooper() {
    EEPROM.put(LOOPER_ADDR, lp_data);
    lp_dirty = false;
}

void load() {
    EEPROM.get(EEPROM_ADDR, data);
    if (memcmp(data.magic, MAGIC, 4) != 0 || data.version != VERSION) {
        // First boot, corrupted, or layout changed - reinit and persist.
        initDefaults();
        save();
    }
    EEPROM.get(LOOPER_ADDR, lp_data);
    if (memcmp(lp_data.magic, LOOPER_MAGIC, 4) != 0 ||
        lp_data.version != LOOPER_VERSION) {
        initLooperDefaults();
        saveLooper();
    }
}

void begin() {
    load();
}

void save() {
    EEPROM.put(EEPROM_ADDR, data);
    dirty = false;
}

void saveIfDirty() {
    if (dirty    && (millis() - dirty_ms)    > SAVE_DEBOUNCE_MS) save();
    if (lp_dirty && (millis() - lp_dirty_ms) > SAVE_DEBOUNCE_MS) saveLooper();
}

void reset() {
    initDefaults();
    save();
    // The looper blob is intentionally preserved -- wiping the user's BPM
    // / metronome choice as a side effect of "Reset" in Settings would be
    // surprising.  Expose a separate "Reset Looper" action if ever needed.
}

// ------------------------------ setters ----------------------------------
void setVoiceCount(uint8_t n) {
    if (n < 1) n = 1; if (n > MAX_VOICES) n = MAX_VOICES;
    if (data.voice_count != n) { data.voice_count = n; markDirty(); }
}
void setConcertPitchHz(float hz) {
    if (hz < 432.0f) hz = 432.0f; if (hz > 448.0f) hz = 448.0f;
    uint16_t v = (uint16_t)(hz * 10.0f + 0.5f);
    if (data.concert_pitch_x10 != v) { data.concert_pitch_x10 = v; markDirty(); }
}
void setScale(uint8_t s) {
    if (s >= SCALE_COUNT) s = SCALE_CHROMATIC;
    if (data.scale != s) { data.scale = s; markDirty(); }
}
void setRootNote(uint8_t n) {
    n %= 12;
    if (data.root_note != n) { data.root_note = n; markDirty(); }
}
void setEffectEnabled(uint8_t fx_id, bool on) {
    if (fx_id >= 8) return;
    uint8_t mask = (uint8_t)(1u << fx_id);
    uint8_t now  = on ? (uint8_t)(data.fx_enabled_bits | mask)
                      : (uint8_t)(data.fx_enabled_bits & ~mask);
    if (now != data.fx_enabled_bits) { data.fx_enabled_bits = now; markDirty(); }
}
void setLastInstrument(uint8_t kind, uint8_t idx) {
    if (data.last_instrument_kind != kind || data.last_instrument_idx != idx) {
        data.last_instrument_kind = kind;
        data.last_instrument_idx  = idx;
        markDirty();
    }
}
void setEnvelope(uint8_t idx, const ADSR& env) {
    if (idx >= FACTORY_INST_SLOTS) return;
    ADSR& slot = data.envelopes[idx];
    if (memcmp(&slot, &env, sizeof(ADSR)) != 0) {
        slot = env;
        markDirty();
    }
}

// ------------------------------ getters ----------------------------------
uint8_t voiceCount()         { return data.voice_count; }
float   concertPitchHz()     { return data.concert_pitch_x10 / 10.0f; }
uint8_t scale()              { return data.scale; }
uint8_t rootNote()           { return data.root_note; }
uint8_t fxEnabledBits()      { return data.fx_enabled_bits; }
uint8_t lastInstrumentKind() { return data.last_instrument_kind; }
uint8_t lastInstrumentIdx()  { return data.last_instrument_idx; }
ADSR    envelope(uint8_t idx) {
    if (idx >= FACTORY_INST_SLOTS) return DEFAULT_ADSR;
    return data.envelopes[idx];
}

// ------------------------ looper-config (separate blob) ------------------
void setTempoBpm(uint16_t bpm) {
    if (bpm < 40)  bpm = 40;
    if (bpm > 240) bpm = 240;
    if (lp_data.tempo_bpm == bpm) return;
    lp_data.tempo_bpm = bpm;
    markLooperDirty();
}
uint16_t tempoBpm() {
    uint16_t b = lp_data.tempo_bpm;
    if (b < 40)  b = 100;       // tolerate uninitialized in-memory state
    if (b > 240) b = 100;
    return b;
}
void setMetronomeEnabled(bool on) {
    uint8_t v = on ? 1 : 0;
    if (lp_data.metronome_on == v) return;
    lp_data.metronome_on = v;
    markLooperDirty();
}
bool metronomeEnabled() {
    return lp_data.metronome_on != 0;
}
void setMetronomeVolume(uint8_t pct) {
    if (pct > 100) pct = 100;
    if (lp_data.metronome_volume == pct) return;
    lp_data.metronome_volume = pct;
    markLooperDirty();
}
uint8_t metronomeVolume() {
    uint8_t v = lp_data.metronome_volume;
    return (v > 100) ? 30 : v;
}

} // namespace Persistence
