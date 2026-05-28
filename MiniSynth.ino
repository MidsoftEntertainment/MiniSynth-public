// =============================================================================
// MiniSynth.ino - main sketch.
//
// Arduino IDE / Teensyduino settings:
//   Board: Teensy 4.0   USB Type: Serial   CPU: 600 MHz   Optimize: Faster
// Libraries: Audio / SD / SPI / Wire / EEPROM (bundled with Teensyduino),
//   plus Adafruit_SSD1306 / Adafruit_GFX / Adafruit_BusIO (in libraries/).
//
// SD card holds ONLY exported loops at root: /LOOP_NNN.WAV (44.1 kHz mono
// 16-bit).  The in-session loop lives in a 440 KB DMAMEM buffer; SD is only
// touched at boot (write probe) and on user-initiated Save.
//
// loop() is non-blocking; all subsystems tick cooperatively.  Audio playback
// is DMA-driven and runs independently of loop().
// =============================================================================

#include "Config.h"
#include "AudioEngine.h"
#include "Keyboard.h"
#include "Controls.h"
#include "Display.h"
#include "Menu.h"
#include "Persistence.h"
#include "Tempo.h"
#include "Looper.h"

#include <Arduino.h>

// ----- loop pacing -----
static uint32_t next_kbd_scan_ms      = 0;
static uint32_t next_controls_tick_ms = 0;
static uint32_t next_audio_tick_ms    = 0;

// =============================================================================
// Keyboard event handler -- applies octave shift + scale snap and forwards
// note on/off to AudioEngine.  Set as the keyboard callback in setup().
//
// We remember the MIDI note we actually played for each key so a release
// always targets the same voice, even if the user changed octave shift or
// scale while the key was held.
// =============================================================================
static uint8_t key_played_note[KEYBOARD_NUM_KEYS] = {0};
static bool    key_is_playing [KEYBOARD_NUM_KEYS] = {false};

static void onKeyEvent(uint8_t base_midi_note, bool pressed) {
    int idx = (int)base_midi_note - (int)KEY_BASE_MIDI_NOTE;
    if (idx < 0 || idx >= KEYBOARD_NUM_KEYS) return;

    if (pressed) {
        int shifted = (int)base_midi_note + (int)Controls::octaveShift() * 12;
        if (shifted < 0)   shifted = 0;
        if (shifted > 127) shifted = 127;
        uint8_t note = Menu::applyScale((uint8_t)shifted);
        key_played_note[idx] = note;
        key_is_playing [idx] = true;
        AudioEngine::noteOn(note, 100);
    } else if (key_is_playing[idx]) {
        AudioEngine::noteOff(key_played_note[idx]);
        key_is_playing[idx] = false;
    }
}

// =============================================================================
void setup() {
    Serial.begin(115200);

    // Display first so we can show a splash through the rest of the boot.
    Display::begin();

    // Brand-only frame (null status + 0 progress) before the boot stages
    // start flashing past.
    Display::splash(0, nullptr);
    delay(1500);

    // AudioEngine forces SD_MODE LOW before I2S starts producing samples.
    // The 20 ms delay lets the I2S DMA flush with silence; setAmpsEnabled()
    // is gated separately by AudioEngine::isReady().
    Display::splash(15, "Audio engine");
    AudioEngine::begin();
    delay(20);
    Display::splash(35, "Controls");
    Controls::begin();

    Display::splash(50, "Keyboard");
    Keyboard::begin();
    Keyboard::setCallback(onKeyEvent);

    Display::splash(75, "Loading state");
    Persistence::begin();

    Display::splash(85, "Tempo");
    Tempo::begin();

    Display::splash(92, "Looper / SD");
    Looper::begin();

    Menu::begin();

    Display::splash(100, "Ready");
    delay(150);
}

// =============================================================================
void loop() {
    const uint32_t now = millis();

    if ((int32_t)(now - next_controls_tick_ms) >= 0) {
        next_controls_tick_ms = now + 5;
        Controls::tick();
    }

    if ((int32_t)(now - next_kbd_scan_ms) >= 0) {
        // 2 ms scan period: dense enough for 2-pass debounce to settle and
        // for the stuck-key watchdog to gather ~500 ms of evidence.
        next_kbd_scan_ms = now + 2;
        Keyboard::scan();
    }

    // Menu owns UI mode + rendering, and drives the SD_MODE pins for the
    // jack-detect mute every tick.
    Menu::tick();

    if ((int32_t)(now - next_audio_tick_ms) >= 0) {
        next_audio_tick_ms = now + 5;
        AudioEngine::tick();
    }

    Tempo::tick();
    Looper::tick();

    // Debounced EEPROM commit (no-op until 2 s after the last mutation).
    Persistence::saveIfDirty();
}
