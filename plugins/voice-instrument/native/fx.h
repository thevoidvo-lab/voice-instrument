// Voice Instrument — space/mic model.
//
// Makes the generated notes sound like they're played *somewhere* rather than dry in
// your head:
//   • distance 0..1  — far away = quieter, muffled (air absorption), more reverb
//   • room     0..1  — amount of room reflections (Schroeder reverb)
//   • mic      0..1  — how much the signal goes through a "mic" (band-limit, compression,
//                       light saturation and a whisper of noise floor)
//
// The default (distance 0, room 0, mic 0) is clean and dry. Raising distance with a
// little room gives the "someone is actually playing in the room" feel.

#ifndef VOICE_INSTRUMENT_FX_H
#define VOICE_INSTRUMENT_FX_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#define FX_RATE 48000

typedef struct {
    float distance; // 0..1
    float room;     // 0..1
    float mic;      // 0..1
    float volume;   // 0..2 master gain

    // distance low-pass state (one-pole per channel)
    float lp_l, lp_r;
    // distance high-pass state (one-pole HP to remove rumble when far)
    float hp_l, hp_r;
    float hp_prev_l, hp_prev_r;

    // Schroeder reverb: 4 parallel combs + 2 series allpasses (stereo-ish)
    float comb[4][2048];
    int comb_idx[4];
    int comb_len[4];
    float allp_l[2][512];
    float allp_r[2][512];
    int allp_idx[2];
    int allp_len[2];

    // mic: band-pass biquad state (2 sections per channel) — store transposed DF2
    float bp_z1_l[2], bp_z2_l[2], bp_z1_r[2], bp_z2_r[2];
    // mic: compressor envelope
    float comp_env;
    // mic: noise floor state (slow low-passed noise)
    float noise_lp;
    uint32_t noise_seed;
    // mic: saturation DC blocker
    float dc_l, dc_r;
    float dcprev_l, dcprev_r;
} FxState;

static FxState g_fx;

// Biquad coefficients (set by fx_set_params)
static float g_bp_b0, g_bp_b1, g_bp_b2, g_bp_a1, g_bp_a2;

static void fx_set_bandpass(float lo, float hi) {
    // two cascaded one-pole-ish sections approximated as RBJ bandpass with centre sqrt(lo*hi)
    float f0 = sqrtf(lo * hi);
    float q = f0 / (hi - lo + 1e-3f);
    if (q < 0.5f) q = 0.5f;
    if (q > 4.0f) q = 4.0f;
    float w0 = 2.0f * (float)M_PI * f0 / (float)FX_RATE;
    float alpha = sinf(w0) / (2.0f * q);
    float a0 = 1.0f + alpha;
    g_bp_b0 = alpha / a0;
    g_bp_b1 = 0.0f;
    g_bp_b2 = -alpha / a0;
    g_bp_a1 = (-2.0f * cosf(w0)) / a0;
    g_bp_a2 = (1.0f - alpha) / a0;
}

static void fx_init(void) {
    memset(&g_fx, 0, sizeof(g_fx));
    g_fx.volume = 1.0f;
    // classic Schroeder lengths (samples @ 48k)
    g_fx.comb_len[0] = 1557;
    g_fx.comb_len[1] = 1617;
    g_fx.comb_len[2] = 1491;
    g_fx.comb_len[3] = 1422;
    g_fx.allp_len[0] = 225;
    g_fx.allp_len[1] = 556;
    g_fx.noise_seed = 0x9E3779B9u;
    fx_set_bandpass(280.0f, 7200.0f);
}

static void fx_reset(void) {
    float vol = g_fx.volume;
    float d = g_fx.distance, r = g_fx.room, m = g_fx.mic;
    memset(&g_fx, 0, sizeof(g_fx));
    g_fx.volume = vol;
    g_fx.distance = d;
    g_fx.room = r;
    g_fx.mic = m;
    g_fx.comb_len[0] = 1557;
    g_fx.comb_len[1] = 1617;
    g_fx.comb_len[2] = 1491;
    g_fx.comb_len[3] = 1422;
    g_fx.allp_len[0] = 225;
    g_fx.allp_len[1] = 556;
    g_fx.noise_seed = 0x9E3779B9u;
    fx_set_bandpass(280.0f, 7200.0f);
}

