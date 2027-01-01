// Screen -> GPU conversion -> hardware encoder -> replay in RAM -> MP4. See engine.h.
// Several lessons (marked "Crust") come from github.com/kleo6647/Crust, MIT.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <initguid.h>
#include <d3d11_1.h>
#include <d3d10.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mftransform.h>
#include <codecapi.h>
#include <icodecapi.h>
#include <mmdeviceapi.h>
#include <audioclientactivationparams.h>
#include <tlhelp32.h>
#include <audioclient.h>
#include <avrt.h>
#include <psapi.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.directx.direct3d11.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include "clips.h"
#include "internal.h"
#include "version.h"

typedef __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePoolStatics2 PoolStatics;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePool Pool;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame Frame;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession Session;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession3 Session3;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession5 Session5;
typedef __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureItem Item;
typedef __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DDevice WinrtDevice;
typedef __x_ABI_CWindows_CGraphics_CDirectX_CDirect3D11_CIDirect3DSurface WinrtSurface;
typedef __x_ABI_CWindows_CGraphics_CSizeInt32 Size;
typedef __x_ABI_CWindows_CFoundation_CTimeSpan TimeSpan;
typedef __x_ABI_CWindows_CFoundation_CIClosable Closable;

static const GUID ID_PoolStatics = {0x589b103f, 0x6bbc, 0x5df5, {0xa9, 0x91, 0x02, 0xe2, 0x8b, 0x3b, 0x66, 0xd5}};
static const GUID ID_Item = {0x79c3f95b, 0x31f7, 0x4ec2, {0xa4, 0x64, 0x63, 0x2e, 0xf5, 0xd3, 0x07, 0x60}};
static const GUID ID_Session3 = {0xf2cdd966, 0x22ae, 0x5ea1, {0x95, 0x96, 0x3a, 0x28, 0x93, 0x44, 0xc3, 0xbe}};
static const GUID ID_Session5 = {0x67c0ea62, 0x1f85, 0x5061, {0x92, 0x5a, 0x23, 0x9b, 0xe0, 0xac, 0x09, 0xcb}};
static const GUID ID_Closable = {0x30d5a829, 0x7fa4, 0x4026, {0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e}};
static const GUID ID_WinrtDevice = {0xa37624ab, 0x8d5f, 0x4650, {0x9d, 0x3e, 0x9e, 0xae, 0x3d, 0x9b, 0xc6, 0x70}};
static const GUID ID_ItemInterop = {0x3628e81b, 0x3cac, 0x4c60, {0xb7, 0xf4, 0x23, 0xce, 0x0e, 0x0c, 0x33, 0x56}};
static const GUID ID_DxgiAccess = {0xa9b3d012, 0x3df2, 0x4ee3, {0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1}};

// The SDK declares these but no library defines them for C.
#define CODEC_ID(name) const GUID CODECAPI_##name = {STATIC_CODECAPI_##name}
CODEC_ID(AVEncCommonRateControlMode);
CODEC_ID(AVEncCommonMeanBitRate);
CODEC_ID(AVEncCommonMaxBitRate);
CODEC_ID(AVEncMPVGOPSize);
CODEC_ID(AVEncMPVDefaultBPictureCount);
CODEC_ID(AVLowLatencyMode);
const GUID IID_ICodecAPI = {0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};
const GUID CLSID_MMDeviceEnumerator = {0xbcde0395, 0xe52f, 0x467c, {0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e}};
const GUID IID_IMMDeviceEnumerator = {0xa95664d2, 0x9614, 0x4f35, {0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6}};
const GUID IID_IAudioClient = {0x1cb9ad4c, 0xdbfa, 0x4c32, {0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2}};
const GUID IID_IAudioCaptureClient = {0xc8adbd64, 0xe71e, 0x48a0, {0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17}};

// The SDK only has these two for C++.
typedef struct ItemInterop ItemInterop;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(ItemInterop *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(ItemInterop *);
    ULONG(STDMETHODCALLTYPE *Release)(ItemInterop *);
    HRESULT(STDMETHODCALLTYPE *CreateForWindow)(ItemInterop *, HWND, REFIID, void **);
    HRESULT(STDMETHODCALLTYPE *CreateForMonitor)(ItemInterop *, HMONITOR, REFIID, void **);
} ItemInteropVtbl;
struct ItemInterop { const ItemInteropVtbl *lpVtbl; };

typedef struct DxgiAccess DxgiAccess;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(DxgiAccess *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(DxgiAccess *);
    ULONG(STDMETHODCALLTYPE *Release)(DxgiAccess *);
    HRESULT(STDMETHODCALLTYPE *GetInterface)(DxgiAccess *, REFIID, void **);
} DxgiAccessVtbl;
struct DxgiAccess { const DxgiAccessVtbl *lpVtbl; };

HRESULT WINAPI CreateDirect3D11DeviceFromDXGIDevice(IDXGIDevice *device, IInspectable **out);

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define TRY(x) do { hr = (x); if (FAILED(hr)) { where = __LINE__; goto done; } } while (0)

BcConfig cfg;
static volatile LONG stopping;
HANDLE stop_event;
static HANDLE video_thread, audio_thread, reel_thread;
static uint32_t keep; // seconds there is room for in memory
static volatile LONG reel_state; // BC_REC_...
static volatile LONG saves_running;

int64_t now(void) {
    static LARGE_INTEGER rate;
    LARGE_INTEGER t;
    if (!rate.QuadPart) QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&t);
    return t.QuadPart / rate.QuadPart * SECOND + t.QuadPart % rate.QuadPart * SECOND / rate.QuadPart;
}

// ---- Log -------------------------------------------------------------------------------------------------

static HANDLE volatile log_file = INVALID_HANDLE_VALUE;
static wchar_t log_path[1024];

static void widen(const char *text, wchar_t *out, int size) {
    if (!MultiByteToWideChar(CP_UTF8, 0, text, -1, out, size)) out[0] = 0;
}

#define LOG_MOST (1 << 20) // about a week of playing all day; then a new file begins and the last one is kept

// Without this a crash leaves no trace that a user could send.
static LONG WINAPI crashed(EXCEPTION_POINTERS *e) {
    wchar_t path[MAX_PATH] = L"?";
    HMODULE module = NULL;
    void *at = e->ExceptionRecord->ExceptionAddress;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, at, &module))
        GetModuleFileNameW(module, path, MAX_PATH);
    wchar_t *slash = wcsrchr(path, 92);
    logf_("Crashed: 0x%08lx at %ls+0x%llx", e->ExceptionRecord->ExceptionCode, slash ? slash + 1 : path, (unsigned long long)((char *)at - (char *)module));
    return EXCEPTION_CONTINUE_SEARCH;
}

// Also while Blip runs, which can be for weeks. No lock, because a crash writes here too: a thread may still be using the last
// file, so that one is closed a turn later. The size is that of the name: the app may have moved the file already.
static void log_turn(void) {
    static volatile LONG turning;
    static HANDLE last = INVALID_HANDLE_VALUE;
    if (InterlockedExchange(&turning, 1)) return;
    WIN32_FILE_ATTRIBUTE_DATA old;
    if (GetFileAttributesExW(log_path, GetFileExInfoStandard, &old) && (old.nFileSizeHigh || old.nFileSizeLow > LOG_MOST)) {
        wchar_t before[1032];
        _snwprintf_s(before, 1032, _TRUNCATE, L"%s.old", log_path);
        MoveFileExW(log_path, before, MOVEFILE_REPLACE_EXISTING);
    }
    HANDLE next = CreateFileW(log_path, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS, 0, NULL);
    if (next != INVALID_HANDLE_VALUE) {
        if (last != INVALID_HANDLE_VALUE) CloseHandle(last);
        last = log_file;
        log_file = next;
    }
    InterlockedExchange(&turning, 0);
}

void bc_log_open(const char *path) {
    widen(path, log_path, 1024);
    log_turn();
    SetUnhandledExceptionFilter(crashed);
}

void bc_log(const char *text) {
    char line[1200];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d  %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour,
                     t.wMinute, t.wSecond, text);
    if (n > (int)sizeof line - 1) n = sizeof line - 1;
    DWORD done;
    HANDLE file = log_file;
    LARGE_INTEGER size;
    if (file != INVALID_HANDLE_VALUE && WriteFile(file, line, n, &done, NULL) && GetFileSizeEx(file, &size) && size.QuadPart > LOG_MOST) log_turn();
    HANDLE console = GetStdHandle(STD_OUTPUT_HANDLE);
    if (console && console != INVALID_HANDLE_VALUE) WriteFile(console, line, n, &done, NULL);
}

static _Thread_local BOOL quiet; // set while the same failure repeats

void logf_(const char *format, ...) {
    if (quiet) return;
    char text[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    bc_log(text);
}

// Gives back what the heap still holds after much was freed, like after a clip or speech. A third of a millisecond.
void heap_rest(void) {
    HEAP_OPTIMIZE_RESOURCES_INFORMATION how = {.Version = HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION};
    HeapSetInformation(NULL, HeapOptimizeResources, &how, sizeof how);
}

// ---- Replay ----------------------------------------------------------------------------------------------
// Packets live in 1 MB chunks that go back to Windows when nothing uses them, so RAM follows what the encoder
// really makes. A save pins the chunks it needs, so nothing is copied and recording never waits for the disk.

#define CHUNK (1024 * 1024)

typedef struct {
    LONG refs; // one per packet, one per packet of a running save, one while it is being filled
    uint32_t used, size;
} Chunk;

typedef struct {
    uint32_t width, height, fps, bitrate, codec, header_size;
    uint8_t header[512]; // SPS and PPS (and the VPS of HEVC)
} Format;

typedef struct {
    int64_t pts;
    Chunk *chunk;
    uint32_t offset, size;
    const Format *format; // never freed: a few hundred bytes for each encoder session
    uint8_t key;
} Packet;

static SRWLOCK ring_lock = SRWLOCK_INIT;
static Packet *ring;
static uint32_t ring_size, ring_first, ring_count;
static uint64_t ring_bytes;
static Chunk *filling, *spare;

static Packet *ring_at(uint32_t i) { return &ring[(ring_first + i) % ring_size]; }

static void chunk_release(Chunk *c) { // with the lock held
    if (--c->refs) return;
    if (!spare && c->size == CHUNK) {
        spare = c;
    } else {
        VirtualFree(c, 0, MEM_RELEASE);
    }
}

static Chunk *chunk_for(uint32_t bytes) { // with the lock held
    if (filling && filling->size - filling->used >= bytes) return filling;
    if (filling) chunk_release(filling);
    uint32_t size = max(CHUNK, (bytes + sizeof(Chunk) + 65535) & ~65535u);
    if (spare && size == CHUNK) {
        filling = spare;
        spare = NULL;
    } else {
        filling = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!filling) return NULL;
    }
    filling->refs = 1;
    filling->size = size;
    filling->used = sizeof(Chunk);
    return filling;
}

static void ring_drop_first(void) {
    Packet *p = ring_at(0);
    ring_bytes -= p->size;
    chunk_release(p->chunk);
    ring_first = (ring_first + 1) % ring_size;
    ring_count--;
}

static void ring_push(const Format *format, int64_t pts, BOOL key, const uint8_t *data, uint32_t size) {
    AcquireSRWLockExclusive(&ring_lock);
    if (key) {
        // Playback starts on a keyframe, so only whole groups go.
        int64_t oldest = pts - (int64_t)(reel_state ? keep : min(cfg.seconds, keep)) * SECOND;
        for (;;) {
            uint32_t next = 1;
            while (next < ring_count && !ring_at(next)->key) next++;
            // The second test is for a gap, like after sleep: the old side of it must not wait for the new one to age.
            if (next >= ring_count || (ring_at(next)->pts > oldest && ring_at(next - 1)->pts > oldest)) break;
            while (next--) ring_drop_first();
        }
    }
    if (ring_count == ring_size) ring_drop_first();
    Chunk *c = chunk_for(size);
    if (c) {
        Packet *p = ring_at(ring_count++);
        *p = (Packet){.pts = pts, .chunk = c, .offset = c->used, .size = size, .format = format, .key = key != 0};
        memcpy((uint8_t *)c + c->used, data, size);
        c->used += size;
        c->refs++;
        ring_bytes += size;
    }
    ReleaseSRWLockExclusive(&ring_lock);
}

// ---- Sound -----------------------------------------------------------------------------------------------
// Each source has its own ring, indexed by time, so gaps, drift and mixing need no bookkeeping: frame n of either
// ring was heard at n / 48000 seconds on the performance counter clock.
// The last seconds are held as they are, because the chime is still taken out of them. What is older is packed.

#define DRIFT (RATE / 25) // 40 ms
#define LATE (RATE * 4)   // not packed before; whole blocks

typedef struct {
    const char *name;
    const char *test_file; // plays this instead of a device
    EDataFlow flow;
    uint32_t channels;
    int16_t *data;   // the newest `size` frames
    int64_t size;    // in frames
    Past *past;      // everything before the frame `packed`
    int64_t packed;
    int64_t room;    // frames that are kept in all
    int64_t next;  // the first frame that has not been heard yet
    int64_t first; // the first frame that was heard
    int64_t offset;
    int64_t skipped; // frames in a row that came too late to use
    IAudioClient *client;
    IAudioCaptureClient *source;
    wchar_t *id;
    wchar_t wanted[256]; // the id of the one the user chose, or empty
    HRESULT last_error;
} Track;

static SRWLOCK sound_lock = SRWLOCK_INIT;
static Track pc = {.name = "PC sound", .flow = eRender, .channels = 2};
static Track mic = {.name = "Microphone", .flow = eCapture, .channels = 1};
// What a voice chat program plays, while one runs. Then `pc` is everything else.
static Track chat = {.name = "Voice chat", .channels = 1};

static int64_t to_frame(int64_t time) { return time / 1250 * 6 + time % 1250 * 6 / 1250; }

// Adds what comes next, silence if `data` is NULL. With the lock held.
static void track_write(Track *t, const int16_t *data, int64_t frames) {
    while (frames > 0) {
        int64_t place = t->next % t->size, n = min(min(frames, t->size - place), PAST_BLOCK);
        size_t bytes = (size_t)(n * t->channels) * 2;
        int16_t *to = t->data + place * t->channels;
        if (data) {
            memcpy(to, data, bytes);
            data += n * t->channels;
        } else {
            memset(to, 0, bytes);
        }
        t->next += n;
        frames -= n;
        for (; t->next - t->packed >= LATE + PAST_BLOCK; t->packed += PAST_BLOCK)
            past_add(t->past, t->packed / PAST_BLOCK, t->data + t->packed % t->size * t->channels);
    }
}

static void track_silence_until(Track *t, int64_t frame) {
    if (frame <= t->next) return;
    if (frame - t->next > t->room) { // nothing of before is left
        past_clear(t->past);
        t->next = t->packed = (frame - t->room) / PAST_BLOCK * PAST_BLOCK;
    }
    track_write(t, NULL, frame - t->next);
}

