// Takes hum, hiss and fans out of the microphone. Runs only while a file is written.
// What is there in the quietest quarter of a clip is noise; each frequency is turned down by how little it stands out.
#define WIN32_LEAN_AND_MEAN
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"

#define SIZE 1024
#define HOP (SIZE / 2)
#define BINS (HOP + 1)
#define LOOKS 256       // places in the clip the noise is measured at
#define LEAST 0.063f    // -24 dB: a little noise left sounds more natural than none

struct Cleaner {
    int64_t at;             // the frame the next window starts at
    BOOL learned;           // else the sound goes through as it is
    int ready, taken;       // finished frames in `out`, and how many of them were given away
    float window[SIZE], turn_re[HOP], turn_im[HOP], noise[BINS], before[BINS], tail[HOP], out[HOP];
    float re[SIZE], im[SIZE];
};

static void fft(Cleaner *c, float *re, float *im) {
    for (int i = 1, j = 0; i < SIZE; i++) {
        int bit = SIZE >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int half = 1; half < SIZE; half *= 2) {
        int step = HOP / half;
        for (int i = 0; i < SIZE; i += half * 2) {
            for (int k = 0; k < half; k++) {
                int a = i + k, b = a + half;
                float x = re[b] * c->turn_re[k * step] - im[b] * c->turn_im[k * step];
                float y = re[b] * c->turn_im[k * step] + im[b] * c->turn_re[k * step];
                re[b] = re[a] - x; im[b] = im[a] - y;
                re[a] += x; im[a] += y;
            }
        }
    }
}

static void look(Cleaner *c, int64_t at) {
    sound_get(FROM_MIC, at, SIZE, c->re);
    for (int i = 0; i < SIZE; i++) c->re[i] *= c->window[i];
    memset(c->im, 0, sizeof c->im);
    fft(c, c->re, c->im);
}

static int order(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

// For the sound from this frame on.
Cleaner *clean_open(int64_t at) {
    Cleaner *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    for (int i = 0; i < SIZE; i++) c->window[i] = sinf(3.14159265f * ((float)i + 0.5f) / SIZE);
    for (int i = 0; i < HOP; i++) {
        c->turn_re[i] = cosf(6.2831853f * (float)i / SIZE);
        c->turn_im[i] = -sinf(6.2831853f * (float)i / SIZE);
    }
    c->at = at - HOP; // the first half window only fills the tail
    return c;
}

// Learns the noise from the sound between two frames. FALSE if there is too little of it; then all stays as it was.
BOOL clean_learn(Cleaner *c, int64_t from, int64_t to) {
    float *seen = malloc(LOOKS * BINS * sizeof(float));
    int count = 0;
    BOOL good = FALSE;
    if (!c || !seen || to - from < SIZE * 20) goto done;
    for (int i = 0; i < LOOKS; i++) {
        look(c, from + (to - from - SIZE) * i / LOOKS);
        float all = 0;
        for (int b = 0; b < BINS; b++) all += seen[b * LOOKS + count] = c->re[b] * c->re[b] + c->im[b] * c->im[b];
        if (all > 1e-9f) count++; // a muted or unplugged microphone says nothing about noise
    }
    if (count < 40) goto done;
    for (int b = 0; b < BINS; b++) {
        qsort(seen + b * LOOKS, (size_t)count, sizeof(float), order);
        // From the quietest looks to the average. Hiss varies a lot (a tenth of the looks is below 0.105 of its average, a
        // quarter below 0.288), hum hardly at all, and taking hum for hiss would eat the voice around it.
        float tenth = seen[b * LOOKS + count / 10] + 1e-12f, quarter = seen[b * LOOKS + count / 4] + 1e-12f;
        float varies = min((quarter / tenth - 1) / 1.73f, 1);
        c->noise[b] = quarter * (1 + 2.47f * varies);
    }
    c->learned = good = TRUE;
done:
    free(seen);
    return good;
}

void clean_close(Cleaner *c) { free(c); }

static void clean_step(Cleaner *c) {
    look(c, c->at);
    for (int b = 0; c->learned && b < BINS; b++) {
        // Ephraim and Malah: following how much stood out a moment ago keeps the rest from twittering.
        float power = c->re[b] * c->re[b] + c->im[b] * c->im[b], now_ = power / c->noise[b];
        float stands = 0.9f * c->before[b] + 0.1f * max(now_ - 1, 0);
        float gain = stands / (1 + stands);
        // Once more with the first answer, or the beginning of each word would be a window late (Plapous).
        stands = gain * gain * now_;
        gain = max(stands / (1 + stands), LEAST);
        c->before[b] = gain * gain * now_;
        c->re[b] *= gain;
        c->im[b] *= gain;
        if (b && b < HOP) {
            c->re[SIZE - b] = c->re[b];
            c->im[SIZE - b] = -c->im[b];
        }
    }
    for (int i = 0; i < SIZE; i++) c->im[i] = -c->im[i]; // backwards with the same transform
    fft(c, c->re, c->im);
    for (int i = 0; i < HOP; i++) {
        c->out[i] = c->tail[i] + c->re[i] * c->window[i] / SIZE;
        c->tail[i] = c->re[i + HOP] * c->window[i + HOP] / SIZE;
    }
    c->at += HOP;
    c->ready = HOP;
    c->taken = 0;
}

// The next frames, in order from where it was opened.
void clean_next(Cleaner *c, float *out, int frames) {
    if (!c->ready) {
        clean_step(c);
        c->taken = HOP;
    }
    while (frames > 0) {
        if (c->taken == c->ready) clean_step(c);
        int n = min(frames, c->ready - c->taken);
        memcpy(out, c->out + c->taken, (size_t)n * sizeof(float));
        out += n;
        c->taken += n;
        frames -= n;
    }
}
