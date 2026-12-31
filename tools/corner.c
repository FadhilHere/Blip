// corner <clip> <out.bmp>: the top right corner of a frame about two seconds into a clip, three times as large.
// Shows whether the sign over the game got into it.
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdint.h>
#include <stdio.h>
#define SIDE 160
#define BIG 3
static int clamp(double v) { return v < 0 ? 0 : v > 255 ? 255 : (int)v; }
int wmain(int argc, wchar_t **argv) {
    if (argc < 3) return 2;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, 0);
    IMFSourceReader *r = NULL;
    if (FAILED(MFCreateSourceReaderFromURL(argv[1], NULL, &r))) return 1;
    IMFMediaType *want = NULL, *got = NULL;
    MFCreateMediaType(&want);
    IMFMediaType_SetGUID(want, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(want, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    if (FAILED(IMFSourceReader_SetCurrentMediaType(r, MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, want))) return 1;
    IMFSourceReader_GetCurrentMediaType(r, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &got);
    UINT64 size = 0;
    IMFMediaType_GetUINT64(got, &MF_MT_FRAME_SIZE, &size);
    int w = (int)(size >> 32);
    IMFSample *keep = NULL;
    for (;;) {
        DWORD flags; LONGLONG t; IMFSample *s = NULL;
        if (FAILED(IMFSourceReader_ReadSample(r, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, &flags, &t, &s))) return 1;
        if (s) { if (keep) IMFSample_Release(keep); keep = s; }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) || t > 20000000) break;
    }
    IMFMediaBuffer *b; BYTE *p; DWORD n;
    if (!keep || FAILED(IMFSample_ConvertToContiguousBuffer(keep, &b)) || FAILED(IMFMediaBuffer_Lock(b, &p, NULL, &n))) return 1;
    int rows = (int)(n * 2 / 3 / (DWORD)w);
    static uint32_t out[SIDE * BIG * SIDE * BIG];
    for (int y = 0; y < SIDE * BIG; y++) for (int x = 0; x < SIDE * BIG; x++) {
        int px = w - SIDE + x / BIG, py = y / BIG;
        double Y = 1.164 * (p[py * w + px] - 16), U = p[(rows + py / 2) * w + (px & ~1)] - 128, V = p[(rows + py / 2) * w + (px | 1)] - 128;
        out[y * SIDE * BIG + x] = (uint32_t)(clamp(Y + 1.793 * V) << 16 | clamp(Y - 0.213 * U - 0.533 * V) << 8 | clamp(Y + 2.112 * U));
    }
    BITMAPINFOHEADER h = {sizeof h, SIDE * BIG, -SIDE * BIG, 1, 32};
    BITMAPFILEHEADER f = {0x4d42, sizeof f + sizeof h + sizeof out, 0, 0, sizeof f + sizeof h};
    FILE *o = _wfopen(argv[2], L"wb");
    fwrite(&f, sizeof f, 1, o); fwrite(&h, sizeof h, 1, o); fwrite(out, sizeof out, 1, o); fclose(o);
    return 0;
}
