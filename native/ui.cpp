// The window and the drawing of the app: Win32, Direct2D on Direct3D 11, DirectWrite. ui.h says what each call means.
// Drawing is done in real pixels (Direct2D is told 96 dpi) and the sizes are multiplied here, so edges can be put on
// whole pixels at 125 and 150 % as well. Pictures and video are in ui_video.cpp.
#define UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <d3d11_4.h>
#include <d2d1_1.h>
#include <dwrite_3.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <psapi.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "ui.h"

// Shared with ui_video.cpp.
ID2D1DeviceContext *ui_target;
float ui_scale = 1;      // real pixels per logical one
uint64_t ui_frame = 1;
int64_t ui_now(void);    // 100 ns
void ui_poke(void);      // any thread: something is there to be drawn
void ui_picture(ID2D1Bitmap1 *picture, D2D1_RECT_F from, D2D1_RECT_F to, float radius); // in real pixels
int64_t media_due(void); // when the next video frame has to be seen, or INT64_MAX
void media_frame(bool iconic); // once per frame
void media_lost(void);   // before the device goes
void media_stop(void);
extern "C" void logf_(const char *format, ...);

#define WM_POKE (WM_APP + 1)
#define WM_MESSAGE (WM_APP + 2)
#define WM_TEST_LOST (WM_APP + 3) // only with BU_TEST
#define NEVER INT64_MAX

#ifdef BU_TEST // for tools/uidemo.c: never in front of what the user is doing, and tells why it draws
#include <stdio.h>
#define QUIET 1
#else
#define QUIET 0
#endif

template <class T> static void drop(T *&p) { if (p) { p->Release(); p = nullptr; } }

static const wchar_t *const CLASS = QUIET ? L"BlipAppTest" : L"BlipApp";

// ---- State

struct Event { uint32_t kind; float x, y, wheel; uint32_t key, vk, mods, character; };
enum { E_MOVE, E_WHEEL, E_PRESS, E_DOUBLE, E_RELEASE, E_RIGHT, E_KEY, E_CHAR, E_MESSAGE };

static HWND window;
static void *caller, *pump;      // fibers, see pump_main
static Event events[256];
static uint32_t event_first, event_count;
static float mouse_x = -1, mouse_y = -1; // as of the newest message
static float seen_x, seen_y;     // as of the event the caller got last
static uint32_t seen_down;
static bool held, tracking, active, closing, dirty, modal, shown, iconic, flyout, lost, drawing;
static int64_t due = NEVER, retry, last_frame;
static volatile LONG poked;
static HANDLE timer;
static uint32_t cursor_now, cursor_next;
static wchar_t high_surrogate;
static uint32_t new_mode = ~0u; // asked with bu_mode, done before the next frame
static float new_width, new_height;
static bool full, want_full;     // asked with bu_full, done at the same time
static RECT before;              // the place it goes back to
static WINDOWPLACEMENT maximized; // or this, if it was

struct Area { float x, y, w, h; bool hole; };
static Area areas[2][32];        // of the last frame, and of the one being made
static uint32_t area_count[2];

static ID3D11Device *device;
static IDXGISwapChain1 *chain;
static ID2D1Factory1 *d2d;
static ID2D1Device *d2d_device;
static ID2D1Bitmap1 *back;
static ID2D1SolidColorBrush *brush;
static ID2D1BitmapBrush1 *picture_brush;
static ID2D1StrokeStyle *round_line;
static ID2D1PathGeometry *logo;
static ID2D1LinearGradientBrush *logo_brush;
static UINT back_width, back_height;

static float opacity[16] = {1};
static uint32_t opacity_depth;
static uint8_t clips[32];        // 1 is a plain clip, 2 a layer with round corners
static uint32_t clip_depth;

int64_t ui_now(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return c.QuadPart / f.QuadPart * 10000000 + c.QuadPart % f.QuadPart * 10000000 / f.QuadPart;
}

void ui_poke(void) {
    if (!InterlockedExchange(&poked, 1)) PostMessageW(window, WM_POKE, 0, 0);
}

// ---- Text

struct Format { float size; uint32_t weight; IDWriteTextFormat *format; IDWriteInlineObject *dots; };
struct Layout { uint64_t key, used; IDWriteTextLayout *layout; float width, height; };

static IDWriteFactory *dwrite;
static const wchar_t *font_text, *font_display, *font_icons;
static Format formats[48];
static uint32_t format_next;
// Four places for each hash; the one not used for the longest time makes room. So it cannot grow.
static Layout layouts[128][4];

static bool has_font(IDWriteFontCollection *all, const wchar_t *name) {
    UINT32 i;
    BOOL there = FALSE;
    return SUCCEEDED(all->FindFamilyName(name, &i, &there)) && there;
}

static bool text_open(void) {
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)&dwrite))) return false;
    IDWriteFontCollection *all = nullptr;
    font_text = font_display = L"Segoe UI";
    font_icons = L"Segoe MDL2 Assets";
    if (SUCCEEDED(dwrite->GetSystemFontCollection(&all))) {
        if (has_font(all, L"Segoe UI Variable Text")) font_text = L"Segoe UI Variable Text";
        if (has_font(all, L"Segoe UI Variable Display")) font_display = L"Segoe UI Variable Display";
        if (has_font(all, L"Segoe Fluent Icons")) font_icons = L"Segoe Fluent Icons";
        all->Release();
    }
    return true;
}

static void text_forget(void) {
    for (auto &set : layouts) for (auto &l : set) { drop(l.layout); l = {}; }
    for (auto &f : formats) { drop(f.format); drop(f.dots); f = {}; }
}