static inline float clampfx(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void fx_set_params(float distance, float room, float mic, float volume) {
    g_fx.distance = clampfx(distance, 0.0f, 1.0f);
    g_fx.room = clampfx(room, 0.0f, 1.0f);
    g_fx.mic = clampfx(mic, 0.0f, 1.0f);
    g_fx.volume = clampfx(volume, 0.0f, 2.0f);
}

static inline float fx_noise(void) {
    g_fx.noise_seed = g_fx.noise_seed * 1664525u + 1013904223u;
    return ((float)(int32_t)g_fx.noise_seed) / 2147483648.0f;
}

// Processes `frames` stereo frames in place (interleaved L,R). Mono signals can be fed
// with L == R.
static void fx_process(float *buf, int frames) {
    FxState *f = &g_fx;
    if (!buf || frames <= 0) return;

    // Distance: cutoff from 18 kHz (near) down to 1.6 kHz (far), air absorption curve.
    float d = f->distance;
    float cut = 18000.0f * powf(0.09f, d); // 18000 → 1620 Hz
    float a_lp = 1.0f - expf(-2.0f * (float)M_PI * cut / (float)FX_RATE);
    float near_gain = 1.0f - 0.62f * d; // far sounds quieter
    float hp_cut = 15.0f + 130.0f * d;  // far loses low rumble too
    float a_hp = 1.0f - expf(-2.0f * (float)M_PI * hp_cut / (float)FX_RATE);

    // Reverb wet: room sets the base, distance adds some reflections.
    float wet = clampfx(f->room * 0.55f + d * 0.35f * (0.35f + f->room), 0.0f, 0.85f);
    float feedback = 0.55f + f->room * 0.32f; // 0.55..0.87

    // Mic path: mix in after the dry/room signal. Band-limited + compressed + a bit of grit.
    float mic = f->mic;
    float vol = f->volume;

    for (int i = 0; i < frames; i++) {
        float l = buf[i * 2];
        float r = buf[i * 2 + 1];

        // --- distance: low-pass + high-pass + gain
        f->lp_l += a_lp * (l - f->lp_l);
        f->lp_r += a_lp * (r - f->lp_r);
        l = f->lp_l;
        r = f->lp_r;
        f->hp_l += a_hp * (f->hp_prev_l - f->hp_l);
        f->hp_r += a_hp * (f->hp_prev_r - f->hp_r);
        f->hp_prev_l = l;
        f->hp_prev_r = r;
        l = l - f->hp_l;
        r = r - f->hp_r;
        l *= near_gain;
        r *= near_gain;

        // --- reverb
        float dry_l = l, dry_r = r;
        if (wet > 0.0001f) {
            float send = (l + r) * 0.5f * 0.5f;
            float comb_sum = 0.0f;
            for (int c = 0; c < 4; c++) {
                int idx = f->comb_idx[c];
                float y = f->comb[c][idx];
                f->comb[c][idx] = send + y * feedback;
                idx++;
                if (idx >= f->comb_len[c]) idx = 0;
                f->comb_idx[c] = idx;
                comb_sum += y;
            }
            comb_sum *= 0.25f;
            float al = comb_sum, ar = comb_sum;
            for (int a = 0; a < 2; a++) {
                int ia = f->allp_idx[a];
                float yl = f->allp_l[a][ia];
                float yr = f->allp_r[a][ia];
                f->allp_l[a][ia] = al + yl * 0.5f;
                f->allp_r[a][ia] = ar + yr * 0.5f;
                ia++;
                if (ia >= f->allp_len[a]) ia = 0;
                f->allp_idx[a] = ia;
                al = yl - al * 0.5f;
                ar = yr - ar * 0.5f;
            }
            l = dry_l * (1.0f - wet * 0.35f) + al * wet;
            r = dry_r * (1.0f - wet * 0.35f) + ar * wet;
        }

        // --- mic path
        if (mic > 0.0001f) {
            float ml = l, mr = r;
            // biquad band-pass (two sections per channel for a steeper "mic" band)
            for (int s = 0; s < 2; s++) {
                float x = ml;
                float y = g_bp_b0 * x + f->bp_z1_l[s];
                f->bp_z1_l[s] = g_bp_b1 * x - g_bp_a1 * y + f->bp_z2_l[s];
                f->bp_z2_l[s] = g_bp_b2 * x - g_bp_a2 * y;
                ml = y;

                x = mr;
                y = g_bp_b0 * x + f->bp_z1_r[s];
                f->bp_z1_r[s] = g_bp_b1 * x - g_bp_a1 * y + f->bp_z2_r[s];
                f->bp_z2_r[s] = g_bp_b2 * x - g_bp_a2 * y;
                mr = y;
            }
            // light compression: envelope follower with fast attack / slow release
            float env_in = (fabsf(ml) + fabsf(mr)) * 0.5f;
            float coef = env_in > f->comp_env ? 0.05f : 0.0008f;
            f->comp_env += coef * (env_in - f->comp_env);
            float gain = 1.0f / (1.0f + f->comp_env * 1.2f);
            ml *= gain * 1.35f;
            mr *= gain * 1.35f;
            // soft saturation
            ml = tanhf(ml * 1.1f);
            mr = tanhf(mr * 1.1f);
            // tiny room noise floor
            f->noise_lp += 0.01f * (fx_noise() - f->noise_lp);
            ml += f->noise_lp * 0.015f;
            mr += f->noise_lp * 0.015f;
            // DC blocker
            float dl = ml - f->dcprev_l + 0.995f * f->dc_l;
            float dr = mr - f->dcprev_r + 0.995f * f->dc_r;
            f->dcprev_l = ml;
            f->dcprev_r = mr;
            f->dc_l = dl;
            f->dc_r = dr;
            ml = dl;
            mr = dr;

            l = l * (1.0f - mic) + ml * mic * 1.6f;
            r = r * (1.0f - mic) + mr * mic * 1.6f;
        }

        l *= vol;
        r *= vol;
        if (l > 1.0f) l = 1.0f;
        if (l < -1.0f) l = -1.0f;
        if (r > 1.0f) r = 1.0f;
        if (r < -1.0f) r = -1.0f;
        buf[i * 2] = l;
        buf[i * 2 + 1] = r;
    }
}

#endif
