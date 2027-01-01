// Pictures out of clips and the player, with Media Foundation. The decoders work on the GPU; its video processor makes
// small RGB pictures of their frames, which come back to memory for the window. Where that is missing, Media Foundation
// does both on the processor. The GPU is only in use while there is something to decode: its driver takes more memory
// than all the rest of the app.
//
// Threads: one makes the small pictures. The player has one for its frames and one for its sound, each with the file
// open for itself, so neither waits for the other. The clock runs on the steady clock and is pulled softly to the sound.
#define UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <audioclient.h>
#include <d2d1_1.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <math.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <stdlib.h>
#include <string.h>
extern "C" {
#include "clips.h"
}
#include "ui.h"

// In ui.cpp.
extern ID2D1DeviceContext *ui_target;
extern float ui_scale;
extern uint64_t ui_frame;
int64_t ui_now(void);
void ui_poke(void);
void ui_picture(ID2D1Bitmap1 *picture, D2D1_RECT_F from, D2D1_RECT_F to, float radius);

#define SECOND 10000000ll
#define PATH 1024

template <class T> static void drop(T *&p) { if (p) { p->Release(); p = nullptr; } }

struct Gpu { ID3D11Device *device; IMFDXGIDeviceManager *manager; }; // all NULL if there is none that can do video

static SRWLOCK gpu_lock = SRWLOCK_INIT;
static Gpu gpu;            // shared by the threads
static uint32_t gpu_users;
static bool started;

static void gpu_make(void) {
    IDXGIFactory6 *all = nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    ID3D11Multithread *many = nullptr;
    ID3D11VideoDevice *video = nullptr;
    UINT token;
    // The GPU in the processor decodes this easily; the other one can stay asleep, or with the game.
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&all)))) all->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_MINIMUM_POWER, IID_PPV_ARGS(&adapter));
    // Without the helper threads of the driver, which are for drawing.
    D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                      D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS,
                      nullptr, 0, D3D11_SDK_VERSION, &gpu.device, nullptr, nullptr);
    if (gpu.device && SUCCEEDED(gpu.device->QueryInterface(&video)) && SUCCEEDED(gpu.device->QueryInterface(&many)) &&
        SUCCEEDED(MFCreateDXGIDeviceManager(&token, &gpu.manager))) {
        many->SetMultithreadProtected(TRUE);
        if (FAILED(gpu.manager->ResetDevice(gpu.device, token))) drop(gpu.manager);
    }
    if (!gpu.manager) drop(gpu.device);
    drop(many);
    drop(video);
    drop(adapter);
    drop(all);
}

// Media Foundation too is only started when first needed: it costs more than the whole window.
static Gpu gpu_take(void) {
    AcquireSRWLockExclusive(&gpu_lock);
    if (!started) started = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
    if (gpu.device && FAILED(gpu.device->GetDeviceRemovedReason())) { // a new driver, or it hung; who has it still lets go of it
        drop(gpu.manager);
        drop(gpu.device);
    }
    if (!gpu.device) gpu_make();
    gpu_users++;
    Gpu g = gpu;
    if (g.device) { g.device->AddRef(); g.manager->AddRef(); }
    ReleaseSRWLockExclusive(&gpu_lock);
    return g;
}

static void gpu_give(Gpu &g) {
    drop(g.manager);
    drop(g.device);
    AcquireSRWLockExclusive(&gpu_lock);
    if (!--gpu_users) {
        drop(gpu.manager);
        drop(gpu.device);
    }
    ReleaseSRWLockExclusive(&gpu_lock);
}

static bool gpu_gone(const Gpu &g) { return g.device && FAILED(g.device->GetDeviceRemovedReason()); }

static bool to_wide(const uint8_t *path, size_t length, wchar_t *out) {
    int n = path && length && length < PATH ? MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)length, out, PATH - 1) : 0;
    out[n > 0 ? n : 0] = 0;
    for (wchar_t *p = out; *p; p++) if (*p == '/') *p = '\\';
    return n > 0;
}

static bool same_path(const wchar_t *a, const wchar_t *b) { return CompareStringOrdinal(a, -1, b, -1, TRUE) == CSTR_EQUAL; }

// ---- Reading a file

struct Reader {
    IMFSourceReader *reader;
    IMFByteStream *bytes;
    ID3D11Device *gpu;               // that decodes it, or NULL
    UINT32 left, top, width, height; // the part of a frame to be seen
    float pixel;                     // its width with a height of 1
    bool bt601, full;                // colors
    int64_t duration;
    WAVEFORMATEX *wave;              // of the sound
    int stems, kind[3];              // the tracks that are played instead of the first
    DWORD mix, stem[3];
};

struct Frame { IMFSample *sample; int64_t time, end; };

static void reader_close(Reader &r) {
    drop(r.reader);
    if (r.bytes) r.bytes->Close(); // the reader may let go of it later, on a thread of its own, but the file must be free now
    drop(r.bytes);
    if (r.wave) CoTaskMemFree(r.wave);
    r = {};
}

static void reader_format(Reader &r) {
    IMFMediaType *raw = nullptr, *now = nullptr;
    r.reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &raw);
    r.reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &now);
    r.pixel = 1;
    if (now) {
        MFVideoArea a = {};
        UINT32 w = 0, h = 0, matrix = 0;
        MFGetAttributeSize(now, MF_MT_FRAME_SIZE, &w, &h);
        r.left = r.top = 0;
        r.width = w;
        r.height = h;
        if (SUCCEEDED(now->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&a, sizeof a, nullptr)) && a.Area.cx > 0 && a.Area.cy > 0 &&
            a.OffsetX.value >= 0 && a.OffsetY.value >= 0 && (UINT32)(a.OffsetX.value + a.Area.cx) <= w && (UINT32)(a.OffsetY.value + a.Area.cy) <= h) {
            r.left = (UINT32)a.OffsetX.value;
            r.top = (UINT32)a.OffsetY.value;
            r.width = (UINT32)a.Area.cx;
            r.height = (UINT32)a.Area.cy;
        }
        now->GetUINT32(MF_MT_YUV_MATRIX, &matrix);
        r.bt601 = matrix == MFVideoTransferMatrix_BT601 || (!matrix && h < 720);
        r.full = MFGetAttributeUINT32(now, MF_MT_VIDEO_NOMINAL_RANGE, 0) == MFNominalRange_0_255;
    }
    if (raw) {
        UINT32 x = 1, y = 1;
        if (SUCCEEDED(MFGetAttributeRatio(raw, MF_MT_PIXEL_ASPECT_RATIO, &x, &y)) && x && y) r.pixel = (float)x / (float)y;
    }
    drop(raw);
    drop(now);
}

// Plays the tracks the mix was made of instead of it.
static bool reader_stems(Reader &r, uint32_t stems) {
    for (int k = 0; k < 3; k++) {
        if (!(stems & 1u << k)) continue;
        const DWORD i = bc_sound_stream(r.reader, k);
        IMFMediaType *wish = nullptr;
        bool good = SUCCEEDED(MFCreateMediaType(&wish)) && SUCCEEDED(MFInitMediaTypeFromWaveFormatEx(wish, r.wave, sizeof *r.wave + r.wave->cbSize)) &&
                    SUCCEEDED(r.reader->SetStreamSelection(i, TRUE)) && SUCCEEDED(r.reader->SetCurrentMediaType(i, nullptr, wish));
        drop(wish);
        if (!good) return false;
        r.stem[r.stems] = i;
        r.kind[r.stems++] = k;
    }
    return r.stems && SUCCEEDED(r.reader->SetStreamSelection(r.mix, FALSE));
}