// Weight 0 is the icon font.
static Format *text_format(float size, uint32_t weight) {
    for (auto &f : formats) if (f.format && f.size == size && f.weight == weight) return &f;
    Format &f = formats[format_next++ % ARRAYSIZE(formats)];
    drop(f.format);
    drop(f.dots);
    const wchar_t *font = !weight ? font_icons : size >= 20 * ui_scale ? font_display : font_text;
    if (FAILED(dwrite->CreateTextFormat(font, nullptr, (DWRITE_FONT_WEIGHT)(weight ? weight : 400), DWRITE_FONT_STYLE_NORMAL,
                                        DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f.format))) return nullptr;
    dwrite->CreateEllipsisTrimmingSign(f.format, &f.dots);
    f.size = size;
    f.weight = weight;
    return &f;
}

// Width and height are real pixels.
static Layout *text_layout(const wchar_t *text, uint32_t length, float size, uint32_t weight, float width, float height, uint32_t flags) {
    uint64_t key = 0xcbf29ce484222325;
    auto mix = [&](const void *p, size_t n) { for (size_t i = 0; i < n; i++) key = (key ^ ((const uint8_t *)p)[i]) * 0x100000001b3; };
    mix(text, length * sizeof *text);
    mix(&size, 4); mix(&weight, 4); mix(&width, 4); mix(&height, 4); mix(&flags, 4);
    key ^= key >> 32;
    Layout *set = layouts[key % ARRAYSIZE(layouts)], *old = set;
    for (int i = 0; i < 4; i++) {
        if (set[i].layout && set[i].key == key) { set[i].used = ui_frame; return &set[i]; }
        if (set[i].used < old->used) old = &set[i];
    }
    Format *f = text_format(size, weight);
    IDWriteTextLayout *layout = nullptr;
    if (!f || FAILED(dwrite->CreateTextLayout(text, length, f->format, width, height, &layout))) return nullptr;
    layout->SetWordWrapping(flags & BU_WRAP ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    layout->SetTextAlignment((flags & 3) == BU_CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER : (flags & 3) == BU_RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (weight && !(flags & BU_WRAP)) {
        DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        layout->SetTrimming(&trim, f->dots);
    }
    DWRITE_TEXT_METRICS m = {};
    layout->GetMetrics(&m);
    drop(old->layout);
    *old = {key, ui_frame, layout, m.widthIncludingTrailingWhitespace, m.height};
    return old;
}

// UTF-8 to UTF-16. Bad bytes become U+FFFD; more than fits on any screen is cut.
static uint32_t widen(const uint8_t *text, size_t length, wchar_t *out, uint32_t room, bool one_line) {
    if (!text || !length) return 0;
    if (length > room) { // UTF-16 never needs more units than UTF-8 has bytes
        length = room;
        while (length && (text[length] & 0xc0) == 0x80) length--;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)length, out, (int)room);
    if (one_line) for (int i = 0; i < n; i++) if (out[i] == '\n' || out[i] == '\r') out[i] = ' ';
    return n < 0 ? 0 : (uint32_t)n;
}

// ---- Device

static D2D1_COLOR_F color_of(uint32_t c) {
    return {(c >> 16 & 255) / 255.f, (c >> 8 & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f * opacity[opacity_depth]};
}

static ID2D1SolidColorBrush *paint(uint32_t c) {
    brush->SetColor(color_of(c));
    return brush;
}

static void logo_make(void) { // the path of icon/logo.svg
    ID2D1GeometrySink *s = nullptr;
    if (FAILED(d2d->CreatePathGeometry(&logo)) || FAILED(logo->Open(&s))) return;
    auto arc = [&](float x, float y, float r, bool large, bool clockwise) {
        s->AddArc({{x, y}, {r, r}, 0, clockwise ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, large ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
    };
    s->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
    s->BeginFigure({170, 84}, D2D1_FIGURE_BEGIN_FILLED);
    arc(212, 126, 42, false, true);
    s->AddLine({212, 190});
    arc(128, 308, 126, true, true);
    s->AddLine({128, 126});
    arc(170, 84, 42, false, true);
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->BeginFigure({224, 262}, D2D1_FIGURE_BEGIN_FILLED);
    s->AddLine({224, 354});
    arc(245, 366, 14, false, false);
    s->AddLine({323, 320});
    arc(323, 296, 14, false, false);
    s->AddLine({245, 250});
    arc(224, 262, 14, false, false);
    s->EndFigure(D2D1_FIGURE_END_CLOSED);
    s->Close();
    s->Release();
}

static void back_close(void) {
    if (ui_target) ui_target->SetTarget(nullptr);
    drop(back);
}

static void flush(void) {
    ID3D11DeviceContext *c;
    device->GetImmediateContext(&c);
    c->Flush();
    c->Release();
}

static void device_close(void) {
    media_lost();
    back_close();
    drop(logo_brush);
    drop(picture_brush);
    drop(brush);
    drop(ui_target);
    drop(d2d_device);
    drop(chain);
    if (device) { // a flip swap chain is only gone after a flush, and a new one for the window fails before that
        ID3D11DeviceContext *c;
        device->GetImmediateContext(&c);
        c->ClearState();
        c->Flush();
        c->Release();
    }
    drop(device);
}

// Drawn by the processor (WARP), not by a GPU: a window like this is little work, and only when something changes. A swap
// chain on the Intel GPU of a laptop with two took 65 MB and 160 ms more, and would take time from the game.
static bool device_open(void) {
    IDXGIDevice1 *as_dxgi = nullptr;
    IDXGIAdapter *adapter = nullptr;
    IDXGIFactory2 *dxgi = nullptr;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
    if (FAILED(hr) || FAILED(device->QueryInterface(&as_dxgi))) return false;
    as_dxgi->SetMaximumFrameLatency(1);
    hr = d2d->CreateDevice(as_dxgi, &d2d_device);
    if (SUCCEEDED(hr) && SUCCEEDED(as_dxgi->GetAdapter(&adapter))) hr = adapter->GetParent(IID_PPV_ARGS(&dxgi));
    drop(adapter);
    drop(as_dxgi);
    if (FAILED(hr) || !dxgi) return false;
    if (FAILED(d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &ui_target))) { drop(dxgi); return false; }
    d2d_device->SetMaximumTextureMemory(16 << 20);
    ui_target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (FAILED(ui_target->CreateSolidColorBrush(D2D1::ColorF(0), &brush))) { drop(dxgi); return false; }

    ID2D1GradientStopCollection *stops = nullptr;
    const D2D1_GRADIENT_STOP three[] = {{0, D2D1::ColorF(0xff8a7a)}, {0.5f, D2D1::ColorF(0xf43f5e)}, {1, D2D1::ColorF(0xc0186a)}};
    if (SUCCEEDED(ui_target->CreateGradientStopCollection(three, 3, &stops))) {
        ui_target->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({120, 90}, {400, 430}), stops, &logo_brush);
        stops->Release();
    }

    DXGI_SWAP_CHAIN_DESC1 d = {};
    RECT r;
    GetClientRect(window, &r);
    d.Width = back_width = (UINT)(r.right > 8 ? r.right : 8);
    d.Height = back_height = (UINT)(r.bottom > 8 ? r.bottom : 8);
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.Scaling = DXGI_SCALING_NONE;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (SUCCEEDED(dxgi->CreateSwapChainForHwnd(device, window, &d, nullptr, nullptr, &chain))) dxgi->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    drop(dxgi);
    return chain != nullptr;
}

// Makes the device if there is none and the buffers as large as the window.
static bool device_ready(void) {
    if (lost) {
        device_close();
        lost = false;
    }
    if (!device || !chain) {
        device_close();
        if (!device_open()) { device_close(); return false; }
    }
    RECT r;
    GetClientRect(window, &r);
    if (!iconic && r.right > 0 && r.bottom > 0 && ((UINT)r.right != back_width || (UINT)r.bottom != back_height)) {
        back_close();
        if (FAILED(chain->ResizeBuffers(0, (UINT)r.right, (UINT)r.bottom, DXGI_FORMAT_UNKNOWN, 0))) { lost = true; return false; }
        back_width = (UINT)r.right;
        back_height = (UINT)r.bottom;
    }
    if (!back) {
        IDXGISurface *surface = nullptr;
        if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&surface)))) { lost = true; return false; }
        auto p = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE}, 96, 96);
        HRESULT hr = ui_target->CreateBitmapFromDxgiSurface(surface, &p, &back);
        surface->Release();
        if (FAILED(hr)) { lost = true; return false; }
        ui_target->SetTarget(back);
    }
    return true;
}

