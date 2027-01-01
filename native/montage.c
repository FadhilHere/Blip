// Makes one video out of several clips (project.h). If they only have to be joined, clips.c does that without encoding.
// Otherwise every frame and every moment of sound of the new video is made here from its time, so nothing can drift.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3d10.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <shlobj.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "internal.h"
#include "cutting.h"
#include "montage_shader.h"

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define TRY(x) do { hr = (x); if (FAILED(hr)) { where = __LINE__; goto done; } } while (0)
#ifndef MONTAGE_GPU
#define MONTAGE_GPU TRUE
#endif

// ---- The project -----------------------------------------------------------------------------------------

static BcProject project;

void bc_project_new(void) {
    project.count = project.effects_count = project.fade = 0;
    project.music[0] = 0;
    project.music_volume = project.clip_volume = 100;
}

int32_t bc_project_piece(const char *path, uint32_t from_ms, uint32_t to_ms, uint32_t volume) {
    if (project.count == PROJECT_PIECES || to_ms <= from_ms || volume > 200) return 0;
    BcPiece *p = &project.pieces[project.count];
    if (!widen(path, p->path) || !p->path[0]) return 0;
    p->from_ms = from_ms;
    p->to_ms = to_ms;
    p->volume = volume;
    p->first = project.effects_count;
    p->count = 0;
    project.count++;
    return 1;
}

int32_t bc_project_effect(uint32_t from_ms, uint32_t to_ms, uint32_t speed, float zoom, float x, float y) {
    if (!project.count || project.effects_count == PROJECT_EFFECTS || to_ms <= from_ms) return 0;
    BcPiece *p = &project.pieces[project.count - 1];
    if (p->count && from_ms < project.effects[project.effects_count - 1].to_ms) return 0;
    if (speed != 100 && speed != 50 && speed != 25) return 0;
    if (!(zoom >= 1 && zoom <= 16 && x >= 0 && x <= 1 && y >= 0 && y <= 1)) return 0; // also for NaN
    project.effects[project.effects_count++] = (BcEffect){from_ms, to_ms, speed, zoom, x, y};
    p->count++;
    return 1;
}

int32_t bc_project_music(const char *path, uint32_t volume, uint32_t clip_volume, uint32_t fade) {
    wchar_t name[PROJECT_PATH] = L"";
    if (volume > 200 || clip_volume > 200 || (path && !widen(path, name))) return 0;
    memcpy(project.music, name, sizeof name);
    project.music_volume = volume;
    project.clip_volume = clip_volume;
    project.fade = fade != 0;
    return 1;
}

int32_t bc_project_instant(void) { return join_clips(&project, NULL); }

// A part of a piece with one speed.
typedef struct {
    int64_t from, to, source; // 100 ns: in the new video, and where it begins in the clip
    uint32_t speed, piece;
} Stretch;

typedef struct {
    BcProject p;
    wchar_t to[PROJECT_PATH];
    uint32_t width, height;
    uint64_t max_bytes;
    ClipInfo clips[PROJECT_PIECES];
    Stretch stretches[PROJECT_PIECES + 2 * PROJECT_EFFECTS + 1];
    uint32_t count;
    int64_t length; // of the new video
    BOOL sound;
} Montage;

// The first stretch of the next piece is at its start, so these are also the places for the joins.
static void find_stretches(Montage *m) {
    for (uint32_t i = 0; i < m->p.count; i++) {
        const BcPiece *c = &m->p.pieces[i];
        int64_t at = c->from_ms * PROJECT_MS, end = c->to_ms * PROJECT_MS, to;
        while (at < end) {
            uint32_t speed = project_speed(project_stretch(&m->p, c, at, &to));
            int64_t length = (to - at) * 100 / speed;
            m->stretches[m->count++] = (Stretch){m->length, m->length + length, at, speed, i};
            m->length += length;
            at = to;
        }
    }
}

// Does a piece go on where the one before it stopped? Then it must not be heard that there are two.
static BOOL goes_on(const BcProject *p, uint32_t piece) {
    if (!piece || piece >= p->count) return FALSE;
    const BcPiece *a = &p->pieces[piece - 1], *b = a + 1;
    return a->to_ms == b->from_ms && a->volume == b->volume && !lstrcmpiW(a->path, b->path);
}

// ---- Pictures of a clip ----------------------------------------------------------------------------------

typedef struct {
    IMFSourceReader *reader;
    const wchar_t *path;
    const ClipInfo *info;
    ID3D11Device *device;         // NULL without the GPU
    ID3D11DeviceContext *context;
    IMFSample *next;              // the picture after the one that is shown
    int64_t time, next_time;      // in the clip
    BOOL shown, over;
    uint32_t width, height, stride, lines; // the picture, and the memory it comes in
    ID3D11Texture2D *texture;     // the picture that is shown, or in `pixels`
    ID3D11ShaderResourceView *light, *color;
    uint8_t *pixels;
    float to_light[4], to_u[4], to_v[4]; // to the colors of the new video
} Film;

static void film_forget(Film *f) {
    RELEASE(f->light);
    RELEASE(f->color);
    RELEASE(f->texture);
    free(f->pixels);
    f->pixels = NULL;
    f->shown = FALSE;
}

static void film_close(Film *f) {
    film_forget(f);
    RELEASE(f->next);
    RELEASE(f->reader);
    *f = (Film){0};
}

// From the colors of the clip to BT.709 with the usual range. All are from 0 to 1, as the shader sees them.
static void film_colors(Film *f, uint32_t matrix, BOOL full) {
    double kr = 0.2126, kb = 0.0722;
    if (matrix == MFVideoTransferMatrix_BT601) kr = 0.299, kb = 0.114;
    if (matrix == MFVideoTransferMatrix_SMPTE240M) kr = 0.212, kb = 0.087;
    if (matrix == MFVideoTransferMatrix_BT2020_10 || matrix == MFVideoTransferMatrix_BT2020_12) kr = 0.2627, kb = 0.0593;
    float *rows[] = {f->to_light, f->to_u, f->to_v};
    double out[4][3];
    for (int i = 0; i < 4; i++) { // what black gives, and then a little of each
        double y = ((i == 1) * 255 - (full ? 0 : 16)) / (full ? 255.0 : 219.0);
        double u = ((i == 2) * 255 - 128) / (full ? 255.0 : 224.0), v = ((i == 3) * 255 - 128) / (full ? 255.0 : 224.0);
        double r = y + 2 * (1 - kr) * v, b = y + 2 * (1 - kb) * u, g = (y - kr * r - kb * b) / (1 - kr - kb);
        y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        out[i][0] = (16 + 219 * y) / 255;
        out[i][1] = (128 + 224 * (b - y) / 1.8556) / 255;
        out[i][2] = (128 + 224 * (r - y) / 1.5748) / 255;
    }
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < 3; i++) rows[k][i] = (float)(out[i + 1][k] - out[0][k]);
        rows[k][3] = (float)out[0][k];
    }
}

