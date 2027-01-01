// What can be done with a finished clip. See clips.h. The first half knows the MP4 format: it cuts clips by copying their
// compressed frames into a new file. The second half encodes again with Media Foundation: small copies and other shapes.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3d10.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mftransform.h>
#include <codecapi.h>
#include <icodecapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "clips.h"
#include "internal.h"
#include "cutting.h"

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define TRY(x) do { hr = (x); if (FAILED(hr)) { where = __LINE__; goto done; } } while (0)

#ifndef CLIPS_GPU // for tests
#define CLIPS_GPU TRUE
#endif

enum { PATH = PROJECT_PATH };
#define MS 1000000LL // the MP4 half counts in nanoseconds

static volatile LONG job_state;
volatile LONG job_percent, job_cancel;

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) << 32 | get32(p + 4); }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }

// v * to / from, rounded. Nonsense in a damaged file gives nonsense here, but nothing worse.
static int64_t rescale(int64_t v, uint32_t from, uint32_t to) {
    uint64_t u = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    u = u / from * to + (u % from * to + from / 2) / from;
    return (int64_t)(v < 0 ? 0 - u : u);
}
#define NS 1000000000u

BOOL widen(const char *text, wchar_t *out) {
    if (!text || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, out, PATH)) return FALSE;
    for (; *out; out++) if (*out == '/') *out = '\\';
    return TRUE;
}

// ---- Reading MP4 -----------------------------------------------------------------------------------------

static BOOL read_at(HANDLE f, uint64_t at, void *to, uint32_t size) {
    OVERLAPPED o = {.Offset = (DWORD)at, .OffsetHigh = (DWORD)(at >> 32)};
    DWORD got;
    return ReadFile(f, to, size, &got, &o) && got == size;
}

static HANDLE open_clip(const wchar_t *path) {
    return CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
}

// The inside of a box. All reading goes through this, so it can't leave the box.
typedef struct { const uint8_t *p; size_t n; } Span;

static Span next_box(Span *in, uint8_t type[4]) {
    if (in->n < 8) return (Span){0};
    uint32_t size = get32(in->p);
    if (size < 8 || size > in->n) return (Span){0};
    Span box = {in->p + 8, size - 8};
    memcpy(type, in->p + 4, 4);
    in->p += size;
    in->n -= size;
    return box;
}

static Span child(Span in, const char *type) {
    uint8_t t[4];
    for (;;) {
        Span box = next_box(&in, t);
        if (!box.p || !memcmp(t, type, 4)) return box;
    }
}

// Reads the movie box into memory. The caller frees it.
static uint8_t *load_movie(HANDLE f, uint64_t file, uint32_t most, Span *movie, Span *ftyp) {
    uint8_t head[16];
    uint64_t at = 0, size;
    uint64_t ftyp_at = 0;
    uint32_t ftyp_size = 0;
    for (int boxes = 0; boxes < 1000 && file - at >= 16; boxes++, at += size) {
        if (!read_at(f, at, head, 16)) return NULL;
        size = get32(head);
        if (size == 1) size = get64(head + 8);
        else if (size == 0) size = file - at;
        if (size < 8 || size > file - at) return NULL;
        if (!memcmp(head + 4, "ftyp", 4) && size <= 1024 && get32(head) == size) {
            ftyp_at = at;
            ftyp_size = (uint32_t)size;
        }
        if (memcmp(head + 4, "moov", 4)) continue;
        if (size > most || get32(head) == 1) return NULL;
        uint8_t *b = malloc((size_t)size + ftyp_size);
        if (!b) return NULL;
        if (!read_at(f, at, b, (uint32_t)size) || (ftyp_size && !read_at(f, ftyp_at, b + size, ftyp_size))) {
            free(b);
            return NULL;
        }
        *movie = (Span){b + 8, (size_t)size - 8};
        if (ftyp) *ftyp = (Span){b + size, ftyp_size};
        return b;
    }
    return NULL;
}

typedef struct {
    Span trak, tkhd, mdia, mdhd, hdlr, minf, stbl, stsd;
    BOOL video;
    uint32_t scale;
    int64_t length;      // of all its samples, in its own scale
    // The edit list: nothing for `empty`, then `shown` from `begin` on.
    int64_t empty, shown; // nanoseconds
    int64_t begin;        // own scale
    uint32_t edits;       // more than one part that is shown can't be cut
    Span udta;
    int stem;             // 0 game, 1 voice chat, 2 microphone, or -1: see finish_clip
    BOOL mix;             // of those
    uint32_t volume;      // 256 is as recorded
} Track;

static BOOL read_track(Span trak, uint32_t movie_scale, Track *t) {
    *t = (Track){.trak = trak, .tkhd = child(trak, "tkhd"), .mdia = child(trak, "mdia")};
    t->mdhd = child(t->mdia, "mdhd");
    t->hdlr = child(t->mdia, "hdlr");
    t->minf = child(t->mdia, "minf");
    t->stbl = child(t->minf, "stbl");
    t->stsd = child(t->stbl, "stsd");
    if (t->tkhd.n < 84 || t->mdhd.n < 24 || t->hdlr.n < 12 || t->stsd.n < 16) return FALSE;
    if (t->tkhd.p[0] && t->tkhd.n < 96) return FALSE;
    if (t->mdhd.p[0] && t->mdhd.n < 36) return FALSE;
    t->video = !memcmp(t->hdlr.p + 8, "vide", 4);
    t->udta = child(trak, "udta");
    t->stem = -1;
    static const char *const stems[] = {BC_GAME, BC_CHAT, BC_MIC};
    Span name = child(t->udta, "name");
    t->mix = name.n == 3 && !memcmp(name.p, "All", 3);
    for (int i = 0; i < 3 && name.p; i++) if (name.n == strlen(stems[i]) && !memcmp(name.p, stems[i], name.n)) t->stem = i;
    const uint8_t *volume = t->tkhd.p + t->tkhd.n - 48;
    t->volume = (uint32_t)volume[0] << 8 | volume[1];
    if (!t->video && memcmp(t->hdlr.p + 8, "soun", 4)) return FALSE;
    t->scale = get32(t->mdhd.p + (t->mdhd.p[0] ? 20 : 12));
    if (!t->scale) return FALSE;
    t->length = t->mdhd.p[0] ? (int64_t)get64(t->mdhd.p + 24) : get32(t->mdhd.p + 16);
    if (t->length < 0 || t->length > 1ll << 48) return FALSE;

    Span elst = child(child(trak, "edts"), "elst");
    if (elst.n >= 8) {
        BOOL wide = elst.p[0] != 0;
        uint32_t size = wide ? 20 : 12, count = get32(elst.p + 4);
        if (count > (elst.n - 8) / size) return FALSE;
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t *e = elst.p + 8 + (size_t)i * size;
            uint64_t length = wide ? get64(e) : get32(e);
            int64_t media = wide ? (int64_t)get64(e + 8) : (int32_t)get32(e + 4);
            if (length > 1ull << 48 || media > 1ll << 48 || media < -1) return FALSE;
            int64_t ns = rescale((int64_t)length, movie_scale, NS);
            if (media == -1 && !t->edits) t->empty += ns;
            else {
                if (media >= 0 && !t->edits++) t->begin = media;
                t->shown += ns;
            }
        }
    }
    if (!t->shown && t->length > t->begin) t->shown = rescale(t->length - t->begin, t->scale, NS);
    return TRUE;
}

typedef struct {
    Span movie, mvhd;
    uint32_t scale, count;
    Track tracks[8];
    const Track *video;
    uint32_t all; // tracks, also those that are not in here
} Movie;

static BOOL read_movie(Span b, Movie *m) {
    *m = (Movie){.movie = b, .mvhd = child(b, "mvhd")};
    if (m->mvhd.n < 100 || (m->mvhd.p[0] && m->mvhd.n < 112)) return FALSE;
    m->scale = get32(m->mvhd.p + (m->mvhd.p[0] ? 20 : 12));
    if (!m->scale) return FALSE;
    uint8_t type[4];
    for (;;) {
        Span box = next_box(&b, type);
        if (!box.p) break;
        if (memcmp(type, "trak", 4)) continue;
        if (++m->all > 8) continue;
        Track *t = &m->tracks[m->count];
        if (!read_track(box, m->scale, t) || (t->video && m->video)) continue;
        if (t->video) m->video = t;
        m->count++;
    }
    return m->video != NULL;
}

// The stems of a clip that is from Blip, with nothing in it that is not. Only such a one can be mixed again.
static uint32_t stems_of(const Movie *m) {
    uint32_t stems = 0, mixes = 0;
    for (uint32_t i = 0; i < m->count; i++) {
        const Track *t = &m->tracks[i];
        if (t->video) continue;
        if (t->stem < 0 ? !t->mix || mixes++ : stems & 1u << t->stem) return 0;
        if (t->stem >= 0) stems |= 1u << t->stem;
    }
    return mixes && m->count == m->all ? stems : 0;
}

// The sound to play: the mix, or the first track of a clip from elsewhere.
static const Track *mix_of(const Movie *m) {
    const Track *first = NULL;
    for (uint32_t i = 0; i < m->count; i++) {
        const Track *t = &m->tracks[i];
        if (t->video) continue;
        if (t->mix) return t;
        if (!first) first = t;
    }
    return first;
}

// Frames a second as most of them come, whatever gaps there are.
static uint32_t usual_rate(const Track *t) {
    Span b = child(t->stbl, "stts");
    if (b.n < 16) return 0;
    uint32_t n = min(get32(b.p + 4), (uint32_t)((b.n - 8) / 8)), most = 0, usual = 0, first = 0;
    int64_t hidden = 0;
    // The hidden start of a cut clip has a time of its own, see plan_video.
    for (; first + 1 < n && hidden < t->begin; first++) hidden += (int64_t)get32(b.p + 8 + first * 8) * get32(b.p + 12 + first * 8);
    b.p += first * 8;
    n = min(n - first, 4096);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t count = get32(b.p + 8 + i * 8);
        if (count > most) {
            most = count;
            usual = get32(b.p + 12 + i * 8);
        }
    }
    double frames = 0, time = 0;
    for (uint32_t i = 0; i < n; i++) {
        double count = get32(b.p + 8 + i * 8), delta = get32(b.p + 12 + i * 8);
        if (delta * 4 < usual * 3.0 || delta * 4 > usual * 5.0) continue;
        frames += count;
        time += count * delta;
    }
    double rate = time > 0 ? frames * t->scale / time : 0;
    return rate < 10000 ? (uint32_t)(rate + 0.5) : 0;
}

static BOOL facts_of(HANDLE f, BcClip *out) {
    LARGE_INTEGER size;
    FILETIME made, written;
    if (!GetFileSizeEx(f, &size) || !GetFileTime(f, &made, NULL, &written)) return FALSE;
    Span movie;
    uint8_t *b = load_movie(f, (uint64_t)size.QuadPart, 64 << 20, &movie, NULL);
    if (!b) return FALSE;
    Movie m;
    BOOL good = FALSE;
    if (!read_movie(movie, &m)) goto done;
    const Track *v = m.video;
    // The older of the two: writing the shape changes one, copying the clip the other.
    if (CompareFileTime(&written, &made) < 0) made = written;
    out->made_ms = (int64_t)(((uint64_t)made.dwHighDateTime << 32 | made.dwLowDateTime) / 10000) - 11644473600000;
    out->bytes = (uint64_t)size.QuadPart;
    int64_t ms = (v->empty + v->shown + MS / 2) / MS;
    out->duration_ms = ms < 0 || ms > UINT32_MAX ? 0 : (uint32_t)ms;
    out->fps = usual_rate(v);
    out->stems = stems_of(&m);
    for (uint32_t i = 0; i < m.count; i++) {
        const Track *t = &m.tracks[i];
        if (!t->video && t->stem >= 0) out->levels[t->stem] = min((t->volume * 100 + 128) / 256, 200);
    }

    Span entries = {v->stsd.p + 8, v->stsd.n - 8};
    uint8_t type[4];
    Span entry = next_box(&entries, type);
    if (entry.n < 78 || !out->duration_ms) goto done;
    out->width = (uint32_t)entry.p[24] << 8 | entry.p[25];
    out->height = (uint32_t)entry.p[26] << 8 | entry.p[27];
    out->codec = !memcmp(type, "avc", 3) ? 0 : !memcmp(type, "hvc1", 4) || !memcmp(type, "hev1", 4) ? 1 : !memcmp(type, "av01", 4) ? 2 : 9;
    out->shape_wide = out->shape_high = 1;
    Span pasp = child((Span){entry.p + 78, entry.n - 78}, "pasp");
    if (pasp.n >= 8 && get32(pasp.p) && get32(pasp.p + 4)) {
        out->shape_wide = get32(pasp.p);
        out->shape_high = get32(pasp.p + 4);
    }
    good = out->width && out->height;
done:
    free(b);
    return good;
}

int32_t bc_clip_facts(const char *path, BcClip *out) {
    wchar_t name[PATH];
    memset(out, 0, sizeof *out);
    if (!widen(path, name)) return 0;
    HANDLE f = open_clip(name);
    if (f == INVALID_HANDLE_VALUE) return 0;
    BcClip facts = {0};
    BOOL good = facts_of(f, &facts);
    CloseHandle(f);
    if (good) *out = facts;
    return good;
}

typedef struct {
    int64_t time;    // when it is decoded, in the track's scale
    uint64_t at;     // place in the file
    uint32_t size;
    int32_t shift;   // from decoding to showing
    uint16_t entry;  // its codec configuration
    uint8_t key;
    uint8_t file;    // of those of its part
} Sample;

#define MOST_SAMPLES (4u << 20)

static Sample *load_samples(const Track *t, uint64_t file, uint32_t *samples) {
    Span stsz = child(t->stbl, "stsz"), stts = child(t->stbl, "stts"), ctts = child(t->stbl, "ctts");
    Span stsc = child(t->stbl, "stsc"), stco = child(t->stbl, "stco"), stss = child(t->stbl, "stss");
    uint32_t wide = 4;
    if (!stco.p) {
        stco = child(t->stbl, "co64");
        wide = 8;
    }
    if (stsz.n < 12 || stts.n < 8 || stsc.n < 8 || stco.n < 8) return NULL;
    uint32_t same = get32(stsz.p + 4), n = get32(stsz.p + 8);
    if (!n || n > MOST_SAMPLES || (!same && n > (stsz.n - 12) / 4)) return NULL;
    Sample *s = calloc(n, sizeof *s);
    if (!s) return NULL;

    int64_t time = 0;
    uint32_t i = 0, runs = min(get32(stts.p + 4), (uint32_t)((stts.n - 8) / 8));
    for (uint32_t r = 0; r < runs; r++) {
        uint32_t count = get32(stts.p + 8 + r * 8), delta = get32(stts.p + 12 + r * 8);
        for (; count && i < n; count--, i++, time += delta) s[i].time = time;
    }
    if (i < n) goto bad;

    if (ctts.n >= 8) {
        runs = min(get32(ctts.p + 4), (uint32_t)((ctts.n - 8) / 8));
        i = 0;
        for (uint32_t r = 0; r < runs; r++) {
            uint32_t count = get32(ctts.p + 8 + r * 8);
            for (; count && i < n; count--, i++) s[i].shift = (int32_t)get32(ctts.p + 12 + r * 8);
        }
    }

    uint32_t chunks = min(get32(stco.p + 4), (uint32_t)((stco.n - 8) / wide));
    uint32_t rules = min(get32(stsc.p + 4), (uint32_t)((stsc.n - 8) / 12)), rule = 0;
    if (!rules) goto bad;
    i = 0;
    for (uint32_t c = 0; c < chunks && i < n; c++) {
        while (rule + 1 < rules && get32(stsc.p + 8 + (rule + 1) * 12) <= c + 1) rule++;
        uint32_t count = get32(stsc.p + 12 + rule * 12), entry = get32(stsc.p + 16 + rule * 12);
        uint64_t at = wide == 8 ? get64(stco.p + 8 + (size_t)c * 8) : get32(stco.p + 8 + (size_t)c * 4);
        if (!entry || entry > 1000) goto bad;
        for (; count && i < n; count--, i++) {
            s[i].size = same ? same : get32(stsz.p + 12 + (size_t)i * 4);
            s[i].at = at;
            s[i].entry = (uint16_t)entry;
            if (at > file || s[i].size > file - at) goto bad;
            at += s[i].size;
        }
    }
    if (i < n) goto bad;

    if (stss.n >= 8) {
        uint32_t keys = min(get32(stss.p + 4), (uint32_t)((stss.n - 8) / 4));
        for (uint32_t k = 0; k < keys; k++) {
            uint32_t number = get32(stss.p + 8 + (size_t)k * 4);
            if (number && number <= n) s[number - 1].key = 1;
        }
    } else {
        for (i = 0; i < n; i++) s[i].key = 1;
    }
    *samples = n;
    return s;
bad:
    free(s);
    return NULL;
}

// ---- Writing MP4 -----------------------------------------------------------------------------------------

typedef struct { uint8_t *b; size_t n, room; BOOL full; } Out;

static uint8_t *more(Out *o, size_t n) {
    static uint8_t nowhere[256];
    if (n > o->room - o->n && !o->full) {
        size_t room = (o->n + n) * 2 + 4096;
        uint8_t *b = realloc(o->b, room);
        if (b) {
            o->b = b;
            o->room = room;
        } else o->full = TRUE;
    }
    if (o->full) return nowhere; // only asked for small pieces, see add()
    o->n += n;
    return o->b + o->n - n;
}
static void add32(Out *o, uint32_t v) { put32(more(o, 4), v); }
static void add(Out *o, const void *data, size_t n) {
    uint8_t *to = more(o, n);
    if (!o->full && n) memcpy(to, data, n);
}
static size_t begin(Out *o, const char *type) {
    size_t at = o->n;
    add32(o, 0);
    add(o, type, 4);
    return at;
}
static void end(Out *o, size_t at) { if (!o->full) put32(o->b + at, (uint32_t)(o->n - at)); }
static void copy_box(Out *o, Span body) { if (body.p) add(o, body.p - 8, body.n + 8); }

