// =============================================================================
// AudioEngine.cpp - 8-voice poly engine.
//
// Audio graph (mono synth, fanned out to stereo at the I2S sink):
//
//   per voice (x8):
//     wave   --> env_wave --> vmix[0]
//     wt     ----------->     vmix[1]
//     vmix --> polyA (v0..v3) / polyB (v4..v7) --> polySum
//
//   polySum --> dist --> bitc --> chor --> flan --> delay --> reverb
//                                                  --> LPF --> masterMix.0
//   loop_player (Looper) ----------------------------------> masterMix.1
//   masterMix --> master.0
//   metronome --> master.1
//   master --> i2s.L, master --> i2s.R
//
// masterMix output is also tapped by AudioRecordQueue in Looper.cpp, so the
// loop captures (FX-processed synth + previously-recorded loop) but NOT the
// metronome and NOT the master-volume scaling.  Looper / metronome objects
// and their cross-TU connections live in their own files; masterMix and
// master are declared extern here so those TUs can attach to them.
//
// Each effect is wired as a wet/dry bypass mixer so it can be toggled
// without rewiring the graph.
// =============================================================================

#include "AudioEngine.h"
#include "Config.h"

#include <math.h>

// ----------------------------- audio objects ---------------------------------
static AudioSynthWaveform    wave[MAX_VOICES];
static AudioSynthWavetable   wt[MAX_VOICES];
static AudioEffectEnvelope   env_wave[MAX_VOICES];
static AudioMixer4           vmix[MAX_VOICES];

static AudioMixer4 polyA;
static AudioMixer4 polyB;
static AudioMixer4 polySum;

static AudioEffectWaveshaper  fx_dist;
static AudioMixer4            bypass_dist;
static AudioEffectBitcrusher  fx_bitc;
static AudioMixer4            bypass_bitc;
// "Chorus" is a second AudioEffectFlange with chorus-tuned params (longer
// offset, slower LFO, smaller depth).  The stock AudioEffectChorus is a
// fixed-delay comb filter (no LFO movement) and sounds dry / quiet.
static AudioEffectFlange      fx_chor;
static AudioMixer4            bypass_chor;
static AudioEffectFlange      fx_flan;
static AudioMixer4            bypass_flan;
static AudioEffectDelay       fx_delay;
static AudioMixer4            bypass_delay;
static AudioEffectFreeverb    fx_rev;
static AudioMixer4            bypass_rev;

static AudioFilterBiquad        lpf;     // numerically stable across cutoff
                                         // sweeps; the Chamberlin SVF gets
                                         // stuck when its int32 state
                                         // saturates.
// master is a mixer (not an amplifier) so the metronome can be summed in on
// port 1 without being captured by the looper record tap on masterMix.
// Master VOLUME is the gain on master.port 0 (the synth + loop bus).
// Port 1 carries the metronome.  Ports 2 / 3 unused.
AudioMixer4               masterMix;     // synth FX out + loop playback (recordable)
AudioMixer4               master;        // masterMix.port0 + metronome.port1
static AudioOutputI2S     i2s_out;

// ---------------------- delay-line buffers for effects -----------------------
// AudioEffectFlange uses d_length/2 usable samples.  The chorus buffer
// (2816) gives ~32 ms of working window for the ~14 ms offset + ~4 ms LFO
// depth.  Flanger uses a smaller window for the classic short-delay sound.
static constexpr int CHORUS_DELAY_LENGTH = 2816;
static constexpr int FLANGE_DELAY_LENGTH = 512;
static short chorus_delayline[CHORUS_DELAY_LENGTH];
static short flange_delayline[FLANGE_DELAY_LENGTH];

// Distortion (waveshaper) shape table: tanh soft clip.
static constexpr int WAVESHAPE_LEN = 257;
static float waveshape_table[WAVESHAPE_LEN];

// ----------------------- per-voice connections (3x8) -------------------------
#define VC(N) \
    AudioConnection pcW##N (wave[N], 0, env_wave[N], 0); \
    AudioConnection pcWE##N(env_wave[N], 0, vmix[N], 0); \
    AudioConnection pcT##N (wt[N], 0, vmix[N], 1);
VC(0) VC(1) VC(2) VC(3) VC(4) VC(5) VC(6) VC(7)
#undef VC

