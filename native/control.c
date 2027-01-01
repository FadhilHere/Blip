// The recorder's hidden window: events for Blood, the tray icon, the hotkey, and what the app's window (another process)
// may see and ask. The app is a process of its own, so that it costs nothing while it is closed.
#define WIN32_LEAN_AND_MEAN
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "internal.h"
#include <psapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <stdlib.h>

#define CONTROL L"BlipControl"
#define COMMAND (WM_APP + 100) // + BC_ASK_..., from the app
#define TRAY (WM_APP + 1)
#define LOOK 1                 // timers
#define STATS 2
#define TRIM 3
#define KEYS_BACK 4
#define SOON 5
#define HOTKEY 1               // and the three after it
#define OPEN_KEY (HOTKEY + 4)
#define REC_KEY (HOTKEY + 5)   // and the three after it
#define PANEL_KEY (HOTKEY + 9)
#define KEYS 10

typedef struct {
    uint32_t size;               // of this struct, so two versions never misread each other
    volatile uint64_t watched;   // GetTickCount64 when the app last looked
    volatile uint64_t closed;    // and when its flyout went away
    BcStatus status;
    char game[64];
    uint32_t second;             // GetTickCount64 / 1000 of the newest entry in loud
    uint8_t loud[BC_SECONDS];    // loudest of each second, at second % BC_SECONDS
    struct { uint32_t verdict; char text[64]; } heard[BC_HEARD];
} Shared;

static HWND window;
static HANDLE mapping, alone;
static Shared *shared;
static uint32_t queue[32], queue_first, queue_count;
static BOOL fast;
static uint32_t wanted;         // seconds of the save being asked for, 0 for all
static UINT taskbar_made;
static NOTIFYICONDATAW icon;
static char last_game[64];
static uint64_t last_game_at;
static DWORD last_game_process, rec_process; // the one whose end ends the recording

void tell(uint32_t event) { PostMessageW(window, WM_APP, event, 0); }

static void push(uint32_t event) {
    if (queue_count < 32) queue[(queue_first + queue_count++) % 32] = event;
}

// ---- Hotkey ----------------------------------------------------------------------------------------------

// Also with Ctrl or Shift held, because games use those to crouch and walk, and to Windows that is another key.
static const UINT held[] = {0, MOD_CONTROL, MOD_SHIFT, MOD_CONTROL | MOD_SHIFT};

static void keys_off(void) {
    for (int i = 0; i < KEYS; i++) UnregisterHotKey(window, HOTKEY + i);
}

static UINT windows_mods(uint32_t m) { return (m & 1 ? MOD_CONTROL : 0) | (m & 2 ? MOD_SHIFT : 0) | (m & 4 ? MOD_ALT : 0); }

// FALSE if another program has it.
static BOOL key_on(int id, uint32_t key, uint32_t mods) {
    return !key || RegisterHotKey(window, id, windows_mods(mods) | MOD_NOREPEAT, key);
}

static void key_held(int id, uint32_t key, uint32_t chosen) {
    UINT mods = windows_mods(chosen);
    if (!key || (!mods && ((key >= '0' && key <= 'Z') || key >= VK_OEM_1 || key == VK_SPACE))) return; // Ctrl+C must stay Ctrl+C
    for (int i = 1; i < 4; i++) if ((mods | held[i]) != mods) RegisterHotKey(window, id + i, mods | held[i] | MOD_NOREPEAT, key);
}

static void keys_on(void) {
    keys_off();
    KillTimer(window, KEYS_BACK);
    BcStatus *s = &shared->status;
    s->open_taken = cfg.tray && !key_on(OPEN_KEY, cfg.open_key, cfg.open_mods);
    s->panel_taken = cfg.tray && !key_on(PANEL_KEY, cfg.panel_key, cfg.panel_mods);
    BOOL saves = cfg.replay || bc_record_state() == BC_REC_ON; // without the replay it marks moments of a recording
    s->key_taken = saves && !key_on(HOTKEY, cfg.key, cfg.key_mods);
    s->rec_taken = !key_on(REC_KEY, cfg.rec_key, cfg.rec_mods);
    if (s->key_taken) logf_("The save key is taken by another program.");
    if (s->rec_taken) logf_("The recording key is taken by another program.");
    // Only now, so that they can't take what was chosen for something else.
    if (saves && !s->key_taken) key_held(HOTKEY, cfg.key, cfg.key_mods);
    if (!s->rec_taken) key_held(REC_KEY, cfg.rec_key, cfg.rec_mods);
}

