// Tests native/montage.c. Give it copies of clips only.
//   montagetest gen <new> <id 0-15> <width> <height> <fps> <seconds> <h264|hevc|av1> <tone|beep|none|hum|late> <rate> [wide high] [601]
//       a clip that shows its id and the number of each frame as bars, with a beep and a flash every second
//   montagetest make <new> <width> <height> <max bytes> <options...>
//       With JITTER set, its frames come up to 4 ms early or late.
//   montagetest tune <new .mp3 .wma .flac .m4a> <rate> <channels> <seconds>   440 Hz
//   montagetest again <clip> <m|s|r|x|j|c|f> <count> <scratch file> [cpu|intel|nvidia] [s]   is memory lost?
//   montagetest fuzz <clip> <count> <scratch file>
//       p <clip> <from> <to> <volume>, e <from> <to> <speed> <zoom> <x> <y>, m <music> <volume> <clip volume> <fade>,
//       cpu, nvidia, intel, cancel <ms>, ask (only if it is instant)
//   montagetest codes <clip>                  the frames of a generated clip, and how far its beeps are from their frames
//   montagetest sound <clip> <step ms> [count] how loud and how high it is
//   montagetest dump <clip> <ms> <bmp>...     pictures
//   montagetest edge <clip>                   is a zoom smooth? See there.
//   montagetest good <clip or music>        can its sound be played? And how long it took to find out
//   montagetest shape <clip> <wide> <high>   sets the shape of its pixels
//   montagetest psnr <clip> <ms> <clip> <ms>  how alike two pictures are
#define COBJMACROS
#include <windows.h>
#include <ole2.h>
#include <cguid.h>
static int test_gpu = 1;
static unsigned test_vendor; // 0 is the usual one
#define MONTAGE_GPU test_gpu
#define open_gpu test_open_gpu
#include "../native/montage.c"
#include <psapi.h>
#include <stdarg.h>

static BOOL test_silent;
void logf_(const char *format, ...) {
    if (test_silent) return;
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

// As in clips.c, but with a choice.
#undef open_gpu
HRESULT open_gpu(ID3D11Device **device, IMFDXGIDeviceManager **manager);
HRESULT test_open_gpu(ID3D11Device **device, IMFDXGIDeviceManager **manager) {
    IDXGIFactory1 *factory;
    IDXGIAdapter1 *adapter = NULL, *found = NULL;
    DXGI_ADAPTER_DESC1 d;
    if (!test_vendor) {
        HRESULT hr = open_gpu(device, manager);
        IDXGIDevice *x;
        IDXGIAdapter *a;
        DXGI_ADAPTER_DESC e;
        if (SUCCEEDED(hr)) {
            ID3D11Device_QueryInterface(*device, &IID_IDXGIDevice, (void **)&x);
            IDXGIDevice_GetAdapter(x, &a);
            IDXGIAdapter_GetDesc(a, &e);
            if (!test_silent) printf("on %ls\n", e.Description);
            RELEASE(a);
            RELEASE(x);
        }
        return hr;
    }
    CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory);
    for (UINT i = 0; !found && SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, i, &adapter)); i++) {
        IDXGIAdapter1_GetDesc1(adapter, &d);
        if (d.VendorId == test_vendor) found = adapter;
        else RELEASE(adapter);
    }
    RELEASE(factory);
    if (!found) return E_FAIL;
    printf("on %ls\n", d.Description);
    UINT token;
    ID3D10Multithread *threads;
    IDXGIDevice *dxgi;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)found, D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0, D3D11_SDK_VERSION, device, NULL, NULL);
    RELEASE(found);
    if (FAILED(hr)) return hr;
    ID3D11Device_QueryInterface(*device, &IID_ID3D10Multithread, (void **)&threads);
    ID3D10Multithread_SetMultithreadProtected(threads, TRUE);
    RELEASE(threads);
    ID3D11Device_QueryInterface(*device, &IID_IDXGIDevice, (void **)&dxgi);
    IDXGIDevice_SetGPUThreadPriority(dxgi, -7);
    RELEASE(dxgi);
    MFCreateDXGIDeviceManager(&token, manager);
    return IMFDXGIDeviceManager_ResetDevice(*manager, (IUnknown *)*device, token);
}

#define OK(x) do { HRESULT h_ = (x); if (FAILED(h_)) { printf("line %d: 0x%08lx\n", __LINE__, h_); exit(1); } } while (0)

