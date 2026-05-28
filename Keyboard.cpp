// =============================================================================
// Keyboard.cpp - bit-banged 4x SN74HC165 scanner + debounce.
//
// Chain (per schematic):
//   IC4 (first, SER=GND) -> IC5 -> IC6 -> IC7 (last, QH -> MCU)
//
// After SH/LD, IC7's parallel inputs come out FIRST (H, G, F, E, D, C, B, A)
// per CLK rising edge, then IC6, IC5, IC4.  IC7's pins B..H are GND-tied
// (7 unused inputs), so the first 7 bits are always 0 and get filtered out
// via bit_to_midi[].
// =============================================================================

#include "Keyboard.h"
#include <Arduino.h>

namespace Keyboard {

// bit_to_midi[i] = MIDI note for the i-th bit read from the chain, or -1 if
// that position is tied to GND (ignored).
static const int8_t bit_to_midi[SR_TOTAL_BITS] = {
    // IC7 H,G,F,E,D,C,B,A    (7 GND inputs + C5 on A)
    -1, -1, -1, -1, -1, -1, -1, 72,
    // IC6 H..A : B4, A#4, A4, G#4, G4, F#4, F4, E4
    71, 70, 69, 68, 67, 66, 65, 64,
    // IC5 H..A : D#4, D4, C#4, C4, B3, A#3, A3, G#3
    63, 62, 61, 60, 59, 58, 57, 56,
    // IC4 H..A : G3, F#3, F3, E3, D#3, D3, C#3, C3
    55, 54, 53, 52, 51, 50, 49, 48
};

struct KeyDebounce {
    bool     stable_pressed;
    bool     raw_pressed;
    uint8_t  agree_count;
    // Stuck-key watchdog.  If contact bounce alternates pressed/released
    // faster than the 2-pass debounce can settle, agree_count never
    // reaches threshold and stable_pressed never updates -- a "key held
    // forever after release" lock.  noise_count rises every scan that
    // raw != stable and forces an override at STUCK_NOISE_LIMIT.  Cleanly
    // held notes never disagree, so this stays at 0.
    uint16_t noise_count;
};

// ~500 ms at the 2 ms scan rate.  Long enough that genuine multi-pass
// debounce always wins on a real edge, short enough that a stuck contact
// unsticks within half a second.
static constexpr uint16_t STUCK_NOISE_LIMIT = 250;

static KeyDebounce      keys[KEYBOARD_NUM_KEYS];
static NoteEventCallback callback     = nullptr;
static bool             scan_enabled  = true;

// ~50 ns NOP burst: Teensy 4.0 toggles GPIO faster than the SN74HC165's
// 20 ns min CLK pulse width and 25..35 ns tpd at 3.3 V.
static inline void srTimingPad() {
    __asm__ __volatile__(
        "nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n"
        "nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n"
        "nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n"
        "nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n"
    );
}

static uint32_t readChain() {
    // Latch parallel inputs (SH/LD low while CLK is held low)
    digitalWriteFast(PIN_SR_LATCH, LOW);
    delayMicroseconds(2);
    digitalWriteFast(PIN_SR_LATCH, HIGH);
    srTimingPad();

    uint32_t result = 0;
    for (uint8_t i = 0; i < SR_TOTAL_BITS; i++) {
        if (digitalReadFast(PIN_SR_DATA)) {
            result |= (1UL << i);
        }
        digitalWriteFast(PIN_SR_CLK, HIGH);
        srTimingPad();
        digitalWriteFast(PIN_SR_CLK, LOW);
        srTimingPad();
    }
    return result;
}

void begin() {
    pinMode(PIN_SR_DATA,  INPUT);
    pinMode(PIN_SR_CLK,   OUTPUT);
    pinMode(PIN_SR_LATCH, OUTPUT);
    digitalWriteFast(PIN_SR_CLK,   LOW);
    digitalWriteFast(PIN_SR_LATCH, HIGH);
    for (int i = 0; i < KEYBOARD_NUM_KEYS; i++) {
        keys[i] = { false, false, 0, 0 };
    }
}

void setCallback(NoteEventCallback cb) {
    callback = cb;
}

void setScanEnabled(bool en) {
    if (!en && scan_enabled) {
        allNotesOff();
    }
    scan_enabled = en;
}

void scan() {
    if (!scan_enabled) return;
    uint32_t raw = readChain();

    for (uint8_t bit = 0; bit < SR_TOTAL_BITS; bit++) {
        int8_t midi = bit_to_midi[bit];
        if (midi < 0) continue;
        int idx = midi - KEY_BASE_MIDI_NOTE;
        if (idx < 0 || idx >= KEYBOARD_NUM_KEYS) continue;

        // Pull-ups + key-shorts-to-GND mean a 0 bit = pressed.
        bool pressed = !((raw >> bit) & 1u);

        KeyDebounce& k = keys[idx];
        if (pressed == k.raw_pressed) {
            if (k.agree_count < 255) k.agree_count++;
        } else {
            k.raw_pressed  = pressed;
            k.agree_count  = 1;
        }
        if (k.agree_count >= KEY_DEBOUNCE_PASSES &&
            k.stable_pressed != k.raw_pressed) {
            k.stable_pressed = k.raw_pressed;
            k.noise_count    = 0;          // clean settle resets watchdog
            if (callback) callback((uint8_t)midi, k.stable_pressed);
            continue;
        }

        // Watchdog: asymmetric integrator that catches contacts the normal
        // debouncer can't.  Disagree scan = +4, agree scan = -1 with a
        // floor of 0.  Pure 50/50 bouncing nets +1.5/scan and trips in
        // ~330 ms.  Occasional 10% noise on a held key nets -0.5/scan and
        // never trips.  On trip, force stable_pressed to the live read,
        // dispatch the matching callback, and reset counters.
        if (pressed != k.stable_pressed) {
            if (k.noise_count < 65531) k.noise_count += 4;
            if (k.noise_count >= STUCK_NOISE_LIMIT) {
                k.stable_pressed = pressed;
                k.raw_pressed    = pressed;
                k.agree_count    = 1;
                k.noise_count    = 0;
                if (callback) callback((uint8_t)midi, k.stable_pressed);
            }
        } else if (k.noise_count > 0) {
            k.noise_count--;               // slow decay
        }
    }
}

void allNotesOff() {
    for (int i = 0; i < KEYBOARD_NUM_KEYS; i++) {
        if (keys[i].stable_pressed && callback) {
            callback(KEY_BASE_MIDI_NOTE + i, false);
        }
        keys[i].stable_pressed = false;
        keys[i].raw_pressed    = false;
        keys[i].agree_count    = 0;
        keys[i].noise_count    = 0;
    }
}

} // namespace Keyboard
