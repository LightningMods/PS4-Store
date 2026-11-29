/*
 * Background music: an original, generative lo-fi loop synthesised on the fly.
 *
 *   pad     two detuned soft oscillators per chord tone, crossfading on chord changes
 *   keys    FM electric piano: a chord stab on each bar plus a wandering pentatonic melody, through a
 *           ping-pong delay
 *   bass    sine with a touch of second harmonic on the root, fifth and octave
 *   drums   soft kick, rim-like snare and quiet hats, swung; they drop out for a breakdown now and then
 *
 * An 8-bar progression in C (Fmaj7 Em7 Dm7 Cmaj7 Fmaj7 Em7 Am7 G7sus4) at 76 BPM. The melody is seeded per
 * bar so each phrase plays twice and then changes, which keeps it familiar without looping exactly.
 * Everything runs on the audio thread; the UI only flips `enabled`.
 */
#include "audio.h"
#include <math.h>
#include <string.h>
#if defined(__SSE__)
#include <xmmintrin.h>
#endif

#define SR ((float)AUDIO_RATE)
#define BPM 76.f
#define SWING 0.58f /* the first eighth of each beat takes 58% of it */
#define MASTER 0.78f
#define TABLE 4096
#define MAX_KEYS 12
#define DELAY_LEN (AUDIO_RATE * 2)

/* ------------------------------------------------------------------ helpers */

static float sine_tab[TABLE + 1];

static inline float fsin(float turns) {
    turns -= floorf(turns);
    float x = turns * TABLE;
    int i = (int)x;
    return sine_tab[i] + (sine_tab[i + 1] - sine_tab[i]) * (x - (float)i);
}

static inline float mtof(float m) {
    return 440.f * powf(2.f, (m - 69.f) / 12.f);
}

static uint32_t rng_state = 0x9e3779b9u;
static inline uint32_t xorshift(uint32_t* s) {
    uint32_t x = *s;
    x ^= x << 13, x ^= x >> 17, x ^= x << 5;
    return *s = x ? x : 0x1234567u;
}
static inline float frand(uint32_t* s) { /* 0..1 */
    return (xorshift(s) >> 8) * (1.f / 16777216.f);
}
static inline float noise(void) { /* -1..1 */
    return frand(&rng_state) * 2 - 1;
}

/* soft saturation that keeps peaks under 1 */
static inline float soft_clip(float x) {
    if (x > 3) return 1;
    if (x < -3) return -1;
    return x * (27 + x * x) / (27 + 9 * x * x);
}

/* ------------------------------------------------------------------ music */

static const struct {
    int root;
    int notes[4];
} PROG[8] = {
    {41, {53, 57, 60, 64}}, /* Fmaj7 */
    {40, {52, 55, 59, 62}}, /* Em7 */
    {38, {50, 53, 57, 60}}, /* Dm7 */
    {36, {48, 52, 55, 59}}, /* Cmaj7 */
    {41, {53, 57, 60, 64}}, /* Fmaj7 */
    {40, {52, 55, 59, 62}}, /* Em7 */
    {45, {57, 60, 64, 67}}, /* Am7 */
    {43, {55, 60, 62, 65}}, /* G7sus4 */
};
/* C major pentatonic, E4..A5: where the melody wanders */
static const int SCALE[] = {64, 67, 69, 72, 74, 76, 79, 81};
#define NSCALE ((int)(sizeof SCALE / sizeof SCALE[0]))
static const float MELODY_P[8] = {0.75f, 0.3f, 0.55f, 0.25f, 0.6f, 0.35f, 0.45f, 0.3f};

typedef struct {
    float ph[4][2], f[4], env, target;
} pad_t;

typedef struct {
    int on;
    float f, ph, t, vel, pan;
} key_t_;