// ---- Window

static void push(Event e) {
    if (event_count && e.kind <= E_WHEEL) { // moves and turns of the wheel become one; everything else stays on its own
        Event &last = events[(event_first + event_count - 1) % ARRAYSIZE(events)];
        if (last.kind == e.kind && (e.kind == E_MOVE || (last.wheel > 0) == (e.wheel > 0))) {
            e.wheel += last.wheel;
            last = e;
            return;
        }
    }
    if (event_count == ARRAYSIZE(events)) return;
    events[(event_first + event_count++) % ARRAYSIZE(events)] = e;
}

static uint32_t mods(void) {
    return (GetKeyState(VK_CONTROL) < 0 ? BU_CTRL : 0) | (GetKeyState(VK_SHIFT) < 0 ? BU_SHIFT : 0) | (GetKeyState(VK_MENU) < 0 ? BU_ALT : 0);
}

static void mouse(uint32_t kind, LPARAM at) {
    mouse_x = (GET_X_LPARAM(at) + 0.5f) / ui_scale;
    mouse_y = (GET_Y_LPARAM(at) + 0.5f) / ui_scale;
    push({kind, mouse_x, mouse_y, 0, 0, 0, mods(), 0});
}

static void mouse_gone(void) {
    if (held || mouse_x == -1) return;
    mouse_x = mouse_y = -1;
    push({E_MOVE, -1, -1, 0, 0, 0, 0, 0});
}

static uint32_t key_of(WPARAM vk, uint32_t m) {
    switch (vk) {
    case VK_ESCAPE: return BU_KEY_ESC;
    case VK_RETURN: return BU_KEY_ENTER;
    case VK_TAB: return BU_KEY_TAB;
    case VK_LEFT: return m & BU_ALT ? BU_KEY_BACK : BU_KEY_LEFT;
    case VK_RIGHT: return BU_KEY_RIGHT;
    case VK_UP: return BU_KEY_UP;
    case VK_DOWN: return BU_KEY_DOWN;
    case VK_HOME: return BU_KEY_HOME;
    case VK_END: return BU_KEY_END;
    case VK_PRIOR: return BU_KEY_PAGE_UP;
    case VK_NEXT: return BU_KEY_PAGE_DOWN;
    case VK_DELETE: return BU_KEY_DELETE;
    case VK_BACK: return BU_KEY_BACKSPACE;
    case VK_SPACE: return BU_KEY_SPACE;
    case VK_BROWSER_BACK: return BU_KEY_BACK;
    }
    return 0;
}

