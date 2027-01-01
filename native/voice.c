// Listens to the microphone: loud enough -> is it speech -> what was said. Each step only runs when the one before it
// says so. What the words mean is decided in Blood.
#define WIN32_LEAN_AND_MEAN
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "internal.h"
#include "bloodvoice.h"

#define STEP 512            // samples at 16 kHz the speech detector wants, 32 ms
#define STEP48 (STEP * 3)
#define TAPS 48
#define MOST (16000 * 5)    // the longest piece that is recognized at once

static BvEngine *engine;
static SRWLOCK engine_lock = SRWLOCK_INIT;
static HANDLE thread;
static float taps[TAPS];

typedef struct { int64_t from, to; char text[256]; } Heard;
static SRWLOCK heard_lock = SRWLOCK_INIT;
static Heard heard[8];
static uint32_t heard_first, heard_count;
static Heard current; // what Blood is looking at

// 48 kHz to 16 kHz. Reads a few frames before `at` for the filter.
static void read16(int source, int64_t at, int samples, float *out) {
    float in[TAPS + STEP48];
    while (samples > 0) {
        int n = min(samples, STEP);
        sound_get(source, at - TAPS, TAPS + n * 3, in);
        for (int i = 0; i < n; i++) {
            const float *s = in + i * 3;
            float sum = 0;
            for (int k = 0; k < TAPS; k++) sum += s[k] * taps[k];
            out[i] = sum;
        }
        out += n;
        at += n * 3;
        samples -= n;
    }
}

static int recognize(int source, int64_t from, int64_t to, char *out, int size) {
    static float pcm[MOST]; // guarded by the lock
    int samples = (int)min((to - from) / 3, MOST);
    AcquireSRWLockExclusive(&engine_lock);
    read16(source, to - (int64_t)samples * 3, samples, pcm);
    int length = engine ? bv_transcribe(engine, pcm, samples, out, size) : -1;
    ReleaseSRWLockExclusive(&engine_lock);
    if (length < 0) out[0] = 0;
    return length;
}

static void piece(int64_t from, int64_t to) {
    Heard h = {.from = from, .to = to};
    if (to - from < RATE / 3 || recognize(FROM_MIC, from, to, h.text, sizeof h.text) <= 0) return;
    AcquireSRWLockExclusive(&heard_lock);
    if (heard_count < 8) heard[(heard_first + heard_count++) % 8] = h;
    ReleaseSRWLockExclusive(&heard_lock);
    tell(BC_EVENT_HEARD);
}

static DWORD WINAPI voice_main(void *unused) {
    (void)unused;
    // Keeps to the efficient cores, away from the game.
    THREAD_POWER_THROTTLING_STATE eco = {THREAD_POWER_THROTTLING_CURRENT_VERSION, THREAD_POWER_THROTTLING_EXECUTION_SPEED,
                                         THREAD_POWER_THROTTLING_EXECUTION_SPEED};
    SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &eco, sizeof eco);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    int64_t at = sound_next(FROM_MIC);   // the next frame to look at
    float floor = 0.003f;                // how loud the room is
    int open = 0;                        // steps the gate stays open
    int64_t start = 0, voiced = 0;       // of the speech going on; `start` is 0 in between
    while (WaitForSingleObject(stop_event, 100) == WAIT_TIMEOUT) {
        int64_t end = sound_next(FROM_MIC);
        if (end - at > 10 * RATE || end < at) { // sleep, or a model that could not keep up
            at = end;
            start = 0;
            open = 0;
        }
        for (; at + STEP48 <= end; at += STEP48) {
            float raw[STEP48], pcm[STEP], power = 0;
            sound_get(FROM_MIC, at, STEP48, raw);
            for (int i = 0; i < STEP48; i++) power += raw[i] * raw[i];
            float loud = sqrtf(power / STEP48);
            floor += (loud - floor) * (loud < floor ? 0.1f : 0.002f);
            floor = max(floor, 0.0002f);
            if (loud > floor * 2 && loud > 0.001f) {
                if (!open && !start) {
                    // The beginning of a word is quiet, so the detector starts a little earlier.
                    AcquireSRWLockExclusive(&engine_lock);
                    bv_vad_reset(engine);
                    for (int i = 6; i > 0; i--) {
                        read16(FROM_MIC, at - (int64_t)i * STEP48, STEP, pcm);
                        bv_vad(engine, pcm);
                    }
                    ReleaseSRWLockExclusive(&engine_lock);
                }
                open = 15;
            }
            if (!open && !start) continue;
            if (open) open--;
            read16(FROM_MIC, at, STEP, pcm);
            AcquireSRWLockExclusive(&engine_lock);
            float speech = bv_vad(engine, pcm);
            ReleaseSRWLockExclusive(&engine_lock);
            int64_t after = at + STEP48;
            if (speech > (start ? 0.35f : 0.5f)) {
                if (!start) start = at - RATE / 4;
                voiced = after;
            }
            if (!start) continue;
            if (after - voiced > RATE * 3 / 10) {
                piece(start, voiced + RATE / 10);
                heap_rest();
                start = 0;
            } else if (after - start > RATE * 32 / 10) {
                // Someone who never pauses: look at 3.2 seconds, and keep enough that no phrase falls between two pieces.
                piece(start, after);
                start = after - RATE * 13 / 10;
            }
        }
    }
    return 0;
}