// ---- Status ----------------------------------------------------------------------------------------------

static float loudness(int source, int count) {
    static float sound[RATE];
    float top = 0;
    sound_get(source, sound_next(source) - count, count, sound);
    for (int i = 0; i < count; i++) top = max(top, fabsf(sound[i]));
    return top;
}

// How loud each second of the replay was, for the picture of it in the app.
static void loud_note(void) {
    uint32_t now = (uint32_t)(GetTickCount64() / 1000);
    if (now == shared->second) return;
    uint8_t v = (uint8_t)(min(loudness(FROM_PC, RATE), 1) * 255);
    uint32_t gone = min(now - shared->second, BC_SECONDS);
    if (gone > 2) memset(shared->loud, 0, BC_SECONDS); // asleep or just started
    for (uint32_t i = 0; i < min(gone, 2); i++) shared->loud[(now - i) % BC_SECONDS] = v;
    shared->second = now;
}

// The title of the game in front. Only the title, the game itself is never touched.
static void game_look(void) {
    HWND front = GetForegroundWindow();
    wchar_t title[64] = L"", class[32] = L"";
    if (!game_monitor()) return;
    GetClassNameW(front, class, 32);
    // A video in a browser is not a game, and its title is nobody's business.
    if (!wcsncmp(class, L"Chrome_WidgetWin", 16) || !wcscmp(class, L"MozillaWindowClass") || !wcscmp(class, L"ApplicationFrameWindow")) return;
    if (!InternalGetWindowText(front, title, 63)) return; // never waits for the game, unlike GetWindowText
    char text[64];
    int n = WideCharToMultiByte(CP_UTF8, 0, title, -1, text, sizeof text, NULL, NULL);
    if (n <= 1) return;
    memcpy(last_game, text, (size_t)n);
    last_game_at = GetTickCount64();
    GetWindowThreadProcessId(front, &last_game_process);
}

// Whether the game is still there. It is only looked up in the list, never opened.
static BOOL runs(DWORD process) {
    DWORD room = 4096, size;
    BOOL found = TRUE;
    DWORD *all = malloc(room * sizeof *all);
    if (all && K32EnumProcesses(all, room * sizeof *all, &size) && size < room * sizeof *all) {
        found = FALSE;
        for (DWORD i = 0; i < size / sizeof *all && !found; i++) found = all[i] == process;
    }
    free(all);
    return found;
}

DWORD control_game(void) {
    DWORD game = last_game_process;
    return game && runs(game) ? game : 0;
}

static void rec_look(void) {
    static uint64_t last;
    if (bc_record_state() != BC_REC_ON || !rec_process || !cfg.rec_stop || GetTickCount64() - last < 900) return;
    last = GetTickCount64();
    if (runs(rec_process)) return;
    logf_("The game closed, so the recording ends.");
    bc_record_end();
}

// What is recorded, as far as it is a game. Call it when a recording starts.
void control_rec(void) {
    game_look();
    rec_process = last_game_process && GetTickCount64() - last_game_at < 30000 ? last_game_process : 0;
    if (!cfg.replay) keys_on();
}

static void look(void) {
    game_look();
    rec_look();
    BcStatus *s = &shared->status;
    s->on = cfg.replay && recording();
    engine_status(s);
    if (ring_there()) loud_note();
    BOOL watched = GetTickCount64() - shared->watched < 3000;
    if (watched) {
        PROCESS_MEMORY_COUNTERS_EX2 memory = {.cb = sizeof memory};
        K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&memory, sizeof memory);
        s->ram = memory.PrivateWorkingSetSize;
        s->pc_level = ring_there() ? loudness(FROM_PC, RATE / 10) : 0;
        s->mic_level = ring_there() && cfg.mic ? loudness(FROM_MIC, RATE / 10) : 0;
        memcpy(shared->game, last_game, sizeof last_game);
    }
    if (watched != fast) SetTimer(window, LOOK, (fast = watched) ? 100 : 1000, NULL);
}

int32_t bc_game(uint8_t *out, size_t size) {
    game_look();
    if (!last_game[0] || GetTickCount64() - last_game_at > 30000) return 0;
    size_t n = min(strlen(last_game), size);
    memcpy(out, last_game, n);
    return (int32_t)n;
}