static int border(void) { // the invisible edge for resizing
    UINT dpi = (UINT)(ui_scale * 96 + 0.5f);
    return GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

static LRESULT hit(LPARAM at) {
    LRESULT r = DefWindowProcW(window, WM_NCHITTEST, 0, at);
    if (r != HTCLIENT || flyout || full) return flyout || full ? HTCLIENT : r;
    POINT p = {GET_X_LPARAM(at), GET_Y_LPARAM(at)};
    ScreenToClient(window, &p);
    if (!IsZoomed(window) && p.y < 5 * ui_scale) { // the other edges are outside of the drawing, this one is not
        if (p.x < 12 * ui_scale) return HTTOPLEFT;
        return (float)p.x > (float)back_width - 12 * ui_scale ? HTTOPRIGHT : HTTOP;
    }
    float x = ((float)p.x + 0.5f) / ui_scale, y = ((float)p.y + 0.5f) / ui_scale;
    r = HTCLIENT;
    for (uint32_t i = 0; i < area_count[0]; i++) {
        const Area &a = areas[0][i];
        if (x < a.x || y < a.y || x >= a.x + a.w || y >= a.y + a.h) continue;
        if (a.hole) return HTCLIENT;
        r = HTCAPTION;
    }
    return r;
}

static bool wanted(void) {
    int64_t now = ui_now();
    if (closing) return true;
    if (retry && now < retry) return false;
    if (event_count || dirty) return true;
    int64_t next = media_due();
    if (due < next) next = due;
    if (iconic && next < last_frame + 2500000) next = last_frame + 2500000; // nobody sees it
    return now >= next;
}

static void give_frame(void) { SwitchToFiber(caller); }

// Moving and resizing keep the thread in a loop of Windows until the button is let go. A frame can still be drawn from
// in there because the messages have a fiber of their own.
static void frame_in_loop(void) {
    if (modal && !closing && GetCurrentFiber() == pump && wanted()) give_frame();
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: window = h; return 0;
    case WM_CLOSE:
        closing = true;
        if (modal) ReleaseCapture();
        return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if (w) closing = true; return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(h, nullptr); dirty = true; return 0;
    case WM_POKE: InterlockedExchange(&poked, 0); dirty = true; return 0;
#ifdef BU_TEST
    case WM_TEST_LOST: lost = dirty = true; return 0;
#endif
    case WM_MESSAGE:
        if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
        if (shown && !QUIET) SetForegroundWindow(h);
        if (w) push({E_MESSAGE, 0, 0, 0, 0, 0, 0, (uint32_t)w});
        return 0;
    case WM_ACTIVATE:
        active = LOWORD(w) != WA_INACTIVE;
        dirty = true;
        if (!active && flyout && shown && GetCapture() != h) closing = true;
        return 0;
    case WM_NCCALCSIZE:
        if (full) return 0;
        if (w && !flyout) {
            RECT *r = &((NCCALCSIZE_PARAMS *)l)->rgrc[0];
            LONG top = r->top;
            LRESULT back = DefWindowProcW(h, m, w, l);
            if (back) return back;
            r->top = top + (IsZoomed(h) ? border() : 0); // no title bar; a maximized window hangs over the edges of the screen
            return 0;
        }
        break;
    case WM_NCHITTEST: return hit(l);
    case WM_GETMINMAXINFO:
        if (!flyout) {
            MINMAXINFO *i = (MINMAXINFO *)l;
            i->ptMinTrackSize = {(LONG)(900 * ui_scale) + 2 * border(), (LONG)(600 * ui_scale) + border()};
            return 0;
        }
        break;
    case WM_SIZE:
        iconic = w == SIZE_MINIMIZED;
        dirty = true;
        frame_in_loop();
        return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)l;
        ui_scale = LOWORD(w) / 96.f;
        text_forget();
        dirty = true;
        if (!flyout && !full) SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_ENTERSIZEMOVE: modal = true; SetTimer(h, 1, USER_TIMER_MINIMUM, nullptr); return 0;
    case WM_EXITSIZEMOVE: modal = false; KillTimer(h, 1); dirty = true; return 0;
    case WM_TIMER: frame_in_loop(); return 0;

    case WM_SETCURSOR:
        if (LOWORD(l) != HTCLIENT) break;
        SetCursor(cursor_now == BU_NO_CURSOR ? nullptr : LoadCursorW(nullptr, cursor_now == BU_HAND ? IDC_HAND : cursor_now == BU_TEXT ? IDC_IBEAM : cursor_now == BU_SIZE_WE ? IDC_SIZEWE : IDC_ARROW));
        return TRUE;
    case WM_MOUSEMOVE:
        if (!tracking) {
            TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
            tracking = TrackMouseEvent(&t);
        }
        if (mouse_x != (GET_X_LPARAM(l) + 0.5f) / ui_scale || mouse_y != (GET_Y_LPARAM(l) + 0.5f) / ui_scale) mouse(E_MOVE, l); // Windows repeats it
        return 0;
    case WM_MOUSELEAVE:
        if (QUIET) return 0; // the real mouse is elsewhere
        tracking = false;
        mouse_gone();
        return 0;
    case WM_NCMOUSEMOVE: mouse_gone(); break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        held = true;
        SetCapture(h);
        mouse(m == WM_LBUTTONDOWN ? E_PRESS : E_DOUBLE, l);
        return 0;
    case WM_LBUTTONUP:
        if (!held) return 0;
        held = false;
        mouse(E_RELEASE, l);
        ReleaseCapture();
        if (flyout && shown && !active) closing = true; // was only kept for the button
        return 0;
    case WM_CAPTURECHANGED:
        if (held) { // taken away, for example by Alt+Tab
            held = false;
            push({E_RELEASE, mouse_x, mouse_y, 0, 0, 0, 0, 0});
            if (flyout && shown && !active) closing = true;
        }
        return 0;
    case WM_RBUTTONDOWN: mouse(E_RIGHT, l); return 0;
    case WM_XBUTTONDOWN:
        if (GET_XBUTTON_WPARAM(w) == XBUTTON1) push({E_KEY, 0, 0, 0, BU_KEY_BACK, 0, mods(), 0});
        return TRUE;
    case WM_MOUSEWHEEL: {
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        if (lines > 20) lines = 20; // "a page"
        push({E_WHEEL, 0, 0, (float)GET_WHEEL_DELTA_WPARAM(w) / WHEEL_DELTA * (float)lines, 0, 0, mods(), 0});
        return 0;
    }
    case WM_SYSKEYDOWN:
        if (w == VK_F4 || w == VK_SPACE) break;
        [[fallthrough]]; // not to Windows: Alt and F10 alone would put the window in menu mode
    case WM_KEYDOWN: {
        uint32_t k = mods();
        push({E_KEY, 0, 0, 0, key_of(w, k), (uint32_t)w, k, 0});
        return 0;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (w == VK_SNAPSHOT) push({E_KEY, 0, 0, 0, 0, VK_SNAPSHOT, mods(), 0}); // this key only ever comes up
        return 0;
    case WM_SYSCHAR:
        if (w == ' ') break; // the menu of the window
        return 0;            // or Alt with a letter would beep
    case WM_CHAR: {
        uint32_t c = (uint32_t)w;
        if (IS_HIGH_SURROGATE(c)) { high_surrogate = (wchar_t)c; return 0; }
        if (IS_LOW_SURROGATE(c)) {
            if (!high_surrogate) return 0;
            c = 0x10000 + ((uint32_t)(high_surrogate - 0xd800) << 10) + (c - 0xdc00);
        }
        high_surrogate = 0;
        if (c >= 32 && c != 127) push({E_CHAR, 0, 0, 0, 0, 0, mods(), c});
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

static bool pump_messages(void) {
    MSG m;
    while (event_count < ARRAYSIZE(events) - 32 && PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        if (m.message == WM_QUIT) { closing = true; return false; }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return true;
}

static void CALLBACK pump_main(void *) {
    for (;;) {
        if (pump_messages() && !wanted()) {
            int64_t next = retry ? retry : media_due(), now = ui_now();
            if (!retry && due < next) next = due;
            if (iconic && next < last_frame + 2500000) next = last_frame + 2500000;
            HANDLE waits[1] = {timer};
            if (next != NEVER) { // a plain timeout is only as fine as 16 ms, one whole frame
                LARGE_INTEGER after;
                after.QuadPart = next > now ? now - next : -1;
                SetWaitableTimerEx(timer, &after, 0, nullptr, nullptr, nullptr, 0);
            }
            MsgWaitForMultipleObjectsEx(next != NEVER ? 1 : 0, waits, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        give_frame();
    }
}

static HMONITOR tray_monitor(void) {
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    return tray ? MonitorFromWindow(tray, MONITOR_DEFAULTTOPRIMARY) : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
}

static void full_change(void) {
    full = want_full;
    LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    DWM_WINDOW_CORNER_PREFERENCE corner = full ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof corner);
    RECT r = before;
    if (full) {
        MONITORINFO info = {sizeof info, {}, {}, 0};
        GetWindowRect(window, &before);
        maximized.length = sizeof maximized;
        GetWindowPlacement(window, &maximized);
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info);
        r = info.rcMonitor;
    }
    SetWindowLongPtrW(window, GWL_STYLE, full ? style & ~(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE) : style | WS_OVERLAPPEDWINDOW);
    bool again = !full && maximized.showCmd == SW_SHOWMAXIMIZED;
    if (again) SetWindowPlacement(window, &maximized);
    SetWindowPos(window, QUIET ? HWND_BOTTOM : HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOACTIVATE | (again ? SWP_NOMOVE | SWP_NOSIZE : 0));
    dirty = true;
}

// Styles, size and place. The window is hidden here and shown again with its first new picture, so nothing old flashes up.
static void arrange(uint32_t mode, float width, float height) {
    bool to_flyout = mode == BU_FLYOUT, change = !window || to_flyout != flyout;
    HMONITOR on;
    POINT p = {0, 0};
    GetCursorPos(&p);
    on = to_flyout ? tray_monitor() : window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = {sizeof info, {}, {}, 0};
    GetMonitorInfoW(on, &info);
    const RECT &work = info.rcWork;

    DWORD style = to_flyout ? WS_POPUP : WS_OVERLAPPEDWINDOW, ex = to_flyout ? WS_EX_TOOLWINDOW | WS_EX_TOPMOST : WS_EX_APPWINDOW;
    if (QUIET) ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    flyout = to_flyout;
    if (!window) {
        // Made on the right screen, so Windows tells the right scale.
        CreateWindowExW(ex, CLASS, L"Blip", style, work.left + 50, work.top + 50, 100, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) return;
    } else if (change) {
        shown = false;
        ShowWindow(window, SW_HIDE);
        SetWindowLongPtrW(window, GWL_STYLE, (LONG_PTR)style);
        SetWindowLongPtrW(window, GWL_EXSTYLE, (LONG_PTR)ex);
        SetWindowPos(window, QUIET ? HWND_BOTTOM : to_flyout ? HWND_TOPMOST : HWND_NOTOPMOST, work.left + 50, work.top + 50, 100, 100, SWP_FRAMECHANGED | SWP_NOACTIVATE);
    } else if (!to_flyout && IsZoomed(window)) {
        ShowWindow(window, SW_RESTORE);
    }
    float scale = (float)GetDpiForWindow(window) / 96;
    if (scale != ui_scale) { ui_scale = scale; text_forget(); }
    BOOL dark = TRUE;
    DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof corner);

    int edge = to_flyout ? 0 : border(), gap = to_flyout ? (int)(12 * scale + 0.5f) : 0;
    int w = (int)(width * scale + 0.5f) + 2 * edge, h = (int)(height * scale + 0.5f) + edge;
    int room_w = work.right - work.left - 2 * gap, room_h = work.bottom - work.top - 2 * gap;
    if (w > room_w) w = room_w;
    if (h > room_h) h = room_h;
    int x = to_flyout ? work.right - gap - w : work.left + (room_w - w) / 2;
    int y = to_flyout ? work.bottom - gap - h : work.top + (room_h - h) / 2;
    // A test window stays out of sight, also minimized: without a place in the taskbar Windows leaves a small bar on the desktop.
    if (QUIET && !GetEnvironmentVariableW(L"BLIP_ON_SCREEN", nullptr, 0)) {
        WINDOWPLACEMENT place = {};
        place.length = sizeof place;
        GetWindowPlacement(window, &place);
        place.flags = WPF_SETMINPOSITION;
        place.showCmd = IsWindowVisible(window) ? SW_SHOWNA : SW_HIDE;
        place.ptMinPosition = {10000, 10000};
        SetWindowPlacement(window, &place);
        x += 10000;
    }
    SetWindowPos(window, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    dirty = true;
}

extern "C" int32_t bu_open(uint32_t mode, float width, float height) {
    if (window) return 0;
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW c = {};
    c.cbSize = sizeof c;
    c.style = CS_DBLCLKS;
    c.lpfnWndProc = proc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.hIcon = LoadIconW(c.hInstance, MAKEINTRESOURCEW(1));
    c.hbrBackground = nullptr;
    c.lpszClassName = CLASS;
    RegisterClassExW(&c);
    closing = lost = held = tracking = active = modal = shown = iconic = false;
    event_first = event_count = 0;
    due = NEVER;
    retry = 0;
    poked = 0;
    new_mode = ~0u;
    full = want_full = false;
    mouse_x = mouse_y = -1;
    cursor_now = cursor_next = BU_ARROW;
    D2D1_FACTORY_OPTIONS o = {};
    timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    bool good = SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory1), &o, (void **)&d2d)) && text_open();
    if (good) {
        logo_make();
        d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0, &round_line);
        arrange(mode, width, height);
        caller = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
        pump = CreateFiberEx(65536, 1 << 20, FIBER_FLAG_FLOAT_SWITCH, pump_main, nullptr);
    }
    if (!good || !window || !caller || !pump) { bu_close(); return 0; }
    return 1;
}

