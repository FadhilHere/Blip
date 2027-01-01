// Finds what Blip does not give back. leak.sh uses it; build it with the line there.
//   leak start <exe> <options>...      prints the number of the new process
//   leak run <process> <name> <rounds> <warm rounds> <limit in MB> <action>...
//                                      does the actions again and again, and fails if more is in use at the end
//   leak jobs <folder with clips> <scratch folder> <rounds> <warm rounds> <limit in MB>
//                                      cuts, shrinks, reframes and remixes in this process, some cancelled
//   leak idle <ms>                     does nothing for a while; a copy named mumble.exe is a voice chat for Blip
//   leak stop <exe>                    ends all processes of exactly this file
// Actions: wait,ms  click,x,y  move,x,y  wheel,x,y,steps  key,vk  minimize  restore  hide  show
//          post,message,w,l (after WM_APP)  rec,order,value (to a recorder)  copy,from,to  delete,pattern
//          spawn,command line
// Ends with 0 if all is fine, 1 if something grew, 2 if the process is gone, 3 if a game runs,
// 5 if a window can be seen, which only BLIP_ON_SCREEN=1 allows.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../native/clips.h"

// Semaphores are not among the handles: the HEVC decoder of Windows leaves one behind each time it is used (HEVCDECODER_STORE.dll
// 2.4.45, also without Blip). Blip makes none itself.
enum { PRIVATE, GPU, HANDLES, GDI, USER, THREADS, SEMAPHORES, KINDS };
static const char *const kinds[KINDS] = {"private MB", "GPU MB", "handles", "GDI", "USER", "threads", "semaphores"};
typedef struct { double of[KINDS]; } Sample;
static BOOL follows;
static int followed;

static DWORD id;
static HANDLE process;
static char program[1200]; // its file
static PDH_HQUERY query;
static PDH_HCOUNTER gpu;

void logf_(const char *format, ...) {
    va_list list;
    va_start(list, format);
    printf("    ");
    vprintf(format, list);
    puts("");
    va_end(list);
}
int64_t now(void) { return (int64_t)GetTickCount64() * 10000; }

static BOOL game_runs(void) {
    PROCESSENTRY32 p = {.dwSize = sizeof p};
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    BOOL found = FALSE;
    for (BOOL more = Process32First(all, &p); more && !found; more = Process32Next(all, &p)) found = !_stricmp(p.szExeFile, "VALORANT-Win64-Shipping.exe");
    CloseHandle(all);
    return found;
}

static void open_process(DWORD which) {
    DWORD size = sizeof program;
    if (process) CloseHandle(process);
    id = which;
    process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, id);
    if (process) QueryFullProcessImageNameA(process, 0, program, &size);
}

// Most settings make the recorder start itself again. The new one is already there, or about to be.
static BOOL follow(void) {
    for (int tries = 0; tries < 30; tries++, Sleep(100)) {
        PROCESSENTRY32 p = {.dwSize = sizeof p};
        DWORD next = 0;
        HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        for (BOOL more = Process32First(all, &p); more && !next; more = Process32Next(all, &p)) {
            char path[1200];
            DWORD size = sizeof path, code = 0;
            HANDLE h = p.th32ProcessID == id ? NULL : OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.th32ProcessID);
            if (h && QueryFullProcessImageNameA(h, 0, path, &size) && !_stricmp(path, program) && GetExitCodeProcess(h, &code) && code == STILL_ACTIVE) next = p.th32ProcessID;
            if (h) CloseHandle(h);
        }
        CloseHandle(all);
        if (next) return open_process(next), process != NULL;
    }
    return FALSE;
}