static void paint(BYTE *p, int w, int h, int id, int n, int fps, const int *black_white) {
    int dark = black_white[0], light = black_white[1], code = id << 12 | (n & 4095);
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int v;
        if (y >= h * 3 / 8 && y < h * 5 / 8) v = code >> (15 - x * 16 / w) & 1 ? light : dark;
        else if (y < h / 8) v = n % fps < 2 ? light : dark;
        else v = dark + (light - dark) * (((x / 40) ^ (y / 40)) & 1 ? 3 : (x % 8 == 0 || y % 8 == 0) ? 8 : 5) / 10;
        p[y * w + x] = (BYTE)v;
    }
    for (int y = 0; y < h / 2; y++) for (int x = 0; x < w / 2; x++) {
        BYTE *c = p + w * h + y * w + x * 2;
        int red = y > h * 7 / 16;
        c[0] = (BYTE)(red ? 102 : 128); // about pure red in BT.709
        c[1] = (BYTE)(red ? 200 : 128);
    }
}

static int gen(int count, char **a) {
    wchar_t to[1024];
    widen(a[2], to);
    int id = atoi(a[3]), w = atoi(a[4]), h = atoi(a[5]), fps = atoi(a[6]), rate = atoi(a[10]);
    double seconds = atof(a[7]);
    const GUID *codec = a[8][0] == 'a' ? &MFVideoFormat_AV1 : !strcmp(a[8], "hevc") ? &MFVideoFormat_HEVC : &MFVideoFormat_H264;
    int wide = count > 12 ? atoi(a[11]) : 1, high = count > 12 ? atoi(a[12]) : 1, old = count > 13;
    IMFSinkWriter *writer;
    IMFAttributes *o;
    IMFMediaType *t;
    DWORD v, s = 0;
    MFCreateAttributes(&o, 1);
    IMFAttributes_SetUINT32(o, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 1);
    OK(MFCreateSinkWriterFromURL(to, NULL, o, &writer));
    for (int k = 0; k < 2; k++) {
        MFCreateMediaType(&t);
        IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, k ? &MFVideoFormat_NV12 : codec);
        IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, (uint64_t)w << 32 | h);
        IMFMediaType_SetUINT64(t, &MF_MT_FRAME_RATE, (uint64_t)fps << 32 | 1);
        IMFMediaType_SetUINT64(t, &MF_MT_PIXEL_ASPECT_RATIO, (uint64_t)wide << 32 | high);
        IMFMediaType_SetUINT32(t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        IMFMediaType_SetUINT32(t, &MF_MT_YUV_MATRIX, old ? MFVideoTransferMatrix_BT601 : MFVideoTransferMatrix_BT709);
        IMFMediaType_SetUINT32(t, &MF_MT_VIDEO_NOMINAL_RANGE, old ? MFNominalRange_0_255 : MFNominalRange_16_235);
        IMFMediaType_SetUINT32(t, &MF_MT_AVG_BITRATE, 12000000);
        if (k) OK(IMFSinkWriter_SetInputMediaType(writer, v, t, NULL)); else OK(IMFSinkWriter_AddStream(writer, t, &v));
    }
    BOOL sound = strcmp(a[9], "none");
    if (sound) {
        OK(sound_type(&MFAudioFormat_AAC, rate, 24000, &t));
        OK(IMFSinkWriter_AddStream(writer, t, &s));
        OK(sound_type(&MFAudioFormat_PCM, rate, rate * 4, &t));
        OK(IMFSinkWriter_SetInputMediaType(writer, s, t, NULL));
    }
    OK(IMFSinkWriter_BeginWriting(writer));
    int frames = (int)(seconds * fps + 0.5), levels[] = {old ? 0 : 16, old ? 255 : 235};
    int64_t heard = 0;
    for (int n = 0; n < frames; n++) {
        IMFMediaBuffer *b;
        IMFSample *x;
        BYTE *p;
        DWORD size = w * h * 3 / 2;
        MFCreateMemoryBuffer(size, &b);
        IMFMediaBuffer_Lock(b, &p, NULL, NULL);
        paint(p, w, h, id, n, fps, levels);
        IMFMediaBuffer_Unlock(b);
        IMFMediaBuffer_SetCurrentLength(b, size);
        MFCreateSample(&x);
        IMFSample_AddBuffer(x, b);
        int64_t early = getenv("JITTER") && n ? (n * 7919 % 81 - 40) * 1000 : 0;
        IMFSample_SetSampleTime(x, n * SECOND / fps + early);
        IMFSample_SetSampleDuration(x, SECOND / fps);
        OK(IMFSinkWriter_WriteSample(writer, v, x));
        RELEASE(x);
        RELEASE(b);
        int m = (int)((int64_t)(n + 1) * rate / fps - heard);
        if (!sound) continue;
        if (a[9][0] == 'l' && n < fps * 3 / 2) { heard += m; continue; }
        MFCreateMemoryBuffer(m * 4, &b);
        IMFMediaBuffer_Lock(b, &p, NULL, NULL);
        for (int i = 0; i < m; i++) {
            int64_t at = heard + i;
            double u = (double)at / rate, y = a[9][0] == 't' ? 0.3 * sin(6.283185307 * 440 * u) : a[9][0] == 'h' ? 0.9 * sin(6.283185307 * 110 * u)
                : at % rate < rate / 25 ? 0.7 * sin(6.283185307 * 1000 * u) : 0;
            ((int16_t *)p)[i * 2] = ((int16_t *)p)[i * 2 + 1] = (int16_t)(y * 32767);
        }
        IMFMediaBuffer_Unlock(b);
        IMFMediaBuffer_SetCurrentLength(b, m * 4);
        MFCreateSample(&x);
        IMFSample_AddBuffer(x, b);
        IMFSample_SetSampleTime(x, heard * SECOND / rate);
        IMFSample_SetSampleDuration(x, (int64_t)m * SECOND / rate);
        OK(IMFSinkWriter_WriteSample(writer, s, x));
        RELEASE(x);
        RELEASE(b);
        heard += m;
    }
    OK(IMFSinkWriter_Finalize(writer));
    return 0;
}