// One track of the new file.
typedef struct {
    const Track *from;
    const HANDLE *in;     // the files with its samples
    int volume;           // a new one, or -1
    Sample *all, *s; // s is the first one that is copied
    uint32_t count;
    int64_t empty, shown; // nanoseconds
    int64_t begin, last;  // own scale: the hidden start and the length of the last sample
    uint32_t next;        // while planning chunks
} Part;

typedef struct { uint64_t at; uint32_t part, first, count; } Chunk;

typedef struct {
    Movie m;
    Track mix;            // instead of one of those in m
    Part parts[8];
    uint32_t count;
    Chunk *chunks;
    uint32_t chunk_count;
    uint64_t bytes;
} Plan;

// A box whose version decides about the size of its length field.
static void add_header(Out *o, Span box, uint32_t at0, uint32_t at1, int64_t length) {
    size_t to = o->n + 8;
    copy_box(o, box);
    if (o->full) return;
    if (box.p[0]) put64(o->b + to + at1, (uint64_t)length);
    else put32(o->b + to + at0, (uint32_t)min(length, UINT32_MAX));
}

static void add_table(Out *o, const Plan *plan, uint32_t part, uint64_t base, BOOL wide) {
    const Part *p = &plan->parts[part];
    const Sample *s = p->s;
    uint32_t n = p->count;
    size_t stbl = begin(o, "stbl"), box, count_at;
    uint32_t runs, run;

    copy_box(o, p->from->stsd);

    box = begin(o, "stts");
    add32(o, 0);
    count_at = o->n;
    add32(o, 0);
    runs = run = 0;
    for (uint32_t i = 0; i < n; i++) {
        int64_t delta = i + 1 < n ? s[i + 1].time - s[i].time : p->last;
        int64_t after = i + 2 < n ? s[i + 2].time - s[i + 1].time : p->last;
        run++;
        if (i + 1 < n && delta == after) continue;
        add32(o, run);
        add32(o, (uint32_t)delta);
        runs++;
        run = 0;
    }
    if (!o->full) put32(o->b + count_at, runs);
    end(o, box);

    BOOL shifted = FALSE, negative = FALSE, keys = FALSE;
    for (uint32_t i = 0; i < n; i++) {
        shifted |= s[i].shift != 0;
        negative |= s[i].shift < 0;
        keys |= !s[i].key;
    }
    if (shifted) {
        box = begin(o, "ctts");
        add32(o, negative ? 1u << 24 : 0);
        count_at = o->n;
        add32(o, 0);
        runs = run = 0;
        for (uint32_t i = 0; i < n; i++) {
            run++;
            if (i + 1 < n && s[i + 1].shift == s[i].shift) continue;
            add32(o, run);
            add32(o, (uint32_t)s[i].shift);
            runs++;
            run = 0;
        }
        if (!o->full) put32(o->b + count_at, runs);
        end(o, box);
    }
    if (keys) {
        box = begin(o, "stss");
        add32(o, 0);
        count_at = o->n;
        add32(o, 0);
        runs = 0;
        for (uint32_t i = 0; i < n; i++) if (s[i].key) add32(o, i + 1), runs++;
        if (!o->full) put32(o->b + count_at, runs);
        end(o, box);
    }

    box = begin(o, "stsc");
    add32(o, 0);
    count_at = o->n;
    add32(o, 0);
    uint32_t chunks = 0, before = 0, entry = 0;
    runs = 0;
    for (uint32_t c = 0; c < plan->chunk_count; c++) {
        const Chunk *k = &plan->chunks[c];
        if (k->part != part) continue;
        chunks++;
        if (k->count == before && s[k->first].entry == entry) continue;
        before = k->count;
        entry = s[k->first].entry;
        add32(o, chunks);
        add32(o, before);
        add32(o, entry);
        runs++;
    }
    if (!o->full) put32(o->b + count_at, runs);
    end(o, box);

    box = begin(o, "stsz");
    add32(o, 0);
    add32(o, 0);
    add32(o, n);
    for (uint32_t i = 0; i < n; i++) add32(o, s[i].size);
    end(o, box);

    box = begin(o, wide ? "co64" : "stco");
    add32(o, 0);
    add32(o, chunks);
    for (uint32_t c = 0; c < plan->chunk_count; c++) {
        if (plan->chunks[c].part != part) continue;
        if (wide) put64(more(o, 8), base + plan->chunks[c].at);
        else add32(o, (uint32_t)(base + plan->chunks[c].at));
    }
    end(o, box);
    end(o, stbl);
}

static void add_movie(Out *o, const Plan *plan, uint64_t base, BOOL wide) {
    uint32_t scale = plan->m.scale;
    int64_t longest = 0;
    size_t moov = begin(o, "moov");
    size_t mvhd = o->n + 8;
    add_header(o, plan->m.mvhd, 16, 24, 0);
    for (uint32_t i = 0; i < plan->count; i++) {
        const Part *p = &plan->parts[i];
        const Track *t = p->from;
        int64_t empty = rescale(p->empty, NS, scale), shown = max(rescale(p->shown, NS, scale), 1);
        longest = max(longest, empty + shown);
        size_t trak = begin(o, "trak");
        add_header(o, t->tkhd, 20, 28, empty + shown);
        if (p->volume >= 0 && !o->full) {
            o->b[o->n - 48] = (uint8_t)(p->volume >> 8);
            o->b[o->n - 47] = (uint8_t)p->volume;
        }

        size_t edts = begin(o, "edts"), elst = begin(o, "elst");
        BOOL big = empty > INT32_MAX || shown > INT32_MAX || p->begin > INT32_MAX;
        add32(o, big ? 1u << 24 : 0);
        add32(o, empty ? 2 : 1);
        for (int e = empty ? 0 : 1; e < 2; e++) {
            int64_t length = e ? shown : empty, media = e ? p->begin : -1;
            if (big) {
                put64(more(o, 8), (uint64_t)length);
                put64(more(o, 8), (uint64_t)media);
            } else {
                add32(o, (uint32_t)length);
                add32(o, (uint32_t)media);
            }
            add32(o, 1 << 16); // normal speed
        }
        end(o, elst);
        end(o, edts);

        size_t mdia = begin(o, "mdia");
        add_header(o, t->mdhd, 16, 24, p->s[p->count - 1].time - p->s[0].time + p->last);
        copy_box(o, t->hdlr);
        size_t minf = begin(o, "minf");
        Span rest = t->minf;
        uint8_t type[4];
        for (;;) {
            Span box = next_box(&rest, type);
            if (!box.p) break;
            if (memcmp(type, "stbl", 4)) copy_box(o, box);
        }
        add_table(o, plan, i, base, wide);
        end(o, minf);
        end(o, mdia);
        copy_box(o, t->udta);
        end(o, trak);
    }
    copy_box(o, child(plan->m.movie, "udta"));
    end(o, moov);
    if (o->full) return;
    if (plan->m.mvhd.p[0]) put64(o->b + mvhd + 24, (uint64_t)longest);
    else put32(o->b + mvhd + 16, (uint32_t)min(longest, UINT32_MAX));
}

// ---- Cutting ---------------------------------------------------------------------------------------------

static int64_t to_media(const Track *t, int64_t ns) { return t->begin + rescale(ns - t->empty, NS, t->scale); }
static int64_t to_shown(const Track *t, int64_t media) { return t->empty + rescale(media - t->begin, t->scale, NS); }

// Which video samples are needed for a span of shown time. The span is moved a little, to where frames really begin.
static BOOL plan_video(Part *p, uint32_t n, int64_t *from, int64_t *to) {
    const Track *t = p->from;
    Sample *s = p->all;
    int64_t ms = max(t->scale / 1000, 1);
    int64_t start = to_media(t, max(*from, t->empty)), stop = to_media(t, *to);
    BOOL ordered = TRUE;
    uint32_t first = 0;
    int64_t best = INT64_MIN;
    // The app counts in whole milliseconds, so a frame may begin up to one later than it says.
    for (uint32_t i = 0; i < n; i++) {
        int64_t shown = s[i].time + s[i].shift;
        ordered &= s[i].shift == s[0].shift;
        if (shown < start + ms && shown > best) {
            best = shown;
            first = i;
        }
    }
    if (best == INT64_MIN) start = max(start, s[0].time + s[0].shift);
    else {
        // Usually the cut is where the frame begins. A frame that stood still for long is shown from the middle on, by
        // letting it begin later; the frame before it is hidden and doesn't mind.
        if (start - best > t->scale / 40 && ordered) s[first].time = start - s[first].shift;
        else start = max(best, t->begin);
    }
    uint32_t key = first;
    while (key && !s[key].key) key--;
    // Media Foundation does not know edit lists and would show the hidden frames. So they take almost no time: one tick
    // each, 2 ms for 120 of them. Players with edit lists start exactly at the right frame, the others there too for the eye.
    if (ordered) for (uint32_t i = key; i < first; i++) s[i].time = s[first].time - (first - i);

    uint32_t last = first;
    int64_t next = INT64_MAX, over = 0;
    for (uint32_t i = first; i < n; i++) {
        int64_t shown = s[i].time + s[i].shift;
        if (shown <= stop - ms) last = i;
    }
    for (uint32_t i = first; i < n; i++) {
        int64_t shown = s[i].time + s[i].shift;
        if (shown > stop - ms && i != first) next = min(next, shown);
        else over = max(over, i + 1 < n ? s[i + 1].time + s[i].shift : max(t->length, s[i].time + 1) + s[i].shift);
    }
    stop = min(stop, next == INT64_MAX ? over : next);
    if (stop <= start) return FALSE;

    p->s = s + key;
    p->count = last - key + 1;
    p->begin = start - s[key].time;
    p->last = ordered ? stop - s[last].time - s[last].shift : last + 1 < n ? s[last + 1].time - s[last].time : t->length - s[last].time;
    if (p->last < 1 || p->last > UINT32_MAX) p->last = 1;
    *from = to_shown(t, start);
    *to = to_shown(t, stop);
    p->shown = *to - *from;
    return p->begin >= 0;
}

// The same for sound, which has to follow the video. FALSE if there is none in this span.
static BOOL plan_sound(Part *p, uint32_t n, int64_t from, int64_t to) {
    const Track *t = p->from;
    Sample *s = p->all;
    int64_t start = max(from, t->empty);
    int64_t begin = to_media(t, start);
    int64_t stop = min(to_media(t, min(to, t->empty + t->shown)), t->length);
    if (stop <= begin) return FALSE;
    uint32_t first = 0, last = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (s[i].time <= begin) first = i;
        if (s[i].time < stop) last = i;
    }
    // Nothing before it, although a decoder needs that to get the first 20 ms right: without edit lists it would be heard.
    p->s = s + first;
    p->count = last - first + 1;
    p->begin = begin - s[first].time;
    p->last = last + 1 < n ? s[last + 1].time - s[last].time : t->length - s[last].time;
    if (p->last < 1 || p->last > UINT32_MAX) p->last = 1;
    p->empty = start - from;
    p->shown = rescale(stop - begin, t->scale, NS);
    return p->begin >= 0;
}

// Half a second of video, then the sound to it, and so on.
static BOOL plan_chunks(Plan *plan) {
    uint32_t room = 0;
    for (;;) {
        uint32_t part = plan->count;
        double soonest = 0;
        for (uint32_t i = 0; i < plan->count; i++) {
            Part *p = &plan->parts[i];
            if (p->next == p->count) continue;
            double at = (double)(p->s[p->next].time - p->s[0].time - p->begin) / p->from->scale;
            if (part == plan->count || at < soonest) {
                part = i;
                soonest = at;
            }
        }
        if (part == plan->count) return TRUE;
        if (plan->chunk_count == room) {
            room = room * 2 + 256;
            Chunk *bigger = realloc(plan->chunks, room * sizeof *bigger);
            if (!bigger) return FALSE;
            plan->chunks = bigger;
        }
        Part *p = &plan->parts[part];
        Chunk *c = &plan->chunks[plan->chunk_count++];
        *c = (Chunk){plan->bytes, part, p->next, 0};
        int64_t until = p->s[p->next].time + p->from->scale / 2;
        do {
            plan->bytes += p->s[p->next++].size;
            c->count++;
        } while (p->next < p->count && p->s[p->next].time < until && p->s[p->next].entry == p->s[c->first].entry);
    }
}

static BOOL write_all(HANDLE f, const void *data, size_t size) {
    DWORD done;
    return WriteFile(f, data, (DWORD)size, &done, NULL) && done == size;
}

static BOOL copy_samples(HANDLE out, const Plan *plan, int from_percent, int to_percent) {
    enum { BLOCK = 1 << 20 };
    uint8_t *block = malloc(BLOCK);
    BOOL good = block != NULL;
    uint64_t copied = 0;
    for (uint32_t c = 0; good && c < plan->chunk_count; c++) {
        const Part *p = &plan->parts[plan->chunks[c].part];
        const Sample *s = p->s + plan->chunks[c].first;
        for (uint32_t i = 0; good && i < plan->chunks[c].count;) {
            uint64_t at = s[i].at, size = s[i].size; // as much as lies in one piece
            HANDLE in = p->in[s[i].file];
            for (i++; i < plan->chunks[c].count && s[i].at == at + size && p->in[s[i].file] == in; i++) size += s[i].size;
            while (good && size) {
                uint32_t n = (uint32_t)min(size, BLOCK);
                good = !job_cancel && read_at(in, at, block, n) && write_all(out, block, n);
                at += n;
                size -= n;
                copied += n;
            }
        }
        job_percent = from_percent + (LONG)((to_percent - from_percent) * copied / (plan->bytes + 1));
    }
    free(block);
    return good;
}