static bool reader_open(Reader &r, const wchar_t *path, bool sound, const Gpu *g) { // without a GPU also if there is one
    r = {};
    IMFAttributes *a = nullptr;
    IMFMediaType *t = nullptr;
    bool good = false;
    if (FAILED(MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, path, &r.bytes))) return false;
    MFCreateAttributes(&a, 4);
    if (a && !sound) {
        if (g) {
            a->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, g->manager);
            a->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        } else {
            a->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        }
    }
    if (a && SUCCEEDED(MFCreateSourceReaderFromByteStream(r.bytes, a, &r.reader)) && SUCCEEDED(MFCreateMediaType(&t))) {
        r.gpu = g ? g->device : nullptr;
        r.reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        r.mix = sound ? bc_sound_stream(r.reader, -1) : 0;
        const DWORD stream = sound ? r.mix : MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        r.reader->SetStreamSelection(stream, TRUE);
        t->SetGUID(MF_MT_MAJOR_TYPE, sound ? MFMediaType_Audio : MFMediaType_Video);
        t->SetGUID(MF_MT_SUBTYPE, sound ? MFAudioFormat_Float : g ? MFVideoFormat_NV12 : MFVideoFormat_RGB32);
        good = SUCCEEDED(r.reader->SetCurrentMediaType(stream, nullptr, t));
        if (!good && g && !sound) {
            t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_P010); // 10 bits
            good = SUCCEEDED(r.reader->SetCurrentMediaType(stream, nullptr, t));
        }
    }
    drop(t);
    drop(a);
    if (good && sound) {
        UINT32 size;
        good = SUCCEEDED(r.reader->GetCurrentMediaType(r.mix, &t)) && SUCCEEDED(MFCreateWaveFormatExFromMFMediaType(t, &r.wave, &size));
        drop(t);
    } else if (good) {
        PROPVARIANT v = {};
        if (SUCCEEDED(r.reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v))) r.duration = (int64_t)v.uhVal.QuadPart;
        reader_format(r);
        good = r.width && r.height;
    }
    if (!good) reader_close(r);
    return good;
}

// To the keyframe at or before this time.
static bool reader_seek(Reader &r, int64_t to) {
    PROPVARIANT v = {};
    v.vt = VT_I8;
    v.hVal.QuadPart = to > 0 ? to : 0;
    return SUCCEEDED(r.reader->SetCurrentPosition(GUID_NULL, v));
}

// 1 a frame, 0 the end, -1 an error.
static int reader_next(Reader &r, bool sound, Frame &f, int stem = 0) {
    const DWORD stream = !sound ? MF_SOURCE_READER_FIRST_VIDEO_STREAM : r.stems ? r.stem[stem] : r.mix;
    for (;;) {
        DWORD flags = 0;
        LONGLONG time = 0, length = 0;
        f = {};
        HRESULT hr = r.reader->ReadSample(stream, 0, nullptr, &flags, &time, &f.sample);
        if (FAILED(hr) || flags & MF_SOURCE_READERF_ERROR) { drop(f.sample); return -1; }
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED && !sound) reader_format(r);
        if (f.sample) {
            f.sample->GetSampleDuration(&length);
            f.time = time;
            f.end = time + (length > 0 ? length : SECOND / 60);
            return 1;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) return 0;
    }
}

// ---- From a decoded frame to a picture

struct Scaler {
    ID3D11Device *on;            // where the next four are
    ID3D11VideoProcessorEnumerator *list;
    ID3D11VideoProcessor *processor;
    ID3D11Texture2D *out, *back; // in the GPU, and where the processor can read it
    UINT in_w, in_h, w, h;
    uint32_t *pixels;            // the result, w * h
};

static void scaler_gpu_close(Scaler &s) {
    drop(s.back);
    drop(s.out);
    drop(s.processor);
    drop(s.list);
    drop(s.on);
}

static void scaler_close(Scaler &s) {
    scaler_gpu_close(s);
    free(s.pixels);
    s = {};
}

static ID3D11Texture2D *new_texture(ID3D11Device *on, UINT w, UINT h, bool read) {
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.Usage = read ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
    d.BindFlags = read ? 0 : D3D11_BIND_RENDER_TARGET;
    d.CPUAccessFlags = read ? D3D11_CPU_ACCESS_READ : 0;
    ID3D11Texture2D *t = nullptr;
    on->CreateTexture2D(&d, nullptr, &t);
    return t;
}

static bool on_gpu(IMFSample *sample) {
    IMFMediaBuffer *b = nullptr;
    IMFDXGIBuffer *g = nullptr;
    if (SUCCEEDED(sample->GetBufferByIndex(0, &b))) b->QueryInterface(&g);
    bool yes = g;
    drop(g);
    drop(b);
    return yes;
}