static struct {
    volatile int enabled;
    float gain;
    /* clock */
    double pos, next_step;
    long step; /* eighths since the start */
    int bar;
    /* voices */
    pad_t pad[2];
    int pad_cur;
    key_t_ keys[MAX_KEYS];
    int next_key;
    float bass_f, bass_ph, bass_t, bass_vel;
    float kick_t, kick_ph, snare_t, snare_ph, hat_t, hat_vel;
    /* melody */
    int mel_idx;
    uint32_t bar_seed;
    /* filters and fx */
    float pad_lp_l, pad_lp_r, snare_bp_low, snare_bp_band, hat_lp, master_lp_l, master_lp_r, fb_lp_l, fb_lp_r;
    float delay_l[DELAY_LEN], delay_r[DELAY_LEN];
    int delay_w;
    float wobble_ph;
} S;

static float beat_seconds(void) {
    return 60.f / BPM;
}

static void play_key(float midi, float vel, float pan) {
    key_t_* k = &S.keys[S.next_key];
    S.next_key = (S.next_key + 1) % MAX_KEYS;
    k->on = 1;
    k->f = mtof(midi);
    k->ph = 0;
    k->t = 0;
    k->vel = vel;
    k->pan = pan;
}

static void set_chord(int c) {
    S.pad[S.pad_cur].target = 0; /* release the old chord */
    S.pad_cur ^= 1;
    pad_t* p = &S.pad[S.pad_cur];
    for (int i = 0; i < 4; i++) {
        p->f[i] = mtof((float)PROG[c].notes[i]);
        p->ph[i][0] = frand(&rng_state);
        p->ph[i][1] = frand(&rng_state);
    }
    p->env = 0;
    p->target = 1;
}

/* everything that happens on one swung eighth */
static void trigger_step(void) {
    int s = (int)(S.step % 8);
    if (s == 0) {
        S.bar = (int)(S.step / 8);
        /* each 2-bar phrase plays twice before the melody changes */
        S.bar_seed = (uint32_t)(S.bar % 8) * 7919u + (uint32_t)(S.bar / 16) * 104729u + 17u;
    }
    int chord = S.bar % 8;
    uint32_t seed = S.bar_seed + (uint32_t)s * 31u;
    xorshift(&seed);
    bool drums = S.bar >= 4 && S.bar % 32 < 28; /* 4-bar intro, then a breakdown every 32 bars */

    if (s == 0) {
        set_chord(chord);
        /* soft chord stab on the downbeat */
        for (int i = 1; i < 4; i++) play_key((float)PROG[chord].notes[i], 0.22f + 0.04f * i, (i - 2) * 0.25f);
    }

    /* bass: root on 1, sometimes on the & of 2, a fifth or octave on the & of 3 */
    float root = (float)PROG[chord].root;
    if (s == 0) S.bass_f = mtof(root), S.bass_t = 0, S.bass_vel = 0.95f;
    else if (s == 3 && frand(&seed) < 0.5f) S.bass_f = mtof(root), S.bass_t = 0, S.bass_vel = 0.55f;
    else if (s == 5 && frand(&seed) < 0.65f) S.bass_f = mtof(root + (frand(&seed) < 0.5f ? 7.f : 12.f)), S.bass_t = 0, S.bass_vel = 0.7f;

    /* melody: a random walk over the pentatonic scale, landing on a chord tone on the downbeat */
    if (frand(&seed) < MELODY_P[s] && S.bar >= 2) {
        if (s == 0) {
            /* the nearest scale note that is also in the chord */
            int best = -1, best_d = 99;
            for (int i = 0; i < NSCALE; i++)
                for (int n = 0; n < 4; n++) {
                    int d = i > S.mel_idx ? i - S.mel_idx : S.mel_idx - i;
                    if ((SCALE[i] - PROG[chord].notes[n]) % 12 == 0 && d < best_d) best = i, best_d = d;
                }
            if (best >= 0) S.mel_idx = best;
        } else {
            int d = (int)(frand(&seed) * 5) - 2;
            S.mel_idx += d ? d : 1;
            if (S.mel_idx < 0) S.mel_idx = 1;
            if (S.mel_idx >= NSCALE) S.mel_idx = NSCALE - 2;
        }
        float vel = (s % 2 ? 0.32f : 0.45f) + 0.2f * frand(&seed);
        play_key((float)SCALE[S.mel_idx], vel, frand(&seed) * 0.6f - 0.3f);
    }

    if (drums) {
        if (s == 0 || s == 5 || (s == 7 && frand(&seed) < 0.25f)) S.kick_t = 0, S.kick_ph = 0;
        if (s == 2 || s == 6) S.snare_t = 0;
        if (frand(&seed) > 0.08f) S.hat_t = 0, S.hat_vel = s % 2 ? 0.55f : 0.9f;
    }
}

