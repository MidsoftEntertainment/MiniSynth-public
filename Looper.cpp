// =============================================================================
// Looper.cpp - RAM-buffered loop pedal.
//
// STORAGE
//
// In-session loop content lives in one contiguous DMAMEM int16 buffer in
// OCRAM.  SD is touched only:
//   (a) at boot, for a one-shot write probe to confirm Save will work, and
//   (b) on user-initiated Save (writes a single /LOOP_NNN.WAV).
//
// The audio interrupt never touches SD, which kills the SD-read + SD-write
// contention that froze an earlier SD-backed looper mid-overdub.
//
// LOOP_BUF_SAMPLES = 225000 (~440 KB, ~5.1 s of 44.1 kHz mono 16-bit).  The
// quantize-on-stop logic caps recorded length at the largest whole-beat
// multiple that fits in the buffer.
//
// AUDIO GRAPH
//
//   loop_player.0  ->  masterMix.1     (loop monitor)
//   masterMix.0    ->  record_queue.0  (taps live synth + loop sum)
//
// LooperPlayer is a custom AudioStream that streams from loop_buf[].
// record_queue captures the masterMix sum during RECORDING and OVERDUB;
// drain target is the RAM buffer, not a file.
//
// DESTRUCTIVE OVERDUB
//
// masterMix already sums (live synth) + (previous loop) for monitoring, so
// record_queue captures the audible mix.  During OVERDUB we OVERWRITE
// loop_buf with each drained block -- new bytes contain (old loop + new
// performance), which is the destructive bounce we want.
//
// Write position is tracked so it stays aligned with the playhead across
// many overdubs (see enterOverdub for the alignment math).
// =============================================================================

#include "Looper.h"
#include "AudioEngine.h"   // brings `extern AudioMixer4 masterMix` into scope
#include "Tempo.h"
#include "Display.h"       // Display::splash for save-progress UI
#include "Config.h"

#include <Arduino.h>
#include <Audio.h>
#include <SD.h>
#include <SPI.h>
#include <string.h>

// =============================================================================
// LOOPER_DEBUG: 1 = spray Serial diagnostics through every non-trivial path
// (state transitions, ~1 Hz heartbeat with rec/play position, connect()
// return codes, trigger() entry, save() byte count).  Flip to 1 if the
// looper misbehaves and you need to localise the state machine.
// Tag prefix is "[LP]" so prints are easy to grep out of Serial Monitor.
//
// The save-side error prints in saveCurrentLoopAsWav() are unguarded --
// useful even with LOOPER_DEBUG off.
// =============================================================================
#define LOOPER_DEBUG 0
#if LOOPER_DEBUG
  #define LPLOG(...)  do { Serial.print("[LP] ");  Serial.print(__VA_ARGS__); Serial.println(); } while (0)
  #define LPLOGF(fmt, ...)  do { char _b[96]; snprintf(_b, sizeof(_b), fmt, __VA_ARGS__); Serial.print("[LP] "); Serial.println(_b); } while (0)
static const char* stateName(uint8_t s) {
    switch (s) {
        case Looper::IDLE:           return "IDLE";
        case Looper::ARMED:          return "ARMED";
        case Looper::RECORDING:      return "RECORDING";
        case Looper::PLAYING:        return "PLAYING";
        case Looper::ARMED_OVERDUB:  return "ARMED_OVERDUB";
        case Looper::OVERDUB:        return "OVERDUB";
        case Looper::END_PROMPT:     return "END_PROMPT";
        default:                     return "???";
    }
}
#else
  #define LPLOG(...)        ((void)0)
  #define LPLOGF(fmt, ...)  ((void)0)
#endif

namespace Looper {

// =============================================================================
// Loop buffer.  225000 samples = 450000 bytes (~440 KB), giving ~5.10 s of
// 44.1 kHz mono 16-bit.  Audio-block pool (AudioMemory(200), ~51 KB) lives
// in the same OCRAM region and both fit comfortably under the 512 KB cap.
// =============================================================================
constexpr uint32_t LOOP_BUF_SAMPLES = 225000;
DMAMEM static int16_t loop_buf[LOOP_BUF_SAMPLES];

// =============================================================================
// LooperPlayer: AudioStream that streams mono PCM out of loop_buf[] and
// seamlessly loops at len_samples.  RAM-only, so it can't deadlock against
// loop()-level SD activity.
// =============================================================================
class LooperPlayer : public AudioStream {
public:
    LooperPlayer() : AudioStream(0, NULL),
                     playing(false), pos(0),
                     len_samples(0), wrap_count(0) {}