static bool scale_gpu(Scaler &s, const Reader &r, IMFSample *sample) {
    IMFMediaBuffer *b = nullptr;
    IMFDXGIBuffer *g = nullptr;
    ID3D11Texture2D *in = nullptr;
    ID3D11VideoDevice *device = nullptr;
    ID3D11DeviceContext *plain = nullptr;
    ID3D11VideoContext *context = nullptr;
    ID3D11VideoContext1 *colors = nullptr;
    ID3D11VideoProcessorInputView *from = nullptr;
    ID3D11VideoProcessorOutputView *to = nullptr;
    UINT slice = 0;
    bool good = false;
    r.gpu->GetImmediateContext(&plain);
    if (SUCCEEDED(sample->GetBufferByIndex(0, &b)) && SUCCEEDED(b->QueryInterface(&g)) && SUCCEEDED(g->GetResource(IID_PPV_ARGS(&in))) &&
        SUCCEEDED(g->GetSubresourceIndex(&slice)) && SUCCEEDED(r.gpu->QueryInterface(&device)) && SUCCEEDED(plain->QueryInterface(&context))) {
        D3D11_TEXTURE2D_DESC d;
        in->GetDesc(&d);
        if (!s.processor || s.on != r.gpu || s.in_w != d.Width || s.in_h != d.Height) {
            scaler_gpu_close(s);
            D3D11_VIDEO_PROCESSOR_CONTENT_DESC c = {D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, d.Width, d.Height, {60, 1}, s.w, s.h, D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
            if (SUCCEEDED(device->CreateVideoProcessorEnumerator(&c, &s.list))) device->CreateVideoProcessor(s.list, 0, &s.processor);
            s.out = new_texture(r.gpu, s.w, s.h, false);
            s.back = new_texture(r.gpu, s.w, s.h, true);
            s.on = r.gpu;
            s.on->AddRef();
            s.in_w = d.Width;
            s.in_h = d.Height;
        }
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC i = {0, D3D11_VPIV_DIMENSION_TEXTURE2D, {{0, slice}}};
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC o = {D3D11_VPOV_DIMENSION_TEXTURE2D, {}};
        if (s.processor && s.out && s.back && SUCCEEDED(device->CreateVideoProcessorInputView(in, s.list, &i, &from)) && SUCCEEDED(device->CreateVideoProcessorOutputView(s.out, s.list, &o, &to))) {
            RECT source = {(LONG)r.left, (LONG)r.top, (LONG)(r.left + r.width), (LONG)(r.top + r.height)}, all = {0, 0, (LONG)s.w, (LONG)s.h};
            context->VideoProcessorSetStreamSourceRect(s.processor, 0, TRUE, &source);
            context->VideoProcessorSetStreamDestRect(s.processor, 0, TRUE, &all);
            context->VideoProcessorSetStreamAutoProcessingMode(s.processor, 0, FALSE); // no "improvements" by the driver
            if (SUCCEEDED(context->QueryInterface(&colors))) {
                colors->VideoProcessorSetStreamColorSpace1(s.processor, 0, r.bt601 ? (r.full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601)
                                                                                   : (r.full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709));
                colors->VideoProcessorSetOutputColorSpace1(s.processor, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
            }
            D3D11_VIDEO_PROCESSOR_STREAM stream = {};
            stream.Enable = TRUE;
            stream.pInputSurface = from;
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(context->VideoProcessorBlt(s.processor, to, 0, 1, &stream))) {
                plain->CopyResource(s.back, s.out);
                if (SUCCEEDED(plain->Map(s.back, 0, D3D11_MAP_READ, 0, &m))) {
                    for (UINT y = 0; y < s.h; y++) memcpy(s.pixels + (size_t)y * s.w, (const BYTE *)m.pData + (size_t)y * m.RowPitch, s.w * 4);
                    plain->Unmap(s.back, 0);
                    good = true;
                }
            }
        }
    }
    drop(to);
    drop(from);
    drop(colors);
    drop(context);
    drop(plain);
    drop(device);
    drop(in);
    drop(g);
    drop(b);
    return good;
}

// Without the GPU it is RGB in memory. Each pixel is the average of what falls on it.
static bool scale_cpu(Scaler &s, const Reader &r, IMFSample *sample) {
    IMFMediaBuffer *b = nullptr;
    IMF2DBuffer *two = nullptr;
    BYTE *bits = nullptr;
    LONG pitch = 0;
    bool good = false;
    if (SUCCEEDED(sample->ConvertToContiguousBuffer(&b)) && SUCCEEDED(b->QueryInterface(&two)) && SUCCEEDED(two->Lock2D(&bits, &pitch))) {
        for (UINT y = 0; y < s.h; y++) {
            UINT y0 = (UINT)((uint64_t)y * r.height / s.h), y1 = (UINT)((uint64_t)(y + 1) * r.height / s.h);
            if (y1 <= y0) y1 = y0 + 1;
            for (UINT x = 0; x < s.w; x++) {
                UINT x0 = (UINT)((uint64_t)x * r.width / s.w), x1 = (UINT)((uint64_t)(x + 1) * r.width / s.w), sum[3] = {};
                if (x1 <= x0) x1 = x0 + 1;
                for (UINT j = y0; j < y1; j++) {
                    const BYTE *p = bits + (ptrdiff_t)pitch * (ptrdiff_t)(r.top + j) + (size_t)(r.left + x0) * 4;
                    for (UINT i = x0; i < x1; i++, p += 4) { sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2]; }
                }
                UINT n = (x1 - x0) * (y1 - y0);
                s.pixels[(size_t)y * s.w + x] = 0xff000000 | sum[2] / n << 16 | sum[1] / n << 8 | sum[0] / n;
            }
        }
        two->Unlock2D();
        good = true;
    }
    drop(two);
    drop(b);
    return good;
}

// The whole frame as w * h pixels in s.pixels.
static bool scale(Scaler &s, const Reader &r, IMFSample *sample, UINT w, UINT h) {
    if (!s.pixels || s.w != w || s.h != h) {
        scaler_close(s);
        s.w = w;
        s.h = h;
        s.pixels = (uint32_t *)malloc((size_t)w * h * 4);
        if (!s.pixels) return false;
    }
    return r.gpu ? scale_gpu(s, r, sample) : scale_cpu(s, r, sample);
}

static ID2D1Bitmap1 *to_bitmap(const uint32_t *pixels, UINT w, UINT h) {
    ID2D1Bitmap1 *b = nullptr;
    auto p = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}, 96, 96);
    ui_target->CreateBitmap({w, h}, pixels, w * 4, &p, &b);
    return b;
}

// ---- Small pictures

#define THUMBS 200
#define THUMB_BYTES (32u << 20)

struct Thumb {
    wchar_t *path; // NULL: free
    uint32_t at, serial;
    uint32_t want, have; // widths; more wanted than there is means work
    bool failed;
    uint64_t used, order;
    uint32_t *pixels;      // until the screen thread has made the bitmap
    ID2D1Bitmap1 *bitmap;
    uint32_t width, height;
    float pixel;
};

static Thumb thumbs[THUMBS];
static SRWLOCK thumb_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE thumb_work = CONDITION_VARIABLE_INIT, thumb_idle = CONDITION_VARIABLE_INIT;
static HANDLE thumb_thread;
static bool thumb_quit, thumb_cancel;
static wchar_t thumb_busy[PATH]; // the file open now
static uint32_t thumb_serial;
static uint64_t thumb_order;

static void thumb_free(Thumb &t) {
    drop(t.bitmap);
    free(t.pixels);
    free(t.path);
    t = {};
}

static bool thumb_open(const Thumb &t) { // still to be made, and still on the screen
    return t.path && !t.failed && t.want > t.have && t.used + 1 >= ui_frame;
}

static DWORD WINAPI thumb_main(void *) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    Scaler scaler = {};
    Gpu mine = {};
    bool have = false;
    AcquireSRWLockExclusive(&thumb_lock);
    while (!thumb_quit) {
        Thumb *first = nullptr;
        for (auto &t : thumbs) if (thumb_open(t) && (!first || t.order < first->order)) first = &t;
        if (!first) {
            if (!SleepConditionVariableSRW(&thumb_work, &thumb_lock, have ? 1000 : INFINITE, 0) && have) { // no more for now
                ReleaseSRWLockExclusive(&thumb_lock);
                scaler_close(scaler);
                gpu_give(mine);
                have = false;
                AcquireSRWLockExclusive(&thumb_lock);
            }
            continue;
        }
        wcscpy_s(thumb_busy, first->path);
        thumb_cancel = false;
        ReleaseSRWLockExclusive(&thumb_lock);

        if (have && gpu_gone(mine)) {
            scaler_close(scaler);
            gpu_give(mine);
            have = false;
        }
        if (!have) mine = gpu_take();
        have = true;
        Reader r;
        bool good = started && ((mine.device && reader_open(r, thumb_busy, false, &mine)) || reader_open(r, thumb_busy, false, nullptr));
        Frame f = {};
        int64_t at_key = -1; // the time asked for the frame in f
        AcquireSRWLockExclusive(&thumb_lock);
        for (;;) {
            // All of this file while it is open, from its start on.
            Thumb *next = nullptr;
            for (auto &t : thumbs) if (thumb_open(t) && same_path(t.path, thumb_busy) && (!next || t.at < next->at)) next = &t;
            if (!next || thumb_quit || thumb_cancel) break;
            uint32_t serial = next->serial, want = next->want, at = next->at;
            ReleaseSRWLockExclusive(&thumb_lock);

            uint32_t *picture = nullptr;
            UINT w = 0, h = 0;
            if (good && at_key != (int64_t)at) {
                int64_t from = (int64_t)at * 10000;
                drop(f.sample);
                if (r.duration && from > r.duration - SECOND / 10) from = r.duration - SECOND / 10;
                int got = reader_seek(r, from) ? reader_next(r, false, f) : -1;
                while (got == 1 && f.end <= 0) { drop(f.sample); got = reader_next(r, false, f); } // hidden by an edit list
                if (got == 1 && r.gpu && !on_gpu(f.sample)) { // this format has no decoder in the GPU
                    drop(f.sample);
                    reader_close(r);
                    got = (good = reader_open(r, thumb_busy, false, nullptr)) && reader_seek(r, from) ? reader_next(r, false, f) : -1;
                }
                at_key = got == 1 ? at : -1;
            }
            if (good && f.sample) {
                w = want < r.width ? want : r.width;
                h = (UINT)((float)w * (float)r.height / (float)r.width + 0.5f);
                if (!h) h = 1;
                if (scale(scaler, r, f.sample, w, h) && (picture = (uint32_t *)malloc((size_t)w * h * 4))) memcpy(picture, scaler.pixels, (size_t)w * h * 4);
            }

            AcquireSRWLockExclusive(&thumb_lock);
            if (next->serial != serial || !next->path) { // it was dropped meanwhile
                free(picture);
                continue;
            }
            if (picture) {
                free(next->pixels);
                next->pixels = picture;
                next->have = want;
                next->width = w;
                next->height = h;
                next->pixel = r.pixel;
            } else if (gpu_gone(mine)) {
                break; // from the start with a new one
            } else {
                next->failed = true; // not again until bu_forget
            }
            ui_poke();
        }
        ReleaseSRWLockExclusive(&thumb_lock);
        drop(f.sample);
        if (good) reader_close(r);
        AcquireSRWLockExclusive(&thumb_lock);
        thumb_busy[0] = 0;
        WakeAllConditionVariable(&thumb_idle);
    }
    ReleaseSRWLockExclusive(&thumb_lock);
    scaler_close(scaler);
    if (have) gpu_give(mine);
    CoUninitialize();
    return 0;
}

