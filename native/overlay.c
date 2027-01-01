// The small sign over the game: ready, saving, saved, failed. An ordinary click-through window that Windows leaves out
// of every capture. It never touches the game, and it is only drawn when it changes.
#define WIN32_LEAN_AND_MEAN
#include <math.h>
#include "internal.h"
#include <shellapi.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif

#define LOOK 1 // timers
#define BACK 2

static HWND window;
static int state = BC_SIGN_OFF, drawn = -1;
static RECT shown_on;
static volatile LONG rec;       // a red dot says so

static float clampf(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static float segment(float x, float y, float ax, float ay, float bx, float by) {
    float dx = bx - ax, dy = by - ay, t = clampf(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy));
    return hypotf(x - ax - t * dx, y - ay - t * dy);
}

// Distance to the outline of the logo, a "b" with its bowl at (0, 0) and radius 1.
static float letter(float x, float y) {
    return min(hypotf(x, y) - 1, segment(x, y, -0.667f, -1.444f, -0.667f, 0) - 0.333f);
}

// Distance to the play button in its bowl.
static float play(float x, float y) {
    const float left = -0.13f, right = 0.47f, half = 0.35f;
    float length = hypotf(right - left, half);
    float side = ((x - left) * half + (fabsf(y) - half) * (right - left)) / length;
    float inside = max(left - x, side);
    if (inside > 0) {
        float ay = fabsf(y);
        inside = min(segment(x, ay, left, 0, left, half), segment(x, ay, left, half, right, 0));
    }
    return inside - 0.11f;
}

static void over(float *p, float r, float g, float b, float a) { // premultiplied
    p[0] = p[0] * (1 - a) + r * a;
    p[1] = p[1] * (1 - a) + g * a;
    p[2] = p[2] * (1 - a) + b * a;
    p[3] = p[3] * (1 - a) + a;
}

static void draw(int sign, BOOL red, int size, uint32_t *pixels) {
    float unit = size / 5.2f, soft = 1 / unit; // one pixel, for smooth edges
    for (int py = 0; py < size; py++) {
        for (int px = 0; px < size; px++) {
            float x = (px + 0.5f - size * 0.44f) / unit, y = (py + 0.5f - size * 0.54f) / unit, p[4] = {0};
            float d = letter(x, y), button = play(x, y);
            over(p, 0, 0, 0, 0.55f * clampf(0.5f - (d - 0.28f) / soft)); // a dark edge, to be seen on bright maps
            float t = clampf((x + y + 2) / 3.4f); // coral to magenta
            over(p, 1 - 0.22f * t, 0.50f - 0.38f * t, 0.46f - 0.04f * t, clampf(0.5f - d / soft));
            float white = sign == BC_SIGN_SAVING ? 1 : 0.06f;
            over(p, white, white, white, clampf(0.5f - button / soft));
            if (sign == BC_SIGN_SAVED || sign == BC_SIGN_FAILED) {
                float bx = x - 1.15f, by = y - 0.75f, disc = hypotf(bx, by);
                BOOL good = sign == BC_SIGN_SAVED;
                over(p, 0, 0, 0, 0.7f * clampf(0.5f - (disc - 1.2f) / soft));
                over(p, good ? 0.18f : 0.95f, good ? 0.70f : 0.62f, good ? 0.38f : 0.15f, clampf(0.5f - (disc - 0.98f) / soft));
                float mark = good ? min(segment(bx, by, -0.45f, 0.02f, -0.12f, 0.36f), segment(bx, by, -0.12f, 0.36f, 0.48f, -0.32f))
                                  : min(segment(bx, by, -0.34f, -0.34f, 0.34f, 0.34f), segment(bx, by, 0.34f, -0.34f, -0.34f, 0.34f));
                over(p, 1, 1, 1, clampf(0.5f - (mark - 0.13f) / soft));
            }
            if (red) {
                float disc = hypotf(x - 1.25f, y + 1.35f);
                over(p, 0, 0, 0, 0.7f * clampf(0.5f - (disc - 0.84f) / soft));
                over(p, 0.95f, 0.16f, 0.18f, clampf(0.5f - (disc - 0.62f) / soft));
            }
            float all = sign != BC_SIGN_READY ? 1 : red ? 0.85f : 0.6f;
            uint32_t a = (uint32_t)(p[3] * all * 255 + 0.5f), r = (uint32_t)(p[0] * all * 255 + 0.5f),
                     g = (uint32_t)(p[1] * all * 255 + 0.5f), b = (uint32_t)(p[2] * all * 255 + 0.5f);
            pixels[py * size + px] = a << 24 | r << 16 | g << 8 | b;
        }
    }
}

// Goes back in front. A game that takes the screen puts itself there, sometimes a while after it got the keyboard.
static void raise_sign(void) {
    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
}

// Says in the log what is needed to tell why a sign was not seen. Only when something changed.
static void explain(BOOL game, BOOL show, RECT r) {
    static int last = -1;
    QUERY_USER_NOTIFICATION_STATE screen = 0;
    SHQueryUserNotificationState(&screen);
    HWND front = GetForegroundWindow();
    BOOL covered = FALSE;
    if (show) {
        RECT mine, cut;
        GetWindowRect(window, &mine);
        for (HWND w = GetWindow(window, GW_HWNDPREV); w && !covered; w = GetWindow(w, GW_HWNDPREV)) {
            RECT other;
            covered = w == front && GetWindowRect(w, &other) && IntersectRect(&cut, &mine, &other);
        }
    }
    int all = (int)screen | game << 4 | show << 5 | covered << 6 | (GetWindowLongW(front, GWL_EXSTYLE) & WS_EX_TOPMOST) << 4;
    if (all == last) return;
    last = all;
    logf_("Sign: %s, game %s, screen %ldx%ld, fullscreen state %d%s%s", show ? "shown" : "hidden", game ? "yes" : "no",
          r.right - r.left, r.bottom - r.top, (int)screen, covered ? ", behind the game" : "",
          GetWindowLongW(front, GWL_EXSTYLE) & WS_EX_TOPMOST ? ", game is topmost" : "");
}