static void track_push(Track *t, int64_t at, const int16_t *data, int64_t frames) {
    AcquireSRWLockExclusive(&sound_lock);
    int64_t gap = at - t->next;
    if (gap > DRIFT) track_silence_until(t, at);
    if (gap < -DRIFT) { // already covered
        int64_t skip = min(-gap, frames);
        t->skipped += skip;
        // One wrong time from the device must not silence it for good.
        if (t->skipped > RATE) t->offset = t->skipped = 0;
        if (data) data += skip * t->channels;
        frames -= skip;
    }
    if (frames > 0) t->skipped = 0;
    track_write(t, data, frames);
    ReleaseSRWLockExclusive(&sound_lock);
}

static void track_close(Track *t) {
    if (t->client) IAudioClient_Stop(t->client);
    RELEASE(t->source);
    RELEASE(t->client);
    CoTaskMemFree(t->id);
    t->id = NULL;
}

// Opens the default device, or does nothing while it is still the same one.
static HRESULT track_follow(Track *t, IMMDeviceEnumerator *devices) {
    HRESULT hr;
    int where = 0;
    IMMDevice *device = NULL;
    wchar_t *id = NULL;
    if (t->wanted[0]) {
        DWORD state = 0;
        if (SUCCEEDED(IMMDeviceEnumerator_GetDevice(devices, t->wanted, &device)) && (FAILED(IMMDevice_GetState(device, &state)) || state != DEVICE_STATE_ACTIVE)) RELEASE(device);
    }
    if (!device) TRY(IMMDeviceEnumerator_GetDefaultAudioEndpoint(devices, t->flow, eConsole, &device));
    TRY(IMMDevice_GetId(device, &id));
    if (t->client && t->id && !wcscmp(id, t->id)) goto done;
    track_close(t);
    TRY(IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&t->client));
    WAVEFORMATEX format = {.wFormatTag = WAVE_FORMAT_PCM, .nChannels = (WORD)t->channels, .nSamplesPerSec = RATE,
                           .nAvgBytesPerSec = RATE * t->channels * 2, .nBlockAlign = (WORD)(t->channels * 2),
                           .wBitsPerSample = 16};
    DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    if (t->flow == eRender) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
    TRY(IAudioClient_Initialize(t->client, AUDCLNT_SHAREMODE_SHARED, flags, SECOND, 0, &format, NULL));
    TRY(IAudioClient_GetService(t->client, &IID_IAudioCaptureClient, (void **)&t->source));
    TRY(IAudioClient_Start(t->client));
    t->id = id;
    id = NULL;
    t->offset = 0;
    t->last_error = S_OK;
    logf_("%s: recording%s", t->name, !t->wanted[0] ? "" : wcscmp(t->id, t->wanted) ? ", the chosen device is not there" : " the chosen device");
done:
    (void)where;
    if (FAILED(hr)) track_close(t);
    CoTaskMemFree(id);
    RELEASE(device);
    return hr;
}

static HRESULT track_read(Track *t) {
    if (!t->source) return S_OK;
    for (;;) {
        UINT32 frames = 0;
        HRESULT hr = IAudioCaptureClient_GetNextPacketSize(t->source, &frames);
        if (FAILED(hr) || !frames) return hr;
        BYTE *data;
        DWORD flags;
        UINT64 time;
        hr = IAudioCaptureClient_GetBuffer(t->source, &data, &frames, &flags, NULL, &time);
        if (FAILED(hr)) return hr;
        int64_t at = t->next;
        if (!(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) {
            // Crust: some devices stamp sound up to 200 ms in the future. A packet cannot end after it was read.
            t->offset = max(t->offset, (int64_t)time + (int64_t)frames * SECOND / RATE - now());
            at = to_frame((int64_t)time - t->offset);
        }
        track_push(t, at, flags & AUDCLNT_BUFFERFLAGS_SILENT ? NULL : (const int16_t *)data, frames);
        IAudioCaptureClient_ReleaseBuffer(t->source, frames);
    }
}

int64_t sound_next(int source) {
    AcquireSRWLockShared(&sound_lock);
    int64_t next = source == FROM_MIC ? mic.next : pc.next;
    ReleaseSRWLockShared(&sound_lock);
    return next;
}

// Copies frames of a track, with silence where nothing was recorded. With the lock held.
static void track_get(const Track *t, int64_t at, int frames, int16_t *out) {
    int64_t first = max(t->first, t->next - t->room), end = at + frames;
    uint32_t channels = t->channels;
    while (at < end) {
        int64_t n = end - at;
        if (!t->data || at >= t->next || at < first) {
            if (t->data && at < first) n = min(n, first - at);
            memset(out, 0, (size_t)(n * channels) * 2);
        } else if (at >= t->packed) {
            n = min(min(n, t->next - at), t->size - at % t->size);
            memcpy(out, t->data + at % t->size * channels, (size_t)(n * channels) * 2);
        } else {
            int16_t block[PAST_BLOCK * 2];
            int64_t skip = at % PAST_BLOCK;
            n = min(n, PAST_BLOCK - skip);
            past_get(t->past, at / PAST_BLOCK, block);
            memcpy(out, block + skip * channels, (size_t)(n * channels) * 2);
        }
        at += n;
        out += n * channels;
    }
}

enum { PART = PAST_BLOCK }; // frames looked at in one go

void sound_get(int source, int64_t at, int frames, float *out) {
    int16_t one[PART * 2], other[PART];
    for (int n; frames > 0; at += n, out += n, frames -= n) {
        n = min(frames, PART);
        AcquireSRWLockShared(&sound_lock);
        track_get(source == FROM_MIC ? &mic : &pc, at, n, one);
        if (source == FROM_PC) track_get(&chat, at, n, other);
        ReleaseSRWLockShared(&sound_lock);
        for (int i = 0; i < n; i++) out[i] = (float)(source == FROM_MIC ? one[i] : (one[i * 2] + one[i * 2 + 1]) / 2 + other[i]) / 32768.0f;
    }
}

void bc_sound_device(uint32_t source, const char *id) { widen(id, source == FROM_MIC ? mic.wanted : pc.wanted, 256); }

size_t bc_sound_devices(uint32_t source, uint8_t *out, size_t size) {
    size_t used = 0;
    UINT count = 0;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator *devices = NULL;
    IMMDeviceCollection *all = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&devices)) &&
        SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(devices, source == FROM_MIC ? eCapture : eRender, DEVICE_STATE_ACTIVE, &all)))
        IMMDeviceCollection_GetCount(all, &count);
    for (UINT i = 0; i < count; i++) {
        static const PROPERTYKEY full = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
        IMMDevice *device = NULL;
        IPropertyStore *store = NULL;
        PROPVARIANT name = {0};
        wchar_t *id = NULL, line[640];
        if (SUCCEEDED(IMMDeviceCollection_Item(all, i, &device)) && SUCCEEDED(IMMDevice_GetId(device, &id)) && wcslen(id) < 256 &&
            SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &store)) && SUCCEEDED(IPropertyStore_GetValue(store, &full, &name)) && name.vt == VT_LPWSTR) {
            for (wchar_t *c = name.pwszVal; *c; c++) if (*c < 32) *c = ' ';
            _snwprintf_s(line, 640, _TRUNCATE, L"%s\t%.300s\n", id, name.pwszVal);
            used += (size_t)WideCharToMultiByte(CP_UTF8, 0, line, (int)wcslen(line), (char *)out + used, (int)(size - used), NULL, NULL); // 0 if it is full
        }
        PropVariantClear(&name);
        CoTaskMemFree(id);
        RELEASE(store);
        RELEASE(device);
    }
    RELEASE(all);
    RELEASE(devices);
    if (SUCCEEDED(com)) CoUninitialize();
    return used;
}

// For tests: a 16 kHz mono 16-bit WAV file takes the place of a device, at the speed of a real one, over and over.
static char test_files[2][1024];

void bc_test_sound(uint32_t source, const char *path) {
    Track *t = source == FROM_MIC ? &mic : &pc;
    strcpy_s(test_files[source & 1], 1024, path);
    t->test_file = test_files[source & 1];
}

static DWORD WINAPI test_main(void *track) {
    Track *t = track;
    FILE *f = NULL;
    if (fopen_s(&f, t->test_file, "rb") || !f) {
        logf_("Can't read %s", t->test_file);
        return 1;
    }
    static _Thread_local int16_t in[1600], out[9600];
    int64_t at = to_frame(now());
    while (WaitForSingleObject(stop_event, 20) == WAIT_TIMEOUT) {
        if (at + 4800 > to_frame(now())) continue;
        size_t n = fread(in, 2, 1600, f);
        if (n < 1600) {
            memset(in + n, 0, (1600 - n) * 2);
            fseek(f, 44, SEEK_SET);
        }
        for (int i = 0; i < 4800; i++) {
            for (uint32_t c = 0; c < t->channels; c++) out[i * t->channels + c] = in[i / 3];
        }
        track_push(t, at, out, 4800);
        at += 4800;
    }
    fclose(f);
    return 0;
}

// Takes this program's own chime out of the recorded PC sound. Its samples are known, so what the PC made of them (later,
// louder or softer, a little filtered) can be fitted and subtracted, and the game under it stays.
// Windows can also record without one program, but then keeps only 10 ms, and a busy PC loses pieces of the game's sound.
static void chime_erase(void) {
    enum { TAPS = 24, STEP = 2, SEARCH = RATE * 6 / 10, ALL = SEARCH + CHIME + TAPS * STEP };
    if (!chime_at || to_frame(now()) - chime_at < ALL + RATE / 5) return;
    int64_t from = chime_at;
    const int16_t *wave = chime_samples;
    chime_at = 0;
    float *heard = malloc(ALL * sizeof(float));
    if (!heard) return;
    AcquireSRWLockExclusive(&sound_lock);
    if (from < pc.first || from < pc.packed || from + ALL > pc.next || !pc.data) goto done;
    for (int i = 0; i < ALL; i++) {
        const int16_t *s = pc.data + (from + i) % pc.size * 2;
        heard[i] = (float)s[0] + s[1];
    }
    // Where it starts: every fourth sample is enough for tones this low, then exactly.
    int best = 0;
    for (int fine = 0; fine < 2; fine++) {
        int a = fine ? max(best - 24, 0) : 0, b = fine ? best + 24 : SEARCH, step = fine ? 1 : 4;
        double top = -1;
        for (int at = a; at < b; at += step) {
            double sum = 0;
            for (int i = 0; i < CHIME; i += 8) sum += (double)heard[at + i] * wave[i];
            if (sum > top) { top = sum; best = at; }
        }
    }
    int start = max(best - TAPS * STEP / 2, 0);
    for (int side = 0; side < 2; side++) {
        // Least squares: which mix of slightly shifted copies is closest to what was recorded.
        static double m[TAPS][TAPS + 1];
        memset(m, 0, sizeof m);
        for (int i = 0; i < CHIME + TAPS * STEP; i++) {
            double x[TAPS], y = pc.data[(from + start + i) % pc.size * 2 + side];
            for (int k = 0; k < TAPS; k++) {
                int w = i - k * STEP;
                x[k] = w >= 0 && w < CHIME ? wave[w] : 0;
            }
            for (int k = 0; k < TAPS; k++) {
                for (int l = k; l < TAPS; l++) m[k][l] += x[k] * x[l];
                m[k][TAPS] += x[k] * y;
            }
        }
        double little = m[0][0] * 1e-6;
        for (int k = 0; k < TAPS; k++) {
            for (int l = 0; l < k; l++) m[k][l] = m[l][k];
            m[k][k] += little;
        }
        for (int k = 0; k < TAPS; k++) {
            for (int l = k + 1; l < TAPS; l++) {
                double f = m[l][k] / m[k][k];
                for (int n = k; n <= TAPS; n++) m[l][n] -= f * m[k][n];
            }
        }
        double mix[TAPS];
        for (int k = TAPS - 1; k >= 0; k--) {
            mix[k] = m[k][TAPS];
            for (int l = k + 1; l < TAPS; l++) mix[k] -= m[k][l] * mix[l];
            mix[k] /= m[k][k];
        }
        for (int i = 0; i < CHIME + TAPS * STEP; i++) {
            double y = 0;
            for (int k = 0; k < TAPS; k++) {
                int w = i - k * STEP;
                if (w >= 0 && w < CHIME) y += mix[k] * wave[w];
            }
            int16_t *s = pc.data + (from + start + i) % pc.size * 2 + side;
            *s = (int16_t)min(max(*s - y, -32768), 32767);
        }
    }
done:
    ReleaseSRWLockExclusive(&sound_lock);
    free(heard);
}

// ---- Voice chat on its own ---------------------------------------------------------------------------------
// Windows can record one program with those it started, or all but them. The game is never touched: it is in the second. Windows keeps
// only 10 ms of these, so a thread of its own fetches them as they come, at the priority for sound. Even with a busy CPU
// nothing was lost that way.

enum { TOGETHER = 0, ASKED = 1, APART = 2 };
static volatile LONG split; // who records the PC: audio_main, or chat_main once audio_main has let go
static HANDLE chat_thread;
static volatile LONG game_id; // the game, if only its sound is wanted
static volatile LONG chat_id; // the chat program, looked for by audio_main because chat_main has no time for it

// Whether the default output only exists in software, like that of VoiceMeeter or Sonar. Such a mixer plays everything a second
// time to the real one, and "all but the chat" would have both.
static BOOL mixer_output(void) {
    static const PROPERTYKEY enumerator = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 24};
    IMMDeviceEnumerator *devices = NULL;
    IMMDevice *device = NULL;
    IPropertyStore *store = NULL;
    PROPVARIANT name = {0};
    if (SUCCEEDED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&devices)) &&
        SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(devices, eRender, eConsole, &device)) &&
        SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &store))) IPropertyStore_GetValue(store, &enumerator, &name);
    BOOL soft = name.vt == VT_LPWSTR && !_wcsicmp(name.pwszVal, L"ROOT");
    PropVariantClear(&name);
    RELEASE(store);
    RELEASE(device);
    RELEASE(devices);
    return soft;
}