static void advance_clock(void) {
    float beat = beat_seconds() * SR;
    S.next_step += (S.step % 2 == 0 ? SWING : 1 - SWING) * beat;
    S.step++;
}

void audio_init(void) {
    for (int i = 0; i <= TABLE; i++) sine_tab[i] = sinf(6.28318530718f * i / TABLE);
    memset(&S, 0, sizeof S);
    S.kick_t = S.snare_t = S.hat_t = S.bass_t = 99;
    S.mel_idx = 3;
}

void audio_set_enabled(bool on) {
    S.enabled = on;
}

bool audio_enabled(void) {
    return S.enabled != 0;
}

void audio_render(int16_t* out, int frames, void* user) {
    (void)user;
#if defined(__SSE__)
    _mm_setcsr(_mm_getcsr() | 0x8040); /* flush denormals to zero: decaying filters would otherwise crawl */
#endif
    const float dt = 1.f / SR, target = S.enabled ? 1.f : 0.f, fade = 1.f / (1.6f * SR);
    if (S.gain < 1e-4f && !S.enabled) {
        /* muted: silence, and the song pauses where it was */
        S.gain = 0;
        memset(out, 0, (size_t)frames * 2 * sizeof *out);
        return;
    }
    const float beat = beat_seconds();
    const int tap_l = (int)(beat * 0.75f * SR), tap_r = (int)(beat * 1.0f * SR);
    const float pad_a = 1 - expf(-dt / 0.9f), pad_r = 1 - expf(-dt / 1.1f);
    const float lp_pad = 1 - expf(-6.2831853f * 1100.f * dt), lp_master = 1 - expf(-6.2831853f * 7500.f * dt);
    const float lp_fb = 1 - expf(-6.2831853f * 2600.f * dt), lp_hat = 1 - expf(-6.2831853f * 6500.f * dt);
    const float bp_f = 2 * sinf(3.14159265f * 1800.f * dt);

    for (int n = 0; n < frames; n++) {
        while (S.pos >= S.next_step) trigger_step(), advance_clock();
        S.pos += 1;
        S.gain += (target - S.gain) * fade * 2.5f;
        S.wobble_ph += 0.45f * dt;
        float wobble = 1 + 0.0022f * fsin(S.wobble_ph); /* a little tape flutter */

        /* pad */
        float pl = 0, pr = 0;
        for (int p = 0; p < 2; p++) {
            pad_t* v = &S.pad[p];
            v->env += (v->target - v->env) * (v->target > v->env ? pad_a : pad_r);
            if (v->env < 1e-4f) continue;
            for (int i = 0; i < 4; i++) {
                float a = v->ph[i][0], b = v->ph[i][1];
                float sa = fsin(a) + 0.12f * fsin(a * 3), sb = fsin(b) + 0.12f * fsin(b * 3);
                pl += (sa * 0.75f + sb * 0.25f) * v->env;
                pr += (sa * 0.25f + sb * 0.75f) * v->env;
                v->ph[i][0] = a + v->f[i] * 0.9977f * wobble * dt; /* +-4 cents */
                v->ph[i][1] = b + v->f[i] * 1.0023f * wobble * dt;
                if (v->ph[i][0] > 64) v->ph[i][0] -= 64;
                if (v->ph[i][1] > 64) v->ph[i][1] -= 64;
            }
        }
        S.pad_lp_l += (pl - S.pad_lp_l) * lp_pad;
        S.pad_lp_r += (pr - S.pad_lp_r) * lp_pad;
        float l = S.pad_lp_l * 0.045f, r = S.pad_lp_r * 0.045f;

        /* electric piano */
        float kl = 0, kr = 0;
        for (int i = 0; i < MAX_KEYS; i++) {
            key_t_* k = &S.keys[i];
            if (!k->on) continue;
            float t = k->t;
            float amp = k->vel * (1 - expf(-t / 0.004f)) * expf(-t / 0.95f);
            float index = 0.18f + 1.1f * expf(-t / 0.22f) * k->vel;
            float v = fsin(k->ph + index * 0.159f * fsin(k->ph)) * amp;
            v += 0.06f * fsin(k->ph * 2) * amp * expf(-t / 0.3f);
            kl += v * (1 - k->pan);
            kr += v * (1 + k->pan);
            k->ph += k->f * wobble * dt;
            if (k->ph > 64) k->ph -= 64;
            k->t += dt;
            if (k->t > 4.5f) k->on = 0;
        }
        kl *= 0.16f, kr *= 0.16f;
        /* ping-pong-ish delay on the keys, darker with each repeat */
        int il = (S.delay_w - tap_l + DELAY_LEN) % DELAY_LEN, ir = (S.delay_w - tap_r + DELAY_LEN) % DELAY_LEN;
        float dl = S.delay_l[il], dr = S.delay_r[ir];
        S.fb_lp_l += (dr - S.fb_lp_l) * lp_fb; /* cross-feed: left repeats feed the right and back */
        S.fb_lp_r += (dl - S.fb_lp_r) * lp_fb;
        S.delay_l[S.delay_w] = kl + S.fb_lp_l * 0.34f;
        S.delay_r[S.delay_w] = kr + S.fb_lp_r * 0.34f;
        S.delay_w = (S.delay_w + 1) % DELAY_LEN;
        l += kl + dl * 0.3f;
        r += kr + dr * 0.3f;

        /* bass */
        if (S.bass_t < 3) {
            float t = S.bass_t;
            float amp = S.bass_vel * (1 - expf(-t / 0.006f)) * expf(-t / 0.6f);
            float v = (fsin(S.bass_ph) + 0.22f * fsin(S.bass_ph * 2)) * amp * 0.24f;
            l += v, r += v;
            S.bass_ph += S.bass_f * dt;
            if (S.bass_ph > 64) S.bass_ph -= 64;
            S.bass_t += dt;
        }

        /* drums */
        if (S.kick_t < 0.6f) {
            float t = S.kick_t;
            float v = fsin(S.kick_ph) * expf(-t / 0.15f) * 0.3f;
            S.kick_ph += (46.f + 90.f * expf(-t / 0.032f)) * dt;
            l += v, r += v;
            S.kick_t += dt;
        }
        float nz = noise();
        if (S.snare_t < 0.4f) {
            float t = S.snare_t;
            /* Chamberlin band-pass around 1.8 kHz on the noise, plus a short body tone */
            S.snare_bp_low += bp_f * S.snare_bp_band;
            float high = nz - S.snare_bp_low - S.snare_bp_band;
            S.snare_bp_band += bp_f * high;
            float v = S.snare_bp_band * 0.55f * expf(-t / 0.1f) + fsin(S.snare_ph) * 0.35f * expf(-t / 0.045f);
            S.snare_ph += 185.f * dt;
            v *= 0.1f;
            l += v * 0.9f, r += v * 1.1f;
            S.snare_t += dt;
        }
        S.hat_lp += (nz - S.hat_lp) * lp_hat;
        if (S.hat_t < 0.15f) {
            float v = (nz - S.hat_lp) * expf(-S.hat_t / 0.026f) * S.hat_vel * 0.035f;
            l += v * 0.7f, r += v * 1.3f;
            S.hat_t += dt;
        }

        /* master: a gentle low-pass for the lo-fi feel, the fade, then soft clipping */
        S.master_lp_l += (l - S.master_lp_l) * lp_master;
        S.master_lp_r += (r - S.master_lp_r) * lp_master;
        float g = S.gain * MASTER;
        out[n * 2] = (int16_t)(soft_clip(S.master_lp_l * g) * 32000.f);
        out[n * 2 + 1] = (int16_t)(soft_clip(S.master_lp_r * g) * 32000.f);
    }
}