// Writes the file that was planned. The answer is its size, or 0.
static uint64_t write_plan(Plan *plan, Span ftyp, const wchar_t *to, const Cut *c, const char **problem) {
    HANDLE out = INVALID_HANDLE_VALUE;
    Out o = {0};
    uint64_t size = 0;
    // The movie box comes first, so the clip can start to play while it is still loading. Its size is only known once it
    // is made, but does not depend on the places in it.
    BOOL wide = plan->bytes > 0xe0000000;
    if (ftyp.n) add(&o, ftyp.p, ftyp.n);
    else add(&o, "\0\0\0\x18" "ftypmp42\0\0\0\0mp41isom", 24);
    size_t front = o.n;
    add_movie(&o, plan, 0, wide);
    uint64_t base = o.n + (wide ? 16 : 8);
    o.n = front;
    add_movie(&o, plan, base, wide);
    uint8_t head[16];
    put32(head, wide ? 1 : (uint32_t)plan->bytes + 8);
    memcpy(head + 4, "mdat", 4);
    put64(head + 8, plan->bytes + 16);
    add(&o, head, wide ? 16 : 8);
    if (o.full || o.n != base) goto done;
    if (c->most && base + plan->bytes > c->most) {
        size = base + plan->bytes; // the caller sees that it is too large
        goto done;
    }
    *problem = "The new clip can't be written";
    out = CreateFileW(to, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    if (out == INVALID_HANDLE_VALUE) goto done;
    if (write_all(out, o.b, o.n) && copy_samples(out, plan, c->from_percent, c->to_percent)) size = base + plan->bytes;
done:
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    free(o.b);
    return size;
}

static void free_plan(Plan *plan) {
    if (!plan) return;
    for (uint32_t i = 0; i < plan->count; i++) free(plan->parts[i].all);
    free(plan->chunks);
    free(plan);
}

// ---- Recordings ------------------------------------------------------------------------------------------

typedef struct {
    uint32_t id, room;
    uint32_t length, size, flags; // what a sample has that says nothing else
    int64_t end;                  // time after its last sample
} Fragments;

#define NOT_KEY 0x10000u

// Adds the samples of one fragment to the plan. They lie in the file already, so their places there are the final ones.
static BOOL add_fragment(Plan *plan, Fragments *all, Span moof, uint64_t moof_at, uint64_t file, uint32_t *room, BOOL *full) {
    uint8_t type[4];
    uint64_t next = moof_at;
    for (;;) {
        Span traf = next_box(&moof, type);
        if (!traf.p) return TRUE;
        if (memcmp(type, "traf", 4)) continue;
        Span h = child(traf, "tfhd"), d = child(traf, "tfdt");
        if (h.n < 8) return FALSE;
        uint32_t flags = get32(h.p) & 0xffffff, id = get32(h.p + 4), at = 8, part = 0;
        if (h.n < 8 + (flags & 1 ? 8 : 0) + 4 * (!!(flags & 2) + !!(flags & 8) + !!(flags & 16) + !!(flags & 32))) return FALSE;
        uint64_t base = flags & 0x20000 ? moof_at : next;
        if (flags & 1) base = get64(h.p + at), at += 8;
        if (flags & 2) at += 4;
        while (part < plan->count && all[part].id != id) part++;
        BOOL known = part < plan->count;
        Fragments usual = known ? all[part] : (Fragments){0};
        if (flags & 8) usual.length = get32(h.p + at), at += 4;
        if (flags & 16) usual.size = get32(h.p + at), at += 4;
        if (flags & 32) usual.flags = get32(h.p + at);
        Part *p = &plan->parts[part];
        int64_t time = usual.end;
        if (d.n >= 8) time = d.p[0] && d.n >= 12 ? (int64_t)get64(d.p + 4) : get32(d.p + 4);
        if (time < usual.end || time > 1ll << 48) time = usual.end; // never backwards
        next = base;
        Span runs = traf;
        for (;;) {
            Span t = next_box(&runs, type);
            if (!t.p) break;
            if (memcmp(type, "trun", 4)) continue;
            if (t.n < 8) return FALSE;
            uint32_t f = get32(t.p) & 0xffffff, n = get32(t.p + 4), first = 0;
            uint32_t each = 4 * (!!(f & 0x100) + !!(f & 0x200) + !!(f & 0x400) + !!(f & 0x800));
            size_t head = 8 + (f & 1 ? 4 : 0) + (f & 4 ? 4 : 0);
            if (t.n < head || (each && n > (t.n - head) / each) || n > MOST_SAMPLES) return FALSE;
            if (known && n > MOST_SAMPLES - p->count) return !(*full = TRUE);
            const uint8_t *q = t.p + 8;
            if (f & 1) next = base + (uint64_t)(int64_t)(int32_t)get32(q), q += 4;
            if (f & 4) first = get32(q), q += 4;
            if (!known || !n) continue;
            if (p->count + n > all[part].room) {
                all[part].room = (p->count + n) * 3 / 2 + 4096;
                Sample *bigger = realloc(p->all, all[part].room * sizeof *bigger);
                if (!bigger) return !(*full = TRUE);
                p->all = bigger;
            }
            if (plan->chunk_count == *room) {
                *room = *room * 2 + 1024;
                Chunk *bigger = realloc(plan->chunks, *room * sizeof *bigger);
                if (!bigger) return !(*full = TRUE);
                plan->chunks = bigger;
            }
            plan->chunks[plan->chunk_count++] = (Chunk){next, part, p->count, n};
            for (uint32_t i = 0; i < n; i++) {
                Sample x = {.time = time, .at = next, .size = usual.size, .entry = 1};
                uint32_t length = usual.length, look = i || !(f & 4) ? usual.flags : first;
                if (f & 0x100) length = get32(q), q += 4;
                if (f & 0x200) x.size = get32(q), q += 4;
                if (f & 0x400) look = get32(q), q += 4;
                if (f & 0x800) x.shift = (int32_t)get32(q), q += 4;
                x.key = !(look & NOT_KEY);
                if (next > file || x.size > file - next || length > 1u << 30) return FALSE;
                next += x.size;
                time += length;
                p->last = length;
                p->all[p->count++] = x;
            }
            all[part].end = time;
        }
    }
}

// A recording is written in fragments, which survive anything but which few programs can seek or edit. This gives it
// the one table of an ordinary MP4, at its end, and turns everything before that into plain data. So even the largest
// one is done at once and needs no room for a copy. Until the last step it stays what it was, and can be mended again.
BOOL mend(const wchar_t *path, uint32_t drop) {
    BOOL good = FALSE;
    uint8_t *b = NULL, *box = NULL;
    uint32_t box_room = 0, room = 0;
    BOOL full = FALSE;
    Out o = {0};
    Fragments all[8] = {0};
    Span movie;
    LARGE_INTEGER file, place;
    Plan *plan = calloc(1, sizeof *plan);
    HANDLE f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE || !plan || !GetFileSizeEx(f, &file)) goto done;
    uint64_t size = (uint64_t)file.QuadPart, at = 0, moov_at = 0, good_to = 0;
    b = load_movie(f, size, 64 << 20, &movie, NULL);
    if (!b || !read_movie(movie, &plan->m)) goto done;
    Span mvex = child(movie, "mvex");
    if (!mvex.p) { // is one already
        good = TRUE;
        goto done;
    }
    uint32_t sounds = 0;
    for (uint32_t i = 0; i < plan->m.count; i++) {
        const Track *t = &plan->m.tracks[i];
        if (!t->video && drop >> sounds++ & 1) continue;
        plan->parts[plan->count] = (Part){.from = t, .in = &f, .volume = -1};
        all[plan->count++].id = get32(t->tkhd.p + (t->tkhd.p[0] ? 20 : 12));
    }
    uint8_t type[4], head[16];
    for (Span rest = mvex;;) {
        Span x = next_box(&rest, type);
        if (!x.p) break;
        if (memcmp(type, "trex", 4) || x.n < 24) continue;
        for (uint32_t i = 0; i < plan->count; i++)
            if (all[i].id == get32(x.p + 4)) all[i].length = get32(x.p + 12), all[i].size = get32(x.p + 16), all[i].flags = get32(x.p + 20);
    }

    // Every fragment that is there with all of its data.
    uint64_t moof_at = 0, moof_size = 0;
    while (size - at >= 16 && read_at(f, at, head, 16)) {
        uint64_t n = get32(head);
        if (n == 1) n = get64(head + 8);
        if (n < 8 || n > size - at) break;
        if (!memcmp(head + 4, "moov", 4) && !moov_at) moov_at = at, good_to = at + n;
        if (!memcmp(head + 4, "moof", 4)) moof_at = at, moof_size = n;
        if (!memcmp(head + 4, "mdat", 4) && moof_size) {
            if (moof_size > 64 << 20) break;
            if (moof_size > box_room) {
                free(box);
                box = malloc(box_room = (uint32_t)moof_size * 2);
                if (!box) goto done;
            }
            if (!read_at(f, moof_at, box, (uint32_t)moof_size)) break;
            if (!add_fragment(plan, all, (Span){box + 8, (size_t)moof_size - 8}, moof_at, at + n, &room, &full)) {
                if (full) goto done; // nothing wrong with the file
                good_to = size; // what follows is kept, in case someone can use it
                logf_("A piece of the recording is damaged at %.1f MB.", moof_at / 1e6);
                break;
            }
            moof_size = 0;
            good_to = at + n;
        }
        at += n;
    }

    // Tracks without anything are left out. The chunks know their track by its number.
    uint32_t kept = 0, now_at[8];
    for (uint32_t i = 0; i < plan->count; i++) {
        Part p = plan->parts[i];
        now_at[i] = kept;
        if (!p.count) {
            if (p.from->video) goto done;
            free(p.all);
            continue;
        }
        plan->parts[i].all = NULL;
        p.s = p.all;
        p.last = max(p.last, 1);
        p.begin = p.from->begin;
        if (p.from->video) { // from the first picture on
            p.begin = p.s[0].time + p.s[0].shift;
            p.s[0].key = 1;
        }
        p.empty = p.from->empty;
        p.shown = rescale(all[i].end - p.begin, p.from->scale, NS);
        plan->parts[kept++] = p;
    }
    plan->count = kept;
    for (uint32_t c = 0; c < plan->chunk_count; c++) plan->chunks[c].part = now_at[plan->chunks[c].part];

    add_movie(&o, plan, 0, good_to > 0xe0000000);
    if (o.full || o.n > 1u << 30 || good_to - moov_at < 16) goto done;
    LARGE_INTEGER end = {.QuadPart = (LONGLONG)good_to};
    if (!SetFilePointerEx(f, end, NULL, FILE_BEGIN)) goto done;
    for (size_t i = 0; i < o.n; i += 1 << 20) if (!write_all(f, o.b + i, min(o.n - i, 1 << 20))) goto done;
    if (!SetEndOfFile(f) || !FlushFileBuffers(f)) goto done;
    put32(head, 1);
    memcpy(head + 4, "mdat", 4);
    put64(head + 8, good_to - moov_at);
    place.QuadPart = (LONGLONG)moov_at;
    good = SetFilePointerEx(f, place, NULL, FILE_BEGIN) && write_all(f, head, 16);
done:
    if (!good) logf_("The recording can't be finished (error %lu). It stays as it is.", GetLastError());
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    free(o.b);
    free(box);
    free_plan(plan);
    free(b);
    return good;
}

// Media Foundation writes fragments only for H.264, so this does it. It takes the description of the tracks from a short
// MP4 that Media Foundation wrote.

typedef struct { uint32_t length, size; BOOL key; } Small;

typedef struct {
    uint32_t id, scale, count, room;
    BOOL video;
    Small *samples;
    Out data;
    int64_t begin; // of this fragment, in the track's own scale
} Reel;

struct Tape {
    HANDLE f;
    Reel tracks[8];
    uint32_t count, codec, number;
    BOOL broken;
};

static BOOL tape_write(Tape *t, const Out *o) {
    for (size_t i = 0; i < o->n; i += 1 << 20) if (!write_all(t->f, o->b + i, min(o->n - i, 1 << 20))) return FALSE;
    return !o->full;
}

// Writes what was collected as one fragment.
static BOOL tape_flush(Tape *t) {
    Out o = {0};
    size_t places[8] = {0}, all = 0, moof = begin(&o, "moof"), box = begin(&o, "mfhd");
    add32(&o, 0);
    add32(&o, ++t->number);
    end(&o, box);
    for (uint32_t i = 0; i < t->count; i++) {
        Reel *r = &t->tracks[i];
        if (!r->count) continue;
        size_t traf = begin(&o, "traf");
        box = begin(&o, "tfhd");
        add32(&o, 0x20000); // places count from here
        add32(&o, r->id);
        end(&o, box);
        box = begin(&o, "tfdt");
        add32(&o, 1u << 24);
        put64(more(&o, 8), (uint64_t)r->begin);
        end(&o, box);
        box = begin(&o, "trun");
        add32(&o, 0x701);
        add32(&o, r->count);
        places[i] = o.n;
        add32(&o, 0);
        for (uint32_t k = 0; k < r->count; k++) {
            add32(&o, r->samples[k].length);
            add32(&o, r->samples[k].size);
            add32(&o, r->samples[k].key ? 0x2000000 : 0x1010000);
            r->begin += r->samples[k].length;
        }
        end(&o, box);
        end(&o, traf);
        all += r->data.n;
    }
    end(&o, moof);
    size_t at = o.n + 8;
    for (uint32_t i = 0; i < t->count && !o.full; i++) {
        if (!t->tracks[i].count) continue;
        put32(o.b + places[i], (uint32_t)at);
        at += t->tracks[i].data.n;
    }
    add32(&o, (uint32_t)all + 8);
    add(&o, "mdat", 4);
    if (all && !tape_write(t, &o)) t->broken = TRUE;
    for (uint32_t i = 0; i < t->count; i++) {
        Reel *r = &t->tracks[i];
        if (!t->broken && r->count && !tape_write(t, &r->data)) t->broken = TRUE;
        r->count = 0;
        r->data.n = 0;
    }
    free(o.b);
    return !t->broken;
}

Tape *tape_open(const wchar_t *path, uint32_t codec) {
    BOOL good = FALSE;
    Out o = {0};
    Span movie, ftyp;
    LARGE_INTEGER size;
    Movie m;
    uint8_t *b = NULL;
    Tape *t = calloc(1, sizeof *t);
    HANDLE f = open_clip(path);
    if (f != INVALID_HANDLE_VALUE && GetFileSizeEx(f, &size)) b = load_movie(f, (uint64_t)size.QuadPart, 16 << 20, &movie, &ftyp);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!t) goto done;
    t->f = INVALID_HANDLE_VALUE;
    t->codec = codec;
    if (!b || !read_movie(movie, &m) || m.count != m.all) goto done;
    add(&o, ftyp.p, ftyp.n);
    size_t moov = begin(&o, "moov"), box;
    add_header(&o, m.mvhd, 16, 24, 0);
    for (uint32_t i = 0; i < m.count; i++) {
        const Track *from = &m.tracks[i];
        Reel *r = &t->tracks[t->count++];
        *r = (Reel){.id = get32(from->tkhd.p + (from->tkhd.p[0] ? 20 : 12)), .scale = from->scale, .video = from->video};
        size_t trak = begin(&o, "trak");
        add_header(&o, from->tkhd, 20, 28, 0);
        size_t mdia = begin(&o, "mdia");
        add_header(&o, from->mdhd, 16, 24, 0);
        copy_box(&o, from->hdlr);
        size_t minf = begin(&o, "minf");
        Span rest = from->minf;
        uint8_t type[4];
        for (;;) {
            Span part = next_box(&rest, type);
            if (!part.p) break;
            if (memcmp(type, "stbl", 4)) copy_box(&o, part);
        }
        size_t stbl = begin(&o, "stbl");
        copy_box(&o, from->stsd);
        static const char *const empty[] = {"stts", "stsc", "stsz", "stco"};
        for (int k = 0; k < 4; k++) {
            box = begin(&o, empty[k]);
            add32(&o, 0);
            add32(&o, 0);
            if (k == 2) add32(&o, 0);
            end(&o, box);
        }
        end(&o, stbl);
        end(&o, minf);
        end(&o, mdia);
        end(&o, trak);
    }
    size_t mvex = begin(&o, "mvex");
    for (uint32_t i = 0; i < t->count; i++) {
        box = begin(&o, "trex");
        add32(&o, 0);
        add32(&o, t->tracks[i].id);
        add32(&o, 1);
        for (int k = 0; k < 3; k++) add32(&o, 0);
        end(&o, box);
    }
    end(&o, mvex);
    end(&o, moov);
    t->f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    good = t->f != INVALID_HANDLE_VALUE && tape_write(t, &o);
done:
    free(o.b);
    free(b);
    if (good) return t;
    if (t) {
        t->broken = TRUE;
        tape_close(t);
    }
    return NULL;
}

// In an MP4 each piece of H.264 and HEVC has its size in front instead of a mark, and the headers are kept elsewhere.
static void add_video(Out *o, const uint8_t *p, size_t n, uint32_t codec) {
    if (codec == 2) { // AV1 is stored as it is, without the delimiter between frames
        if (n >= 2 && (p[0] & 0x7a) == 0x12 && !p[1]) p += 2, n -= 2;
        add(o, p, n);
        return;
    }
    const uint8_t *end = p + n, *piece = NULL;
    for (const uint8_t *q = p;; q++) {
        q = q + 3 <= end ? memchr(q, 1, (size_t)(end - q)) : NULL; // the 1 of 0 0 1
        if (q && (q - p < 2 || q[-1] || q[-2])) continue;
        if (piece) {
            const uint8_t *stop = q ? q - 2 : end;
            while (stop > piece && !stop[-1]) stop--; // padding
            int type = codec ? piece[0] >> 1 & 63 : piece[0] & 31;
            if (stop > piece && !(codec ? type >= 32 && type <= 35 : type == 7 || type == 8 || type == 9)) {
                add32(o, (uint32_t)(stop - piece));
                add(o, piece, (size_t)(stop - piece));
            }
        }
        if (!q) return;
        piece = q + 1;
    }
}

BOOL tape_add(Tape *t, uint32_t track, const uint8_t *data, uint32_t size, int64_t from, int64_t to, BOOL key) {
    uint32_t i = 0;
    for (; i < t->count; i++) if (t->tracks[i].video ? !track : track && !--track) break; // 0 is the video
    if (i == t->count || t->broken) return FALSE;
    Reel *r = &t->tracks[i];
    // One fragment for each group of frames, so it is as good to seek in as a clip.
    if (r->video && key && r->count && !tape_flush(t)) return FALSE;
    if (r->count == r->room) {
        r->room = r->room * 2 + 256;
        Small *bigger = realloc(r->samples, r->room * sizeof *bigger);
        if (!bigger) return !(t->broken = TRUE);
        r->samples = bigger;
    }
    size_t before = r->data.n;
    if (r->video) add_video(&r->data, data, size, t->codec);
    else add(&r->data, data, size);
    if (r->data.full) return !(t->broken = TRUE);
    int64_t length = rescale(to, 10000000, r->scale) - rescale(from, 10000000, r->scale);
    r->samples[r->count++] = (Small){(uint32_t)max(length, 1), (uint32_t)(r->data.n - before), key || !r->video};
    return TRUE;
}

BOOL tape_close(Tape *t) {
    BOOL good = !t->broken && tape_flush(t);
    if (t->f != INVALID_HANDLE_VALUE) CloseHandle(t->f);
    for (uint32_t i = 0; i < t->count; i++) {
        free(t->tracks[i].samples);
        free(t->tracks[i].data.b);
    }
    free(t);
    return good;
}

// Writes a part of a clip into a new file. The answer is its size, or 0.
uint64_t cut_clip(const wchar_t *path, const wchar_t *to, const Cut *c) {
    wchar_t temporary[PATH + 32];
    _snwprintf_s(temporary, PATH + 32, _TRUNCATE, L"%s.unfinished.mp4", to);
    uint64_t size = 0;
    const char *problem = "The clip can't be read";
    HANDLE in = open_clip(path);
    Plan *plan = calloc(1, sizeof *plan);
    uint8_t *b = NULL;
    Span movie, ftyp;
    LARGE_INTEGER file;
    if (in == INVALID_HANDLE_VALUE || !plan || !GetFileSizeEx(in, &file)) goto done;
    b = load_movie(in, (uint64_t)file.QuadPart, 256 << 20, &movie, &ftyp);
    problem = "The clip can't be understood";
    if (!b || !read_movie(movie, &plan->m)) goto done;

    int64_t from = c->from, stop = c->to ? c->to : INT64_MAX;
    const Track *v = plan->m.video;
    stop = min(stop, v->empty + v->shown);
    if (from >= stop || v->edits > 1) goto done;
    Part *p = &plan->parts[plan->count++];
    uint32_t n;
    *p = (Part){.from = v, .in = &in, .volume = -1};
    p->all = load_samples(v, (uint64_t)file.QuadPart, &n);
    if (!p->all || !plan_video(p, n, &from, &stop)) goto done;
    for (uint32_t i = 0; i < plan->m.count; i++) {
        const Track *t = &plan->m.tracks[i];
        if (t->video) continue;
        p = &plan->parts[plan->count];
        *p = (Part){.from = t, .in = &in, .volume = -1};
        if (t->edits > 1) goto done;
        p->all = load_samples(t, (uint64_t)file.QuadPart, &n);
        if (p->all && plan_sound(p, n, from, stop)) plan->count++;
        else free(p->all), p->all = NULL;
    }
    // Damaged tables can name the same bytes again and again.
    if (!plan_chunks(plan) || plan->bytes > (uint64_t)file.QuadPart) goto done;

    size = write_plan(plan, ftyp, temporary, c, &problem);
    if (!size || (c->most && size > c->most)) goto done;
    if (job_cancel || !MoveFileExW(temporary, to, 0)) { // never over another clip
        size = 0;
        goto done;
    }
done:
    if (!size) logf_("%s (error %lu).", job_cancel ? "Cancelled" : problem, GetLastError());
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (!size) DeleteFileW(temporary);
    free_plan(plan);
    free(b);
    return size;
}