// The first process of a running chat program, or 0 if it can't be told apart. Its children make the sound.
static DWORD chat_program(void) {
    static DWORD stray; // a game the chat program has started, which would count as chat
    static const wchar_t *const names[] = {L"Discord.exe", L"DiscordPTB.exe", L"DiscordCanary.exe", L"Vesktop.exe", L"TeamSpeak.exe", L"ts3client_win64.exe", L"mumble.exe"};
    enum { MOST = 64 };
    struct { DWORD id, parent; } seen[MOST];
    int count = 0;
    DWORD front = 0;
    if (game_monitor()) GetWindowThreadProcessId(GetForegroundWindow(), &front);
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (all == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W p = {.dwSize = sizeof p};
    for (BOOL more = Process32FirstW(all, &p); more && count < MOST; more = Process32NextW(all, &p)) {
        for (int i = 0; i < (int)(sizeof names / sizeof *names); i++) {
            if (_wcsicmp(p.szExeFile, names[i])) continue;
            seen[count].id = p.th32ProcessID;
            seen[count++].parent = p.th32ParentProcessID;
            break;
        }
    }
    for (int i = 0; i < count; i++) if (seen[i].id == front) front = 0; // the chat itself
    if (front) stray = front;
    for (DWORD id = stray, steps = 0; count && id && steps < 16; steps++) {
        DWORD parent = 0;
        for (BOOL more = Process32FirstW(all, &p); more && !parent; more = Process32NextW(all, &p)) if (p.th32ProcessID == id) parent = p.th32ParentProcessID;
        for (int i = 0; i < count; i++) if (seen[i].id == parent) count = 0;
        id = parent;
    }
    CloseHandle(all);
    if (!count || mixer_output()) return 0;
    for (int i = 0; i < count; i++) {
        BOOL child = FALSE;
        for (int k = 0; k < count; k++) child |= k != i && seen[k].id == seen[i].parent;
        if (!child) return seen[i].id;
    }
    return 0;
}

typedef struct { IActivateAudioInterfaceCompletionHandler handler; HANDLE done; volatile LONG users; } Waiter;
static HRESULT STDMETHODCALLTYPE waiter_query(IActivateAudioInterfaceCompletionHandler *me, REFIID id, void **out) {
    static const GUID agile = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
    static const GUID mine = {0x41d949ab, 0x9862, 0x444a, {0x80, 0xf6, 0xc2, 0x61, 0x33, 0x4d, 0xa5, 0xeb}};
    BOOL known = IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &agile) || IsEqualGUID(id, &mine);
    *out = known ? me : NULL;
    if (known) InterlockedIncrement(&((Waiter *)me)->users);
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE waiter_ref(IActivateAudioInterfaceCompletionHandler *me) { return (ULONG)InterlockedIncrement(&((Waiter *)me)->users); }
static ULONG STDMETHODCALLTYPE waiter_release(IActivateAudioInterfaceCompletionHandler *me) {
    Waiter *w = (Waiter *)me;
    LONG left = InterlockedDecrement(&w->users);
    if (left) return (ULONG)left;
    CloseHandle(w->done);
    free(w);
    return 0;
}
static HRESULT STDMETHODCALLTYPE waiter_done(IActivateAudioInterfaceCompletionHandler *me, IActivateAudioInterfaceAsyncOperation *o) {
    (void)o;
    SetEvent(((Waiter *)me)->done);
    return S_OK;
}

// Gets a track ready to record what a program and its children play, or all but that.
static HRESULT track_open_program(Track *t, DWORD program, BOOL only, HANDLE ready) {
    static IActivateAudioInterfaceCompletionHandlerVtbl table = {waiter_query, waiter_ref, waiter_release, waiter_done};
    Waiter *waiter = calloc(1, sizeof *waiter); // Windows has it too, because a late answer may still use it
    if (!waiter) return E_OUTOFMEMORY;
    waiter->handler.lpVtbl = &table;
    waiter->users = 1;
    waiter->done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!waiter->done) return free(waiter), E_OUTOFMEMORY;
    HRESULT hr, result = E_FAIL;
    int where = 0;
    IActivateAudioInterfaceAsyncOperation *operation = NULL;
    IUnknown *made = NULL;
    AUDIOCLIENT_ACTIVATION_PARAMS wish = {.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK};
    wish.ProcessLoopbackParams.TargetProcessId = program;
    wish.ProcessLoopbackParams.ProcessLoopbackMode = only ? PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE : PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT packed = {.vt = VT_BLOB, .blob = {sizeof wish, (BYTE *)&wish}};
    TRY(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, &IID_IAudioClient, &packed, &waiter->handler, &operation));
    if (WaitForSingleObject(waiter->done, 5000) != WAIT_OBJECT_0) {
        operation = NULL;
        TRY(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    }
    TRY(operation->lpVtbl->GetActivateResult(operation, &result, &made));
    TRY(result);
    TRY(IUnknown_QueryInterface(made, &IID_IAudioClient, (void **)&t->client));
    WAVEFORMATEX format = {.wFormatTag = WAVE_FORMAT_PCM, .nChannels = (WORD)t->channels, .nSamplesPerSec = RATE,
                           .nAvgBytesPerSec = RATE * t->channels * 2, .nBlockAlign = (WORD)(t->channels * 2), .wBitsPerSample = 16};
    TRY(IAudioClient_Initialize(t->client, AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, SECOND, 0, &format, NULL));
    TRY(IAudioClient_SetEventHandle(t->client, ready));
    TRY(IAudioClient_GetService(t->client, &IID_IAudioCaptureClient, (void **)&t->source));
    t->offset = 0;
done:
    (void)where;
    RELEASE(made);
    RELEASE(operation);
    waiter_release(&waiter->handler);
    if (FAILED(hr)) track_close(t);
    return hr;
}

static void track_free(Track *t) {
    past_close(t->past);
    if (t->data) VirtualFree(t->data, 0, MEM_RELEASE);
    t->past = NULL;
    t->data = NULL;
}