static int tune(char **a) {
    wchar_t to[1024];
    widen(a[2], to);
    int rate = atoi(a[3]), channels = atoi(a[4]), seconds = atoi(a[5]);
    const char *dot = strrchr(a[2], '.');
    const GUID *kind = !strcmp(dot, ".mp3") ? &MFAudioFormat_MP3 : !strcmp(dot, ".wma") ? &MFAudioFormat_WMAudioV8 : !strcmp(dot, ".flac") ? &MFAudioFormat_FLAC : &MFAudioFormat_AAC;
    IMFCollection *types;
    IMFMediaType *type = NULL, *pcm;
    IMFSinkWriter *writer;
    DWORD n, s;
    OK(MFTranscodeGetAudioOutputAvailableTypes(kind, MFT_ENUM_FLAG_ALL, NULL, &types));
    IMFCollection_GetElementCount(types, &n);
    for (DWORD i = 0; i < n; i++) {
        IMFMediaType *t;
        IMFCollection_GetElement(types, i, (IUnknown **)&t);
        UINT32 r = 0, c = 0, b = 0;
        IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &r);
        IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, &c);
        IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, &b);
        if ((int)r == rate && (int)c == channels && (kind != &MFAudioFormat_FLAC || b == 16)) type = t;
    }
    if (!type) return puts("no such type"), 1;
    OK(MFCreateSinkWriterFromURL(to, NULL, NULL, &writer));
    OK(IMFSinkWriter_AddStream(writer, type, &s));
    MFCreateMediaType(&pcm);
    IMFMediaType_SetGUID(pcm, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(pcm, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_NUM_CHANNELS, channels);
    IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_BLOCK_ALIGNMENT, channels * 2);
    IMFMediaType_SetUINT32(pcm, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * channels * 2);
    OK(IMFSinkWriter_SetInputMediaType(writer, s, pcm, NULL));
    OK(IMFSinkWriter_BeginWriting(writer));
    for (int k = 0; k < seconds * 10; k++) {
        IMFMediaBuffer *b;
        IMFSample *x;
        BYTE *p;
        int m = rate / 10;
        MFCreateMemoryBuffer(m * channels * 2, &b);
        IMFMediaBuffer_Lock(b, &p, NULL, NULL);
        for (int i = 0; i < m * channels; i++) ((int16_t *)p)[i] = (int16_t)(9830 * sin(6.283185307 * 440 * (k * m + i / channels) / rate));
        IMFMediaBuffer_Unlock(b);
        IMFMediaBuffer_SetCurrentLength(b, m * channels * 2);
        MFCreateSample(&x);
        IMFSample_AddBuffer(x, b);
        IMFSample_SetSampleTime(x, k * SECOND / 10);
        IMFSample_SetSampleDuration(x, SECOND / 10);
        OK(IMFSinkWriter_WriteSample(writer, s, x));
        RELEASE(x);
        RELEASE(b);
    }
    OK(IMFSinkWriter_Finalize(writer));
    return 0;
}