// The decoder may tell its size only after the first picture, and it is often larger than the picture: 1088 lines for 1080.
static HRESULT film_format(Film *f) {
    IMFMediaType *type = NULL, *native = NULL;
    UINT64 size = 0;
    UINT32 stride = 0, matrix = 0, range = 0;
    HRESULT hr = IMFSourceReader_GetCurrentMediaType(f->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &type);
    if (SUCCEEDED(hr)) hr = IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &size);
    if (SUCCEEDED(hr)) {
        uint32_t wide = (uint32_t)(size >> 32), high = (uint32_t)size;
        uint32_t width = min(f->info->facts.width, wide) & ~1u, height = min(f->info->facts.height, high) & ~1u;
        if (width != f->width || height != f->height) film_forget(f);
        f->width = width;
        f->height = height;
        f->lines = high;
        f->stride = wide;
        if (SUCCEEDED(IMFMediaType_GetUINT32(type, &MF_MT_DEFAULT_STRIDE, &stride)) && stride >= wide && stride < 65536) f->stride = stride;
        if (f->width < 2 || f->height < 2 || f->width > 16384 || f->height > 16384) hr = MF_E_INVALIDMEDIATYPE;
        IMFSourceReader_GetNativeMediaType(f->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native);
        if (FAILED(IMFMediaType_GetUINT32(type, &MF_MT_YUV_MATRIX, &matrix)) && native) IMFMediaType_GetUINT32(native, &MF_MT_YUV_MATRIX, &matrix);
        if (FAILED(IMFMediaType_GetUINT32(type, &MF_MT_VIDEO_NOMINAL_RANGE, &range)) && native) IMFMediaType_GetUINT32(native, &MF_MT_VIDEO_NOMINAL_RANGE, &range);
        if (!matrix && f->height <= 576) matrix = MFVideoTransferMatrix_BT601; // what players take for small ones
        film_colors(f, matrix, range == MFNominalRange_0_255);
    }
    RELEASE(native);
    RELEASE(type);
    return hr;
}

static HRESULT film_read(Film *f) {
    HRESULT hr = S_OK;
    int where = 0;
    RELEASE(f->next);
    while (!f->next && !f->over) {
        DWORD flags = 0;
        LONGLONG time = 0;
        if (job_cancel) TRY(E_ABORT);
        TRY(IMFSourceReader_ReadSample(f->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, NULL, &flags, &time, &f->next));
        if (flags & MF_SOURCE_READERF_ERROR) TRY(E_FAIL);
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) TRY(film_format(f));
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) f->over = TRUE;
        f->next_time = time - f->info->video_start;
    }
done:
    if (FAILED(hr) && !job_cancel) logf_("Reading a clip failed at line %d: 0x%08lx", where, hr);
    return hr;
}

// Starts with the first picture that is needed for the time `from`. Goes on with the same reader if it can.
static HRESULT film_open(Film *f, const wchar_t *path, const ClipInfo *info, int64_t from, ID3D11Device *device, ID3D11DeviceContext *context, IMFDXGIDeviceManager *manager) {
    HRESULT hr = S_OK;
    int where = 0;
    IMFAttributes *options = NULL;
    IMFMediaType *type = NULL;
    BOOL same = f->reader && !lstrcmpiW(f->path, path);
    if (same && f->shown && from >= f->time && !f->over && from - f->next_time < SECOND / 2) return S_OK;
    if (!same) {
        film_close(f);
        f->path = path;
        f->info = info;
        f->device = device;
        f->context = context;
        TRY(MFCreateAttributes(&options, 2));
        IMFAttributes_SetUINT32(options, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, device != NULL);
        if (device) IMFAttributes_SetUnknown(options, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)manager);
        TRY(open_reader(path, options, &f->reader));
        TRY(IMFSourceReader_SetStreamSelection(f->reader, MF_SOURCE_READER_ALL_STREAMS, FALSE));
        TRY(IMFSourceReader_SetStreamSelection(f->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE));
        TRY(MFCreateMediaType(&type));
        IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
        TRY(IMFSourceReader_SetCurrentMediaType(f->reader, MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type));
        TRY(film_format(f));
    }
    RELEASE(f->next);
    f->over = f->shown = FALSE;
    PROPVARIANT place = {.vt = VT_I8};
    place.hVal.QuadPart = max(from + info->video_start, 0);
    if (same || place.hVal.QuadPart) TRY(IMFSourceReader_SetCurrentPosition(f->reader, &GUID_NULL, &place));
    TRY(film_read(f));
done:
    if (FAILED(hr) && !job_cancel) logf_("Opening a clip failed at line %d: 0x%08lx", where, hr);
    RELEASE(type);
    RELEASE(options);
    return hr;
}

// Takes a copy of the picture, so that the decoder gets its memory back.
static HRESULT film_take(Film *f, IMFSample *sample) {
    HRESULT hr;
    int where = 0;
    IMFMediaBuffer *buffer = NULL;
    IMFDXGIBuffer *gpu = NULL;
    ID3D11Texture2D *from = NULL;
    BYTE *data = NULL;
    DWORD size;
    if (f->device && !f->texture) {
        D3D11_TEXTURE2D_DESC d = {.Width = f->width, .Height = f->height, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_NV12,
                                  .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
        TRY(ID3D11Device_CreateTexture2D(f->device, &d, NULL, &f->texture));
        D3D11_SHADER_RESOURCE_VIEW_DESC v = {.Format = DXGI_FORMAT_R8_UNORM, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MipLevels = 1}};
        TRY(ID3D11Device_CreateShaderResourceView(f->device, (ID3D11Resource *)f->texture, &v, &f->light));
        v.Format = DXGI_FORMAT_R8G8_UNORM;
        TRY(ID3D11Device_CreateShaderResourceView(f->device, (ID3D11Resource *)f->texture, &v, &f->color));
    }
    TRY(IMFSample_GetBufferByIndex(sample, 0, &buffer));
    if (f->device) IMFMediaBuffer_QueryInterface(buffer, &IID_IMFDXGIBuffer, (void **)&gpu);
    if (gpu) {
        UINT slice = 0;
        D3D11_BOX box = {0, 0, 0, f->width, f->height, 1};
        TRY(IMFDXGIBuffer_GetResource(gpu, &IID_ID3D11Texture2D, (void **)&from));
        TRY(IMFDXGIBuffer_GetSubresourceIndex(gpu, &slice));
        ID3D11DeviceContext_CopySubresourceRegion(f->context, (ID3D11Resource *)f->texture, 0, 0, 0, 0, (ID3D11Resource *)from, slice, &box);
    } else { // no hardware decoder for this format, or no GPU at all
        size_t w = f->width, h = f->height;
        if (!f->pixels) f->pixels = malloc(w * h * 3 / 2);
        if (!f->pixels) TRY(E_OUTOFMEMORY);
        RELEASE(buffer);
        TRY(IMFSample_ConvertToContiguousBuffer(sample, &buffer));
        TRY(IMFMediaBuffer_Lock(buffer, &data, NULL, &size));
        if (size < (uint64_t)f->stride * f->lines * 3 / 2) TRY(MF_E_BUFFERTOOSMALL);
        for (size_t y = 0; y < h; y++) memcpy(f->pixels + y * w, data + y * f->stride, w);
        for (size_t y = 0; y < h / 2; y++) memcpy(f->pixels + (h + y) * w, data + (f->lines + y) * f->stride, w);
        if (f->device) ID3D11DeviceContext_UpdateSubresource(f->context, (ID3D11Resource *)f->texture, 0, NULL, f->pixels, f->width, 0);
    }
done:
    if (FAILED(hr)) logf_("Taking a picture failed at line %d: 0x%08lx", where, hr);
    if (data) IMFMediaBuffer_Unlock(buffer);
    RELEASE(from);
    RELEASE(gpu);
    RELEASE(buffer);
    return hr;
}

// Shows the last picture that begins at `time` or before.
static HRESULT film_go(Film *f, int64_t time) {
    HRESULT hr = S_OK;
    int where = 0;
    IMFSample *last = NULL;
    while (f->next && (f->next_time <= time || (!f->shown && !last))) { // the first one also if it is late
        RELEASE(last);
        last = f->next;
        f->next = NULL;
        int64_t at = f->next_time;
        uint32_t width = f->width, height = f->height;
        TRY(film_read(f));
        if (f->width != width || f->height != height) RELEASE(last); // the next one has another size
        else f->time = at;
    }
    if (last) {
        TRY(film_take(f, last));
        f->shown = TRUE;
    }
    if (!f->shown) TRY(MF_E_INVALID_FILE_FORMAT);
done:
    (void)where;
    RELEASE(last);
    return hr;
}