    bool start(uint32_t len_samples_) {
        if (len_samples_ == 0 || len_samples_ > LOOP_BUF_SAMPLES) return false;
        stop();
        len_samples = len_samples_;
        pos         = 0;
        wrap_count  = 0;
        playing     = true;
        return true;
    }

    void stop() {
        playing = false;
    }

    bool     isPlaying()  const { return playing; }
    uint32_t position()   const { return pos; }
    uint32_t length()     const { return len_samples; }
    uint32_t wrapCount()  const { return wrap_count; }

    virtual void update() override {
        if (!playing || len_samples == 0) return;
        audio_block_t* block = allocate();
        if (!block) return;
        uint32_t p = pos;
        const uint32_t L = len_samples;
        for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
            block->data[i] = loop_buf[p];
            if (++p >= L) {
                p = 0;
                wrap_count++;
            }
        }
        pos = p;
        transmit(block);
        release(block);
    }
private:
    volatile bool     playing;
    volatile uint32_t pos;
    volatile uint32_t len_samples;
    volatile uint32_t wrap_count;
};

// =============================================================================
// Audio nodes + cross-TU connections.  Default-constructed (unconnected)
// and wired in begin() to dodge the cross-TU static-init order trap (a
// constructor-time connection across TUs gets silently zeroed when the
// source AudioStream's constructor runs later; same fix in Tempo.cpp).
// =============================================================================
static LooperPlayer     loop_player;
static AudioRecordQueue record_queue;
static AudioConnection  pc_loop_in;
static AudioConnection  pc_rec_tap;

// =============================================================================
// State
// =============================================================================
static bool      sd_ok                    = false;
static State     st                       = IDLE;

// Loop content size in samples (= bytes / 2).  Set when first record
// commits, preserved across overdubs.
static uint32_t  loop_len_samples         = 0;

// RECORDING-state write head.  Advances each drained audio block.
static uint32_t  rec_pos_samples          = 0;

// Beat-quantized stop target (samples) for the first-record commit.
static bool      stop_pending             = false;
static uint32_t  target_rec_pos_samples   = 0;
// Auto-stop ceiling.  Computed in enterRecording() as the largest
// whole-bar multiple that fits in LOOP_BUF_SAMPLES (falls back to
// whole-beat for the extreme slow-BPM case).
static uint32_t  max_recording_samples    = 0;

// Count-in tracking.
static uint32_t  countdown_anchor_beat    = 0;
static uint32_t  countdown_last_clicked   = 0;

// OVERDUB tracking.  `overdub_write_pos` is where the next drained block
// goes; `overdub_samples_done` counts how many samples we've captured this
// overdub so we know when to stop (we want exactly loop_len_samples).
static uint32_t  wrap_target              = 0;
static uint32_t  overdub_write_pos        = 0;
static uint32_t  overdub_samples_done     = 0;

// =============================================================================
// Forward declarations of internal helpers
// =============================================================================
static bool saveCurrentLoopAsWav();
static void enterIdle();
static void enterArmed();
static void enterRecording();
static void enterPlaying();
static void enterArmedOverdub();
static void enterOverdub();
static void enterEndPrompt();
static void drainQueueRecording();
static void drainQueueOverdub();