static void thumbs_stop(void) {
    if (thumb_thread) {
        AcquireSRWLockExclusive(&thumb_lock);
        thumb_quit = true;
        ReleaseSRWLockExclusive(&thumb_lock);
        WakeAllConditionVariable(&thumb_work);
        SetThreadPriority(thumb_thread, THREAD_PRIORITY_NORMAL);
        WaitForSingleObject(thumb_thread, INFINITE);
        CloseHandle(thumb_thread);
        thumb_thread = nullptr;
        thumb_quit = false;
    }
    for (auto &t : thumbs) thumb_free(t);
}

// Keeps the memory in its limit. What was just on the screen stays in any case.
static void thumbs_trim(void) {
    AcquireSRWLockExclusive(&thumb_lock);
    for (;;) {
        size_t bytes = 0;
        Thumb *old = nullptr;
        for (auto &t : thumbs) {
            if (!t.bitmap && !t.pixels) continue;
            bytes += (size_t)t.width * t.height * 4;
            if (t.used + 2 < ui_frame && (!old || t.used < old->used)) old = &t;
        }
        if (bytes <= THUMB_BYTES || !old) break;
        thumb_free(*old);
    }
    ReleaseSRWLockExclusive(&thumb_lock);
}

extern "C" int32_t bu_thumb(const uint8_t *path, size_t length, uint32_t at_ms, float x, float y, float w, float h, float radius) {
    wchar_t name[PATH];
    if (!ui_target || !(w > 0) || !(h > 0) || !to_wide(path, length, name)) return 0;
    D2D1_RECT_F to = {roundf(x * ui_scale), roundf(y * ui_scale), roundf((x + w) * ui_scale), roundf((y + h) * ui_scale)};
    float bw = to.right - to.left, bh = to.bottom - to.top;
    if (bw < 1 || bh < 1) return 0;
    float need = fmaxf(bw, bh * 16 / 9); // the box gets filled; nearly all clips are 16:9
    uint32_t want = need >= 640 ? 640 : need <= 128 ? 128 : ((uint32_t)need + 31) & ~31u;

    AcquireSRWLockExclusive(&thumb_lock);
    Thumb *t = nullptr, *old = nullptr;
    for (auto &k : thumbs) {
        if (k.path && k.at == at_ms && same_path(k.path, name)) { t = &k; break; }
        if (!old || (old->path && (!k.path || k.used < old->used))) old = &k;
    }
    if (!t && (!old->path || old->used < ui_frame)) {
        thumb_free(*old);
        t = old;
        if ((t->path = _wcsdup(name))) {
            t->at = at_ms;
            t->serial = ++thumb_serial;
        } else {
            t = nullptr;
        }
    }
    bool drawn = false;
    if (t) {
        if (t->used != ui_frame) t->order = ++thumb_order;
        t->used = ui_frame;
        if (want > t->want + t->want / 4) t->want = want; // a little too small is not worth decoding it again
        if (t->want > t->have && !t->failed) {
            if (!thumb_thread) thumb_thread = CreateThread(nullptr, 0, thumb_main, nullptr, 0, nullptr);
            WakeConditionVariable(&thumb_work);
        }
        if (t->pixels) {
            drop(t->bitmap);
            t->bitmap = to_bitmap(t->pixels, t->width, t->height);
            free(t->pixels);
            t->pixels = nullptr;
        }
        if (t->bitmap) {
            float pw = (float)t->width, ph = (float)t->height, wide = pw * t->pixel, kx = bw / wide, ky = bh / ph, k = fmaxf(kx, ky);
            float cw = bw / k / t->pixel, ch = bh / k; // the part of the picture with the shape of the box
            if (cw > pw) cw = pw;
            if (ch > ph) ch = ph;
            ui_picture(t->bitmap, {(pw - cw) / 2, (ph - ch) / 2, (pw + cw) / 2, (ph + ch) / 2}, to, radius);
            drawn = true;
        }
    }
    ReleaseSRWLockExclusive(&thumb_lock);
    return drawn;
}

// ---- Player

#define QUEUE 3
#define NEAR_END 9900 // positions are whole milliseconds, so one means the frame that begins within it

struct Player {
    HANDLE video, audio, video_event, audio_event;
    SRWLOCK lock;
    wchar_t path[PATH];
    // All below only under the lock.
    bool quit, play, ready, failed, ended, end_read; // end_read: the last frame is in the queue
    bool chasing;                                    // a wish is not on the screen yet
    int64_t wish;                                    // -1: none
    bool running, sound;                             // the clock runs / the sound shall begin at `hold` and start it
    bool silent;                                     // no sound to wait for
    int64_t hold, base;                              // where the clock stood at `base`
    uint32_t run;                                    // changes with each start and stop
    Frame queue[QUEUE], shown;
    uint32_t count, shown_serial;
    Reader info;                                     // format only
    uint32_t stems;                                  // the tracks to play instead of the mix, as in BcClip
    float levels[3];                                 // of each
    Gpu gpu;
};
static Player pl;       // all zero is closed
static float loud = 1;  // also under the lock

// The picture on the screen, only for the screen thread.
static Scaler video_scaler;
static ID2D1Bitmap1 *video_bitmap;
static UINT video_w, video_h;
static uint32_t video_serial;

static int64_t clock_at(int64_t now) {
    int64_t t = pl.running ? pl.hold + now - pl.base : pl.hold;
    return pl.info.duration && t > pl.info.duration ? pl.info.duration : t;
}

static DWORD WINAPI audio_main(void *);