// ---- Drawing ---------------------------------------------------------------------------------------------

typedef struct { // as in montage.hlsl
    float scale[2], offset[2], size[2], spacing[2], tries[2], nothing[2], to_light[4], to_u[4], to_v[4];
} Values;

typedef struct {
    uint32_t width, height;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    ID3D10Multithread *lock;
    ID3D11VertexShader *corner;
    ID3D11PixelShader *light, *color;
    ID3D11Buffer *values;
    ID3D11SamplerState *soft;
    ID3D11RasterizerState *all;
    IMFVideoSampleAllocatorEx *textures;
} Canvas;

static void canvas_close(Canvas *c) {
    if (c->textures) IMFVideoSampleAllocatorEx_UninitializeSampleAllocator(c->textures);
    RELEASE(c->textures);
    RELEASE(c->all);
    RELEASE(c->soft);
    RELEASE(c->values);
    RELEASE(c->color);
    RELEASE(c->light);
    RELEASE(c->corner);
    RELEASE(c->lock);
}

static HRESULT canvas_open(Canvas *c, IMFDXGIDeviceManager *manager, IMFMediaType *type) {
    HRESULT hr;
    int where = 0;
    IMFAttributes *wants = NULL;
    TRY(ID3D11Device_QueryInterface(c->device, &IID_ID3D10Multithread, (void **)&c->lock));
    TRY(ID3D11Device_CreateVertexShader(c->device, shader_corner, sizeof shader_corner, NULL, &c->corner));
    TRY(ID3D11Device_CreatePixelShader(c->device, shader_light, sizeof shader_light, NULL, &c->light));
    TRY(ID3D11Device_CreatePixelShader(c->device, shader_color, sizeof shader_color, NULL, &c->color));
    D3D11_BUFFER_DESC b = {.ByteWidth = sizeof(Values), .BindFlags = D3D11_BIND_CONSTANT_BUFFER};
    TRY(ID3D11Device_CreateBuffer(c->device, &b, NULL, &c->values));
    D3D11_SAMPLER_DESC s = {.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                            .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .ComparisonFunc = D3D11_COMPARISON_NEVER};
    TRY(ID3D11Device_CreateSamplerState(c->device, &s, &c->soft));
    D3D11_RASTERIZER_DESC r = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE};
    TRY(ID3D11Device_CreateRasterizerState(c->device, &r, &c->all));
    TRY(MFCreateVideoSampleAllocatorEx(&IID_IMFVideoSampleAllocatorEx, (void **)&c->textures));
    TRY(IMFVideoSampleAllocatorEx_SetDirectXManager(c->textures, (IUnknown *)manager));
    TRY(MFCreateAttributes(&wants, 1));
    IMFAttributes_SetUINT32(wants, &MF_SA_D3D11_BINDFLAGS, D3D11_BIND_RENDER_TARGET);
    TRY(IMFVideoSampleAllocatorEx_InitializeSampleAllocatorEx(c->textures, 4, 32, wants, type));
done:
    if (FAILED(hr)) logf_("Drawing on the GPU can't be prepared, line %d: 0x%08lx", where, hr);
    RELEASE(wants);
    return hr;
}

static void plan_values(Values *v, const Film *f, const BcPlace *p, uint32_t width, uint32_t height) {
    *v = (Values){.size = {(float)f->width, (float)f->height}, .tries = {1, 1}};
    if (p->to_w > 0 && p->to_h > 0) {
        float part[] = {p->w / p->to_w, p->h / p->to_h}, begin[] = {p->x - p->to_x * part[0], p->y - p->to_y * part[1]};
        float out[] = {(float)width, (float)height};
        for (int i = 0; i < 2; i++) {
            v->scale[i] = part[i] * v->size[i] / out[i];
            v->offset[i] = begin[i] * v->size[i];
            // Where the picture gets smaller, each new pixel has to see all of the old ones. This begins softly at 1.
            if (v->scale[i] > 1.001f) v->tries[i] = ceilf(min(v->scale[i], 16) - 0.001f);
            v->spacing[i] = v->tries[i] == 2 ? v->scale[i] - 1 : v->scale[i] / v->tries[i];
        }
    } else { // only black
        v->scale[0] = v->scale[1] = 1;
        v->offset[0] = v->offset[1] = -1e6f;
    }
    memcpy(v->to_light, f->to_light, sizeof v->to_light);
    memcpy(v->to_u, f->to_u, sizeof v->to_u);
    memcpy(v->to_v, f->to_v, sizeof v->to_v);
}