extern "C" void bu_close(void) {
    if (drawing) { ui_target->EndDraw(); drawing = false; }
    if (window) ShowWindow(window, SW_HIDE); // at once; the rest may take a moment
    shown = false;
    media_stop();
    device_close();
    text_forget();
    drop(dwrite);
    drop(logo);
    drop(round_line);
    drop(d2d);
    if (window) DestroyWindow(window);
    window = nullptr;
    if (pump) DeleteFiber(pump);
    pump = nullptr;
    if (timer) CloseHandle(timer);
    timer = nullptr;
}

// Nothing here needs this much. A line in the log tells what the window was doing when it began, and again each time it has doubled.
static void watch_memory(void) {
    static uint64_t next, most = 600;
    PROCESS_MEMORY_COUNTERS_EX m = {};
    if (GetTickCount64() < next) return;
    next = GetTickCount64() + 10000;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&m, sizeof m) || m.PrivateUsage >> 20 < most) return;
    DWORD handles = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    logf_("The app uses too much memory: %llu MB, %lu handles, picture %llu, %s.", m.PrivateUsage >> 20, handles, ui_frame,
          iconic ? "minimized" : !IsWindowVisible(window) ? "hidden" : active ? "in front" : "behind");
    most = (m.PrivateUsage >> 20) * 2;
}