static void clock_start(void) {
    if (!pl.play || !pl.ready || pl.chasing || pl.running || pl.sound) return;
    pl.run++;
    if (!pl.audio && !pl.silent) {
        pl.audio = CreateThread(nullptr, 0, audio_main, nullptr, 0, nullptr);
        if (!pl.audio) pl.silent = true;
    }
    if (pl.silent) {
        pl.running = true;
        pl.base = ui_now();
    } else {
        pl.sound = true;
        SetEvent(pl.audio_event);
    }
}

static void clock_stop(void) {
    pl.hold = clock_at(ui_now());
    pl.running = pl.sound = false;
    pl.run++;
    SetEvent(pl.audio_event);
}

static void show(Frame f) { // takes over the sample
    drop(pl.shown.sample);
    pl.shown = f;
    pl.shown_serial++;
    pl.ready = true;
}

static void queue_clear(void) {
    while (pl.count) drop(pl.queue[--pl.count].sample);
}

static Frame queue_pop(void) {
    Frame f = pl.queue[0];
    pl.count--;
    memmove(pl.queue, pl.queue + 1, pl.count * sizeof *pl.queue);
    return f;
}

static bool holds(const Frame &f, int64_t t) { return f.sample && f.time <= t + NEAR_END && t + NEAR_END < f.end; }

// Decodes until the frame of a time is there and shows it. `last_end` is where the decoder is.
static bool chase(Reader &r, int64_t target, int64_t &last_end) {
    AcquireSRWLockExclusive(&pl.lock);
    bool there = holds(pl.shown, target);
    if (!there) {
        while (pl.count) {
            Frame f = queue_pop();
            if (holds(f, target)) { show(f); there = true; break; }
            drop(f.sample);
        }
    }
    if (!there) pl.end_read = false;
    ReleaseSRWLockExclusive(&pl.lock);
    if (there) {
        ui_poke();
        return true;
    }
    // Going on is quicker than a jump back to a keyframe if the frame comes soon.
    bool jump = last_end < 0 || target < last_end - NEAR_END || target > last_end + SECOND / 2, again = false;
    int64_t begun = ui_now();
    Frame last = {}, f;
    if (jump && !reader_seek(r, target)) return false;
    for (;;) {
        int got = reader_next(r, false, f);
        if (got < 0 && last.sample && !gpu_gone(pl.gpu)) got = 0; // a damaged file: as far as it goes
        AcquireSRWLockExclusive(&pl.lock);
        if (pl.quit || got < 0) {
            ReleaseSRWLockExclusive(&pl.lock);
            drop(f.sample);
            drop(last.sample);
            return pl.quit;
        }
        if (!got) { // behind the last frame: show that one
            if (last.sample || (again && pl.shown.sample)) {
                if (last.sample) show(last);
                pl.end_read = true;
                last_end = -1;
                ReleaseSRWLockExclusive(&pl.lock);
                break;
            }
            ReleaseSRWLockExclusive(&pl.lock);
            if (again || !reader_seek(r, (target < r.duration ? target : r.duration) - 2 * SECOND)) return false;
            again = true;
            continue;
        }
        last_end = f.end;
        drop(last.sample);
        if (f.end > target + NEAR_END) {
            show(f);
            ReleaseSRWLockExclusive(&pl.lock);
            break;
        }
        // The mouse went on a little: that way without starting again, but let the user see where it is.
        if (pl.wish >= f.time && pl.wish <= target + 2 * SECOND) {
            target = pl.wish;
            pl.wish = -1;
            if (ui_now() - begun > SECOND / 10) {
                f.sample->AddRef();
                show(f);
                begun = ui_now();
                ui_poke();
            }
        }
        last = f;
        ReleaseSRWLockExclusive(&pl.lock);
    }
    ui_poke();
    return true;
}

static bool video_reader(Reader &r) {
    Gpu mine = gpu_take();
    bool good = started && ((mine.device && reader_open(r, pl.path, false, &mine)) || reader_open(r, pl.path, false, nullptr));
    if (good && r.gpu) { // is there a decoder in the GPU for it?
        Frame f = {};
        if (reader_next(r, false, f) != 1 || !on_gpu(f.sample)) {
            drop(f.sample);
            reader_close(r);
            good = reader_open(r, pl.path, false, nullptr);
        }
        drop(f.sample);
    }
    AcquireSRWLockExclusive(&pl.lock);
    pl.gpu = mine;
    if (good) {
        pl.info = r;
        pl.info.reader = nullptr;
        pl.info.bytes = nullptr;
    }
    ReleaseSRWLockExclusive(&pl.lock);
    return good;
}

static DWORD WINAPI video_main(void *) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Reader r = {};
    int64_t last_end = -1;
    uint32_t tries = 0;
    bool good = video_reader(r);
    AcquireSRWLockExclusive(&pl.lock);
    while (!pl.quit) {
        if (!good && gpu_gone(pl.gpu) && tries++ < 5) { // on with a new one where it was
            clock_stop();
            queue_clear();
            drop(pl.shown.sample);
            if (pl.wish < 0) pl.wish = pl.hold;
            pl.chasing = true;
            pl.end_read = false;
            Gpu old = pl.gpu;
            pl.gpu = {};
            pl.info.gpu = nullptr;
            ReleaseSRWLockExclusive(&pl.lock);
            reader_close(r);
            gpu_give(old);
            Sleep(200);
            last_end = -1;
            good = video_reader(r);
            AcquireSRWLockExclusive(&pl.lock);
            continue;
        }
        if (!good) {
            pl.failed = true;
            pl.play = pl.chasing = false;
            clock_stop();
            pl.wish = -1;
            queue_clear();
            ui_poke();
            break;
        }
        if (pl.wish >= 0) {
            int64_t target = pl.wish;
            pl.wish = -1;
            ReleaseSRWLockExclusive(&pl.lock);
            good = chase(r, target, last_end);
            AcquireSRWLockExclusive(&pl.lock);
            if (good && pl.wish < 0) {
                pl.chasing = false;
                clock_start();
            }
        } else if (pl.count < QUEUE && !pl.end_read && pl.play) {
            ReleaseSRWLockExclusive(&pl.lock);
            Frame f;
            int got = reader_next(r, false, f);
            AcquireSRWLockExclusive(&pl.lock);
            if (got == 1) {
                last_end = f.end;
                pl.queue[pl.count++] = f;
            } else {
                if (gpu_gone(pl.gpu)) good = false;
                pl.end_read = true; // after an error too: it plays as far as it goes
                last_end = -1;
            }
            if (pl.running && pl.count <= 1) ui_poke(); // it waits for this one
        } else {
            ReleaseSRWLockExclusive(&pl.lock);
            WaitForSingleObject(pl.video_event, INFINITE);
            AcquireSRWLockExclusive(&pl.lock);
        }
    }
    ReleaseSRWLockExclusive(&pl.lock);
    reader_close(r);
    CoUninitialize();
    return 0;
}

struct Sound {
    Reader r;
    IAudioClient *client;
    IAudioRenderClient *render;
    IAudioClock *clock;
    IAudioStreamVolume *volume;
    HANDLE event;
    UINT32 room;
    UINT64 rate;             // of the clock
    Frame piece;             // the one being written
    IMFMediaBuffer *data;
    BYTE *bytes;
    DWORD size, at;
    uint64_t written, silence; // frames
    int64_t from;
    bool end;
};

static void piece_done(Sound &s) {
    if (s.bytes) s.data->Unlock();
    s.bytes = nullptr;
    drop(s.data);
    drop(s.piece.sample);
}