// Voices -> polyphony mixers
AudioConnection pcPA0(vmix[0], 0, polyA, 0);
AudioConnection pcPA1(vmix[1], 0, polyA, 1);
AudioConnection pcPA2(vmix[2], 0, polyA, 2);
AudioConnection pcPA3(vmix[3], 0, polyA, 3);
AudioConnection pcPB4(vmix[4], 0, polyB, 0);
AudioConnection pcPB5(vmix[5], 0, polyB, 1);
AudioConnection pcPB6(vmix[6], 0, polyB, 2);
AudioConnection pcPB7(vmix[7], 0, polyB, 3);
AudioConnection pcPS_a(polyA, 0, polySum, 0);
AudioConnection pcPS_b(polyB, 0, polySum, 1);

// Effects chain (each block: prev -> fx + prev -> bypass.1; fx -> bypass.0)
AudioConnection pc_d_in (polySum,      0, fx_dist,      0);
AudioConnection pc_d_dry(polySum,      0, bypass_dist,  1);
AudioConnection pc_d_wet(fx_dist,      0, bypass_dist,  0);

AudioConnection pc_b_in (bypass_dist,  0, fx_bitc,      0);
AudioConnection pc_b_dry(bypass_dist,  0, bypass_bitc,  1);
AudioConnection pc_b_wet(fx_bitc,      0, bypass_bitc,  0);

AudioConnection pc_c_in (bypass_bitc,  0, fx_chor,      0);
AudioConnection pc_c_dry(bypass_bitc,  0, bypass_chor,  1);
AudioConnection pc_c_wet(fx_chor,      0, bypass_chor,  0);

AudioConnection pc_f_in (bypass_chor,  0, fx_flan,      0);
AudioConnection pc_f_dry(bypass_chor,  0, bypass_flan,  1);
AudioConnection pc_f_wet(fx_flan,      0, bypass_flan,  0);

AudioConnection pc_l_in (bypass_flan,  0, fx_delay,     0);
AudioConnection pc_l_dry(bypass_flan,  0, bypass_delay, 1);
AudioConnection pc_l_wet(fx_delay,     0, bypass_delay, 0);

AudioConnection pc_r_in (bypass_delay, 0, fx_rev,       0);
AudioConnection pc_r_dry(bypass_delay, 0, bypass_rev,   1);
AudioConnection pc_r_wet(fx_rev,       0, bypass_rev,   0);

// Master chain
//   LPF -> masterMix(0) -> master(0) -> i2s.L/R
//   Looper feeds masterMix(1) and taps masterMix output for recording (see
//   Looper.cpp).  Metronome feeds master(1) so it isn't recorded.
AudioConnection pc_lpf  (bypass_rev, 0, lpf,       0);
AudioConnection pc_mm0  (lpf,        0, masterMix, 0);
AudioConnection pc_mas0 (masterMix,  0, master,    0);
AudioConnection pc_outL (master,     0, i2s_out,   0);
AudioConnection pc_outR (master,     0, i2s_out,   1);

// ------------------------------ state ----------------------------------------
struct VoiceState {
    bool      active;
    uint8_t   midi_note;
    uint32_t  start_ms;
    float     base_freq;     // before bend/mod; tracked for waveform AND
                             // wavetable paths so vibrato + pitch-bend work
                             // on both.
};
static VoiceState voice_state[MAX_VOICES];
static uint8_t    active_voices    = MAX_VOICES;
static Instrument current_inst     = {};
static float      pitch_bend_semi  = 0.0f;
static float      mod_depth        = 0.0f;
static float      master_vol       = DEFAULT_MASTER_VOL;
static float      filter_hz        = 20000.0f;  // wide open by default
                                                  // (FX_FILTER off at boot)
static float      concert_pitch_hz = 440.0f;
static bool       amps_on          = false;
static bool       boot_ready       = false;
static uint32_t   boot_block_count = 0;
static bool       fx_on[FX_COUNT]  = { false };   // all FX disabled at boot

// Per-voice peak amplitude.  vmix ports 0 (wave) and 1 (wt) both at gain 0.9.
// With polyA/B gain 0.30 and polySum gain 0.7, all 8 voices at peak hit
// 8 * 0.85 * 0.30 * 0.7 = 1.43 before AUDIO_FULL_SCALE.  Times 0.70 lands
// at 1.0 -- right at the int16 wrap limit but never exceeding it.  Common
// 1..4 voice play sits well under 0.5.
static constexpr float PER_VOICE_AMP = 0.85f;