static BOOL track_alloc(Track *t) {
    t->room = (int64_t)(keep + 10) * RATE;
    t->size = LATE + 2 * PAST_BLOCK; // what waits to be packed and one more piece
    t->past = past_open(t->channels, t->room);
    t->data = VirtualAlloc(NULL, (size_t)(t->size * t->channels) * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    t->next = t->first = to_frame(now());
    t->packed = t->first / PAST_BLOCK * PAST_BLOCK;
    if (!t->past || !t->data) track_free(t);
    return t->data != NULL;
}

// Room for the chat only while there is one: a clip of its silence is not worth the memory.
static BOOL chat_room(BOOL wanted) {
    static int64_t last; // when there was one
    if (wanted) last = to_frame(now());
    BOOL old = chat.data && to_frame(now()) - last > chat.room;
    if (!wanted && old) {
        AcquireSRWLockExclusive(&sound_lock);
        track_free(&chat);
        ReleaseSRWLockExclusive(&sound_lock);
    } else if (wanted && !chat.data) {
        AcquireSRWLockExclusive(&sound_lock);
        track_alloc(&chat);
        ReleaseSRWLockExclusive(&sound_lock);
    }
    return chat.data != NULL;
}

// Records the chat, if there is one, and the game or else all but the chat, until one of them ends or something breaks.
static HRESULT chat_record(DWORD id, DWORD game, HANDLE program, HANDLE heard, HANDLE rest) {
    HRESULT hr;
    int where = 0;
    Track other = {.channels = 2}; // pc gets these when audio_main has let go of it
    if (id) TRY(track_open_program(&chat, id, TRUE, heard));
    TRY(track_open_program(&other, game ? game : id, game != 0, rest));
    InterlockedExchange(&split, ASKED);
    for (int i = 0; split != APART && i < 200 && !stopping; i++) Sleep(10);
    if (split != APART) TRY(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
    pc.client = other.client;
    pc.source = other.source;
    pc.offset = 0;
    other.client = NULL;
    other.source = NULL;
    TRY(IAudioClient_Start(pc.client));
    if (id) TRY(IAudioClient_Start(chat.client));
    if (id) logf_("Voice chat: recording on its own");
    if (game) logf_("PC sound: only the game");
    HANDLE all[4] = {stop_event, rest, heard, program};
    for (;;) {
        DWORD what = WaitForMultipleObjects(id ? 4 : 2, all, FALSE, 1000);
        if (what == WAIT_OBJECT_0 || what == WAIT_OBJECT_0 + 3 || what == WAIT_FAILED) break;
        TRY(track_read(&pc));
        if (id) TRY(track_read(&chat));
        if ((DWORD)chat_id != id || (DWORD)game_id != game) break;
    }
    if (id) chat_room(TRUE);
done:
    (void)where;
    if (split == APART) track_close(&pc);
    track_close(&other);
    track_close(&chat);
    InterlockedExchange(&split, TOGETHER);
    return hr;
}

static DWORD WINAPI chat_main(void *unused) {
    (void)unused;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HANDLE heard = CreateEventW(NULL, FALSE, FALSE, NULL), rest = CreateEventW(NULL, FALSE, FALSE, NULL);
    HRESULT last = S_OK;
    DWORD pause = 1000;
    while (WaitForSingleObject(stop_event, pause) == WAIT_TIMEOUT) {
        pause = 1000;
        DWORD id = (DWORD)chat_id, game = (DWORD)game_id, task = 0;
        HANDLE program = id ? OpenProcess(SYNCHRONIZE, FALSE, id) : NULL; // never the game
        if (!program || !chat_room(TRUE)) {
            chat_room(FALSE);
            id = 0;
        }
        if (id || game) {
            HANDLE fast = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
            HRESULT hr = chat_record(id, game, program, heard, rest);
            if (fast) AvRevertMmThreadCharacteristics(fast);
            if (FAILED(hr) && hr != last) logf_("Sound of one program: error 0x%08lx, trying again", hr);
            if (FAILED(hr)) pause = 10000;
            last = hr;
            if (id && WaitForSingleObject(program, 0) == WAIT_OBJECT_0) InterlockedCompareExchange(&chat_id, 0, (LONG)id);
        }
        if (program) CloseHandle(program);
    }
    CloseHandle(heard);
    CloseHandle(rest);
    CoUninitialize();
    return 0;
}

static DWORD WINAPI audio_main(void *unused) {
    (void)unused;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *devices = NULL;
    Track *tracks[2] = {&pc, cfg.mic ? &mic : NULL};
    for (int i = 0; i < 2; i++) {
        if (tracks[i] && tracks[i]->test_file) {
            CloseHandle(CreateThread(NULL, 0, test_main, tracks[i], 0, NULL));
            tracks[i] = NULL;
        }
    }
    // Windows keeps a second of sound, so ten looks a second lose nothing and cost next to no CPU.
    for (uint32_t turn = 0; WaitForSingleObject(stop_event, 100) == WAIT_TIMEOUT; turn++) {
        if (chat_thread && turn % 30 == 0) {
            DWORD game = cfg.pc_sound == BC_PC_ALL ? 0 : control_game();
            // All that a chosen device plays can only be recorded together.
            BOOL apart = cfg.pc_sound == BC_PC_GAME ? FALSE : game ? TRUE : cfg.tracks && !pc.wanted[0];
            DWORD talk = apart ? chat_program() : 0;
            InterlockedExchange(&game_id, (LONG)game);
            InterlockedExchange(&chat_id, (LONG)talk);
        }
        if (!devices) CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&devices);
        for (int i = 0; i < 2; i++) {
            Track *t = tracks[i];
            if (!t) continue;
            HRESULT hr = S_OK;
            BOOL mine = t != &pc || split == TOGETHER;
            if (!mine && split == ASKED) {
                track_read(t);
                track_close(t);
                InterlockedCompareExchange(&split, APART, ASKED);
            }
            if (mine && (turn % 10 == 0 || (t == &pc && !t->client && !t->last_error)) && devices) hr = track_follow(t, devices);
            if (mine && SUCCEEDED(hr)) hr = track_read(t);
            if (FAILED(hr)) {
                if (hr != t->last_error) logf_("%s: error 0x%08lx, trying again", t->name, hr);
                t->last_error = hr;
                track_close(t);
            }
            // Nothing arrives while the PC is silent.
            int64_t heard = to_frame(now());
            if (heard - t->next > RATE / 5) {
                AcquireSRWLockExclusive(&sound_lock);
                track_silence_until(t, heard - RATE / 10);
                ReleaseSRWLockExclusive(&sound_lock);
            }
        }
        if (chat.data) { // after the program has ended too
            AcquireSRWLockExclusive(&sound_lock);
            if (chat.data) track_silence_until(&chat, to_frame(now()) - RATE / 5);
            ReleaseSRWLockExclusive(&sound_lock);
        }
        if (!GetEnvironmentVariableW(L"BLIP_KEEP_CHIME", NULL, 0)) chime_erase(); // set to test the test
    }
    if (chat_thread) WaitForSingleObject(chat_thread, 2000);
    track_close(&pc);
    track_close(&mic);
    RELEASE(devices);
    CoUninitialize();
    return 0;
}

enum { GAME = 0, CHAT = 1, MIC = 2, STEMS = 3 };

// Copies what one source played into 16-bit stereo. `clean` replaces the microphone if it is not NULL.
static void sound_part(int which, int64_t at, int16_t *out, int frames, const float *clean) {
    const Track *t = which == GAME ? &pc : which == CHAT ? &chat : &mic;
    if (which == MIC && clean) {
        for (int i = 0; i < frames; i++) out[i * 2] = out[i * 2 + 1] = (int16_t)min(max((int)lrintf(clean[i] * 32768), -32768), 32767);
        return;
    }
    AcquireSRWLockShared(&sound_lock);
    track_get(t, at, frames, out);
    ReleaseSRWLockShared(&sound_lock);
    if (t->channels == 1) for (int i = frames - 1; i >= 0; i--) out[i * 2] = out[i * 2 + 1] = out[i];
}

// Something was said or played. Not exactly zero: some programs send a little dither.
static BOOL sound_any(int which, int64_t from, int64_t to) {
    const Track *t = which == GAME ? &pc : which == CHAT ? &chat : &mic;
    BOOL any = FALSE;
    int16_t s[PART * 2];
    for (int64_t at = from, n; at < to && !any; at += n) {
        n = min(to - at, PART);
        AcquireSRWLockShared(&sound_lock);
        track_get(t, at, (int)n, s);
        ReleaseSRWLockShared(&sound_lock);
        for (int64_t i = (7 - (at - from) % 7) % 7 * t->channels; i < n * t->channels && !any; i += 7 * t->channels)
            any = abs(s[i]) > 8 || abs(s[i + t->channels - 1]) > 8;
    }
    return any;
}

// ---- Encoder ---------------------------------------------------------------------------------------------

typedef struct {
    IMFActivate *activate;
    IMFTransform *transform;
    IMFMediaEventGenerator *events;
    IMFVideoSampleAllocatorEx *textures;
    int wanted; // how many frames it has asked for
    Format *format;
    BOOL have_header;
} Encoder;

static const GUID *subtype_of(uint32_t codec) {
    return codec == BC_AV1 ? &MFVideoFormat_AV1 : codec == BC_HEVC ? &MFVideoFormat_HEVC : &MFVideoFormat_H264;
}

static HRESULT set_video(IMFMediaType *t, const Format *f) {
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_SIZE, (UINT64)f->width << 32 | f->height);
    IMFMediaType_SetUINT64(t, &MF_MT_FRAME_RATE, (UINT64)f->fps << 32 | 1);
    IMFMediaType_SetUINT64(t, &MF_MT_PIXEL_ASPECT_RATIO, 1ULL << 32 | 1);
    IMFMediaType_SetUINT32(t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT32(t, &MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    IMFMediaType_SetUINT32(t, &MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    IMFMediaType_SetUINT32(t, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    return IMFMediaType_SetUINT32(t, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
}

static void set_codec(ICodecAPI *codec, const GUID *key, VARTYPE type, ULONG value) {
    VARIANT v;
    VariantInit(&v);
    v.vt = type;
    if (type == VT_BOOL) v.boolVal = value ? VARIANT_TRUE : VARIANT_FALSE; else v.ulVal = value;
    ICodecAPI_SetValue(codec, key, &v); // brands support different settings, so a refused one is skipped
}

static HRESULT encoder_open(Encoder *e, IMFActivate *activate, ID3D11Device *device) {
    HRESULT hr;
    int where = 0;
    Format *f = e->format;
    IMFAttributes *attributes = NULL, *wants = NULL;
    IMFDXGIDeviceManager *manager = NULL;
    ICodecAPI *codec = NULL;
    IMFMediaType *output = NULL, *input = NULL;
    UINT token;

    e->wanted = 0;
    e->activate = activate;
    IMFActivate_AddRef(activate);
    TRY(IMFActivate_ActivateObject(activate, &IID_IMFTransform, (void **)&e->transform));
    TRY(MFCreateDXGIDeviceManager(&token, &manager));
    TRY(IMFDXGIDeviceManager_ResetDevice(manager, (IUnknown *)device, token));
    TRY(IMFTransform_GetAttributes(e->transform, &attributes));
    TRY(IMFAttributes_SetUINT32(attributes, &MF_TRANSFORM_ASYNC_UNLOCK, 1));
    TRY(IMFTransform_ProcessMessage(e->transform, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)manager));

    TRY(IMFTransform_QueryInterface(e->transform, &IID_ICodecAPI, (void **)&codec));
    set_codec(codec, &CODECAPI_AVEncCommonRateControlMode, VT_UI4, eAVEncCommonRateControlMode_PeakConstrainedVBR);
    set_codec(codec, &CODECAPI_AVEncCommonMeanBitRate, VT_UI4, f->bitrate);
    set_codec(codec, &CODECAPI_AVEncCommonMaxBitRate, VT_UI4, f->bitrate); // Crust: a match would sit at a higher limit
    set_codec(codec, &CODECAPI_AVEncMPVGOPSize, VT_UI4, f->fps);           // a keyframe every second
    set_codec(codec, &CODECAPI_AVEncMPVDefaultBPictureCount, VT_UI4, 0);
    set_codec(codec, &CODECAPI_AVLowLatencyMode, VT_BOOL, 1);

    TRY(MFCreateMediaType(&output));
    set_video(output, f);
    IMFMediaType_SetGUID(output, &MF_MT_SUBTYPE, subtype_of(f->codec));
    IMFMediaType_SetUINT32(output, &MF_MT_AVG_BITRATE, f->bitrate);
    if (f->codec == BC_H264) IMFMediaType_SetUINT32(output, &MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    if (f->codec == BC_HEVC) IMFMediaType_SetUINT32(output, &MF_MT_MPEG2_PROFILE, eAVEncH265VProfile_Main_420_8);
    TRY(IMFTransform_SetOutputType(e->transform, 0, output, 0));
    TRY(MFCreateMediaType(&input));
    set_video(input, f);
    IMFMediaType_SetGUID(input, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    TRY(IMFTransform_SetInputType(e->transform, 0, input, 0));

    // Hands out textures the encoder is done with, so none is overwritten in use.
    TRY(MFCreateVideoSampleAllocatorEx(&IID_IMFVideoSampleAllocatorEx, (void **)&e->textures));
    TRY(IMFVideoSampleAllocatorEx_SetDirectXManager(e->textures, (IUnknown *)manager));
    TRY(MFCreateAttributes(&wants, 1));
    IMFAttributes_SetUINT32(wants, &MF_SA_D3D11_BINDFLAGS, D3D11_BIND_RENDER_TARGET);
    TRY(IMFVideoSampleAllocatorEx_InitializeSampleAllocatorEx(e->textures, 2, 10, wants, input));

    TRY(IMFTransform_QueryInterface(e->transform, &IID_IMFMediaEventGenerator, (void **)&e->events));
    TRY(IMFTransform_ProcessMessage(e->transform, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    TRY(IMFTransform_ProcessMessage(e->transform, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
done:
    if (FAILED(hr)) logf_("Encoder refused at line %d: 0x%08lx", where, hr);
    RELEASE(wants);
    RELEASE(input);
    RELEASE(output);
    RELEASE(codec);
    RELEASE(attributes);
    RELEASE(manager);
    return hr;
}

// Copies the units that describe the stream out of the first keyframe.
static void find_header(Format *f, const uint8_t *d, uint32_t size) {
    f->header_size = 0;
    if (f->codec == BC_AV1) return; // the sequence header OBU stays in every keyframe
    for (uint32_t i = 0; i + 3 < size;) {
        if (d[i] || d[i + 1] || d[i + 2] != 1) { i++; continue; }
        uint32_t end = i + 3;
        while (end + 2 < size && (d[end] || d[end + 1] || d[end + 2] > 1)) end++;
        if (end + 2 >= size) end = size;
        int type = f->codec == BC_HEVC ? d[i + 3] >> 1 & 63 : d[i + 3] & 31;
        BOOL wanted = f->codec == BC_HEVC ? type >= 32 && type <= 34 : type == 7 || type == 8;
        if (wanted && f->header_size + 1 + end - i <= sizeof f->header) {
            f->header[f->header_size++] = 0;
            memcpy(f->header + f->header_size, d + i, end - i);
            f->header_size += end - i;
        }
        i = end;
    }
}

static HRESULT encoder_take(Encoder *e, BOOL keep) {
    MFT_OUTPUT_DATA_BUFFER out = {0};
    DWORD status = 0;
    HRESULT hr = IMFTransform_ProcessOutput(e->transform, 0, 1, &out, &status);
    RELEASE(out.pEvents);
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        IMFMediaType *type = NULL;
        hr = IMFTransform_GetOutputAvailableType(e->transform, 0, 0, &type);
        if (SUCCEEDED(hr)) hr = IMFTransform_SetOutputType(e->transform, 0, type, 0);
        RELEASE(type);
        return hr;
    }
    if (FAILED(hr) || !out.pSample) return hr;
    IMFMediaBuffer *buffer = NULL;
    hr = IMFSample_ConvertToContiguousBuffer(out.pSample, &buffer);
    BYTE *data;
    DWORD size;
    if (SUCCEEDED(hr)) hr = IMFMediaBuffer_Lock(buffer, &data, NULL, &size);
    if (SUCCEEDED(hr)) {
        LONGLONG pts = 0;
        UINT32 key = 0;
        IMFSample_GetSampleTime(out.pSample, &pts);
        IMFSample_GetUINT32(out.pSample, &MFSampleExtension_CleanPoint, &key);
        if (keep && !e->have_header && key) {
            find_header(e->format, data, size);
            e->have_header = e->format->header_size || e->format->codec == BC_AV1;
        }
        if (keep && e->have_header) ring_push(e->format, pts, key, data, size);
        IMFMediaBuffer_Unlock(buffer);
    }
    RELEASE(buffer);
    RELEASE(out.pSample);
    return hr;
}

// Collects finished frames without waiting. Sets `drained` when the encoder has given everything back.
static HRESULT encoder_poll(Encoder *e, BOOL keep, BOOL *drained) {
    for (;;) {
        IMFMediaEvent *event = NULL;
        HRESULT hr = IMFMediaEventGenerator_GetEvent(e->events, MF_EVENT_FLAG_NO_WAIT, &event), status = S_OK;
        if (hr == MF_E_NO_EVENTS_AVAILABLE) return S_OK;
        if (FAILED(hr)) return hr;
        MediaEventType type = MEUnknown;
        IMFMediaEvent_GetType(event, &type);
        IMFMediaEvent_GetStatus(event, &status);
        RELEASE(event);
        if (FAILED(status)) return status;
        if (type == METransformNeedInput) e->wanted++;
        if (type == METransformHaveOutput) hr = encoder_take(e, keep);
        if (type == METransformDrainComplete && drained) *drained = TRUE;
        if (FAILED(hr)) return hr;
    }
}

static void encoder_close(Encoder *e) {
    if (e->transform && e->events) {
        // Crust: closing an encoder that still works on its own threads crashes the app. A broken driver may never answer.
        IMFTransform_ProcessMessage(e->transform, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        IMFTransform_ProcessMessage(e->transform, MFT_MESSAGE_COMMAND_DRAIN, 0);
        BOOL drained = FALSE;
        for (int64_t deadline = now() + 2 * SECOND; !drained && now() < deadline;) {
            if (FAILED(encoder_poll(e, TRUE, &drained))) break;
            if (!drained) Sleep(1);
        }
        IMFTransform_ProcessMessage(e->transform, MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        Sleep(50); // the driver says it is done a moment before its thread has left the encoder
    }
    if (e->activate) IMFActivate_ShutdownObject(e->activate);
    RELEASE(e->events);
    RELEASE(e->textures);
    RELEASE(e->transform);
    RELEASE(e->activate);
}

// A bitrate that looks good: 20 Mbps for H.264 at 1080p60. The newer codecs need less for the same picture.
uint32_t bc_auto_mbps(uint32_t width, uint32_t height, uint32_t fps, uint32_t codec) {
    double rate = 20 * pow(width * (double)height / (1920 * 1080), 0.75) * pow(fps / 60.0, 0.6);
    rate *= codec == BC_AV1 ? 0.5 : codec == BC_HEVC ? 0.67 : 1;
    return (uint32_t)max(2, lround(rate));
}

// Windows can record HEVC and AV1 on any card that can, but not every Windows can play them again.
static BOOL can_play(uint32_t codec) {
    if (codec == BC_H264) return TRUE;
    IMFActivate **found = NULL;
    UINT32 count = 0;
    MFT_REGISTER_TYPE_INFO in = {MFMediaType_Video, *subtype_of(codec)};
    MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_ALL, &in, NULL, &found, &count);
    for (UINT32 i = 0; i < count; i++) RELEASE(found[i]);
    CoTaskMemFree(found);
    if (!count) logf_("This Windows can't play this codec, so clips are H.264.");
    return count > 0;
}

// Opens the best encoder of the graphics card that owns the device.
static HRESULT encoder_create(Encoder *e, ID3D11Device *device, LUID luid, uint32_t width, uint32_t height) {
    static const char *names[] = {"H.264", "HEVC", "AV1"};
    HRESULT hr = MF_E_TOPO_CODEC_NOT_FOUND;
    uint32_t codecs[2] = {cfg.codec, BC_H264};
    for (int c = can_play(cfg.codec) ? 0 : 1; c < (cfg.codec == BC_H264 ? 1 : 2); c++) {
        Format *f = calloc(1, sizeof *f);
        if (!f) return E_OUTOFMEMORY;
        *f = (Format){.width = width, .height = height, .fps = cfg.fps, .codec = codecs[c]};
        f->bitrate = (cfg.mbps ? cfg.mbps : bc_auto_mbps(width, height, cfg.fps, f->codec)) * 1000000;

        IMFAttributes *where = NULL;
        IMFActivate **found = NULL;
        UINT32 count = 0;
        MFT_REGISTER_TYPE_INFO in = {MFMediaType_Video, MFVideoFormat_NV12}, out = {MFMediaType_Video, *subtype_of(f->codec)};
        MFCreateAttributes(&where, 1);
        IMFAttributes_SetBlob(where, &MFT_ENUM_ADAPTER_LUID, (const UINT8 *)&luid, sizeof luid);
        MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, where, &found, &count);
        RELEASE(where);
        BOOL open = FALSE;
        for (UINT32 i = 0; i < count; i++) {
            if (!open) {
                *e = (Encoder){.format = f};
                hr = encoder_open(e, found[i], device);
                open = SUCCEEDED(hr);
                if (!open) encoder_close(e);
            }
            RELEASE(found[i]);
        }
        CoTaskMemFree(found);
        if (open) {
            logf_("Encoder: %s %ux%u at %u FPS, %.1f Mbps", names[f->codec], width, height, f->fps, f->bitrate / 1e6);
            return S_OK;
        }
        free(f);
    }
    return hr;
}

// ---- Capture ---------------------------------------------------------------------------------------------

#define VIEWS 16

typedef struct {
    ID3D11VideoContext1 *context;
    ID3D11VideoDevice *device;
    ID3D11VideoProcessorEnumerator *list;
    ID3D11VideoProcessor *processor;
    ID3D11VideoProcessorInputView *input; // borrowed from `inputs`
    // Windows rotates through a few textures, so their views are made once and kept.
    struct { ID3D11Texture2D *texture; ID3D11VideoProcessorInputView *view; } inputs[VIEWS];
    struct { ID3D11Texture2D *texture; UINT slice; ID3D11VideoProcessorOutputView *view; } outputs[VIEWS];
    int input_count, output_count;
} Converter;

static void converter_forget_inputs(Converter *c) {
    for (int i = 0; i < c->input_count; i++) {
        RELEASE(c->inputs[i].view);
        RELEASE(c->inputs[i].texture);
    }
    c->input_count = 0;
    c->input = NULL;
}

static void converter_forget_outputs(Converter *c) {
    for (int i = 0; i < c->output_count; i++) {
        RELEASE(c->outputs[i].view);
        RELEASE(c->outputs[i].texture);
    }
    c->output_count = 0;
}

static void converter_close(Converter *c) {
    converter_forget_inputs(c);
    converter_forget_outputs(c);
    RELEASE(c->processor);
    RELEASE(c->list);
    RELEASE(c->device);
    RELEASE(c->context);
}

static HRESULT converter_open(Converter *c, ID3D11Device *device, ID3D11DeviceContext *context, Size from,
                              uint32_t width, uint32_t height, BOOL fill) {
    HRESULT hr;
    int where = 0;
    *c = (Converter){0};
    TRY(ID3D11Device_QueryInterface(device, &IID_ID3D11VideoDevice, (void **)&c->device));
    TRY(ID3D11DeviceContext_QueryInterface(context, &IID_ID3D11VideoContext1, (void **)&c->context));
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc = {
        .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, .InputFrameRate = {60, 1},
        .InputWidth = from.Width, .InputHeight = from.Height, .OutputFrameRate = {60, 1},
        .OutputWidth = width, .OutputHeight = height, .Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
    TRY(ID3D11VideoDevice_CreateVideoProcessorEnumerator(c->device, &desc, &c->list));
    TRY(ID3D11VideoDevice_CreateVideoProcessor(c->device, c->list, 0, &c->processor));
    ID3D11VideoContext1_VideoProcessorSetStreamAutoProcessingMode(c->context, c->processor, 0, FALSE);
    if (!fill) { // another monitor with another shape: keep the shape, with black bars
        LONG w = min((LONG)width, (LONG)(height * (uint64_t)from.Width / from.Height)) & ~1;
        LONG h = min((LONG)height, (LONG)(width * (uint64_t)from.Height / from.Width)) & ~1;
        LONG left = ((LONG)width - w) / 2 & ~1, top = ((LONG)height - h) / 2 & ~1;
        RECT area = {left, top, left + w, top + h};
        D3D11_VIDEO_COLOR black = {.RGBA = {0, 0, 0, 1}};
        ID3D11VideoContext1_VideoProcessorSetStreamDestRect(c->context, c->processor, 0, TRUE, &area);
        ID3D11VideoContext1_VideoProcessorSetOutputBackgroundColor(c->context, c->processor, FALSE, &black);
    }
    ID3D11VideoContext1_VideoProcessorSetStreamColorSpace1(c->context, c->processor, 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
    ID3D11VideoContext1_VideoProcessorSetOutputColorSpace1(c->context, c->processor, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
done:
    if (FAILED(hr)) logf_("Converter failed at line %d: 0x%08lx", where, hr);
    return hr;
}

static HRESULT converter_input(Converter *c, ID3D11Texture2D *texture) {
    for (int i = 0; i < c->input_count; i++) {
        if (c->inputs[i].texture == texture) {
            c->input = c->inputs[i].view;
            return S_OK;
        }
    }
    if (c->input_count == VIEWS) converter_forget_inputs(c);
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc = {.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D};
    ID3D11VideoProcessorInputView *view = NULL;
    HRESULT hr = ID3D11VideoDevice_CreateVideoProcessorInputView(c->device, (ID3D11Resource *)texture, c->list, &desc, &view);
    if (FAILED(hr)) return hr;
    ID3D11Texture2D_AddRef(texture);
    c->inputs[c->input_count].texture = texture;
    c->inputs[c->input_count++].view = view;
    c->input = view;
    return S_OK;
}

static HRESULT converter_run(Converter *c, ID3D11Texture2D *texture, UINT slice) {
    ID3D11VideoProcessorOutputView *view = NULL;
    for (int i = 0; i < c->output_count && !view; i++) {
        if (c->outputs[i].texture == texture && c->outputs[i].slice == slice) view = c->outputs[i].view;
    }
    if (!view) {
        if (c->output_count == VIEWS) converter_forget_outputs(c);
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC desc = {.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
        if (slice) {
            desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray.FirstArraySlice = slice;
            desc.Texture2DArray.ArraySize = 1;
        }
        HRESULT hr = ID3D11VideoDevice_CreateVideoProcessorOutputView(c->device, (ID3D11Resource *)texture, c->list, &desc, &view);
        if (FAILED(hr)) return hr;
        ID3D11Texture2D_AddRef(texture);
        c->outputs[c->output_count].texture = texture;
        c->outputs[c->output_count].slice = slice;
        c->outputs[c->output_count++].view = view;
    }
    D3D11_VIDEO_PROCESSOR_STREAM stream = {.Enable = TRUE, .pInputSurface = c->input};
    return ID3D11VideoContext1_VideoProcessorBlt(c->context, c->processor, view, 0, 1, &stream);
}

typedef struct {
    Pool *pool;
    Session *session;
    Frame *frame; // held until the next one: with one of two buffers taken, Windows copies the screen once per frame
    Size size;
    Converter converter;
} Capture;

static void close_winrt(void *object) {
    Closable *closable = NULL;
    if (object && SUCCEEDED(IUnknown_QueryInterface((IUnknown *)object, &ID_Closable, (void **)&closable))) {
        __x_ABI_CWindows_CFoundation_CIClosable_Close(closable);
        RELEASE(closable);
    }
}

static void capture_drop_frame(Capture *c) {
    close_winrt(c->frame);
    RELEASE(c->frame);
}

static void capture_close(Capture *c) {
    capture_drop_frame(c);
    close_winrt(c->session);
    close_winrt(c->pool);
    RELEASE(c->session);
    RELEASE(c->pool);
    converter_close(&c->converter);
}

static HRESULT factory(const wchar_t *name, REFIID id, void **out) {
    HSTRING text = NULL;
    HRESULT hr = WindowsCreateString(name, (UINT32)wcslen(name), &text);
    if (SUCCEEDED(hr)) hr = RoGetActivationFactory(text, id, out);
    WindowsDeleteString(text);
    return hr;
}

static HRESULT capture_open(Capture *c, HMONITOR monitor, WinrtDevice *winrt) {
    HRESULT hr;
    int where = 0;
    ItemInterop *interop = NULL;
    PoolStatics *pools = NULL;
    Item *item = NULL;
    Session3 *border = NULL;
    Session5 *pace = NULL;
    *c = (Capture){0};
    TRY(factory(L"Windows.Graphics.Capture.GraphicsCaptureItem", &ID_ItemInterop, (void **)&interop));
    TRY(interop->lpVtbl->CreateForMonitor(interop, monitor, &ID_Item, (void **)&item));
    TRY(__x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureItem_get_Size(item, &c->size));
    TRY(factory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", &ID_PoolStatics, (void **)&pools));
    TRY(__x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePoolStatics2_CreateFreeThreaded(
        pools, winrt, DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, c->size, &c->pool));
    TRY(__x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePool_CreateCaptureSession(c->pool, item, &c->session));
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)c->session, &ID_Session3, (void **)&border))) {
        __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession3_put_IsBorderRequired(border, FALSE);
    }
    // Crust: by default Windows waits 16.7 ms rounded up to a screen refresh, which is too few pictures at 144 Hz or more.
    if (SUCCEEDED(IUnknown_QueryInterface((IUnknown *)c->session, &ID_Session5, (void **)&pace))) {
        TimeSpan half = {SECOND / cfg.fps / 2};
        __x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession5_put_MinUpdateInterval(pace, half);
    }
done:
    if (FAILED(hr)) logf_("Capture failed at line %d: 0x%08lx", where, hr);
    RELEASE(pace);
    RELEASE(border);
    RELEASE(item);
    RELEASE(pools);
    RELEASE(interop);
    return hr;
}

// ---- Which screen, which graphics card -------------------------------------------------------------------

HMONITOR primary_monitor(void) { return MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTOPRIMARY); }

// The picture the panel is made for, whatever the resolution is now. 0 if unknown.
static Size panel_size(HMONITOR monitor) {
    MONITORINFOEXW info = {.cbSize = sizeof info};
    static DISPLAYCONFIG_PATH_INFO paths[32];
    static DISPLAYCONFIG_MODE_INFO modes[64];
    UINT32 path_count = 32, mode_count = 64;
    Size none = {0};
    if (!GetMonitorInfoW(monitor, (MONITORINFO *)&info) ||
        QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths, &mode_count, modes, NULL)) return none;
    for (UINT32 i = 0; i < path_count; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name = {.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof name,
                                                            paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id}};
        DISPLAYCONFIG_TARGET_PREFERRED_MODE best = {.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE, sizeof best,
                                                               paths[i].targetInfo.adapterId, paths[i].targetInfo.id}};
        if (DisplayConfigGetDeviceInfo(&name.header) || wcscmp(name.viewGdiDeviceName, info.szDevice)) continue;
        if (DisplayConfigGetDeviceInfo(&best.header)) return none;
        BOOL turned = paths[i].targetInfo.rotation == DISPLAYCONFIG_ROTATION_ROTATE90 || paths[i].targetInfo.rotation == DISPLAYCONFIG_ROTATION_ROTATE270;
        return turned ? (Size){(INT32)best.height, (INT32)best.width} : (Size){(INT32)best.width, (INT32)best.height};
    }
    return none;
}

static BOOL monitor_lives(HMONITOR m) {
    MONITORINFO info = {.cbSize = sizeof info};
    return m && GetMonitorInfoW(m, &info);
}

// The screen a game covers completely, or NULL. Asks Windows about windows, never the game itself.
HMONITOR game_monitor(void) {
    HWND window = GetForegroundWindow();
    wchar_t name[32] = L"";
    RECT r;
    MONITORINFO info = {.cbSize = sizeof info};
    if (!window || window == GetShellWindow() || !GetWindowRect(window, &r)) return NULL;
    GetClassNameW(window, name, 32);
    if (!wcscmp(name, L"WorkerW") || !wcscmp(name, L"Progman") || !wcscmp(name, L"XamlExplorerHostIslandWindow")) return NULL;
    // An ordinary window that is maximized, like Blip's own, covers a screen without a taskbar too.
    if (IsZoomed(window) && GetWindowLongW(window, GWL_STYLE) & WS_THICKFRAME) return NULL;
    HMONITOR m = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    if (!m || !GetMonitorInfoW(m, &info)) return NULL;
    RECT s = info.rcMonitor;
    return r.left <= s.left && r.top <= s.top && r.right >= s.right && r.bottom >= s.bottom ? m : NULL;
}

static HRESULT adapter_of(HMONITOR monitor, IDXGIAdapter1 **out, DXGI_ADAPTER_DESC1 *desc) {
    IDXGIFactory1 *f = NULL;
    HRESULT hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f);
    *out = NULL;
    if (FAILED(hr)) return hr;
    IDXGIAdapter1 *adapter = NULL;
    for (UINT i = 0; !*out && SUCCEEDED(IDXGIFactory1_EnumAdapters1(f, i, &adapter)); i++) {
        IDXGIOutput *output = NULL;
        for (UINT j = 0; !*out && SUCCEEDED(IDXGIAdapter1_EnumOutputs(adapter, j, &output)); j++) {
            DXGI_OUTPUT_DESC o;
            if (SUCCEEDED(IDXGIOutput_GetDesc(output, &o)) && o.Monitor == monitor) {
                *out = adapter;
                IDXGIAdapter1_AddRef(adapter);
                IDXGIAdapter1_GetDesc1(adapter, desc);
            }
            RELEASE(output);
        }
        RELEASE(adapter);
    }
    RELEASE(f);
    return *out ? S_OK : DXGI_ERROR_NOT_FOUND;
}

// ---- Video thread ----------------------------------------------------------------------------------------

static volatile LONG count_frames, count_fresh, count_late, count_refused, count_sessions, count_rebuilds;

// Records until something breaks or the picture moves to another graphics card. The replay outlives this.
static HRESULT record(HMONITOR monitor, HANDLE timer) {
    HRESULT hr;
    int where = 0;
    IDXGIAdapter1 *adapter = NULL;
    DXGI_ADAPTER_DESC1 card;
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    ID3D10Multithread *threads = NULL;
    IDXGIDevice *dxgi = NULL;
    IInspectable *inspectable = NULL;
    WinrtDevice *winrt = NULL;
    Capture capture = {0};
    Encoder encoder = {0};

    TRY(adapter_of(monitor, &adapter, &card));
    // Crust: the driver's helper thread costs more than this little work is worth.
    TRY(D3D11CreateDevice((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                          D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS | D3D11_CREATE_DEVICE_BGRA_SUPPORT |
                              D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                          NULL, 0, D3D11_SDK_VERSION, &device, NULL, &context));
    TRY(ID3D11Device_QueryInterface(device, &IID_ID3D10Multithread, (void **)&threads));
    ID3D10Multithread_SetMultithreadProtected(threads, TRUE); // the encoder has threads of its own
    TRY(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi));
    TRY(CreateDirect3D11DeviceFromDXGIDevice(dxgi, &inspectable));
    TRY(IInspectable_QueryInterface(inspectable, &ID_WinrtDevice, (void **)&winrt));

    TRY(capture_open(&capture, monitor, winrt));
    uint32_t width = capture.size.Width & ~1, height = capture.size.Height & ~1;
    Size panel = panel_size(monitor);
    if (panel.Width > 0 && abs(panel.Width * capture.size.Height - capture.size.Width * panel.Height) > panel.Height * 16) {
        // Started while a game already runs in 4:3. The panel stretches that, so the video does too, like when the game
        // starts later.
        width = (uint32_t)((int64_t)height * panel.Width / panel.Height) & ~1u;
    }
    if (cfg.height && cfg.height < height) {
        width = (uint32_t)((uint64_t)width * cfg.height / height) & ~1u;
        height = cfg.height & ~1u;
    }
    TRY(converter_open(&capture.converter, device, context, capture.size, width, height, TRUE));
    TRY(encoder_create(&encoder, device, card.AdapterLuid, width, height));
    TRY(__x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession_StartCapture(capture.session));
    InterlockedIncrement(&count_sessions);
    quiet = FALSE;
    logf_("Capturing %dx%d on %ls", capture.size.Width, capture.size.Height, card.Description);

    HMONITOR first = monitor;
    int64_t start = now(), frame = 0;
    int elsewhere = 0; // seconds that a game has covered another screen
    while (!stopping) {
        // After falling behind, skip to the current frame instead of rushing through old ones.
        int64_t next = max(frame + 1, (now() - start) * cfg.fps / SECOND);
        if (next - frame > 2 * cfg.fps) {
            bc_log("The PC was asleep or stuck. Starting over, with the replay kept.");
            goto done;
        }
        InterlockedAdd(&count_late, (LONG)(next - frame - 1));
        BOOL new_second = next / cfg.fps != frame / cfg.fps;
        frame = next;
        InterlockedIncrement(&count_frames);
        int64_t pts = start + frame * SECOND / cfg.fps, left = pts - now();
        if (left > 0) {
            LARGE_INTEGER due = {.QuadPart = -left};
            SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
            WaitForSingleObject(timer, 1000);
        }

        BOOL resized = FALSE;
        for (int i = 0; i < 3 && !resized; i++) {
            Frame *f = NULL;
            if (FAILED(__x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePool_TryGetNextFrame(capture.pool, &f)) || !f) break;
            Size size;
            WinrtSurface *surface = NULL;
            DxgiAccess *access = NULL;
            ID3D11Texture2D *texture = NULL;
            hr = __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame_get_ContentSize(f, &size);
            resized = SUCCEEDED(hr) && (size.Width != capture.size.Width || size.Height != capture.size.Height);
            if (resized) {
                capture.size = size;
            } else {
                if (SUCCEEDED(hr)) hr = __x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFrame_get_Surface(f, &surface);
                if (SUCCEEDED(hr)) hr = IUnknown_QueryInterface((IUnknown *)surface, &ID_DxgiAccess, (void **)&access);
                if (SUCCEEDED(hr)) hr = access->lpVtbl->GetInterface(access, &IID_ID3D11Texture2D, (void **)&texture);
                if (SUCCEEDED(hr)) hr = converter_input(&capture.converter, texture);
            }
            RELEASE(texture);
            RELEASE(access);
            RELEASE(surface);
            capture_drop_frame(&capture);
            capture.frame = f;
            if (FAILED(hr)) { where = __LINE__; goto done; }
            if (!resized) InterlockedIncrement(&count_fresh);
        }
        if (resized) {
            // The video keeps its size and the encoder keeps running, so the replay survives a new resolution.
            capture_drop_frame(&capture);
            converter_close(&capture.converter);
            TRY(__x_ABI_CWindows_CGraphics_CCapture_CIDirect3D11CaptureFramePool_Recreate(
                capture.pool, winrt, DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, capture.size));
            TRY(converter_open(&capture.converter, device, context, capture.size, width, height, monitor == first));
            InterlockedIncrement(&count_rebuilds);
            logf_("The screen is now %dx%d. The replay goes on.", capture.size.Width, capture.size.Height);
        }

        TRY(encoder_poll(&encoder, TRUE, NULL));
        // A still screen is encoded again, so the video keeps a constant frame rate for editors.
        if (capture.frame && capture.converter.input) {
            IMFSample *sample = NULL;
            // Never wait for a busy encoder: that would slow the game down.
            hr = encoder.wanted > 0 ? IMFVideoSampleAllocatorEx_AllocateSample(encoder.textures, &sample) : MF_E_SAMPLEALLOCATOR_EMPTY;
            if (hr == MF_E_SAMPLEALLOCATOR_EMPTY) {
                InterlockedIncrement(&count_refused);
            } else {
                IMFMediaBuffer *buffer = NULL;
                IMFDXGIBuffer *gpu = NULL;
                ID3D11Texture2D *texture = NULL;
                UINT slice = 0;
                if (SUCCEEDED(hr)) hr = IMFSample_GetBufferByIndex(sample, 0, &buffer);
                if (SUCCEEDED(hr)) hr = IMFMediaBuffer_QueryInterface(buffer, &IID_IMFDXGIBuffer, (void **)&gpu);
                if (SUCCEEDED(hr)) hr = IMFDXGIBuffer_GetResource(gpu, &IID_ID3D11Texture2D, (void **)&texture);
                if (SUCCEEDED(hr)) hr = IMFDXGIBuffer_GetSubresourceIndex(gpu, &slice);
                if (SUCCEEDED(hr)) hr = converter_run(&capture.converter, texture, slice);
                if (SUCCEEDED(hr)) hr = IMFSample_SetSampleTime(sample, pts - SECOND / cfg.fps);
                if (SUCCEEDED(hr)) hr = IMFSample_SetSampleDuration(sample, SECOND / cfg.fps);
                if (SUCCEEDED(hr)) hr = IMFTransform_ProcessInput(encoder.transform, 0, sample, 0);
                RELEASE(texture);
                RELEASE(gpu);
                RELEASE(buffer);
                RELEASE(sample);
                if (FAILED(hr)) { where = __LINE__; goto done; }
                encoder.wanted--;
            }
        }

        if (new_second) {
            TRY(ID3D11Device_GetDeviceRemovedReason(device));
            HMONITOR game = game_monitor(), target = monitor;
            elsewhere = game && game != monitor ? elsewhere + 1 : 0;
            if (elsewhere >= 3) target = game; // not for a quick look at a video on the other screen
            if (!monitor_lives(monitor)) target = primary_monitor();
            if (target != monitor) {
                IDXGIAdapter1 *other = NULL;
                DXGI_ADAPTER_DESC1 d;
                TRY(adapter_of(target, &other, &d));
                RELEASE(other);
                if (memcmp(&d.AdapterLuid, &card.AdapterLuid, sizeof(LUID))) {
                    logf_("The game is on a screen of %ls. Moving there.", d.Description);
                    goto done;
                }
                capture_close(&capture);
                monitor = target;
                elsewhere = 0;
                TRY(capture_open(&capture, monitor, winrt));
                TRY(converter_open(&capture.converter, device, context, capture.size, width, height, monitor == first));
                TRY(__x_ABI_CWindows_CGraphics_CCapture_CIGraphicsCaptureSession_StartCapture(capture.session));
                InterlockedIncrement(&count_rebuilds);
                logf_("Now capturing another screen, %dx%d. The replay goes on.", capture.size.Width, capture.size.Height);
            }
        }
    }
done:
    static HRESULT last_error;
    quiet = FAILED(hr) && hr == last_error; // no usable screen all night must not fill the log
    if (FAILED(hr) && !quiet) logf_("Recording stopped at line %d: 0x%08lx", where, hr);
    last_error = hr;
    encoder_close(&encoder);
    capture_close(&capture);
    RELEASE(winrt);
    RELEASE(inspectable);
    RELEASE(dxgi);
    RELEASE(threads);
    if (context) ID3D11DeviceContext_ClearState(context);
    RELEASE(context);
    RELEASE(device);
    RELEASE(adapter);
    return hr;
}

static DWORD WINAPI video_main(void *unused) {
    (void)unused;
    RoInitialize(RO_INIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); // little work, but on time
    // Precise without raising the timer speed of the whole PC.
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    HMONITOR monitor = primary_monitor();
    while (!stopping) {
        HMONITOR game = game_monitor();
        if (game) monitor = game;
        if (!monitor_lives(monitor)) monitor = primary_monitor();
        // After sleep, a driver update or a crash of the driver it takes a moment until the screen is back.
        if (FAILED(record(monitor, timer))) WaitForSingleObject(stop_event, 1000);
    }
    CloseHandle(timer);
    RoUninitialize();
    return 0;
}

// ---- Saving ----------------------------------------------------------------------------------------------

typedef struct {
    wchar_t path[1024];
    uint32_t count;
    Packet packets[];
} Job;

static HRESULT add_sample(IMFSinkWriter *writer, DWORD stream, int64_t time, int64_t duration, BOOL key,
                          const void *data, uint32_t size) {
    HRESULT hr;
    int where = 0;
    IMFMediaBuffer *buffer = NULL;
    IMFSample *sample = NULL;
    BYTE *to;
    TRY(MFCreateMemoryBuffer(size, &buffer));
    TRY(IMFMediaBuffer_Lock(buffer, &to, NULL, NULL));
    memcpy(to, data, size);
    IMFMediaBuffer_Unlock(buffer);
    IMFMediaBuffer_SetCurrentLength(buffer, size);
    TRY(MFCreateSample(&sample));
    IMFSample_AddBuffer(sample, buffer);
    IMFSample_SetSampleTime(sample, time);
    IMFSample_SetSampleDuration(sample, duration);
    if (key) IMFSample_SetUINT32(sample, &MFSampleExtension_CleanPoint, 1);
    TRY(IMFSinkWriter_WriteSample(writer, stream, sample));
done:
    (void)where;
    RELEASE(sample);
    RELEASE(buffer);
    return hr;
}

static HRESULT audio_type(const GUID *subtype, uint32_t bytes_per_second, IMFMediaType **out) {
    HRESULT hr = MFCreateMediaType(out);
    if (FAILED(hr)) return hr;
    IMFMediaType_SetGUID(*out, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(*out, &MF_MT_SUBTYPE, subtype);
    IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_NUM_CHANNELS, 2);
    IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_SAMPLES_PER_SECOND, RATE);
    IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_BLOCK_ALIGNMENT, IsEqualGUID(subtype, &MFAudioFormat_PCM) ? 4 : 1);
    return IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bytes_per_second);
}

// Writes packets of one encoder session. The video is copied as it is, only the sound is compressed.
static HRESULT write_mp4(const wchar_t *final, const Packet *packets, uint32_t count) {
    HRESULT hr;
    int where = 0;
    const Format *f = packets[0].format;
    IMFSinkWriter *writer = NULL;
    IMFMediaType *video = NULL, *aac = NULL, *pcm = NULL;
    DWORD v, a[1 + STEMS];
    enum { BLOCK = RATE / 10 };
    BcMark marks[1 + STEMS] = {{"All", 256}}; // the mix is the first track, because that is the one that players take
    static const char *const names[STEMS] = {BC_GAME, BC_CHAT, BC_MIC};
    const uint32_t volumes[STEMS] = {cfg.pc_volume, cfg.pc_volume, cfg.mic_volume};
    int stems[STEMS], stem_count = 0;
    Cleaner *cleaner = NULL;
    float *clean = malloc(BLOCK * sizeof(float));
    int16_t *sound = malloc(BLOCK * 4 * (1 + STEMS));
    if (!sound || !clean) {
        free(sound);
        free(clean);
        return E_OUTOFMEMORY;
    }
    // Under another name until it is complete, so a crash never leaves a broken clip that looks fine.
    wchar_t path[1060];
    _snwprintf_s(path, 1060, _TRUNCATE, L"%s.unfinished.mp4", final);

    TRY(MFCreateSinkWriterFromURL(path, NULL, NULL, &writer));
    TRY(MFCreateMediaType(&video));
    set_video(video, f);
    IMFMediaType_SetGUID(video, &MF_MT_SUBTYPE, subtype_of(f->codec));
    IMFMediaType_SetUINT32(video, &MF_MT_AVG_BITRATE, f->bitrate);
    if (f->header_size) IMFMediaType_SetBlob(video, &MF_MT_MPEG_SEQUENCE_HEADER, f->header, f->header_size);
    TRY(IMFSinkWriter_AddStream(writer, video, &v));
    TRY(IMFSinkWriter_SetInputMediaType(writer, v, video, NULL));
    int64_t base = packets[0].pts, step = SECOND / f->fps;
    int64_t from = to_frame(base), heard = 0, all = to_frame(packets[count - 1].pts + step) - from;
    // The sources on their own too, if there is more than one. A microphone that is only for the voice stays out.
    for (int i = 0; cfg.tracks && i < STEMS; i++) {
        if (volumes[i] && sound_any(i, from, from + all)) stems[stem_count++] = i;
    }
    if (stem_count < 2) stem_count = 0;
    TRY(audio_type(&MFAudioFormat_PCM, RATE * 4, &pcm));
    for (int i = 0; i <= stem_count; i++) {
        RELEASE(aac);
        // Apps that use Windows to play a clip take the track with the highest bitrate, which has to be the mix.
        TRY(audio_type(&MFAudioFormat_AAC, !i ? 24000 : stems[i - 1] == GAME ? 20000 : 16000, &aac));
        TRY(IMFSinkWriter_AddStream(writer, aac, &a[i]));
        TRY(IMFSinkWriter_SetInputMediaType(writer, a[i], pcm, NULL));
        if (i) marks[i] = (BcMark){names[stems[i - 1]], volumes[stems[i - 1]] * 256 / 100};
    }
    TRY(IMFSinkWriter_BeginWriting(writer));

    if (cfg.mic && cfg.clean_mic) {
        cleaner = clean_open(from);
        clean_learn(cleaner, from, from + all);
    }
    for (uint32_t i = 0; i < count; i++) {
        const Packet *p = &packets[i];
        // A dropped frame stays on screen until the next one.
        int64_t duration = i + 1 < count ? p[1].pts - p->pts : step;
        TRY(add_sample(writer, v, p->pts - base, duration, p->key, (const uint8_t *)p->chunk + p->offset, p->size));
        while (heard < all && heard * SECOND / RATE <= p->pts - base) {
            int n = (int)min(BLOCK, all - heard);
            if (cleaner) clean_next(cleaner, clean, n);
            for (int k = 0; k < STEMS; k++) sound_part(k, from + heard, sound + (k + 1) * BLOCK * 2, n, cleaner ? clean : NULL);
            for (int k = 0; k < n * 2; k++) {
                int sum = 0;
                for (int j = 0; j < STEMS; j++) sum += sound[(j + 1) * BLOCK * 2 + k] * (int)volumes[j] / 100;
                sound[k] = (int16_t)min(max(sum, -32768), 32767);
            }
            for (int k = 0; k <= stem_count; k++)
                TRY(add_sample(writer, a[k], heard * SECOND / RATE, n * SECOND / RATE, FALSE, sound + (k ? stems[k - 1] + 1 : 0) * BLOCK * 2, n * 4));
            heard += n;
        }
    }
    TRY(IMFSinkWriter_Finalize(writer));
    RELEASE(writer);
    // Also for square pixels, so that a later change only has to overwrite a few bytes.
    if (!finish_clip(path, cfg.shape_wide, cfg.shape_high, marks, stem_count ? stem_count + 1 : 0)) logf_("The clip could not get its shape and track names.");
    if (!MoveFileExW(path, final, MOVEFILE_REPLACE_EXISTING)) TRY(HRESULT_FROM_WIN32(GetLastError()));
done:
    if (FAILED(hr)) logf_("Saving failed at line %d: 0x%08lx", where, hr);
    RELEASE(pcm);
    RELEASE(aac);
    RELEASE(video);
    RELEASE(writer);
    clean_close(cleaner);
    free(clean);
    free(sound);
    if (FAILED(hr)) DeleteFileW(path);
    return hr;
}

static volatile LONG count_saved, count_failed;

static DWORD WINAPI save_main(void *argument) {
    Job *job = argument;
    HRESULT hr = S_OK;
    int64_t began = now();
    Sleep(250); // sound is collected ten times a second, so the last of it is still on its way
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    // A new encoder session can't share a file with an old one, so each gets its own.
    int part = 1;
    for (uint32_t i = 0; i < job->count;) {
        uint32_t end = i + 1;
        while (end < job->count && job->packets[end].format == job->packets[i].format) end++;
        wchar_t path[1040];
        if (part == 1) {
            wcscpy_s(path, 1040, job->path);
        } else {
            size_t stem = wcslen(job->path);
            if (stem > 4 && !_wcsicmp(job->path + stem - 4, L".mp4")) stem -= 4;
            _snwprintf_s(path, 1040, _TRUNCATE, L"%.*s part %d.mp4", (int)stem, job->path, part);
        }
        HRESULT one = write_mp4(path, job->packets + i, end - i);
        if (FAILED(one)) hr = one;
        i = end;
        part++;
    }
    if (SUCCEEDED(hr)) {
        const Packet *last = &job->packets[job->count - 1];
        logf_("Saved %.1f s of video in %lld ms", (last->pts - job->packets[0].pts) / 1e7, (now() - began) / 10000);
    }
    AcquireSRWLockExclusive(&ring_lock);
    for (uint32_t i = 0; i < job->count; i++) chunk_release(job->packets[i].chunk);
    ReleaseSRWLockExclusive(&ring_lock);
    free(job);
    CoUninitialize();
    heap_rest();
    InterlockedIncrement(SUCCEEDED(hr) ? &count_saved : &count_failed);
    tell(SUCCEEDED(hr) ? BC_EVENT_SAVED : BC_EVENT_SAVE_FAILED);
    InterlockedDecrement(&saves_running);
    return 0;
}

// Saves the last `seconds`. Returns at once; an event tells how it went. 0 if there is nothing to save yet.
int32_t bc_save(const char *path, uint32_t seconds) {
    AcquireSRWLockExclusive(&ring_lock);
    Job *job = NULL;
    if (ring_count) {
        int64_t from = ring_at(ring_count - 1)->pts - (int64_t)seconds * SECOND;
        uint32_t first = 0;
        for (uint32_t i = 0; i < ring_count && ring_at(i)->pts <= from; i++) {
            if (ring_at(i)->key) first = i;
        }
        while (first < ring_count && !ring_at(first)->key) first++;
        // Skip a group that ended before the wanted time, which happens after a gap.
        uint32_t next = first + 1;
        while (next < ring_count && !ring_at(next)->key) next++;
        if (next < ring_count && ring_at(next - 1)->pts <= from) first = next;
        uint32_t count = ring_count - first;
        if (count) job = malloc(sizeof *job + count * sizeof(Packet));
        if (job) {
            job->count = count;
            for (uint32_t i = 0; i < count; i++) {
                job->packets[i] = *ring_at(first + i);
                job->packets[i].chunk->refs++;
            }
        }
    }
    ReleaseSRWLockExclusive(&ring_lock);
    if (!job) return 0;
    widen(path, job->path, 1024);
    InterlockedIncrement(&saves_running);
    HANDLE thread = CreateThread(NULL, 256 * 1024, save_main, job, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (thread) {
        CloseHandle(thread);
        return 1;
    }
    AcquireSRWLockExclusive(&ring_lock);
    for (uint32_t i = 0; i < job->count; i++) chunk_release(job->packets[i].chunk);
    ReleaseSRWLockExclusive(&ring_lock);
    free(job);
    InterlockedDecrement(&saves_running);
    return 0;
}

// ---- Recording -------------------------------------------------------------------------------------------
// Takes the packets out of the replay as they come, so the screen is never encoded twice. The file is written in
// fragments, each complete in itself: when the PC dies, all but the last seconds are there. At the end it becomes an
// ordinary MP4, in place, see mend().

#define LAG (2 * SECOND) // behind the present: by then the sound is there and our own chime is out of it
#define GAP (10 * SECOND) // the PC slept; the recording goes on in another file

static volatile LONG reel_ending; // the wish to end
static volatile int64_t reel_began, reel_ended, reel_length;
static volatile uint64_t reel_bytes;
static volatile LONG count_recorded, count_rec_failed;
static wchar_t reel_path[1024];
// Moments the user marked. They wait until the recording, which is a little behind, gets there and knows the file they are in.
static struct { int64_t at; BOOL voice; } moments[64];
static uint32_t moments_first, moments_end;
static wchar_t moments_list[1024];
static SRWLOCK moments_lock = SRWLOCK_INIT;

typedef struct Ended {
    wchar_t final[1040], path[1080];
    BcMark marks[1 + STEMS];
    int count;
    uint32_t drop;
} Ended;

typedef struct {
    Tape *tape;
    IMFTransform *aac[1 + STEMS];
    int64_t packets[1 + STEMS]; // that came out of each
    wchar_t final[1040], path[1080];
    const Format *format;
    int stems[STEMS], stem_count; // the tracks after the mix
    BOOL any[STEMS];              // there was something to hear
    uint32_t volumes[STEMS];
    int64_t base, from, heard;    // time of the first frame; that as a sound frame; frames written since
    int64_t tried, learned;       // when the noise of the microphone was last learned
    uint64_t bytes;
    struct Ended *ended;          // files that only need their end
    int ended_count;
    Cleaner *cleaner;
    int16_t *sound;
    float *clean;
    int part;
} Reel;

enum { REEL_BLOCK = RATE / 10 };
static const char *const stem_names[STEMS] = {BC_GAME, BC_CHAT, BC_MIC};

static const GUID aac_encoder = {0x93af0c51, 0x2275, 0x45d2, {0xa3, 0x5b, 0xf2, 0xba, 0x21, 0xca, 0xed, 0x00}};

static BOOL reel_release(Reel *r) {
    BOOL good = r->tape && tape_close(r->tape);
    r->tape = NULL;
    for (int i = 0; i <= STEMS; i++) RELEASE(r->aac[i]);
    clean_close(r->cleaner);
    r->cleaner = NULL;
    return good;
}

static HRESULT reel_open(Reel *r, const Packet *first) {
    const Format *f = first->format;
    int64_t base = first->pts;
    HRESULT hr;
    int where = 0;
    DWORD v, a[1 + STEMS];
    IMFSinkWriter *writer = NULL;
    IMFMediaType *video = NULL, *aac = NULL, *pcm = NULL;
    r->format = f;
    r->base = base;
    r->from = to_frame(base);
    r->heard = r->learned = r->tried = 0;
    r->bytes = 0;
    memset(r->any, 0, sizeof r->any);
    // "… recording.mp4", then "… part 2 recording.mp4"
    const wchar_t *tail = wcsstr(reel_path, L" recording.mp4");
    if (++r->part == 1 || !tail) wcscpy_s(r->final, 1040, reel_path);
    else _snwprintf_s(r->final, 1040, _TRUNCATE, L"%.*s part %d%s", (int)(tail - reel_path), reel_path, r->part, tail);
    _snwprintf_s(r->path, 1080, _TRUNCATE, L"%s.unfinished.mp4", r->final);

    // First a short MP4 from Media Foundation, whose description of the tracks is then used.
    TRY(MFCreateSinkWriterFromURL(r->path, NULL, NULL, &writer));
    TRY(MFCreateMediaType(&video));
    set_video(video, f);
    IMFMediaType_SetGUID(video, &MF_MT_SUBTYPE, subtype_of(f->codec));
    IMFMediaType_SetUINT32(video, &MF_MT_AVG_BITRATE, f->bitrate);
    if (f->header_size) IMFMediaType_SetBlob(video, &MF_MT_MPEG_SEQUENCE_HEADER, f->header, f->header_size);
    TRY(IMFSinkWriter_AddStream(writer, video, &v));
    TRY(IMFSinkWriter_SetInputMediaType(writer, v, video, NULL));
    TRY(audio_type(&MFAudioFormat_PCM, RATE * 4, &pcm));
    for (int i = 0; i <= r->stem_count; i++) {
        RELEASE(aac);
        TRY(audio_type(&MFAudioFormat_AAC, !i ? 24000 : r->stems[i - 1] == GAME ? 20000 : 16000, &aac)); // as in clips
        TRY(IMFSinkWriter_AddStream(writer, aac, &a[i]));
        TRY(IMFSinkWriter_SetInputMediaType(writer, a[i], pcm, NULL));
        TRY(CoCreateInstance(&aac_encoder, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&r->aac[i]));
        TRY(IMFTransform_SetInputType(r->aac[i], 0, pcm, 0));
        TRY(IMFTransform_SetOutputType(r->aac[i], 0, aac, 0));
        r->packets[i] = 0;
    }
    TRY(IMFSinkWriter_BeginWriting(writer));
    TRY(add_sample(writer, v, 0, SECOND / f->fps, TRUE, (uint8_t *)first->chunk + first->offset, first->size));
    memset(r->sound, 0, REEL_BLOCK * 4);
    for (int i = 0; i <= r->stem_count; i++) TRY(add_sample(writer, a[i], 0, REEL_BLOCK * SECOND / RATE, FALSE, r->sound, REEL_BLOCK * 4));
    TRY(IMFSinkWriter_Finalize(writer));
    RELEASE(writer);
    r->tape = tape_open(r->path, f->codec);
    TRY(r->tape ? S_OK : E_FAIL);
    if (cfg.mic && cfg.clean_mic) r->cleaner = clean_open(r->from);
done:
    RELEASE(writer);
    RELEASE(video);
    RELEASE(aac);
    RELEASE(pcm);
    if (FAILED(hr)) {
        logf_("The recording can't be written, line %d: 0x%08lx", where, hr);
        reel_release(r);
        DeleteFileW(r->path); // nothing is in it yet
    }
    return hr;
}

static HRESULT reel_aac(Reel *r, int track, const int16_t *sound, int frames) {
    HRESULT hr = S_OK;
    int where = 0;
    IMFMediaBuffer *buffer = NULL;
    IMFSample *sample = NULL;
    BYTE *data;
    DWORD size;
    if (frames) {
        TRY(MFCreateMemoryBuffer(frames * 4, &buffer));
        TRY(IMFMediaBuffer_Lock(buffer, &data, NULL, NULL));
        memcpy(data, sound, frames * 4);
        IMFMediaBuffer_Unlock(buffer);
        IMFMediaBuffer_SetCurrentLength(buffer, frames * 4);
        TRY(MFCreateSample(&sample));
        IMFSample_AddBuffer(sample, buffer);
        IMFSample_SetSampleTime(sample, r->heard * SECOND / RATE);
        IMFSample_SetSampleDuration(sample, frames * SECOND / RATE);
        TRY(IMFTransform_ProcessInput(r->aac[track], 0, sample, 0));
    } else TRY(IMFTransform_ProcessMessage(r->aac[track], MFT_MESSAGE_COMMAND_DRAIN, 0));
    for (;;) {
        RELEASE(sample);
        RELEASE(buffer);
        TRY(MFCreateMemoryBuffer(8192, &buffer));
        TRY(MFCreateSample(&sample));
        IMFSample_AddBuffer(sample, buffer);
        MFT_OUTPUT_DATA_BUFFER out = {.pSample = sample};
        DWORD state;
        hr = IMFTransform_ProcessOutput(r->aac[track], 0, 1, &out, &state);
        if (out.pEvents) IMFCollection_Release(out.pEvents);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            hr = S_OK;
            break;
        }
        TRY(hr);
        TRY(IMFMediaBuffer_Lock(buffer, &data, NULL, &size));
        int64_t at = r->packets[track]++;
        BOOL good = tape_add(r->tape, 1 + track, data, size, at * 1024 * SECOND / RATE, (at + 1) * 1024 * SECOND / RATE, TRUE);
        IMFMediaBuffer_Unlock(buffer);
        TRY(good ? S_OK : HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_WRITE_FAULT));
    }
done:
    (void)where;
    RELEASE(sample);
    RELEASE(buffer);
    return hr;
}

// The sound up to this time.
static HRESULT reel_sound(Reel *r, int64_t until) {
    HRESULT hr = S_OK;
    int64_t all = to_frame(until) - r->from;
    while (SUCCEEDED(hr) && r->heard < all) {
        int n = (int)min(REEL_BLOCK, all - r->heard);
        int64_t at = r->from + r->heard;
        if (r->cleaner) {
            // What was heard in the last minute tells best what is noise now.
            if (at - r->tried > RATE && (!r->learned || at - r->learned > 30 * RATE)) {
                r->tried = at;
                if (clean_learn(r->cleaner, max(mic.first, at - (int64_t)min(keep, 60) * RATE), at + RATE)) r->learned = at;
            }
            clean_next(r->cleaner, r->clean, n);
        }
        memset(r->sound, 0, REEL_BLOCK * 4);
        for (int k = 0; k < STEMS; k++) {
            int16_t *one = r->sound + (k + 1) * REEL_BLOCK * 2;
            sound_part(k, at, one, n, r->cleaner ? r->clean : NULL);
            if (!r->any[k]) r->any[k] = sound_any(k, at, at + n);
        }
        for (int k = 0; k < n * 2; k++) {
            int sum = 0;
            for (int j = 0; j < STEMS; j++) sum += r->sound[(j + 1) * REEL_BLOCK * 2 + k] * (int)r->volumes[j] / 100;
            r->sound[k] = (int16_t)min(max(sum, -32768), 32767);
        }
        for (int k = 0; k <= r->stem_count && SUCCEEDED(hr); k++)
            hr = reel_aac(r, k, r->sound + (k ? r->stems[k - 1] + 1 : 0) * REEL_BLOCK * 2, n);
        r->heard += n;
    }
    return hr;
}

static HRESULT reel_video(Reel *r, const Packet *p, int64_t until) {
    BOOL good = tape_add(r->tape, 0, (uint8_t *)p->chunk + p->offset, p->size, p->pts - r->base, until - r->base, p->key);
    return good ? S_OK : HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_WRITE_FAULT);
}