// A game in exclusive fullscreen is all the screen shows, so there a sound takes the place of the sign.
static void play_sound(uint32_t sign) {
    QUERY_USER_NOTIFICATION_STATE screen = 0;
    SHQueryUserNotificationState(&screen);
    BOOL wanted = cfg.sound == BC_SOUND_ALWAYS || (cfg.sound == BC_SOUND_AUTO && screen == QUNS_RUNNING_D3D_FULL_SCREEN);
    if (wanted) chime(sign);
}

static void update(void) {
    HMONITOR monitor = game_monitor();
    // Once for each game, not each time the user comes back to it.
    static HWND greeted;
    HWND front = GetForegroundWindow();
    if (monitor && front != greeted && cfg.replay && recording()) {
        greeted = front;
        play_sound(BC_SIGN_READY);
    }
    BOOL event = cfg.sign != BC_SHOW_NEVER && (state == BC_SIGN_SAVING || state == BC_SIGN_SAVED || state == BC_SIGN_FAILED);
    // The ready sign only belongs over a game, and only when it is true. The result of a save is worth showing anywhere.
    BOOL red = rec != 0;
    BOOL show = event || (state == BC_SIGN_READY && recording() && (red ? cfg.sign != BC_SHOW_NEVER :
                          cfg.replay && cfg.sign == BC_SHOW_ALWAYS && (monitor || cfg.sign_everywhere)));
    int look = state | red << 4;
    BOOL game = monitor != NULL;
    if (!monitor) monitor = primary_monitor();
    MONITORINFO info = {.cbSize = sizeof info};
    if (!GetMonitorInfoW(monitor, &info)) return;
    RECT r = info.rcMonitor;
    if (!show) {
        explain(game, FALSE, r);
        if (drawn != -1) ShowWindow(window, SW_HIDE);
        drawn = -1;
        return;
    }
    // The size too: a game may change the resolution after it took the screen.
    if (drawn == look && EqualRect(&shown_on, &r)) {
        explain(game, TRUE, r);
        raise_sign();
        return;
    }
    int size = max(20, (r.bottom - r.top) * (cfg.sign_size ? 40 : 30) / 1080), edge = size / 3;
    BITMAPINFO bitmap = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = size, .biHeight = -size,
                                       .biPlanes = 1, .biBitCount = 32}};
    uint32_t *pixels = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP image = CreateDIBSection(dc, &bitmap, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    if (image) {
        HGDIOBJ old = SelectObject(dc, image);
        draw(state, red, size, pixels);
        POINT to = {cfg.sign_corner & 1 ? r.right - size - edge : r.left + edge, cfg.sign_corner & 2 ? r.bottom - size - edge : r.top + edge};
        POINT from = {0, 0};
        SIZE area = {size, size};
        BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(window, NULL, &to, &area, dc, &from, 0, &blend, ULW_ALPHA);
        SelectObject(dc, old);
        DeleteObject(image);
        raise_sign();
        drawn = look;
        shown_on = r;
    }
    DeleteDC(dc);
}

static LRESULT CALLBACK on_message(HWND w, UINT message, WPARAM a, LPARAM b) {
    if (message == WM_TIMER && a == LOOK) update();
    if (message == WM_TIMER && a == BACK) bc_sign(BC_SIGN_READY);
    return DefWindowProcW(w, message, a, b);
}

void bc_sign(uint32_t sign) {
    if (!window) return;
    KillTimer(window, BACK);
    state = (int)sign;
    if (sign == BC_SIGN_SAVED || sign == BC_SIGN_FAILED) {
        SetTimer(window, BACK, 2500, NULL);
        play_sound(sign);
    }
    update();
}

// Also from the thread that writes it. The sign follows within a second.
void overlay_rec(BOOL on) { InterlockedExchange(&rec, on); }

// On the main thread, when a recording has started.
void overlay_rec_began(void) {
    if (!window) return;
    play_sound(BC_SIGN_READY);
    update();
}

void overlay_open(void) {
    if (window || (cfg.sign == BC_SHOW_NEVER && cfg.sound == BC_SOUND_NEVER)) return;
    WNDCLASSW class = {.lpfnWndProc = on_message, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"BlipSign"};
    RegisterClassW(&class);
    // Never takes the keyboard or the mouse from the game.
    window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                             class.lpszClassName, L"Blip", WS_POPUP, 0, 0, 1, 1, NULL, NULL, class.hInstance, NULL);
    if (!window) return;
    // Set to test that the check for a clean clip would notice.
    if (!GetEnvironmentVariableW(L"BLIP_SIGN_IN_CLIP", NULL, 0) && !SetWindowDisplayAffinity(window, WDA_EXCLUDEFROMCAPTURE)) {
        // A sign that ends up in clips is worse than none.
        logf_("Windows can't hide the sign from clips, so it stays off.");
        cfg.sign = BC_SHOW_NEVER;
    }
    SetTimer(window, LOOK, 1000, NULL);
}

void overlay_close(void) {
    if (window) DestroyWindow(window);
    window = NULL;
}
