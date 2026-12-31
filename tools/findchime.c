// findchime <clip>: how strongly Blip's "saved" sound is in a clip, 0 to 1. Clean clips stay low.
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define N 9600 // 0.2 s at 48 kHz
int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 2;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, 0);
    IMFSourceReader *r = NULL;
    IMFMediaType *want = NULL;
    if (FAILED(MFCreateSourceReaderFromURL(argv[1], NULL, &r))) return 1;
    MFCreateMediaType(&want);
    IMFMediaType_SetGUID(want, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(want, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    if (FAILED(IMFSourceReader_SetCurrentMediaType(r, MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, want))) return 1;
    float *s = malloc(48000 * 1300 * sizeof(float));
    size_t n = 0;
    double sum = 0;
    for (;;) {
        DWORD flags, size; LONGLONG t; IMFSample *p = NULL; IMFMediaBuffer *b; BYTE *d;
        if (FAILED(IMFSourceReader_ReadSample(r, MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, &t, &p))) return 1;
        if (p) {
            IMFSample_ConvertToContiguousBuffer(p, &b);
            IMFMediaBuffer_Lock(b, &d, NULL, &size);
            for (DWORD i = 0; i < size / 4 && n < 48000 * 1300; i++) { s[n] = (((int16_t *)d)[i * 2] + ((int16_t *)d)[i * 2 + 1]) / 65536.0f; sum += s[n] * s[n]; n++; }
            IMFMediaBuffer_Unlock(b); IMFMediaBuffer_Release(b); IMFSample_Release(p);
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
    }
    // Two tones, each against sine and cosine, so the phase does not matter.
    static float ref[4][N];
    float power[4] = {0};
    for (int i = 0; i < N; i++) for (int k = 0; k < 4; k++) {
        float from = k < 2 ? 0 : 3840, pitch = k < 2 ? 880 : 1318.5f, t = (i - from) / 48000;
        ref[k][i] = t < 0 ? 0 : expf(-t * 22) * (k & 1 ? cosf(6.2831853f * pitch * t) : sinf(6.2831853f * pitch * t));
        power[k] += ref[k][i] * ref[k][i];
    }
    float best = 0; size_t where = 0;
    for (size_t at = 0; at + N < n; at += 48) {
        float e = 0, c[4] = {0};
        for (int i = 0; i < N; i += 2) { float v = s[at + i]; e += v * v; for (int k = 0; k < 4; k++) c[k] += v * ref[k][i]; }
        if (e < 1e-3f) continue;
        float a = (c[0] * c[0] / power[0] + c[1] * c[1] / power[1]) * 2 / e, b = (c[2] * c[2] / power[2] + c[3] * c[3] / power[3]) * 2 / e;
        float score = 2 * sqrtf(a * b); // both notes must be there
        if (score > best) { best = score; where = at; }
    }
    printf("%.1f s, level %.1f dB, chime %.2f at %.2f s\n", n / 48000.0, 10 * log10(sum / n + 1e-12), best, where / 48000.0);
    return 0;
}