// Damages the boxes of a clip and puts it between two pieces of the good one.
static int fuzz(char **a) {
    FILE *f = fopen(a[2], "rb");
    fseek(f, 0, SEEK_END);
    long size = ftell(f), moov = 0;
    BYTE *b = malloc(size), *d = malloc(size);
    rewind(f);
    fread(b, 1, size, f);
    fclose(f);
    for (long i = 0; i + 4 < size; i++) if (!memcmp(b + i, "moov", 4)) moov = i - 4;
    long boxes = (long)_byteswap_ulong(*(uint32_t *)(b + moov));
    int joined = 0, good = 0;
    int64_t slowest = 0;
    char to[1100];
    snprintf(to, sizeof to, "%s.new.mp4", a[4]);
    srand(7);
    for (int k = 0; k < atoi(a[3]); k++) {
        memcpy(d, b, size);
        for (int i = rand() % 4; i >= 0; i--) {
            long at = moov + (rand() * 32768l + rand()) % (rand() % 3 ? min(boxes, 1500) : boxes);
            if (rand() % 2) d[at] = (BYTE)rand(); else d[at] ^= 1 << rand() % 8;
        }
        if (rand() % 3 == 0) for (int i = rand() % 2000; i; i--) d[48 + (rand() * 32768l + rand()) % (size - 48)] ^= 1 << rand() % 8; // also the data
        long n = rand() % 10 ? size : (rand() * 32768l + rand()) % size;
        f = fopen(a[4], "wb");
        fwrite(d, 1, n, f);
        fclose(f);
        remove(to);
        bc_project_new();
        bc_project_piece(a[2], 0, 500, 100);
        bc_project_piece(a[4], k % 2 ? rand() % 2000 : 0, 2300, 100);
        bc_project_piece(a[2], 0, 500, 100);
        joined += bc_project_instant();
        int64_t began = now();
        if (!bc_project_save(0, 0, 0, to)) return puts("does not start"), 1;
        uint32_t state;
        while ((state = bc_job(NULL)) == BC_JOB_RUNNING) Sleep(1);
        good += state == BC_JOB_DONE;
        if (k % 50 == 49) {
            PROCESS_MEMORY_COUNTERS c = {sizeof c};
            DWORD handles = 0;
            GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c);
            GetProcessHandleCount(GetCurrentProcess(), &handles);
            printf("after %d: %.0f MB committed, %lu handles\n", k + 1, c.PagefileUsage / 1e6, handles);
            fflush(stdout);
        }
        slowest = max(slowest, now() - began);
        if (state == BC_JOB_FAILED && GetFileAttributesA(to) != INVALID_FILE_ATTRIBUTES) puts("LEFT A FILE");
    }
    remove(to);
    remove(a[4]);
    printf("%d could be joined, %d made, slowest %.1f s, no crash\n", joined, good, slowest / 1e7);
    return 0;
}

// What this process holds: memory, threads and handles of each kind.
typedef LONG (NTAPI *AskSystem)(ULONG, void *, ULONG, ULONG *);
typedef LONG (NTAPI *AskObject)(HANDLE, ULONG, void *, ULONG, ULONG *);
typedef struct { void *object; ULONG_PTR process, handle; ULONG access; USHORT trace, type; ULONG flags, nothing; } Held;
static void holds(const char *when) {
    AskSystem system = (AskSystem)(void *)GetProcAddress(GetModuleHandleA("ntdll"), "NtQuerySystemInformation");
    AskObject ask = (AskObject)(void *)GetProcAddress(GetModuleHandleA("ntdll"), "NtQueryObject");
    ULONG room = 64 << 20, got;
    struct { ULONG_PTR count, nothing; Held held[1]; } *all = malloc(room);
    PROCESS_MEMORY_COUNTERS c = {sizeof c};
    GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c);
    int kinds[256] = {0}, sum = 0;
    HANDLE one[256];
    if (system(64, all, room, &got)) return free(all), (void)puts("no list of handles");
    for (ULONG_PTR i = 0; i < all->count; i++) {
        const Held *h = &all->held[i];
        if (h->process != GetCurrentProcessId() || h->type > 255) continue;
        kinds[h->type]++;
        one[h->type] = (HANDLE)h->handle;
        sum++;
    }
    printf("%s: %.0f MB committed, %d handles:", when, c.PagefileUsage / 1e6, sum);
    for (int i = 0; i < 256; i++) {
        struct { USHORT size, most; wchar_t *text; wchar_t rest[500]; } name = {0};
        if (kinds[i] && !ask(one[i], 2, &name, sizeof name, &got)) printf(" %ls %d", name.text, kinds[i]);
    }
    puts("");
    fflush(stdout);
    free(all);
}

