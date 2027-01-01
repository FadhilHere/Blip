// Sound that was heard a while ago, packed without loss. The replay holds more than a minute of several sources, most of
// it quiet or smooth, so this halves the memory for next to no CPU.
// A block is packed on its own: each sample is guessed from the ones before it, and what the guess was wrong by is stored
// in groups, with just as many bits as the largest of the group needs.
#define WIN32_LEAN_AND_MEAN
#include <stdlib.h>
#include <string.h>
#include "internal.h"

enum { N = PAST_BLOCK, GROUP = 32, MOST = 64 + 2 * N * 20 / 8 }; // no guess is off by more than 20 bits
_Static_assert(N % GROUP == 0, "whole groups");

// Blocks follow each other in pieces of 64 KB, which is also where Windows puts them, so a block finds its piece.
#define PIECE 65536
typedef struct { uint32_t blocks, used; } Piece;

struct Past {
    uint32_t channels;
    int64_t count;
    Piece *filling;
    uint8_t *blocks[]; // NULL is silence
};

static void drop(Past *p, int64_t i) {
    if (!p->blocks[i]) return;
    Piece *piece = (Piece *)((uintptr_t)p->blocks[i] & ~(uintptr_t)(PIECE - 1));
    p->blocks[i] = NULL;
    if (--piece->blocks) return;
    if (piece == p->filling) piece->used = sizeof *piece; // empty again
    else VirtualFree(piece, 0, MEM_RELEASE);
}

Past *past_open(uint32_t channels, int64_t frames) {
    int64_t count = frames / N + 2;
    Past *p = calloc(1, sizeof *p + (size_t)count * sizeof *p->blocks);
    if (p) p->channels = channels, p->count = count;
    return p;
}

void past_clear(Past *p) {
    for (int64_t i = 0; i < p->count; i++) drop(p, i);
}

void past_close(Past *p) {
    if (!p) return;
    past_clear(p);
    if (p->filling) VirtualFree(p->filling, 0, MEM_RELEASE);
    free(p);
}

typedef struct { uint8_t *at; uint64_t bits; int count; } Bits; // in words of 32

static void put(Bits *b, uint32_t value, int width) {
    b->bits |= (uint64_t)value << b->count;
    b->count += width;
    if (b->count < 32) return;
    memcpy(b->at, &b->bits, 4);
    b->at += 4;
    b->bits >>= 32;
    b->count -= 32;
}

// Packs one channel: how to guess (0 nothing, 1 the last sample, 2 a line through the last two), a width for each group, then the groups.
static void pack(Bits *out, const int32_t *x) {
    uint8_t widths[3][N / GROUP];
    uint32_t sums[3] = {0};
    int32_t a = 0, b = 0; // the last one, and the one before
    for (int g = 0; g < N / GROUP; g++) {
        uint32_t any[3] = {0};
        for (int i = g * GROUP; i < (g + 1) * GROUP; i++) {
            int32_t e[3] = {x[i], x[i] - a, x[i] - 2 * a + b};
            b = a;
            a = x[i];
            for (int k = 0; k < 3; k++) any[k] |= (uint32_t)e[k] << 1 ^ (uint32_t)(e[k] >> 31); // small ones of either sign become small
        }
        for (int k = 0; k < 3; k++) sums[k] += widths[k][g] = any[k] ? (uint8_t)(32 - __builtin_clz(any[k])) : 0;
    }
    int how = sums[1] < sums[0] ? 1 : 0;
    if (sums[2] < sums[how]) how = 2;
    put(out, (uint32_t)how, 8);
    a = b = 0;
    for (int g = 0; g < N / GROUP; g++) {
        int width = widths[how][g];
        put(out, (uint32_t)width, 5);
        for (int i = g * GROUP; i < (g + 1) * GROUP; i++) {
            int32_t e = x[i] - (how == 0 ? 0 : how == 1 ? a : 2 * a - b);
            b = a;
            a = x[i];
            put(out, (uint32_t)e << 1 ^ (uint32_t)(e >> 31), width);
        }
    }
}

static uint32_t take(Bits *b, int width) {
    if (b->count < width) {
        uint32_t word;
        memcpy(&word, b->at, 4);
        b->at += 4;
        b->bits |= (uint64_t)word << b->count;
        b->count += 32;
    }
    uint32_t value = (uint32_t)(b->bits & ((1ull << width) - 1));
    b->bits >>= width;
    b->count -= width;
    return value;
}

static void unpack(Bits *in, int32_t *x) {
    int how = (int)take(in, 8);
    int32_t a = 0, b = 0;
    for (int g = 0; g < N / GROUP; g++) {
        int width = (int)take(in, 5);
        for (int i = g * GROUP; i < (g + 1) * GROUP; i++) {
            uint32_t v = take(in, width);
            int32_t e = (int32_t)(v >> 1) ^ -(int32_t)(v & 1);
            x[i] = e + (how == 0 ? 0 : how == 1 ? a : 2 * a - b);
            b = a;
            a = x[i];
        }
    }
}

void past_add(Past *p, int64_t block, const int16_t *s) {
    int64_t slot = block % p->count;
    drop(p, slot);
    BOOL any = FALSE;
    for (uint32_t i = 0; i < N * p->channels && !any; i++) any = s[i] != 0;
    if (!any) return;
    uint8_t packed[MOST];
    Bits out = {packed};
    int32_t x[2][N];
    for (int i = 0; i < N; i++) {
        if (p->channels == 1) {
            x[0][i] = s[i];
        } else { // both sides are much alike; the lost bit of the sum is that of the difference
            x[0][i] = (s[i * 2] + s[i * 2 + 1]) >> 1;
            x[1][i] = s[i * 2] - s[i * 2 + 1];
        }
    }
    for (uint32_t c = 0; c < p->channels; c++) pack(&out, x[c]);
    put(&out, 0, 31); // the last bits
    uint32_t size = (uint32_t)(out.at - packed);
    if (!p->filling || p->filling->used + size > PIECE) {
        Piece *piece = VirtualAlloc(NULL, PIECE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!piece) return; // a moment of silence
        if (p->filling && !p->filling->blocks) VirtualFree(p->filling, 0, MEM_RELEASE);
        piece->used = sizeof *piece;
        p->filling = piece;
    }
    p->blocks[slot] = (uint8_t *)p->filling + p->filling->used;
    memcpy(p->blocks[slot], packed, size);
    p->filling->used += size;
    p->filling->blocks++;
}

void past_get(const Past *p, int64_t block, int16_t *out) {
    const uint8_t *from = p->blocks[block % p->count];
    if (!from) {
        memset(out, 0, N * p->channels * sizeof *out);
        return;
    }
    Bits in = {(uint8_t *)from};
    int32_t x[2][N];
    for (uint32_t c = 0; c < p->channels; c++) unpack(&in, x[c]);
    for (int i = 0; i < N; i++) {
        if (p->channels == 1) {
            out[i] = (int16_t)x[0][i];
        } else {
            int32_t sum = x[0][i] * 2 + (x[1][i] & 1);
            out[i * 2] = (int16_t)((sum + x[1][i]) >> 1);
            out[i * 2 + 1] = (int16_t)((sum - x[1][i]) >> 1);
        }
    }
}
