// Decodes a clip completely and reports whether it is sound: checkclip.exe <file.mp4>
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

static IMFMediaType *want(const GUID *major, const GUID *sub) {
    IMFMediaType *t;
    MFCreateMediaType(&t);
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, major);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, sub);
    return t;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 2;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);
    IMFSourceReader *r = NULL;
    IMFAttributes *a;
    MFCreateAttributes(&a, 1);
    IMFAttributes_SetUINT32(a, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, 1);
    HRESULT hr = MFCreateSourceReaderFromURL(argv[1], a, &r);
    if (FAILED(hr)) { printf("cannot open: 0x%08lx\n", hr); return 1; }
    IMFMediaType *native = NULL;
    IMFSourceReader_GetNativeMediaType(r, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native);
    UINT64 size = 0, rate = 0;
    IMFMediaType_GetUINT64(native, &MF_MT_FRAME_SIZE, &size);
    IMFMediaType_GetUINT64(native, &MF_MT_FRAME_RATE, &rate);
    hr = IMFSourceReader_SetCurrentMediaType(r, MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, want(&MFMediaType_Video, &MFVideoFormat_NV12));
    if (FAILED(hr)) { printf("no video decoder: 0x%08lx\n", hr); return 1; }
    hr = IMFSourceReader_SetCurrentMediaType(r, MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, want(&MFMediaType_Audio, &MFAudioFormat_PCM));
    if (FAILED(hr)) { printf("no sound decoder: 0x%08lx\n", hr); return 1; }
    UINT32 w = size >> 32, h = (UINT32)size;
    printf("%ux%u, declared %.3f FPS\n", w, h, (double)(rate >> 32) / (UINT32)rate);

    int64_t frames = 0, back = 0, gaps = 0, first = -1, last = -1, longest = 0, black = 0, same = 0, sound_end = 0, samples = 0;
    int peak = 0;
    double energy = 0, before = -1;
    int64_t step = 10000000LL * (UINT32)rate / (int64_t)(rate >> 32);
    for (;;) {
        DWORD stream, flags;
        LONGLONG t;
        IMFSample *s = NULL;
        hr = IMFSourceReader_ReadSample(r, MF_SOURCE_READER_ANY_STREAM, 0, &stream, &flags, &t, &s);
        if (FAILED(hr)) { printf("decoding failed: 0x%08lx\n", hr); return 1; }
        if (s) {
            IMFMediaBuffer *b;
            BYTE *d;
            DWORD n;
            IMFMediaType *kind;
            GUID major;
            IMFSourceReader_GetCurrentMediaType(r, stream, &kind);
            IMFMediaType_GetMajorType(kind, &major);
            IMFMediaType_Release(kind);
            IMFSample_ConvertToContiguousBuffer(s, &b);
            IMFMediaBuffer_Lock(b, &d, NULL, &n);
            if (IsEqualGUID(&major, &MFMediaType_Video)) {
                double sum = 0;
                for (DWORD i = 0; i < w * h; i += 97) sum += d[i];
                sum /= w * h / 97;
                black += sum < 17;
                same += sum == before;
                before = sum;
                if (first < 0) first = t; else {
                    int64_t gap = t - last;
                    if (gap <= 0) back++;
                    if (gap > step * 3 / 2) gaps++;
                    if (gap > longest) longest = gap;
                }
                last = t;
                frames++;
            } else {
                int16_t *p = (int16_t *)d;
                for (DWORD i = 0; i < n / 2; i++) { int v = abs(p[i]); if (v > peak) peak = v; energy += (double)p[i] * p[i]; samples++; }
                LONGLONG length = 0;
                IMFSample_GetSampleDuration(s, &length);
                sound_end = t + length;
            }
            IMFMediaBuffer_Unlock(b);
            IMFMediaBuffer_Release(b);
            IMFSample_Release(s);
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            IMFSourceReader_SetStreamSelection(r, stream, FALSE);
            static int ended;
            if (++ended == 2) break;
        }
    }
    double seconds = (last - first + step) / 1e7;
    printf("video: %lld frames in %.2f s = %.2f FPS, %lld gaps, longest %.1f ms, %lld out of order, %lld black, %lld unchanged\n",
           frames, seconds, frames / seconds, gaps, longest / 1e4, back, black, same);
    printf("sound: ends at %.2f s, peak %.1f dB, average %.1f dB\n", sound_end / 1e7,
           20 * log10((peak + 0.001) / 32768), 10 * log10((energy / (samples + 1) + 1e-6) / 1073741824.0));
    BOOL good = frames && !back && black < frames && fabs(sound_end / 1e7 - seconds) < 0.2;
    puts(good ? "GOOD" : "BAD");
    return !good;
}