extern "C" int32_t bu_begin(BuInput *in) {
    if (!in) return 0;
    memset(in, 0, sizeof *in);
    if (!window || drawing) return 0;
    caller = GetCurrentFiber();
    for (;;) {
        SwitchToFiber(pump);
        if (closing) return 0;
        if (want_full != full) full_change();
        if (new_mode != ~0u) {
            uint32_t mode = new_mode;
            new_mode = ~0u;
            arrange(mode, new_width, new_height);
        }
        retry = 0;
        if (device_ready()) break;
        dirty = true;
        retry = ui_now() + 3000000; // a driver is being changed, or the like
    }
    dirty = false;
    due = NEVER;
    ui_frame++;
    last_frame = ui_now();
    watch_memory();
    media_frame(iconic);

    in->mods = mods();
    if (event_count) {
        Event e = events[event_first];
        event_first = (event_first + 1) % ARRAYSIZE(events);
        event_count--;
        bool at = e.kind == E_MOVE || (e.kind >= E_PRESS && e.kind <= E_RIGHT);
        if (at) { seen_x = e.x; seen_y = e.y; }
        if (e.kind == E_PRESS || e.kind == E_DOUBLE) seen_down = in->pressed = 1;
        if (e.kind == E_DOUBLE) in->double_click = 1;
        if (e.kind == E_RELEASE) { seen_down = 0; in->released = 1; }
        in->right_pressed = e.kind == E_RIGHT;
        in->wheel = e.kind == E_WHEEL ? e.wheel : 0;
        in->key = e.key;
        in->vk = e.vk;
        in->character = e.kind == E_CHAR ? e.character : 0;
        in->message = e.kind == E_MESSAGE ? e.character : 0;
        in->mods = e.mods;
    } else {
        seen_x = mouse_x;
        seen_y = mouse_y;
        seen_down = held;
    }
    in->x = seen_x;
    in->y = seen_y;
    in->down = seen_down;
    in->width = (float)back_width / ui_scale;
    in->height = (float)back_height / ui_scale;
    in->active = active;
    in->maximized = !flyout && IsZoomed(window);
    in->time_ms = (uint64_t)(last_frame / 10000);

    area_count[1] = 0;
    cursor_next = BU_ARROW;
    opacity_depth = clip_depth = 0;
    drawing = true;
    ui_target->BeginDraw();
    ui_target->SetTransform(D2D1::Matrix3x2F::Identity());
    ui_target->Clear(D2D1::ColorF(0x131116));
    return 1;
}