// Does the same again and again: m makes a video, s a small copy, r another shape, x a new mix, j a join, c is cancelled, f fails in the middle.
static int again(int argc, char **a) {
    if (argc > 6) test_gpu = strcmp(a[6], "cpu"), test_vendor = !strcmp(a[6], "intel") ? 0x8086 : 0;
    int count = atoi(a[4]);
    test_silent = TRUE;
    for (int k = 1; k <= count; k++) {
        remove(a[5]);
        BcFrame f = {.width = 640, .height = 360, .count = 1, .layers = {{0, 0, 1, 1, 0, 0, 1, 1}}};
        if (a[3][0] == 's') bc_shrink(a[2], 0, 500, 20000000, a[5]);
        else if (a[3][0] == 'r') bc_reframe(a[2], 0, 500, &f, a[5]);
        else if (a[3][0] == 'x') CopyFileA(a[2], a[5], FALSE), bc_remix(a[5], 50, 100, k % 200);
        else if (a[3][0] == 'j') {
            bc_project_new();
            for (int i = 0; i < 3; i++) bc_project_piece(a[2], i * 1000, i * 1000 + 700, 100);
            bc_project_save(0, 0, 0, a[5]);
        } else {
            bc_project_new();
            bc_project_piece(a[2], 0, a[3][0] == 'c' ? 3000 : 500, 99);
            if (a[3][0] == 'f') bc_project_music(a[0], 100, 100, 0); // this program is no music
            bc_project_save(0, 0, 0, a[5]);
        }
        if (a[3][0] == 'c') Sleep(200), bc_job_cancel();
        while (bc_job(NULL) == BC_JOB_RUNNING) Sleep(1);
        char when[40];
        snprintf(when, sizeof when, "after %d", k);
        if (k == 1 || k == 10 || k == 25 || k == 50 || k % 100 == 0) holds(when);
    }
    Sleep(8000);
    holds("8 s later");
    if (argc > 7) Sleep(atoi(a[7]) * 1000), holds("much later");
    remove(a[5]);
    return 0;
}

static int make(int count, char **a) {
    int cancel = -1, ask = 0;
    bc_project_new();
    for (int i = 6; i < count;) {
        int good = 1;
        if (!strcmp(a[i], "p")) good = bc_project_piece(a[i + 1], atoi(a[i + 2]), atoi(a[i + 3]), atoi(a[i + 4])), i += 5;
        else if (!strcmp(a[i], "e")) good = bc_project_effect(atoi(a[i + 1]), atoi(a[i + 2]), atoi(a[i + 3]), (float)atof(a[i + 4]), (float)atof(a[i + 5]), (float)atof(a[i + 6])), i += 7;
        else if (!strcmp(a[i], "m")) good = bc_project_music(a[i + 1], atoi(a[i + 2]), atoi(a[i + 3]), atoi(a[i + 4])), i += 5;
        else if (!strcmp(a[i], "cpu")) test_gpu = 0, i++;
        else if (!strcmp(a[i], "nvidia")) test_vendor = 0x10de, i++;
        else if (!strcmp(a[i], "intel")) test_vendor = 0x8086, i++;
        else if (!strcmp(a[i], "ask")) ask = 1, i++;
        else if (!strcmp(a[i], "cancel")) cancel = atoi(a[i + 1]), i += 2;
        else return printf("what is %s?\n", a[i]), 2;
        if (!good) return printf("refused before %d\n", i), 1;
    }
    int64_t began = now();
    int instant = bc_project_instant();
    double length = (double)project_length(&project) / SECOND;
    printf("instant %d, asked in %.1f ms, %.3f s\n", instant, (now() - began) / 1e4, length);
    if (ask) return 0;
    began = now();
    if (!bc_project_save(atoi(a[3]), atoi(a[4]), _strtoui64(a[5], NULL, 10), a[2])) return puts("does not start"), 1;
    bc_project_new(); // the job has its own
    uint32_t state, percent, before = 0;
    int64_t stopped = 0;
    while ((state = bc_job(&percent)) == BC_JOB_RUNNING) {
        if (percent < before) printf("percent went back from %u to %u\n", before, percent);
        before = percent;
        if (cancel >= 0 && !stopped && now() - began > cancel * 10000ll) bc_job_cancel(), stopped = now();
        Sleep(1);
    }
    double took = (double)(now() - began) / 1e7;
    PROCESS_MEMORY_COUNTERS c = {sizeof c};
    GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c);
    printf("%s in %.2f s, %.1f x realtime, memory %.0f MB committed, %.0f MB in use\n", state == BC_JOB_DONE ? "DONE" : "FAILED", took,
           length / took, c.PeakPagefileUsage / 1e6, c.PeakWorkingSetSize / 1e6);
    if (stopped) printf("ended %.0f ms after the cancel\n", (now() - stopped) / 1e4);
    BcClip f;
    if (state == BC_JOB_DONE && bc_clip_facts(a[2], &f))
        printf("%.2f MB, %u ms, %ux%u at %u fps, pixels %u:%u, codec %u, stems %u\n", f.bytes / 1e6, f.duration_ms, f.width, f.height, f.fps, f.shape_wide, f.shape_high, f.codec, f.stems);
    return state != BC_JOB_DONE;
}

