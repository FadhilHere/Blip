// Installs Blip for one user, without admin rights, and removes it again. The same source makes both programs: the one with
// Blip inside installs, the small one next to the installed Blip removes. `/S` asks nothing and opens nothing. `/update`, from
// Blip itself, asks nothing either, but tells what went wrong and starts Blip again.
// Built by release.sh.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <compressapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <wchar.h>

#define PLACE 1024
#define UNINSTALL L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Blip"
#define RUN L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

static const struct { int id; const wchar_t *name; BOOL packed; } files[] = {
    {101, L"blip.exe"}, {102, L"vcruntime140.dll"}, {103, L"uninstall.exe"}, {104, L"LICENSE.txt"},
    {105, L"voice\\en.tzf", TRUE}, {106, L"voice\\silero_vad.onnx", TRUE}, {107, L"voice\\LICENSES.txt"},
};
enum { FILES = sizeof files / sizeof *files };

static BOOL quiet, update;
static wchar_t folder[PLACE];

static void join(wchar_t *out, const wchar_t *a, const wchar_t *b) { _snwprintf_s(out, PLACE, _TRUNCATE, L"%s\\%s", a, b); }

static int ask(const wchar_t *title, const wchar_t *text, PCWSTR icon, const wchar_t *yes, const wchar_t *no, const wchar_t *check, BOOL *checked) {
    if (quiet) return IDOK;
    TASKDIALOG_BUTTON buttons[] = {{IDOK, yes}, {IDCANCEL, no}};
    TASKDIALOGCONFIG c = {.cbSize = sizeof c, .hInstance = GetModuleHandleW(NULL), .pszWindowTitle = L"Blip", .pszMainInstruction = title,
                          .pszContent = text, .pButtons = buttons, .cButtons = no ? 2 : 1, .nDefaultButton = IDOK,
                          .dwFlags = TDF_ALLOW_DIALOG_CANCELLATION, .pszVerificationText = check};
    if (icon) c.pszMainIcon = icon;
    else {
        c.dwFlags |= TDF_USE_HICON_MAIN;
        c.hMainIcon = LoadImageW(c.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 48, 48, 0);
    }
    int answer = IDCANCEL;
    TaskDialogIndirect(&c, &answer, NULL, checked);
    return answer;
}

static BOOL CALLBACK close_app(HWND w, LPARAM unused) {
    (void)unused;
    wchar_t name[32];
    if (GetClassNameW(w, name, 32) && !wcscmp(name, L"BlipApp")) PostMessageW(w, WM_CLOSE, 0, 0);
    return TRUE;
}

static BOOL is_free(const wchar_t *path) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    return f != INVALID_HANDLE_VALUE || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
}

// Asks a running Blip to end, as its own menu does, and waits for it.
static BOOL stop_blip(void) {
    wchar_t program[PLACE];
    join(program, folder, L"blip.exe");
    for (;;) {
        for (int i = 0; i < 100; i++) {
            HWND control = FindWindowW(L"BlipControl", NULL), app = FindWindowW(L"BlipApp", NULL);
            if (!control && !app && is_free(program)) return TRUE;
            if (i % 20 == 0) {
                EnumWindows(close_app, 0);
                if (control) PostMessageW(control, WM_APP + 102, 0, 0);
            }
            Sleep(100);
        }
        if (quiet || ask(L"Blip is still running", L"Right-click its icon near the clock, choose Quit, then try again.", TD_WARNING_ICON, L"Try again", L"Cancel", NULL, NULL) != IDOK) return FALSE;
    }
}

// What tools/pack.c made small. The caller frees it.
static void *grow(const void *data, DWORD *size) {
    DECOMPRESSOR_HANDLE d;
    SIZE_T all = 0;
    void *out = NULL;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, NULL, &d)) return NULL;
    Decompress(d, data, *size, NULL, 0, &all);
    if (all && all < 1 << 30) out = HeapAlloc(GetProcessHeap(), 0, all);
    if (out && !Decompress(d, data, *size, out, all, &all)) {
        HeapFree(GetProcessHeap(), 0, out);
        out = NULL;
    }
    CloseDecompressor(d);
    *size = (DWORD)all;
    return out;
}

