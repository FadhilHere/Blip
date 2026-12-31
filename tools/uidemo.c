// Tries out native/ui.h with the clips in Videos\Blip, and measures it.
//   uidemo [flyout|window] [folder]     to use it by hand
//   uidemo bench [folder]               goes through everything by itself and prints numbers
// It opens a window, plays sound for some seconds and writes gallery.bmp, player.bmp and flyout.bmp to the current folder.
// With a library built with -DBU_TEST the window stays behind all others and never takes the keyboard.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../native/ui.h"

#define TEXT_COLOR 0xfff2eef5
#define DIM 0xff9a93a3
#define CARD 0xff1f1c24
#define ACCENT 0xfff43f5e

static char clips[300][600];
static uint32_t clip_count;
static BuInput in;
static float scroll;
static int open_clip = -1, focus, bench, dragging;
static uint32_t mode = BU_WINDOW;
static uint8_t field[256] = "Search \xf0\x9f\x8e\xae \xc3\xa9";
static size_t field_length;
static uint32_t drawn_pictures, missing_pictures;

static float text(float x, float y, float w, float h, const char *s, float size, uint32_t weight, uint32_t color, uint32_t flags) {
    return bu_text(x, y, w, h, (const uint8_t *)s, strlen(s), size, weight, color, flags);
}

static int over(float x, float y, float w, float h) { return in.x >= x && in.y >= y && in.x < x + w && in.y < y + h; }

static int button(uint32_t glyph, float x, float y, float w, float h) {
    int hot = over(x, y, w, h);
    if (hot) { bu_rect(x, y, w, h, 6, 0x22ffffff); bu_cursor(BU_HAND); }
    bu_icon(glyph, x + w / 2 - 8, y + h / 2 - 8, 16, TEXT_COLOR);
    return hot && in.pressed;
}