// Ends a file. Its last touches have to wait, because meanwhile the replay goes on and would forget what comes next.
static void reel_moments(const Reel *r, int64_t until) {
    AcquireSRWLockExclusive(&moments_lock);
    while (moments_first != moments_end && moments[moments_first % 64].at < until) {
        const int64_t at = moments[moments_first % 64].at;
        const BOOL voice = moments[moments_first++ % 64].voice;
        if (!r->tape) continue; // nothing of it is recorded
        const wchar_t *name = r->final;
        for (const wchar_t *c = name; *c; c++) if (*c == L'/' || *c == L'\\') name = c + 1;
        char line[3200];
        int n = WideCharToMultiByte(CP_UTF8, 0, name, -1, line, 3100, NULL, NULL);
        if (n < 2) continue;
        n += sprintf_s(line + n - 1, 90, "\t%lld\t%s\n", max(at - r->base, 0) / 10000, voice ? "voice" : "key") - 1;
        HANDLE f = CreateFileW(moments_list, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
        DWORD done;
        if (f == INVALID_HANDLE_VALUE) continue;
        WriteFile(f, line, (DWORD)n, &done, NULL); // one piece, so lines never mix
        CloseHandle(f);
    }
    ReleaseSRWLockExclusive(&moments_lock);
}

static void reel_close(Reel *r) {
    if (!r->tape) return;
    for (int i = 0; i <= r->stem_count; i++) reel_aac(r, i, NULL, 0);
    if (!reel_release(r)) logf_("The end of the recording could not be written."); // the rest is good
    Ended *more = realloc(r->ended, (r->ended_count + 1) * sizeof *more);
    if (!more) return; // the next start mends it
    r->ended = more;
    Ended *e = &more[r->ended_count++];
    *e = (Ended){.marks = {{"All", 256}}};
    wcscpy_s(e->final, 1040, r->final);
    wcscpy_s(e->path, 1080, r->path);
    int count = 1;
    uint32_t drop = 0;
    for (int i = 0; i < r->stem_count; i++) {
        int k = r->stems[i];
        if (r->any[k]) e->marks[count++] = (BcMark){stem_names[k], r->volumes[k] * 256 / 100};
        else drop |= 2u << i;
    }
    if (count < 3) { // one source is the same as the mix
        for (int i = 0; i < r->stem_count; i++) drop |= 2u << i;
        count = 0;
    }
    e->count = count;
    e->drop = drop;
}

static BOOL reel_mend(const Ended *e) {
    if (!mend(e->path, e->drop)) return FALSE;
    if (!finish_clip(e->path, cfg.shape_wide, cfg.shape_high, e->marks, e->count)) logf_("The recording could not get its shape and track names.");
    if (MoveFileExW(e->path, e->final, MOVEFILE_REPLACE_EXISTING)) return TRUE;
    logf_("The recording could not get its name: %lu", GetLastError());
    return FALSE;
}

// Memory cards and old disks take 4 GB in one file.
static uint64_t most_bytes(void) {
    wchar_t root[1024], kind[32];
    BOOL fat = GetVolumePathNameW(reel_path, root, 1024) && GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, kind, 32) && !wcsncmp(kind, L"FAT", 3);
    return fat ? 3900000000 : UINT64_MAX; // with room for the tables at the end
}