// ---- Joining ---------------------------------------------------------------------------------------------

typedef struct { // a clip that pieces come from
    const wchar_t *path;
    uint64_t size;
    uint8_t *b;
    Span ftyp;
    Movie m;
    Sample *all; // of the track that is being made
    uint32_t n;
} Source;

typedef struct {
    Source *of;
    int64_t from, to, at; // nanoseconds: in its clip, and where it begins in the new video
} Link;

typedef struct {
    Source *sources;
    HANDLE *files; // of the sources
    Link *links;
    uint32_t count, source_count;
} Chain;

static BOOL same_format(const Track *a, const Track *b) {
    return a && b && a->stsd.n == b->stsd.n && !memcmp(a->stsd.p, b->stsd.p, a->stsd.n);
}

// The track of a clip that continues a track of the first clip.
static const Track *partner(const Movie *m, const Track *t) {
    if (t->video) return m->video;
    if (t->stem < 0) return mix_of(m);
    for (uint32_t i = 0; i < m->count; i++) if (m->tracks[i].stem == t->stem) return &m->tracks[i];
    return NULL;
}

static BOOL chain_open(Chain *c, const BcProject *p) {
    c->count = p->count;
    c->sources = calloc(p->count, sizeof *c->sources);
    c->files = calloc(p->count, sizeof *c->files);
    c->links = calloc(p->count, sizeof *c->links);
    if (!c->sources || !c->files || !c->links) return FALSE;
    for (uint32_t i = 0; i < p->count; i++) {
        const BcPiece *piece = &p->pieces[i];
        uint32_t k = 0;
        while (k < c->source_count && lstrcmpiW(c->sources[k].path, piece->path)) k++;
        Source *s = &c->sources[k];
        c->links[i] = (Link){.of = s, .from = piece->from_ms * MS, .to = piece->to_ms * MS};
        if (k < c->source_count) continue;
        LARGE_INTEGER size;
        Span movie;
        s->path = piece->path;
        c->files[k] = open_clip(piece->path);
        c->source_count++;
        if (c->files[k] == INVALID_HANDLE_VALUE || !GetFileSizeEx(c->files[k], &size)) return FALSE;
        s->size = (uint64_t)size.QuadPart;
        s->b = load_movie(c->files[k], s->size, 256 << 20, &movie, &s->ftyp);
        if (!s->b || !read_movie(movie, &s->m) || s->m.video->edits > 1) return FALSE;
        if (!same_format(s->m.video, c->sources[0].m.video)) return FALSE;
        const Track *a = mix_of(&c->sources[0].m), *b = mix_of(&s->m);
        if ((a || b) && (!same_format(a, b) || a->scale != b->scale || b->edits > 1)) return FALSE;
    }
    return TRUE;
}

static void chain_forget_samples(Chain *c) {
    for (uint32_t i = 0; i < c->source_count; i++) {
        free(c->sources[i].all);
        c->sources[i].all = NULL;
    }
}

static void chain_close(Chain *c) {
    for (uint32_t i = 0; i < c->source_count; i++) {
        if (c->files[i] != INVALID_HANDLE_VALUE) CloseHandle(c->files[i]);
        free(c->sources[i].b);
    }
    if (c->sources) chain_forget_samples(c);
    free(c->sources);
    free(c->files);
    free(c->links);
}

static Sample *more_samples(Part *p, uint32_t *room, uint32_t n) {
    if (n > MOST_SAMPLES - p->count) return NULL;
    if (p->count + n > *room) {
        *room = min((p->count + n) * 2, MOST_SAMPLES);
        Sample *bigger = realloc(p->all, *room * sizeof *bigger);
        if (!bigger) return NULL;
        p->all = bigger;
    }
    return p->all + p->count;
}

static BOOL chain_video(Chain *c, Part *p) {
    uint32_t room = 0;
    int64_t at = 0;
    const Track *first = c->sources[0].m.video;
    for (uint32_t i = 0; i < c->count; i++) {
        Link *link = &c->links[i];
        Source *s = link->of;
        const Track *t = s->m.video;
        if (!s->all) s->all = load_samples(t, s->size, &s->n);
        if (!s->all) return FALSE;
        // Planning changes the times, and the next piece may be from the same clip.
        Part one = {.from = t, .all = malloc(s->n * sizeof(Sample))};
        if (!one.all) return FALSE;
        memcpy(one.all, s->all, s->n * sizeof(Sample));
        int64_t wanted = link->from;
        link->to = min(link->to, t->empty + t->shown);
        link->at = at;
        Sample *to = NULL;
        BOOL good = link->from < link->to && plan_video(&one, s->n, &link->from, &link->to);
        // Only the first may have hidden frames: every player would show them in the middle.
        if (good && i) good = one.begin == one.s[0].shift && llabs(link->from - wanted) <= 2 * MS;
        int64_t begin = one.begin, end = begin + rescale(link->to - link->from, NS, t->scale);
        uint64_t bytes = 0;
        for (uint32_t k = 0; good && k < one.count; k++) {
            int64_t shown = one.s[k].time - one.s[0].time + one.s[k].shift;
            good = (!i || shown >= begin) && (i + 1 == c->count || shown < end) && (bytes += one.s[k].size) <= s->size;
        }
        good = good && (to = more_samples(p, &room, one.count));
        if (good) {
            if (!i) p->begin = rescale(one.begin, t->scale, first->scale);
            int64_t base = p->begin + rescale(at, NS, first->scale) - rescale(one.begin, t->scale, first->scale);
            good = !i || base > to[-1].time;
            for (uint32_t k = 0; k < one.count; k++) {
                to[k] = one.s[k];
                to[k].time = base + rescale(one.s[k].time - one.s[0].time, t->scale, first->scale);
                to[k].shift = (int32_t)rescale(one.s[k].shift, t->scale, first->scale);
                to[k].file = (uint8_t)(s - c->sources);
            }
            p->count += one.count;
            p->last = max(rescale(one.last, t->scale, first->scale), 1);
            at += link->to - link->from;
        }
        free(one.all);
        if (!good) return FALSE;
    }
    p->s = p->all;
    p->shown = at;
    return TRUE;
}

// A frame of AAC lasts 21 ms and can't be divided. So each piece of sound follows the one before it without a gap, and starts
// with the frame that is nearest to the place where it belongs. It is never off by more than half a frame, also after many.
static BOOL chain_sound(Chain *c, Part *p, int64_t total) {
    uint32_t room = 0, scale = p->from->scale;
    int64_t end = 0, origin = 0; // in the scale of the track; what comes first in the new one
    for (uint32_t i = 0; i < c->count; i++) {
        const Link *link = &c->links[i];
        Source *s = link->of;
        const Track *t = partner(&s->m, p->from);
        if (!s->all) s->all = load_samples(t, s->size, &s->n);
        if (!s->all) return FALSE;
        int64_t at = rescale(link->at, NS, scale), from = to_media(t, link->from);
        int64_t stop = min(min(to_media(t, link->to), t->length), to_media(t, t->empty + t->shown));
        BOOL last = i + 1 == c->count;
        for (uint32_t k = 0; k < s->n; k++) {
            const Sample *x = &s->all[k];
            int64_t length = max(k + 1 < s->n ? x[1].time - x->time : t->length - x->time, 1);
            if (length > UINT32_MAX) return FALSE;
            if (x->time >= stop) break;
            int64_t time = at + x->time - from; // where it belongs in the new video
            if (i && p->count ? time + length / 2 < max(end, at - length) : time + length <= at) continue;
            if (!last && time + length / 2 > at + stop - from) break;
            if (!p->count) origin = end = time;
            if (time - end > length / 2) end = time; // the sound of this clip has a hole
            Sample *to = more_samples(p, &room, 1);
            if (!to) return FALSE;
            *to = *x;
            to->time = end - origin;
            to->file = (uint8_t)(s - c->sources);
            p->count++;
            end += length;
            p->last = length;
        }
    }
    p->s = p->all;
    p->begin = max(-origin, 0);
    p->empty = rescale(max(origin, 0), scale, NS);
    p->shown = min(rescale(end - max(origin, 0), scale, NS), total - p->empty);
    return TRUE;
}

// Can the tracks the mix was made of be kept? Only if all clips have the same ones with the same volumes.
static BOOL same_stems(const Chain *c) {
    const Movie *first = &c->sources[0].m;
    uint32_t stems = stems_of(first);
    if (!stems) return FALSE;
    for (uint32_t i = 1; i < c->source_count; i++) {
        const Movie *m = &c->sources[i].m;
        if (stems_of(m) != stems) return FALSE;
        for (uint32_t k = 0; k < first->count; k++) {
            const Track *a = &first->tracks[k], *b = partner(m, a);
            if (!a->video && (!same_format(a, b) || a->scale != b->scale || a->volume != b->volume || b->edits > 1)) return FALSE;
        }
    }
    return TRUE;
}

static BOOL plain(const BcProject *p) {
    if (!p->count || p->music[0]) return FALSE;
    for (uint32_t i = 0; i < p->count; i++) if (p->pieces[i].volume * p->clip_volume != 10000) return FALSE;
    for (uint32_t i = 0; i < p->effects_count; i++) if (p->effects[i].speed != 100 || p->effects[i].zoom > 1) return FALSE;
    return TRUE;
}

BOOL join_clips(const BcProject *p, const wchar_t *to) {
    if (!plain(p)) return FALSE;
    if (to && p->count == 1) {
        Cut c = {.from = p->pieces[0].from_ms * MS, .to = p->pieces[0].to_ms * MS, .to_percent = 100};
        return cut_clip(p->pieces[0].path, to, &c) != 0;
    }
    Chain c = {0};
    wchar_t temporary[PATH + 32] = L"";
    Plan *plan = calloc(1, sizeof *plan);
    BOOL good = FALSE;
    const char *problem = NULL; // none: it has to be encoded, which is no fault
    if (!plan || !chain_open(&c, p)) goto done;
    plan->m = c.sources[0].m;
    Part *video = &plan->parts[plan->count++];
    *video = (Part){.from = c.sources[0].m.video, .in = c.files, .volume = -1};
    if (!chain_video(&c, video)) goto done;
    good = !to;
    if (good) goto done;
    BOOL stems = same_stems(&c);
    const Movie *first = &c.sources[0].m;
    for (uint32_t i = 0; i < first->count; i++) {
        const Track *t = &first->tracks[i];
        if (t->video || (!stems && t != mix_of(first))) continue;
        Part *sound = &plan->parts[plan->count++];
        *sound = (Part){.from = t, .in = c.files, .volume = -1};
        chain_forget_samples(&c);
        if (!chain_sound(&c, sound, video->shown)) goto done;
        if (!sound->count) free(sound->all), plan->count--;
    }
    chain_forget_samples(&c);
    if (!plan_chunks(plan)) goto done;
    _snwprintf_s(temporary, PATH + 32, _TRUNCATE, L"%s.unfinished.mp4", to);
    Cut all = {.to_percent = 100};
    good = write_plan(plan, c.sources[0].ftyp, temporary, &all, &problem) && !job_cancel && MoveFileExW(temporary, to, 0);
    if (!good) problem = job_cancel ? "Cancelled" : "The new video can't be written";
done:
    if (!good && problem) logf_("%s (error %lu).", problem, GetLastError());
    chain_close(&c);
    if (!good && temporary[0]) DeleteFileW(temporary);
    free_plan(plan);
    return good;
}

// ---- Jobs ------------------------------------------------------------------------------------------------

typedef struct {
    wchar_t path[PATH], to[PATH];
    Cut cut;
    uint64_t max_bytes; // 0 has no limit
    BOOL framed, mixed;
    BcFrame frame;
    uint32_t levels[3]; // percent
} Work;

static BOOL make_copy(Work *w);
static BOOL remix(Work *w);

static BOOL do_work(void *data) {
    Work *w = data;
    BOOL good = w->mixed || GetFileAttributesW(w->to) == INVALID_FILE_ATTRIBUTES; // never over another clip
    if (!good) logf_("There is already a file with the name of the new clip.");
    else if (w->mixed) good = remix(w);
    else good = w->max_bytes || w->framed ? make_copy(w) : cut_clip(w->path, w->to, &w->cut) != 0;
    return good;
}

typedef struct { BOOL (*run)(void *data); void *data; } Job;

static DWORD WINAPI job_main(void *argument) {
    Job job = *(Job *)argument;
    free(argument);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    BOOL good = job.run(job.data);
    free(job.data);
    if (good) job_percent = 100;
    InterlockedExchange(&job_state, good ? BC_JOB_DONE : BC_JOB_FAILED);
    return 0;
}

BOOL run_job(BOOL (*run)(void *data), void *data) {
    static volatile LONG starting;
    if (InterlockedExchange(&starting, 1)) return free(data), FALSE;
    Job *job = NULL;
    BOOL good = job_state != BC_JOB_RUNNING && (job = malloc(sizeof *job));
    if (good) {
        *job = (Job){run, data};
        job_percent = job_cancel = 0;
        InterlockedExchange(&job_state, BC_JOB_RUNNING);
        HANDLE thread = CreateThread(NULL, 0, job_main, job, 0, NULL);
        if (thread) CloseHandle(thread);
        else {
            job_state = BC_JOB_NONE;
            good = FALSE;
        }
    }
    if (!good) {
        free(job);
        free(data);
    }
    InterlockedExchange(&starting, 0);
    return good;
}

static int32_t start_job(const char *path, uint32_t from_ms, uint32_t to_ms, uint64_t max_bytes, const BcFrame *frame, const uint32_t *levels, const char *to) {
    Work *w = NULL;
    BOOL good = job_state != BC_JOB_RUNNING && (!to_ms || to_ms > from_ms) && (w = calloc(1, sizeof *w));
    good = good && widen(path, w->path) && widen(to, w->to) && (levels || lstrcmpiW(w->path, w->to));
    if (good) {
        w->cut = (Cut){.from = from_ms * MS, .to = to_ms * MS, .to_percent = 100};
        w->max_bytes = max_bytes;
        w->framed = frame != NULL;
        if (frame) w->frame = *frame;
        w->mixed = levels != NULL;
        if (levels) memcpy(w->levels, levels, sizeof w->levels);
        return run_job(do_work, w);
    }
    free(w);
    return 0;
}

int32_t bc_cut(const char *path, uint32_t from_ms, uint32_t to_ms, const char *to) {
    return start_job(path, from_ms, to_ms, 0, NULL, NULL, to);
}

int32_t bc_shrink(const char *path, uint32_t from_ms, uint32_t to_ms, uint64_t max_bytes, const char *to) {
    return max_bytes ? start_job(path, from_ms, to_ms, max_bytes, NULL, NULL, to) : 0;
}

static BOOL inside(float at, float size) { return at >= -0.001f && size > 0.001f && at + size <= 1.001f; } // also FALSE for NaN

static BOOL layer_good(const BcLayer *l) {
    return inside(l->x, l->w) && inside(l->y, l->h) && inside(l->to_x, l->to_w) && inside(l->to_y, l->to_h);
}

int32_t bc_reframe(const char *path, uint32_t from_ms, uint32_t to_ms, const BcFrame *frame, const char *to) {
    if (!frame || frame->width < 64 || frame->height < 64 || frame->width > 4096 || frame->height > 4096) return 0;
    if ((frame->width | frame->height) & 1 || !frame->count || frame->count > 2 || (frame->blur && !layer_good(&frame->back))) return 0;
    for (uint32_t i = 0; i < frame->count; i++) if (!layer_good(&frame->layers[i])) return 0;
    return start_job(path, from_ms, to_ms, 0, frame, NULL, to);
}

int32_t bc_remix(const char *path, uint32_t game, uint32_t chat, uint32_t mic) {
    uint32_t levels[3] = {min(game, 200), min(chat, 200), min(mic, 200)};
    return start_job(path, 0, 0, 0, NULL, levels, path);
}

uint32_t bc_job(uint32_t *percent) {
    LONG state = job_state;
    if (percent) *percent = (uint32_t)job_percent;
    if (state > BC_JOB_RUNNING) InterlockedCompareExchange(&job_state, BC_JOB_NONE, state);
    return (uint32_t)state;
}

void bc_job_cancel(void) { job_cancel = 1; }

// ---- Copies that are encoded again ----------------------------------------------------------------------------------------

#define CODEC_ID(name) static const GUID ID_##name = {STATIC_CODECAPI_##name}
CODEC_ID(AVEncCommonRateControlMode);
CODEC_ID(AVEncCommonMeanBitRate);
CODEC_ID(AVEncCommonMaxBitRate);
CODEC_ID(AVEncMPVGOPSize);
CODEC_ID(AVEncMPVDefaultBPictureCount);
static const GUID ID_ICodecAPI = {0x901db4c7, 0x31ce, 0x41a2, {0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda}};