static HRESULT draw_gpu(Canvas *c, const Film *f, const Values *v, IMFSample **out) {
    HRESULT hr;
    int where = 0;
    IMFMediaBuffer *buffer = NULL;
    IMFDXGIBuffer *to = NULL;
    ID3D11Texture2D *texture = NULL;
    ID3D11RenderTargetView *light = NULL, *color = NULL;
    UINT slice = 0;
    DWORD size;
    // The encoder gives textures back when it is done with them.
    for (int i = 0; i < 2000; i++) {
        hr = IMFVideoSampleAllocatorEx_AllocateSample(c->textures, out);
        if (hr != MF_E_SAMPLEALLOCATOR_EMPTY || job_cancel) break;
        Sleep(2);
    }
    TRY(hr);
    TRY(IMFSample_GetBufferByIndex(*out, 0, &buffer));
    TRY(IMFMediaBuffer_QueryInterface(buffer, &IID_IMFDXGIBuffer, (void **)&to));
    TRY(IMFDXGIBuffer_GetResource(to, &IID_ID3D11Texture2D, (void **)&texture));
    TRY(IMFDXGIBuffer_GetSubresourceIndex(to, &slice));
    D3D11_RENDER_TARGET_VIEW_DESC d = {.Format = DXGI_FORMAT_R8_UNORM, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY,
                                       .Texture2DArray = {.FirstArraySlice = slice, .ArraySize = 1}};
    TRY(ID3D11Device_CreateRenderTargetView(c->device, (ID3D11Resource *)texture, &d, &light));
    d.Format = DXGI_FORMAT_R8G8_UNORM;
    TRY(ID3D11Device_CreateRenderTargetView(c->device, (ID3D11Resource *)texture, &d, &color));
    // The decoder and the encoder use the same device on threads of their own.
    ID3D10Multithread_Enter(c->lock);
    ID3D11DeviceContext *x = c->context;
    ID3D11ShaderResourceView *views[] = {f->light, f->color}, *none[] = {NULL, NULL};
    ID3D11DeviceContext_UpdateSubresource(x, (ID3D11Resource *)c->values, 0, NULL, v, 0, 0);
    ID3D11DeviceContext_IASetInputLayout(x, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(x, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_RSSetState(x, c->all);
    ID3D11DeviceContext_OMSetBlendState(x, NULL, NULL, 0xffffffff);
    ID3D11DeviceContext_OMSetDepthStencilState(x, NULL, 0);
    ID3D11DeviceContext_VSSetShader(x, c->corner, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(x, 0, 1, &c->values);
    ID3D11DeviceContext_PSSetSamplers(x, 0, 1, &c->soft);
    ID3D11DeviceContext_PSSetShaderResources(x, 0, 2, views);
    for (int i = 0; i < 2; i++) {
        D3D11_VIEWPORT whole = {0, 0, (float)(c->width >> i), (float)(c->height >> i), 0, 1};
        ID3D11DeviceContext_OMSetRenderTargets(x, 1, i ? &color : &light, NULL);
        ID3D11DeviceContext_RSSetViewports(x, 1, &whole);
        ID3D11DeviceContext_PSSetShader(x, i ? c->color : c->light, NULL, 0);
        ID3D11DeviceContext_Draw(x, 3, 0);
    }
    ID3D11DeviceContext_OMSetRenderTargets(x, 0, NULL, NULL);
    ID3D11DeviceContext_PSSetShaderResources(x, 0, 2, none);
    ID3D10Multithread_Leave(c->lock);
    if (SUCCEEDED(IMFMediaBuffer_GetMaxLength(buffer, &size))) IMFMediaBuffer_SetCurrentLength(buffer, size);
done:
    if (FAILED(hr) && !job_cancel) logf_("Drawing on the GPU failed at line %d: 0x%08lx", where, hr);
    RELEASE(color);
    RELEASE(light);
    RELEASE(texture);
    RELEASE(to);
    RELEASE(buffer);
    if (FAILED(hr)) RELEASE(*out);
    return hr;
}

// The same without the GPU, but mixed from only four pixels. One step of 65536 is a pixel.
typedef struct { int32_t a, b; int32_t mix; } Mix;

static Mix mix_at(float at, int32_t size) {
    at = min(max(at - 0.5f, 0), (float)(size - 1));
    int32_t a = (int32_t)at;
    return (Mix){a, min(a + 1, size - 1), (int32_t)((at - (float)a) * 256 + 0.5f)};
}

static float inside(float at, float size, float scale) { return min(max(min(at, size - at) / scale + 0.5f, 0), 1); }

typedef struct {
    const Film *f;
    const Values *v;
    uint8_t *out;
    uint32_t width, height;
    volatile LONG next, failed; // rows are taken in strips
} Drawing;
enum { STRIP = 32 }; // of brightness

// Some rows of one plane of the new picture. `parts` values lie next to each other, `first` is the row of to_light, to_u and to_v for them.
// `at` tells where the color is for brightness, which needs it if the clip has other colors.
static BOOL draw_rows(const Film *f, const Values *v, uint8_t *out, uint32_t width, uint32_t from, uint32_t until, BOOL color) {
    int parts = color ? 2 : 1, n_x = (int)v->tries[0], n_y = (int)v->tries[1];
    const float *rows[] = {color ? v->to_u : v->to_light, v->to_v};
    BOOL mixed = !color && (fabsf(rows[0][1]) > 0.001f || fabsf(rows[0][2]) > 0.001f);
    const uint8_t *plane = f->pixels + (color ? (size_t)f->width * f->height : 0), *colors = f->pixels + (size_t)f->width * f->height;
    int32_t w = (int32_t)f->width >> color, h = (int32_t)f->height >> color;
    uint32_t out_w = width >> color;
    Mix *across = malloc((size_t)out_w * (n_x + 1) * sizeof *across);
    float *cover = malloc(out_w * sizeof *cover);
    int32_t *line = malloc((size_t)w * parts * sizeof *line);
    BOOL good = across && cover && line;
    for (uint32_t x = 0; good && x < out_w; x++) {
        float at = (color ? (float)x * 2 + 0.5f : (float)x + 0.5f) * v->scale[0] + v->offset[0];
        cover[x] = inside(at, v->size[0], v->scale[0]);
        for (int i = 0; i < n_x; i++) {
            float more = ((float)i - (float)(n_x - 1) / 2) * v->spacing[0];
            across[x * (n_x + 1) + i] = mix_at(color ? at / 2 + 0.25f + more : at + more, w);
        }
        across[x * (n_x + 1) + n_x] = mix_at(at / 2 + 0.25f, (int32_t)f->width / 2);
    }
    for (uint32_t y = from >> color; good && y < until >> color; y++) {
        float at = (color ? (float)y * 2 + 1 : (float)y + 0.5f) * v->scale[1] + v->offset[1];
        float covered = inside(at, v->size[1], v->scale[1]);
        uint8_t *to = out + (size_t)y * width;
        memset(line, 0, (size_t)w * parts * sizeof *line);
        for (int j = 0; j < n_y; j++) {
            float more = ((float)j - (float)(n_y - 1) / 2) * v->spacing[1];
            Mix m = mix_at(color ? at / 2 + more : at + more, h);
            const uint8_t *a = plane + (size_t)m.a * f->width, *b = plane + (size_t)m.b * f->width;
            for (int32_t i = 0; i < w * parts; i++) line[i] += a[i] * (256 - m.mix) + b[i] * m.mix;
        }
        Mix m = mix_at(at / 2, (int32_t)f->height / 2);
        const uint8_t *c0 = colors + (size_t)m.a * f->width, *c1 = colors + (size_t)m.b * f->width;
        for (uint32_t x = 0; x < out_w; x++) {
            const Mix *a = &across[x * (n_x + 1)];
            float got[3] = {0, 0, 0}, in = cover[x] * covered;
            for (int p = 0; p < parts; p++) {
                int64_t sum = 0;
                for (int i = 0; i < n_x; i++) sum += (int64_t)line[a[i].a * parts + p] * (256 - a[i].mix) + (int64_t)line[a[i].b * parts + p] * a[i].mix;
                got[color + p] = (float)sum / (65536.0f * 255 * (float)(n_x * n_y));
            }
            if (mixed) for (int p = 0; p < 2; p++) {
                const Mix *k = &a[n_x];
                int32_t top = c0[k->a * 2 + p] * (256 - k->mix) + c0[k->b * 2 + p] * k->mix;
                int32_t low = c1[k->a * 2 + p] * (256 - k->mix) + c1[k->b * 2 + p] * k->mix;
                got[1 + p] = (float)(top * (256 - m.mix) + low * m.mix) / (65536.0f * 255);
            }
            for (int p = 0; p < parts; p++) {
                const float *r = rows[p];
                float value = got[0] * r[0] + got[1] * r[1] + got[2] * r[2] + r[3], black = color ? 128.0f / 255 : 16.0f / 255;
                value = (black + (value - black) * in) * 255 + 0.5f;
                *to++ = (uint8_t)min(max(value, 0), 255);
            }
        }
    }
    free(across);
    free(cover);
    free(line);
    return good;
}

static void CALLBACK draw_strips(PTP_CALLBACK_INSTANCE i, void *data, PTP_WORK w) {
    (void)i, (void)w;
    Drawing *d = data;
    for (;;) {
        uint32_t from = (uint32_t)InterlockedAdd(&d->next, STRIP) - STRIP, to = min(from + STRIP, d->height);
        if (from >= d->height) return;
        if (!draw_rows(d->f, d->v, d->out, d->width, from, to, FALSE) ||
            !draw_rows(d->f, d->v, d->out + (size_t)d->width * d->height, d->width, from, to, TRUE)) d->failed = 1;
    }
}

static HRESULT draw_cpu(const Canvas *c, const Film *f, const Values *v, IMFSample **out) {
    IMFMediaBuffer *buffer = NULL;
    DWORD size = c->width * c->height * 3 / 2;
    BYTE *data;
    HRESULT hr = MFCreateMemoryBuffer(size, &buffer);
    if (SUCCEEDED(hr)) hr = IMFMediaBuffer_Lock(buffer, &data, NULL, NULL);
    if (SUCCEEDED(hr)) {
        Drawing d = {f, v, data, c->width, c->height, 0, 0};
        PTP_WORK work = CreateThreadpoolWork(draw_strips, &d, NULL);
        for (int i = 0; work && i < 3; i++) SubmitThreadpoolWork(work);
        draw_strips(NULL, &d, NULL);
        if (work) {
            WaitForThreadpoolWorkCallbacks(work, FALSE);
            CloseThreadpoolWork(work);
        }
        if (d.failed) hr = E_OUTOFMEMORY;
        IMFMediaBuffer_Unlock(buffer);
        IMFMediaBuffer_SetCurrentLength(buffer, size);
    }
    if (SUCCEEDED(hr)) hr = MFCreateSample(out);
    if (SUCCEEDED(hr)) hr = IMFSample_AddBuffer(*out, buffer);
    RELEASE(buffer);
    if (FAILED(hr)) RELEASE(*out);
    return hr;
}

// ---- Sound -----------------------------------------------------------------------------------------------

enum { STEPS = 256, HALF = 16 }; // of the filter: places between two frames, and frames to each side

typedef struct {
    IMFSourceReader *reader;
    DWORD stream;
    const wchar_t *path;
    int64_t start;                // what to add to a time of the clip for the reader
    uint32_t rate, channels, bits;
    BOOL floats, over, music;
    float *frames;                // stereo, from the frame number `first` on
    int64_t first, count, room;
    float *next;                  // what was read last and does not belong to them yet
    int64_t next_at, next_count, next_room;
    float *filter;                // STEPS + 1 rows
    int half;
} Tone;

static void tone_close(Tone *t) {
    RELEASE(t->reader);
    free(t->frames);
    free(t->next);
    free(t->filter);
    *t = (Tone){0};
}

// A sinc, made soft at its ends. Frequencies that the new rate can't have are left out.
static BOOL tone_filter(Tone *t) {
    double keep = min(1.0, (double)RATE / t->rate);
    t->half = (int)ceil(HALF / keep);
    int wide = t->half * 2;
    free(t->filter);
    t->filter = malloc((size_t)(STEPS + 1) * wide * sizeof(float));
    if (!t->filter) return FALSE;
    for (int s = 0; s <= STEPS; s++) {
        float *row = t->filter + (size_t)s * wide;
        double sum = 0;
        for (int i = 0; i < wide; i++) {
            double x = i - (t->half - 1) - (double)s / STEPS, a = 3.14159265358979 * x * keep * 0.96, b = 3.14159265358979 * x / t->half;
            double window = fabs(x) >= t->half ? 0 : 0.42 + 0.5 * cos(b) + 0.08 * cos(2 * b);
            double value = (fabs(a) < 1e-9 ? 1 : sin(a) / a) * window;
            row[i] = (float)value;
            sum += value;
        }
        for (int i = 0; i < wide; i++) row[i] = (float)(row[i] / sum);
    }
    return TRUE;
}

static HRESULT tone_format(Tone *t) {
    IMFMediaType *type = NULL;
    UINT32 rate = 0, channels = 0, bits = 0;
    GUID kind = {0};
    HRESULT hr = IMFSourceReader_GetCurrentMediaType(t->reader, t->stream, &type);
    if (FAILED(hr)) return hr;
    IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
    IMFMediaType_GetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
    IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &kind);
    RELEASE(type);
    t->floats = IsEqualGUID(&kind, &MFAudioFormat_Float);
    if (rate < 4000 || rate > 768000 || !channels || channels > 16 || (t->floats ? bits != 32 : bits != 8 && bits != 16 && bits != 24 && bits != 32)) return MF_E_INVALIDMEDIATYPE;
    t->channels = channels;
    t->bits = bits;
    if (rate != t->rate) { // some decoders only know it after the first piece
        t->rate = rate;
        t->count = t->next_count = 0;
        if (!tone_filter(t)) return E_OUTOFMEMORY;
    }
    return S_OK;
}

static float one_value(const Tone *t, const uint8_t *p) {
    if (t->floats) return *(const float *)p;
    if (t->bits == 16) return *(const int16_t *)p / 32768.0f;
    if (t->bits == 24) return (float)((int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.0);
    if (t->bits == 32) return (float)(*(const int32_t *)p / 2147483648.0);
    return ((float)*p - 128) / 128;
}

// Reads the next piece of sound into `next`.
static HRESULT tone_read(Tone *t) {
    HRESULT hr = S_OK;
    int where = 0;
    IMFSample *sample = NULL;
    IMFMediaBuffer *buffer = NULL;
    BYTE *data = NULL;
    t->next_count = 0;
    while (!t->next_count && !t->over) {
        DWORD flags = 0, size = 0;
        LONGLONG time = 0;
        if (job_cancel) TRY(E_ABORT);
        TRY(IMFSourceReader_ReadSample(t->reader, t->stream, 0, NULL, &flags, &time, &sample));
        if (flags & MF_SOURCE_READERF_ERROR) TRY(E_FAIL);
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) TRY(tone_format(t));
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) t->over = TRUE;
        if (!sample) continue;
        TRY(IMFSample_ConvertToContiguousBuffer(sample, &buffer));
        TRY(IMFMediaBuffer_Lock(buffer, &data, NULL, &size));
        uint32_t value = t->bits / 8, each = value * t->channels;
        int64_t n = size / each;
        if (n > t->next_room) {
            float *bigger = realloc(t->next, (size_t)n * 2 * sizeof(float));
            if (!bigger) TRY(E_OUTOFMEMORY);
            t->next = bigger;
            t->next_room = n;
        }
        for (int64_t i = 0; i < n; i++) {
            const uint8_t *p = data + i * each;
            float l = one_value(t, p), r = t->channels > 1 ? one_value(t, p + value) : l;
            if (t->channels >= 3 && t->channels != 4) { // 5.1: the middle, and the back a little quieter
                float middle = 0.7f * one_value(t, p + 2 * value);
                l += middle;
                r += middle;
                if (t->channels >= 6) l += 0.5f * one_value(t, p + 4 * value), r += 0.5f * one_value(t, p + 5 * value);
            }
            t->next[i * 2] = l;
            t->next[i * 2 + 1] = r;
        }
        t->next_count = n;
        t->next_at = (int64_t)floor((double)(time - t->start) * t->rate / SECOND + 0.5);
        IMFMediaBuffer_Unlock(buffer);
        data = NULL;
        RELEASE(buffer);
        RELEASE(sample);
    }
done:
    if (FAILED(hr) && !job_cancel) logf_("Reading sound failed at line %d: 0x%08lx", where, hr);
    if (data) IMFMediaBuffer_Unlock(buffer);
    RELEASE(buffer);
    RELEASE(sample);
    return hr;
}

// From the time `from` on. Goes on with the same reader if it can. `length` gets how long the file is.
static HRESULT tone_open(Tone *t, const wchar_t *path, int64_t start, int64_t from, int64_t *length) {
    HRESULT hr = S_OK;
    int where = 0;
    IMFMediaType *type = NULL;
    BOOL same = t->reader && !lstrcmpiW(t->path, path);
    int64_t at = same ? from * t->rate / SECOND - t->half : 0;
    if (same && at >= t->first && at - t->first - t->count < t->rate / 2) return S_OK;
    if (!same) {
        tone_close(t);
        t->path = path;
        t->start = start;
        t->music = length != NULL;
        TRY(open_reader(path, NULL, &t->reader));
        TRY(IMFSourceReader_SetStreamSelection(t->reader, MF_SOURCE_READER_ALL_STREAMS, FALSE));
        t->stream = bc_sound_stream(t->reader, -1);
        TRY(IMFSourceReader_SetStreamSelection(t->reader, t->stream, TRUE));
        TRY(MFCreateMediaType(&type));
        IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
        IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFAudioFormat_Float);
        hr = IMFSourceReader_SetCurrentMediaType(t->reader, t->stream, NULL, type);
        if (FAILED(hr)) {
            IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
            TRY(IMFSourceReader_SetCurrentMediaType(t->reader, t->stream, NULL, type));
        }
        TRY(tone_format(t));
        TRY(tone_read(t)); // for the real format
        if (length) {
            PROPVARIANT all = {0};
            TRY(IMFSourceReader_GetPresentationAttribute(t->reader, MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &all));
            *length = (int64_t)all.uhVal.QuadPart;
        }
    }
    // A little earlier, because the decoder needs something before it gets right.
    PROPVARIANT place = {.vt = VT_I8};
    place.hVal.QuadPart = from + start - SECOND / 10;
    if (same || place.hVal.QuadPart > 0) {
        place.hVal.QuadPart = max(place.hVal.QuadPart, 0);
        TRY(IMFSourceReader_SetCurrentPosition(t->reader, &GUID_NULL, &place));
        t->over = FALSE;
        t->next_count = 0;
    }
    t->count = 0;
    t->first = from * t->rate / SECOND - t->half;
done:
    if (FAILED(hr) && !job_cancel) logf_("Opening sound failed at line %d: 0x%08lx", where, hr);
    RELEASE(type);
    return hr;
}

