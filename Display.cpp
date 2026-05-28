// =============================================================================
// Display.cpp - SSD1306 OLED renderer (Adafruit 938 STEMMA QT, factory I2C
// address 0x3D, falls back to 0x3C for clone boards).
// =============================================================================

#include "Display.h"
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Fonts/FreeSansBold9pt7b.h>
#include <string.h>
#include <math.h>

namespace Display {

constexpr int      SCREEN_WIDTH    = 128;
constexpr int      SCREEN_HEIGHT   = 64;
constexpr uint8_t  SCREEN_I2C_ADDR = 0x3D;
constexpr int      OLED_RESET_PIN  = -1;

static Adafruit_SSD1306 oled(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET_PIN);
static bool     have_display  = false;
static uint32_t last_hud_ms   = 0;
static uint32_t last_menu_ms  = 0;

// Menu redraws are rate-limited: a full I2C frame is ~20 ms at 400 kHz and
// would otherwise saturate the loop.
constexpr uint16_t MENU_REFRESH_MS = 33;

bool begin() {
    Wire.begin();
    Wire.setClock(400000);
    have_display = oled.begin(SSD1306_SWITCHCAPVCC, SCREEN_I2C_ADDR);
    if (!have_display) {
        // Fallback for clone boards that ship at the 128x32 default address.
        have_display = oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
    }
    if (!have_display) return false;

    // OLED is mounted upside-down on the PCB -- flip the frame buffer 180.
    oled.setRotation(2);
    oled.clearDisplay();
    oled.setTextColor(SSD1306_WHITE);
    oled.setTextSize(1);
    oled.display();
    return true;
}

void clearScreen() {
    if (!have_display) return;
    oled.clearDisplay();
    oled.display();
}

void splash(uint8_t progress, const char* status) {
    if (!have_display) return;

    // Two modes:
    //   Brand-only (status null/empty AND progress == 0): brand block
    //     centred vertically; used for the initial "let the user see the
    //     name" frame at boot.
    //   Brand + progress: status text + filled bar at the bottom, brand
    //     block shifts to the upper region.
    const bool show_progress =
        (progress != 0) || (status != nullptr && status[0] != '\0');

    oled.clearDisplay();
    oled.setTextColor(SSD1306_WHITE);

    // --- measure the title (custom font; cursor pos = baseline) ---
    // FreeSansBold9pt7b: 12pt would have been the natural pick but
    // "MINI SYNTH" overflows 128 px there (142 wide).  9pt is 110 px,
    // still fills most of the screen and stays bold.
    const char* title = "MINI SYNTH";
    oled.setFont(&FreeSansBold9pt7b);
    oled.setTextSize(1);
    int16_t  tx, ty;
    uint16_t tw, th;
    oled.getTextBounds(title, 0, 0, &tx, &ty, &tw, &th);

    // --- measure the subtitle (default 5x7 font) ---
    const char* subtitle = "by Da'Michele";
    oled.setFont();
    int16_t  sx, sy;
    uint16_t sw, sh;
    oled.getTextBounds(subtitle, 0, 0, &sx, &sy, &sw, &sh);

    constexpr int GAP        = 3;
    constexpr int BOTTOM_RSV = 22;    // 8 px status + 4 gap + 10 px bar
    const int block_h = (int)th + GAP + (int)sh;
    const int region_h = show_progress ? (SCREEN_HEIGHT - BOTTOM_RSV)
                                       : SCREEN_HEIGHT;
    int top_y = (region_h - block_h) / 2;
    if (top_y < 0) top_y = 0;

    // --- draw title (centred, baseline = top_y - ty for custom fonts) ---
    const int title_cursor_x = (SCREEN_WIDTH - (int)tw) / 2 - tx;
    const int title_cursor_y = top_y - ty;
    oled.setFont(&FreeSansBold9pt7b);
    oled.setCursor(title_cursor_x, title_cursor_y);
    oled.print(title);

    // --- draw subtitle (right-aligned to the title's right edge) ---
    const int title_right_x  = title_cursor_x + tx + (int)tw;
    const int subtitle_top_y = top_y + (int)th + GAP;
    int subtitle_x = title_right_x - (int)sw;
    if (subtitle_x < 0) subtitle_x = 0;
    oled.setFont();
    oled.setCursor(subtitle_x, subtitle_top_y);
    oled.print(subtitle);

    // --- status + progress bar at the bottom (only when given) ---
    if (show_progress) {
        if (status) {
            oled.setCursor(0, SCREEN_HEIGHT - 20);     // y = 44, leaves 8 px text + 2 gap
            oled.print(status);
        }
        int bar_w = (int)progress * (SCREEN_WIDTH - 4) / 100;
        if (bar_w < 0) bar_w = 0;
        if (bar_w > SCREEN_WIDTH - 4) bar_w = SCREEN_WIDTH - 4;
        oled.drawRect(0, SCREEN_HEIGHT - 10, SCREEN_WIDTH, 10, SSD1306_WHITE);
        oled.fillRect(2, SCREEN_HEIGHT - 8,  bar_w,       6,  SSD1306_WHITE);
    }

    oled.display();
}

static void drawBatteryIcon(int x, int y, uint8_t pct) {
    // 16x7 icon: body 13x7 with 2-pixel terminal
    oled.drawRect(x, y, 13, 7, SSD1306_WHITE);
    oled.drawFastVLine(x + 13, y + 2, 3, SSD1306_WHITE);
    oled.drawFastVLine(x + 14, y + 2, 3, SSD1306_WHITE);
    int fill = pct * 11 / 100;
    if (fill > 11) fill = 11;
    if (fill > 0) oled.fillRect(x + 1, y + 1, fill, 5, SSD1306_WHITE);
}

void showPlayHUD(const HudData& h, bool force) {
    if (!have_display) return;
    uint32_t now = millis();
    if (!force && (now - last_hud_ms) < HUD_REFRESH_MS) return;
    last_hud_ms = now;

    oled.clearDisplay();
    oled.setTextColor(SSD1306_WHITE);

    // ----- countdown overlay (ARMED state) -----
    // During count-in the looper takes over the whole screen with a huge
    // digit (3 / 2 / 1) or "GO!".  Normal HUD content is hidden -- early
    // return below.
    if (h.countdown_digit != 0xFF) {
        if (h.countdown_digit > 0) {
            char buf[2] = { (char)('0' + h.countdown_digit), 0 };
            oled.setTextSize(7);     // 5*7=35 wide, 7*7=49 tall, fits 128x64
            int16_t  tx, ty;
            uint16_t tw, th;
            oled.getTextBounds(buf, 0, 0, &tx, &ty, &tw, &th);
            oled.setCursor((SCREEN_WIDTH  - (int)tw) / 2 - tx,
                           (SCREEN_HEIGHT - (int)th) / 2 - ty);
            oled.print(buf);
        } else {
            // "GO!" -- 3 chars at setTextSize(4) = 20*3=60 wide, 28 tall
            oled.setTextSize(4);
            const char* go = "GO!";
            int16_t  tx, ty;
            uint16_t tw, th;
            oled.getTextBounds(go, 0, 0, &tx, &ty, &tw, &th);
            oled.setCursor((SCREEN_WIDTH  - (int)tw) / 2 - tx,
                           (SCREEN_HEIGHT - (int)th) / 2 - ty);
            oled.print(go);
        }
        oled.setTextSize(1);
        oled.display();
        return;
    }

    // ----- top bar: instrument name + tempo dot + jack + battery -----
    // Jack indicator lives up here so the right-column bend / mod
    // indicators can extend down to the VOL bar's bottom edge without
    // colliding with it.
    oled.setTextSize(1);
    oled.setCursor(0, 0);
    char trimmed[20];
    strncpy(trimmed, h.instrument_name, sizeof(trimmed) - 1);
    trimmed[sizeof(trimmed) - 1] = '\0';
    // When the tempo dot is visible we steal a couple of name columns to
    // make space for it at x=70.  11 chars * 6 = 66 px, leaving x=66..68 as
    // padding and x=70..74 for the dot.  Otherwise the full 14-char budget
    // applies (x=0..83).
    if (h.tempo_dot_visible) trimmed[11] = '\0';
    else                     trimmed[14] = '\0';
    oled.print(trimmed);

    // Tempo wiper: 4-position marker that snaps L->R across the bar.
    // Downbeat (bar_position == 0) is 5x5; off-beats are 3x3.  Filled vs
    // outline follows tempo_dot_solid / _flash:
    //   solid       : always filled (recording / overdubbing)
    //   flash on    : filled for ~80 ms after each beat fires
    //   flash off   : outlined (between beats)
    if (h.tempo_dot_visible) {
        // 4 wiper positions spread across x=67..79.  Shifted right by 1
        // from the 6 px name grid so the downbeat marker (hx-1..hx+3)
        // doesn't overlap the last pixel of an 11-char instrument name
        // (ends at x=65).  Leaves room for "J" at x=85 and battery icon
        // to the right of that.
        static const uint8_t POS_X[4] = { 67, 71, 75, 79 };
        const uint8_t pos = h.bar_position & 3;
        const int     hx  = POS_X[pos];
        const bool    downbeat = (pos == 0);
        const bool    lit = h.tempo_dot_solid || h.tempo_dot_flash;
        if (downbeat) {
            // 5x5 marker raised slightly (y=1..5) so the bigger square
            // doesn't visually shift the line.  Off-beat 3x3 sits at
            // y=2..4 inside the same vertical band.
            if (lit) oled.fillRect(hx - 1, 1, 5, 5, SSD1306_WHITE);
            else     oled.drawRect(hx - 1, 1, 5, 5, SSD1306_WHITE);
        } else {
            if (lit) oled.fillRect(hx, 2, 3, 3, SSD1306_WHITE);
            else     oled.drawRect(hx, 2, 3, 3, SSD1306_WHITE);
        }
    }

    if (h.jack_inserted) {
        // Small "J" badge between the instrument name and the battery icon.
        oled.setCursor(85, 0);
        oled.print("J");
    }

    char bat[6];
    snprintf(bat, sizeof(bat), "%u%%", h.battery_pct);
    int bat_w = (int)strlen(bat) * 6;
    drawBatteryIcon(SCREEN_WIDTH - 17 - bat_w, 0, h.battery_pct);
    oled.setCursor(SCREEN_WIDTH - bat_w, 0);
    oled.print(bat);

    oled.drawFastHLine(0, 9, SCREEN_WIDTH, SSD1306_WHITE);

    // ----- middle: big octave indicator + voice count -----
    char oct[10];
    snprintf(oct, sizeof(oct), "Oct %+d", h.octave_shift);
    oled.setTextSize(2);
    oled.setCursor(0, 14);
    oled.print(oct);

    oled.setTextSize(1);
    char vc[10];
    snprintf(vc, sizeof(vc), "x%u", h.active_voices);
    oled.setCursor(SCREEN_WIDTH - 12, 16);
    oled.print(vc);

    // ----- pitch-bend + modulation indicators (right column, vertical) ----
    // Two slim vertical bars in x=117..127, same horizontal extent as the
    // "xN" voice-count badge above, extending down to the VOL bar's bottom
    // edge (y=60).  Hidden when neither bend nor mod is active.
    //
    //   y=14  [Oct +0]          [xN]      <- voice count (size 1, y=16..23)
    //   y=25         MOD  PB
    //   y=43         outline + centre tick (no bend / no mod mark)
    //   y=60                              cursor / fill grow from bottom
    //
    // MOD is the LEFT column, PB the RIGHT.  Same height + bottom edge so
    // they look like a matched pair.
    constexpr int IND_TOP    = 25;
    constexpr int IND_HEIGHT = 36;
    constexpr int IND_BOTTOM = IND_TOP + IND_HEIGHT - 1;  // y=60, = VOL bar bottom
    constexpr int MOD_X      = 117;     // mod outline column (117..121)
    constexpr int MOD_W      = 5;
    constexpr int PB_LINE    = 125;     // bend centre line; ticks span 123..127

    const bool show_bend = fabsf(h.pitch_bend_semi) > 0.01f;
    const bool show_mod  = h.mod_depth > 0.02f;

    if (show_bend) {
        // Vertical track + end / centre ticks (3 px nubs at top/bottom,
        // 5 px at the centre).
        oled.drawFastVLine(PB_LINE, IND_TOP, IND_HEIGHT, SSD1306_WHITE);
        oled.drawFastHLine(PB_LINE - 1, IND_TOP,            3, SSD1306_WHITE);
        oled.drawFastHLine(PB_LINE - 1, IND_BOTTOM,         3, SSD1306_WHITE);
        oled.drawFastHLine(PB_LINE - 2,
                           IND_TOP + IND_HEIGHT / 2,        5, SSD1306_WHITE);
        // 3x3 cursor.  Positive bend lowers cy in framebuffer coords,
        // which is the user-visible TOP after setRotation(2) -- so the
        // cursor slides UP on the OLED.
        float bend_norm = h.pitch_bend_semi / PITCH_BEND_RANGE_SEMI;
        if (bend_norm < -1.0f) bend_norm = -1.0f;
        if (bend_norm >  1.0f) bend_norm =  1.0f;
        const int half = IND_HEIGHT / 2 - 2;
        int cy = IND_TOP + IND_HEIGHT / 2 - (int)(bend_norm * half);
        oled.fillRect(PB_LINE - 1, cy - 1, 3, 3, SSD1306_WHITE);
    }
    if (show_mod) {
        oled.drawRect(MOD_X, IND_TOP, MOD_W, IND_HEIGHT, SSD1306_WHITE);
        // Fill grows from the user-visible BOTTOM upward.  setRotation(2)
        // maps HIGH framebuffer y to visible bottom, so starting the fill
        // at (IND_BOTTOM - fill_h) puts it at the visible bottom.
        float d = h.mod_depth;
        if (d < 0.0f) d = 0.0f;
        if (d > 1.0f) d = 1.0f;
        int fill_h = (int)(d * (IND_HEIGHT - 2) + 0.5f);
        if (fill_h > 0) {
            oled.fillRect(MOD_X + 1, IND_BOTTOM - fill_h,
                          MOD_W - 2, fill_h, SSD1306_WHITE);
        }
    }

    // ----- effects strip -----
    // 2-char tags so all 7 (Ds/Bc/Ch/Fl/Dl/Rv/Lp) fit on a single 128 px
    // row.  14 px rect + 2 px gap = 16 px slot, 7 * 16 = 112 px, leaves
    // x=112..127 clear for the bend / mod indicators.
    static const char* fx_short[] = {
        "Ds", "Bc", "Ch", "Fl", "Dl", "Rv", "Lp"
    };
    constexpr int FX_RECT_W    = 14;   // text 2*6 + 2 padding
    constexpr int FX_SLOT_STEP = 16;   // rect + 2 gap
    int xc = 0;
    for (int i = 0; i < FX_COUNT; i++) {
        if (h.fx_bits & (1u << i)) {
            // Stop before the indicator column if it's drawn this frame.
            int right_limit = (show_bend || show_mod) ? (MOD_X - 1)
                                                      : SCREEN_WIDTH;
            if (xc + FX_RECT_W > right_limit) break;
            oled.drawRect(xc, 33, FX_RECT_W, 10, SSD1306_WHITE);
            oled.setCursor(xc + 2, 35);
            oled.print(fx_short[i]);
            xc += FX_SLOT_STEP;
        }
    }
    // No effects enabled = blank row.  An explicit "(no FX)" label here
    // was just visual noise.

    // ----- bottom: VOL or LPF bar -----
    // Normally master-volume.  When the user is actively turning the FX
    // pot AND Filter is enabled, Menu::tick sets show_fx_bar for ~2 s
    // after the last twist and the bar swaps to "LPF" + the pot position
    // (visual cue that the FX pot is doing something live).  Same width /
    // position / style as VOL; only label + fill percent change.
    const bool   bar_is_fx = h.show_fx_bar;
    const char*  bar_label = bar_is_fx ? "LPF" : "VOL";
    const uint8_t bar_pct  = bar_is_fx ? h.fx_pct : h.vol_pct;
    oled.setCursor(0, 52);
    oled.print(bar_label);
    int vbar_w = (int)bar_pct * 80 / 100;
    oled.drawRect(22, 52, 80, 9, SSD1306_WHITE);
    oled.fillRect(24, 54, vbar_w - 4 > 0 ? vbar_w - 4 : 0, 5, SSD1306_WHITE);

    oled.display();
}

void showMenu(const char* title,
              const MenuItemView* items,
              uint8_t count,
              uint8_t cursor,
              uint8_t scroll_offset)
{
    if (!have_display) return;
    uint32_t now = millis();
    if ((now - last_menu_ms) < MENU_REFRESH_MS) return;
    last_menu_ms = now;
    oled.clearDisplay();

    // ----- title bar -----
    oled.setTextColor(SSD1306_WHITE);
    oled.setTextSize(1);
    oled.setCursor(0, 0);
    if (title) oled.print(title);
    oled.drawFastHLine(0, 9, SCREEN_WIDTH, SSD1306_WHITE);

    constexpr int  ROW_H = 9;
    constexpr int  TOP_Y = 11;

    for (uint8_t i = 0; i < MAX_VISIBLE_MENU_ITEMS; i++) {
        uint8_t idx = scroll_offset + i;
        if (idx >= count) break;
        int y = TOP_Y + i * ROW_H;
        bool selected = (idx == cursor);
        if (selected) {
            oled.fillRect(0, y - 1, SCREEN_WIDTH, ROW_H, SSD1306_WHITE);
            oled.setTextColor(SSD1306_BLACK);
        } else {
            oled.setTextColor(SSD1306_WHITE);
        }

        oled.setCursor(2, y);
        if (items[idx].is_back) oled.print("..");
        else                    oled.print(items[idx].label);

        const char* val = nullptr;
        const char* on_off = nullptr;
        if (items[idx].is_toggle) {
            on_off = items[idx].toggle_state ? "ON" : "OFF";
        } else if (items[idx].value) {
            val = items[idx].value;
        }
        const char* right = on_off ? on_off : val;
        if (right) {
            int xv = SCREEN_WIDTH - 6 * (int)strlen(right) - 2;
            if (xv < 60) xv = 60;
            oled.setCursor(xv, y);
            oled.print(right);
        }
    }

    // Scroll arrows live in the TITLE BAR (above the HR line at y=9), not
    // over the menu rows -- the old placement overlapped the right-side
    // value text on toggles (e.g. Effects page, down arrow on top of
    // "ON" / "OFF" text).  Up arrow on top + down arrow below at the
    // title bar's right edge keeps them out of the menu rows entirely.
    oled.setTextColor(SSD1306_WHITE);
    constexpr int AR_MID_X = 123;     // horizontal centre of both arrows
    constexpr int AR_HALF  = 3;       // +/- 3 px = 7-px-wide arrows
    if (scroll_offset > 0) {
        // up arrow at the top of the title bar
        oled.fillTriangle(AR_MID_X,            0,
                          AR_MID_X + AR_HALF, 3,
                          AR_MID_X - AR_HALF, 3,
                          SSD1306_WHITE);
    }
    if (scroll_offset + MAX_VISIBLE_MENU_ITEMS < count) {
        // down arrow at the bottom of the title bar (above the y=9 HR line)
        oled.fillTriangle(AR_MID_X,            8,
                          AR_MID_X + AR_HALF, 5,
                          AR_MID_X - AR_HALF, 5,
                          SSD1306_WHITE);
    }

    oled.display();
}

} // namespace Display
