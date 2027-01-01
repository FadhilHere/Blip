// Tests native/clips.c. Give it copies of clips only.
//   cliptest facts <clip>...                     what bc_clip_facts says
//   cliptest cut <clip> <from ms> <to ms> <new>
//   cliptest shrink <clip> <from ms> <to ms> <max bytes> <new>
//   cliptest reframe <clip> <from ms> <to ms> <fill|blur|split> <width> <height> <new>
//   cliptest remix <clip> <game> <chat> <mic>    percent; changes the clip
//   cliptest cancel <clip> <max bytes, 0 cuts> <new>    stops after 300 ms
//   cliptest same <clip> <from ms> <cut>         is the cut clip the right part of the clip? Decodes both.
//   cliptest times <clip>                        first time stamps from Media Foundation
//   cliptest fuzz <clip> <count> <scratch file>  damages the boxes at random
//   cliptest copy|recycle|reveal <file>
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "../native/clips.h"

static BOOL silent;

void logf_(const char *format, ...) {
    if (silent) return;
    va_list list;
    va_start(list, format);
    printf("log: ");
    vprintf(format, list);
    puts("");
    va_end(list);
}

int64_t now(void) {
    LARGE_INTEGER t, rate;
    QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&t);
    return (int64_t)((double)t.QuadPart / (double)rate.QuadPart * 1e7);
}

static uint32_t wait_job(BOOL show) {
    int64_t began = now();
    uint32_t percent = 0, state, before = 0;
    while ((state = bc_job(&percent)) == BC_JOB_RUNNING) {
        if (show && percent / 25 != before / 25) printf("%u%% at %.0f ms\n", percent, (now() - began) / 1e4);
        before = percent;
        Sleep(show ? 5 : 0);
    }
    if (show) printf("%s after %.0f ms, %u%%\n", state == BC_JOB_DONE ? "DONE" : "FAILED", (now() - began) / 1e4, percent);
    return state;
}

static BOOL facts(const char *path) {
    BcClip c;
    int64_t began = now();
    BOOL good = bc_clip_facts(path, &c);
    double took = (now() - began) / 1e4;
    if (!good) return puts("unreadable"), FALSE;
    printf("%.2f MB, %u ms, %ux%u at %u fps, pixels %u:%u, codec %u, made %lld, read in %.3f ms\n", c.bytes / 1e6, c.duration_ms,
           c.width, c.height, c.fps, c.shape_wide, c.shape_high, c.codec, c.made_ms, took);
    return TRUE;
}

// ---- Comparing -------------------------------------------------------------------------------------------

typedef struct { int64_t time; uint64_t hash; } Picture;
typedef struct { Picture *pictures; int count; int16_t *sound; int64_t frames, sound_from; int rate; } Film;

static BOOL film(const char *path, Film *f, int show) {
    wchar_t name[1024];
    MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 1024);
    IMFSourceReader *r = NULL;
    HRESULT hr = MFCreateSourceReaderFromURL(name, NULL, &r);
    if (FAILED(hr)) return printf("can't open: 0x%08lx\n", hr), FALSE;
    *f = (Film){.sound_from = INT64_MIN};
    DWORD of[2] = {MF_SOURCE_READER_FIRST_VIDEO_STREAM, MF_SOURCE_READER_FIRST_AUDIO_STREAM};
    for (int k = 0; k < 2; k++) {
        IMFMediaType *type;
        MFCreateMediaType(&type);
        IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, k ? &MFMediaType_Audio : &MFMediaType_Video);
        IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, k ? &MFAudioFormat_PCM : &MFVideoFormat_NV12);
        hr = IMFSourceReader_SetCurrentMediaType(r, of[k], NULL, type);
        if (FAILED(hr)) printf("no %s: 0x%08lx\n", k ? "sound" : "video", hr);
        IMFMediaType_Release(type);
        int shown = 0, room = 0;
        for (;;) {
            DWORD flags = 0;
            LONGLONG time = 0;
            IMFSample *s = NULL;
            if (FAILED(IMFSourceReader_ReadSample(r, of[k], 0, NULL, &flags, &time, &s))) break;
            if (s) {
                IMFMediaBuffer *b;
                BYTE *d;
                DWORD n;
                LONGLONG length = 0;
                IMFSample_GetSampleDuration(s, &length);
                IMFSample_ConvertToContiguousBuffer(s, &b);
                IMFMediaBuffer_Lock(b, &d, NULL, &n);
                if (shown++ < show) printf("%s %.3f ms, %.3f long, %lu bytes\n", k ? "sound" : "video", time / 1e4, length / 1e4, n);
                if (!k) {
                    uint64_t h = 14695981039346656037ull;
                    for (DWORD i = 0; i + 8 <= n; i += 8) h = (h ^ *(uint64_t *)(d + i)) * 1099511628211ull;
                    if (f->count == room) f->pictures = realloc(f->pictures, (room = room * 2 + 1000) * sizeof(Picture));
                    f->pictures[f->count++] = (Picture){time, h};
                } else {
                    int64_t at = (time * 48000 + 5000000) / 10000000;
                    if (f->sound_from == INT64_MIN) f->sound_from = at;
                    f->sound = realloc(f->sound, (size_t)(f->frames * 4 + n));
                    memcpy((char *)f->sound + f->frames * 4, d, n);
                    f->frames += n / 4;
                }
                IMFMediaBuffer_Unlock(b);
                IMFMediaBuffer_Release(b);
                IMFSample_Release(s);
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM || (show && shown > show)) break;
        }
    }
    IMFSourceReader_Release(r);
    return TRUE;
}