// Makes sure that the frames from `from` to `to` are there. Silence where the file has none.
static HRESULT tone_need(Tone *t, int64_t from, int64_t to) {
    HRESULT hr = S_OK;
    int where = 0;
    if (from > t->first) {
        int64_t drop = min(from - t->first, t->count);
        memmove(t->frames, t->frames + drop * 2, (size_t)(t->count - drop) * 2 * sizeof(float));
        t->count -= drop;
        t->first = from;
    }
    int64_t most = to - t->first;
    while (t->first + t->count < to) {
        if (!t->next_count && !t->over) TRY(tone_read(t));
        int64_t end = t->first + t->count, n = t->next_count, skip = 0;
        // Not every file is exact about its times. The decoder for MP3 even leaves out 12 ms and then counts them.
        if (n && t->count && llabs(t->next_at - end) < t->rate / (t->music ? 20 : 200)) t->next_at = end;
        if (!n || t->next_at >= to) n = 0; // nothing here
        else if (t->next_at + n <= end) { // over already
            t->next_count = 0;
            continue;
        } else skip = max(end - t->next_at, 0);
        int64_t gap = n ? max(t->next_at - end, 0) : to - end, add = n ? gap + n - skip : gap;
        if (t->count + add > t->room) {
            int64_t room = max(t->count + add, most) + t->rate;
            float *bigger = realloc(t->frames, (size_t)room * 2 * sizeof(float));
            if (!bigger) TRY(E_OUTOFMEMORY);
            t->frames = bigger;
            t->room = room;
        }
        memset(t->frames + t->count * 2, 0, (size_t)gap * 2 * sizeof(float));
        memcpy(t->frames + (t->count + gap) * 2, t->next + skip * 2, (size_t)(add - gap) * 2 * sizeof(float));
        t->count += add;
        if (n) t->next_count = 0;
    }
done:
    (void)where;
    return hr;
}