static void sound_close(Sound &s) {
    if (s.client) s.client->Stop();
    piece_done(s);
    drop(s.volume);
    drop(s.clock);
    drop(s.render);
    drop(s.client);
}

static bool sound_open(Sound &s) {
    IMMDeviceEnumerator *all = nullptr;
    IMMDevice *device = nullptr;
    bool good = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all))) &&
                SUCCEEDED(all->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
                SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&s.client)) &&
                SUCCEEDED(s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                               SECOND / 10, 0, s.r.wave, nullptr)) &&
                SUCCEEDED(s.client->SetEventHandle(s.event)) && SUCCEEDED(s.client->GetBufferSize(&s.room)) && SUCCEEDED(s.client->GetService(IID_PPV_ARGS(&s.render))) &&
                SUCCEEDED(s.client->GetService(IID_PPV_ARGS(&s.clock))) && SUCCEEDED(s.clock->GetFrequency(&s.rate)) && SUCCEEDED(s.client->GetService(IID_PPV_ARGS(&s.volume)));
    drop(device);
    drop(all);
    if (!good) sound_close(s);
    return good;
}

// Mixes the other tracks into the piece of the first. All were written side by side, so theirs have its time and length.
static void sound_mix(Sound &s) {
    float levels[3];
    AcquireSRWLockExclusive(&pl.lock);
    memcpy(levels, pl.levels, sizeof levels);
    ReleaseSRWLockExclusive(&pl.lock);
    float *to = (float *)s.bytes, gain = levels[s.r.kind[0]];
    const DWORD n = s.size / 4;
    for (DWORD i = 0; i < n; i++) to[i] *= gain;
    for (int k = 1; k < s.r.stems; k++) {
        Frame f;
        if (reader_next(s.r, true, f, k) != 1) continue;
        IMFMediaBuffer *data = nullptr;
        BYTE *from;
        DWORD size;
        if (SUCCEEDED(f.sample->ConvertToContiguousBuffer(&data)) && SUCCEEDED(data->Lock(&from, nullptr, &size))) {
            gain = levels[s.r.kind[k]];
            for (DWORD i = 0; i < n && i < size / 4; i++) to[i] += ((const float *)from)[i] * gain;
            data->Unlock();
        }
        drop(data);
        drop(f.sample);
    }
    for (DWORD i = 0; i < n; i++) to[i] = to[i] > 1 ? 1 : to[i] < -1 ? -1 : to[i]; // as in the file
}

// The next piece of sound; cuts what is before the start, or leaves a silence if it begins later.
static bool sound_read(Sound &s) {
    const WAVEFORMATEX &w = *s.r.wave;
    while (!s.end) {
        piece_done(s);
        if (reader_next(s.r, true, s.piece) != 1) { s.end = true; break; }
        if (FAILED(s.piece.sample->ConvertToContiguousBuffer(&s.data)) || FAILED(s.data->Lock(&s.bytes, nullptr, &s.size))) { s.bytes = nullptr; s.end = true; break; }
        if (s.r.stems) sound_mix(s);
        int64_t place = llround((double)(s.piece.time - s.from) * w.nSamplesPerSec / SECOND) - (int64_t)s.written; // where it belongs
        s.at = 0;
        if (!s.written && place < 0) {
            uint64_t cut = (uint64_t)-place * w.nBlockAlign;
            if (cut >= s.size) continue;
            s.at = (DWORD)cut;
        } else if (place > (int64_t)w.nSamplesPerSec / 50) {
            s.silence = (uint64_t)place;
        }
        return true;
    }
    return false;
}

static bool sound_fill(Sound &s) {
    const WAVEFORMATEX &w = *s.r.wave;
    UINT32 full;
    if (FAILED(s.client->GetCurrentPadding(&full))) return false;
    for (UINT32 room = s.room - full; room;) {
        if (!s.silence && (!s.bytes || s.at >= s.size) && !sound_read(s)) break;
        uint64_t have = s.silence ? s.silence : (s.size - s.at) / w.nBlockAlign;
        UINT32 n = have < room ? (UINT32)have : room;
        if (!n) { s.at = s.size; continue; }
        BYTE *to;
        if (FAILED(s.render->GetBuffer(n, &to))) return false;
        bool quiet = s.silence;
        if (quiet) {
            s.silence -= n;
        } else {
            memcpy(to, s.bytes + s.at, (size_t)n * w.nBlockAlign);
            s.at += n * w.nBlockAlign;
        }
        s.render->ReleaseBuffer(n, quiet ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
        s.written += n;
        room -= n;
    }
    return true;
}

static DWORD WINAPI audio_main(void *) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    Sound s = {};
    s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    bool on = false, opened = started && reader_open(s.r, pl.path, true, nullptr);
    if (opened && pl.stems && !reader_stems(s.r, pl.stems)) { // then the mix
        reader_close(s.r);
        opened = reader_open(s.r, pl.path, true, nullptr);
    }
    uint32_t mine = 0;
    int64_t begun = 0;
    float set = -1; // volume of the stream
    for (;;) {
        AcquireSRWLockExclusive(&pl.lock);
        bool quit = pl.quit, sound = pl.sound || pl.running;
        uint32_t run = pl.run;
        int64_t from = pl.hold;
        float volume = loud;
        ReleaseSRWLockExclusive(&pl.lock);
        if (quit) break;
        if (on && run != mine) {
            s.client->Stop();
            s.client->Reset();
            on = false;
        }
        if (sound && run != mine) {
            mine = run;
            piece_done(s);
            s.written = s.silence = 0;
            s.end = false;
            s.from = from;
            on = opened && (s.client || sound_open(s)) && reader_seek(s.r, from) && sound_fill(s);
            set = -1;
            if (on) {
                for (UINT32 i = 0; i < s.r.wave->nChannels; i++) s.volume->SetChannelVolume(i, volume);
                set = volume;
                on = SUCCEEDED(s.client->Start());
                begun = ui_now();
            }
            if (!on) { // no sound, or no device for it: go on without
                sound_close(s);
                AcquireSRWLockExclusive(&pl.lock);
                if (!opened) pl.silent = true;
                if (pl.run == run && !pl.running) {
                    pl.sound = false;
                    pl.running = true;
                    pl.base = ui_now();
                    ui_poke();
                }
                ReleaseSRWLockExclusive(&pl.lock);
            }
        }
        if (on) {
            UINT64 place = 0, when = 0;
            bool good = sound_fill(s) && SUCCEEDED(s.clock->GetPosition(&place, &when));
            if (good && set != volume) {
                for (UINT32 i = 0; i < s.r.wave->nChannels; i++) s.volume->SetChannelVolume(i, volume);
                set = volume;
            }
            AcquireSRWLockExclusive(&pl.lock);
            if (pl.run != run) {
            } else if (!good) { // the device is gone, for example a headset; again with the new one
                clock_stop();
                clock_start();
            } else {
                int64_t heard = s.from + (int64_t)((double)place / (double)s.rate * SECOND);
                bool over = s.end && place + s.rate / 10 >= s.written * s.rate / s.r.wave->nSamplesPerSec;
                if (!pl.running) {
                    if (place || (s.end && !s.written) || ui_now() - begun > SECOND / 2) { // it plays, or there is none left here
                        pl.sound = false;
                        pl.running = true;
                        pl.hold = heard;
                        pl.base = place ? (int64_t)when : ui_now();
                        ui_poke();
                    }
                } else if (!over && place) { // small steps, or frames would come twice or not at all
                    int64_t off = heard - (pl.hold + (int64_t)when - pl.base);
                    pl.hold += off > SECOND / 12 || off < -SECOND / 12 ? off : off / 32;
                }
            }
            ReleaseSRWLockExclusive(&pl.lock);
            if (!good) {
                sound_close(s);
                on = false;
                Sleep(50); // the new one may take a moment
                continue;
            }
        }
        HANDLE both[2] = {pl.audio_event, s.event};
        WaitForMultipleObjects(on ? 2 : 1, both, FALSE, on ? 100 : INFINITE);
    }
    sound_close(s);
    reader_close(s.r);
    CloseHandle(s.event);
    CoUninitialize();
    return 0;
}

