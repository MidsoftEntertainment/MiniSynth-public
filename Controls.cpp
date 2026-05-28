// =============================================================================
// Controls.cpp - octave buttons (polled), joystick (axes + ISR click),
// VOL + FX pots (smoothed), jack detect, battery.
// =============================================================================

#include "Controls.h"
#include <Arduino.h>
#include <math.h>

namespace Controls {

// ---------------------------- button ISRs ------------------------------------
// Only the joystick switch keeps an ISR -- short clicks are timing-critical
// and benefit from the immediate latch.  The octave buttons are polled so
// the combo-detector can defer single-button shifts without ISR races.
static volatile bool     btn_joy_pending      = false;
static volatile uint32_t btn_joy_isr_ms       = 0;

static void isrJoySw()   { btn_joy_isr_ms = millis(); btn_joy_pending = true; }

constexpr uint16_t BTN_DEBOUNCE_MS       = 30;
// Minimum interval between accepted joystick clicks.  A bouncy release can
// fire a second ISR ~30..50 ms after the press settled; at a 30 ms
// inter-click gate that bounce reads as a real second click and sends the
// user from PLAY through PAGE_ROOT into Instruments.  100 ms is above any
// realistic bounce while still feeling instant.
constexpr uint16_t JOY_CLICK_MIN_MS      = 100;

// --- octave-button combo (looper transport) ---
// COMBO_WINDOW_MS: after a single octave press, wait this long before
// applying its octave_shift.  If the other button also goes LOW within
// the window, treat it as a combo and cancel both shifts.  60 ms is
// below perception for a button -> shift and well above any realistic
// two-thumb simultaneous press (typically < 30 ms).
constexpr uint16_t COMBO_WINDOW_MS       = 60;
// COMBO_LONG_MS: hold after which the combo escalates from a short press
// (one-shot looper transport on release) to a long hold (opens the
// Save / Clear / Cancel prompt).  1 s is comfortable without being long
// enough that an enthusiastic short tap crosses it.
constexpr uint16_t COMBO_LONG_MS         = 1000;

// ----------------------------- state ----------------------------------------
static int8_t   octave_shift          = 0;
static uint32_t last_joy_click_ms     = 0;
static bool     joystick_clicked_flag = false;

enum OctState : uint8_t {
    OCT_IDLE = 0,
    OCT_UP_DEFERRED,    // Oct+ pressed, waiting for Oct- to join (combo)
    OCT_DOWN_DEFERRED,  // Oct- pressed, waiting for Oct+ to join
    OCT_COMBO,          // both pressed -- looper transport gesture active
    OCT_LOCKOUT         // combo released; ignore until both buttons fully up
};
static OctState  oct_state           = OCT_IDLE;
static uint32_t  oct_event_ms        = 0;    // start time of the current state
static bool      combo_long_fired    = false;
static bool      looper_short_event  = false;
static bool      looper_long_event   = false;
static bool      oct_up_was_low      = false;
static bool      oct_dn_was_low      = false;

// joystick
static int      joy_x_center  = 2048;
static int      joy_y_center  = 2048;
static float    joy_x         = 0.0f;
static float    joy_y         = 0.0f;
constexpr float JOY_DEADZONE   = 0.10f;
constexpr float JOY_SATURATION = 0.95f;   // |raw| >= this maps to +/- 1.0
constexpr float JOY_NAV_THRES  = 0.55f;

// gesture state
static int8_t       dir_x_last       = 0;
static int8_t       dir_y_last       = 0;
static JoystickEdge pending_edge     = JE_NONE;
static uint32_t     left_hold_start  = 0;
static bool         left_hold_fired  = false;
static bool         left_hold_event  = false;

// pots
static float   pot_vol_smooth  = 0.0f;
static float   pot_fx_smooth   = 0.0f;
static float   pot_vol_lastQry = 0.0f;
static float   pot_fx_lastQry  = 0.0f;
static uint8_t pot_vol_pct     = 0;
static uint8_t pot_fx_pct      = 0;

// battery (smoothed + hysteretic so the OLED doesn't dance between
// 4.16/4.17 V or 95/96 % on a single LSB of ADC noise)
static float    bat_smooth_v   = -1.0f;     // -1 = not yet primed
static uint16_t bat_centivolts = 0;         // x100 for the 10 mV bin
static uint8_t  bat_pct_disp   = 0;

// ----------------------------- begin ----------------------------------------
void begin() {
    pinMode(PIN_BTN_OCT_UP,      INPUT_PULLUP);
    pinMode(PIN_BTN_OCT_DOWN,    INPUT_PULLUP);
    pinMode(PIN_JOYSTICK_SW,     INPUT_PULLUP);
    pinMode(PIN_JACK_HP_DET,     INPUT);
    pinMode(PIN_JACK_GUITAR_DET, INPUT);

    // Only the joystick gets an ISR (see isrJoySw comment).  Octave buttons
    // are polled so the combo-detector can defer single-button shifts.
    attachInterrupt(digitalPinToInterrupt(PIN_JOYSTICK_SW),  isrJoySw,   FALLING);

    analogReadResolution(12);
    analogReadAveraging(32);   // for BAT_SENSE settling on the 50k divider

    // Calibrate joystick centre on boot -- average ~30 ms of samples.
    int xs = 0, ys = 0;
    for (int i = 0; i < 16; i++) {
        xs += analogRead(PIN_JOYSTICK_X);
        ys += analogRead(PIN_JOYSTICK_Y);
        delay(2);
    }
    joy_x_center = xs / 16;
    joy_y_center = ys / 16;

    pot_vol_smooth  = analogRead(PIN_VOL_POT) / 4095.0f;
    pot_fx_smooth   = analogRead(PIN_FX_POT)  / 4095.0f;
#if HW_INVERT_VOL_POT
    pot_vol_smooth  = 1.0f - pot_vol_smooth;
#endif
#if HW_INVERT_FX_POT
    pot_fx_smooth   = 1.0f - pot_fx_smooth;
#endif
    pot_vol_lastQry = pot_vol_smooth;
    pot_fx_lastQry  = pot_fx_smooth;
}

// ---------------------------- helpers ---------------------------------------
// Maps raw centred axis (-1..+1) through a deadzone + saturation curve:
//   |raw| <  JOY_DEADZONE   -> 0
//   |raw| >= JOY_SATURATION -> +/- 1.0 (full deflection even if the wiper
//                                       only reaches ~95 % of Vcc)
//   in between              -> linear ramp 0..1
static float applyDeadzone(float v) {
    float av = fabsf(v);
    if (av < JOY_DEADZONE)    return 0.0f;
    if (av >= JOY_SATURATION) return v < 0 ? -1.0f : 1.0f;
    float a = (av - JOY_DEADZONE) / (JOY_SATURATION - JOY_DEADZONE);
    return v < 0 ? -a : a;
}

// ----------------------------- tick -----------------------------------------
void tick() {
    const uint32_t now = millis();

    // --- Octave-button + combo state machine (polled) ---
    // Single-button presses are DEFERRED by COMBO_WINDOW_MS so the combo
    // detector can claim them before they spend as octave shifts.  Both
    // buttons depressed simultaneously = combo gesture (looper).
    const bool up_now = (digitalReadFast(PIN_BTN_OCT_UP)   == LOW);
    const bool dn_now = (digitalReadFast(PIN_BTN_OCT_DOWN) == LOW);
    const bool up_press_edge   =  up_now && !oct_up_was_low;
    const bool up_release_edge = !up_now &&  oct_up_was_low;
    const bool dn_press_edge   =  dn_now && !oct_dn_was_low;
    const bool dn_release_edge = !dn_now &&  oct_dn_was_low;
    oct_up_was_low = up_now;
    oct_dn_was_low = dn_now;

    const uint8_t prev_oct_state = oct_state;
    switch (oct_state) {
    case OCT_IDLE:
        if (up_press_edge && dn_press_edge) {
            // Both edges in the same 5 ms tick -- definitely a combo.
            oct_state        = OCT_COMBO;
            oct_event_ms     = now;
            combo_long_fired = false;
        } else if (up_press_edge) {
            oct_state    = OCT_UP_DEFERRED;
            oct_event_ms = now;
        } else if (dn_press_edge) {
            oct_state    = OCT_DOWN_DEFERRED;
            oct_event_ms = now;
        }
        break;
    case OCT_UP_DEFERRED:
        if (dn_now) {
            // Companion arrived within the window -- escalate to combo.
            oct_state        = OCT_COMBO;
            oct_event_ms     = now;
            combo_long_fired = false;
        } else if (up_release_edge || (now - oct_event_ms) >= COMBO_WINDOW_MS) {
            // Window elapsed (or button released before window) without a
            // companion press -- apply the octave shift now.
            octave_shift++;
            if (octave_shift > 5) octave_shift = 5;
            oct_state = up_release_edge ? OCT_IDLE :
                        (up_now ? OCT_LOCKOUT : OCT_IDLE);
        }
        break;
    case OCT_DOWN_DEFERRED:
        if (up_now) {
            oct_state        = OCT_COMBO;
            oct_event_ms     = now;
            combo_long_fired = false;
        } else if (dn_release_edge || (now - oct_event_ms) >= COMBO_WINDOW_MS) {
            octave_shift--;
            if (octave_shift < -3) octave_shift = -3;
            oct_state = dn_release_edge ? OCT_IDLE :
                        (dn_now ? OCT_LOCKOUT : OCT_IDLE);
        }
        break;
    case OCT_COMBO: {
        const uint32_t held = now - oct_event_ms;
        if (!combo_long_fired && held >= COMBO_LONG_MS) {
            looper_long_event = true;
            combo_long_fired  = true;
        }
        if (!up_now || !dn_now) {
            // Combo broken.  Fire short event only if we didn't already
            // fire the long hold.  Then wait for both buttons fully
            // released before going IDLE -- a delayed release of the
            // second button must NOT re-arm a single-button shift.
            if (!combo_long_fired) {
                looper_short_event = true;
            }
            oct_state = OCT_LOCKOUT;
        }
        break;
    }
    case OCT_LOCKOUT:
        // Wait for BOTH buttons released.  Suppresses a spurious deferred
        // shift on the late-release button and blocks new combos until
        // the user lifts and re-presses.
        if (!up_now && !dn_now) {
            oct_state = OCT_IDLE;
        }
        break;
    }
    (void)prev_oct_state;   // breadcrumb hook for [CB] state-transition
                            // prints used during combo bring-up; left
                            // in for future debug.

    // --- Joystick switch (ISR-latched click) ---
    if (btn_joy_pending && now - btn_joy_isr_ms > BTN_DEBOUNCE_MS) {
        if (digitalReadFast(PIN_JOYSTICK_SW) == LOW &&
            now - last_joy_click_ms > JOY_CLICK_MIN_MS) {
            joystick_clicked_flag = true;
            last_joy_click_ms = now;
        }
        btn_joy_pending = false;
    }

    // --- Joystick axes ---
    // Asymmetric scaling: full deflection in either direction reaches exactly
    // +/-1.0 even if the calibrated centre isn't perfectly at ADC 2048.
    int rx = analogRead(PIN_JOYSTICK_X);
    int ry = analogRead(PIN_JOYSTICK_Y);
    float dx, dy;
    if (rx >= joy_x_center) {
        int span = 4095 - joy_x_center;
        dx = span > 0 ? (float)(rx - joy_x_center) / span : 0.0f;
    } else {
        int span = joy_x_center;
        dx = span > 0 ? (float)(rx - joy_x_center) / span : 0.0f;
    }
    if (ry >= joy_y_center) {
        int span = 4095 - joy_y_center;
        dy = span > 0 ? (float)(ry - joy_y_center) / span : 0.0f;
    } else {
        int span = joy_y_center;
        dy = span > 0 ? (float)(ry - joy_y_center) / span : 0.0f;
    }
#if HW_INVERT_JOYSTICK_X
    dx = -dx;
#endif
#if HW_INVERT_JOYSTICK_Y
    dy = -dy;
#endif
    joy_x = applyDeadzone(dx);
    joy_y = applyDeadzone(dy);

    // --- Joystick directional edges (one event per crossing) ---
    int8_t dir_x = (joy_x >  JOY_NAV_THRES) ?  1
                 : (joy_x < -JOY_NAV_THRES) ? -1 : 0;
    int8_t dir_y = (joy_y >  JOY_NAV_THRES) ?  1
                 : (joy_y < -JOY_NAV_THRES) ? -1 : 0;

    if (dir_x != dir_x_last) {
        if (dir_x ==  1) pending_edge = JE_RIGHT;
        if (dir_x == -1) pending_edge = JE_LEFT;
        dir_x_last = dir_x;
    }
    if (dir_y != dir_y_last) {
        // Convention: physical UP -> ADC reading drops -> dy < 0.
        if (dir_y == -1) pending_edge = JE_UP;
        if (dir_y ==  1) pending_edge = JE_DOWN;
        dir_y_last = dir_y;
    }

    // --- Left-held shortcut (exit menu from any depth) ---
    if (dir_x == -1) {
        if (left_hold_start == 0) {
            left_hold_start = now;
            left_hold_fired = false;
        } else if (!left_hold_fired && now - left_hold_start > MENU_HOLD_EXIT_MS) {
            left_hold_event = true;
            left_hold_fired = true;
        }
    } else {
        left_hold_start = 0;
        left_hold_fired = false;
    }

    // --- Pots: light smoothing ---
    float v = analogRead(PIN_VOL_POT) / 4095.0f;
    float f = analogRead(PIN_FX_POT)  / 4095.0f;
#if HW_INVERT_VOL_POT
    v = 1.0f - v;
#endif
#if HW_INVERT_FX_POT
    f = 1.0f - f;
#endif
    // Light smoothing -- the ADC already averages 32 samples in hardware,
    // so heavier IIR here would just add lag.
    pot_vol_smooth = pot_vol_smooth * 0.70f + v * 0.30f;
    pot_fx_smooth  = pot_fx_smooth  * 0.70f + f * 0.30f;

    // Schmitt-style hysteresis on the integer percent.  Bin N stays
    // selected while raw is inside [N - 0.5 - H, N + 0.5 + H]; outside
    // that band, snap to nearest int.  H = 0.30 gives a 0.6-wide overlap
    // with each neighbour -- comfortably above the 12-bit / 32x-averaged
    // per-percent ADC noise, so the displayed value doesn't dance.
    constexpr float POT_H = 0.30f;
    auto snap = [](float raw, uint8_t& pct, uint8_t maxv) {
        const float lo = (float)pct - 0.5f - POT_H;
        const float hi = (float)pct + 0.5f + POT_H;
        if (raw < lo || raw > hi) {
            int n = (int)(raw + 0.5f);
            if (n < 0)    n = 0;
            if (n > maxv) n = maxv;
            pct = (uint8_t)n;
        }
    };
    snap(pot_vol_smooth * 100.0f, pot_vol_pct, 100);
    snap(pot_fx_smooth  * 100.0f, pot_fx_pct,  100);

    // ---- battery ----
    // BAT_SENSE has a 50k source impedance -- near the limit of what the
    // iMXRT S/H cap can settle in one conversion right after switching
    // from the lower-Z FX pot channel.  Throwaway read first to let the
    // S/H discharge to the divider voltage; the second read is the data.
    analogRead(PIN_BAT_SENSE);
    int    bat_raw = analogRead(PIN_BAT_SENSE);
    float  bat_v   = (bat_raw * ADC_REF) / ADC_BITS / DIVIDER_RATIO;

    // Light IIR for the occasional noise blip.  Prime from the first
    // good read so the OLED shows the real voltage from boot.
    if (bat_smooth_v < 0.0f) {
        bat_smooth_v = bat_v;
    } else {
        bat_smooth_v = bat_smooth_v * 0.70f + bat_v * 0.30f;
    }

    // Same overlap-band hysteresis on the centivolt and percent bins;
    // BH = 0.40 gives 0.8-wide overlap, kills the 4.16/4.17 V and
    // 95/96 % dance.
    constexpr float BH = 0.40f;
    auto bsnap = [](float raw, uint16_t& bin, uint16_t maxv) {
        const float lo = (float)bin - 0.5f - BH;
        const float hi = (float)bin + 0.5f + BH;
        if (raw < lo || raw > hi) {
            int n = (int)(raw + 0.5f);
            if (n < 0)    n = 0;
            if (n > (int)maxv) n = (int)maxv;
            bin = (uint16_t)n;
        }
    };
    bsnap(bat_smooth_v * 100.0f, bat_centivolts, 500);   // up to 5.00 V

    float bp = (bat_smooth_v - BAT_VOLT_LOW) /
               (BAT_VOLT_FULL - BAT_VOLT_LOW) * 100.0f;
    uint16_t pct_wide = bat_pct_disp;
    bsnap(bp, pct_wide, 100);
    bat_pct_disp = (uint8_t)pct_wide;
}

// --------------------------- accessors --------------------------------------
int8_t octaveShift()         { return octave_shift; }
void   resetOctaveShift()    { octave_shift = 0; }

float  joystickX()           { return joy_x; }
float  joystickY()           { return joy_y; }
float  modDepth()            { return fabsf(joy_y); }

bool   joystickClicked() {
    if (joystick_clicked_flag) { joystick_clicked_flag = false; return true; }
    return false;
}

JoystickEdge joystickEdge() {
    JoystickEdge e = pending_edge;
    pending_edge = JE_NONE;
    return e;
}

bool joystickLeftHeld() {
    if (left_hold_event) { left_hold_event = false; return true; }
    return false;
}

bool looperShortPressed() {
    if (looper_short_event) { looper_short_event = false; return true; }
    return false;
}
bool looperLongHeld() {
    if (looper_long_event) { looper_long_event = false; return true; }
    return false;
}

// End-stop snap: the IIR converges close to 0 / 1 at the mechanical
// extremes but never quite lands there (residual float + ADC dither).
// Snapping the bottom and top 0.5 % of travel to exactly 0.0 / 1.0
// gives a deterministic reachable min / max with ~1 deg of deadband
// on a 270 deg pot.
float volPot() {
    float p = pot_vol_smooth;
    if (p < 0.005f) return 0.0f;
    if (p > 0.995f) return 1.0f;
    return p;
}
float fxPot()  {
    float p = pot_fx_smooth;
    if (p < 0.005f) return 0.0f;
    if (p > 0.995f) return 1.0f;
    return p;
}
uint8_t volPotPct() { return pot_vol_pct; }
uint8_t fxPotPct()  { return pot_fx_pct;  }

bool volPotMoved(float threshold) {
    if (fabsf(pot_vol_smooth - pot_vol_lastQry) > threshold) {
        pot_vol_lastQry = pot_vol_smooth;
        return true;
    }
    return false;
}
bool fxPotMoved(float threshold) {
    if (fabsf(pot_fx_smooth - pot_fx_lastQry) > threshold) {
        pot_fx_lastQry = pot_fx_smooth;
        return true;
    }
    return false;
}

void resyncPotTracking() {
    pot_vol_lastQry = pot_vol_smooth;
    pot_fx_lastQry  = pot_fx_smooth;
}

bool jackHpInserted() {
#if HW_DISABLE_JACK_DETECT
    return false;
#else
    return digitalRead(PIN_JACK_HP_DET) == HIGH;
#endif
}
bool jackGuitarInserted() {
#if HW_DISABLE_JACK_DETECT
    return false;
#else
    return digitalRead(PIN_JACK_GUITAR_DET) == HIGH;
#endif
}
bool anyJackInserted()    { return jackHpInserted() || jackGuitarInserted(); }

float batteryVoltage() {
    // Reconstruct from the hysteretic centivolt store (keeps the display
    // from dancing between adjacent 10 mV bins).
    return bat_centivolts * 0.01f;
}

uint8_t batteryPercent() {
    return bat_pct_disp;
}

} // namespace Controls