// Adds `count` frames to `out`. The first is at the place `at` of the file, in its frames, the others `step` apart.
static HRESULT tone_add(Tone *t, double at, double step, float *out, const float *gains, int count) {
    int wide = t->half * 2;
    HRESULT hr = tone_need(t, (int64_t)floor(at) - t->half, (int64_t)floor(at + step * count) + t->half + 2);
    if (FAILED(hr)) return hr;
    for (int i = 0; i < count; i++) {
        double place = at + step * i, whole = floor(place + 1e-6), rest = max(place - whole, 0);
        const float *in = t->frames + ((int64_t)whole - (t->half - 1) - t->first) * 2;
        float l = 0, r = 0;
        if (rest < 1e-5 && t->rate == RATE) { // exactly on a frame
            l = in[(t->half - 1) * 2];
            r = in[(t->half - 1) * 2 + 1];
        } else {
            int row = (int)(rest * STEPS);
            float mix = (float)(rest * STEPS - row);
            const float *a = t->filter + (size_t)min(row, STEPS - 1) * wide, *b = a + wide;
            for (int k = 0; k < wide; k++) {
                float w = a[k] + (b[k] - a[k]) * mix;
                l += in[k * 2] * w;
                r += in[k * 2 + 1] * w;
            }
        }
        out[i * 2] += l * gains[i];
        out[i * 2 + 1] += r * gains[i];
    }
    return S_OK;
}

// Where it gets too loud, all of it gets quieter for a moment: shortly before already, and then slowly loud again. That is not
// heard, unlike cutting the tops off.
enum { AHEAD = 240, BLOCK = 2400 };
typedef struct {
    float waiting[AHEAD * 2], gains[AHEAD];
    float gain;
    double sum;
    int at;
} Limiter;

static void limit(Limiter *s, const float *in, int16_t *out, int count) {
    const float most = 0.94f; // AAC comes out a little louder
    for (int i = 0; i < count; i++) {
        float peak = max(fabsf(in[i * 2]), fabsf(in[i * 2 + 1]));
        s->gain += (1 - s->gain) / 4800;
        if (peak * s->gain > most) s->gain = most / peak;
        s->sum += s->gain - s->gains[s->at];
        s->gains[s->at] = s->gain;
        float all = (float)(s->sum / AHEAD), *w = &s->waiting[s->at * 2];
        for (int k = 0; k < 2; k++) {
            out[i * 2 + k] = (int16_t)lrintf(min(max(w[k] * all, -1), 32767.0f / 32768) * 32767);
            w[k] = in[i * 2 + k];
        }
        s->at = (s->at + 1) % AHEAD;
    }
}

typedef struct {
    const Montage *m;
    Tone clip, music;
    BOOL with_music;
    int64_t music_end;  // 100 ns
    int64_t at;         // the next frame that is mixed
    uint32_t stretch, opened;
    Limiter limiter;
    float mix[BLOCK * 2], gains[BLOCK];
} Mixer;

static int64_t frame_of(int64_t time) { return (time * RATE + SECOND - 1) / SECOND; } // the first at or after it

static HRESULT mixer_open(Mixer *x, const Montage *m) {
    HRESULT hr = S_OK;
    x->m = m;
    x->opened = UINT32_MAX;
    x->limiter.gain = 1;
    x->limiter.sum = AHEAD;
    for (int i = 0; i < AHEAD; i++) x->limiter.gains[i] = 1;
    x->with_music = m->p.music[0] && m->p.music_volume;
    if (x->with_music) {
        hr = tone_open(&x->music, m->p.music, 0, 0, &x->music_end);
        x->music_end = min(x->music_end, m->length);
    }
    return hr;
}