void bc_reload_soon(void) { SetTimer(window, SOON, 2000, NULL); }

void bc_heard_was(uint32_t verdict, const char *text) {
    if (!shared) return;
    memmove(&shared->heard[1], &shared->heard[0], sizeof shared->heard - sizeof shared->heard[0]);
    shared->heard[0].verdict = verdict;
    strncpy_s(shared->heard[0].text, 64, text, _TRUNCATE);
    shared->status.heard++;
}

// ---- Tray ------------------------------------------------------------------------------------------------

static void tray_show(void) {
    if (!cfg.tray) return;
    icon = (NOTIFYICONDATAW){.cbSize = sizeof icon, .hWnd = window, .uID = 1, .uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP,
                             .uCallbackMessage = TRAY, .uVersion = NOTIFYICON_VERSION_4};
    icon.hIcon = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    if (!icon.hIcon) icon.hIcon = LoadIconW(NULL, MAKEINTRESOURCEW(32512));
    wcscpy_s(icon.szTip, 128, cfg.replay ? L"Blip: replay on" : L"Blip: replay off");
    Shell_NotifyIconW(NIM_ADD, &icon);
    Shell_NotifyIconW(NIM_SETVERSION, &icon);
}

static void tray_menu(int x, int y) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, cfg.replay ? 0 : MF_GRAYED, 1, L"Save clip");
    uint32_t rec = bc_record_state();
    AppendMenuW(menu, rec == BC_REC_ENDING ? MF_GRAYED : 0, 4, rec == BC_REC_NONE ? L"Start recording" : L"Stop recording");
    AppendMenuW(menu, 0, 2, L"Open Blip");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, 0, 3, L"Quit");
    SetMenuDefaultItem(menu, 2, FALSE);
    SetForegroundWindow(window); // or the menu would not close on a click elsewhere
    int chosen = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, x, y, 0, window, NULL);
    PostMessageW(window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (chosen == 1) push(BC_EVENT_SAVE);
    if (chosen == 2) bc_run("--app window");
    if (chosen == 3) PostQuitMessage(0);
    if (chosen == 4) push(BC_EVENT_RECORD);
}

int32_t bc_run(const char *arguments) {
    wchar_t self[1024], line[2200], wide[1024];
    if (!GetModuleFileNameW(NULL, self, 1024) || !MultiByteToWideChar(CP_UTF8, 0, arguments, -1, wide, 1024)) return 0;
    _snwprintf_s(line, 2200, _TRUNCATE, L"\"%s\" %s", self, wide);
    STARTUPINFOW start = {.cb = sizeof start};
    PROCESS_INFORMATION p;
    if (!CreateProcessW(self, line, NULL, NULL, FALSE, 0, NULL, NULL, &start, &p)) return 0;
    AllowSetForegroundWindow(p.dwProcessId);
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    return 1;
}

static LRESULT CALLBACK on_message(HWND w, UINT message, WPARAM a, LPARAM b) {
    if (message == taskbar_made && message) { // Explorer started again and forgot all icons
        tray_show();
        return 0;
    }
    switch (message) {
    case WM_APP: push((uint32_t)a); return 0;
    case WM_HOTKEY:
        if (a == PANEL_KEY) {
            bc_run("--app flyout");
        } else if (a >= REC_KEY) {
            push(BC_EVENT_RECORD);
        } else if (a != OPEN_KEY) {
            push(BC_EVENT_SAVE);
        } else {
            // The same key closes it again.
            HWND app = FindWindowW(L"BlipApp", NULL);
            if (app && app == GetForegroundWindow()) PostMessageW(app, WM_CLOSE, 0, 0);
            else bc_run("--app window");
        }
        return 0;
    case TRAY:
        // The click on the icon has just closed the flyout by itself. Then that was all the user wanted.
        if (LOWORD(b) == NIN_KEYSELECT || (LOWORD(b) == NIN_SELECT && GetTickCount64() - shared->closed > 600)) bc_run("--app flyout");
        if (LOWORD(b) == WM_CONTEXTMENU) tray_menu((short)LOWORD(a), (short)HIWORD(a));
        return 0;
    case COMMAND + BC_ASK_SAVE:
        wanted = (uint32_t)b;
        if (cfg.replay) push(BC_EVENT_SAVE);
        return 0;
    case COMMAND + BC_ASK_RELOAD: push(BC_EVENT_RELOAD); return 0;
    case COMMAND + BC_ASK_RECORD: push(BC_EVENT_RECORD); return 0;
    case COMMAND + BC_ASK_QUIT: PostQuitMessage(0); return 0;
    case COMMAND + BC_ASK_KEYS_OFF: // while the user chooses another key; back by itself if the app dies meanwhile
        keys_off();
        SetTimer(w, KEYS_BACK, 15000, NULL);
        return 0;
    case COMMAND + BC_ASK_KEYS_ON: keys_on(); return 0;
    case COMMAND + BC_ASK_WATCH: look(); return 0;
    case WM_TIMER:
        if (a == LOOK) look();
        if (a == STATS) push(BC_EVENT_STATS);
        if (a == KEYS_BACK) keys_on();
        if (a == SOON) {
            KillTimer(w, SOON);
            push(BC_EVENT_RELOAD);
        }
        if (a == TRIM) {
            // Crust: once, because much is used only while the driver starts. Later it would push the replay out of RAM.
            KillTimer(w, TRIM);
            K32EmptyWorkingSet(GetCurrentProcess());
        }
        return 0;
    case WM_ENDSESSION:
        if (a) bc_stop(); // Windows ends the program when this returns; a clip being written is finished first
        return 0;
    }
    return DefWindowProcW(w, message, a, b);
}