// How far the sound of b lies behind that of a, which starts `from` frames later. In frames.
static int lag(const Film *a, const Film *b, int64_t from, double *rest) {
    double best = 1e30;
    int found = 0;
    int64_t begin = max(0, -b->sound_from), n = min(b->frames - begin, 48000 * 4);
    double loud = 1;
    for (int64_t i = 0; i < n; i++) loud += abs(b->sound[(begin + i) * 2]);
    for (int l = -6000; l <= 6000; l++) {
        double sum = 0;
        int64_t used = 0;
        for (int64_t i = 6000; i < n - 6000; i += 7) {
            int64_t at = from + b->sound_from + begin + i - l - a->sound_from;
            if (at < 0 || at >= a->frames) continue;
            sum += abs(a->sound[at * 2] - b->sound[(begin + i) * 2]);
            used++;
        }
        if (used && sum / used < best) best = sum / used, found = l;
    }
    *rest = best / (loud / (double)n);
    return found;
}

static int same(const char *whole, double from_ms, const char *part) {
    Film a, b;
    if (!film(whole, &a, 0) || !film(part, &b, 0)) return 1;
    int64_t from = (int64_t)(from_ms * 1e4);
    int early = 0, right = 0, wrong = 0;
    double worst = 0;
    int64_t first = INT64_MAX;
    for (int i = 0; i < b.count; i++) {
        // Hidden frames, see plan_video.
        if (b.pictures[i].time < 0 || (i + 1 < b.count && b.pictures[i + 1].time - b.pictures[i].time < 2000)) { early++; continue; }
        first = min(first, b.pictures[i].time);
        double best = 1e9;
        for (int k = 0; k < a.count; k++)
            if (a.pictures[k].hash == b.pictures[i].hash) {
                double off = (a.pictures[k].time - from - b.pictures[i].time) / 1e4;
                if (fabs(off) < fabs(best)) best = off;
            }
        if (best > 1e8) wrong++;
        else {
            right++;
            if (fabs(best) > fabs(worst)) worst = best;
        }
    }
    printf("pictures: %d of %d before the start, first at %.2f ms, %d found in the whole clip, %d not, worst off by %.2f ms\n",
           early, b.count, first / 1e4, right, wrong, worst);
    double rest = 0;
    int l = b.frames ? lag(&a, &b, (int64_t)(from_ms * 48), &rest) : 0;
    printf("sound: from %.2f ms, %.2f ms long, late by %.2f ms, rest %.3f\n", b.sound_from / 48.0, b.frames / 48.0, l / 48.0, rest);
    BOOL good = right && !wrong && fabs(worst) < 20 && fabs(l / 48.0) < 20;
    puts(good ? "SAME" : "DIFFERENT");
    return !good;
}

// ---- Damage ----------------------------------------------------------------------------------------------

static uint32_t dice(void) {
    static uint32_t x = 2463534242;
    x ^= x << 13;
    x ^= x >> 17;
    return x ^= x << 5;
}

static int fuzz(const char *path, int count, const char *scratch) {
    FILE *f = fopen(path, "rb");
    if (!f) return 1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f), moov = -1;
    uint8_t *b = malloc(size), *d = malloc(size);
    fseek(f, 0, SEEK_SET);
    fread(b, 1, size, f);
    fclose(f);
    for (long i = 4; i + 4 < size; i++) if (!memcmp(b + i, "moov", 4)) moov = i - 4;
    if (moov < 0) return 1;
    long moov_size = (long)_byteswap_ulong(*(uint32_t *)(b + moov));
    char to[1100];
    snprintf(to, sizeof to, "%s.cut.mp4", scratch);
    int readable = 0, cuts = 0;
    int64_t slowest = 0;
    silent = TRUE;
    for (int i = 0; i < count; i++) {
        memcpy(d, b, size);
        long n = size;
        for (uint32_t k = dice() % 4 + 1; k; k--) {
            // Most damage goes where the boxes are small and matter.
            long at = moov + (long)(dice() % (dice() % 3 ? min(moov_size, 1500) : moov_size));
            static const uint32_t odd[] = {0, 1, 7, 8, 0x7fffffff, 0x80000000, 0xffffffff, 0x10000};
            switch (dice() % 4) {
            case 0: d[at] = (uint8_t)dice(); break;
            case 1: if (at + 4 <= size) *(uint32_t *)(d + at) = _byteswap_ulong(odd[dice() % 8]); break;
            case 2: d[at] ^= 1 << dice() % 8; break;
            default: if (dice() % 8 == 0) n = dice() % size; else d[dice() % 200] ^= 1 << dice() % 8;
            }
        }
        f = fopen(scratch, "wb");
        if (!f) return 1;
        fwrite(d, 1, n, f);
        fclose(f);
        BcClip c;
        int64_t began = now();
        readable += bc_clip_facts(scratch, &c);
        slowest = max(slowest, now() - began);
        remove(to);
        uint32_t from = dice() % 6000;
        if (bc_cut(scratch, from, dice() % 2 ? 0 : from + 1 + dice() % 4000, to)) cuts += wait_job(FALSE) == BC_JOB_DONE;
        if (cuts && dice() % 4 == 0) bc_clip_facts(to, &c);
    }
    silent = FALSE;
    remove(to);
    printf("%d damaged files, %d readable, %d cut, slowest facts %.2f ms, no crash\n", count, readable, cuts, slowest / 1e4);
    return 0;
}