// =============================================================================
// Public API
// =============================================================================
void begin() {
    // Wire the cross-TU AudioConnections now that all globals (loop_player,
    // record_queue, and AudioEngine's masterMix) have run their constructors.
#if LOOPER_DEBUG
    int r1 = pc_loop_in.connect(loop_player, 0, masterMix,    1);
    int r2 = pc_rec_tap.connect(masterMix,   0, record_queue, 0);
    LPLOGF("begin: connect loop_player->masterMix.1 = %d", r1);
    LPLOGF("begin: connect masterMix->record_queue.0 = %d", r2);
#else
    pc_loop_in.connect(loop_player, 0, masterMix,    1);
    pc_rec_tap.connect(masterMix,   0, record_queue, 0);
#endif

    // SdFat at a conservative 4 MHz SPI.  The default SD.begin(pin) runs
    // at ~16..24 MHz, which on this HW-125 + 8 GB SDHC corrupts the
    // read-after-write -- ReadWrite test confirmed it.  Slow + reliable
    // beats fast + broken.  This also wires up the high-level SD.open /
    // SD.exists wrapper.
    sd_ok = SD.sdfs.begin(SdSpiConfig(PIN_SD_CS, SHARED_SPI, SD_SCK_MHZ(4)));
    LPLOGF("begin: SD.sdfs.begin(@4MHz) = %d", (int)sd_ok);
    if (sd_ok) {
        // Sanity probe so Save-time failures surface at boot time instead.
        SD.remove("/PROBE.TXT");
        File p = SD.open("/PROBE.TXT", FILE_WRITE);
        if (p) {
            p.println("ok");
            p.close();
            SD.remove("/PROBE.TXT");
            LPLOG("begin: SD write probe OK");
        } else {
            LPLOG("begin: SD write probe FAILED -- Save will fail too");
            sd_ok = false;
        }
    }
    enterIdle();
}

void tick() {
#if LOOPER_DEBUG
    static uint32_t last_heartbeat_ms = 0;
    if (millis() - last_heartbeat_ms > 1000) {
        last_heartbeat_ms = millis();
        LPLOGF("hb state=%s loop_len=%lu rec_pos=%lu play_pos=%lu wrap=%lu od_done=%lu",
               stateName(st),
               (unsigned long)loop_len_samples,
               (unsigned long)rec_pos_samples,
               (unsigned long)loop_player.position(),
               (unsigned long)loop_player.wrapCount(),
               (unsigned long)overdub_samples_done);
    }
#endif
    switch (st) {
    case IDLE:
        break;
    case ARMED: {
        // 4-beat count-in: anchor+0..+3 display "3", "2", "1", "GO!".
        // Recording starts on anchor+4 (next downbeat), giving the user a
        // full beat of "GO!" as prep time.  Count-in clicks come from
        // Tempo's normal beat firing (enterArmed sets force_metro = true).
        const uint32_t now_beat = Tempo::beatCount();
        if ((int32_t)(now_beat - countdown_anchor_beat) >= 4) {
            enterRecording();
        }
        break;
    }
    case RECORDING:
        drainQueueRecording();
        // Stop conditions:
        //   1) user-pressed quantize stop has caught up with target
        //      (loop length = target_rec_pos_samples, set in trigger()).
        //   2) auto-stop at max_recording_samples (largest whole-bar
        //      multiple that fits in LOOP_BUF_SAMPLES).  Bar-aligned even
        //      on auto-stop, so the wrap phase-locks to the metronome
        //      downbeat.  Capping at LOOP_BUF_SAMPLES exactly used to
        //      give a fractional-bar loop with audible silence at wrap.
        if (stop_pending && rec_pos_samples >= target_rec_pos_samples) {
            record_queue.end();
            drainQueueRecording();   // final flush
            loop_len_samples = target_rec_pos_samples;
            stop_pending     = false;
            if (loop_len_samples == 0) { enterIdle(); return; }
            loop_player.start(loop_len_samples);
            enterPlaying();
        } else if (rec_pos_samples >= max_recording_samples) {
            record_queue.end();
            drainQueueRecording();   // final flush
            loop_len_samples = max_recording_samples;
            stop_pending     = false;
            loop_player.start(loop_len_samples);
            enterPlaying();
        }
        break;
    case PLAYING:
        // Audio interrupt keeps loop_player streaming from loop_buf[].
        break;
    case ARMED_OVERDUB:
        if (loop_player.wrapCount() >= wrap_target) {
            enterOverdub();
        }
        break;
    case OVERDUB:
        drainQueueOverdub();
        if (overdub_samples_done >= loop_len_samples) {
            record_queue.end();
            drainQueueOverdub();   // final flush
            enterPlaying();
        }
        break;
    case END_PROMPT:
        // UI lives in Menu (PAGE_LOOP_END).  Waiting for endChoice().
        break;
    }
}

