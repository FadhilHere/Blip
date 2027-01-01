// The shape a clip is shown in. A 4:3 game stretched over a 16:9 screen gives a stretched clip; MP4 can say that its
// pixels are not square, so players show it as 4:3 again. The video itself is not touched, so this is instant, loses
// nothing and can be undone.
#define WIN32_LEAN_AND_MEAN
#include <share.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

// The first box of a type (or any, if NULL) between two places, or 0. Place 0 is the movie box itself.
static size_t find(const uint8_t *b, size_t from, size_t to, const char *type) {
    while (from + 8 <= to) {
        uint32_t size = get32(b + from);
        if (size < 8 || size > to - from) return 0;
        if (!type || !memcmp(b + from + 4, type, 4)) return from;
        from += size;
    }
    return 0;
}

// Changes the movie box in memory, which has 16 bytes to spare. Returns its new size, or 0 if it is not understood.
static size_t reshape(uint8_t *b, size_t size, uint32_t wide, uint32_t high) {
    for (size_t trak = 8; (trak = find(b, trak, size, "trak")); trak += get32(b + trak)) {
        size_t path[8] = {0, trak}, depth = 2, at = trak;
        static const char *const names[] = {"mdia", "minf", "stbl", "stsd"};
        for (int i = 0; i < 4; i++) {
            at = find(b, at + 8, at + get32(b + at), names[i]);
            if (!at) break;
            path[depth++] = at;
        }
        if (!at) continue;
        size_t entry = at + 16, end = at + get32(b + at);
        if (entry + 86 > end || get32(b + entry) < 86 || get32(b + entry) > end - entry) continue;
        const char *codec = (const char *)b + entry + 4;
        if (memcmp(codec, "avc", 3) && memcmp(codec, "hvc", 3) && memcmp(codec, "hev", 3) && memcmp(codec, "av01", 4)) continue;
        path[depth++] = entry;
        end = entry + get32(b + entry);
        uint32_t w = get32(b + entry + 32) >> 16, h = get32(b + entry + 32) & 0xffff;
        size_t tkhd = find(b, trak + 8, trak + get32(b + trak), "tkhd");
        if (!w || !h || !tkhd || get32(b + tkhd) < 92) return 0;

        uint32_t x = 1, y = 1; // a pixel's width and height
        if (wide && high) {
            uint32_t p = x = wide * h, q = y = high * w;
            while (q) { uint32_t r = p % q; p = q; q = r; }
            x /= p;
            y /= p;
        }
        put32(b + tkhd + get32(b + tkhd) - 8, (uint32_t)(((uint64_t)w * x << 16) / y));
        put32(b + tkhd + get32(b + tkhd) - 4, h << 16);
        size_t pasp = find(b, entry + 86, end, "pasp");
        if (!pasp) {
            pasp = end;
            memmove(b + pasp + 16, b + pasp, size - pasp);
            put32(b + pasp, 16);
            memcpy(b + pasp + 4, "pasp", 4);
            for (size_t i = 0; i < depth; i++) put32(b + path[i], get32(b + path[i]) + 16);
            size += 16;
        }
        put32(b + pasp + 8, x);
        put32(b + pasp + 12, y);
        return size;
    }
    return 0;
}

// Names the sound tracks in memory, which has MARK bytes to spare for each. Only the first stays enabled, so players take
// that one, but editors show them all. Returns the new size, or 0.
#define MARK 32
static size_t mark(uint8_t *b, size_t size, const BcMark *marks, int count) {
    int i = 0;
    for (size_t trak = 8; i < count && (trak = find(b, trak, size, "trak")); trak += get32(b + trak)) {
        size_t end = trak + get32(b + trak), tkhd = find(b, trak + 8, end, "tkhd"), mdia = find(b, trak + 8, end, "mdia");
        size_t hdlr = mdia ? find(b, mdia + 8, mdia + get32(b + mdia), "hdlr") : 0;
        if (!tkhd || get32(b + tkhd) < 92 || !hdlr || get32(b + hdlr) < 24) return 0;
        if (memcmp(b + hdlr + 16, "soun", 4)) continue;
        uint8_t *volume = b + tkhd + get32(b + tkhd) - 48;
        b[tkhd + 11] = i ? b[tkhd + 11] & ~1 : b[tkhd + 11] | 1;
        volume[-2] = 0, volume[-1] = 1; // one of a group of which only one plays
        volume[0] = (uint8_t)(marks[i].volume >> 8), volume[1] = (uint8_t)marks[i].volume;
        uint32_t name = (uint32_t)strlen(marks[i].name), grown = 16 + name;
        if (grown > MARK) return 0;
        memmove(b + end + grown, b + end, size - end);
        put32(b + end, grown);
        memcpy(b + end + 4, "udta", 4);
        put32(b + end + 8, 8 + name);
        memcpy(b + end + 12, "name", 4);
        memcpy(b + end + 16, marks[i].name, name);
        put32(b + trak, get32(b + trak) + grown);
        put32(b, get32(b) + grown);
        size += grown;
        i++;
    }
    return i == count ? size : 0;
}

// Shows a clip as wide:high, or as it was recorded if they are 0.
BOOL set_shape(const wchar_t *path, uint32_t wide, uint32_t high) { return finish_clip(path, wide, high, NULL, 0); }

BOOL finish_clip(const wchar_t *path, uint32_t wide, uint32_t high, const BcMark *marks, int count) {
    FILE *f = _wfsopen(path, L"r+b", _SH_DENYWR);
    if (!f) return FALSE;
    uint8_t *b = NULL, head[16];
    BOOL good = FALSE;
    uint64_t at = 0, size = 0;
    for (;; at += size) {
        if (_fseeki64(f, (int64_t)at, SEEK_SET) || fread(head, 1, 16, f) < 16) goto done;
        size = get32(head);
        if (size == 1) size = (uint64_t)get32(head + 8) << 32 | get32(head + 12);
        if (size < 8) goto done;
        if (!memcmp(head + 4, "moov", 4)) break;
    }
    if (size > 256 << 20 || !(b = malloc((size_t)size + 16 + MARK * (size_t)count))) goto done;
    if (_fseeki64(f, (int64_t)at, SEEK_SET) || fread(b, 1, (size_t)size, f) != size) goto done;
    size_t changed = reshape(b, (size_t)size, wide, high);
    if (changed && count) changed = mark(b, changed, marks, count);
    if (!changed) goto done;
    if (changed == size) {
        good = !_fseeki64(f, (int64_t)at, SEEK_SET) && fwrite(b, 1, changed, f) == changed;
    } else {
        // It grew. A new one goes to the end and the old one becomes free space, so nothing else has to move.
        good = !_fseeki64(f, 0, SEEK_END) && fwrite(b, 1, changed, f) == changed && !fflush(f) &&
               !_fseeki64(f, (int64_t)at + 4, SEEK_SET) && fwrite("free", 1, 4, f) == 4;
    }
done:
    free(b);
    if (fclose(f)) good = FALSE;
    return good;
}

int32_t bc_shape(const char *path, uint32_t wide, uint32_t high) {
    wchar_t name[1024];
    return MultiByteToWideChar(CP_UTF8, 0, path, -1, name, 1024) && set_shape(name, wide, high);
}
