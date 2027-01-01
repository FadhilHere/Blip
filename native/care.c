// Blip looks after itself: finds new versions on GitHub and installs them when the user asks, and writes the report that helps
// to find a problem. All of this runs in the app's process, never in the recorder.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <bcrypt.h>
#include <dxgi.h>
#include <share.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winhttp.h>
#include "internal.h"
#include "version.h"

#define PAGE L"https://github.com/FadhilHere/Blip/releases/latest"
#define ASSET "Blip-Setup.exe"
#define MOST (256u << 20) // an installer larger than this is not ours
#define FRESH (12 * 3600 * SECOND) // how long the answer of the last look counts

typedef struct { uint32_t major, minor, patch; } Version;

static volatile LONG state, percent, busy;
static Version found;
static SRWLOCK lock = SRWLOCK_INIT; // for found

static BOOL read_version(const char *text, Version *v) {
    int end = 0;
    return sscanf_s(text, "%4u.%4u.%4u%n", &v->major, &v->minor, &v->patch, &end) == 3 && !text[end];
}

static BOOL newer(Version a, Version b) {
    if (a.major != b.major) return a.major > b.major;
    return a.minor != b.minor ? a.minor > b.minor : a.patch > b.patch;
}

static void is_found(Version v) {
    Version mine = {0};
    read_version(BLIP_VERSION, &mine);
    AcquireSRWLockExclusive(&lock);
    found = v;
    ReleaseSRWLockExclusive(&lock);
    InterlockedExchange(&state, newer(v, mine) ? BC_RELEASE_FOUND : BC_RELEASE_CURRENT);
}

// ---- The network -----------------------------------------------------------------------------------------

typedef struct { HINTERNET session, connection, request; uint64_t length; } Get;

static void get_close(Get *g) {
    if (g->request) WinHttpCloseHandle(g->request);
    if (g->connection) WinHttpCloseHandle(g->connection);
    if (g->session) WinHttpCloseHandle(g->session);
}