static void find_clips(const char *folder) {
    char at[600];
    WIN32_FIND_DATAA f;
    snprintf(at, sizeof at, "%s\\*.mp4", folder);
    HANDLE h = FindFirstFileA(at, &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do snprintf(clips[clip_count++], sizeof *clips, "%s\\%s", folder, f.cFileName);
    while (clip_count < 300 && FindNextFileA(h, &f));
    FindClose(h);
}

static void open_video(int i) {
    open_clip = i;
    if (i < 0) bu_video_close();
    else bu_video_open((uint8_t *)clips[i], strlen(clips[i]));
    bu_wake(0);
}

static void gallery(float top) {
    float height = in.height - top, gap = 14, left = 20;
    int columns = (int)((in.width - 2 * left + gap) / (230 + gap));
    if (columns < 1) columns = 1;
    float w = (in.width - 2 * left + gap) / columns - gap, picture = w * 9 / 16, card = picture + 44;
    float all = ((clip_count + columns - 1) / columns) * (card + gap);
    scroll -= in.wheel * 40;
    if (scroll > all - height) scroll = all - height;
    if (scroll < 0) scroll = 0;
    drawn_pictures = missing_pictures = 0;
    bu_push_clip(0, top, in.width, height, 0);
    for (uint32_t i = 0; i < clip_count; i++) {
        float x = left + (i % columns) * (w + gap), y = top - scroll + (i / columns) * (card + gap);
        if (y > in.height || y + card < top) continue;
        int hot = over(x, y, w, card) && in.y > top;
        bu_rect(x, y, w, card, 8, hot ? 0xff2a2631 : CARD);
        if (bu_thumb((uint8_t *)clips[i], strlen(clips[i]), 3000, x, y, w, picture, 8)) drawn_pictures++;
        else missing_pictures++;
        bu_border(x, y, w, card, 8, 1, hot ? 0x40ffffff : 0x14ffffff);
        char name[64];
        snprintf(name, sizeof name, "Clip %u with a name that is far too long for its card", i + 1);
        text(x + 10, y + picture, w - 20, 44, name, 13, 600, TEXT_COLOR, 0);
        if (hot) bu_cursor(BU_HAND);
        if (hot && in.pressed) { bu_pop_clip(); open_video((int)i); return; }
    }
    bu_pop_clip();
}

static void player(float top) {
    BuVideo v;
    bu_video_state(&v);
    float bottom = in.height - 110, w = in.width - 40;
    bu_video_draw(20, top, w, bottom - top - 10, 8);
    if (v.failed) text(20, top, w, bottom - top, "This clip cannot be played", 14, 400, DIM, BU_CENTER);
    if (button(v.playing ? 0xE769 : 0xE768, 20, bottom, 36, 36) || in.key == BU_KEY_SPACE) { bu_video_play(!v.playing); bu_wake(0); }
    char line[64];
    snprintf(line, sizeof line, "%u:%02u.%03u / %u:%02u", v.position_ms / 60000, v.position_ms / 1000 % 60, v.position_ms % 1000, v.duration_ms / 60000, v.duration_ms / 1000 % 60);
    text(64, bottom, 200, 36, line, 13, 400, TEXT_COLOR, 0);
    float x = 230, bar = in.width - 20 - x, part = v.duration_ms ? (float)v.position_ms / v.duration_ms : 0;
    if (over(x, bottom, bar, 36) && in.pressed) dragging = 1;
    if (!in.down) dragging = 0;
    if (dragging) {
        part = (in.x - x) / bar;
        part = part < 0 ? 0 : part > 1 ? 1 : part;
        if (v.duration_ms) bu_video_seek((uint32_t)(part * v.duration_ms));
    }
    bu_rect(x, bottom + 16, bar, 4, 2, 0x30ffffff);
    bu_rect(x, bottom + 16, bar * part, 4, 2, ACCENT);
    bu_circle(x + bar * part, bottom + 18, 7, 0xffffffff);
    float each = w / 10;
    for (int i = 0; i < 10; i++) bu_thumb((uint8_t *)clips[open_clip], strlen(clips[open_clip]), v.duration_ms / 10 * i, 20 + i * each, in.height - 64, each - 2, 48, 4);
    if (in.key == BU_KEY_ESC || in.key == BU_KEY_BACK) open_video(-1);
}

static void field_draw(float x, float y, float w) {
    int hot = over(x, y, w, 32);
    if (in.pressed) focus = hot;
    if (hot) bu_cursor(BU_TEXT);
    if (focus && in.key == BU_KEY_BACKSPACE && field_length) {
        while (--field_length && (field[field_length] & 0xc0) == 0x80) {}
    }
    if (focus && in.character && field_length + 4 < sizeof field) {
        wchar_t two[2] = {(wchar_t)in.character, 0};
        int n = 1;
        if (in.character > 0xffff) { two[0] = (wchar_t)(0xd7c0 + (in.character >> 10)); two[1] = (wchar_t)(0xdc00 | (in.character & 1023)); n = 2; }
        field_length += (size_t)WideCharToMultiByte(CP_UTF8, 0, two, n, (char *)field + field_length, 5, NULL, NULL);
    }
    bu_rect(x, y, w, 32, 6, CARD);
    bu_border(x, y, w, 32, 6, 1, focus ? ACCENT : 0x20ffffff);
    bu_text(x + 10, y, w - 20, 32, field, field_length, 13, 400, TEXT_COLOR, 0);
    if (focus) {
        bu_rect(x + 10 + bu_text_width(field, field_length, 13, 400), y + 8, 1, 16, 0, (in.time_ms / 500) & 1 ? 0 : TEXT_COLOR);
        bu_wake(500 - (uint32_t)(in.time_ms % 500));
    }
}

static void draw(void) {
    float bar = 44;
    if (mode == BU_WINDOW) bu_title(0, 0, in.width, bar);
    bu_logo(16, 11, 22, 0);
    text(48, 0, 80, bar, "Blip", 15, 600, TEXT_COLOR, 0);
    bu_hole(110, 0, 240, bar);
    field_draw(110, 6, 240);
    if (mode == BU_WINDOW) {
        bu_hole(in.width - 184, 0, 184, bar);
        if (button(0xE921, in.width - 138, 0, 46, bar - 8)) bu_minimize();
        if (button(in.maximized ? 0xE923 : 0xE922, in.width - 92, 0, 46, bar - 8)) bu_maximize();
        if (button(0xE8BB, in.width - 46, 0, 46, bar - 8)) PostMessageW(FindWindowW(L"BlipApp", NULL), WM_CLOSE, 0, 0);
    }
    if (button(0xE8A7, in.width - 184, 0, 46, bar - 8)) {
        mode = !mode;
        bu_mode(mode, mode == BU_WINDOW ? 1180 : 420, mode == BU_WINDOW ? 760 : 620);
    }
    if (open_clip >= 0) player(bar + 8);
    else gallery(bar + 8);
}

// ---- Numbers

static double now_ms(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return c.QuadPart * 1000.0 / f.QuadPart;
}

static double cpu_ms(void) {
    FILETIME a, b, k, u;
    GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
    return (((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime)) / 10000.0;
}

static double since_start(void) {
    FILETIME a, b, k, u, n;
    GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
    GetSystemTimePreciseAsFileTime(&n);
    return (((uint64_t)n.dwHighDateTime << 32 | n.dwLowDateTime) - ((uint64_t)a.dwHighDateTime << 32 | a.dwLowDateTime)) / 10000.0;
}

static void memory(const char *when) {
    PROCESS_MEMORY_COUNTERS_EX m = {sizeof m};
    DWORD handles = 0;
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m, sizeof m);
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    printf("%-34s private %6.1f MB  working set %6.1f MB  handles %lu\n", when, m.PrivateUsage / 1048576.0, m.WorkingSetSize / 1048576.0, handles);
}

static void picture(const char *name) { // of the own window, as a .bmp
    HWND h = FindWindowW(L"BlipApp", NULL);
    RECT r;
    GetWindowRect(h, &r);
    BITMAPINFO i = {{sizeof i.bmiHeader, r.right - r.left, r.bottom - r.top, 1, 32}};
    void *bits;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP b = CreateDIBSection(dc, &i, 0, &bits, NULL, 0);
    SelectObject(dc, b);
    PrintWindow(h, dc, 2 /* PW_RENDERFULLCONTENT */);
    GdiFlush();
    DWORD size = (DWORD)(i.bmiHeader.biWidth * i.bmiHeader.biHeight * 4);
    BITMAPFILEHEADER f = {0x4d42, 54 + size, 0, 0, 54};
    FILE *o = fopen(name, "wb");
    if (o) { fwrite(&f, 14, 1, o); fwrite(&i.bmiHeader, 40, 1, o); fwrite(bits, size, 1, o); fclose(o); }
    DeleteDC(dc);
    DeleteObject(b);
}

static double mark, mark_cpu;
static uint32_t mark_frames, frames, mark_moved, moved;
static void measure(void) { mark = now_ms(); mark_cpu = cpu_ms(); mark_frames = frames; mark_moved = moved; }
static void measured(const char *what) {
    double t = now_ms() - mark;
    printf("%-34s CPU %5.2f %% of one core, %4.1f frames/s over %.1f s\n", what, (cpu_ms() - mark_cpu) / t * 100, (frames - mark_frames) * 1000 / t, t / 1000);
}

static int step;
static double until;
static void next(double ms) { step++; until = now_ms() + ms; }

// One thing after the other. Returns 0 at the end.
static int bench_frame(void) {
    static double seek_at;
    static uint32_t seeks, texts;
    BuVideo v;
    HWND h = FindWindowW(L"BlipApp", NULL);
    bu_video_state(&v);
    switch (step) {
    case 0: printf("first frame                        %.0f ms after the process began\n", since_start()); memory("first frame"); measure(); next(8000); break;
    case 1:
        if (missing_pictures && now_ms() < until) return 1;
        printf("%u pictures                        %.0f ms\n", drawn_pictures, now_ms() - mark);
        memory("gallery");
        next(700); break;
    case 2: if (now_ms() < until) break; picture("gallery.bmp"); measure(); next(5000); break;
    case 3: if (now_ms() < until) break; measured("idle"); printf("  of these with a moved mouse        %u\n", moved - mark_moved); next(0); break;
    case 4:
        PostMessageW(h, WM_MOUSEWHEEL, (WPARAM)(-120 << 16), 0);
        if (scroll > 0 && frames % 8 == 0) next(0);
        else if (++texts > 200) next(0);
        break;
    case 5: scroll = 1e9f; next(4000); bu_wake(0); break;
    case 6: if (now_ms() < until && missing_pictures) return 1; memory("all of the gallery seen"); measure(); open_video(0); next(5000); break;
    case 7:
        if (!v.ready && !v.failed && now_ms() < until) return 1;
        printf("video opened                       %.0f ms, %.0fx%.0f, %u ms, failed %u\n", now_ms() - mark, v.width, v.height, v.duration_ms, v.failed);
        next(1500); break;
    case 8: if (now_ms() < until) break; memory("video paused, filmstrip"); picture("player.bmp"); measure(); bu_video_play(1); next(1000); break;
    case 9: if (now_ms() < until) break; measure(); mark = now_ms(); seek_at = v.position_ms; next(6000); break;
    case 10:
        if (now_ms() < until) break;
        measured("playing");
        printf("clock went                         %.0f ms\n", v.position_ms - seek_at);
        memory("playing");
        bu_video_play(0); seeks = 0; next(300); break;
    case 11: if (now_ms() < until) break; measure(); next(3000); break;
    case 12: // as with a slider that is moved fast
        bu_video_seek((uint32_t)((double)v.duration_ms * (0.5 + 0.45 * ((seeks % 120) / 60.0 - 1))));
        seeks++;
        bu_wake(0);
        if (now_ms() < until) return 1;
        measured("dragging the slider");
        next(0);
        break;
    case 13: open_video(-1); next(500); break;
    case 14: if (now_ms() < until) break; memory("video closed"); texts = 0; measure(); next(0); break;
    case 15: {
        for (int i = 0; i < 12; i++) {
            char line[80];
            snprintf(line, sizeof line, "Text %u that is new in each frame", texts * 12 + i);
            text(30, 60 + i * 20, 400, 20, line, 13 + i % 3, 400 + i % 2 * 200, TEXT_COLOR, i % 3);
        }
        if (texts == 300) memory("300 frames of new texts");
        bu_wake(0);
        if (++texts == 1500) { measured("1500 frames"); memory("after them"); next(0); }
        break;
    }
    case 16: mode = BU_FLYOUT; bu_mode(mode, 420, 620); next(1500); break;
    case 17: if (now_ms() < until) break; printf("flyout                             %.0fx%.0f, active %u\n", in.width, in.height, in.active); picture("flyout.bmp"); next(0); break;
    default: return 0;
    }
    double left = until - now_ms();
    bu_wake(left > 0 ? (uint32_t)left + 1 : 0);
    return 1;
}

int main(int argc, char **argv) {
    char folder[600];
    setvbuf(stdout, NULL, _IONBF, 0);
    snprintf(folder, sizeof folder, "%s\\Videos\\Blip", getenv("USERPROFILE"));
    bench = argc > 1 && !strcmp(argv[1], "bench");
    if (argc > 1 && !strcmp(argv[1], "flyout")) mode = BU_FLYOUT;
    if (argc > 2) snprintf(folder, sizeof folder, "%s", argv[2]);
    field_length = strlen((char *)field);
    find_clips(folder);
    if (!bu_open(mode, mode == BU_WINDOW ? 1180 : 420, mode == BU_WINDOW ? 760 : 620)) { puts("no window"); return 1; }
    int on = 1;
    float x = 0, y = 0;
    while (on && bu_begin(&in)) {
        if (in.x != x || in.y != y) moved++;
        x = in.x;
        y = in.y;
        draw();
        bu_end();
        frames++;
        if (bench) on = bench_frame();
    }
    bu_close();
    return 0;
}