static IMFSourceReader *reader_of(const char *path, BOOL video) {
    wchar_t name[1024];
    IMFSourceReader *r;
    IMFMediaType *t;
    widen(path, name);
    OK(MFCreateSourceReaderFromURL(name, NULL, &r));
    IMFSourceReader_SetStreamSelection(r, MF_SOURCE_READER_ALL_STREAMS, FALSE);
    DWORD s = video ? MF_SOURCE_READER_FIRST_VIDEO_STREAM : bc_sound_stream(r, -1);
    if (FAILED(IMFSourceReader_SetStreamSelection(r, s, TRUE))) return NULL;
    MFCreateMediaType(&t);
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, video ? &MFMediaType_Video : &MFMediaType_Audio);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, video ? &MFVideoFormat_NV12 : &MFAudioFormat_Float);
    OK(IMFSourceReader_SetCurrentMediaType(r, s, NULL, t));
    return r;
}

static float *all_sound(const char *path, int64_t *n, int *rate) {
    wchar_t name[1024];
    ClipInfo info = {0};
    Tone t = {0};
    widen(path, name);
    clip_info(name, &info);
    int64_t length = 0;
    if (FAILED(tone_open(&t, name, info.sound_start, 0, &length))) return NULL;
    t.first = 0;
    *rate = (int)t.rate;
    *n = length * t.rate / SECOND;
    OK(tone_need(&t, 0, *n));
    return t.frames;
}

static int codes(const char *path) {
    IMFSourceReader *r = reader_of(path, TRUE);
    wchar_t name[1024];
    ClipInfo info;
    widen(path, name);
    if (!clip_info(name, &info)) return puts("unreadable"), 1;
    static struct { int64_t time; int id, n; } seen[200000];
    int frames = 0;
    int64_t odd = 0;
    for (;;) {
        DWORD flags, size, stream;
        LONGLONG time;
        IMFSample *s = NULL;
        IMFMediaBuffer *b;
        BYTE *p;
        OK(IMFSourceReader_ReadSample(r, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream, &flags, &time, &s));
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!s) continue;
        IMFMediaType *t;
        UINT64 z;
        UINT32 stride = 0;
        IMFSourceReader_GetCurrentMediaType(r, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &t);
        IMFMediaType_GetUINT64(t, &MF_MT_FRAME_SIZE, &z);
        IMFMediaType_GetUINT32(t, &MF_MT_DEFAULT_STRIDE, &stride);
        RELEASE(t);
        if (!stride) stride = (UINT32)(z >> 32);
        int w = (int)info.facts.width, h = (int)info.facts.height, code = 0;
        IMFSample_ConvertToContiguousBuffer(s, &b);
        IMFMediaBuffer_Lock(b, &p, NULL, &size);
        for (int i = 0; i < 16; i++) code = code << 1 | (p[(h / 2) * stride + (i * 2 + 1) * w / 32] > 125);
        IMFMediaBuffer_Unlock(b);
        RELEASE(b);
        RELEASE(s);
        seen[frames].time = time - info.video_start;
        seen[frames].id = code >> 12;
        seen[frames++].n = code & 4095;
    }
    int from = 0, step_sum = 0;
    printf("%d frames, first at %.2f ms, last at %.2f ms\n", frames, seen[0].time / 1e4, seen[frames - 1].time / 1e4);
    for (int i = 1; i < frames; i++) if (llabs((seen[i].time - seen[0].time) - (int64_t)i * SECOND / info.facts.fps) > 1000) odd++;
    printf("%lld frames are off the grid of %u fps\n", odd, info.facts.fps);
    for (int i = 1; i <= frames; i++) { // stretches of the same step
        if (i < frames && seen[i].id == seen[i - 1].id) continue;
        int hist[8] = {0};
        for (int k = from + 1; k < i; k++) { int d = seen[k].n - seen[k - 1].n; hist[d < 0 || d > 6 ? 7 : d]++; }
        printf("  %8.1f ms: clip %2d frame %4d to %4d, %4d frames; steps", seen[from].time / 1e4, seen[from].id, seen[from].n, seen[i - 1].n, i - from);
        for (int k = 0; k < 8; k++) if (hist[k]) printf(" %s%d x%d", k == 7 ? ">=" : "", k, hist[k]);
        puts("");
        from = i;
    }
    (void)step_sum;
    int rate = 1;
    int64_t n = 0;
    float *f = info.sound ? all_sound(path, &n, &rate) : NULL;
    int quiet = rate;
    double worst = 0;
    for (int64_t i = 0; f && i < n; i++) {
        if (fabsf(f[i * 2]) < 0.1f) { quiet++; continue; }
        if (quiet > rate / 10) {
            double ms = (double)i * 1000 / rate, best = 1e9;
            for (int k = 0; k < frames; k++) { // a flash that begins
                if (seen[k].n % 60 > 1 || (k && seen[k - 1].id == seen[k].id && seen[k - 1].n % 60 <= 1)) continue;
                double off = ms - seen[k].time / 1e4;
                if (fabs(off) < fabs(best)) best = off;
            }
            printf(" beep %.1f ms (%+.1f)", ms, best);
            if (fabs(best) < 200 && fabs(best) > fabs(worst)) worst = best;
        }
        quiet = 0;
    }
    if (f) printf("\nworst beep is %+.1f ms from its flash\n", worst);
    return 0;
}

