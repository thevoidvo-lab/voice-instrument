// Voice Instrument — sound synthesis engine (pure C, no Android deps).
//
// Synthesises piano, guitar and drum notes in real time into a stereo-ish mono mix
// at a fixed internal sample rate. Everything is generated, so there are no audio
// assets to ship and every note can be shaped by the room/distance model in fx.h.

#ifndef VOICE_INSTRUMENT_SYNTH_H
#define VOICE_INSTRUMENT_SYNTH_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SYNR 48000
#define MAX_VOICES 16
#define MAX_NOTES 32

typedef enum {
    INST_PIANO = 0,
    INST_GUITAR = 1,
    INST_DRUM = 2,
    INST_COUNT
} Instrument;

// Drum pieces (GM-ish indices used by the keyboard mapping).
typedef enum {
    DRUM_KICK = 36,
    DRUM_SNARE = 38,
    DRUM_CLAP = 39,
    DRUM_HIHAT = 42,
    DRUM_HIHAT_OPEN = 46,
    DRUM_TOM = 45,
    DRUM_CRASH = 49
} DrumPiece;

static inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// ---------------------------------------------------------------- noise

static uint32_t g_noise = 0x12345678u;
static inline float white_noise(void) {
    g_noise = g_noise * 1664525u + 1013904223u;
    return ((float)(int32_t)g_noise) / 2147483648.0f;
}

// ---------------------------------------------------------------- note → frequency

static inline float midi_to_freq(float midi) {
    return 440.0f * powf(2.0f, (midi - 69.0f) / 12.0f);
}

// ---------------------------------------------------------------- voice

typedef enum { KIND_NONE = 0, KIND_PIANO, KIND_GUITAR, KIND_DRUM } VoiceKind;

typedef struct {
    VoiceKind kind;
    int active;
    float phase; // main oscillator phase (radians)
    float phase2; // secondary oscillator (detune / octave)
    float freq;
    float amp;
    float t; // seconds since start
    float dur; // expected maximum lifetime (seconds)
    // piano: several decaying partials
    float partial_phase[6];
    float partial_amp[6];
    float partial_ratio[6];
    float partial_decay[6];
    // guitar: Karplus-Strong delay line
    float kp_buf[1024];
    int kp_len;
    int kp_pos;
    float kp_prev;
    // drum
    int drum_piece;
    float noise_amp;
    float noise_lp; // per-voice low-pass state for hats/crash
    float tone_amp;
    float tone_phase;
    float tone_sweep;
    float vel;
    // stereo-ish shaping (0..1)
    float pan;
} SynthVoice;

// ---------------------------------------------------------------- engine state

typedef struct {
    SynthVoice voices[MAX_VOICES];
    // per instrument, the last few notes played (for the "chord/arpeggio" helpers)
    int last_inst;
    int last_note[4];
    float master;
} Synth;

static Synth g_synth;

static void voice_kill(SynthVoice *v) {
    v->active = 0;
    v->kind = KIND_NONE;
}

static SynthVoice *alloc_voice(Synth *s) {
    // Prefer a free voice; otherwise steal the oldest/quietest.
    SynthVoice *best = NULL;
    float best_score = 1e9f;
    for (int i = 0; i < MAX_VOICES; i++) {
        SynthVoice *v = &s->voices[i];
        if (!v->active) return v;
        float score = v->t * v->amp;
        if (score < best_score) {
            best_score = score;
            best = v;
        }
    }
    return best;
}

static void start_piano(Synth *s, SynthVoice *v, float midi, float vel) {
    memset(v, 0, sizeof(*v));
    v->kind = KIND_PIANO;
    v->active = 1;
    v->freq = midi_to_freq(midi);
    v->vel = clampf(vel, 0.05f, 1.0f);
    v->amp = v->vel * 0.55f;
    v->dur = 2.5f + (96.0f - midi) * 0.02f;
    v->pan = 0.0f;

    // A piano note is a handful of inharmonic partials whose higher partials decay faster.
    static const float ratios[6] = {1.0f, 2.003f, 3.01f, 4.02f, 5.04f, 6.07f};
    static const float amps[6] = {1.0f, 0.42f, 0.22f, 0.12f, 0.07f, 0.04f};
    static const float decay[6] = {0.55f, 0.9f, 1.5f, 2.1f, 2.8f, 3.6f};
    for (int i = 0; i < 6; i++) {
        v->partial_ratio[i] = ratios[i];
        v->partial_amp[i] = amps[i] * (i == 0 ? 1.0f : v->vel);
        v->partial_decay[i] = decay[i];
        // slightly random initial phases so notes don't click in phase
        v->partial_phase[i] = (float)((unsigned)(g_noise = g_noise * 1664525u + 1013904223u) % 6283u) / 1000.0f;
    }
}