void trigger() {
    LPLOGF("trigger() entry: state=%s rec_pos=%lu loop_len=%lu",
           stateName(st), (unsigned long)rec_pos_samples,
           (unsigned long)loop_len_samples);
    switch (st) {
    case IDLE:
        if (!sd_ok) { LPLOG("trigger IDLE: !sd_ok, ignored"); return; }
        enterArmed();
        break;
    case ARMED:
        enterIdle();
        break;
    case RECORDING: {
        // Bar-quantized stop.  Keep capturing to the next BAR boundary
        // (4 beats in 4/4) so layered loops phase-align: the second
        // layer's downbeat lines up with the first layer's downbeat
        // regardless of when the user hit stop.
        //
        // If even one bar doesn't fit in the RAM buffer (extreme slow
        // BPM), fall back to beat-quantize.
        //
        // A second trigger while stop is already pending is a no-op.
        if (stop_pending) return;
        const uint32_t bps = Tempo::bytesPerBeat() / 2;   // samples per beat
        if (bps == 0) return;
        const uint32_t sams_per_bar = bps * 4;             // 4/4 hardcoded
        uint32_t target;
        if (sams_per_bar <= LOOP_BUF_SAMPLES) {
            // Bar quantize: next bar boundary.
            const uint32_t cur_bars = rec_pos_samples / sams_per_bar;
            target = (cur_bars + 1) * sams_per_bar;
            if (target > LOOP_BUF_SAMPLES) {
                // Past the last bar that fits -- truncate to the largest
                // whole-bar multiple.
                target = (LOOP_BUF_SAMPLES / sams_per_bar) * sams_per_bar;
            }
        } else {
            // One bar doesn't fit (extreme slow BPM only) -- fall back
            // to beat-quantize.
            const uint32_t cur_beats = rec_pos_samples / bps;
            target = (cur_beats + 1) * bps;
            if (target > LOOP_BUF_SAMPLES) {
                target = (LOOP_BUF_SAMPLES / bps) * bps;
            }
        }
        if (target == 0) target = LOOP_BUF_SAMPLES;       // pathological
        target_rec_pos_samples = target;
        stop_pending = true;
        break;
    }
    case PLAYING:
        enterArmedOverdub();
        break;
    case ARMED_OVERDUB:
        enterPlaying();
        break;
    case OVERDUB:
        // Cancel in-flight overdub.  loop_buf is partially modified --
        // no rollback (destructive overdub doesn't keep a backup).
        record_queue.end();
        enterPlaying();
        break;
    case END_PROMPT:
        break;
    }
}

void triggerLong() {
    LPLOGF("triggerLong() entry: state=%s", stateName(st));
    if (st == ARMED) {
        enterIdle();
        return;
    }
    if (st == RECORDING) {
        // Finish capture at the current rec_pos (no quantize) and jump
        // straight to END_PROMPT -- user wanted to save NOW.
        record_queue.end();
        drainQueueRecording();
        loop_len_samples = rec_pos_samples;
        if (loop_len_samples == 0) {
            enterIdle();
            return;
        }
        loop_player.start(loop_len_samples);
        enterEndPrompt();
        return;
    }
    if (st == PLAYING || st == ARMED_OVERDUB || st == OVERDUB) {
        if (st == OVERDUB) {
            record_queue.end();
        }
        enterEndPrompt();
    }
}

void endChoice(EndChoice c) {
    if (st != END_PROMPT) return;
    switch (c) {
    case END_CANCEL:
        if (loop_len_samples > 0 && loop_player.isPlaying()) {
            st = PLAYING;
        } else if (loop_len_samples > 0) {
            loop_player.start(loop_len_samples);
            st = PLAYING;
        } else {
            enterIdle();
        }
        break;
    case END_SAVE:
        loop_player.stop();
        saveCurrentLoopAsWav();
        loop_len_samples = 0;
        enterIdle();
        break;
    case END_CLEAR:
        loop_player.stop();
        loop_len_samples = 0;
        enterIdle();
        break;
    }
}

State   state()       { return st; }
bool    isActive()    { return st != IDLE; }
bool    sdAvailable() { return sd_ok; }