static BOOL disk_low(void) {
    wchar_t folder[1024];
    ULARGE_INTEGER left;
    wcscpy_s(folder, 1024, reel_path);
    wchar_t *slash = max(wcsrchr(folder, L'/'), wcsrchr(folder, L'\\'));
    if (slash) slash[1] = 0;
    return GetDiskFreeSpaceExW(folder, &left, NULL, NULL) && left.QuadPart < 500ull << 20;
}

static DWORD WINAPI reel_main(void *unused) {
    (void)unused;
    enum { MOST = 512 };
    Reel r = {.sound = malloc(REEL_BLOCK * 4 * (1 + STEMS)), .clean = malloc(REEL_BLOCK * sizeof(float)),
              .volumes = {cfg.pc_volume, cfg.pc_volume, cfg.mic_volume}};
    Packet *got = malloc(MOST * sizeof *got), held = {0}; // a packet waits for the next one, which tells how long it shows
    int good = 0, bad = 0;
    uint64_t most = most_bytes();
    int64_t last = 0, step = SECOND / cfg.fps;
    for (int k = 0; cfg.tracks && k < STEMS; k++) if (r.volumes[k]) r.stems[r.stem_count++] = k;
    if (r.stem_count < 2) r.stem_count = 0;
    // Not below the others: it takes locks that the capture waits for.
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    BOOL over = !r.sound || !r.clean || !got, broken = over;
    for (uint32_t turn = 1; !over; turn++) {
        Sleep(200);
        if (!reel_ending && turn % 25 == 0 && disk_low()) {
            logf_("The disk is almost full, so the recording ends.");
            bc_record_end();
        }
        if (!reel_ending && !last && now() - reel_began > 20 * SECOND) {
            logf_("There is no video to record.");
            bc_record_end();
        }
        int64_t limit = now() - LAG;
        if (reel_ending && limit >= reel_ended) {
            limit = reel_ended;
            over = TRUE;
        }
        for (uint32_t count = MOST; count == MOST && !broken;) {
            count = 0;
            AcquireSRWLockExclusive(&ring_lock);
            if (!last && ring_count) { // from the keyframe before the key was pressed
                for (uint32_t i = 0; i < ring_count && (!last || ring_at(i)->pts <= reel_began); i++)
                    if (ring_at(i)->key && ring_at(i)->pts > reel_began - 3 * SECOND) last = ring_at(i)->pts - 1;
            }
            uint32_t low = 0, high = ring_count;
            while (low < high) { // the first one that is new
                uint32_t middle = (low + high) / 2;
                if (ring_at(middle)->pts <= last) low = middle + 1; else high = middle;
            }
            for (; last && low < ring_count && count < MOST && ring_at(low)->pts <= limit; low++) {
                got[count] = *ring_at(low);
                got[count++].chunk->refs++;
            }
            ReleaseSRWLockExclusive(&ring_lock);
            for (uint32_t i = 0; i < count; i++) {
                Packet p = got[i];
                HRESULT hr = S_OK;
                last = p.pts;
                reel_moments(&r, p.pts);
                if (held.chunk) {
                    BOOL cut = p.format != r.format || p.pts - held.pts > GAP;
                    // The next file begins where this one ends. Hours in one would need much memory at the end.
                    BOOL turn_page = !cut && p.key && (p.pts - r.base > 4 * 3600 * SECOND || r.bytes > most);
                    if (p.pts - held.pts > SECOND) logf_("The recording misses %.1f s.", (p.pts - held.pts) / 1e7);
                    hr = reel_video(&r, &held, cut ? held.pts + step : p.pts);
                    if (SUCCEEDED(hr)) hr = reel_sound(&r, cut ? held.pts + step : turn_page ? p.pts : held.pts);
                    uint64_t bytes = held.size + (cut ? step : p.pts - held.pts) * (r.stem_count ? 76 : 24) / 10000;
                    reel_bytes += bytes;
                    r.bytes += bytes;
                    AcquireSRWLockExclusive(&ring_lock);
                    chunk_release(held.chunk);
                    ReleaseSRWLockExclusive(&ring_lock);
                    held.chunk = NULL;
                    if (cut || turn_page || FAILED(hr)) reel_close(&r);
                    if (FAILED(hr)) {
                        logf_("Recording failed: 0x%08lx", hr);
                        broken = over = TRUE;
                    }
                }
                if (!broken && !r.tape && p.key) {
                    if (FAILED(reel_open(&r, &p))) broken = over = TRUE, bad++;
                }
                if (!broken && r.tape) {
                    held = p;
                    reel_length = p.pts - reel_began;
                } else {
                    AcquireSRWLockExclusive(&ring_lock);
                    chunk_release(p.chunk);
                    ReleaseSRWLockExclusive(&ring_lock);
                }
            }
        }
    }
    InterlockedExchange(&reel_state, BC_REC_ENDING);
    if (held.chunk) {
        if (r.tape && SUCCEEDED(reel_video(&r, &held, held.pts + step)))
            reel_sound(&r, held.pts + step);
        AcquireSRWLockExclusive(&ring_lock);
        chunk_release(held.chunk);
        ReleaseSRWLockExclusive(&ring_lock);
    }
    int64_t began = now();
    reel_moments(&r, INT64_MAX);
    reel_close(&r);
    if (r.ended_count && reel_ending) reel_length = reel_ended - reel_began;
    for (int i = 0; i < r.ended_count; i++) reel_mend(&r.ended[i]) ? good++ : bad++;
    free(r.ended);
    logf_("Recorded %.1f s in %d files, %.1f MB, closed in %lld ms%s", reel_length / 1e7, good, reel_bytes / 1e6, (now() - began) / 10000, bad ? ", with errors" : "");
    free(r.sound);
    free(r.clean);
    free(got);
    CoUninitialize();
    heap_rest();
    InterlockedIncrement(good ? &count_recorded : &count_rec_failed);
    InterlockedExchange(&reel_state, BC_REC_NONE);
    overlay_rec(FALSE);
    tell(good ? BC_EVENT_RECORDED : BC_EVENT_RECORD_FAILED);
    return 0;
}