// Per-effect wet/dry levels (used when the effect is enabled).
//   Distortion / Bitcrush: wet only, the processed signal replaces dry.
//   Chorus / Flanger: AudioEffectFlange averages (dry+wet)/2 internally,
//                     so wet=1.30 compensates and lands at perceptual unity.
//   Delay / Reverb:   wet-only classes; explicit dry blend here.
//   Filter: in-chain, no bypass mixer (see setEffectEnabled).
//                              DIST   BITC   CHOR   FLAN   DELAY  REVERB  FILTER
static const float fx_wet[FX_COUNT]    = { 1.0f, 1.0f, 1.30f, 1.30f, 0.40f, 0.30f, 0.0f };
static const float fx_dry_on[FX_COUNT] = { 0.0f, 0.0f, 0.00f, 0.00f, 0.80f, 0.80f, 0.0f };

// ---------------------------- helpers ----------------------------------------
static float midi_to_freq(uint8_t note, float a4 = 440.0f) {
    return a4 * powf(2.0f, (int(note) - 69) / 12.0f);
}

static short shapeToWaveform(WaveShape s) {
    // BANDLIMIT_* variants are anti-aliased.  Drop back to WAVEFORM_SAWTOOTH
    // / _SQUARE / _PULSE for older Audio library versions.
    switch (s) {
        case SHAPE_SINE:     return WAVEFORM_SINE;
        case SHAPE_SAWTOOTH: return WAVEFORM_BANDLIMIT_SAWTOOTH;
        case SHAPE_SQUARE:   return WAVEFORM_BANDLIMIT_SQUARE;
        case SHAPE_TRIANGLE: return WAVEFORM_TRIANGLE;
        case SHAPE_PULSE:    return WAVEFORM_BANDLIMIT_PULSE;
        case SHAPE_NOISE:    return WAVEFORM_SAMPLE_HOLD;
        default:             return WAVEFORM_SINE;
    }
}

static AudioMixer4* bypassMixer(EffectId id) {
    switch (id) {
        case FX_DISTORTION: return &bypass_dist;
        case FX_BITCRUSH:   return &bypass_bitc;
        case FX_CHORUS:     return &bypass_chor;
        case FX_FLANGER:    return &bypass_flan;
        case FX_DELAY:      return &bypass_delay;
        case FX_REVERB:     return &bypass_rev;
        default:            return nullptr;
    }
}