uint8_t countdownDigit() {
    if (st != ARMED) return 0xFF;
    const int32_t delta = (int32_t)(Tempo::beatCount() - countdown_anchor_beat);
    if (delta >= 4) return 0xFF;                    // post-GO transition (cleared by tick)
    if (delta >= 3) return 0;                       // "GO!" -- held one full beat
    if (delta >= 0) return (uint8_t)(3 - delta);    // 3, 2, or 1
    return 3;                                        // pre-anchor: show "3" right away
}

// =============================================================================
// Internal helpers
// =============================================================================
// Drain the record queue into loop_buf during first-layer RECORDING.  Each
// audio block is 128 samples; copy it into loop_buf at rec_pos_samples.
static void drainQueueRecording() {
    while (record_queue.available() >= 1) {
        int16_t* src = record_queue.readBuffer();
        // Bounds check, safety net.  trigger()'s quantize caps target at
        // a multiple of samples-per-beat that fits, so we shouldn't get
        // here often.
        uint32_t copy = AUDIO_BLOCK_SAMPLES;
        if (rec_pos_samples + copy > LOOP_BUF_SAMPLES) {
            copy = LOOP_BUF_SAMPLES - rec_pos_samples;
        }
        if (copy > 0) {
            memcpy(&loop_buf[rec_pos_samples], src, copy * sizeof(int16_t));
            rec_pos_samples += copy;
        }
        record_queue.freeBuffer();
        if (rec_pos_samples >= LOOP_BUF_SAMPLES) break;
    }
}

// Drain the record queue during OVERDUB.  Each block writes at
// overdub_write_pos (advances by AUDIO_BLOCK_SAMPLES per block) with
// wrap-around modulo loop_len_samples.  Block content is
// (synth + previous loop) from masterMix, so the overwrite IS the new
// consolidated loop -- destructive bounce in a single op.
//
// Capped at loop_len_samples; blocks past that drop on the floor (the
// OVERDUB tick handler calls record_queue.end() once we're done).
static void drainQueueOverdub() {
    while (record_queue.available() >= 1 && overdub_samples_done < loop_len_samples) {
        int16_t* src = record_queue.readBuffer();
        const uint32_t remain  = loop_len_samples - overdub_samples_done;
        uint32_t       copy    = AUDIO_BLOCK_SAMPLES;
        if (copy > remain) copy = remain;

        // Wrap-around inside the block (overdub_write_pos can be anywhere
        // in [0, loop_len_samples)).
        if (overdub_write_pos + copy <= loop_len_samples) {
            memcpy(&loop_buf[overdub_write_pos], src, copy * sizeof(int16_t));
        } else {
            const uint32_t first = loop_len_samples - overdub_write_pos;
            memcpy(&loop_buf[overdub_write_pos], src, first * sizeof(int16_t));
            memcpy(&loop_buf[0], src + first, (copy - first) * sizeof(int16_t));
        }
        overdub_write_pos = (overdub_write_pos + copy) % loop_len_samples;
        overdub_samples_done += copy;
        record_queue.freeBuffer();
    }
}