// The largest picture that still looks good at this bitrate.
Look choose_look(const BcClip *c, double bits) {
    static const uint32_t steps[][2] = {{1080, 60}, {900, 60}, {720, 60}, {720, 30}, {540, 30}, {480, 30}, {360, 30}, {240, 30}};
    Look l = {.sound_bits = bits < 900000 ? 96000 : 128000};
    l.video_bits = (uint32_t)min(max(bits - l.sound_bits, 100000), 16e6);
    // Shown with square pixels
    double wide = (double)c->width * c->shape_wide / c->shape_high, high = c->height;
    if (wide > 1920) {
        high *= 1920 / wide;
        wide = 1920;
    }
    uint32_t fps = min(max(c->fps, 1), 60);
    for (size_t i = 0; i < sizeof steps / sizeof *steps; i++) {
        double tall = min(high, steps[i][0]);
        l.height = max((uint32_t)(tall / 2 + 0.5) * 2, 64);
        l.width = max((uint32_t)(tall * wide / high / 2 + 0.5) * 2, 64);
        l.fps = steps[i][1] >= fps ? fps : fps > 30 ? (fps + 1) / 2 : fps;
        if (l.video_bits >= 0.04 * l.width * l.height * l.fps) break;
    }
    // More than this can't be seen.
    l.video_bits = (uint32_t)min(l.video_bits, 0.15 * l.width * l.height * l.fps);
    return l;
}

static Look frame_look(const BcClip *c, const BcFrame *f) {
    Look l = {f->width, f->height, min(max(c->fps, 1), 60), 0, 192000};
    // Every site encodes once more, so it gets a good one.
    l.video_bits = (uint32_t)min(max(0.13 * l.width * l.height * l.fps, 4e6), 40e6);
    return l;
}

HRESULT open_gpu(ID3D11Device **out_device, IMFDXGIDeviceManager **out) {
    HRESULT hr;
    int where = 0;
    UINT token;
    ID3D11Device *device = NULL;
    ID3D10Multithread *threads = NULL;
    IDXGIDevice *dxgi = NULL;
    TRY(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                          NULL, 0, D3D11_SDK_VERSION, &device, NULL, NULL));
    TRY(ID3D11Device_QueryInterface(device, &IID_ID3D10Multithread, (void **)&threads));
    ID3D10Multithread_SetMultithreadProtected(threads, TRUE);
    // The game goes first.
    if (SUCCEEDED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi))) IDXGIDevice_SetGPUThreadPriority(dxgi, -7);
    TRY(MFCreateDXGIDeviceManager(&token, out));
    TRY(IMFDXGIDeviceManager_ResetDevice(*out, (IUnknown *)device, token));
done:
    (void)where;
    RELEASE(dxgi);
    RELEASE(threads);
    *out_device = device; // the caller releases both, also after a failure
    return hr;
}