// Also looks for a game, which needs the GPU more than we do.
static void rest(DWORD ms) {
    static ULONGLONG looked;
    for (ULONGLONG until = GetTickCount64() + ms; ;) {
        ULONGLONG t = GetTickCount64();
        if (t - looked > 3000) {
            looked = t;
            if (game_runs()) puts("A game runs: stopped."), exit(3);
        }
        if (WaitForSingleObject(process, t < until ? (DWORD)min(until - t, 1000) : 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(process, &code);
            if (follows && !code && follow()) { followed++; continue; }
            printf("The process is gone: %lu (0x%lx)\n", code, code), exit(2);
        }
        if (GetTickCount64() >= until) return;
    }
}

static int threads(void) {
    THREADENTRY32 t = {.dwSize = sizeof t};
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    int count = 0;
    for (BOOL more = Thread32First(all, &t); more; more = Thread32Next(all, &t)) count += t.th32OwnerProcessID == id;
    CloseHandle(all);
    return count;
}

// What the graphics driver keeps for it, on the card and off it. Not all of that is in the private bytes.
static double gpu_mb(void) {
    static char room[1 << 18];
    char mine[40];
    snprintf(mine, sizeof mine, "pid_%lu_", id);
    DWORD size = sizeof room, count = 0;
    double sum = 0;
    PdhCollectQueryData(query);
    PDH_FMT_COUNTERVALUE_ITEM_A *items = (void *)room;
    if (PdhGetFormattedCounterArrayA(gpu, PDH_FMT_DOUBLE, &size, &count, items)) return 0;
    for (DWORD i = 0; i < count; i++) if (!strncmp(items[i].szName, mine, strlen(mine))) sum += items[i].FmtValue.doubleValue;
    return sum / 1048576;
}

// How many handles of each kind, to know what to look for.
static void handle_kinds(DWORD of, int *counts, char (*names)[40]) {
    typedef struct { HANDLE handle; ULONG_PTR uses, pointers; ULONG access, type, flags, unused; } One;
    typedef struct { ULONG_PTR count, unused; One all[]; } All;
    typedef struct { USHORT bytes, room; wchar_t *text; BYTE rest[1000]; } Name;
    typedef LONG (WINAPI *Info)(HANDLE, int, void *, ULONG, ULONG *);
    HMODULE ntdll = GetModuleHandleA("ntdll");
    Info of_process = (Info)(void *)GetProcAddress(ntdll, "NtQueryInformationProcess"), of_object = (Info)(void *)GetProcAddress(ntdll, "NtQueryObject");
    HANDLE p = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_DUP_HANDLE, FALSE, of);
    ULONG size = 4 << 20;
    All *all = calloc(1, size);
    memset(counts, 0, 256 * sizeof *counts);
    if (p && of_process(p, 51, all, size, &size) >= 0) {
        for (ULONG_PTR i = 0; i < all->count; i++) {
            ULONG type = all->all[i].type & 255;
            HANDLE mine;
            Name n = {0};
            if (!counts[type]++ && DuplicateHandle(p, all->all[i].handle, GetCurrentProcess(), &mine, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                if (of_object(mine, 2, &n, sizeof n, NULL) >= 0) snprintf(names[type], 40, "%.*ls", n.bytes / 2, n.text);
                CloseHandle(mine);
            }
        }
    }
    free(all);
    if (p) CloseHandle(p);
}

static int counts[256], before[256], looks, warm_looks;
static char names[256][40];

static Sample look(void) {
    if (!looks++) memset(before, 0, sizeof before);
    if (looks == warm_looks + 1) memcpy(before, counts, sizeof counts);
    PROCESS_MEMORY_COUNTERS_EX m = {.cb = sizeof m};
    DWORD handles = 0;
    int semaphores = 0;
    handle_kinds(id, counts, names);
    for (int i = 0; i < 256; i++) if (!strcmp(names[i], "Semaphore")) semaphores = counts[i];
    GetProcessMemoryInfo(process, (void *)&m, sizeof m);
    GetProcessHandleCount(process, &handles);
    return (Sample){{m.PrivateUsage / 1048576.0, gpu_mb(), handles - semaphores, GetGuiResources(process, GR_GDIOBJECTS), GetGuiResources(process, GR_USEROBJECTS), threads(), semaphores}};
}

// What was in use at the quietest moment of the last third, against that of the first third. Work that is
// just going on and comes back to where it was does not count, and neither do the rounds in which caches fill.
static int verdict(const char *name, const Sample *s, int count, int warm, double most, double seconds) {
    double limit[KINDS] = {most, most, 8, 6, 4, 4, 10 * (count - warm)};
    s += warm, count -= warm;
    int third = max(count / 3, 1), bad = 0;
    printf("%-34s", name);
    for (int k = 0; k < KINDS; k++) {
        double first = s[0].of[k], last = s[count - 1].of[k];
        for (int i = 0; i < third; i++) first = min(first, s[i].of[k]), last = min(last, s[count - 1 - i].of[k]);
        BOOL grew = last - first > limit[k];
        bad |= grew;
        printf(k < 2 ? "  %s %.1f%+.1f%s" : "  %s %.0f%+.0f%s", kinds[k], first, last - first, grew ? " GROWS" : "");
    }
    printf("  (%d rounds, %.0f s)  %s\n", count, seconds, bad ? "FAILED" : "ok");
    for (int i = 0; i < 256 && bad; i++) if (counts[i] != before[i]) printf("    %s handles %d%+d\n", names[i], before[i], counts[i] - before[i]);
    return bad;
}

typedef struct { const char *class; HWND window; } Wanted;
static BOOL CALLBACK each_window(HWND h, LPARAM p) {
    Wanted *w = (Wanted *)p;
    DWORD owner = 0;
    char class[64] = "";
    GetWindowThreadProcessId(h, &owner);
    GetClassNameA(h, class, 64);
    if (owner == id && strstr(class, w->class)) w->window = h;
    return !w->window;
}
static HWND find(const char *class) {
    Wanted w = {class, NULL};
    for (int i = 0; i < 100 && !w.window; i++) { // it may just be starting
        if (i) rest(100);
        EnumWindows(each_window, (LPARAM)&w);
    }
    if (!w.window) printf("No window like %s: nothing was tested.\n", class), exit(2);
    return w.window;
}

static BOOL CALLBACK each_visible(HWND h, LPARAM p) {
    DWORD owner = 0;
    RECT r;
    GetWindowThreadProcessId(h, &owner);
    if (owner == id && IsWindowVisible(h) && GetWindowRect(h, &r) && r.right > r.left && MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) *(BOOL *)p = TRUE;
    return TRUE;
}

// The one at the PC would take it for the real Blip.
static void out_of_sight(void) {
    BOOL seen = FALSE;
    EnumWindows(each_visible, (LPARAM)&seen);
    if (seen && !getenv("BLIP_ON_SCREEN")) puts("A test window is on the screen."), exit(5);
}

static void act(const char *what) {
    char copy[1200], *part[4] = {"", "", "", ""};
    snprintf(copy, sizeof copy, "%s", what);
    int parts = 0;
    for (char *p = strtok(copy, ","); p && parts < 4; p = strtok(NULL, ",")) part[parts++] = p;
    const char *a = part[0];
    if (!strcmp(a, "wait")) { rest(atoi(part[1])); return; }
    if (!strcmp(a, "spawn")) {
        STARTUPINFOA how = {.cb = sizeof how};
        PROCESS_INFORMATION made;
        if (!CreateProcessA(NULL, part[1], NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &how, &made)) { printf("can't start %s\n", part[1]); return; }
        CloseHandle(made.hThread);
        CloseHandle(made.hProcess);
        return;
    }
    if (!strcmp(a, "copy")) { if (!CopyFileA(part[1], part[2], FALSE)) printf("can't copy %s\n", part[1]); return; }
    if (!strcmp(a, "delete")) {
        WIN32_FIND_DATAA f;
        char path[1200];
        HANDLE all = FindFirstFileA(part[1], &f);
        if (all == INVALID_HANDLE_VALUE) return;
        int folder = (int)(max(strrchr(part[1], '/'), strrchr(part[1], 92)) - part[1]) + 1;
        do {
            snprintf(path, sizeof path, "%.*s%s", folder, part[1], f.cFileName);
            DeleteFileA(path);
        } while (FindNextFileA(all, &f));
        FindClose(all);
        return;
    }
    if (!strcmp(a, "rec")) { PostMessageW(find("Control"), WM_APP + 100 + atoi(part[1]), 0, atoi(part[2])); return; }
    HWND h = find("Test");
    double scale = GetDpiForWindow(h) / 96.0;
    LPARAM at = MAKELPARAM((int)(atof(part[1]) * scale), (int)(atof(part[2]) * scale));
    if (!strcmp(a, "move")) PostMessageW(h, WM_MOUSEMOVE, 0, at);
    else if (!strcmp(a, "click")) {
        PostMessageW(h, WM_MOUSEMOVE, 0, at);
        rest(50);
        PostMessageW(h, WM_LBUTTONDOWN, 1, at);
        rest(50);
        PostMessageW(h, WM_LBUTTONUP, 0, at);
    } else if (!strcmp(a, "wheel")) {
        POINT p = {(short)LOWORD(at), (short)HIWORD(at)};
        PostMessageW(h, WM_MOUSEMOVE, 0, at);
        ClientToScreen(h, &p);
        int steps = atoi(part[3]);
        for (int i = 0; i < abs(steps); i++) PostMessageW(h, WM_MOUSEWHEEL, MAKEWPARAM(0, steps < 0 ? -120 : 120), MAKELPARAM(p.x, p.y)), rest(50);
    } else if (!strcmp(a, "key")) {
        PostMessageW(h, WM_KEYDOWN, atoi(part[1]), 1);
        PostMessageW(h, WM_KEYUP, atoi(part[1]), 1);
    } else if (!strcmp(a, "post")) PostMessageW(h, WM_APP + atoi(part[1]), atoi(part[2]), atoi(part[3]));
    else if (!strcmp(a, "minimize")) ShowWindowAsync(h, SW_SHOWMINNOACTIVE);
    else if (!strcmp(a, "hide")) ShowWindowAsync(h, SW_HIDE);
    else if (!strcmp(a, "restore") || !strcmp(a, "show")) {
        ShowWindowAsync(h, a[0] == 'r' ? SW_SHOWNOACTIVATE : SW_SHOWNA);
        SetWindowPos(h, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    } else printf("unknown action %s\n", a), exit(4);
}

static int run(int count, char **a) {
    follows = !strcmp(a[0], "recorder"); // whichever of them runs now
    if (follows) snprintf(program, sizeof program, "%s", getenv("LEAK_PROGRAM"));
    if (!follows) open_process(strtoul(a[0], NULL, 10));
    else if (!follow()) return puts("no recorder"), 2;
    if (!process) return puts("no such process"), 2;
    int rounds = atoi(a[2]), warm = warm_looks = atoi(a[3]);
    Sample *s = calloc(rounds, sizeof *s);
    ULONGLONG began = GetTickCount64();
    for (int i = 0; i < rounds; i++) {
        for (int k = 5; k < count; k++) act(a[k]);
        rest(0);
        out_of_sight();
        s[i] = look();
        if (getenv("LEAK_ALL")) printf("  %s %d: %.1f MB, GPU %.1f MB, %.0f handles, %.0f threads\n", a[1], i, s[i].of[PRIVATE], s[i].of[GPU], s[i].of[HANDLES], s[i].of[THREADS]);
        if (s[i].of[PRIVATE] > 3000) return printf("%s: %.0f MB, stopped  FAILED\n", a[1], s[i].of[PRIVATE]), 1;
    }
    if (followed) printf("    started again %d times\n", followed);
    int bad = verdict(a[1], s, rounds, warm, atof(a[4]), (GetTickCount64() - began) / 1e3);
    return bad;
}

// `after` is when it is cancelled, or 0. The new file goes, because a job never writes over one.
static int job(int32_t started, DWORD after, const char *to) {
    uint32_t percent, state;
    if (!started) return puts("a job did not start"), 1;
    if (after) Sleep(after), bc_job_cancel();
    while ((state = bc_job(&percent)) == BC_JOB_RUNNING) rest(5); // it tells the end only once
    DeleteFileA(to);
    if (!after && state != BC_JOB_DONE) return puts("a job failed"), 1;
    return 0;
}

// One with sound tracks that can be mixed again, if there is one.
static BOOL pick(const char *folder, char *path, int size, BcClip *c) {
    char all[1200];
    WIN32_FIND_DATAA f;
    BOOL found = FALSE;
    snprintf(all, sizeof all, "%s/*.mp4", folder);
    HANDLE h = FindFirstFileA(all, &f);
    for (BOOL more = h != INVALID_HANDLE_VALUE; more && !(found && c->stems); more = FindNextFileA(h, &f)) {
        BcClip one;
        snprintf(all, sizeof all, "%s/%s", folder, f.cFileName);
        if (!bc_clip_facts(all, &one) || one.duration_ms < 4000 || (found && !one.stems)) continue;
        found = TRUE, *c = one;
        snprintf(path, size, "%s", all);
    }
    FindClose(h);
    return found;
}

static int jobs(char **a) {
    id = GetCurrentProcessId();
    process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, id);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    char mine[1200], to[1200], from[1200];
    BcClip c;
    snprintf(mine, sizeof mine, "%s/mixed.mp4", a[1]);
    snprintf(to, sizeof to, "%s/made.mp4", a[1]);
    DeleteFileA(to);
    warm_looks = atoi(a[3]);
    int rounds = atoi(a[2]), bad = !pick(a[0], from, sizeof from, &c) || !CopyFileA(from, mine, FALSE);
    Sample *s = calloc(rounds, sizeof *s);
    ULONGLONG began = GetTickCount64();
    // One over a blurred back, and two above each other.
    static const BcFrame frames[2] = {
        {.width = 720, .height = 1280, .blur = 1, .count = 1, .back = {0.34f, 0, 0.32f, 1, 0, 0, 1, 1}, .layers = {{0, 0, 1, 1, 0, 0.34f, 1, 0.32f}}},
        {.width = 720, .height = 1280, .count = 2, .layers = {{0, 0, 0.5f, 0.45f, 0, 0, 1, 0.5f}, {0.5f, 0.5f, 0.5f, 0.45f, 0, 0.5f, 1, 0.5f}}},
    };
    for (int i = 0; i < rounds && !bad; i++) {
        bad |= job(bc_cut(mine, 500, 3500, to), 0, to);
        bad |= job(bc_shrink(mine, 0, 3000, 2000000, to), 0, to);
        bad |= job(bc_shrink(mine, 0, 3000, 2000000, to), 150, to);
        bad |= job(bc_reframe(mine, 0, 3000, &frames[i % 2], to), 0, to);
        bad |= job(bc_reframe(mine, 0, 3000, &frames[i % 2], to), 20 + i * 37 % 300, to);
        for (int k = 0; k < 2; k++) { // a video of three pieces, the second time cancelled
            bc_project_new();
            for (int n = 0; n < 3; n++) {
                bc_project_piece(mine, n * 500, n * 500 + 1000, 100);
                bc_project_effect(n * 500 + 200, n * 500 + 700, 50, 2, 0.5f, 0.5f);
            }
            bc_project_music(mine, 60, 80, 1);
            bad |= job(bc_project_save(1280, 720, 0, to), k ? 20 + i * 53 % 400 : 0, to);
        }
        if (c.stems) bad |= job(bc_remix(mine, 50 + i % 2 * 50, 100, 100), 0, to);
        rest(10000); // Media Foundation and the encoder give back what they used only after a while
        s[i] = look();
        if (getenv("LEAK_ALL")) printf("  jobs %d: %.1f MB, GPU %.1f MB, %.0f handles, %.0f threads\n", i, s[i].of[PRIVATE], s[i].of[GPU], s[i].of[HANDLES], s[i].of[THREADS]);
    }
    DeleteFileA(mine);
    return bad ? puts("jobs: FAILED"), 1 : verdict("cut, shrink, reframe, video, remix", s, rounds, atoi(a[3]), atof(a[4]), (GetTickCount64() - began) / 1e3);
}

static int start(int count, char **a) {
    char line[4000], full[1200];
    GetFullPathNameA(a[0], 1200, full, NULL);
    snprintf(line, sizeof line, "\"%s\"", full);
    for (int i = 1; i < count; i++) snprintf(line + strlen(line), sizeof line - strlen(line), " \"%s\"", a[i]);
    STARTUPINFOA how = {.cb = sizeof how, .dwFlags = STARTF_USESHOWWINDOW, .wShowWindow = SW_SHOWNOACTIVATE};
    PROCESS_INFORMATION made;
    if (!CreateProcessA(NULL, line, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &how, &made)) return puts("0"), 2;
    printf("%lu\n", made.dwProcessId);
    return 0;
}

static int stop(const char *exe) {
    char full[1200], path[1200];
    GetFullPathNameA(exe, 1200, full, NULL);
    PROCESSENTRY32 p = {.dwSize = sizeof p};
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    for (BOOL more = Process32First(all, &p); more; more = Process32Next(all, &p)) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, p.th32ProcessID);
        DWORD size = sizeof path;
        if (h && QueryFullProcessImageNameA(h, 0, path, &size) && !_stricmp(path, full)) TerminateProcess(h, 0);
        if (h) CloseHandle(h);
    }
    CloseHandle(all);
    return 0;
}

int main(int count, char **a) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (count > 2 && !strcmp(a[1], "stop")) return stop(a[2]);
    if (count > 2 && !strcmp(a[1], "idle")) return Sleep(atoi(a[2])), 0;
    if (game_runs()) return puts("A game runs: not started."), 3;
    if (count > 2 && !strcmp(a[1], "start")) return start(count - 2, a + 2);
    PdhOpenQueryA(NULL, 0, &query);
    PdhAddEnglishCounterA(query, "\\GPU Process Memory(*)\\Total Committed", 0, &gpu);
    if (count > 7 && !strcmp(a[1], "run")) return run(count - 2, a + 2);
    if (count == 7 && !strcmp(a[1], "jobs")) return jobs(a + 2);
    return puts("see the top of tools/leak.c"), 4;
}
