// A video made of several clips: the editor describes it, the preview (ui_video.cpp) plays it and montage.c makes the file.
// Both follow the rules in this file, so what is seen is what comes out. C and C++.
#pragma once
#include <stdint.h>
#include <string.h>

enum { PROJECT_PATH = 1024, PROJECT_PIECES = 100, PROJECT_EFFECTS = 400 };

typedef struct BcEffect {     // within a piece, not overlapping others, in order
    uint32_t from_ms, to_ms;  // times of the clip, not of the finished video
    uint32_t speed;           // percent: 100, 50 or 25. The sound slows along and gets lower.
    float zoom, x, y;         // 1 is off. x and y are the middle of what is shown, from 0 to 1 of the picture as it is in the
                              // new video (after it is cut to its shape).
} BcEffect;

typedef struct BcPiece {
    wchar_t path[PROJECT_PATH];
    uint32_t from_ms, to_ms;  // of the clip
    uint32_t volume;          // percent, 0 to 200
    uint32_t first, count;    // its effects
} BcPiece;

typedef struct BcProject {
    BcPiece pieces[PROJECT_PIECES];
    BcEffect effects[PROJECT_EFFECTS];
    uint32_t count, effects_count;
    wchar_t music[PROJECT_PATH]; // or empty. Starts with the video, and is over when either of them is.
    uint32_t music_volume, clip_volume; // percent, 0 to 200. clip_volume multiplies the volume of every piece.
    uint32_t fade;            // the last PROJECT_FADE of the music get quieter
} BcProject;

#define PROJECT_MS 10000ll              // times below are in 100 ns
#define PROJECT_EASE (400 * PROJECT_MS) // into the zoom and out of it, in the time of the new video
#define PROJECT_FADE (2000 * PROJECT_MS)

typedef struct BcSpot {       // a moment of the new video
    uint32_t piece, speed;
    int64_t source;           // time in the clip of the piece
    int64_t left;             // of the new video until the speed, the zoom or the clip changes
    float zoom, x, y;         // now: eased, and x and y moved so that the part stays inside the picture
} BcSpot;

// The next stretch of a piece with one speed that starts at `from`: gives its end, and its effect or NULL.
static inline const BcEffect *project_stretch(const BcProject *p, const BcPiece *c, int64_t from, int64_t *to) {
    *to = c->to_ms * PROJECT_MS;
    for (uint32_t i = 0; i < c->count; i++) {
        const BcEffect *e = &p->effects[c->first + i];
        int64_t a = e->from_ms * PROJECT_MS, b = e->to_ms * PROJECT_MS;
        if (b <= from || b <= a) continue;
        if (a > from) { if (a < *to) *to = a; return nullptr; }
        if (b < *to) *to = b;
        return e;
    }
    return nullptr;
}

static inline uint32_t project_speed(const BcEffect *e) { return e && e->speed ? e->speed : 100; }

static inline int64_t project_piece_length(const BcProject *p, const BcPiece *c) {
    int64_t all = 0, at = c->from_ms * PROJECT_MS, end = c->to_ms * PROJECT_MS, to;
    while (at < end) {
        const BcEffect *e = project_stretch(p, c, at, &to);
        all += (to - at) * 100 / project_speed(e);
        at = to;
    }
    return all;
}

static inline int64_t project_length(const BcProject *p) {
    int64_t all = 0;
    for (uint32_t i = 0; i < p->count; i++) all += project_piece_length(p, &p->pieces[i]);
    return all;
}

// 0 when the time is past the end.
static inline int project_spot(const BcProject *p, int64_t time, BcSpot *out) {
    for (uint32_t i = 0; i < p->count; i++) {
        const BcPiece *c = &p->pieces[i];
        int64_t at = c->from_ms * PROJECT_MS, end = c->to_ms * PROJECT_MS, to;
        while (at < end) {
            const BcEffect *e = project_stretch(p, c, at, &to);
            uint32_t speed = project_speed(e);
            int64_t length = (to - at) * 100 / speed;
            if (time < length) {
                float k = 0, zoom = e && e->zoom > 1 ? e->zoom : 1, half;
                if (zoom > 1) {
                    int64_t near_end = time < length - time ? time : length - time;
                    k = (float)near_end / (float)PROJECT_EASE;
                    k = k > 1 ? 1 : k;
                    k = k * k * (3 - 2 * k);
                }
                out->piece = i;
                out->speed = speed;
                out->source = at + time * speed / 100;
                out->left = length - time;
                out->zoom = 1 + (zoom - 1) * k;
                half = 0.5f / out->zoom;
                out->x = !e ? 0.5f : e->x < half ? half : e->x > 1 - half ? 1 - half : e->x;
                out->y = !e ? 0.5f : e->y < half ? half : e->y > 1 - half ? 1 - half : e->y;
                return 1;
            }
            time -= length;
            at = to;
        }
    }
    return 0;
}

// How loud the music is at a time of the new video, from 0 to 1, without its volume. `end` is where it is over.
static inline float project_music(const BcProject *p, int64_t time, int64_t end) {
    int64_t left = end - time;
    return left <= 0 ? 0 : p->fade && left < PROJECT_FADE ? (float)left / (float)PROJECT_FADE : 1;
}

// How a clip lies in the new video. `clip` and `video` are width by height as shown. A tall or square video is filled and
// loses the sides of the clip; a wide one shows all of it, with black where it has another shape. Gives the part of the clip
// that is used and its place, both from 0 to 1, for a zoom at the middle x, y.
typedef struct BcPlace { float x, y, w, h, to_x, to_y, to_w, to_h; } BcPlace;
static inline BcPlace project_place(float clip, float video, float zoom, float x, float y) {
    BcPlace r = {0, 0, 1, 1, 0, 0, 1, 1};
    float side = 1 / zoom, left = x - side / 2, top = y - side / 2; // what is seen of the whole new picture
    float w = 1, h = 1, px = 0, py = 0;     // where the whole clip would be in it, without a zoom
    float ratio = clip / video;
    int fill = video < 1.2f;
    if (ratio > 1.01f || ratio < 0.99f) {
        if ((ratio > 1) == (fill != 0)) w = ratio; else h = 1 / ratio;
        px = (1 - w) / 2;
        py = (1 - h) / 2;
    }
    {
        float a = px > left ? px : left, b = px + w < left + side ? px + w : left + side;
        float c = py > top ? py : top, d = py + h < top + side ? py + h : top + side;
        if (b <= a || d <= c) { r.to_w = r.to_h = 0; return r; } // only black there
        r.x = (a - px) / w; r.w = (b - a) / w;
        r.y = (c - py) / h; r.h = (d - c) / h;
        r.to_x = (a - left) / side; r.to_w = (b - a) / side;
        r.to_y = (c - top) / side; r.to_h = (d - c) / side;
    }
    return r;
}
