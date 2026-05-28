// =============================================================================
// Config.h - pin map, global constants, shared types.
// =============================================================================
#pragma once

#include <Arduino.h>

// ------------------------ Pin assignments (Teensy 4.0) -----------------------
// MAX98357A SD_MODE.  IO 0 drives LEFT directly; IO 1 drives RIGHT through
// a 210 k series resistor for channel selection.
constexpr uint8_t PIN_AMP_LEFT_SD     = 0;
constexpr uint8_t PIN_AMP_RIGHT_SD    = 1;

// Octave buttons (active LOW, INPUT_PULLUP, polled in Controls::tick)
constexpr uint8_t PIN_BTN_OCT_UP      = 2;
constexpr uint8_t PIN_BTN_OCT_DOWN    = 3;

// Joystick push button (active LOW, INPUT_PULLUP)
constexpr uint8_t PIN_JOYSTICK_SW     = 4;

// 74HC165 keyboard scanner (bit-banged)
constexpr uint8_t PIN_SR_DATA         = 5;   // QH of last chip in chain (input)
constexpr uint8_t PIN_SR_CLK          = 8;   // shared CLK
constexpr uint8_t PIN_SR_LATCH        = 9;   // shared SH/LD (LOW = parallel load)

// Audio jack detection (HIGH = plug inserted, with RC LPF)
constexpr uint8_t PIN_JACK_HP_DET     = 6;
constexpr uint8_t PIN_JACK_GUITAR_DET = 23;

// I2S1 pins are hard-wired by AudioOutputI2S (BCLK=21, LRCLK=20, DIN=7)

// SD card SPI (hardware SPI bus is reserved for SD)
constexpr uint8_t PIN_SD_CS           = 10;

// Analog inputs (12-bit ADC, 0..3.3V)
constexpr uint8_t PIN_BAT_SENSE       = A0;  // IO14
constexpr uint8_t PIN_JOYSTICK_X      = A1;  // IO15
constexpr uint8_t PIN_JOYSTICK_Y      = A2;  // IO16
constexpr uint8_t PIN_VOL_POT         = A3;  // IO17
constexpr uint8_t PIN_FX_POT          = A8;  // IO22

// ----------------------------- Keyboard --------------------------------------
constexpr uint8_t KEYBOARD_NUM_KEYS   = 25;
constexpr uint8_t KEY_BASE_MIDI_NOTE  = 48;   // C3 in MIDI nomenclature; 25 keys span C3..C5 at octave_shift == 0
constexpr uint8_t SR_NUM_CHIPS        = 4;
constexpr uint8_t SR_TOTAL_BITS       = SR_NUM_CHIPS * 8;
constexpr uint8_t KEY_DEBOUNCE_PASSES = 2;    // consecutive scans needed to flip state

// --------------------------- Audio engine ------------------------------------
constexpr uint8_t MAX_VOICES          = 8;
constexpr float   AUDIO_FULL_SCALE    = 0.70f;  // firmware-side 70% cap
constexpr float   DEFAULT_MASTER_VOL  = 0.75f;
constexpr float   PITCH_BEND_RANGE_SEMI = 2.0f; // joystick X = +/- 2 semitones
constexpr float   MOD_VIBRATO_HZ      = 5.0f;
constexpr float   MOD_VIBRATO_DEPTH_SEMI = 0.30f;
constexpr uint8_t AUDIO_BOOT_SETTLE_BLOCKS = 5;  // ~15 ms of silent I2S before amps may enable

// ---------------------------- Battery ----------------------------------------
constexpr float DIVIDER_RATIO    = 0.5f;
constexpr float ADC_REF          = 3.30f;
constexpr int   ADC_BITS         = 4095;
constexpr float BAT_VOLT_LOW     = 3.20f;
constexpr float BAT_VOLT_FULL    = 4.20f;

// ----------------------------- Menu ------------------------------------------
constexpr uint16_t MENU_HOLD_EXIT_MS = 500;   // joystick-left hold to exit menu
constexpr uint16_t HUD_REFRESH_MS    = 100;
constexpr uint16_t SAVE_DEBOUNCE_MS  = 2000;  // autosave after this idle period

// --------------------------- Shared types ------------------------------------
enum InstrumentType : uint8_t {
    INST_WAVEFORM,    // AudioSynthWaveform with a fixed shape
    INST_WAVETABLE,   // AudioSynthWavetable from PROGMEM
    INST_NONE
};

enum WaveShape : uint8_t {
    SHAPE_SINE      = 0,
    SHAPE_SAWTOOTH  = 1,
    SHAPE_SQUARE    = 2,
    SHAPE_TRIANGLE  = 3,
    SHAPE_PULSE     = 4,
    SHAPE_NOISE     = 5
};

enum Scale : uint8_t {
    SCALE_CHROMATIC = 0,
    SCALE_MAJOR,
    SCALE_MINOR,
    SCALE_PENTATONIC,
    SCALE_BLUES,
    SCALE_DORIAN,
    SCALE_COUNT
};

enum EffectId : uint8_t {
    FX_DISTORTION = 0,
    FX_BITCRUSH,
    FX_CHORUS,
    FX_FLANGER,
    FX_DELAY,
    FX_REVERB,
    FX_FILTER,        // FX-pot-driven LPF (cutoff active only while enabled)
    FX_COUNT
};

struct ADSR {
    uint16_t attack_ms;
    uint16_t decay_ms;
    uint8_t  sustain_pct;   // 0..100
    uint16_t release_ms;
};

constexpr ADSR DEFAULT_ADSR = { 5, 200, 80, 200 };

// =============================================================================
// Hardware-orientation overrides (set per assembled unit)
// =============================================================================
// Pots and joystick are mounted rotated on this PCB.  These flags invert the
// readings at the source so the rest of the firmware can assume natural
// polarity (right = +1, up = +1, knob right = 1).
//   1 = invert, 0 = schematic polarity.
#define HW_INVERT_VOL_POT      1   // knob turned left -> 0 %
#define HW_INVERT_FX_POT       1
#define HW_INVERT_JOYSTICK_X   1   // stick right -> dx > 0
#define HW_INVERT_JOYSTICK_Y   1   // stick forward -> dy < 0 (UP gesture)

// Set to 1 to bypass jack-detect entirely (HW HUD will always show "jack out").
// Required before the 10k TIP-to-GNDA pull-down rework on each jack; with the
// rework fitted the detection works as designed, so this stays 0.
#define HW_DISABLE_JACK_DETECT 0