// The next BLOCK frames of the new video.
static HRESULT mixer_next(Mixer *x, int16_t *out) {
    HRESULT hr = S_OK;
    int where = 0;
    const Montage *m = x->m;
    const int soft = RATE * 3 / 1000; // at a join, so that it does not click
    memset(x->mix, 0, sizeof x->mix);
    for (int done = 0; done < BLOCK && x->stretch < m->count;) {
        const Stretch *s = &m->stretches[x->stretch];
        int64_t at = x->at + done, end = frame_of(s->to);
        int n = (int)min(end - at, BLOCK - done);
        if (n <= 0) {
            x->stretch++;
            continue;
        }
        const BcPiece *piece = &m->p.pieces[s->piece];
        const ClipInfo *info = &m->clips[s->piece];
        float volume = (float)piece->volume * (float)m->p.clip_volume / 10000;
        if (info->sound && volume > 0) {
            if (x->opened != s->piece) TRY(tone_open(&x->clip, piece->path, info->sound_start, s->source, NULL));
            x->opened = s->piece;
            // The borders of the piece
            uint32_t a = x->stretch, b = x->stretch;
            while (a && m->stretches[a - 1].piece == s->piece) a--;
            while (b + 1 < m->count && m->stretches[b + 1].piece == s->piece) b++;
            int64_t begin = goes_on(&m->p, s->piece) ? INT64_MIN / 2 : frame_of(m->stretches[a].from);
            int64_t stop = goes_on(&m->p, s->piece + 1) ? INT64_MAX / 2 : frame_of(m->stretches[b].to);
            for (int i = 0; i < n; i++) {
                int64_t near_end = min(at + i - begin, stop - 1 - at - i);
                x->gains[i] = near_end < soft ? volume * (float)near_end / (float)soft : volume;
            }
            double rate = x->clip.rate, slow = s->speed / 100.0;
            double place = ((double)s->source + ((double)at * SECOND / RATE - (double)s->from) * slow) * rate / SECOND;
            TRY(tone_add(&x->clip, place, rate * slow / RATE, x->mix + done * 2, x->gains, n));
        }
        done += n;
    }
    if (x->with_music && x->at * SECOND / RATE < x->music_end) {
        for (int i = 0; i < BLOCK; i++) x->gains[i] = project_music(&m->p, (x->at + i) * SECOND / RATE, x->music_end) * (float)m->p.music_volume / 100;
        double rate = x->music.rate;
        TRY(tone_add(&x->music, (double)x->at * rate / RATE, rate / RATE, x->mix, x->gains, BLOCK));
    }
    x->at += BLOCK;
    limit(&x->limiter, x->mix, out, BLOCK);
done:
    if (FAILED(hr) && !job_cancel) logf_("Mixing the sound failed at line %d: 0x%08lx", where, hr);
    return hr;
}

static void mixer_close(Mixer *x) {
    if (!x) return;
    tone_close(&x->clip);
    tone_close(&x->music);
    free(x);
}

// ---- Encoding --------------------------------------------------------------------------------------------

static float shown_ratio(const BcClip *c) { return (float)c->width * (float)c->shape_wide / ((float)c->height * (float)c->shape_high); }

static HRESULT write_sound(IMFSinkWriter *writer, DWORD stream, const int16_t *data, int64_t at, int count) {
    IMFMediaBuffer *buffer = NULL;
    IMFSample *sample = NULL;
    BYTE *into;
    HRESULT hr = MFCreateMemoryBuffer((DWORD)count * 4, &buffer);
    if (SUCCEEDED(hr)) hr = IMFMediaBuffer_Lock(buffer, &into, NULL, NULL);
    if (SUCCEEDED(hr)) {
        memcpy(into, data, (size_t)count * 4);
        IMFMediaBuffer_Unlock(buffer);
        IMFMediaBuffer_SetCurrentLength(buffer, (DWORD)count * 4);
        hr = MFCreateSample(&sample);
    }
    if (SUCCEEDED(hr)) hr = IMFSample_AddBuffer(sample, buffer);
    if (SUCCEEDED(hr)) {
        IMFSample_SetSampleTime(sample, at * SECOND / RATE);
        IMFSample_SetSampleDuration(sample, (at + count) * SECOND / RATE - at * SECOND / RATE);
        hr = IMFSinkWriter_WriteSample(writer, stream, sample);
    }
    RELEASE(sample);
    RELEASE(buffer);
    return hr;
}

static HRESULT encode_all(const Montage *m, const wchar_t *to, const Look *look, BOOL gpu, int percent_from, int percent_to) {
    HRESULT hr;
    int where = 0;
    IMFDXGIDeviceManager *manager = NULL;
    IMFAttributes *options = NULL;
    IMFSinkWriter *writer = NULL;
    IMFMediaType *type = NULL, *input = NULL;
    IMFSample *sample = NULL;
    DWORD sound = 0;
    Coder coder = {0};
    Canvas canvas = {.width = look->width, .height = look->height};
    Film film = {0};
    Mixer *mixer = NULL;
    int16_t block[BLOCK * 2];
    if (gpu) {
        TRY(open_gpu(&canvas.device, &manager));
        ID3D11Device_GetImmediateContext(canvas.device, &canvas.context);
    }
    TRY(MFCreateAttributes(&options, 2));
    IMFAttributes_SetUINT32(options, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, gpu);
    if (gpu) IMFAttributes_SetUINT32(options, &MF_SINK_WRITER_DISABLE_THROTTLING, TRUE); // see coder_open
    TRY(MFCreateSinkWriterFromURL(to, NULL, options, &writer));
    RELEASE(options);
    TRY(MFCreateMediaType(&input));
    set_look(input, look, &MFVideoFormat_NV12);
    if (gpu) TRY(canvas_open(&canvas, manager, input));
    TRY(coder_open(&coder, writer, canvas.device, manager, look, input));
    if (m->sound) {
        RELEASE(input);
        TRY(sound_type(&MFAudioFormat_PCM, RATE, RATE * 4, &input));
        TRY(sound_type(&MFAudioFormat_AAC, RATE, look->sound_bits / 8, &type));
        TRY(IMFSinkWriter_AddStream(writer, type, &sound));
        TRY(IMFSinkWriter_SetInputMediaType(writer, sound, input, NULL));
        mixer = calloc(1, sizeof *mixer);
        if (!mixer) TRY(E_OUTOFMEMORY);
        TRY(mixer_open(mixer, m));
        TRY(mixer_next(mixer, block)); // comes out of the limiter AHEAD frames late
    }
    TRY(IMFSinkWriter_BeginWriting(writer));

    int64_t heard = 0, sound_frames = m->sound ? m->length * RATE / SECOND : 0;
    int begin = AHEAD;
    int64_t frames = max((m->length * look->fps + SECOND / 2) / SECOND, 1), shift = 0;
    uint32_t stretch = UINT32_MAX, piece = UINT32_MAX;
    for (int64_t n = 0; n < frames || heard < sound_frames;) {
        if (job_cancel) TRY(E_ABORT);
        if (heard < sound_frames && (n >= frames || heard * look->fps <= n * RATE)) {
            int count = (int)min(BLOCK - begin, sound_frames - heard);
            TRY(write_sound(writer, sound, block + begin * 2, heard, count));
            heard += count;
            begin = 0;
            if (heard < sound_frames) TRY(mixer_next(mixer, block));
            continue;
        }
        int64_t time = min(n * SECOND / look->fps, m->length - 1);
        uint32_t i = stretch == UINT32_MAX ? 0 : stretch;
        while (i + 1 < m->count && time >= m->stretches[i].to) i++;
        const Stretch *s = &m->stretches[i];
        const BcPiece *c = &m->p.pieces[s->piece];
        const ClipInfo *info = &m->clips[s->piece];
        int64_t place = s->source + (time - s->from) * s->speed / 100;
        if (i != stretch) {
            // It starts with the picture that is seen at this time. From then on the grid of the new video is laid so that
            // its times are in the middle between two pictures of the clip. Otherwise small faults in the times of these
            // would show some of them twice and others never.
            int64_t start = c->from_ms * PROJECT_MS, from = place + PROJECT_MS / 10;
            if (s->piece != piece) {
                from = max(from, start + PROJECT_MS); // the app counts in whole ms, so a frame may begin a little later
                TRY(film_open(&film, c->path, info, from, canvas.device, canvas.context, manager));
            }
            TRY(film_go(&film, from));
            int64_t one = SECOND / min(max(info->facts.fps, 1), 1000), late = place - film.time;
            int64_t half = min(one, SECOND * s->speed / 100 / look->fps) / 2;
            shift = half - (llabs(late) < one * 3 / 2 ? late : 0); // or it stands still
            stretch = i;
            piece = s->piece;
        } else TRY(film_go(&film, min(place + shift, c->to_ms * PROJECT_MS - PROJECT_MS)));

        BcSpot spot;
        if (!project_spot(&m->p, time, &spot)) spot = (BcSpot){.zoom = 1, .x = 0.5f, .y = 0.5f};
        BcPlace put = project_place(shown_ratio(&info->facts), (float)m->width / (float)m->height, spot.zoom, spot.x, spot.y);
        Values values;
        plan_values(&values, &film, &put, look->width, look->height);
        TRY(gpu ? draw_gpu(&canvas, &film, &values, &sample) : draw_cpu(&canvas, &film, &values, &sample));
        int64_t at = n * SECOND / look->fps;
        IMFSample_SetSampleTime(sample, at);
        IMFSample_SetSampleDuration(sample, (n + 1) * SECOND / look->fps - at);
        TRY(coder_give(&coder, sample));
        RELEASE(sample);
        n++;
        int percent = percent_from + (int)((percent_to - percent_from) * n / frames);
        if (percent > job_percent) job_percent = percent;
    }
    film_close(&film);
    TRY(coder_end(&coder));
    TRY(IMFSinkWriter_Finalize(writer));
done:
    if (FAILED(hr) && !job_cancel) logf_("Encoding the video failed at line %d: 0x%08lx", where, hr);
    RELEASE(sample);
    film_close(&film);
    mixer_close(mixer);
    RELEASE(input);
    RELEASE(type);
    RELEASE(options);
    coder_close(&coder);
    RELEASE(writer);
    canvas_close(&canvas);
    RELEASE(canvas.context);
    RELEASE(manager);
    RELEASE(canvas.device);
    return hr;
}