int32_t bc_heard(uint8_t *out, size_t size) {
    AcquireSRWLockExclusive(&heard_lock);
    BOOL any = heard_count > 0;
    if (any) {
        current = heard[heard_first];
        heard_first = (heard_first + 1) % 8;
        heard_count--;
    }
    ReleaseSRWLockExclusive(&heard_lock);
    if (!any) return 0;
    size_t n = min(strlen(current.text), size);
    memcpy(out, current.text, n);
    return (int32_t)n;
}

// What the PC itself played while the last words were said, to tell a friend on the speakers from the user.
int32_t bc_heard_from_pc(uint8_t *out, size_t size) {
    static float sound[RATE / 10];
    int64_t from = current.from - RATE / 4, to = min(current.to + RATE / 4, sound_next(FROM_PC));
    double power = 0;
    for (int64_t at = from; at + RATE / 10 <= to; at += RATE / 10) {
        sound_get(FROM_PC, at, RATE / 10, sound);
        for (int i = 0; i < RATE / 10; i++) power += sound[i] * sound[i];
    }
    if (to <= from || power / (double)(to - from) < 1e-7) return 0; // -70 dB: silence says nothing
    char text[256];
    int n = recognize(FROM_PC, from, to, text, sizeof text);
    if (n <= 0) return 0;
    n = (int)min((size_t)n, size);
    memcpy(out, text, n);
    return n;
}

char phrase[128] = "clip that";
void bc_phrase(const char *text) { strncpy_s(phrase, sizeof phrase, text, _TRUNCATE); }
BOOL voice_on(void) { return thread != NULL; }

BOOL voice_open(void) {
    char folder[1024], asr[1100], vad[1100], error[256] = "";
    wchar_t wide[1024];
    GetModuleFileNameW(NULL, wide, 1024);
    wchar_t *slash = wcsrchr(wide, L'\\');
    if (slash) *slash = 0;
    if (!WideCharToMultiByte(CP_UTF8, 0, wide, -1, folder, sizeof folder, NULL, NULL)) return FALSE;
    snprintf(asr, sizeof asr, "%s\\voice\\en.tzf", folder);
    snprintf(vad, sizeof vad, "%s\\voice\\silero_vad.onnx", folder);
    int64_t began = now();
    engine = bv_open(asr, vad, phrase, error, sizeof error);
    if (!engine) {
        logf_("Voice is off: %s", error);
        return FALSE;
    }
    // Low pass at 7 kHz, a windowed sinc.
    float sum = 0;
    for (int k = 0; k < TAPS; k++) {
        float x = k - (TAPS - 1) / 2.0f, f = 2 * 7000.0f / RATE;
        taps[k] = sinf(3.14159265f * f * x) / (3.14159265f * x) * (0.54f - 0.46f * cosf(2 * 3.14159265f * k / (TAPS - 1)));
        sum += taps[k];
    }
    for (int k = 0; k < TAPS; k++) taps[k] /= sum;
    thread = CreateThread(NULL, 0, voice_main, NULL, 0, NULL);
    logf_("Voice is on. The model took %lld ms to load.", (now() - began) / 10000);
    return thread != NULL;
}

void voice_close(void) {
    if (thread) WaitForSingleObject(thread, 5000);
    AcquireSRWLockExclusive(&engine_lock);
    if (engine) bv_close(engine);
    engine = NULL;
    ReleaseSRWLockExclusive(&engine_lock);
}
