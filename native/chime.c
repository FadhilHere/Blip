// Short sounds for when the sign can't be seen: a game in exclusive fullscreen owns the whole screen.
// chime_erase in engine.c takes them out of the recording again.
#define WIN32_LEAN_AND_MEAN
#include <math.h>
#include <string.h>
#include "internal.h"
#include <mmsystem.h>

#define LENGTH CHIME

volatile int64_t chime_at;
const int16_t *volatile chime_samples;

typedef struct { uint8_t header[44]; int16_t samples[LENGTH]; } Wave;

static void note(Wave *w, float start, float pitch, float volume) {
    int from = (int)(start * RATE);
    for (int i = from; i < LENGTH; i++) {
        float t = (float)(i - from) / RATE, left = (float)(LENGTH - i) / RATE;
        float shape = min(t / 0.004f, 1) * expf(-t * 22) * min(left / 0.02f, 1); // no clicks at either end
        w->samples[i] += (int16_t)(32767 * volume * shape * (sinf(6.2831853f * pitch * t) + 0.25f * sinf(12.566371f * pitch * t)));
    }
}

void chime(uint32_t sign) {
    static Wave waves[5];
    static uint32_t made[5];
    if (sign < BC_SIGN_READY || sign > BC_SIGN_FAILED || sign == BC_SIGN_SAVING) return;
    if (chime_at) return; // one at a time, or the first would stay in the recording
    Wave *w = &waves[sign];
    if (!cfg.chime_volume) return;
    if (made[sign] != cfg.chime_volume) {
        PlaySoundW(NULL, NULL, 0); // it may still read the old one
        made[sign] = cfg.chime_volume;
        memset(w, 0, sizeof *w);
        float v = (float)cfg.chime_volume / 100;
        uint32_t data = sizeof w->samples, riff = data + 36, fmt = 16, rate = RATE, bytes = RATE * 2;
        uint16_t pcm = 1, channels = 1, block = 2, bits = 16;
        memcpy(w->header, "RIFF....WAVEfmt ", 16);
        memcpy(w->header + 4, &riff, 4);
        memcpy(w->header + 16, &fmt, 4);
        memcpy(w->header + 20, &pcm, 2);
        memcpy(w->header + 22, &channels, 2);
        memcpy(w->header + 24, &rate, 4);
        memcpy(w->header + 28, &bytes, 4);
        memcpy(w->header + 32, &block, 2);
        memcpy(w->header + 34, &bits, 2);
        memcpy(w->header + 36, "data", 4);
        memcpy(w->header + 40, &data, 4);
        if (sign == BC_SIGN_READY) note(w, 0, 660, 0.12f * v);
        if (sign == BC_SIGN_SAVED) { note(w, 0, 880, 0.2f * v); note(w, 0.08f, 1318.5f, 0.2f * v); }
        if (sign == BC_SIGN_FAILED) { note(w, 0, 330, 0.25f * v); note(w, 0.1f, 220, 0.25f * v); }
    }
    chime_samples = w->samples;
    chime_at = now() / 1250 * 6;
    PlaySoundW((LPCWSTR)w, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// In the app, where the user chooses how loud it is.
void bc_chime_try(uint32_t volume) {
    cfg.chime_volume = volume;
    chime(BC_SIGN_SAVED);
    chime_at = 0; // nothing is recorded here
}