static int sound(const char *path, int step, int count) {
    int rate;
    int64_t n;
    float *f = all_sound(path, &n, &rate);
    if (!f) return puts("no sound"), 1;
    printf("%lld frames at %d\n", n, rate);
    for (int k = 0; k < count && (int64_t)(k + 1) * step * rate / 1000 <= n; k++) {
        int64_t a = (int64_t)k * step * rate / 1000, b = a + (int64_t)step * rate / 1000;
        double sum = 0, peak = 0, jump = 0, first = -1, last = 0;
        int crossings = 0;
        for (int64_t i = a; i < b; i++) {
            double x = f[i * 2];
            sum += x * x;
            peak = max(peak, fabs(x));
            if (i > a + 1) jump = max(jump, fabs(x - 2 * f[i * 2 - 2] + f[i * 2 - 4]));
            if (i > a && f[i * 2 - 2] < 0 && x >= 0) {
                last = (double)i - x / (x - f[i * 2 - 2]);
                if (first < 0) first = last; else crossings++;
            }
        }
        printf("%7d ms: %6.1f dB, peak %.3f, %7.2f Hz, sharpest bend %.4f\n", k * step, 10 * log10(sum / (double)(b - a) + 1e-12), peak, crossings ? crossings * rate / (last - first) : 0, jump);
    }
    return 0;
}

// The picture at a time, as decoded.
static BYTE *picture(const char *path, double ms, int *w, int *h) {
    wchar_t name[1024];
    Film f = {0};
    static ClipInfo info;
    widen(path, name);
    if (!clip_info(name, &info)) return NULL;
    OK(film_open(&f, name, &info, (int64_t)(ms * 1e4), NULL, NULL, NULL));
    OK(film_go(&f, (int64_t)(ms * 1e4)));
    *w = (int)f.width;
    *h = (int)f.height;
    return f.pixels;
}

static int dump(const char *path, double ms, const char *to) {
    int w, h;
    BYTE *p = picture(path, ms, &w, &h);
    if (!p) return 1;
    FILE *f = fopen(to, "wb");
    BITMAPFILEHEADER a = {.bfType = 0x4d42, .bfSize = 54 + w * h * 4, .bfOffBits = 54};
    BITMAPINFOHEADER b = {.biSize = 40, .biWidth = w, .biHeight = -h, .biPlanes = 1, .biBitCount = 32};
    fwrite(&a, 14, 1, f);
    fwrite(&b, 40, 1, f);
    BYTE *row = malloc(w * 4);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            double l = (p[y * w + x] - 16) * 1.164, u = p[w * h + y / 2 * w + (x & ~1)] - 128, v = p[w * h + y / 2 * w + (x | 1)] - 128;
            row[x * 4] = (BYTE)min(max(l + 2.112 * u, 0), 255);
            row[x * 4 + 1] = (BYTE)min(max(l - 0.213 * u - 0.533 * v, 0), 255);
            row[x * 4 + 2] = (BYTE)min(max(l + 1.793 * v, 0), 255);
            row[x * 4 + 3] = 255;
        }
        fwrite(row, 4, w, f);
    }
    fclose(f);
    return 0;
}