extern "C" void bu_end(void) {
    if (!drawing) return;
    while (clip_depth) bu_pop_clip();
    drawing = false;
    HRESULT hr = ui_target->EndDraw();
    memcpy(areas[0], areas[1], sizeof areas[0]);
    area_count[0] = area_count[1];
    if (cursor_next != cursor_now) {
        cursor_now = cursor_next;
        POINT p;
        if (GetCursorPos(&p) && (held || (tracking && WindowFromPoint(p) == window))) SendMessageW(window, WM_SETCURSOR, (WPARAM)window, HTCLIENT);
    }
    // With more input waiting this picture is already old. Showing each one would take a refresh of the screen per event.
    if (SUCCEEDED(hr)) {
        if (!iconic && !(shown && event_count)) hr = chain->Present(1, 0);
        else flush(); // without it all that was used for the picture stays: a minimized window grew by 3 MB a second
    }
    if (FAILED(hr)) { lost = dirty = true; return; }
    if (!shown && new_mode == ~0u) {
        shown = true;
        if (QUIET) {
            EnableWindow(window, FALSE); // only the test itself clicks here
            SetWindowPos(window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else {
            ShowWindow(window, SW_SHOW);
            SetForegroundWindow(window);
        }
    }
}

extern "C" void bu_wake(uint32_t ms) {
    int64_t at = ui_now() + (int64_t)ms * 10000;
    if (at < due) due = at;
}

extern "C" void bu_mode(uint32_t mode, float width, float height) {
    new_mode = mode;
    new_width = width;
    new_height = height;
    dirty = true;
}

static void area(float x, float y, float w, float h, bool hole) {
    if (area_count[1] < ARRAYSIZE(areas[1])) areas[1][area_count[1]++] = {x, y, w, h, hole};
}
extern "C" void bu_title(float x, float y, float w, float h) { area(x, y, w, h, false); }
extern "C" void bu_hole(float x, float y, float w, float h) { area(x, y, w, h, true); }
extern "C" void bu_minimize(void) { if (window) PostMessageW(window, WM_SYSCOMMAND, SC_MINIMIZE, 0); }
extern "C" void bu_maximize(void) { if (window && !flyout) PostMessageW(window, WM_SYSCOMMAND, IsZoomed(window) ? SC_RESTORE : SC_MAXIMIZE, 0); }
extern "C" void bu_full(uint32_t on) { if (!flyout) want_full = on != 0, dirty = true; }
extern "C" void bu_cursor(uint32_t cursor) { cursor_next = cursor; }

extern "C" int32_t bu_post(uint32_t message) {
    HWND other = FindWindowW(CLASS, nullptr);
    if (!other) return 0;
    DWORD process = 0;
    GetWindowThreadProcessId(other, &process);
    AllowSetForegroundWindow(process); // only who was just used by the user may bring a window to the front
    return PostMessageW(other, WM_MESSAGE, message, 0) != 0;
}

// ---- Drawing

// On whole pixels, and never thinner than one.
static bool snap(float x, float y, float w, float h, D2D1_RECT_F *r) {
    if (!drawing || !(w > 0) || !(h > 0)) return false;
    r->left = roundf(x * ui_scale);
    r->top = roundf(y * ui_scale);
    r->right = roundf((x + w) * ui_scale);
    r->bottom = roundf((y + h) * ui_scale);
    if (r->right <= r->left) r->right = r->left + 1;
    if (r->bottom <= r->top) r->bottom = r->top + 1;
    return true;
}

static D2D1_ROUNDED_RECT rounded(D2D1_RECT_F r, float radius) {
    float most = fminf(r.right - r.left, r.bottom - r.top) / 2, k = fminf(radius * ui_scale, most);
    return {r, k, k};
}

static void fill(D2D1_RECT_F r, float radius, ID2D1Brush *with) {
    if (radius > 0) ui_target->FillRoundedRectangle(rounded(r, radius), with);
    else ui_target->FillRectangle(r, with);
}

extern "C" void bu_rect(float x, float y, float w, float h, float radius, uint32_t color) {
    D2D1_RECT_F r;
    if (color >> 24 && snap(x, y, w, h, &r)) fill(r, radius, paint(color));
}

// In lines of one color each: the software renderer's own gradient turns bright pixels under it into white specks.
extern "C" void bu_gradient(float x, float y, float w, float h, float radius, uint32_t top, uint32_t bottom) {
    D2D1_RECT_F r;
    if (!snap(x, y, w, h, &r)) return;
    (void)radius; // nothing round needs one
    const D2D1_COLOR_F a = color_of(top), b = color_of(bottom);
    int rows = (int)(r.bottom - r.top);
    for (int i = 0; i < rows; i++) {
        float t = (i + 0.5f) / (float)rows, k = 1 - t;
        auto part = [&](float from, float to) { return (uint32_t)((from * k + to * t) * 255 + 0.5f); };
        uint32_t color = part(a.a, b.a) << 24 | part(a.r, b.r) << 16 | part(a.g, b.g) << 8 | part(a.b, b.b);
        ui_target->FillRectangle({r.left, r.top + (float)i, r.right, r.top + (float)i + 1}, paint(color));
    }
}

extern "C" void bu_border(float x, float y, float w, float h, float radius, float thick, uint32_t color) {
    D2D1_RECT_F r;
    if (!(color >> 24) || !(thick > 0) || !snap(x, y, w, h, &r)) return;
    float t = fmaxf(1, roundf(thick * ui_scale));
    r = {r.left + t / 2, r.top + t / 2, r.right - t / 2, r.bottom - t / 2};
    if (radius > 0) ui_target->DrawRoundedRectangle(rounded(r, radius - t / 2 / ui_scale), paint(color), t);
    else ui_target->DrawRectangle(r, paint(color), t);
}

extern "C" void bu_line(float x1, float y1, float x2, float y2, float thick, uint32_t color) {
    if (!drawing || !(thick > 0)) return;
    if (y1 == y2) bu_rect(fminf(x1, x2), y1 - thick / 2, fabsf(x2 - x1), thick, 0, color);
    else if (x1 == x2) bu_rect(x1 - thick / 2, fminf(y1, y2), thick, fabsf(y2 - y1), 0, color);
    else ui_target->DrawLine({x1 * ui_scale, y1 * ui_scale}, {x2 * ui_scale, y2 * ui_scale}, paint(color), thick * ui_scale, round_line);
}

extern "C" void bu_circle(float x, float y, float radius, uint32_t color) {
    if (drawing && radius > 0) ui_target->FillEllipse({{x * ui_scale, y * ui_scale}, radius * ui_scale, radius * ui_scale}, paint(color));
}

extern "C" void bu_logo(float x, float y, float size, uint32_t color) {
    if (!drawing || !logo || !(size > 0)) return;
    float k = size * ui_scale / 350; // the letter is 252 wide and 350 high and starts at (128, 84)
    ui_target->SetTransform(D2D1::Matrix3x2F(k, 0, 0, k, x * ui_scale + (49 - 128) * k, y * ui_scale - 84 * k));
    if (color) {
        ui_target->FillGeometry(logo, paint(color));
    } else if (logo_brush) {
        logo_brush->SetOpacity(opacity[opacity_depth]);
        ui_target->FillGeometry(logo, logo_brush);
    }
    ui_target->SetTransform(D2D1::Matrix3x2F::Identity());
}

static uint32_t one_weight(uint32_t weight) { return weight >= 100 && weight <= 900 ? weight : 400; }

extern "C" float bu_text(float x, float y, float w, float h, const uint8_t *text, size_t length, float size, uint32_t weight, uint32_t color, uint32_t flags) {
    wchar_t wide[4096];
    if (!drawing || !(w > 0) || !(h > 0) || !(size > 0)) return 0;
    uint32_t n = widen(text, length, wide, ARRAYSIZE(wide), !(flags & BU_WRAP));
    if (!n) return 0;
    Layout *l = text_layout(wide, n, size * ui_scale, one_weight(weight), ceilf(w * ui_scale + 0.05f), ceilf(h * ui_scale), flags);
    if (!l) return 0;
    if (color >> 24) ui_target->DrawTextLayout({x * ui_scale, y * ui_scale}, l->layout, paint(color), D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    return fminf(l->width / ui_scale, w);
}

extern "C" float bu_text_width(const uint8_t *text, size_t length, float size, uint32_t weight) {
    wchar_t wide[4096];
    uint32_t n = dwrite && size > 0 ? widen(text, length, wide, ARRAYSIZE(wide), true) : 0;
    Layout *l = n ? text_layout(wide, n, size * ui_scale, one_weight(weight), 100000, 1000, 0) : nullptr;
    return l ? l->width / ui_scale : 0;
}

extern "C" float bu_text_height(const uint8_t *text, size_t length, float size, uint32_t weight, float width) {
    wchar_t wide[4096];
    uint32_t n = dwrite && size > 0 && width > 0 ? widen(text, length, wide, ARRAYSIZE(wide), false) : 0;
    Layout *l = n ? text_layout(wide, n, size * ui_scale, one_weight(weight), ceilf(width * ui_scale), 1000, BU_WRAP) : nullptr;
    return l ? ceilf(l->height / ui_scale) : 0;
}

extern "C" void bu_icon(uint32_t glyph, float x, float y, float size, uint32_t color) {
    if (!drawing || !(size > 0) || !glyph || glyph > 0xffff) return;
    wchar_t one = (wchar_t)glyph;
    float px = roundf(size * ui_scale);
    Layout *l = text_layout(&one, 1, px, 0, px, px, BU_CENTER);
    if (l) ui_target->DrawTextLayout({roundf(x * ui_scale), roundf(y * ui_scale)}, l->layout, paint(color));
}

extern "C" void bu_push_clip(float x, float y, float w, float h, float radius) {
    if (!drawing || clip_depth == ARRAYSIZE(clips)) return;
    D2D1_RECT_F r = {0, 0, 0, 0};
    ID2D1RoundedRectangleGeometry *shape = nullptr;
    snap(x, y, w, h, &r); // an empty one hides everything
    if (radius > 0 && r.right > r.left && SUCCEEDED(d2d->CreateRoundedRectangleGeometry(rounded(r, radius), &shape))) {
        auto p = D2D1::LayerParameters1(r, shape);
        ui_target->PushLayer(&p, nullptr);
        shape->Release();
        clips[clip_depth++] = 2;
    } else {
        ui_target->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
        clips[clip_depth++] = 1;
    }
}

extern "C" void bu_pop_clip(void) {
    if (!drawing || !clip_depth) return;
    if (clips[--clip_depth] == 2) ui_target->PopLayer();
    else ui_target->PopAxisAlignedClip();
}

// Each thing drawn gets it, not the group as a whole; that needs no second picture as large as the window.
extern "C" void bu_push_opacity(float o) {
    if (opacity_depth + 1 < ARRAYSIZE(opacity)) {
        opacity[opacity_depth + 1] = opacity[opacity_depth] * fmaxf(0, fminf(o, 1));
        opacity_depth++;
    }
}
extern "C" void bu_pop_opacity(void) { if (opacity_depth) opacity_depth--; }

void ui_picture(ID2D1Bitmap1 *picture, D2D1_RECT_F from, D2D1_RECT_F to, float radius) {
    if (!(radius > 0)) {
        ui_target->DrawBitmap(picture, &to, opacity[opacity_depth], D2D1_INTERPOLATION_MODE_LINEAR, &from);
        return;
    }
    if (!picture_brush) {
        ui_target->CreateBitmapBrush(picture, D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_INTERPOLATION_MODE_LINEAR),
                                     D2D1::BrushProperties(), &picture_brush);
        if (!picture_brush) return;
    }
    float kx = (to.right - to.left) / (from.right - from.left), ky = (to.bottom - to.top) / (from.bottom - from.top);
    picture_brush->SetBitmap(picture);
    picture_brush->SetOpacity(opacity[opacity_depth]);
    picture_brush->SetTransform(D2D1::Matrix3x2F(kx, 0, 0, ky, to.left - from.left * kx, to.top - from.top * ky));
    ui_target->FillRoundedRectangle(rounded(to, radius), picture_brush);
    picture_brush->SetBitmap(nullptr);
}