// =============================== begin ========================================
void AudioEngine::begin() {
    // Force amp shutdown BEFORE configuring I2S.  Stays LOW until tick()
    // promotes boot_ready after a few known-good silent blocks.
    pinMode(PIN_AMP_LEFT_SD,  OUTPUT);
    pinMode(PIN_AMP_RIGHT_SD, OUTPUT);
    digitalWrite(PIN_AMP_LEFT_SD,  LOW);
    digitalWrite(PIN_AMP_RIGHT_SD, LOW);

    // 200 audio blocks (~51 KB OCRAM).  Synth graph uses ~80 in-flight,
    // AudioEffectDelay's 220 ms tap eats ~76 more, the looper record_queue
    // rarely holds more than ~5 (drained every loop() iteration into the
    // RAM loop buffer -- no SD in the audio path).  Total OCRAM with the
    // 440 KB loop_buf is ~491 KB, under the 512 KB ceiling.
    AudioMemory(200);

    // Build the waveshaper soft-clip table once
    for (int i = 0; i < WAVESHAPE_LEN; i++) {
        float x = -1.0f + 2.0f * i / (WAVESHAPE_LEN - 1);
        waveshape_table[i] = tanhf(x * 3.0f);
    }

    // Voice init
    for (int i = 0; i < MAX_VOICES; i++) {
        wave[i].begin(WAVEFORM_SINE);
        wave[i].amplitude(0.0f);
        wave[i].frequency(440.0f);
        env_wave[i].attack(DEFAULT_ADSR.attack_ms);
        env_wave[i].decay(DEFAULT_ADSR.decay_ms);
        env_wave[i].sustain(DEFAULT_ADSR.sustain_pct / 100.0f);
        env_wave[i].release(DEFAULT_ADSR.release_ms);
        vmix[i].gain(0, 0.9f);
        vmix[i].gain(1, 0.9f);
        voice_state[i].active = false;
    }

    // Poly mixer gains -- see PER_VOICE_AMP comment for the level analysis.
    for (int i = 0; i < 4; i++) {
        polyA.gain(i, 0.30f);
        polyB.gain(i, 0.30f);
    }
    polySum.gain(0, 0.7f);
    polySum.gain(1, 0.7f);

    fx_dist.shape(waveshape_table, WAVESHAPE_LEN);

    // Bitcrush: 6-bit + ~7.35 kHz pseudo sample rate.  4-bit would quantise
    // signals below -18 dBFS to silence (single-voice play sits near
    // -19 dBFS); 6 bits keeps quiet notes loudly audible while still
    // sounding obviously stepped.  Downsample-by-6 adds heavy aliasing on
    // bright waveforms for the lo-fi character.
    fx_bitc.bits(6);
    fx_bitc.sampleRate(7350.0f);

    // Chorus = AudioEffectFlange tuned for chorus: ~14 ms base offset
    // (620 samples), +/-4 ms depth (180), 0.7 Hz LFO.  Smoother than the
    // stock AudioEffectChorus comb filter.
    fx_chor.begin(chorus_delayline, CHORUS_DELAY_LENGTH,
                  620 /*offset samples*/, 180 /*depth*/, 0.7f /*Hz*/);

    // Flanger: short base offset (~2 ms = 88 samples), +/-1.5 ms (66) at
    // 0.3 Hz.  Different sweep character from the chorus above.
    fx_flan.begin(flange_delayline, FLANGE_DELAY_LENGTH,
                  88 /*offset*/, 66 /*depth*/, 0.3f /*Hz*/);

    fx_delay.delay(0, 220.0f);   // single tap, 220 ms
    fx_rev.roomsize(0.7f);
    fx_rev.damping(0.5f);

    // All bypass mixers start "off" (pure dry pass-through).
    for (int i = 0; i < FX_COUNT; i++) {
        setEffectEnabled((EffectId)i, false);
    }

    // 12 dB/oct Butterworth lowpass.  Always in-chain; "disabled" means
    // pushed to 20 kHz (transparent).
    lpf.setLowpass(0, filter_hz, 0.7071f);

    // masterMix = unity pass-through on both ports (synth + loop).
    masterMix.gain(0, 1.0f);
    masterMix.gain(1, 1.0f);
    masterMix.gain(2, 0.0f);
    masterMix.gain(3, 0.0f);

    // master.port 0 = synth + loop bus (gain = master volume), port 1 =
    // metronome.  Port 0 starts at zero -- setMasterVolume() refuses to
    // touch it until boot_ready becomes true.  Port 1's gain is academic
    // here (envelope is closed at boot); Tempo::begin() reapplies the
    // user's saved metronome volume once Persistence is up.
    master.gain(0, 0.0f);
    master.gain(1, 0.30f);
    master.gain(2, 0.0f);
    master.gain(3, 0.0f);
    boot_ready       = false;
    boot_block_count = 0;

    // Default instrument: Sine
    Instrument def = {};
    strncpy(def.name, "Sine", sizeof(def.name) - 1);
    def.type = INST_WAVEFORM;
    def.shape = SHAPE_SINE;
    def.envelope = DEFAULT_ADSR;
    setInstrument(def);
}

// ============================ instrument ======================================
void AudioEngine::setInstrument(const Instrument& inst) {
    allNotesOff();
    current_inst = inst;
    if (inst.type == INST_WAVETABLE && inst.wt_data) {
        for (int i = 0; i < MAX_VOICES; i++) {
            wt[i].setInstrument(*inst.wt_data);
        }
    }
    if (inst.type == INST_WAVEFORM) {
        short shape = shapeToWaveform(inst.shape);
        for (int i = 0; i < MAX_VOICES; i++) {
            wave[i].begin(shape);
            if (inst.shape == SHAPE_PULSE) {
                wave[i].pulseWidth(0.4f);
            }
        }
    }
    applyEnvelopeToActive(inst.envelope);
}

const Instrument& AudioEngine::currentInstrument() {
    return current_inst;
}

void AudioEngine::applyEnvelopeToActive(const ADSR& env) {
    current_inst.envelope = env;
    float sus = env.sustain_pct / 100.0f;
    for (int i = 0; i < MAX_VOICES; i++) {
        env_wave[i].attack(env.attack_ms);
        env_wave[i].decay(env.decay_ms);
        env_wave[i].sustain(sus);
        env_wave[i].release(env.release_ms);
    }
}