// Shows the frame whose time has come.
static void advance(void) {
    if (!pl.video) return;
    bool moved = false;
    AcquireSRWLockExclusive(&pl.lock);
    if (pl.running) {
        int64_t t = clock_at(ui_now()) + 5000; // the timer may come a little early
        while (pl.count && pl.queue[0].time <= t) { show(queue_pop()); moved = true; }
        if (pl.end_read && !pl.count && !pl.chasing && (t >= pl.shown.end || t >= pl.info.duration)) {
            pl.play = false;
            clock_stop();
            pl.hold = pl.info.duration;
            pl.ended = true;
        }
    }
    ReleaseSRWLockExclusive(&pl.lock);
    if (moved) SetEvent(pl.video_event);
}

int64_t media_due(void) {
    int64_t due = INT64_MAX;
    if (!pl.video) return due;
    AcquireSRWLockExclusive(&pl.lock);
    if (pl.running && !pl.chasing) {
        int64_t place = pl.count ? pl.queue[0].time : pl.end_read ? (pl.shown.end < pl.info.duration ? pl.shown.end : pl.info.duration) : INT64_MAX;
        if (place != INT64_MAX) due = pl.base + place - pl.hold;
    }
    ReleaseSRWLockExclusive(&pl.lock);
    return due;
}

void media_frame(void) {
    advance();
    if (!(ui_frame & 15)) thumbs_trim();
}

extern "C" int32_t bu_video_open(const uint8_t *path, size_t length) {
    wchar_t name[PATH];
    bu_video_close();
    if (!ui_target || !to_wide(path, length, name)) return 0;
    DWORD a = GetFileAttributesW(name);
    if (a == INVALID_FILE_ATTRIBUTES || a & FILE_ATTRIBUTE_DIRECTORY) return 0;
    pl = {};
    wcscpy_s(pl.path, name);
    pl.chasing = true; // to the first frame
    pl.video_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    pl.audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    pl.video = CreateThread(nullptr, 0, video_main, nullptr, 0, nullptr);
    return pl.video != nullptr;
}

extern "C" void bu_video_close(void) {
    if (pl.video) {
        AcquireSRWLockExclusive(&pl.lock);
        pl.quit = true;
        ReleaseSRWLockExclusive(&pl.lock);
        SetEvent(pl.video_event);
        SetEvent(pl.audio_event);
        WaitForSingleObject(pl.video, INFINITE); // first this one: it can still start the other
        CloseHandle(pl.video);
        if (pl.audio) {
            WaitForSingleObject(pl.audio, INFINITE);
            CloseHandle(pl.audio);
        }
    }
    if (pl.video_event) CloseHandle(pl.video_event);
    if (pl.audio_event) CloseHandle(pl.audio_event);
    queue_clear();
    drop(pl.shown.sample);
    drop(video_bitmap);
    scaler_close(video_scaler);
    if (pl.video) gpu_give(pl.gpu);
    pl = {};
    video_w = video_h = 0;
}

extern "C" void bu_video_seek(uint32_t ms) {
    if (!pl.video) return;
    AcquireSRWLockExclusive(&pl.lock);
    if (!pl.failed) {
        int64_t t = (int64_t)ms * 10000;
        if (pl.info.duration && t > pl.info.duration) t = pl.info.duration;
        clock_stop();
        pl.hold = pl.wish = t;
        pl.chasing = true;
        pl.ended = false;
    }
    ReleaseSRWLockExclusive(&pl.lock);
    SetEvent(pl.video_event);
}

extern "C" void bu_video_play(uint32_t play) {
    if (!pl.video) return;
    if (play && pl.ended) bu_video_seek(0); // from the start again
    AcquireSRWLockExclusive(&pl.lock);
    if (!pl.failed && pl.play != (play != 0)) {
        pl.play = play != 0;
        if (play) clock_start();
        else clock_stop();
    }
    ReleaseSRWLockExclusive(&pl.lock);
    SetEvent(pl.video_event);
}

extern "C" void bu_video_volume(float volume) {
    AcquireSRWLockExclusive(&pl.lock);
    loud = volume > 0 ? fminf(volume, 1) : 0;
    ReleaseSRWLockExclusive(&pl.lock);
    if (pl.audio_event) SetEvent(pl.audio_event);
}

// Plays the tracks of a clip, each as loud as this, instead of their mix. Which they are is only asked for before it plays.
extern "C" void bu_video_levels(uint32_t stems, float game, float chat, float mic) {
    AcquireSRWLockExclusive(&pl.lock);
    pl.stems = stems;
    pl.levels[0] = game, pl.levels[1] = chat, pl.levels[2] = mic;
    ReleaseSRWLockExclusive(&pl.lock);
}

extern "C" void bu_video_state(BuVideo *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!pl.video) return;
    AcquireSRWLockExclusive(&pl.lock);
    out->ready = pl.ready;
    out->playing = pl.play;
    out->ended = pl.ended;
    out->failed = pl.failed;
    out->position_ms = (uint32_t)(clock_at(ui_now()) / 10000);
    out->duration_ms = (uint32_t)(pl.info.duration / 10000);
    out->width = (float)pl.info.width * pl.info.pixel;
    out->height = (float)pl.info.height;
    ReleaseSRWLockExclusive(&pl.lock);
}

// The frame shown now as tw * th pixels in video_bitmap. FALSE if there is none.
static bool video_picture(IMFSample *sample, const Reader &info, uint32_t serial, UINT tw, UINT th) {
    if (!video_bitmap || tw != video_w || th != video_h || video_serial != serial) {
        if (scale(video_scaler, info, sample, tw, th)) {
            if (video_bitmap && (tw != video_w || th != video_h)) drop(video_bitmap);
            if (video_bitmap) video_bitmap->CopyFromMemory(nullptr, video_scaler.pixels, tw * 4);
            else video_bitmap = to_bitmap(video_scaler.pixels, tw, th);
            video_w = tw;
            video_h = th;
            video_serial = serial;
        }
    }
    return video_bitmap;
}

// The caller releases the sample and info.gpu.
static IMFSample *shown_now(Reader &info, uint32_t &serial) {
    AcquireSRWLockExclusive(&pl.lock);
    IMFSample *sample = pl.shown.sample;
    if (sample) sample->AddRef();
    serial = pl.shown_serial;
    info = pl.info;
    if (sample && info.gpu) info.gpu->AddRef(); // the player may be about to change it
    ReleaseSRWLockExclusive(&pl.lock);
    return sample;
}

