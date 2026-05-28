// =============================================================================
// Display.h - SSD1306 128x64 OLED renderer: boot splash, play HUD, menu UI.
// Adafruit_SSD1306 + Adafruit_GFX over I2C.
// =============================================================================
#pragma once

#include <Arduino.h>
#include "Config.h"

namespace Display {

constexpr uint8_t MAX_VISIBLE_MENU_ITEMS = 6;

struct HudData {
    const char* instrument_name;
    int8_t      octave_shift;
    uint8_t     battery_pct;
    float       battery_volts;
    bool        jack_inserted;
    uint8_t     fx_bits;             // one bit per EffectId
    uint8_t     vol_pct;
    float       fx_cutoff_hz;
    uint8_t     active_voices;
    float       pitch_bend_semi;     // signed; +/- PITCH_BEND_RANGE_SEMI
    float       mod_depth;           // 0..1 (joystick |Y|)
    // Bottom-bar override: while the user is actively turning the FX pot
    // and the Filter effect is enabled, the bottom bar shows the LPF
    // cutoff position instead of master volume.  Reverts after the user
    // stops touching the pot.
    bool        show_fx_bar;
    uint8_t     fx_pct;              // 0..100, hysteretic pot percent

    // ---- looper / tempo indicators ----
    // When tempo_dot_visible is set the top bar renders a 4-position wiper
    // that snaps to the bar position (0..3, downbeat = 0).  Downbeat is
    // 5x5; off-beats are 3x3, so "the one" stands out.
    //   tempo_dot_solid true  : marker filled (RECORDING / OVERDUB)
    //   tempo_dot_solid false : outline that fills on tempo_dot_flash
    // countdown_digit in [0,3] replaces the whole HUD with a huge overlay
    // number (3 / 2 / 1 / "GO!").  0xFF = no overlay.
    bool        tempo_dot_visible;
    bool        tempo_dot_solid;
    bool        tempo_dot_flash;
    uint8_t     bar_position;        // 0..3 (0 = downbeat in 4/4)
    uint8_t     countdown_digit;     // 3 / 2 / 1 / 0 (=GO!), 0xFF = no overlay
};

struct MenuItemView {
    const char* label;
    const char* value;        // may be nullptr
    bool        is_toggle;
    bool        toggle_state;
    bool        is_back;      // styling hint for ".." / "Back"
};

bool begin();                                 // returns false if OLED not detected
void splash(uint8_t progress_pct, const char* status);
void showPlayHUD(const HudData& h, bool force = false);
void showMenu(const char* title,
              const MenuItemView* items,
              uint8_t count,
              uint8_t cursor,
              uint8_t scroll_offset);
void clearScreen();

} // namespace Display