// 0 if another recorder runs already.
BOOL control_open(void) {
    if (cfg.tray) {
        // A recorder that starts again with other settings is still finishing the old one.
        alone = CreateMutexW(NULL, FALSE, L"Local\\BlipRecorder");
        DWORD wait = WaitForSingleObject(alone, cfg.patient ? 20000 : 0);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return FALSE;
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(Shared), L"Local\\BlipStatus");
        if (mapping) shared = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared));
    }
    static Shared own; // tests don't talk to the app
    if (!shared) shared = &own;
    uint64_t watched = shared->watched;
    *shared = (Shared){.size = sizeof(Shared), .watched = watched};
    WNDCLASSW class = {.lpfnWndProc = on_message, .hInstance = GetModuleHandleW(NULL), .lpszClassName = cfg.tray ? CONTROL : L"BlipTest"};
    RegisterClassW(&class);
    taskbar_made = RegisterWindowMessageW(L"TaskbarCreated");
    window = CreateWindowExW(WS_EX_TOOLWINDOW, class.lpszClassName, L"Blip", WS_POPUP, 0, 0, 0, 0, NULL, NULL, class.hInstance, NULL);
    if (!window) return FALSE;
    keys_on();
    tray_show();
    SetTimer(window, LOOK, 1000, NULL);
    SetTimer(window, TRIM, 10000, NULL);
    if (cfg.stats_seconds) SetTimer(window, STATS, cfg.stats_seconds * 1000, NULL);
    return TRUE;
}

void control_update(void) { keys_on(); }

void control_close(void) {
    if (icon.hWnd) Shell_NotifyIconW(NIM_DELETE, &icon);
    keys_off();
    if (window) DestroyWindow(window);
    window = NULL;
    if (mapping) {
        UnmapViewOfFile(shared);
        CloseHandle(mapping);
    }
    shared = NULL;
    if (alone) ReleaseMutex(alone);
}

int32_t bc_next_event(void) {
    MSG m;
    while (!queue_count) {
        if (GetMessageW(&m, NULL, 0, 0) <= 0) return BC_EVENT_QUIT;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    uint32_t event = queue[queue_first];
    queue_first = (queue_first + 1) % 32;
    queue_count--;
    return (int32_t)event;
}

// ---- The app's side --------------------------------------------------------------------------------------

uint32_t bc_wanted(void) {
    uint32_t seconds = wanted;
    wanted = 0;
    return seconds;
}

int32_t bc_ask_save(uint32_t seconds) {
    HWND recorder = FindWindowW(CONTROL, NULL);
    return recorder && PostMessageW(recorder, COMMAND + BC_ASK_SAVE, 0, seconds);
}

int32_t bc_ask(uint32_t what) {
    HWND recorder = FindWindowW(CONTROL, NULL);
    return recorder && PostMessageW(recorder, COMMAND + what, 0, 0);
}

static Shared *peek(void) {
    HANDLE m = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\BlipStatus");
    Shared *s = m ? MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)) : NULL;
    if (m) CloseHandle(m);
    if (s && s->size != sizeof(Shared)) {
        UnmapViewOfFile(s);
        s = NULL;
    }
    return s;
}