// HTTPS only, and WinHTTP follows no redirect away from it.
static BOOL get_open(Get *g, const wchar_t *host, const wchar_t *path) {
    *g = (Get){0};
    g->session = WinHttpOpen(L"Blip", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    if (!g->session) return FALSE;
    WinHttpSetTimeouts(g->session, 10000, 10000, 15000, 30000);
    g->connection = WinHttpConnect(g->session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (g->connection) g->request = WinHttpOpenRequest(g->connection, L"GET", path, NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    if (!g->request || !WinHttpSendRequest(g->request, NULL, 0, NULL, 0, 0, 0) || !WinHttpReceiveResponse(g->request, NULL)) return FALSE;
    DWORD status = 0, size = sizeof status;
    wchar_t length[32];
    WinHttpQueryHeaders(g->request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &size, NULL);
    size = sizeof length;
    if (WinHttpQueryHeaders(g->request, WINHTTP_QUERY_CONTENT_LENGTH, NULL, length, &size, NULL)) g->length = _wcstoui64(length, NULL, 10);
    if (status != 200) logf_("GitHub answered %lu.", status);
    return status == 200;
}

// The text after "name": in JSON, if it is a string.
static BOOL json_text(const char *from, const char *name, char *out, size_t size) {
    char key[64];
    snprintf(key, sizeof key, "\"%s\":", name);
    const char *at = strstr(from, key);
    if (!at) return FALSE;
    at += strlen(key);
    while (*at == ' ') at++;
    if (*at++ != '"') return FALSE;
    size_t n = strcspn(at, "\"\\");
    if (at[n] != '"' || n >= size) return FALSE;
    memcpy(out, at, n);
    out[n] = 0;
    return TRUE;
}

// Asks GitHub for the newest version and the SHA-256 of its installer.
static BOOL latest(Version *v, uint8_t hash[32]) {
    enum { SIZE = 512 << 10 };
    Get g;
    char *text = malloc(SIZE), tag[32], digest[80];
    DWORD n = 0, all = 0;
    BOOL good = text && get_open(&g, L"api.github.com", L"/repos/FadhilHere/Blip/releases/latest");
    while (good && all < SIZE - 1 && (good = WinHttpReadData(g.request, text + all, SIZE - 1 - all, &n)) && n) all += n;
    if (text) {
        get_close(&g);
        text[all] = 0;
    }
    good = good && json_text(text, "tag_name", tag, sizeof tag) && tag[0] == 'v' && read_version(tag + 1, v);
    if (good) {
        const char *asset = strstr(text, "\"name\":\"" ASSET "\"");
        if (!asset) asset = strstr(text, "\"name\": \"" ASSET "\"");
        good = asset && json_text(asset, "digest", digest, sizeof digest) && !strncmp(digest, "sha256:", 7) && strlen(digest) == 7 + 64;
        for (int i = 0; good && i < 32; i++) {
            unsigned byte;
            good = sscanf_s(digest + 7 + i * 2, "%2x", &byte) == 1;
            hash[i] = (uint8_t)byte;
        }
    }
    free(text);
    return good;
}

// ---- Looking for a new version ---------------------------------------------------------------------------

// The answer is kept here, so that GitHub is not asked each time the app opens.
static void memory_path(wchar_t *out, int size) {
    wchar_t data[MAX_PATH] = L".";
    GetEnvironmentVariableW(L"APPDATA", data, MAX_PATH);
    _snwprintf_s(out, size, _TRUNCATE, L"%s\\Blip\\latest.txt", data);
}

static BOOL remembered(Version *v) {
    wchar_t path[MAX_PATH + 32];
    memory_path(path, MAX_PATH + 32);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    FILETIME made, today;
    char text[32] = "";
    DWORD n = 0;
    GetSystemTimeAsFileTime(&today);
    BOOL good = GetFileTime(f, NULL, NULL, &made) && ReadFile(f, text, sizeof text - 1, &n, NULL);
    CloseHandle(f);
    int64_t age = ((int64_t)today.dwHighDateTime << 32 | today.dwLowDateTime) - ((int64_t)made.dwHighDateTime << 32 | made.dwLowDateTime);
    return good && age >= 0 && age < FRESH && read_version(text, v);
}

static void remember(Version v) {
    wchar_t path[MAX_PATH + 32];
    char text[32];
    DWORD n = (DWORD)snprintf(text, sizeof text, "%u.%u.%u", v.major, v.minor, v.patch);
    memory_path(path, MAX_PATH + 32);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    WriteFile(f, text, n, &n, NULL);
    CloseHandle(f);
}

static BOOL temp_folder(wchar_t *out, int size) {
    wchar_t temp[MAX_PATH + 1];
    if (!GetTempPathW(MAX_PATH + 1, temp)) return FALSE;
    _snwprintf_s(out, size, _TRUNCATE, L"%sBlip", temp);
    return CreateDirectoryW(out, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

BOOL day_old(FILETIME t) {
    FILETIME today;
    GetSystemTimeAsFileTime(&today);
    return ((int64_t)today.dwHighDateTime << 32 | today.dwLowDateTime) - ((int64_t)t.dwHighDateTime << 32 | t.dwLowDateTime) > 86400 * SECOND;
}

static void tidy(const wchar_t *folder, const wchar_t *names) {
    wchar_t path[MAX_PATH * 2 + 16];
    _snwprintf_s(path, MAX_PATH * 2 + 16, _TRUNCATE, L"%s\\%s", folder, names);
    WIN32_FIND_DATAW d;
    HANDLE find = FindFirstFileW(path, &d);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        _snwprintf_s(path, MAX_PATH * 2 + 16, _TRUNCATE, L"%s\\%s", folder, d.cFileName);
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { if (day_old(d.ftLastWriteTime)) DeleteFileW(path); }
        else if (!wcscmp(names, L"*") && d.cFileName[0] != '.') tidy(path, L"*.mp4"); // each game has its own
    } while (FindNextFileW(find, &d));
    FindClose(find);
}

// The installers of earlier updates, and the small copies for Discord. Someone may still want to send those of today.
void bc_tidy(void) {
    wchar_t folder[MAX_PATH + 8];
    if (temp_folder(folder, MAX_PATH + 8)) tidy(folder, L"*");
}

static DWORD WINAPI check(void *asked) {
    Version v;
    uint8_t hash[32];
    if (!asked && remembered(&v)) {
        is_found(v);
    } else if (latest(&v, hash)) {
        remember(v);
        is_found(v);
    } else {
        InterlockedExchange(&state, asked ? BC_RELEASE_NO_ANSWER : BC_RELEASE_NONE);
    }
    InterlockedExchange(&busy, 0);
    return 0;
}

// ---- Installing it ---------------------------------------------------------------------------------------

// Writes the installer to a file, and is true only if it is the one that GitHub described.
static BOOL fetch(Version v, const uint8_t wanted[32], const wchar_t *path) {
    wchar_t from[128];
    Get g;
    BCRYPT_HASH_HANDLE sum = NULL;
    uint8_t hash[32], *piece = malloc(1 << 16);
    uint64_t all = 0;
    DWORD n = 0, done;
    _snwprintf_s(from, 128, _TRUNCATE, L"/FadhilHere/Blip/releases/download/v%u.%u.%u/Blip-Setup.exe", v.major, v.minor, v.patch);
    BOOL good = get_open(&g, L"github.com", from) && piece && !BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &sum, NULL, 0, NULL, 0, 0);
    HANDLE f = good ? CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL) : INVALID_HANDLE_VALUE;
    good = good && f != INVALID_HANDLE_VALUE;
    while (good && (good = WinHttpReadData(g.request, piece, 1 << 16, &n)) && n) {
        all += n;
        good = all <= MOST && !BCryptHashData(sum, piece, n, 0) && WriteFile(f, piece, n, &done, NULL) && done == n;
        if (g.length) InterlockedExchange(&percent, (LONG)min(100, all * 100 / g.length));
    }
    if (!good) logf_("The update could not be downloaded (error %lu).", GetLastError());
    if (good && (BCryptFinishHash(sum, hash, 32, 0) || memcmp(hash, wanted, 32))) {
        logf_("The downloaded update is damaged, so it is not used.");
        good = FALSE;
    }
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (sum) BCryptDestroyHash(sum);
    get_close(&g);
    free(piece);
    if (!good) DeleteFileW(path);
    return good;
}

static DWORD WINAPI get(void *unused) {
    (void)unused;
    Version v;
    uint8_t hash[32];
    wchar_t folder[MAX_PATH + 8], path[MAX_PATH + 64], line[MAX_PATH + 80];
    BOOL good = temp_folder(folder, MAX_PATH + 8) && latest(&v, hash);
    if (good) {
        is_found(v); // maybe there is one that is newer still
        InterlockedExchange(&state, BC_RELEASE_LOADING);
        _snwprintf_s(path, MAX_PATH + 64, _TRUNCATE, L"%s\\Blip-Setup-%u.%u.%u.exe", folder, v.major, v.minor, v.patch);
        good = fetch(v, hash, path);
    }
    if (!good) {
        InterlockedExchange(&state, BC_RELEASE_NOT_LOADED);
    } else {
        // It closes Blip, puts the new one in its place and starts it again.
        STARTUPINFOW start = {.cb = sizeof start};
        PROCESS_INFORMATION p;
        _snwprintf_s(line, MAX_PATH + 80, _TRUNCATE, L"\"%s\" /update", path);
        logf_("Updating to %u.%u.%u.", v.major, v.minor, v.patch);
        good = CreateProcessW(path, line, NULL, NULL, FALSE, 0, NULL, folder, &start, &p);
        if (good) {
            AllowSetForegroundWindow(p.dwProcessId);
            CloseHandle(p.hThread);
            CloseHandle(p.hProcess);
        } else {
            logf_("Windows did not start the installer (error %lu).", GetLastError());
        }
        InterlockedExchange(&state, good ? BC_RELEASE_STARTED : BC_RELEASE_REFUSED);
    }
    InterlockedExchange(&busy, 0);
    return 0;
}

static void begin(LPTHREAD_START_ROUTINE what, void *with, LONG now_state) {
    if (InterlockedCompareExchange(&busy, 1, 0)) return;
    InterlockedExchange(&percent, 0);
    LONG before = InterlockedExchange(&state, now_state);
    HANDLE t = CreateThread(NULL, 0, what, with, 0, NULL);
    if (t) {
        CloseHandle(t);
    } else {
        InterlockedExchange(&state, before);
        InterlockedExchange(&busy, 0);
    }
}

void bc_release_check(uint32_t asked) { begin(check, (void *)(uintptr_t)asked, asked ? BC_RELEASE_CHECKING : BC_RELEASE_NONE); }

void bc_release_get(void) { begin(get, NULL, BC_RELEASE_LOADING); }

uint32_t bc_release_state(uint32_t *done, uint32_t *major, uint32_t *minor, uint32_t *patch) {
    AcquireSRWLockShared(&lock);
    *major = found.major, *minor = found.minor, *patch = found.patch;
    ReleaseSRWLockShared(&lock);
    *done = (uint32_t)percent;
    return (uint32_t)state;
}

void bc_release_page(void) { ShellExecuteW(NULL, L"open", PAGE, NULL, NULL, SW_SHOWNORMAL); }

int32_t bc_version(uint8_t *out, size_t size) {
    size_t n = min(strlen(BLIP_VERSION), size);
    memcpy(out, BLIP_VERSION, n);
    return (int32_t)n;
}

// ---- The report ------------------------------------------------------------------------------------------

// Writes text without the name of the user's folder, which is often a real name.
static BOOL write_private(FILE *to, const char *text, size_t length) {
    char home[512] = "";
    wchar_t wide[256];
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", wide, 256);
    if (n && n < 256) WideCharToMultiByte(CP_UTF8, 0, wide, -1, home, sizeof home, NULL, NULL);
    const char *slash = strrchr(home, '\\'), *name = slash ? slash + 1 : "";
    size_t size = strlen(name);
    for (size_t i = 0; i < length;) {
        if (size && i >= 6 && i + size <= length && (text[i - 1] == '\\' || text[i - 1] == '/') && !_strnicmp(text + i - 6, "Users", 5) &&
            !_strnicmp(text + i, name, size)) {
            fputs("...", to);
            i += size;
        } else {
            fputc(text[i++], to);
        }
    }
    return !ferror(to);
}

static void add_file(FILE *to, const wchar_t *name, size_t most) {
    wchar_t path[MAX_PATH + 32], data[MAX_PATH] = L".";
    FILE *f = NULL;
    GetEnvironmentVariableW(L"APPDATA", data, MAX_PATH);
    _snwprintf_s(path, MAX_PATH + 32, _TRUNCATE, L"%s\\Blip\\%s", data, name);
    fprintf(to, "\r\n---- %ls\r\n", name);
    if (!(f = _wfsopen(path, L"rb", _SH_DENYNO))) {
        fputs("(none)\r\n", to);
        return;
    }
    char *text = malloc(most);
    _fseeki64(f, 0, SEEK_END);
    int64_t size = _ftelli64(f), from = max(0, size - (int64_t)most);
    _fseeki64(f, from, SEEK_SET);
    size_t n = text ? fread(text, 1, most, f) : 0, skip = 0;
    if (from) while (skip < n && text[skip++] != '\n') {} // not half a line
    write_private(to, text + skip, n - skip);
    free(text);
    fclose(f);
}

// What helps to find a problem, in one file: the version, the PC, the settings and the end of the log.
int32_t bc_report(const char *path) {
    wchar_t wide[1024];
    FILE *f = NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1024) || _wfopen_s(&f, wide, L"wb") || !f) return 0;
    OSVERSIONINFOW os = {.dwOSVersionInfoSize = sizeof os};
    LONG(WINAPI *real_version)(OSVERSIONINFOW *) = (void *)GetProcAddress(GetModuleHandleW(L"ntdll"), "RtlGetVersion");
    if (real_version) real_version(&os);
    MEMORYSTATUSEX ram = {.dwLength = sizeof ram};
    GlobalMemoryStatusEx(&ram);
    fprintf(f, "Blip %s\r\nWindows %lu.%lu.%lu, %lu threads, %llu MB RAM\r\n", BLIP_VERSION, os.dwMajorVersion, os.dwMinorVersion, os.dwBuildNumber,
            GetActiveProcessorCount(ALL_PROCESSOR_GROUPS), ram.ullTotalPhys >> 20);
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *card = NULL;
    if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory))) {
        for (UINT i = 0; SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, i, &card)); i++) {
            DXGI_ADAPTER_DESC1 d;
            LARGE_INTEGER driver = {0};
            IDXGIAdapter1_GetDesc1(card, &d);
            IDXGIAdapter1_CheckInterfaceSupport(card, &IID_IDXGIDevice, &driver);
            if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                fprintf(f, "Card: %ls, %llu MB, driver %u.%u.%u.%u\r\n", d.Description, (unsigned long long)d.DedicatedVideoMemory >> 20,
                        HIWORD(driver.HighPart), LOWORD(driver.HighPart), HIWORD(driver.LowPart), LOWORD(driver.LowPart));
            IDXGIAdapter1_Release(card);
        }
        IDXGIFactory1_Release(factory);
    }
    DISPLAY_DEVICEW screen = {.cb = sizeof screen};
    for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &screen, 0); i++) {
        DEVMODEW mode = {.dmSize = sizeof mode};
        if ((screen.StateFlags & DISPLAY_DEVICE_ACTIVE) && EnumDisplaySettingsW(screen.DeviceName, ENUM_CURRENT_SETTINGS, &mode))
            fprintf(f, "Screen: %lux%lu at %lu Hz%s, on %ls\r\n", mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency,
                    screen.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE ? ", primary" : "", screen.DeviceString);
    }
    add_file(f, L"settings.txt", 16 << 10);
    add_file(f, L"blip.log", 256 << 10);
    BOOL good = !ferror(f);
    return !fclose(f) && good;
}