// The shape of the first clip, as large as the largest one is.
static void find_size(Montage *m) {
    double wide = 0, high = 0, most = 0, longest;
    for (uint32_t i = 0; i < m->p.count; i++) {
        const BcClip *c = &m->clips[i].facts;
        double w = c->width, h = c->height, shape = (double)c->shape_wide / c->shape_high;
        if (shape > 1) w *= shape; else h /= shape; // never fewer pixels than it has
        if (!i) wide = w, high = h;
        most = max(most, max(w, h));
    }
    longest = max(wide, high);
    most = min(min(most, 3840), 3840 * 2160 / min(wide, high) * longest / most);
    wide *= most / longest;
    high *= most / longest;
    m->width = min(max((uint32_t)(wide / 2 + 0.5) * 2, 64), 3840);
    m->height = min(max((uint32_t)(high / 2 + 0.5) * 2, 64), 3840);
}

static Look montage_look(const Montage *m, uint32_t fps, double bits) {
    Look l = {m->width, m->height, fps, 0, 192000};
    if (!m->max_bytes) { // every site encodes once more, so it gets a good one
        l.video_bits = (uint32_t)min(max(0.13 * l.width * l.height * l.fps, 4e6), 60e6);
        return l;
    }
    BOOL tall = m->height > m->width; // 720p is the short side
    BcClip c = {.width = tall ? m->height : m->width, .height = tall ? m->width : m->height, .fps = fps, .shape_wide = 1, .shape_high = 1};
    l = choose_look(&c, bits);
    if (tall) {
        uint32_t w = l.width;
        l.width = l.height;
        l.height = w;
    }
    return l;
}

static BOOL encode_montage(Montage *m) {
    uint32_t fps = 1;
    for (uint32_t i = 0; i < m->p.count; i++) {
        const BcPiece *c = &m->p.pieces[i];
        uint32_t k = 0;
        while (k < i && lstrcmpiW(m->p.pieces[k].path, c->path)) k++;
        if (k < i) m->clips[i] = m->clips[k];
        else if (!clip_info(c->path, &m->clips[i]) || !m->clips[i].whole) return logf_("A clip can't be understood."), FALSE;
        if (c->from_ms * PROJECT_MS >= m->clips[i].length) return logf_("A piece begins after the end of its clip."), FALSE;
        fps = max(fps, min(m->clips[i].facts.fps, 60));
        m->sound |= m->clips[i].sound && c->volume && m->p.clip_volume;
    }
    if (m->p.music[0] && m->p.music_volume) {
        char music[PROJECT_PATH * 3];
        if (!WideCharToMultiByte(CP_UTF8, 0, m->p.music, -1, music, sizeof music, NULL, NULL) || !bc_sound_good(music)) return logf_("The music can't be understood."), FALSE;
        m->sound = TRUE;
    }
    if (!m->width) find_size(m);

    wchar_t encoded[PROJECT_PATH + 32];
    _snwprintf_s(encoded, PROJECT_PATH + 32, _TRUNCATE, L"%s.encoding.unfinished.mp4", m->to);
    BOOL good = FALSE, gpu = MONTAGE_GPU;
    double seconds = (double)m->length / SECOND, bits = 0.91 * (double)m->max_bytes * 8 / seconds; // as in make_copy
    for (int tries = 0; tries < 3 && !job_cancel; tries++) {
        Look look = montage_look(m, fps, bits - 5 * 47 * 8 - 14 * 8 * 60 - 40000 / seconds);
        int percent = tries ? 90 + tries * 3 : 0;
        HRESULT hr = encode_all(m, encoded, &look, gpu, percent, tries ? percent + 3 : 90);
        if (FAILED(hr) && gpu && !job_cancel) {
            logf_("Trying without the GPU.");
            gpu = FALSE;
            hr = encode_all(m, encoded, &look, gpu, percent, tries ? percent + 3 : 90);
        }
        if (FAILED(hr)) break;
        Cut last = {.most = m->max_bytes, .from_percent = job_percent, .to_percent = 100}; // moves the movie box to the front
        uint64_t bytes = cut_clip(encoded, m->to, &last);
        if (!bytes) break;
        good = !m->max_bytes || bytes <= m->max_bytes;
        logf_("Video: %ux%u at %u FPS, %.2f Mbps, %.2f MB%s", look.width, look.height, look.fps, look.video_bits / 1e6, bytes / 1e6,
              good ? "" : " is too large");
        if (good) break;
        bits *= 0.97 * (double)m->max_bytes / (double)bytes;
    }
    DeleteFileW(encoded);
    return good;
}

static BOOL make_montage(void *data) {
    Montage *m = data;
    if (GetFileAttributesW(m->to) != INVALID_FILE_ATTRIBUTES) return logf_("There is already a file with the name of the new video."), FALSE;
    wchar_t folder[PROJECT_PATH];
    wchar_t *name = NULL;
    DWORD length = GetFullPathNameW(m->to, PROJECT_PATH, folder, &name);
    if (length && length < PROJECT_PATH && name) {
        name[-1] = 0;
        SHCreateDirectoryExW(NULL, folder, NULL); // if that fails, so does writing the file
    }
    if (!m->width && !m->max_bytes && join_clips(&m->p, m->to)) return TRUE;
    BOOL good = FALSE;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (!job_cancel && SUCCEEDED(media_on())) {
        find_stretches(m);
        good = encode_montage(m);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return good;
}

int32_t bc_project_save(uint32_t width, uint32_t height, uint64_t max_bytes, const char *to) {
    if (!project.count || !width != !height || (width | height) & 1) return 0;
    if (width && (width < 64 || height < 64 || width > 4096 || height > 4096 || width * height > 4096 * 2304)) return 0;
    Montage *m = calloc(1, sizeof *m);
    if (!m) return 0;
    m->p = project;
    m->width = width;
    m->height = height;
    m->max_bytes = max_bytes;
    BOOL good = widen(to, m->to) && m->to[0];
    for (uint32_t i = 0; good && i < project.count; i++) good = lstrcmpiW(m->to, project.pieces[i].path) != 0;
    if (!good) return free(m), 0;
    return run_job(make_montage, m);
}