int32_t bc_status(BcStatus *out) {
    *out = (BcStatus){0};
    Shared *s = FindWindowW(CONTROL, NULL) ? peek() : NULL;
    if (!s) return 0;
    BOOL slow = GetTickCount64() - s->watched > 2000;
    s->watched = GetTickCount64();
    *out = s->status;
    UnmapViewOfFile(s);
    if (slow) bc_ask(BC_ASK_WATCH);
    return 1;
}

void bc_flyout_closed(void) {
    Shared *s = peek();
    if (!s) return;
    s->closed = GetTickCount64();
    UnmapViewOfFile(s);
}

// How loud the last seconds were, the newest at the end.
int32_t bc_loud(uint8_t *out, size_t size) {
    memset(out, 0, size);
    Shared *s = peek();
    if (!s) return 0;
    for (size_t i = 0; i < min(size, BC_SECONDS); i++) out[size - 1 - i] = s->loud[(s->second - (uint32_t)i) % BC_SECONDS];
    UnmapViewOfFile(s);
    return 1;
}

uint64_t bc_disk_free(const char *folder) {
    wchar_t path[1024];
    ULARGE_INTEGER left = {0};
    if (!MultiByteToWideChar(CP_UTF8, 0, folder, -1, path, 1024)) return 0;
    while (!GetDiskFreeSpaceExW(path, &left, NULL, NULL)) { // up to one that exists
        wchar_t *end = path + wcslen(path);
        while (end > path && *end != L'/' && *end != L'\\') end--;
        if (end == path) return 0;
        *end = 0;
    }
    return left.QuadPart;
}

// Lets the user choose a folder.
int32_t bc_pick_folder(uint8_t *out, size_t size) {
    int n = 0;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog *d = NULL;
    IShellItem *item = NULL;
    wchar_t *path = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d))) {
        d->lpVtbl->SetOptions(d, FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        if (SUCCEEDED(d->lpVtbl->Show(d, GetActiveWindow())) && SUCCEEDED(d->lpVtbl->GetResult(d, &item)) &&
            SUCCEEDED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &path)))
            n = WideCharToMultiByte(CP_UTF8, 0, path, (int)wcslen(path), (char *)out, (int)size, NULL, NULL);
        if (path) CoTaskMemFree(path);
        if (item) item->lpVtbl->Release(item);
        d->lpVtbl->Release(d);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return n;
}

// The game for 0, else the n-th newest thing that was heard, with what was made of it.
int32_t bc_status_text(uint32_t which, uint32_t *verdict, uint8_t *out, size_t size) {
    Shared *s = peek();
    *verdict = 0;
    if (!s || which > BC_HEARD) return 0;
    char text[64];
    memcpy(text, which ? s->heard[which - 1].text : s->game, 64);
    text[63] = 0;
    if (which) *verdict = s->heard[which - 1].verdict;
    UnmapViewOfFile(s);
    size_t n = min(strlen(text), size);
    memcpy(out, text, n);
    return (int32_t)n;
}

// Starts with Windows: 1 on, 0 off, 2 only asks. Returns how it is now.
int32_t bc_autostart(uint32_t set) {
    HKEY key;
    wchar_t self[1024], line[1100];
    if (RegCreateKeyW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", &key)) return 0;
    if (set == 1 && GetModuleFileNameW(NULL, self, 1024)) {
        _snwprintf_s(line, 1100, _TRUNCATE, L"\"%s\" --background", self);
        RegSetValueExW(key, L"Blip", 0, REG_SZ, (const BYTE *)line, (DWORD)(wcslen(line) + 1) * 2);
    }
    if (set == 0) RegDeleteValueW(key, L"Blip");
    BOOL is = !RegQueryValueExW(key, L"Blip", NULL, NULL, NULL, NULL);
    RegCloseKey(key);
    return is;
}

// Answers a command line. The program has no console of its own, so it borrows the one it was started from.
void bc_say(const char *text) {
    DWORD done;
    HANDLE to = GetStdHandle(STD_ERROR_HANDLE);
    if (!to || to == INVALID_HANDLE_VALUE) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        to = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    WriteFile(to, text, (DWORD)strlen(text), &done, NULL);
    WriteFile(to, "\r\n", 2, &done, NULL);
}