// Returns the size of the file, or 0.
static DWORD unpack(int id, const wchar_t *name, BOOL packed) {
    HRSRC found = FindResourceW(NULL, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    const void *data = found ? LockResource(LoadResource(NULL, found)) : NULL;
    DWORD size = found ? SizeofResource(NULL, found) : 0, done = 0;
    void *grown = NULL;
    if (data && packed) data = grown = grow(data, &size);
    if (!data) return 0;
    wchar_t to[PLACE], fresh[PLACE];
    join(to, folder, name);
    _snwprintf_s(fresh, PLACE, _TRUNCATE, L"%s.new", to);
    HANDLE f = CreateFileW(fresh, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    BOOL good = f != INVALID_HANDLE_VALUE && WriteFile(f, data, size, &done, NULL) && done == size;
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    good = good && MoveFileExW(fresh, to, MOVEFILE_REPLACE_EXISTING);
    if (!good) DeleteFileW(fresh);
    if (grown) HeapFree(GetProcessHeap(), 0, grown);
    return good ? size : 0;
}

static BOOL shortcut_path(const KNOWNFOLDERID *where, wchar_t *out) {
    PWSTR at = NULL;
    BOOL good = SUCCEEDED(SHGetKnownFolderPath(where, 0, NULL, &at));
    if (good) join(out, at, L"Blip.lnk");
    CoTaskMemFree(at);
    return good;
}

static void add_shortcut(const KNOWNFOLDERID *where) {
    wchar_t at[PLACE], program[PLACE];
    IShellLinkW *link = NULL;
    IPersistFile *file = NULL;
    if (!shortcut_path(where, at)) return;
    if (update && GetFileAttributesW(at) == INVALID_FILE_ATTRIBUTES) return; // the user did not want it
    join(program, folder, L"blip.exe");
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link))) return;
    IShellLinkW_SetPath(link, program);
    IShellLinkW_SetWorkingDirectory(link, folder);
    IShellLinkW_SetDescription(link, L"Lightweight game clipper");
    if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&file))) {
        IPersistFile_Save(file, at, TRUE);
        IPersistFile_Release(file);
    }
    IShellLinkW_Release(link);
}

static void remove_shortcut(const KNOWNFOLDERID *where) {
    wchar_t at[PLACE];
    if (shortcut_path(where, at)) DeleteFileW(at);
}

static void put_text(HKEY key, const wchar_t *name, const wchar_t *text) {
    RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)text, (DWORD)(wcslen(text) + 1) * 2);
}

static void put_number(HKEY key, const wchar_t *name, DWORD n) { RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE *)&n, sizeof n); }

// Makes it known to "Installed apps" in Windows.
static void enlist(DWORD bytes) {
    HKEY key;
    wchar_t line[PLACE], program[PLACE], remove[PLACE];
    if (RegCreateKeyW(HKEY_CURRENT_USER, UNINSTALL, &key)) return;
    join(program, folder, L"blip.exe");
    join(remove, folder, L"uninstall.exe");
    put_text(key, L"DisplayName", L"Blip");
    put_text(key, L"DisplayVersion", VERSION);
    put_text(key, L"Publisher", L"FadhilHere");
    put_text(key, L"URLInfoAbout", L"https://github.com/FadhilHere/Blip");
    put_text(key, L"DisplayIcon", program);
    put_text(key, L"InstallLocation", folder);
    _snwprintf_s(line, PLACE, _TRUNCATE, L"\"%s\"", remove);
    put_text(key, L"UninstallString", line);
    _snwprintf_s(line, PLACE, _TRUNCATE, L"\"%s\" /S", remove);
    put_text(key, L"QuietUninstallString", line);
    put_number(key, L"EstimatedSize", bytes / 1024);
    put_number(key, L"NoModify", 1);
    put_number(key, L"NoRepair", 1);
    RegCloseKey(key);
}

static BOOL start(const wchar_t *program, const wchar_t *more, const wchar_t *in) {
    wchar_t line[PLACE * 2];
    _snwprintf_s(line, PLACE * 2, _TRUNCATE, L"\"%s\"%s", program, more);
    STARTUPINFOW s = {.cb = sizeof s};
    PROCESS_INFORMATION p;
    if (!CreateProcessW(program, line, NULL, NULL, FALSE, 0, NULL, in, &s, &p)) return FALSE;
    AllowSetForegroundWindow(p.dwProcessId);
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    return TRUE;
}