// =========================== note on / off ===================================
void AudioEngine::noteOn(uint8_t midi_note, uint8_t velocity) {
    if (active_voices == 0) return;

    int slot = -1;
    uint32_t oldest_ms = UINT32_MAX;
    int oldest_slot = 0;
    for (int i = 0; i < active_voices; i++) {
        if (!voice_state[i].active) { slot = i; break; }
        if (voice_state[i].start_ms < oldest_ms) {
            oldest_ms   = voice_state[i].start_ms;
            oldest_slot = i;
        }
    }
    if (slot < 0) {
        // Steal oldest voice
        slot = oldest_slot;
        env_wave[slot].noteOff();
        wt[slot].stop();
    }

    voice_state[slot].active    = true;
    voice_state[slot].midi_note = midi_note;
    voice_state[slot].start_ms  = millis();

    const float vel01 = velocity / 127.0f;

    switch (current_inst.type) {
    case INST_WAVEFORM: {
        float freq = midi_to_freq(midi_note, concert_pitch_hz);
        voice_state[slot].base_freq = freq;
        wave[slot].frequency(freq);
        wave[slot].amplitude(PER_VOICE_AMP * vel01);
        env_wave[slot].noteOn();
        break;
    }
    case INST_WAVETABLE: {
        // Track base_freq so tick() can apply bend + modulation via
        // setFrequency() on the playing voice.
        voice_state[slot].base_freq = midi_to_freq(midi_note, concert_pitch_hz);
        wt[slot].amplitude(PER_VOICE_AMP * vel01);
        wt[slot].playNote(midi_note, velocity);
        break;
    }
    default:
        voice_state[slot].active = false;
        break;
    }
}

void AudioEngine::noteOff(uint8_t midi_note) {
    for (int i = 0; i < MAX_VOICES; i++) {
        if (voice_state[i].active && voice_state[i].midi_note == midi_note) {
            switch (current_inst.type) {
                case INST_WAVEFORM:    env_wave[i].noteOff();   break;
                case INST_WAVETABLE:   wt[i].stop();            break;
                default: break;
            }
            voice_state[i].active = false;
        }
    }
}

void AudioEngine::allNotesOff() {
    for (int i = 0; i < MAX_VOICES; i++) {
        env_wave[i].noteOff();
        wt[i].stop();
        voice_state[i].active = false;
    }
}

// ============================ live params ====================================
void AudioEngine::setPitchBend(float semitones) {
    if (semitones >  PITCH_BEND_RANGE_SEMI) semitones =  PITCH_BEND_RANGE_SEMI;
    if (semitones < -PITCH_BEND_RANGE_SEMI) semitones = -PITCH_BEND_RANGE_SEMI;
    pitch_bend_semi = semitones;
}

void AudioEngine::setModulation(float depth01) {
    if (depth01 < 0.0f) depth01 = 0.0f;
    if (depth01 > 1.0f) depth01 = 1.0f;
    mod_depth = depth01;
}

float AudioEngine::masterVolume()  { return master_vol; }
float AudioEngine::pitchBendSemi() { return pitch_bend_semi; }
float AudioEngine::modDepth()      { return mod_depth; }

void AudioEngine::setMasterVolume(float v01) {
    if (v01 < 0.0f) v01 = 0.0f;
    if (v01 > 1.0f) v01 = 1.0f;
    master_vol = v01;
    // SAFETY: leave master.gain() at 0 until the I2S pipeline has flushed
    // silent blocks (boot_ready).  tick() promotes the stored master_vol
    // exactly once at the boot transition, so any caller that sets the
    // volume earlier still gets the right value.
    if (boot_ready) {
        master.gain(0, master_vol * AUDIO_FULL_SCALE);
    }
}

void AudioEngine::setVoiceCount(uint8_t n) {
    if (n < 1) n = 1;
    if (n > MAX_VOICES) n = MAX_VOICES;
    // Cap future noteOn allocations to slots 0..n-1, but DON'T stop
    // currently-playing voices -- changing voice count mid-chord shouldn't
    // duck the held notes.  Voices >= n release naturally.
    active_voices = n;
}