static BOOL capture_start(uint32_t seconds);

int32_t bc_record(const char *path) {
    if (InterlockedCompareExchange(&reel_state, BC_REC_ON, BC_REC_NONE) != BC_REC_NONE) return 0;
    widen(path, reel_path, 1024);
    control_rec();
    reel_ending = 0;
    reel_began = now();
    reel_length = 0;
    reel_bytes = 0;
    moments_first = moments_end; // no thread runs that takes them
    if (reel_thread) CloseHandle(reel_thread);
    reel_thread = NULL;
    // With the replay off nothing is captured yet.
    if (ring || capture_start(30)) reel_thread = CreateThread(NULL, 0, reel_main, NULL, 0, NULL);
    if (!reel_thread) InterlockedExchange(&reel_state, BC_REC_NONE);
    else {
        overlay_rec(TRUE);
        bc_sign(BC_SIGN_READY);
        overlay_rec_began();
    }
    return reel_thread != NULL;
}

void bc_record_end(void) {
    if (reel_state != BC_REC_ON || reel_ending) return;
    reel_ended = now();
    InterlockedExchange(&reel_ending, 1);
    InterlockedCompareExchange(&reel_state, BC_REC_ENDING, BC_REC_ON);
}

void bc_mark(const char *list, uint32_t by_voice) {
    if (reel_state != BC_REC_ON) return;
    AcquireSRWLockExclusive(&moments_lock);
    if (moments_end - moments_first < 64) {
        widen(list, moments_list, 1024);
        moments[moments_end % 64].at = now();
        moments[moments_end++ % 64].voice = by_voice != 0;
    }
    ReleaseSRWLockExclusive(&moments_lock);
}

