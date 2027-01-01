// What montage.c shares with clips.c.
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include "clips.h"
#include "project.h"

extern volatile LONG job_percent, job_cancel;
BOOL run_job(BOOL (*run)(void *data), void *data); // on a thread of its own, as the one job; frees the data. FALSE if one runs.
BOOL widen(const char *text, wchar_t *out);        // a path, into PROJECT_PATH characters

// What the source reader gives is on the time line of the samples; the edit list has to be added.
typedef struct ClipInfo {
    BcClip facts;
    int64_t length, video_start, sound_start; // 100 ns; the starts are what to add to a time of the clip for the reader
    BOOL sound, whole; // or a part of the file is missing
} ClipInfo;
BOOL clip_info(const wchar_t *path, ClipInfo *out);
HRESULT open_reader(const wchar_t *path, IMFAttributes *options, IMFSourceReader **reader);

typedef struct {
    int64_t from, to; // nanoseconds, to 0 is the end
    uint64_t most;    // bytes, or 0
    int from_percent, to_percent;
} Cut;
uint64_t cut_clip(const wchar_t *path, const wchar_t *to, const Cut *c);

// Puts the pieces of a project into one file without encoding. Without `to` it only looks if that is possible.
BOOL join_clips(const BcProject *p, const wchar_t *to);

typedef struct { uint32_t width, height, fps, video_bits, sound_bits; } Look;
Look choose_look(const BcClip *c, double bits);
void set_look(IMFMediaType *type, const Look *l, const GUID *subtype);

// Encodes the pictures of one look to H.264 and puts them into a sink writer, as its next stream. On the GPU if there is a
// device; the writer must have no throttling then, because both streams are written from one thread.
struct Bell;
typedef struct Coder {
    IMFSinkWriter *writer;
    DWORD stream;
    IMFActivate *activate;
    IMFTransform *transform; // NULL if the writer has the encoder
    IMFMediaEventGenerator *events;
    struct Bell *bell; // rings when there is an event
    BOOL asked;
    int wanted;
    BOOL running, drained, closing;
    // It works on a thread of its own, so the next pictures are made in the meantime.
    HANDLE thread;
    SRWLOCK lock; // for all below
    CONDITION_VARIABLE changed;
    IMFSample *queue[8];
    int queued;
    BOOL over;    // no more pictures come
    BOOL quit;
    HRESULT state;
} Coder;
HRESULT media_on(void); // Media Foundation, for the rest of the life of the app
HRESULT coder_open(Coder *c, IMFSinkWriter *writer, ID3D11Device *device, IMFDXGIDeviceManager *manager, const Look *l, IMFMediaType *input);
HRESULT coder_give(Coder *c, IMFSample *sample);
HRESULT coder_end(Coder *c);
void coder_close(Coder *c); // before the writer and the device are gone
HRESULT open_gpu(ID3D11Device **out_device, IMFDXGIDeviceManager **out);
HRESULT sound_type(const GUID *subtype, uint32_t rate, uint32_t bytes, IMFMediaType **out);