void AudioEngine::setFilterCutoff(float hz) {
    if (hz < 20.0f)     hz = 20.0f;
    if (hz > 20000.0f)  hz = 20000.0f;
    // Skip tiny updates: recomputing biquad coefficients on ADC dither
    // isn't free and doesn't change the audible cutoff.
    if (fabsf(hz - filter_hz) < 1.0f) return;
    filter_hz = hz;
    lpf.setLowpass(0, filter_hz, 0.7071f);
}

void AudioEngine::setConcertPitchHz(float hz) {
    if (hz < 432.0f) hz = 432.0f;
    if (hz > 448.0f) hz = 448.0f;
    concert_pitch_hz = hz;
}

float AudioEngine::concertPitchHz() {
    return concert_pitch_hz;
}

// ============================ effects =======================================
void AudioEngine::setEffectEnabled(EffectId id, bool on) {
    if (id >= FX_COUNT) return;
    fx_on[id] = on;

    // FX_FILTER is in-chain (no bypass mixer).  "Disabled" means push the
    // cutoff to 20 kHz so the LPF is effectively transparent.  Enable
    // leaves the cutoff alone; Menu drives it from the FX pot.
    if (id == FX_FILTER) {
        if (!on) setFilterCutoff(20000.0f);
        return;
    }

    AudioMixer4* bp = bypassMixer(id);
    if (!bp) return;
    if (on) {
        bp->gain(0, fx_wet[id]);
        bp->gain(1, fx_dry_on[id]);
    } else {
        bp->gain(0, 0.0f);
        bp->gain(1, 1.0f);
    }
}

bool AudioEngine::isEffectEnabled(EffectId id) {
    return id < FX_COUNT && fx_on[id];
}

// ============================ amps ==========================================
void AudioEngine::setAmpsEnabled(bool on) {
    // SAFETY: never enable amps before silent I2S blocks have flushed --
    // uninitialised DMA buffers can drive peak current near the TP4056
    // 2 A trip point at 9 dB gain into 4 ohm.
    if (on && !boot_ready) return;

    if (on == amps_on) return;
    amps_on = on;
    digitalWrite(PIN_AMP_LEFT_SD,  on ? HIGH : LOW);
    digitalWrite(PIN_AMP_RIGHT_SD, on ? HIGH : LOW);
}

bool AudioEngine::ampsEnabled() {
    return amps_on;
}

// ============================ tick ==========================================
void AudioEngine::tick() {
    // ---- boot-settle gate ----
    // tick() runs ~every 5 ms; one audio update = 128 samples / 44.1 kHz =
    // 2.9 ms.  AUDIO_BOOT_SETTLE_BLOCKS ticks gives enough time for the
    // I2S DMA to flush silent blocks before amps can come up.
    if (!boot_ready) {
        boot_block_count++;
        if (boot_block_count >= AUDIO_BOOT_SETTLE_BLOCKS) {
            boot_ready = true;
            // Now that the pipeline is known-good, promote master.port 0 to
            // the real volume that setMasterVolume() has been holding off.
            master.gain(0, master_vol * AUDIO_FULL_SCALE);
        }
        return;
    }

    // ---- vibrato + pitch bend ----
    // Same base_freq stored at noteOn drives both waveform (wave.frequency)
    // and wavetable (wt.setFrequency) paths.
    if (current_inst.type != INST_WAVEFORM &&
        current_inst.type != INST_WAVETABLE) return;
    const float t_s = millis() * 0.001f;
    const float lfo = sinf(2.0f * (float)PI * MOD_VIBRATO_HZ * t_s);
    const float mod_semi   = mod_depth * MOD_VIBRATO_DEPTH_SEMI * lfo;
    const float total_bend = pitch_bend_semi + mod_semi;
    const float bend_ratio = powf(2.0f, total_bend / 12.0f);
    for (int i = 0; i < MAX_VOICES; i++) {
        if (!voice_state[i].active) continue;
        const float f = voice_state[i].base_freq * bend_ratio;
        if (current_inst.type == INST_WAVEFORM) {
            wave[i].frequency(f);
        } else {
            wt[i].setFrequency(f);
        }
    }
}

bool AudioEngine::isReady() {
    return boot_ready;
}

// ====================== diagnostics =========================================
uint8_t AudioEngine::activeVoiceCount() {
    uint8_t n = 0;
    for (int i = 0; i < MAX_VOICES; i++) if (voice_state[i].active) n++;
    return n;
}

float AudioEngine::cpuUsage() {
    return AudioProcessorUsageMax();
}