void set_look(IMFMediaType *type, const Look *l, const GUID *subtype) {
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, subtype);
    IMFMediaType_SetUINT64(type, &MF_MT_FRAME_SIZE, (uint64_t)l->width << 32 | l->height);
    IMFMediaType_SetUINT64(type, &MF_MT_FRAME_RATE, (uint64_t)l->fps << 32 | 1);
    IMFMediaType_SetUINT64(type, &MF_MT_PIXEL_ASPECT_RATIO, 1ull << 32 | 1);
    IMFMediaType_SetUINT32(type, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    IMFMediaType_SetUINT32(type, &MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    IMFMediaType_SetUINT32(type, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    IMFMediaType_SetUINT32(type, &MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    IMFMediaType_SetUINT32(type, &MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
}

HRESULT sound_type(const GUID *subtype, uint32_t rate, uint32_t bytes, IMFMediaType **out) {
    HRESULT hr = MFCreateMediaType(out);
    if (FAILED(hr)) return hr;
    IMFMediaType_SetGUID(*out, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(*out, &MF_MT_SUBTYPE, subtype);
    IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_NUM_CHANNELS, 2);
    IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_BLOCK_ALIGNMENT, IsEqualGUID(subtype, &MFAudioFormat_PCM) ? 4 : 1);
    return IMFMediaType_SetUINT32(*out, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bytes);
}

// The sink writer can run the encoder itself, but with one on the graphics card it loses four events each time (seen with
// NVIDIA; the card's encoder alone loses nothing). So this one is run here, and the writer gets finished H.264. The driver of
// Intel still loses three handles for each encoder, and one for each shader of montage.c.

HRESULT media_on(void) {
    // Stays on until the app ends: work queues are lost if it is switched off while anything is still at work.
    static volatile LONG on;
    if (on) return S_OK;
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (SUCCEEDED(hr) && InterlockedExchange(&on, 1)) MFShutdown(); // another job was faster
    return hr;
}

static void wish(ICodecAPI *codec, const GUID *key, ULONG value) {
    VARIANT v = {.vt = VT_UI4, .ulVal = value};
    ICodecAPI_SetValue(codec, key, &v); // brands support different settings, so a refused one is skipped
}

static HRESULT coder_take(Coder *c) {
    MFT_OUTPUT_DATA_BUFFER out = {0};
    DWORD status = 0;
    HRESULT hr = IMFTransform_ProcessOutput(c->transform, 0, 1, &out, &status);
    RELEASE(out.pEvents);
    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        IMFMediaType *type = NULL;
        hr = IMFTransform_GetOutputAvailableType(c->transform, 0, 0, &type);
        if (SUCCEEDED(hr)) hr = IMFTransform_SetOutputType(c->transform, 0, type, 0);
        RELEASE(type);
        return hr;
    }
    if (SUCCEEDED(hr) && out.pSample && !c->closing) hr = IMFSinkWriter_WriteSample(c->writer, c->stream, out.pSample);
    RELEASE(out.pSample);
    return hr;
}

// Tells when the encoder has an event. Asking it again and again is too slow, and GetEvent would wait forever for a broken
// driver. It can ring after the coder is closed, so it lives on its own.
typedef struct Bell { IMFAsyncCallback callback; volatile LONG count; HANDLE rings; IMFAsyncResult *result; } Bell;

static HRESULT STDMETHODCALLTYPE bell_query(IMFAsyncCallback *s, REFIID id, void **out) {
    BOOL known = IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &IID_IMFAsyncCallback);
    *out = known ? s : NULL;
    if (known) IMFAsyncCallback_AddRef(s);
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE bell_add(IMFAsyncCallback *s) { return (ULONG)InterlockedIncrement(&((Bell *)s)->count); }
static ULONG STDMETHODCALLTYPE bell_release(IMFAsyncCallback *s) {
    Bell *b = (Bell *)s;
    LONG left = InterlockedDecrement(&b->count);
    if (left) return (ULONG)left;
    RELEASE(b->result);
    CloseHandle(b->rings);
    free(b);
    return 0;
}
static HRESULT STDMETHODCALLTYPE bell_where(IMFAsyncCallback *s, DWORD *flags, DWORD *queue) { (void)s; (void)flags; (void)queue; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE bell_ring(IMFAsyncCallback *s, IMFAsyncResult *result) {
    Bell *b = (Bell *)s;
    IMFAsyncResult_AddRef(result);
    b->result = result; // the last one was taken before the next was asked for
    SetEvent(b->rings);
    return S_OK;
}

static Bell *bell_new(void) {
    static IMFAsyncCallbackVtbl table = {bell_query, bell_add, bell_release, bell_where, bell_ring};
    Bell *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    *b = (Bell){.callback = {&table}, .count = 1, .rings = CreateEventW(NULL, FALSE, FALSE, NULL)};
    if (b->rings) return b;
    free(b);
    return NULL;
}

// Writes what is finished. Waits until the encoder wants another picture, or until it has given everything back.
static HRESULT coder_wait(Coder *c, BOOL all) {
    for (int64_t deadline = now() + (c->closing ? 2 : 10) * SECOND;;) {
        IMFMediaEvent *event = NULL;
        MediaEventType type = MEUnknown;
        HRESULT hr = S_OK, status = S_OK;
        if (!c->asked) hr = IMFMediaEventGenerator_BeginGetEvent(c->events, &c->bell->callback, NULL);
        if (FAILED(hr)) return hr;
        c->asked = TRUE;
        BOOL enough = all ? c->drained : c->wanted > 0;
        if (WaitForSingleObject(c->bell->rings, enough ? 0 : 20) != WAIT_OBJECT_0) {
            if (enough) return S_OK;
            if ((job_cancel || c->quit) && !c->closing) return E_ABORT;
            if (now() > deadline) return MF_E_HW_MFT_FAILED_START_STREAMING; // a broken driver may never answer
            continue;
        }
        c->asked = FALSE;
        hr = IMFMediaEventGenerator_EndGetEvent(c->events, c->bell->result, &event);
        RELEASE(c->bell->result);
        if (FAILED(hr)) return hr;
        IMFMediaEvent_GetType(event, &type);
        IMFMediaEvent_GetStatus(event, &status);
        RELEASE(event);
        if (FAILED(status)) return status;
        if (type == METransformNeedInput) c->wanted++;
        if (type == METransformDrainComplete) c->drained = TRUE;
        if (type == METransformHaveOutput) hr = coder_take(c);
        if (FAILED(hr)) return hr;
    }
}

static DWORD WINAPI coder_main(void *p) {
    Coder *c = p;
    HRESULT hr = S_OK, com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    for (;;) {
        IMFSample *sample = NULL;
        AcquireSRWLockExclusive(&c->lock);
        while (!c->queued && !c->over && !c->quit) SleepConditionVariableSRW(&c->changed, &c->lock, INFINITE, 0);
        if (c->queued && !c->quit) {
            sample = c->queue[0];
            memmove(c->queue, c->queue + 1, (size_t)--c->queued * sizeof *c->queue);
        }
        ReleaseSRWLockExclusive(&c->lock);
        WakeAllConditionVariable(&c->changed);
        if (!sample) break;
        hr = coder_wait(c, FALSE);
        if (SUCCEEDED(hr)) hr = IMFTransform_ProcessInput(c->transform, 0, sample, 0);
        c->wanted--;
        RELEASE(sample);
        if (FAILED(hr)) break;
    }
    if (c->quit) hr = E_ABORT;
    if (SUCCEEDED(hr)) hr = IMFTransform_ProcessMessage(c->transform, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    if (SUCCEEDED(hr)) hr = IMFTransform_ProcessMessage(c->transform, MFT_MESSAGE_COMMAND_DRAIN, 0);
    if (SUCCEEDED(hr)) hr = coder_wait(c, TRUE);
    AcquireSRWLockExclusive(&c->lock);
    c->state = hr;
    ReleaseSRWLockExclusive(&c->lock);
    WakeAllConditionVariable(&c->changed);
    if (SUCCEEDED(com)) CoUninitialize();
    return 0;
}

static void coder_join(Coder *c, BOOL quit) {
    if (!c->thread) return;
    AcquireSRWLockExclusive(&c->lock);
    c->over = TRUE;
    c->quit = quit;
    ReleaseSRWLockExclusive(&c->lock);
    WakeAllConditionVariable(&c->changed);
    WaitForSingleObject(c->thread, INFINITE);
    CloseHandle(c->thread);
    c->thread = NULL;
}

void coder_close(Coder *c) {
    coder_join(c, TRUE);
    for (int i = 0; i < c->queued; i++) RELEASE(c->queue[i]);
    if (c->running) {
        // An encoder that is closed while it still works on its own threads can crash the app.
        c->closing = TRUE;
        if (!c->drained) {
            IMFTransform_ProcessMessage(c->transform, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            IMFTransform_ProcessMessage(c->transform, MFT_MESSAGE_COMMAND_DRAIN, 0);
            coder_wait(c, TRUE);
        }
        IMFTransform_ProcessMessage(c->transform, MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        Sleep(50); // the driver says it is done a moment before its thread has left the encoder
    }
    if (c->activate) IMFActivate_ShutdownObject(c->activate);
    RELEASE(c->events);
    RELEASE(c->transform);
    RELEASE(c->activate);
    if (c->bell) IMFAsyncCallback_Release(&c->bell->callback);
    *c = (Coder){0};
}

// The encoder of the graphics card that owns the device.
static HRESULT coder_open_gpu(Coder *c, ID3D11Device *device, IMFDXGIDeviceManager *manager, const Look *l, IMFMediaType *input, IMFMediaType *output) {
    HRESULT hr;
    int where = 0;
    IDXGIDevice *dxgi = NULL;
    IDXGIAdapter *adapter = NULL;
    IMFAttributes *attributes = NULL;
    IMFActivate **found = NULL;
    UINT32 count = 0;
    ICodecAPI *codec = NULL;
    IMFMediaType *finished = NULL;
    DXGI_ADAPTER_DESC d;
    TRY(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi));
    TRY(IDXGIDevice_GetAdapter(dxgi, &adapter));
    TRY(IDXGIAdapter_GetDesc(adapter, &d));
    TRY(MFCreateAttributes(&attributes, 1));
    IMFAttributes_SetBlob(attributes, &MFT_ENUM_ADAPTER_LUID, (const UINT8 *)&d.AdapterLuid, sizeof d.AdapterLuid);
    MFT_REGISTER_TYPE_INFO in = {MFMediaType_Video, MFVideoFormat_NV12}, out = {MFMediaType_Video, MFVideoFormat_H264};
    TRY(MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, attributes, &found, &count));
    if (!count) TRY(MF_E_TOPO_CODEC_NOT_FOUND);
    c->activate = found[0];
    found[0] = NULL;
    TRY(IMFActivate_ActivateObject(c->activate, &IID_IMFTransform, (void **)&c->transform));
    RELEASE(attributes);
    TRY(IMFTransform_GetAttributes(c->transform, &attributes));
    TRY(IMFAttributes_SetUINT32(attributes, &MF_TRANSFORM_ASYNC_UNLOCK, 1));
    TRY(IMFTransform_ProcessMessage(c->transform, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)manager));
    if (SUCCEEDED(IMFTransform_QueryInterface(c->transform, &ID_ICodecAPI, (void **)&codec))) {
        wish(codec, &ID_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_PeakConstrainedVBR);
        wish(codec, &ID_AVEncCommonMeanBitRate, l->video_bits);
        wish(codec, &ID_AVEncCommonMaxBitRate, l->video_bits * 2);
        wish(codec, &ID_AVEncMPVGOPSize, l->fps * 4);
        wish(codec, &ID_AVEncMPVDefaultBPictureCount, 0);
    }
    TRY(IMFTransform_SetOutputType(c->transform, 0, output, 0));
    TRY(IMFTransform_SetInputType(c->transform, 0, input, 0));
    TRY(IMFTransform_QueryInterface(c->transform, &IID_IMFMediaEventGenerator, (void **)&c->events));
    c->bell = bell_new();
    if (!c->bell) TRY(E_OUTOFMEMORY);
    TRY(IMFTransform_ProcessMessage(c->transform, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    TRY(IMFTransform_ProcessMessage(c->transform, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
    c->running = TRUE;
    TRY(IMFTransform_GetOutputCurrentType(c->transform, 0, &finished)); // with the description of the stream in it
    TRY(IMFSinkWriter_AddStream(c->writer, finished, &c->stream));
    TRY(IMFSinkWriter_SetInputMediaType(c->writer, c->stream, finished, NULL));
    c->thread = CreateThread(NULL, 0, coder_main, c, 0, NULL);
    if (!c->thread) TRY(E_OUTOFMEMORY);
done:
    if (FAILED(hr)) logf_("The encoder of the graphics card can't be used, line %d: 0x%08lx", where, hr);
    for (UINT32 i = 0; i < count; i++) RELEASE(found[i]);
    CoTaskMemFree(found);
    RELEASE(finished);
    RELEASE(codec);
    RELEASE(attributes);
    RELEASE(adapter);
    RELEASE(dxgi);
    return hr;
}

HRESULT coder_open(Coder *c, IMFSinkWriter *writer, ID3D11Device *device, IMFDXGIDeviceManager *manager, const Look *l, IMFMediaType *input) {
    HRESULT hr;
    int where = 0;
    IMFMediaType *output = NULL;
    IMFAttributes *options = NULL;
    *c = (Coder){.writer = writer};
    TRY(MFCreateMediaType(&output));
    set_look(output, l, &MFVideoFormat_H264);
    IMFMediaType_SetUINT32(output, &MF_MT_AVG_BITRATE, l->video_bits);
    IMFMediaType_SetUINT32(output, &MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    if (device) TRY(coder_open_gpu(c, device, manager, l, input, output));
    else {
        TRY(IMFSinkWriter_AddStream(writer, output, &c->stream));
        TRY(MFCreateAttributes(&options, 5));
        IMFAttributes_SetUINT32(options, &ID_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_PeakConstrainedVBR);
        IMFAttributes_SetUINT32(options, &ID_AVEncCommonMeanBitRate, l->video_bits);
        IMFAttributes_SetUINT32(options, &ID_AVEncCommonMaxBitRate, l->video_bits * 2);
        IMFAttributes_SetUINT32(options, &ID_AVEncMPVGOPSize, l->fps * 4);
        IMFAttributes_SetUINT32(options, &ID_AVEncMPVDefaultBPictureCount, 0); // with them the picture came behind the sound
        TRY(IMFSinkWriter_SetInputMediaType(writer, c->stream, input, options));
    }
done:
    if (FAILED(hr)) logf_("No encoder, line %d: 0x%08lx", where, hr);
    RELEASE(options);
    RELEASE(output);
    return hr;
}

HRESULT coder_give(Coder *c, IMFSample *sample) {
    if (!c->transform) return IMFSinkWriter_WriteSample(c->writer, c->stream, sample);
    AcquireSRWLockExclusive(&c->lock);
    while (c->queued == ARRAYSIZE(c->queue) && SUCCEEDED(c->state)) SleepConditionVariableSRW(&c->changed, &c->lock, INFINITE, 0);
    HRESULT hr = c->state;
    if (SUCCEEDED(hr)) {
        IMFSample_AddRef(sample);
        c->queue[c->queued++] = sample;
    }
    ReleaseSRWLockExclusive(&c->lock);
    WakeAllConditionVariable(&c->changed);
    return hr;
}

// After the last picture: waits for what is still in the encoder.
HRESULT coder_end(Coder *c) {
    if (!c->transform) return S_OK;
    coder_join(c, FALSE);
    return c->state;
}

// Windows loses two handles each time MFCreateSourceReaderFromURL refuses a file, because that looks past a wrong ending of
// its name. Without that nothing is lost, so here the usual endings are tried one after another instead.
HRESULT open_reader(const wchar_t *path, IMFAttributes *options, IMFSourceReader **reader) {
    static const wchar_t *const names[] = {NULL, L"a.mp4", L"a.mp3", L"a.wav", L"a.wma", L"a.flac", L"a.aac"};
    IMFSourceResolver *resolver = NULL;
    IUnknown *source = NULL;
    HRESULT hr = MFCreateSourceResolver(&resolver);
    for (size_t i = 0; SUCCEEDED(hr) && !source && i < ARRAYSIZE(names); i++) {
        IMFByteStream *bytes = NULL;
        MF_OBJECT_TYPE type;
        hr = MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, path, &bytes);
        if (FAILED(hr)) break;
        HRESULT opened = IMFSourceResolver_CreateObjectFromByteStream(resolver, bytes, names[i] ? names[i] : path, MF_RESOLUTION_MEDIASOURCE, NULL, &type, &source);
        if (FAILED(opened)) IMFByteStream_Close(bytes);
        RELEASE(bytes);
    }
    if (SUCCEEDED(hr) && !source) hr = MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromMediaSource((IMFMediaSource *)source, options, reader);
    if (FAILED(hr) && source) IMFMediaSource_Shutdown((IMFMediaSource *)source);
    RELEASE(source);
    RELEASE(resolver);
    return hr;
}

// Makes the picture smaller and its pixels square. Media Foundation can scale too, but it keeps the shape of the recording
// and puts black bars around a 4:3 clip. With a frame it puts parts of the picture where that wants them.
enum { SMALLER = 5 }; // for the blur: a quarter of the size, an eighth, and so on
typedef struct {
    uint32_t from_width, from_height, stride, lines; // the picture, and the memory it lies in
    uint32_t width, height;
    ID3D11VideoDevice *device;
    ID3D11VideoContext *context;
    ID3D11VideoProcessorEnumerator *list;
    ID3D11VideoProcessor *processor;
    IMFVideoSampleAllocatorEx *textures;
    const BcFrame *frame; // or NULL
    ID3D11Texture2D *soft[SMALLER];
} Stretcher;

static LONG even(float at, uint32_t size) { return (LONG)(min(max(at, 0.0f), 1.0f) * (float)size / 2 + 0.5f) * 2; }

// Color has half the size, so everything is at even places.
static RECT part_of(float x, float y, float w, float h, uint32_t width, uint32_t height) {
    width &= ~1u;
    height &= ~1u;
    RECT r = {even(x, width), even(y, height), even(x + w, width), even(y + h, height)};
    r.left = min(r.left, (LONG)width - 2);
    r.top = min(r.top, (LONG)height - 2);
    r.right = max(r.right, r.left + 2);
    r.bottom = max(r.bottom, r.top + 2);
    return r;
}

static uint32_t smaller(uint32_t size, int step) { return max(size >> (step + 2), 16) & ~1u; }

static void stretcher_close(Stretcher *s) {
    if (s->textures) IMFVideoSampleAllocatorEx_UninitializeSampleAllocator(s->textures);
    RELEASE(s->textures);
    for (int i = 0; i < SMALLER; i++) RELEASE(s->soft[i]);
    RELEASE(s->processor);
    RELEASE(s->list);
    RELEASE(s->context);
    RELEASE(s->device);
}

static HRESULT stretcher_open_gpu(Stretcher *s, ID3D11Device *device, IMFDXGIDeviceManager *manager, IMFMediaType *type) {
    HRESULT hr;
    int where = 0;
    IMFAttributes *wants = NULL;
    ID3D11DeviceContext *context = NULL;
    TRY(ID3D11Device_QueryInterface(device, &IID_ID3D11VideoDevice, (void **)&s->device));
    ID3D11Device_GetImmediateContext(device, &context);
    TRY(ID3D11DeviceContext_QueryInterface(context, &IID_ID3D11VideoContext, (void **)&s->context));
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc = {
        .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, .InputFrameRate = {60, 1}, .InputWidth = s->stride,
        .InputHeight = s->lines, .OutputFrameRate = {60, 1}, .OutputWidth = s->width, .OutputHeight = s->height,
        .Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
    TRY(ID3D11VideoDevice_CreateVideoProcessorEnumerator(s->device, &desc, &s->list));
    TRY(ID3D11VideoDevice_CreateVideoProcessor(s->device, s->list, 0, &s->processor));
    ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(s->context, s->processor, 0, FALSE);
    // The same on both sides, so colors are left alone.
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE color = {.YCbCr_Matrix = 1, .Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235};
    ID3D11VideoContext_VideoProcessorSetStreamColorSpace(s->context, s->processor, 0, &color);
    ID3D11VideoContext_VideoProcessorSetOutputColorSpace(s->context, s->processor, &color);

    for (int i = 0; i < SMALLER && s->frame && s->frame->blur; i++) {
        D3D11_TEXTURE2D_DESC d = {.Width = smaller(s->width, i), .Height = smaller(s->height, i), .MipLevels = 1, .ArraySize = 1,
                                  .Format = DXGI_FORMAT_NV12, .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_RENDER_TARGET};
        TRY(ID3D11Device_CreateTexture2D(device, &d, NULL, &s->soft[i]));
    }

    TRY(MFCreateVideoSampleAllocatorEx(&IID_IMFVideoSampleAllocatorEx, (void **)&s->textures));
    TRY(IMFVideoSampleAllocatorEx_SetDirectXManager(s->textures, (IUnknown *)manager));
    TRY(MFCreateAttributes(&wants, 1));
    IMFAttributes_SetUINT32(wants, &MF_SA_D3D11_BINDFLAGS, D3D11_BIND_RENDER_TARGET);
    TRY(IMFVideoSampleAllocatorEx_InitializeSampleAllocatorEx(s->textures, 4, 32, wants, type));
done:
    if (FAILED(hr)) logf_("Scaling on the GPU failed at line %d: 0x%08lx", where, hr);
    RELEASE(wants);
    RELEASE(context);
    return hr;
}

// The decoder may tell its size only now, and it is often larger than the picture: 1088 lines for 1080.
static HRESULT stretcher_open(Stretcher *s, const BcClip *clip, IMFSourceReader *reader, DWORD stream, ID3D11Device *device,
                              IMFDXGIDeviceManager *manager, IMFMediaType *to) {
    IMFMediaType *type = NULL;
    UINT64 size = 0;
    UINT32 stride = 0;
    HRESULT hr = IMFSourceReader_GetCurrentMediaType(reader, stream, &type);
    if (SUCCEEDED(hr)) hr = IMFMediaType_GetUINT64(type, &MF_MT_FRAME_SIZE, &size);
    if (FAILED(hr)) goto done;
    s->stride = (uint32_t)(size >> 32);
    s->lines = (uint32_t)size;
    if (!device && SUCCEEDED(IMFMediaType_GetUINT32(type, &MF_MT_DEFAULT_STRIDE, &stride)) && stride >= s->stride && stride < 65536) s->stride = stride;
    s->from_width = min(clip->width, (uint32_t)(size >> 32));
    s->from_height = min(clip->height, s->lines);
    if (s->from_width < 2 || s->from_height < 2) hr = MF_E_INVALIDMEDIATYPE;
    else if (device) hr = stretcher_open_gpu(s, device, manager, to);
done:
    RELEASE(type);
    return hr;
}

// Draws a part of one texture into a part of another and leaves the rest of that alone.
static HRESULT draw_part(Stretcher *s, ID3D11Texture2D *from, UINT from_slice, RECT a, ID3D11Texture2D *to, UINT to_slice, RECT b) {
    HRESULT hr;
    int where = 0;
    ID3D11VideoProcessorInputView *in = NULL;
    ID3D11VideoProcessorOutputView *view = NULL;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC in_desc = {.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D, .Texture2D = {.ArraySlice = from_slice}};
    TRY(ID3D11VideoDevice_CreateVideoProcessorInputView(s->device, (ID3D11Resource *)from, s->list, &in_desc, &in));
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC out_desc = {.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
    if (to_slice) {
        out_desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2DARRAY;
        out_desc.Texture2DArray.FirstArraySlice = to_slice;
        out_desc.Texture2DArray.ArraySize = 1;
    }
    TRY(ID3D11VideoDevice_CreateVideoProcessorOutputView(s->device, (ID3D11Resource *)to, s->list, &out_desc, &view));
    ID3D11VideoContext_VideoProcessorSetStreamSourceRect(s->context, s->processor, 0, TRUE, &a);
    ID3D11VideoContext_VideoProcessorSetStreamDestRect(s->context, s->processor, 0, TRUE, &b);
    ID3D11VideoContext_VideoProcessorSetOutputTargetRect(s->context, s->processor, TRUE, &b);
    D3D11_VIDEO_PROCESSOR_STREAM stream = {.Enable = TRUE, .pInputSurface = in};
    TRY(ID3D11VideoContext_VideoProcessorBlt(s->context, s->processor, view, 0, 1, &stream));
done:
    if (FAILED(hr)) logf_("Drawing on the GPU failed at line %d: 0x%08lx", where, hr);
    RELEASE(view);
    RELEASE(in);
    return hr;
}

static HRESULT draw_frame(Stretcher *s, ID3D11Texture2D *from, UINT from_slice, ID3D11Texture2D *to, UINT to_slice) {
    HRESULT hr;
    int where = 0;
    const BcFrame *f = s->frame;
    RECT whole = {0, 0, (LONG)s->width, (LONG)s->height};
    if (!f) return draw_part(s, from, from_slice, (RECT){0, 0, (LONG)s->from_width, (LONG)s->from_height}, to, to_slice, whole);
    if (f->blur) {
        // Made small and large again step by step, each of which softens it. That costs next to nothing.
        RECT size[SMALLER];
        for (int i = 0; i < SMALLER; i++) size[i] = (RECT){0, 0, (LONG)smaller(s->width, i), (LONG)smaller(s->height, i)};
        TRY(draw_part(s, from, from_slice, part_of(f->back.x, f->back.y, f->back.w, f->back.h, s->from_width, s->from_height), s->soft[0], 0, size[0]));
        for (int i = 1; i < SMALLER; i++) TRY(draw_part(s, s->soft[i - 1], 0, size[i - 1], s->soft[i], 0, size[i]));
        for (int i = SMALLER - 1; i > 0; i--) TRY(draw_part(s, s->soft[i], 0, size[i], s->soft[i - 1], 0, size[i - 1]));
        TRY(draw_part(s, s->soft[0], 0, size[0], to, to_slice, whole));
    }
    for (uint32_t i = 0; i < f->count; i++) {
        const BcLayer *l = &f->layers[i];
        TRY(draw_part(s, from, from_slice, part_of(l->x, l->y, l->w, l->h, s->from_width, s->from_height), to, to_slice,
                      part_of(l->to_x, l->to_y, l->to_w, l->to_h, s->width, s->height)));
    }
    hr = S_OK;
done:
    (void)where;
    return hr;
}

static HRESULT stretch_gpu(Stretcher *s, IMFDXGIBuffer *from, IMFSample **out) {
    HRESULT hr;
    int where = 0;
    IMFMediaBuffer *buffer = NULL;
    IMFDXGIBuffer *to = NULL;
    ID3D11Texture2D *source = NULL, *target = NULL;
    UINT slice = 0, to_slice = 0;
    // The encoder gives textures back when it is done with them.
    for (int i = 0; i < 1000; i++) {
        hr = IMFVideoSampleAllocatorEx_AllocateSample(s->textures, out);
        if (hr != MF_E_SAMPLEALLOCATOR_EMPTY || job_cancel) break;
        Sleep(5);
    }
    TRY(hr);
    TRY(IMFDXGIBuffer_GetResource(from, &IID_ID3D11Texture2D, (void **)&source));
    TRY(IMFDXGIBuffer_GetSubresourceIndex(from, &slice));
    TRY(IMFSample_GetBufferByIndex(*out, 0, &buffer));
    TRY(IMFMediaBuffer_QueryInterface(buffer, &IID_IMFDXGIBuffer, (void **)&to));
    TRY(IMFDXGIBuffer_GetResource(to, &IID_ID3D11Texture2D, (void **)&target));
    TRY(IMFDXGIBuffer_GetSubresourceIndex(to, &to_slice));
    TRY(draw_frame(s, source, slice, target, to_slice));
    DWORD size = 0;
    if (SUCCEEDED(IMFMediaBuffer_GetMaxLength(buffer, &size))) IMFMediaBuffer_SetCurrentLength(buffer, size);
done:
    (void)where;
    RELEASE(target);
    RELEASE(source);
    RELEASE(to);
    RELEASE(buffer);
    if (FAILED(hr)) RELEASE(*out);
    return hr;
}

typedef struct { uint8_t *p; uint32_t stride; } Plane;

// Draws the part `a` of one plane into the part `b` of another. Where the picture gets smaller, each new pixel is the average of
// the old ones it covers; where it gets larger, it is mixed from its four neighbors. `parts` values lie next to each other: one
// for brightness, two for color.
static void stretch_plane(Plane from, RECT a, Plane to, RECT b, uint32_t parts) {
    uint32_t from_w = (uint32_t)(a.right - a.left), from_h = (uint32_t)(a.bottom - a.top);
    uint32_t w = (uint32_t)(b.right - b.left), h = (uint32_t)(b.bottom - b.top);
    const uint8_t *in = from.p + (size_t)a.top * from.stride + (size_t)a.left * parts;
    BOOL larger = w > from_w || h > from_h;
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *out = to.p + ((size_t)b.top + y) * to.stride + (size_t)b.left * parts;
        uint32_t y0 = y * from_h / h, y1 = max((y + 1) * from_h / h, y0 + 1);
        // The middle of the new pixel in the old picture, in 256ths.
        int64_t v = min(max(((int64_t)y * 2 + 1) * from_h * 128 / h - 128, 0), (int64_t)(from_h - 1) * 256);
        uint32_t v0 = (uint32_t)(v >> 8), v1 = min(v0 + 1, from_h - 1), fv = (uint32_t)v & 255;
        for (uint32_t x = 0; x < w; x++) {
            if (larger) {
                int64_t u = min(max(((int64_t)x * 2 + 1) * from_w * 128 / w - 128, 0), (int64_t)(from_w - 1) * 256);
                uint32_t u0 = (uint32_t)(u >> 8), u1 = min(u0 + 1, from_w - 1), fu = (uint32_t)u & 255;
                const uint8_t *top = in + (size_t)v0 * from.stride, *low = in + (size_t)v1 * from.stride;
                for (uint32_t part = 0; part < parts; part++) {
                    uint32_t one = top[u0 * parts + part] * (256 - fu) + top[u1 * parts + part] * fu;
                    uint32_t two = low[u0 * parts + part] * (256 - fu) + low[u1 * parts + part] * fu;
                    *out++ = (uint8_t)((one * (256 - fv) + two * fv + 32768) >> 16);
                }
                continue;
            }
            uint32_t x0 = x * from_w / w, x1 = max((x + 1) * from_w / w, x0 + 1);
            for (uint32_t part = 0; part < parts; part++) {
                uint32_t sum = 0, n = (y1 - y0) * (x1 - x0);
                for (uint32_t j = y0; j < y1; j++)
                    for (uint32_t i = x0; i < x1; i++) sum += in[(size_t)j * from.stride + i * parts + part];
                *out++ = (uint8_t)((sum + n / 2) / n);
            }
        }
    }
}

typedef struct { uint8_t *p; uint32_t stride, lines; } Nv12;

static void stretch_nv12(Nv12 from, RECT a, Nv12 to, RECT b) {
    stretch_plane((Plane){from.p, from.stride}, a, (Plane){to.p, to.stride}, b, 1);
    RECT c = {a.left / 2, a.top / 2, a.right / 2, a.bottom / 2}, d = {b.left / 2, b.top / 2, b.right / 2, b.bottom / 2};
    stretch_plane((Plane){from.p + (size_t)from.stride * from.lines, from.stride}, c,
                  (Plane){to.p + (size_t)to.stride * to.lines, to.stride}, d, 2);
}

static BOOL draw_cpu(const Stretcher *s, uint8_t *from, uint8_t *to) {
    const BcFrame *f = s->frame;
    Nv12 in = {from, s->stride, s->lines}, out = {to, s->width, s->height};
    RECT whole = {0, 0, (LONG)s->width, (LONG)s->height};
    if (!f) {
        stretch_nv12(in, (RECT){0, 0, (LONG)s->from_width & ~1, (LONG)s->from_height & ~1}, out, whole);
        return TRUE;
    }
    if (f->blur) { // as on the GPU
        Nv12 soft[SMALLER] = {0};
        RECT size[SMALLER];
        BOOL good = TRUE;
        for (int i = 0; i < SMALLER; i++) {
            uint32_t w = smaller(s->width, i), h = smaller(s->height, i);
            size[i] = (RECT){0, 0, (LONG)w, (LONG)h};
            soft[i] = (Nv12){malloc((size_t)w * h * 3 / 2), w, h};
            good &= soft[i].p != NULL;
        }
        if (good) {
            stretch_nv12(in, part_of(f->back.x, f->back.y, f->back.w, f->back.h, s->from_width, s->from_height), soft[0], size[0]);
            for (int i = 1; i < SMALLER; i++) stretch_nv12(soft[i - 1], size[i - 1], soft[i], size[i]);
            for (int i = SMALLER - 1; i > 0; i--) stretch_nv12(soft[i], size[i], soft[i - 1], size[i - 1]);
            stretch_nv12(soft[0], size[0], out, whole);
        }
        for (int i = 0; i < SMALLER; i++) free(soft[i].p);
        if (!good) return FALSE;
    }
    for (uint32_t i = 0; i < f->count; i++) {
        const BcLayer *l = &f->layers[i];
        stretch_nv12(in, part_of(l->x, l->y, l->w, l->h, s->from_width, s->from_height), out,
                     part_of(l->to_x, l->to_y, l->to_w, l->to_h, s->width, s->height));
    }
    return TRUE;
}

static HRESULT stretch_cpu(Stretcher *s, IMFSample *from, IMFSample **out) {
    HRESULT hr;
    int where = 0;
    IMFMediaBuffer *source = NULL, *target = NULL;
    BYTE *a, *b;
    DWORD size, need = s->width * s->height * 3 / 2;
    TRY(IMFSample_ConvertToContiguousBuffer(from, &source));
    TRY(MFCreateMemoryBuffer(need, &target));
    TRY(IMFMediaBuffer_Lock(source, &a, NULL, &size));
    if (size < (uint64_t)s->stride * s->lines * 3 / 2) hr = MF_E_BUFFERTOOSMALL;
    else hr = IMFMediaBuffer_Lock(target, &b, NULL, NULL);
    if (SUCCEEDED(hr)) {
        if (!draw_cpu(s, a, b)) hr = E_OUTOFMEMORY;
        IMFMediaBuffer_Unlock(target);
        IMFMediaBuffer_SetCurrentLength(target, need);
    }
    IMFMediaBuffer_Unlock(source);
    TRY(hr);
    TRY(MFCreateSample(out));
    TRY(IMFSample_AddBuffer(*out, target));
done:
    (void)where;
    RELEASE(target);
    RELEASE(source);
    if (FAILED(hr)) RELEASE(*out);
    return hr;
}

static HRESULT stretch(Stretcher *s, IMFSample *from, IMFSample **out) {
    IMFMediaBuffer *buffer = NULL;
    IMFDXGIBuffer *gpu = NULL;
    HRESULT hr = IMFSample_GetBufferByIndex(from, 0, &buffer);
    if (FAILED(hr)) return hr;
    // Without a hardware decoder for this format the pictures come in normal memory.
    if (s->textures) IMFMediaBuffer_QueryInterface(buffer, &IID_IMFDXGIBuffer, (void **)&gpu);
    hr = gpu ? stretch_gpu(s, gpu, out) : stretch_cpu(s, from, out);
    RELEASE(gpu);
    RELEASE(buffer);
    return hr;
}

// Media Foundation has its own order of the tracks, so they are found by name.
DWORD bc_sound_stream(void *source_reader, int stem) {
    static const wchar_t *const names[] = {L"All", L"Game", L"Chat", L"Mic"};
    DWORD found = stem < 0 ? MF_SOURCE_READER_FIRST_AUDIO_STREAM : MF_SOURCE_READER_INVALID_STREAM_INDEX;
    for (DWORD i = 0; i < 16; i++) {
        BOOL on;
        PROPVARIANT name = {0};
        if (FAILED(IMFSourceReader_GetStreamSelection((IMFSourceReader *)source_reader, i, &on))) break;
        HRESULT hr = IMFSourceReader_GetPresentationAttribute((IMFSourceReader *)source_reader, i, &MF_SD_STREAM_NAME, &name);
        BOOL same = SUCCEEDED(hr) && name.vt == VT_LPWSTR && !lstrcmpW(name.pwszVal, names[stem + 1]);
        PropVariantClear(&name);
        if (same) return i;
    }
    return found;
}

// What the source reader gives is on the time line of the samples; the edit list has to be added.
typedef struct { int64_t from, to, video_start, sound_start; BOOL sound; } Range; // 100 ns

static HRESULT encode(const wchar_t *path, const wchar_t *to, const BcClip *clip, const Range *range, const Look *look, const BcFrame *frame, BOOL gpu, int percent_from, int percent_to) {
    enum { V = 0, A = 1 };
    DWORD stream_of[] = {MF_SOURCE_READER_FIRST_VIDEO_STREAM, MF_SOURCE_READER_FIRST_AUDIO_STREAM};
    HRESULT hr;
    int where = 0;
    ID3D11Device *device = NULL;
    IMFDXGIDeviceManager *manager = NULL;
    Stretcher stretcher = {0};
    Coder coder = {0};
    IMFAttributes *options = NULL;
    IMFSourceReader *reader = NULL;
    IMFSinkWriter *writer = NULL;
    IMFMediaType *type = NULL, *input = NULL, *scaled = NULL;
    IMFSample *sample = NULL, *waiting = NULL, *stretched = NULL;
    IMFMediaBuffer *buffer = NULL, *cut_buffer = NULL;
    DWORD out[2] = {0};
    if (gpu) TRY(open_gpu(&device, &manager));

    TRY(MFCreateAttributes(&options, 4));
    IMFAttributes_SetUINT32(options, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, gpu);
    if (gpu) IMFAttributes_SetUnknown(options, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)manager);
    TRY(open_reader(path, options, &reader));
    RELEASE(options);
    TRY(IMFSourceReader_SetStreamSelection(reader, MF_SOURCE_READER_ALL_STREAMS, FALSE));
    stream_of[A] = bc_sound_stream(reader, -1);

    TRY(MFCreateAttributes(&options, 4));
    IMFAttributes_SetUINT32(options, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, gpu);
    if (gpu) IMFAttributes_SetUINT32(options, &MF_SINK_WRITER_DISABLE_THROTTLING, TRUE); // see coder_open
    TRY(MFCreateSinkWriterFromURL(to, NULL, options, &writer));
    RELEASE(options);

    TRY(IMFSourceReader_SetStreamSelection(reader, stream_of[V], TRUE));
    TRY(MFCreateMediaType(&type));
    IMFMediaType_SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    TRY(IMFSourceReader_SetCurrentMediaType(reader, stream_of[V], NULL, type));
    RELEASE(type);
    TRY(MFCreateMediaType(&input));
    set_look(input, look, &MFVideoFormat_NV12);
    stretcher.width = look->width;
    stretcher.height = look->height;
    stretcher.frame = frame;
    TRY(stretcher_open(&stretcher, clip, reader, stream_of[V], device, manager, input)); // device is NULL without the GPU
    TRY(coder_open(&coder, writer, device, manager, look, input));
    out[V] = coder.stream;
    scaled = input;
    input = NULL;

    uint32_t rate = RATE;
    if (range->sound) {
        TRY(IMFSourceReader_SetStreamSelection(reader, stream_of[A], TRUE));
        TRY(sound_type(&MFAudioFormat_PCM, RATE, RATE * 4, &type));
        hr = IMFSourceReader_SetCurrentMediaType(reader, stream_of[A], NULL, type);
        if (FAILED(hr)) { // 44.1 kHz
            RELEASE(type);
            rate = 44100;
            TRY(sound_type(&MFAudioFormat_PCM, rate, rate * 4, &type));
            TRY(IMFSourceReader_SetCurrentMediaType(reader, stream_of[A], NULL, type));
        }
        RELEASE(type);
        TRY(sound_type(&MFAudioFormat_PCM, rate, rate * 4, &input));
        TRY(sound_type(&MFAudioFormat_AAC, rate, look->sound_bits / 8, &type));
        TRY(IMFSinkWriter_AddStream(writer, type, &out[A]));
        TRY(IMFSinkWriter_SetInputMediaType(writer, out[A], input, NULL));
    }
    TRY(IMFSinkWriter_BeginWriting(writer));

    PROPVARIANT place = {.vt = VT_I8};
    place.hVal.QuadPart = max(range->from + range->video_start, 0);
    if (range->from) TRY(IMFSourceReader_SetCurrentPosition(reader, &GUID_NULL, &place));

    int64_t length = range->to - range->from, waiting_slot = -1, last_slot = -1, heard = 0;
    int64_t sound_frames = length * rate / SECOND;
    BOOL over[2] = {FALSE, !range->sound};
    while (!over[V] || !over[A]) {
        if (job_cancel) TRY(E_ABORT);
        DWORD flags = 0;
        LONGLONG time = 0;
        int kind = over[A] || (!over[V] && last_slot * SECOND / look->fps <= heard * SECOND / rate) ? V : A;
        // A stream that is over is just not read any more. To deselect it would make Media Foundation start the file again
        // at this place, which can fail so close to its end.
        TRY(IMFSourceReader_ReadSample(reader, stream_of[kind], 0, NULL, &flags, &time, &sample));
        if (flags & MF_SOURCE_READERF_ERROR) TRY(E_FAIL);
        BOOL last = (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0;
        if (kind == V) {
            time -= range->from + range->video_start;
            if (sample && time >= length) last = TRUE;
            // Every frame has its place on an even grid. The first place gets the last frame at or before the start.
            int64_t slot = time < 25000 ? 0 : (time * look->fps + SECOND / 4) / SECOND;
            BOOL take = sample && !last && (slot > waiting_slot || time < 25000);
            if (waiting && (last || (take && slot > waiting_slot))) {
                TRY(stretch(&stretcher, waiting, &stretched));
                IMFSample_SetSampleTime(stretched, waiting_slot * SECOND / look->fps);
                IMFSample_SetSampleDuration(stretched, ((last ? waiting_slot + 1 : slot) - waiting_slot) * SECOND / look->fps);
                TRY(coder_give(&coder, stretched));
                last_slot = waiting_slot;
                RELEASE(stretched);
                RELEASE(waiting);
            }
            if (take) {
                RELEASE(waiting);
                waiting = sample;
                sample = NULL;
                waiting_slot = slot;
            }
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) { // a new size in the middle: the old scaler is of no use
                Stretcher old = stretcher;
                stretcher = (Stretcher){.width = look->width, .height = look->height, .frame = frame};
                stretcher_close(&old);
                TRY(stretcher_open(&stretcher, clip, reader, stream_of[V], device, manager, scaled));
            }
            int percent = percent_from + (int)((percent_to - percent_from) * min(max(time, 0), length) / length);
            if (percent > job_percent) job_percent = percent;
        } else if (sample) {
            BYTE *from, *into;
            DWORD size;
            TRY(IMFSample_ConvertToContiguousBuffer(sample, &buffer));
            TRY(IMFMediaBuffer_Lock(buffer, &from, NULL, &size));
            int64_t at = ((time - range->from - range->sound_start) * rate + SECOND / 2) / SECOND, count = size / 4;
            // What is before the start is left out, what is missing becomes silence.
            int64_t skip = min(max(heard - at, 0), count), gap = max(at - heard, 0);
            count = min(count - skip, sound_frames - heard - gap);
            if (gap > rate * 60ll) count = 0;
            if (count > 0) {
                hr = MFCreateMemoryBuffer((DWORD)((gap + count) * 4), &cut_buffer);
                if (SUCCEEDED(hr)) hr = IMFMediaBuffer_Lock(cut_buffer, &into, NULL, NULL);
                if (SUCCEEDED(hr)) {
                    memset(into, 0, (size_t)gap * 4);
                    memcpy(into + gap * 4, from + skip * 4, (size_t)count * 4);
                    IMFMediaBuffer_Unlock(cut_buffer);
                    IMFMediaBuffer_SetCurrentLength(cut_buffer, (DWORD)((gap + count) * 4));
                }
            }
            IMFMediaBuffer_Unlock(buffer);
            if (FAILED(hr)) TRY(hr);
            RELEASE(buffer);
            RELEASE(sample);
            if (count > 0) {
                TRY(MFCreateSample(&sample));
                IMFSample_AddBuffer(sample, cut_buffer);
                IMFSample_SetSampleTime(sample, heard * SECOND / rate);
                heard += gap + count;
                IMFSample_SetSampleDuration(sample, (gap + count) * SECOND / rate);
                TRY(IMFSinkWriter_WriteSample(writer, out[A], sample));
                RELEASE(cut_buffer);
            }
            last |= heard >= sound_frames;
        }
        RELEASE(sample);
        if (last) {
            over[kind] = TRUE;
            if (kind == V) TRY(coder_end(&coder));
            TRY(IMFSinkWriter_NotifyEndOfSegment(writer, out[kind]));
        }
    }
    if (last_slot < 0) TRY(MF_E_INVALID_FILE_FORMAT);
    TRY(IMFSinkWriter_Finalize(writer));
done:
    if (FAILED(hr) && !job_cancel) logf_("Encoding a copy failed at line %d: 0x%08lx", where, hr);
    RELEASE(buffer);
    RELEASE(cut_buffer);
    RELEASE(sample);
    RELEASE(waiting);
    RELEASE(stretched);
    RELEASE(scaled);
    RELEASE(input);
    RELEASE(type);
    RELEASE(options);
    coder_close(&coder);
    RELEASE(writer);
    RELEASE(reader);
    stretcher_close(&stretcher);
    RELEASE(manager);
    RELEASE(device);
    return hr;
}

// Is every sample of a track in the file, and can it be one? The decoder for AAC never comes back from one that is far too large.
static BOOL all_there(const Track *t, uint64_t file) {
    uint32_t n = 0;
    Sample *all = load_samples(t, file, &n);
    BOOL good = all != NULL;
    for (uint32_t i = 0; good && !t->video && i < n; i++) good = all[i].size <= 65536 && (all[i].size <= 8192 || memcmp(t->stsd.p + 12, "mp4a", 4));
    free(all);
    return good;
}

// No sound track has a damaged table of AAC pieces. Other kinds can't hang, and an empty one has nothing to play.
static BOOL sounds_there(const Movie *m, uint64_t file) {
    for (uint32_t i = 0; i < m->count; i++) {
        const Track *t = &m->tracks[i];
        Span sizes = child(t->stbl, "stsz");
        if (t->video || memcmp(t->stsd.p + 12, "mp4a", 4) || (sizes.n >= 12 && !get32(sizes.p + 8))) continue;
        if (!all_there(t, file)) return FALSE;
    }
    return TRUE;
}

int32_t bc_sound_good(const char *path) {
    wchar_t name[PATH];
    if (!widen(path, name)) return 0;
    HANDLE f = open_clip(name);
    if (f == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER size;
    uint8_t head[12];
    Span movie;
    Movie *m = malloc(sizeof *m);
    BOOL good = FALSE;
    if (m && GetFileSizeEx(f, &size) && read_at(f, 0, head, sizeof head)) {
        uint8_t *b = load_movie(f, (uint64_t)size.QuadPart, 256 << 20, &movie, NULL);
        if (b) {
            read_movie(movie, m); // FALSE for music, because there is no video in it
            good = m->all && sounds_there(m, (uint64_t)size.QuadPart);
        } else {
            good = memcmp(head + 4, "ftyp", 4) != 0; // such as an MP3, which has no table
        }
        free(b);
    }
    CloseHandle(f);
    free(m);
    return good;
}

BOOL clip_info(const wchar_t *path, ClipInfo *out) {
    *out = (ClipInfo){0};
    HANDLE f = open_clip(path);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    LARGE_INTEGER size;
    Span movie;
    Movie *m = malloc(sizeof *m);
    uint8_t *b = m && GetFileSizeEx(f, &size) ? load_movie(f, (uint64_t)size.QuadPart, 256 << 20, &movie, NULL) : NULL;
    BOOL good = b && facts_of(f, &out->facts) && read_movie(movie, m) && m->video->edits <= 1;
    if (good) {
        out->video_start = (rescale(m->video->begin, m->video->scale, NS) - m->video->empty) / 100;
        out->length = (m->video->empty + m->video->shown) / 100;
        const Track *t = mix_of(m);
        out->sound = t != NULL;
        if (t) out->sound_start = (rescale(t->begin, t->scale, NS) - t->empty) / 100;
        out->whole = all_there(m->video, (uint64_t)size.QuadPart) && (!t || all_there(t, (uint64_t)size.QuadPart));
    }
    CloseHandle(f);
    free(b);
    free(m);
    return good;
}

static BOOL make_copy(Work *w) {
    const BcFrame *frame = w->framed ? &w->frame : NULL;
    ClipInfo info;
    BOOL good = clip_info(w->path, &info);
    BcClip clip = info.facts;
    Range range = {.video_start = info.video_start, .sound_start = info.sound_start, .sound = info.sound, .from = w->cut.from / 100};
    range.to = w->cut.to ? min(w->cut.to / 100, info.length) : info.length;
    if (!good || !info.whole || range.to <= range.from) {
        logf_("The clip can't be understood.");
        return FALSE;
    }

    wchar_t encoded[PATH + 32];
    _snwprintf_s(encoded, PATH + 32, _TRUNCATE, L"%s.encoding.unfinished.mp4", w->to);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    good = FALSE;
    if (SUCCEEDED(media_on())) {
        double seconds = (double)(range.to - range.from) / SECOND;
        double bits = 0.91 * // encoders came out up to 6% above what was asked
                       (double)w->max_bytes * 8 / seconds;
        BOOL gpu = CLIPS_GPU;
        for (int tries = 0; tries < 3 && !job_cancel; tries++) {
            // About 14 bytes in the tables for each frame, and 5 for each of the 47 pieces of sound a second
            Look look = frame ? frame_look(&clip, frame) : choose_look(&clip, bits - 5 * 47 * 8 - 14 * 8 * 60 - 40000 / seconds);
            int percent = tries ? 90 + tries * 3 : 0;
            HRESULT hr = encode(w->path, encoded, &clip, &range, &look, frame, gpu, percent, tries ? percent + 3 : 90);
            if (FAILED(hr) && gpu && !job_cancel) {
                logf_("Trying without the GPU.");
                gpu = FALSE;
                hr = encode(w->path, encoded, &clip, &range, &look, frame, gpu, percent, tries ? percent + 3 : 90);
            }
            if (FAILED(hr)) break;
            // Moves the movie box to the front.
            Cut last = {.most = w->max_bytes, .from_percent = job_percent, .to_percent = 100};
            uint64_t bytes = cut_clip(encoded, w->to, &last);
            if (!bytes) break;
            good = !w->max_bytes || bytes <= w->max_bytes;
            logf_("Copy: %ux%u at %u FPS, %.2f Mbps, %.2f MB%s", look.width, look.height, look.fps, look.video_bits / 1e6,
                  bytes / 1e6, good ? "" : " is too large");
            if (good) break;
            bits *= 0.97 * (double)w->max_bytes / (double)bytes;
        }
        DeleteFileW(encoded);
    }
    CoUninitialize();
    return good;
}

// ---- Mixing again -----------------------------------------------------------------------------------------

// Mixes the tracks of a clip into a sound file.
static HRESULT mix_tracks(const wchar_t *path, const int *stems, const uint32_t *levels, int count, double seconds, const wchar_t *to) {
    HRESULT hr;
    int where = 0;
    IMFSourceReader *reader = NULL;
    IMFSinkWriter *writer = NULL;
    IMFMediaType *type = NULL, *pcm = NULL;
    IMFSample *sample = NULL, *out = NULL;
    IMFMediaBuffer *buffer = NULL, *mixed = NULL;
    DWORD stream, streams[3];
    TRY(open_reader(path, NULL, &reader));
    TRY(IMFSourceReader_SetStreamSelection(reader, MF_SOURCE_READER_ALL_STREAMS, FALSE));
    TRY(sound_type(&MFAudioFormat_PCM, RATE, RATE * 4, &pcm));
    for (int i = 0; i < count; i++) {
        streams[i] = bc_sound_stream(reader, stems[i]);
        TRY(IMFSourceReader_SetStreamSelection(reader, streams[i], TRUE));
        TRY(IMFSourceReader_SetCurrentMediaType(reader, streams[i], NULL, pcm));
    }
    TRY(MFCreateSinkWriterFromURL(to, NULL, NULL, &writer));
    TRY(sound_type(&MFAudioFormat_AAC, RATE, 24000, &type));
    TRY(IMFSinkWriter_AddStream(writer, type, &stream));
    TRY(IMFSinkWriter_SetInputMediaType(writer, stream, pcm, NULL));
    TRY(IMFSinkWriter_BeginWriting(writer));

    int64_t written = 0;
    BOOL over = FALSE;
    while (!over) {
        if (job_cancel) TRY(E_ABORT);
        // All were written side by side, so a piece of one has the time and the length of that of the others.
        int *sum = NULL;
        DWORD samples = 0;
        for (int i = 0; i < count; i++) {
            DWORD flags = 0, size = 0;
            LONGLONG time;
            BYTE *from;
            do {
                hr = IMFSourceReader_ReadSample(reader, streams[i], 0, NULL, &flags, &time, &sample);
                if (SUCCEEDED(hr) && flags & MF_SOURCE_READERF_ERROR) hr = E_FAIL;
            } while (SUCCEEDED(hr) && !sample && !(flags & MF_SOURCE_READERF_ENDOFSTREAM));
            if (SUCCEEDED(hr) && sample) hr = IMFSample_ConvertToContiguousBuffer(sample, &buffer);
            if (SUCCEEDED(hr) && sample) hr = IMFMediaBuffer_Lock(buffer, &from, NULL, &size);
            if (SUCCEEDED(hr) && sample) {
                if (!sum) {
                    samples = size / 2;
                    sum = calloc(samples + 1, sizeof *sum);
                }
                for (DWORD k = 0; sum && k < min(samples, size / 2); k++) sum[k] += ((const int16_t *)from)[k] * (int)levels[i];
                IMFMediaBuffer_Unlock(buffer);
                if (!sum) hr = E_OUTOFMEMORY;
            }
            RELEASE(buffer);
            RELEASE(sample);
            if (FAILED(hr)) break;
        }
        over = !samples;
        if (SUCCEEDED(hr) && sum) {
            BYTE *into;
            hr = MFCreateMemoryBuffer(samples * 2, &mixed);
            if (SUCCEEDED(hr)) hr = IMFMediaBuffer_Lock(mixed, &into, NULL, NULL);
            if (SUCCEEDED(hr)) {
                for (DWORD k = 0; k < samples; k++) ((int16_t *)into)[k] = (int16_t)min(max(sum[k] / 100, -32768), 32767);
                IMFMediaBuffer_Unlock(mixed);
                IMFMediaBuffer_SetCurrentLength(mixed, samples * 2);
                hr = MFCreateSample(&out);
            }
            if (SUCCEEDED(hr)) {
                IMFSample_AddBuffer(out, mixed);
                IMFSample_SetSampleTime(out, written * SECOND / RATE);
                IMFSample_SetSampleDuration(out, (int64_t)(samples / 2) * SECOND / RATE);
                hr = IMFSinkWriter_WriteSample(writer, stream, out);
                written += samples / 2;
            }
            RELEASE(out);
            RELEASE(mixed);
        }
        free(sum);
        if (FAILED(hr)) TRY(hr);
        job_percent = (LONG)min(50.0, 50.0 * (double)written / RATE / max(seconds, 1.0));
    }
    TRY(IMFSinkWriter_Finalize(writer));
done:
    if (FAILED(hr) && !job_cancel) logf_("Mixing failed at line %d: 0x%08lx", where, hr);
    RELEASE(type);
    RELEASE(pcm);
    RELEASE(writer);
    RELEASE(reader);
    return hr;
}

// Puts a new mix in the place of the old one. The video and the tracks are copied as they are, so this can be done again
// and again, and nothing gets worse.
static BOOL remix(Work *w) {
    wchar_t sound[PATH + 40], whole[PATH + 40];
    _snwprintf_s(sound, PATH + 40, _TRUNCATE, L"%s.sound.unfinished.mp4", w->path);
    _snwprintf_s(whole, PATH + 40, _TRUNCATE, L"%s.mixed.unfinished.mp4", w->path);
    BOOL good = FALSE;
    const char *problem = "The clip can't be understood";
    HANDLE in = open_clip(w->path), from = INVALID_HANDLE_VALUE;
    Plan *plan = calloc(1, sizeof *plan);
    Movie *fresh = calloc(1, sizeof *fresh);
    uint8_t *b = NULL, *b2 = NULL;
    Span movie, movie2, ftyp;
    LARGE_INTEGER file, file2;
    FILETIME made, written;
    uint32_t levels[3], n;
    int stems[3], count = 0;
    const Track *mix = NULL;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    BOOL media = SUCCEEDED(media_on());
    if (in == INVALID_HANDLE_VALUE || !plan || !fresh || !media || !GetFileSizeEx(in, &file) || !GetFileTime(in, &made, NULL, &written)) goto done;
    b = load_movie(in, (uint64_t)file.QuadPart, 256 << 20, &movie, &ftyp);
    if (!b || !read_movie(movie, &plan->m) || !stems_of(&plan->m) || !sounds_there(&plan->m, (uint64_t)file.QuadPart)) goto done;
    for (uint32_t i = 0; i < plan->m.count; i++) {
        const Track *t = &plan->m.tracks[i];
        if (t->video) continue;
        if (t->stem < 0) { mix = t; continue; }
        stems[count] = t->stem;
        levels[count++] = w->levels[t->stem];
    }
    if (!mix || !count) goto done;
    if (FAILED(mix_tracks(w->path, stems, levels, count, (double)plan->m.video->shown / NS, sound))) goto done;
    from = open_clip(sound);
    if (from == INVALID_HANDLE_VALUE || !GetFileSizeEx(from, &file2)) goto done;
    b2 = load_movie(from, (uint64_t)file2.QuadPart, 256 << 20, &movie2, NULL);
    if (!b2) goto done;
    read_movie(movie2, fresh); // FALSE, because there is no video in it
    if (fresh->count != 1 || fresh->tracks[0].scale != mix->scale) goto done;
    plan->mix = *mix;
    plan->mix.stsd = fresh->tracks[0].stsd;
    plan->mix.length = fresh->tracks[0].length;
    plan->mix.stbl = fresh->tracks[0].stbl;
    for (uint32_t i = 0; i < plan->m.count; i++) {
        const Track *t = &plan->m.tracks[i];
        BOOL is_mix = t == mix;
        if (is_mix) t = &plan->mix;
        Part *p = &plan->parts[plan->count++];
        *p = (Part){.from = t, .in = is_mix ? &from : &in, .volume = t->stem < 0 ? -1 : (int)(w->levels[t->stem] * 256 / 100),
                    .empty = t->empty, .shown = t->shown, .begin = t->begin};
        p->all = p->s = load_samples(t, (uint64_t)(is_mix ? file2 : file).QuadPart, &n);
        if (!p->all || t->edits > 1) goto done;
        p->count = n;
        p->last = min(max(t->length - p->s[n - 1].time, 1), UINT32_MAX);
    }
    if (!plan_chunks(plan) || plan->bytes > (uint64_t)(file.QuadPart + file2.QuadPart)) goto done;
    Cut all = {.from_percent = 50, .to_percent = 100};
    if (!write_plan(plan, ftyp, whole, &all, &problem)) goto done;
    HANDLE f = CreateFileW(whole, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) goto done;
    SetFileTime(f, &made, NULL, &written); // it is still the clip of that day
    BOOL safe = FlushFileBuffers(f);       // a power cut must not take both
    CloseHandle(f);
    if (!safe) goto done;
    problem = "The clip is in use";
    CloseHandle(in);
    in = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 100 && !good; i++) { // a small picture of it may be in the making
        if (GetFileAttributesW(w->path) == INVALID_FILE_ATTRIBUTES) break; // deleted in the meantime
        good = MoveFileExW(whole, w->path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!good) Sleep(50);
    }
done:
    if (!good) logf_("%s (error %lu).", job_cancel ? "Cancelled" : problem, GetLastError());
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (from != INVALID_HANDLE_VALUE) CloseHandle(from);
    DeleteFileW(sound);
    if (!good) DeleteFileW(whole);
    free_plan(plan);
    free(fresh);
    free(b);
    free(b2);
    if (SUCCEEDED(com)) CoUninitialize();
    return good;
}

// ---- Files -----------------------------------------------------------------------------------------------

int32_t bc_copy_file(const char *path) {
    wchar_t name[PATH];
    if (!widen(path, name) || GetFileAttributesW(name) == INVALID_FILE_ATTRIBUTES) return 0;
    size_t length = (wcslen(name) + 1) * sizeof(wchar_t);
    // The list of files ends with an empty name.
    HGLOBAL drop = GlobalAlloc(GHND, sizeof(DROPFILES) + length + sizeof(wchar_t));
    HGLOBAL effect = GlobalAlloc(GHND, sizeof(DWORD));
    // Without a window of its own nobody owns the clipboard, and then Windows may refuse the data.
    HWND window = CreateWindowExW(0, L"STATIC", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    BOOL good = FALSE;
    if (drop && effect && window) {
        DROPFILES *d = GlobalLock(drop);
        *d = (DROPFILES){.pFiles = sizeof *d, .fWide = TRUE};
        memcpy(d + 1, name, length);
        GlobalUnlock(drop);
        *(DWORD *)GlobalLock(effect) = DROPEFFECT_COPY;
        GlobalUnlock(effect);
        BOOL open = FALSE;
        for (int i = 0; i < 10 && !(open = OpenClipboard(window)); i++) Sleep(20);
        if (open) {
            if (EmptyClipboard() && SetClipboardData(CF_HDROP, drop)) {
                drop = NULL; // Windows owns it now
                good = TRUE;
                if (SetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect"), effect)) effect = NULL;
            }
            CloseClipboard();
        }
    }
    if (window) DestroyWindow(window);
    if (drop) GlobalFree(drop);
    if (effect) GlobalFree(effect);
    return good;
}

// Windows deletes for good when a file can't go to the recycle bin. It tells before, and this says no.
typedef struct { IFileOperationProgressSink sink; BOOL recycled; } Guard;

static HRESULT STDMETHODCALLTYPE guard_query(IFileOperationProgressSink *s, REFIID id, void **out) {
    BOOL known = IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &IID_IFileOperationProgressSink);
    *out = known ? s : NULL;
    return known ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE guard_ref(IFileOperationProgressSink *s) { (void)s; return 1; } // lives on the stack
static HRESULT STDMETHODCALLTYPE guard_start(IFileOperationProgressSink *s) { (void)s; return S_OK; }
static HRESULT STDMETHODCALLTYPE guard_finish(IFileOperationProgressSink *s, HRESULT hr) { (void)s; (void)hr; return S_OK; }
static HRESULT STDMETHODCALLTYPE guard_pre_name(IFileOperationProgressSink *s, DWORD f, IShellItem *i, LPCWSTR n) { (void)s; (void)f; (void)i; (void)n; return S_OK; }
static HRESULT STDMETHODCALLTYPE guard_post_name(IFileOperationProgressSink *s, DWORD f, IShellItem *i, LPCWSTR n, HRESULT hr, IShellItem *c) { (void)s; (void)f; (void)i; (void)n; (void)hr; (void)c; return S_OK; }
static HRESULT STDMETHODCALLTYPE guard_pre_move(IFileOperationProgressSink *s, DWORD f, IShellItem *i, IShellItem *to, LPCWSTR n) { (void)s; (void)f; (void)i; (void)to; (void)n; return S_OK; }
static HRESULT STDMETHODCALLTYPE guard_post_move(IFileOperationProgressSink *s, DWORD f, IShellItem *i, IShellItem *to, LPCWSTR n, HRESULT hr, IShellItem *c) { (void)s; (void)f; (void)i; (void)to; (void)n; (void)hr; (void)c; return S_OK; }
static HRESULT STDMETHODCALLTYPE guard_pre_delete(IFileOperationProgressSink *s, DWORD flags, IShellItem *i) {
    (void)s; (void)i;
    return flags & TSF_DELETE_RECYCLE_IF_POSSIBLE ? S_OK : E_ABORT;
}
static HRESULT STDMETHODCALLTYPE guard_post_delete(IFileOperationProgressSink *s, DWORD f, IShellItem *i, HRESULT hr, IShellItem *bin) {
    (void)f; (void)i;
    if (SUCCEEDED(hr) && bin) ((Guard *)s)->recycled = TRUE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE guard_pre_new(IFileOperationProgressSink *s, DWORD f, IShellItem *to, LPCWSTR n) { (void)s; (void)f; (void)to; (void)n; return S_OK; }
static HRESULT STDMETHODCALLTYPE guard_post_new(IFileOperationProgressSink *s, DWORD f, IShellItem *to, LPCWSTR n, LPCWSTR t, DWORD a, HRESULT hr, IShellItem *i) { (void)s; (void)f; (void)to; (void)n; (void)t; (void)a; (void)hr; (void)i; return S_OK; }
static HRESULT STDMETHODCALLTYPE guard_update(IFileOperationProgressSink *s, UINT all, UINT done) { (void)s; (void)all; (void)done; return S_OK; }

static IFileOperationProgressSinkVtbl guard_table = {
    guard_query, guard_ref, guard_ref, guard_start, guard_finish, guard_pre_name, guard_post_name, guard_pre_move,
    guard_post_move, guard_pre_move, guard_post_move, guard_pre_delete, guard_post_delete, guard_pre_new, guard_post_new,
    guard_update, guard_start, guard_start, guard_start,
};

int32_t bc_recycle(const char *path) {
    wchar_t name[PATH];
    if (!widen(path, name)) return 0;
    HRESULT hr, com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    int where = 0;
    IFileOperation *operation = NULL;
    IShellItem *item = NULL;
    Guard guard = {{&guard_table}, FALSE};
    BOOL aborted = TRUE;
    TRY(CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_ALL, &IID_IFileOperation, (void **)&operation));
    TRY(IFileOperation_SetOperationFlags(operation, FOFX_RECYCLEONDELETE | FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT |
                                                        FOF_NOERRORUI | FOFX_EARLYFAILURE));
    TRY(SHCreateItemFromParsingName(name, NULL, &IID_IShellItem, (void **)&item));
    TRY(IFileOperation_DeleteItem(operation, item, &guard.sink));
    TRY(IFileOperation_PerformOperations(operation));
    TRY(IFileOperation_GetAnyOperationsAborted(operation, &aborted));
done:
    if (FAILED(hr) || aborted || !guard.recycled) logf_("The clip was not recycled, line %d: 0x%08lx", where, hr);
    RELEASE(item);
    RELEASE(operation);
    if (SUCCEEDED(com)) CoUninitialize();
    return SUCCEEDED(hr) && !aborted && guard.recycled;
}

int32_t bc_reveal(const char *path) {
    wchar_t name[PATH];
    if (!widen(path, name)) return 0;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    PIDLIST_ABSOLUTE item = NULL;
    HRESULT hr = SHParseDisplayName(name, NULL, &item, 0, NULL);
    if (SUCCEEDED(hr)) hr = SHOpenFolderAndSelectItems(item, 0, NULL, 0);
    CoTaskMemFree((void *)item);
    if (SUCCEEDED(com)) CoUninitialize();
    return SUCCEEDED(hr);
}