static void start_guitar(Synth *s, SynthVoice *v, float midi, float vel) {
    memset(v, 0, sizeof(*v));
    v->kind = KIND_GUITAR;
    v->active = 1;
    v->freq = midi_to_freq(midi);
    v->vel = clampf(vel, 0.05f, 1.0f);
    v->amp = v->vel * 0.7f;
    v->dur = 1.6f + (72.0f - midi) * 0.015f;
    v->pan = 0.0f;

    // Karplus-Strong: the delay line is seeded with a burst of noise, then averaged.
    int len = (int)(SYNR / v->freq);
    if (len < 2) len = 2;
    if (len > 1000) len = 1000;
    v->kp_len = len;
    v->kp_pos = 0;
    float prev = 0.0f;
    for (int i = 0; i < len; i++) {
        float n = white_noise() * 0.5f;
        // light one-pole low-pass on the excitation gives a warmer plucked string
        float f = prev * 0.4f + n * 0.6f;
        prev = f;
        v->kp_buf[i] = f;
    }
    v->kp_prev = 0.0f;
}

static void start_drum(Synth *s, SynthVoice *v, int piece, float vel) {
    memset(v, 0, sizeof(*v));
    v->kind = KIND_DRUM;
    v->active = 1;
    v->drum_piece = piece;
    v->vel = clampf(vel, 0.05f, 1.0f);
    v->amp = v->vel * 0.9f;
    v->dur = 1.2f;
    v->pan = 0.0f;

    switch (piece) {
        case DRUM_KICK:
            v->tone_amp = 1.0f;
            v->tone_sweep = 1.0f; // frequency sweep amount
            v->dur = 0.5f;
            break;
        case DRUM_SNARE:
            v->tone_amp = 0.55f;
            v->noise_amp = 0.9f;
            v->dur = 0.35f;
            break;
        case DRUM_CLAP:
            v->tone_amp = 0.0f;
            v->noise_amp = 1.0f;
            v->dur = 0.45f;
            break;
        case DRUM_HIHAT:
            v->tone_amp = 0.0f;
            v->noise_amp = 0.5f;
            v->dur = 0.12f;
            break;
        case DRUM_HIHAT_OPEN:
            v->tone_amp = 0.0f;
            v->noise_amp = 0.5f;
            v->dur = 0.45f;
            break;
        case DRUM_TOM:
            v->tone_amp = 0.9f;
            v->noise_amp = 0.08f;
            v->dur = 0.55f;
            break;
        case DRUM_CRASH:
            v->tone_amp = 0.0f;
            v->noise_amp = 0.7f;
            v->dur = 1.6f;
            break;
        default:
            v->tone_amp = 0.6f;
            v->noise_amp = 0.3f;
            v->dur = 0.3f;
            break;
    }
}

// ---------------------------------------------------------------- per-sample render

static float render_piano(SynthVoice *v, float dt) {
    float out = 0.0f;
    float decay = 0.0f;
    for (int i = 0; i < 6; i++) {
        float f = v->freq * v->partial_ratio[i];
        if (f > SYNR * 0.48f) continue;
        v->partial_phase[i] += 2.0f * (float)M_PI * f * dt;
        if (v->partial_phase[i] > 2.0f * (float)M_PI) v->partial_phase[i] -= 2.0f * (float)M_PI;
        float env = expf(-v->t * v->partial_decay[i]);
        out += sinf(v->partial_phase[i]) * v->partial_amp[i] * env;
    }
    // gentle attack to avoid a click, plus damper release near the end
    float attack = clampf(v->t * 300.0f, 0.0f, 1.0f);
    float release = clampf((v->dur - v->t) * 6.0f, 0.0f, 1.0f);
    (void)decay;
    return out * v->amp * attack * release;
}

static float render_guitar(SynthVoice *v, float dt) {
    (void)dt;
    if (v->kp_len < 2) return 0.0f;
    // Karplus-Strong: read the delay line, average with the previous sample, write back.
    float cur = v->kp_buf[v->kp_pos];
    float y = 0.5f * (cur + v->kp_prev) * 0.996f; // slight decay
    v->kp_prev = cur;
    v->kp_buf[v->kp_pos] = y;
    v->kp_pos++;
    if (v->kp_pos >= v->kp_len) v->kp_pos = 0;
    float attack = clampf(v->t * 400.0f, 0.0f, 1.0f);
    float release = clampf((v->dur - v->t) * 5.0f, 0.0f, 1.0f);
    return cur * v->amp * attack * release;
}