extern "C" void bu_video_draw(float x, float y, float w, float h, float radius) {
    if (!ui_target || !(w > 0) || !(h > 0)) return;
    bu_rect(x, y, w, h, radius, 0xff000000);
    if (!pl.video) return;
    Reader info;
    uint32_t serial;
    IMFSample *sample = shown_now(info, serial);
    if (!sample) return;

    float left = roundf(x * ui_scale), top = roundf(y * ui_scale), bw = roundf((x + w) * ui_scale) - left, bh = roundf((y + h) * ui_scale) - top;
    float vw = (float)info.width * info.pixel, vh = (float)info.height, k = fminf(bw / vw, bh / vh);
    float pw = fmaxf(1, roundf(vw * k)), ph = fmaxf(1, roundf(vh * k));
    if (bw - pw < 2) pw = fmaxf(bw, 1); // no hairline of black
    if (bh - ph < 2) ph = fmaxf(bh, 1);
    bool good = video_picture(sample, info, serial, pw < 8192 ? (UINT)pw : 8192, ph < 8192 ? (UINT)ph : 8192);
    drop(sample);
    drop(info.gpu);
    if (!good) return;
    float px = left + floorf((bw - pw) / 2), py = top + floorf((bh - ph) / 2);
    bool all = pw == bw && ph == bh;
    if (radius > 0 && !all) bu_push_clip(x, y, w, h, radius);
    ui_picture(video_bitmap, {0, 0, (float)video_w, (float)video_h}, {px, py, px + pw, py + ph}, all ? radius : 0);
    if (radius > 0 && !all) bu_pop_clip();
}

// A part of the picture in video_scaler.pixels, so small that it is soft when it is drawn large.
static void draw_blurred(const BcLayer &l, D2D1_RECT_F to) {
    enum { MOST = 64 };
    static uint32_t cells[MOST * MOST];
    static float a[MOST * MOST][3], b[MOST * MOST][3];
    float w = to.right - to.left, h = to.bottom - to.top, k = 36 / fminf(w, h);
    int nx = (int)fminf(fmaxf(w * k, 2), MOST), ny = (int)fminf(fmaxf(h * k, 2), MOST);
    constexpr int TAPS = 6;
    for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++) {
        float *c = a[y * nx + x];
        c[0] = c[1] = c[2] = 0;
        for (int j = 0; j < TAPS; j++) for (int i = 0; i < TAPS; i++) {
            float u = l.x + l.w * ((float)x + ((float)i + 0.5f) / TAPS) / (float)nx, v = l.y + l.h * ((float)y + ((float)j + 0.5f) / TAPS) / (float)ny;
            UINT px = (UINT)fminf(fmaxf(u, 0) * (float)video_w, (float)video_w - 1), py = (UINT)fminf(fmaxf(v, 0) * (float)video_h, (float)video_h - 1);
            uint32_t p = video_scaler.pixels[(size_t)py * video_w + px];
            for (int n = 0; n < 3; n++) c[n] += (float)(p >> n * 8 & 255) / (TAPS * TAPS);
        }
    }
    for (int pass = 0; pass < 2; pass++) { // 1 2 1, across and down
        for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++) for (int n = 0; n < 3; n++)
            b[y * nx + x][n] = (a[y * nx + (x ? x - 1 : 0)][n] + 2 * a[y * nx + x][n] + a[y * nx + (x + 1 < nx ? x + 1 : x)][n]) / 4;
        for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++) for (int n = 0; n < 3; n++)
            a[y * nx + x][n] = (b[(y ? y - 1 : 0) * nx + x][n] + 2 * b[y * nx + x][n] + b[(y + 1 < ny ? y + 1 : y) * nx + x][n]) / 4;
    }
    for (int i = 0; i < nx * ny; i++) cells[i] = 0xff000000 | (uint32_t)(a[i][2] + 0.5f) << 16 | (uint32_t)(a[i][1] + 0.5f) << 8 | (uint32_t)(a[i][0] + 0.5f);
    ID2D1Bitmap1 *soft = to_bitmap(cells, (UINT)nx, (UINT)ny);
    if (soft) ui_picture(soft, {0, 0, (float)nx, (float)ny}, to, 0);
    drop(soft);
}

extern "C" void bu_video_frame(float x, float y, float w, float h, float radius, const BcFrame *frame) {
    if (!ui_target || !frame || !(w > 0) || !(h > 0)) return;
    bu_rect(x, y, w, h, radius, 0xff000000);
    if (!pl.video) return;
    Reader info;
    uint32_t serial;
    IMFSample *sample = shown_now(info, serial);
    if (!sample) return;

    float left = roundf(x * ui_scale), top = roundf(y * ui_scale), bw = roundf((x + w) * ui_scale) - left, bh = roundf((y + h) * ui_scale) - top;
    // As large as the sharpest layer needs, but this is only a preview.
    float pw = 2, ph = 2;
    for (uint32_t i = 0; i < frame->count && i < 2; i++) {
        const BcLayer &l = frame->layers[i];
        pw = fmaxf(pw, bw * l.to_w / fmaxf(l.w, 0.01f));
        ph = fmaxf(ph, bh * l.to_h / fmaxf(l.h, 0.01f));
    }
    pw = fminf(pw, fminf((float)info.width, 1280));
    ph = fminf(ph, fminf((float)info.height, 1280));
    bool good = video_picture(sample, info, serial, (UINT)roundf(pw), (UINT)roundf(ph));
    drop(sample);
    drop(info.gpu);
    if (!good) return;
    bu_push_clip(x, y, w, h, radius);
    if (frame->blur && video_scaler.pixels) draw_blurred(frame->back, {left, top, left + bw, top + bh});
    for (uint32_t i = 0; i < frame->count && i < 2; i++) {
        const BcLayer &l = frame->layers[i];
        float vw = (float)video_w, vh = (float)video_h;
        ui_picture(video_bitmap, {l.x * vw, l.y * vh, (l.x + l.w) * vw, (l.y + l.h) * vh},
                   {left + roundf(bw * l.to_x), top + roundf(bh * l.to_y), left + roundf(bw * (l.to_x + l.to_w)), top + roundf(bh * (l.to_y + l.to_h))}, 0);
    }
    bu_pop_clip();
}

extern "C" void bu_forget(const uint8_t *path, size_t length) {
    wchar_t name[PATH];
    if (!to_wide(path, length, name)) return;
    if (pl.video && same_path(pl.path, name)) bu_video_close();
    AcquireSRWLockExclusive(&thumb_lock);
    for (auto &t : thumbs) if (t.path && same_path(t.path, name)) thumb_free(t);
    while (thumb_thread && same_path(thumb_busy, name)) {
        thumb_cancel = true;
        SetThreadPriority(thumb_thread, THREAD_PRIORITY_NORMAL); // it is waited for, also while a game takes all it can
        SleepConditionVariableSRW(&thumb_idle, &thumb_lock, INFINITE, 0);
        SetThreadPriority(thumb_thread, THREAD_PRIORITY_BELOW_NORMAL);
    }
    ReleaseSRWLockExclusive(&thumb_lock);
}

void media_lost(void) { // the device of the window; the one that decodes is not touched
    AcquireSRWLockExclusive(&thumb_lock);
    for (auto &t : thumbs) {
        if (!t.bitmap) continue;
        drop(t.bitmap);
        t.have = 0;
    }
    ReleaseSRWLockExclusive(&thumb_lock);
    drop(video_bitmap);
}

void media_stop(void) {
    bu_video_close();
    thumbs_stop();
    if (started) MFShutdown();
    started = false;
}