int wmain(int count, wchar_t **wide) {
    static char text[16][1024];
    char *a[16] = {0};
    for (int i = 0; i < count && i < 16; i++) WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, a[i] = text[i], 1024, NULL, NULL);
    if (count < 3) return puts("see the start of tools/cliptest.c"), 2;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, 0);
    const char *what = a[1];
    int bad = 2;
    if (!strcmp(what, "facts")) {
        bad = 0;
        for (int i = 2; i < count && i < 16; i++) bad |= !facts(a[i]);
    } else if (!strcmp(what, "cut") && count == 6) {
        bad = !bc_cut(a[2], atoi(a[3]), atoi(a[4]), a[5]) || wait_job(TRUE) != BC_JOB_DONE || !facts(a[5]);
    } else if (!strcmp(what, "shrink") && count == 7) {
        bad = !bc_shrink(a[2], atoi(a[3]), atoi(a[4]), _strtoui64(a[5], NULL, 10), a[6]) || wait_job(TRUE) != BC_JOB_DONE || !facts(a[6]);
    } else if (!strcmp(what, "reframe") && count == 9) { // for a 16:9 clip into a tall one
        float out = (float)atoi(a[6]) / (float)atoi(a[7]), w = out * 9 / 16, high = out * 9 / 16;
        BcFrame f = {.width = atoi(a[6]), .height = atoi(a[7]), .count = 1, .back = {0.5f - w / 2, 0, w, 1, 0, 0, 1, 1}};
        f.layers[0] = f.back;
        if (a[5][0] == 'b') f.blur = 1, f.layers[0] = (BcLayer){0, 0, 1, 1, 0, 0.5f - high / 2, 1, high};
        if (a[5][0] == 's') {
            f.count = 2;
            f.layers[0] = (BcLayer){0.5f - w / 1.2f, 0, w / 0.6f, 1, 0, 0.4f, 1, 0.6f};
            f.layers[1] = (BcLayer){0, 0, w / 0.4f / 2, 0.5f, 0, 0, 1, 0.4f};
        }
        bad = !bc_reframe(a[2], atoi(a[3]), atoi(a[4]), &f, a[8]) || wait_job(TRUE) != BC_JOB_DONE || !facts(a[8]);
    } else if (!strcmp(what, "remix") && count == 6) {
        int64_t began = now();
        bad = !bc_remix(a[2], atoi(a[3]), atoi(a[4]), atoi(a[5])) || wait_job(TRUE) != BC_JOB_DONE || !facts(a[2]);
        printf("%.0f ms\n", (now() - began) / 1e4);
    } else if (!strcmp(what, "cancel") && count == 5) {
        uint64_t most = _strtoui64(a[3], NULL, 10);
        bad = most ? !bc_shrink(a[2], 0, 0, most, a[4]) : !bc_cut(a[2], 0, 0, a[4]);
        printf("a second one starts: %d\n", bc_cut(a[2], 0, 0, a[4]));
        if (most) Sleep(300);
        bc_job_cancel();
        bad |= wait_job(TRUE) != BC_JOB_FAILED || GetFileAttributesA(a[4]) != INVALID_FILE_ATTRIBUTES;
    } else if (!strcmp(what, "same") && count == 5) bad = same(a[2], atof(a[3]), a[4]);
    else if (!strcmp(what, "times")) { Film f; bad = !film(a[2], &f, 8); }
    else if (!strcmp(what, "fuzz") && count == 5) bad = fuzz(a[2], atoi(a[3]), a[4]);
    else if (!strcmp(what, "copy")) bad = !bc_copy_file(a[2]);
    else if (!strcmp(what, "recycle")) bad = !bc_recycle(a[2]);
    else if (!strcmp(what, "reveal")) bad = !bc_reveal(a[2]);
    MFShutdown();
    CoUninitialize();
    puts(bad ? "FAILED" : "OK");
    return bad;
}