uint32_t bc_record_state(void) { return (uint32_t)reel_state; }

#define CUT_OFF L".unfinished.mp4"
#define CUT_OFF_REC L" recording.mp4" CUT_OFF

static void recover(const wchar_t *broken) {
    static const BcMark all[] = {{"All", 256}, {BC_GAME, 256}, {BC_CHAT, 256}, {BC_MIC, 256}};
    wchar_t final[1024];
    wcscpy_s(final, 1024, broken);
    final[wcslen(final) - wcslen(CUT_OFF)] = 0;
    if (!mend(broken, 0)) return;
    int count = 4;
    for (; count >= 3 && !finish_clip(broken, cfg.shape_wide, cfg.shape_high, all, count); count--) {} // no Mic if it was off
    if (count < 3) finish_clip(broken, cfg.shape_wide, cfg.shape_high, NULL, 0); // or nothing apart
    logf_(MoveFileExW(broken, final, 0) ? "A recording that was cut off is whole again." : "A recording that was cut off could not get its name.");
}

// What is left of a clip when the PC went off while it was written. Nobody can see it, and it may be large. One that still can be
// played stays.
static void remove_broken(const wchar_t *path, FILETIME written) {
    char name[3072];
    BcClip c;
    if (day_old(written) && WideCharToMultiByte(CP_UTF8, 0, path, -1, name, sizeof name, NULL, NULL) && !bc_clip_facts(name, &c)) DeleteFileW(path);
}

static DWORD WINAPI recover_main(void *argument) {
    wchar_t *folder = argument, path[1024];
    WIN32_FIND_DATAW d, in;
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    _snwprintf_s(path, 1024, _TRUNCATE, L"%s/*", folder);
    HANDLE dirs = FindFirstFileW(path, &d);
    for (BOOL more = dirs != INVALID_HANDLE_VALUE; more; more = FindNextFileW(dirs, &d)) {
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !wcscmp(d.cFileName, L"..")) continue; // "." is the folder itself
        _snwprintf_s(path, 1024, _TRUNCATE, L"%s/%s/*" CUT_OFF, folder, d.cFileName);
        HANDLE files = FindFirstFileW(path, &in);
        for (BOOL another = files != INVALID_HANDLE_VALUE; another; another = FindNextFileW(files, &in)) {
            _snwprintf_s(path, 1024, _TRUNCATE, L"%s/%s/%s", folder, d.cFileName, in.cFileName);
            size_t n = wcslen(path), end = wcslen(CUT_OFF_REC);
            if (n > end && !_wcsicmp(path + n - end, CUT_OFF_REC)) recover(path);
            else remove_broken(path, in.ftLastWriteTime);
        }
        if (files != INVALID_HANDLE_VALUE) FindClose(files);
    }
    if (dirs != INVALID_HANDLE_VALUE) FindClose(dirs);
    free(folder);
    return 0;
}

// A recording that runs is safe from this, because nobody else can write to its file.
void bc_recover(const char *folder) {
    wchar_t *path = malloc(1024 * sizeof *path);
    if (!path) return;
    widen(folder, path, 1024);
    HANDLE thread = CreateThread(NULL, 0, recover_main, path, 0, NULL);
    if (thread) CloseHandle(thread);
    else free(path);
}

// ---- Control ---------------------------------------------------------------------------------------------

static BOOL capture_start(uint32_t seconds) {
    keep = max(seconds, 30); // a recording has to survive a disk that is busy for a while
    ring_size = (keep + 5) * cfg.fps;
    ring = VirtualAlloc(NULL, ring_size * sizeof(Packet), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!ring || !track_alloc(&pc) || (cfg.mic && !track_alloc(&mic))) return FALSE;
    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    video_thread = CreateThread(NULL, 0, video_main, NULL, 0, NULL);
    audio_thread = CreateThread(NULL, 0, audio_main, NULL, 0, NULL);
    if ((cfg.tracks || cfg.pc_sound) && !pc.test_file) chat_thread = CreateThread(NULL, 0, chat_main, NULL, 0, NULL);
    overlay_open();
    if (cfg.replay && cfg.voice && cfg.mic) voice_open();
    return stop_event && video_thread && audio_thread;
}

int32_t bc_start(const BcConfig *config) {
    logf_("Blip %s", BLIP_VERSION);
    cfg = *config;
    if (cfg.fps < 10 || cfg.fps > 240 || cfg.seconds < 5 || cfg.seconds > 1200 || cfg.codec > BC_AV1 || cfg.mbps > 200) return 0;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(hr)) {
        logf_("Media Foundation did not start: 0x%08lx", hr);
        return 0;
    }
    if (!control_open()) return 0;
    return !cfg.replay || capture_start(cfg.seconds);
}

// Takes what can change while recording. The rest would lose the replay, so the caller starts a new recorder.
int32_t bc_update(const BcConfig *c) {
    if (c->fps != cfg.fps || c->mbps != cfg.mbps || c->codec != cfg.codec || c->seconds != cfg.seconds || c->mic != cfg.mic ||
        c->voice != cfg.voice || c->height != cfg.height || c->replay != cfg.replay || c->tracks != cfg.tracks || c->pc_sound != cfg.pc_sound) return 0;
    BOOL sign = cfg.sign || cfg.sound, now_ = c->sign || c->sound;
    cfg = *c;
    if (cfg.replay && sign != now_) {
        overlay_close();
        overlay_open();
    }
    control_update();
    bc_sign(BC_SIGN_READY);
    return 1;
}

void engine_status(BcStatus *s) {
    AcquireSRWLockShared(&ring_lock);
    s->ring_ms = ring_count ? (uint32_t)((ring_at(ring_count - 1)->pts - ring_at(0)->pts) / 10000) : 0;
    s->ring_bytes = ring_bytes;
    if (ring_count) {
        const Format *f = ring_at(ring_count - 1)->format;
        s->width = f->width;
        s->height = f->height;
        s->fps = f->fps;
        s->codec = f->codec;
        s->kbps = f->bitrate / 1000;
    }
    ReleaseSRWLockShared(&ring_lock);
    s->rec = bc_record_state();
    s->rec_ms = s->rec == BC_REC_NONE ? 0 : (uint32_t)(((reel_ending ? reel_ended : now()) - reel_began) / 10000);
    s->rec_bytes = s->rec == BC_REC_NONE ? 0 : reel_bytes;
    s->recorded = (uint32_t)count_recorded;
    s->rec_failed = (uint32_t)count_rec_failed;
    s->saved = (uint32_t)count_saved;
    s->failed = (uint32_t)count_failed;
    s->voice = (uint32_t)voice_on();
}

void bc_stats(BcStats *out) {
    *out = (BcStats){0};
    PROCESS_MEMORY_COUNTERS_EX2 memory = {.cb = sizeof memory};
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&memory, sizeof memory);
    out->private_bytes = memory.PrivateUsage;
    out->working_set = memory.PrivateWorkingSetSize;
    FILETIME made, ended, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user);
    out->cpu_ms = (((uint64_t)kernel.dwHighDateTime << 32 | kernel.dwLowDateTime) +
                   ((uint64_t)user.dwHighDateTime << 32 | user.dwLowDateTime)) / 10000;
    DWORD handles = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    out->handles = handles;
    AcquireSRWLockShared(&ring_lock);
    out->ring_bytes = ring_bytes;
    if (ring_count) out->ring_ms = (uint32_t)((ring_at(ring_count - 1)->pts - ring_at(0)->pts) / 10000);
    ReleaseSRWLockShared(&ring_lock);
    out->frames = InterlockedExchange(&count_frames, 0);
    out->fresh = InterlockedExchange(&count_fresh, 0);
    out->late = InterlockedExchange(&count_late, 0);
    out->refused = InterlockedExchange(&count_refused, 0);
    out->sessions = count_sessions;
    out->rebuilds = count_rebuilds;
}

BOOL ring_there(void) { return ring != NULL; }

BOOL recording(void) {
    AcquireSRWLockShared(&ring_lock);
    BOOL fresh = ring_count && now() - ring_at(ring_count - 1)->pts < 3 * SECOND;
    ReleaseSRWLockShared(&ring_lock);
    return fresh;
}

void bc_stop(void) {
    bc_record_end();
    if (reel_thread) WaitForSingleObject(reel_thread, 30000); // it needs the last of the sound
    if (InterlockedExchange(&stopping, 1)) return;
    if (stop_event) SetEvent(stop_event);
    if (video_thread) WaitForSingleObject(video_thread, 5000);
    if (audio_thread) WaitForSingleObject(audio_thread, 2000);
    overlay_close();
    voice_close();
    for (int i = 0; i < 600 && saves_running; i++) Sleep(50); // a clip that is being written is worth waiting for
    control_close();
    MFShutdown();
}