static int install(void) {
    wchar_t text[PLACE * 2], path[PLACE], line[PLACE];
    HKEY run;
    BOOL with_windows = FALSE, had_run = !RegGetValueW(HKEY_CURRENT_USER, RUN, L"Blip", RRF_RT_REG_SZ, NULL, NULL, NULL);
    with_windows = had_run;
    _snwprintf_s(text, PLACE * 2, _TRUNCATE, L"Version %s. No admin rights needed.", VERSION);
    BOOL recorded = FindWindowW(L"BlipControl", NULL) != NULL;
    if (!update && ask(L"Install Blip?", text, NULL, L"Install", L"Cancel", L"Start with Windows", &with_windows) != IDOK) return 1;
    if (!stop_blip()) return 1;

    join(path, folder, L"voice");
    int made = SHCreateDirectoryExW(NULL, path, NULL);
    BOOL good = made == ERROR_SUCCESS || made == ERROR_ALREADY_EXISTS || made == ERROR_FILE_EXISTS;
    DWORD bytes = 0;
    for (int i = 0; good && i < FILES; i++) {
        DWORD size = unpack(files[i].id, files[i].name, files[i].packed);
        good = size != 0;
        bytes += size;
    }
    if (!good) {
        ask(L"Couldn't install Blip", L"Check your free disk space and antivirus, then try again.", TD_ERROR_ICON, L"Close", NULL, NULL, NULL);
        return 1;
    }
    add_shortcut(&FOLDERID_Programs);
    add_shortcut(&FOLDERID_Desktop);
    enlist(bytes);
    join(path, folder, L"blip.exe");
    if ((!quiet && !update) || had_run) {
        if (!RegCreateKeyW(HKEY_CURRENT_USER, RUN, &run)) {
            _snwprintf_s(line, PLACE, _TRUNCATE, L"\"%s\" --background", path);
            if (with_windows) put_text(run, L"Blip", line);
            else RegDeleteValueW(run, L"Blip");
            RegCloseKey(run);
        }
    }
    if (quiet) return 0;
    if (update) {
        start(path, recorded ? L"" : L" --app window", folder); // the first one starts the recorder too
        return 0;
    }
    if (ask(L"Blip is installed", L"Press F10 or say \"clip that\" to save a clip.\nPress Alt+B to see your clips.", NULL, L"Open Blip", L"Later", NULL, NULL) == IDOK) start(path, L"", folder);
    return 0;
}

static BOOL delete_soon(const wchar_t *path) {
    for (int i = 0; i < 50; i++) { // a program that just ended is not free at once
        if (DeleteFileW(path) || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) return TRUE;
        Sleep(100);
    }
    return FALSE;
}

// Runs from the temporary folder, because a program can't delete itself. Only files that came with Blip are deleted.
static int uninstall(void) {
    wchar_t path[PLACE], line[PLACE] = L"";
    if (ask(L"Uninstall Blip?", L"Your clips and settings are kept.", NULL, L"Uninstall", L"Cancel", NULL, NULL) != IDOK) return 1;
    if (!stop_blip()) return 1;
    BOOL good = TRUE;
    for (int i = 0; i < FILES; i++) {
        join(path, folder, files[i].name);
        good &= delete_soon(path);
    }
    join(path, folder, L"voice");
    RemoveDirectoryW(path);
    RemoveDirectoryW(folder); // stays if there is something else in it
    remove_shortcut(&FOLDERID_Programs);
    remove_shortcut(&FOLDERID_Desktop);
    DWORD size = sizeof line;
    if (!RegGetValueW(HKEY_CURRENT_USER, RUN, L"Blip", RRF_RT_REG_SZ, NULL, line, &size) && wcsstr(line, folder)) RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN, L"Blip");
    RegDeleteKeyW(HKEY_CURRENT_USER, UNINSTALL);
    ask(good ? L"Blip is uninstalled" : L"Some files couldn't be deleted", good ? L"" : folder, good ? NULL : TD_WARNING_ICON, L"Close", NULL, NULL, NULL);
    return !good;
}

int WINAPI wWinMain(HINSTANCE self, HINSTANCE unused, LPWSTR command, int show) {
    (void)self, (void)unused, (void)command, (void)show;
    int count = 0;
    wchar_t **words = CommandLineToArgvW(GetCommandLineW(), &count), *from = NULL;
    for (int i = 1; words && i < count; i++) {
        if (!wcscmp(words[i], L"/S")) quiet = TRUE;
        if (!wcscmp(words[i], L"/update")) update = TRUE;
        if (!wcscmp(words[i], L"/from") && i + 1 < count) from = words[++i];
    }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FindResourceW(NULL, MAKEINTRESOURCEW(101), (LPCWSTR)RT_RCDATA)) {
        PWSTR programs = NULL;
        if (FAILED(SHGetKnownFolderPath(&FOLDERID_UserProgramFiles, KF_FLAG_CREATE, NULL, &programs))) return 1;
        join(folder, programs, L"Blip");
        CoTaskMemFree(programs);
        return install();
    }
    if (from) {
        wcscpy_s(folder, PLACE, from);
        return uninstall();
    }
    wchar_t me[PLACE], temp[PLACE], copy[PLACE], more[PLACE + 16];
    GetModuleFileNameW(NULL, me, PLACE);
    wcscpy_s(folder, PLACE, me);
    *wcsrchr(folder, L'\\') = 0;
    GetTempPathW(PLACE, temp);
    _snwprintf_s(copy, PLACE, _TRUNCATE, L"%sBlip-uninstall.exe", temp);
    _snwprintf_s(more, PLACE + 16, _TRUNCATE, L" /from \"%s\"%s", folder, quiet ? L" /S" : L"");
    return !(CopyFileW(me, copy, FALSE) && start(copy, more, temp));
}