// ---- WAV header builders ----
// Pack the entire 44-byte RIFF/fmt/data header into one byte buffer so the
// file write lands in a single call.  Earlier versions used ten small
// dst.write(...) calls; those wedged SdFat's sector cache such that the
// bulk writes a few sectors later returned 0.  One big aligned write
// dodges the issue entirely.
static inline void putLE16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}
static inline void putLE32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8)  & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}
static void buildWavHeader(uint8_t h[44], uint32_t data_bytes) {
    constexpr uint32_t SAMPLE_RATE_HZ  = (uint32_t)AUDIO_SAMPLE_RATE_EXACT;
    constexpr uint16_t CHANNELS        = 1;
    constexpr uint16_t BITS_PER_SAMPLE = 16;
    const     uint32_t BYTE_RATE       = SAMPLE_RATE_HZ * CHANNELS * (BITS_PER_SAMPLE / 8);
    constexpr uint16_t BLOCK_ALIGN     = CHANNELS * (BITS_PER_SAMPLE / 8);

    memcpy(h + 0,  "RIFF", 4);
    putLE32(h + 4, 36 + data_bytes);
    memcpy(h + 8,  "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    putLE32(h + 16, 16);                 // PCM fmt-chunk size
    putLE16(h + 20, 1);                  // audio format = PCM
    putLE16(h + 22, CHANNELS);
    putLE32(h + 24, SAMPLE_RATE_HZ);
    putLE32(h + 28, BYTE_RATE);
    putLE16(h + 32, BLOCK_ALIGN);
    putLE16(h + 34, BITS_PER_SAMPLE);
    memcpy(h + 36, "data", 4);
    putLE32(h + 40, data_bytes);
}

// Save the in-RAM loop to /LOOP_NNN.WAV at SD root.  Picks the next free
// NNN by linear scan from 001.  On failure (no SD, no free slot, open /
// write error) we LPLOG and the caller still wipes in-memory state --
// the user committed by pressing Save; we don't bounce back to PLAYING
// just because the card refused.
static bool saveCurrentLoopAsWav() {
    if (!sd_ok || loop_len_samples == 0) {
        LPLOGF("saveCurrentLoopAsWav: refused (sd_ok=%d len=%lu)",
               (int)sd_ok, (unsigned long)loop_len_samples);
        return false;
    }
    // Pick the next free filename.
    char out_path[16];
    bool found = false;
    for (uint16_t n = 1; n <= 999; n++) {
        snprintf(out_path, sizeof(out_path), "/LOOP_%03u.WAV", n);
        if (!SD.exists(out_path)) { found = true; break; }
    }
    if (!found) { LPLOG("saveCurrentLoopAsWav: 999 saves already on card"); return false; }
    LPLOGF("saveCurrentLoopAsWav: writing %s", out_path);

    Display::splash(0, "Saving WAV");

    const uint32_t data_bytes  = loop_len_samples * 2;
    const uint32_t total_bytes = 44 + data_bytes;

    // Open as FsFile (SdFat's direct file type) so we can preAllocate()
    // the full size up front.  Pre-allocation extends the cluster chain
    // before any data write, so every dst.write() is just a sector
    // update -- no FAT updates mid-stream, no mid-write cluster
    // allocations, no SdFat cache wedge.  Canonical SdFat pattern (see
    // the SdFat_Usage example shipped with Teensyduino's SD library).
    FsFile dst = SD.sdfs.open(out_path, O_WRITE | O_CREAT | O_TRUNC);
    if (!dst) {
        Serial.print("[LP] save: open failed for ");
        Serial.println(out_path);
        return false;
    }
    if (!dst.preAllocate(total_bytes)) {
        Serial.print("[LP] save: preAllocate(");
        Serial.print((unsigned long)total_bytes);
        Serial.println(") failed");
        dst.close();
        return false;
    }

    // 44-byte WAV header in one call.
    uint8_t header[44];
    buildWavHeader(header, data_bytes);
    if (dst.write(header, 44) != 44) {
        Serial.println("[LP] save: header write failed");
        dst.close();
        return false;
    }

    // Audio data in 64 KB chunks straight from loop_buf -- no staging
    // buffer needed once the file is pre-allocated.  Each chunk repaints
    // the OLED splash so the multi-second save shows forward motion.
    // Typical ~440 KB loop = ~7 chunks at 4 MHz SPI, ~1 s total.
    constexpr uint32_t CHUNK = 65536;
    const uint8_t*     src   = (const uint8_t*)loop_buf;
    uint32_t           wrote = 0;
    while (wrote < data_bytes) {
        uint32_t chunk = CHUNK;
        if (chunk > data_bytes - wrote) chunk = data_bytes - wrote;
        size_t actual = dst.write(src + wrote, chunk);
        if (actual != chunk) {
            Serial.print("[LP] save: short write (");
            Serial.print((unsigned)actual);
            Serial.print("/");
            Serial.print((unsigned)chunk);
            Serial.print(") at offset ");
            Serial.println((unsigned long)wrote);
            dst.close();
            return false;
        }
        wrote += actual;
        Display::splash((uint8_t)((uint64_t)wrote * 100 / data_bytes),
                        "Saving WAV");
    }
    dst.close();
    Serial.print("[LP] save: wrote ");
    Serial.print((unsigned long)total_bytes);
    Serial.print(" bytes to ");
    Serial.println(out_path);
    return true;
}

// =============================================================================
// State entry/exit helpers
// =============================================================================
static void enterIdle() {
    LPLOGF("enterIdle (from %s)", stateName(st));
    st = IDLE;
    loop_player.stop();
    record_queue.end();
    stop_pending           = false;
    target_rec_pos_samples = 0;
    rec_pos_samples        = 0;
    overdub_samples_done   = 0;
    overdub_write_pos      = 0;
    Tempo::setForceMetronome(false);
}

static void enterArmed() {
    // 4-beat count-in: "3"=anchor+0, "2"=+1, "1"=+2, "GO!"=+3.  Recording
    // starts on anchor+4 (downbeat of next bar), giving the user a full
    // beat of "GO!" prep before they need to play.
    //
    // Anchor = next downbeat so the count-in aligns with the existing
    // metronome grid.
    const uint32_t now_beat = Tempo::beatCount();
    uint32_t next_downbeat;
    if (now_beat == 0) {
        next_downbeat = 1;
    } else {
        const uint8_t bp = (uint8_t)((now_beat - 1) % 4);
        next_downbeat = now_beat + (4 - bp);
    }
    countdown_anchor_beat  = next_downbeat;
    countdown_last_clicked = next_downbeat - 1;   // first click on anchor
    // Force the metronome on for count-in + recording so the player gets
    // an audible timing reference even when they normally play without.
    Tempo::setForceMetronome(true);
    st = ARMED;
}

static void enterRecording() {
    LPLOG("enterRecording (RAM)");
    rec_pos_samples        = 0;
    stop_pending           = false;
    target_rec_pos_samples = 0;
    // Pre-compute the bar-aligned auto-stop ceiling: largest whole-bar
    // multiple (4 beats in 4/4) that fits in LOOP_BUF_SAMPLES.  Fall back
    // to whole-beat if even one bar doesn't fit (extreme slow BPM).
    // Capping at LOOP_BUF_SAMPLES exactly used to leave the loop a
    // fractional bar long, drifting vs. the metronome on every wrap.
    const uint32_t bps = Tempo::bytesPerBeat() / 2;
    if (bps > 0) {
        const uint32_t sams_per_bar = bps * 4;
        if (sams_per_bar <= LOOP_BUF_SAMPLES) {
            max_recording_samples = (LOOP_BUF_SAMPLES / sams_per_bar) * sams_per_bar;
        } else {
            max_recording_samples = (LOOP_BUF_SAMPLES / bps) * bps;
        }
    } else {
        max_recording_samples = LOOP_BUF_SAMPLES;
    }
    record_queue.begin();
    st = RECORDING;
}

static void enterPlaying() {
    LPLOGF("enterPlaying: loop_len=%lu player.isPlaying=%d",
           (unsigned long)loop_len_samples, (int)loop_player.isPlaying());
    // Drop the force-metronome override -- the user's saved metronome-on
    // flag takes back over for playback.
    Tempo::setForceMetronome(false);
    st = PLAYING;
}

static void enterArmedOverdub() {
    wrap_target = loop_player.wrapCount() + 1;
    LPLOGF("enterArmedOverdub: wrap=%lu wrap_target=%lu",
           (unsigned long)loop_player.wrapCount(),
           (unsigned long)wrap_target);
    Tempo::setForceMetronome(true);    // audible cue during overdub prep
    st = ARMED_OVERDUB;
}

static void enterOverdub() {
    LPLOG("enterOverdub (RAM)");
    if (loop_len_samples == 0) {
        LPLOG("enterOverdub: no loop content -> playing");
        enterPlaying();
        return;
    }
    // Align the write head to where loop_player is RIGHT NOW (snapped to
    // an audio-block boundary, since loop_player advances 128 samples per
    // update anyway).  Keeps the overdub write phase-locked with the
    // playback head across iterative overdubs.
    overdub_write_pos    = loop_player.position();
    overdub_write_pos   -= (overdub_write_pos % AUDIO_BLOCK_SAMPLES);
    overdub_samples_done = 0;
    record_queue.begin();
    st = OVERDUB;
}

static void enterEndPrompt() {
    LPLOG("enterEndPrompt");
    // Drop the force-metronome override -- the user is choosing
    // Save / Clear / Cancel, not actively performing.
    Tempo::setForceMetronome(false);
    st = END_PROMPT;
}

} // namespace Looper