static float render_drum(SynthVoice *v, float dt) {
    float out = 0.0f;
    switch (v->drum_piece) {
        case DRUM_KICK: {
            // pitch drops quickly from ~150 Hz to ~48 Hz
            float f = 48.0f + 100.0f * expf(-v->t * 28.0f);
            v->tone_phase += 2.0f * (float)M_PI * f * dt;
            float env = expf(-v->t * 7.5f);
            out = sinf(v->tone_phase) * env;
            break;
        }
        case DRUM_SNARE: {
            v->tone_phase += 2.0f * (float)M_PI * 185.0f * dt;
            float tone = sinf(v->tone_phase) * expf(-v->t * 18.0f);
            float noise = white_noise() * expf(-v->t * 13.0f);
            out = tone * v->tone_amp + noise * v->noise_amp;
            break;
        }
        case DRUM_CLAP: {
            // a few staggered noise bursts give the "clap" shape
            float env = expf(-v->t * 16.0f);
            if (v->t > 0.012f) env += expf(-(v->t - 0.012f) * 22.0f) * 0.8f;
            if (v->t > 0.026f) env += expf(-(v->t - 0.026f) * 26.0f) * 0.7f;
            out = white_noise() * env * v->noise_amp;
            break;
        }
        case DRUM_HIHAT:
        case DRUM_HIHAT_OPEN: {
            float env = expf(-v->t * (v->drum_piece == DRUM_HIHAT_OPEN ? 7.0f : 42.0f));
            // high-passed noise: subtract a one-pole low-passed copy
            float n = white_noise();
            v->noise_lp = v->noise_lp * 0.6f + n * 0.4f;
            out = (n - v->noise_lp) * env * v->noise_amp;
            break;
        }
        case DRUM_TOM: {
            float f = 95.0f + 45.0f * expf(-v->t * 18.0f);
            v->tone_phase += 2.0f * (float)M_PI * f * dt;
            float env = expf(-v->t * 9.0f);
            out = sinf(v->tone_phase) * env * v->tone_amp + white_noise() * expf(-v->t * 40.0f) * v->noise_amp;
            break;
        }
        case DRUM_CRASH: {
            float n = white_noise();
            v->noise_lp = v->noise_lp * 0.75f + n * 0.25f;
            out = (n - v->noise_lp) * expf(-v->t * 2.6f) * v->noise_amp;
            break;
        }
        default:
            out = white_noise() * expf(-v->t * 20.0f) * v->noise_amp;
            break;
    }
    return out * v->amp;
}

// ---------------------------------------------------------------- public API

static void synth_init(void) {
    memset(&g_synth, 0, sizeof(g_synth));
    g_synth.master = 1.0f;
    g_synth.last_inst = INST_PIANO;
    for (int i = 0; i < 4; i++) g_synth.last_note[i] = -1;
    g_noise = 0x12345678u;
}

static void synth_set_master(float vol) {
    g_synth.master = clampf(vol, 0.0f, 2.0f);
}

// note_on(instrument, midi, velocity 0..1)
static void synth_note_on(int instrument, float midi, float vel) {
    Synth *s = &g_synth;
    SynthVoice *v = alloc_voice(s);
    if (!v) return;
    if (instrument == INST_PIANO) start_piano(s, v, midi, vel);
    else if (instrument == INST_GUITAR) start_guitar(s, v, midi, vel);
    else start_drum(s, v, (int)(midi < 0 ? DRUM_KICK : midi), vel);
    s->last_inst = instrument;
}

// note_off for a midi note (only affects sustained kinds; drums just decay)
static void synth_note_off(int instrument, float midi) {
    Synth *s = &g_synth;
    float target_freq = midi_to_freq(midi);
    for (int i = 0; i < MAX_VOICES; i++) {
        SynthVoice *v = &s->voices[i];
        if (!v->active) continue;
        if (v->kind == KIND_DRUM) continue;
        if (fabsf(v->freq - target_freq) < 0.5f) {
            // speed up the natural decay
            v->dur = v->t + 0.25f;
        }
    }
}

static void synth_all_off(void) {
    for (int i = 0; i < MAX_VOICES; i++) voice_kill(&g_synth.voices[i]);
}

// Renders n stereo float frames into out (interleaved L,R) at SYNR.
// Returns the number of active voices after rendering.
static int synth_render(float *out, int n) {
    Synth *s = &g_synth;
    const float dt = 1.0f / (float)SYNR;
    for (int i = 0; i < n; i++) {
        float mixed = 0.0f;
        for (int vi = 0; vi < MAX_VOICES; vi++) {
            SynthVoice *v = &s->voices[vi];
            if (!v->active) continue;
            float sample = 0.0f;
            switch (v->kind) {
                case KIND_PIANO: sample = render_piano(v, dt); break;
                case KIND_GUITAR: sample = render_guitar(v, dt); break;
                case KIND_DRUM: sample = render_drum(v, dt); break;
                default: break;
            }
            mixed += sample;
            v->t += dt;
            if (v->t >= v->dur) voice_kill(v);
        }
        mixed *= s->master;
        // gentle soft clip so a big chord doesn't hard-clip
        if (mixed > 0.85f) mixed = 0.85f + (mixed - 0.85f) * 0.3f;
        else if (mixed < -0.85f) mixed = -0.85f + (mixed + 0.85f) * 0.3f;
        if (mixed > 1.0f) mixed = 1.0f;
        if (mixed < -1.0f) mixed = -1.0f;
        out[i * 2] = mixed;
        out[i * 2 + 1] = mixed;
    }
    int active = 0;
    for (int vi = 0; vi < MAX_VOICES; vi++) if (s->voices[vi].active) active++;
    return active;
}

#endif