// How far an edge of a clip with the id 5 is from its exact place while it is zoomed to 2 at 0.1, 0.5 from the start on.
static int edge(const char *path) {
    bc_project_new();
    bc_project_piece("x", 0, 4000, 100);
    bc_project_effect(0, 4000, 100, 2, 0.1f, 0.5f);
    double worst = 0, before = 0, shake = 0;
    for (int n = 0; n < 30; n++) {
        int w, h;
        BYTE *p = picture(path, n * 1000.0 / 60 + 1, &w, &h);
        BcSpot s;
        project_spot(&project, n * SECOND / 60, &s);
        double exact = (3.0 / 16 - (s.x - 0.5 / s.zoom)) * s.zoom * w, found = -1; // dark to light
        for (int x = (int)exact - 20; x < (int)exact + 20; x++) {
            double a = p[h / 2 * w + x], b = p[h / 2 * w + x + 1];
            if (a < 125.5 && b >= 125.5) found = x + 0.5 + (125.5 - a) / (b - a);
        }
        double off = found - exact;
        if (n) shake = max(shake, fabs(off - before));
        before = off;
        worst = max(worst, fabs(off));
        printf("%.3f ", off);
        free(p);
    }
    printf("\nworst %.3f pixels, from frame to frame %.3f\n", worst, shake);
    return 0;
}

int wmain(int count, wchar_t **wide) {
    char **a = calloc(count + 16, sizeof *a);
    for (int i = 0; i < count; i++) WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, a[i] = malloc(2048), 2048, NULL, NULL);
    if (count < 3) return puts("see the start of tools/montagetest.c"), 2;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (strcmp(a[1], "make")) MFStartup(MF_VERSION, 0);
    if (!strcmp(a[1], "gen")) return gen(count, a);
    if (!strcmp(a[1], "make")) return make(count, a);
    if (!strcmp(a[1], "codes")) return codes(a[2]);
    if (!strcmp(a[1], "shape") && count == 5) { // pixels wide:high
        wchar_t name[1024];
        return !widen(a[2], name) || !set_shape(name, atoi(a[3]), atoi(a[4]));
    }
    if (!strcmp(a[1], "good")) {
        LARGE_INTEGER from, to, second;
        QueryPerformanceCounter(&from);
        int good = bc_sound_good(a[2]);
        QueryPerformanceCounter(&to);
        QueryPerformanceFrequency(&second);
        printf("%d in %.2f ms\n", good, (double)(to.QuadPart - from.QuadPart) * 1000 / (double)second.QuadPart);
        return !good;
    }
    if (!strcmp(a[1], "tune")) return tune(a);
    if (!strcmp(a[1], "again")) return again(count, a);
    if (!strcmp(a[1], "fuzz")) return fuzz(a);
    if (!strcmp(a[1], "edge")) return edge(a[2]);
    if (!strcmp(a[1], "sound")) return sound(a[2], atoi(a[3]), count > 4 ? atoi(a[4]) : 1000);
    if (!strcmp(a[1], "dump")) {
        for (int i = 3; i + 1 < count; i += 2) if (dump(a[2], atof(a[i]), a[i + 1])) return 1;
        return 0;
    }
    if (!strcmp(a[1], "psnr") && count == 6) {
        int w, h, w2, h2;
        BYTE *p = picture(a[2], atof(a[3]), &w, &h), *q = picture(a[4], atof(a[5]), &w2, &h2);
        if (!p || !q || w != w2 || h != h2) return puts("not comparable"), 1;
        double sum[3] = {0};
        for (int i = 0; i < w * h; i++) sum[0] += (p[i] - q[i]) * (p[i] - q[i]);
        for (int i = w * h; i < w * h * 3 / 2; i++) sum[1 + (i & 1)] += (p[i] - q[i]) * (p[i] - q[i]);
        printf("light %.1f dB, colors %.1f and %.1f dB\n", 10 * log10(65025.0 * w * h / (sum[0] + 1e-9)), 10 * log10(65025.0 * w * h / 4 / (sum[1] + 1e-9)), 10 * log10(65025.0 * w * h / 4 / (sum[2] + 1e-9)));
        return 0;
    }
    return 2;
}
