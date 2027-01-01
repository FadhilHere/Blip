// What the editor needs for its music: how loud a file is, as bars, and the window of Windows to choose one.
#define UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <math.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdlib.h>
#include <string.h>
#include "ui.h"

// In ui.cpp.
extern uint64_t ui_frame;
void ui_poke(void);
// In ui_video.cpp.
bool media_start(void);
bool to_wide(const uint8_t *path, size_t length, wchar_t *out);
bool same_path(const wchar_t *a, const wchar_t *b);

#define PATH 1024
#define SECOND 10000000ll

template <class T> static void drop(T *&p) { if (p) { p->Release(); p = nullptr; } }

// ---- How loud a file is

#define STEP (SECOND / 20)     // one value for each
#define MOST (3 * 3600 * 20)   // three hours
#define MORE (30 * 20)         // is read beyond what is asked, as a video that is being made grows

struct Wave {
    wchar_t path[PATH];        // empty: free
    uint8_t *loud;             // 0 to 255
    uint32_t count, room, want;
    bool over;                 // that is the whole file
    uint64_t used;
    uint32_t serial;
};

static Wave waves[2];
static SRWLOCK wave_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE wave_work = CONDITION_VARIABLE_INIT, wave_idle = CONDITION_VARIABLE_INIT;
static HANDLE wave_thread;
static bool wave_quit;
static wchar_t wave_busy[PATH]; // the file open now
static uint32_t wave_serial;

static void wave_free(Wave &w) {
    free(w.loud);
    w = {};
}

// Adds what there is from w.count on. Comes and goes with the lock. The file is only open in here.
static void wave_read(Wave &w) {
    const uint32_t serial = w.serial;
    uint32_t at = w.count;
    wcscpy_s(wave_busy, w.path);
    ReleaseSRWLockExclusive(&wave_lock);
    IMFByteStream *bytes = nullptr;
    IMFSourceReader *reader = nullptr;
    IMFMediaType *type = nullptr;
    UINT32 rate = 0, channels = 0;
    const DWORD stream = MF_SOURCE_READER_FIRST_AUDIO_STREAM;
    bool good = media_start() && SUCCEEDED(MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, wave_busy, &bytes)) &&
                SUCCEEDED(MFCreateSourceReaderFromByteStream(bytes, nullptr, &reader)) && SUCCEEDED(MFCreateMediaType(&type));
    if (good) {
        reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        good = SUCCEEDED(reader->SetStreamSelection(stream, TRUE)) && SUCCEEDED(reader->SetCurrentMediaType(stream, nullptr, type));
    }
    if (good && at) {
        PROPVARIANT v = {};
        v.vt = VT_I8;
        v.hVal.QuadPart = at * STEP;
        good = SUCCEEDED(reader->SetCurrentPosition(GUID_NULL, v));
    }
    float sum = 0;
    uint32_t n = 0;
    bool over = !good;
    AcquireSRWLockExclusive(&wave_lock);
    while (!over && !wave_quit && w.serial == serial && at < w.want) {
        ReleaseSRWLockExclusive(&wave_lock);
        uint8_t found[256];
        uint32_t count = 0;
        while (!over && !count) {
            IMFSample *sample = nullptr;
            IMFMediaBuffer *data = nullptr;
            DWORD flags = 0, size;
            LONGLONG time;
            BYTE *from;
            if (FAILED(reader->ReadSample(stream, 0, nullptr, &flags, &time, &sample)) || flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) over = true;
            if (sample && (!channels || flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) {
                drop(type);
                if (SUCCEEDED(reader->GetCurrentMediaType(stream, &type))) {
                    type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
                    type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
                }
                if (!rate || !channels) { channels = 0; over = true; }
            }
            if (sample && channels && SUCCEEDED(sample->ConvertToContiguousBuffer(&data)) && SUCCEEDED(data->Lock(&from, nullptr, &size))) {
                const float *s = (const float *)from;
                const uint32_t each = rate / (uint32_t)(SECOND / STEP) * channels;
                for (uint32_t i = 0; i < size / 4; i++) {
                    sum += s[i] * s[i];
                    if (++n < each) continue;
                    if (count < sizeof found) found[count++] = (uint8_t)fminf(sqrtf(sum / (float)n) * 255 * 1.41f + 0.5f, 255); // a full sine is 1
                    sum = 0;
                    n = 0;
                }
                data->Unlock();
            }
            drop(data);
            drop(sample);
        }
        AcquireSRWLockExclusive(&wave_lock);
        if (w.serial != serial) break; // dropped meanwhile
        if (w.count + count > w.room) {
            uint8_t *more = (uint8_t *)realloc(w.loud, w.room + 4096);
            if (!more) break;
            w.loud = more;
            w.room += 4096;
        }
        memcpy(w.loud + w.count, found, count);
        at = w.count += count;
    }
    if (w.serial == serial && (over || at >= MOST)) w.over = true;
    ReleaseSRWLockExclusive(&wave_lock);
    drop(type);
    drop(reader);
    if (bytes) bytes->Close();
    drop(bytes);
    AcquireSRWLockExclusive(&wave_lock);
    wave_busy[0] = 0;
    WakeAllConditionVariable(&wave_idle);
    ui_poke();
}

static DWORD WINAPI wave_main(void *) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    AcquireSRWLockExclusive(&wave_lock);
    while (!wave_quit) {
        Wave *next = nullptr;
        for (auto &w : waves) if (w.path[0] && !w.over && w.count < w.want && (!next || w.used > next->used)) next = &w;
        if (next) wave_read(*next);
        else SleepConditionVariableSRW(&wave_work, &wave_lock, INFINITE, 0);
    }
    ReleaseSRWLockExclusive(&wave_lock);
    CoUninitialize();
    return 0;
}

// The file must be free when this returns.
void wave_forget(const wchar_t *path) {
    AcquireSRWLockExclusive(&wave_lock);
    for (auto &w : waves) if (w.path[0] && same_path(w.path, path)) wave_free(w);
    while (wave_thread && same_path(wave_busy, path)) {
        SetThreadPriority(wave_thread, THREAD_PRIORITY_NORMAL);
        SleepConditionVariableSRW(&wave_idle, &wave_lock, INFINITE, 0);
        SetThreadPriority(wave_thread, THREAD_PRIORITY_LOWEST);
    }
    ReleaseSRWLockExclusive(&wave_lock);
}

void wave_stop(void) {
    if (wave_thread) {
        AcquireSRWLockExclusive(&wave_lock);
        wave_quit = true;
        ReleaseSRWLockExclusive(&wave_lock);
        WakeAllConditionVariable(&wave_work);
        SetThreadPriority(wave_thread, THREAD_PRIORITY_NORMAL);
        WaitForSingleObject(wave_thread, INFINITE);
        CloseHandle(wave_thread);
        wave_thread = nullptr;
        wave_quit = false;
    }
    for (auto &w : waves) wave_free(w);
}

extern "C" int32_t bu_wave(const uint8_t *path, size_t length, uint32_t ms, float x, float y, float w, float h, uint32_t color) {
    wchar_t name[PATH];
    if (!(w > 0) || !(h > 0) || !ms || !to_wide(path, length, name)) return 0;
    AcquireSRWLockExclusive(&wave_lock);
    Wave *t = &waves[0];
    for (auto &k : waves) {
        if (same_path(k.path, name)) { t = &k; break; }
        if (k.used < t->used) t = &k;
    }
    if (!same_path(t->path, name)) {
        wave_free(*t);
        wcscpy_s(t->path, name);
        t->serial = ++wave_serial;
    }
    t->used = ui_frame;
    uint32_t need = (uint32_t)((uint64_t)ms * 10000 / STEP) + 1;
    if (need > MOST) need = MOST;
    if (need > t->want) t->want = need + MORE;
    if (!t->over && t->count < t->want) {
        if (!wave_thread) wave_thread = CreateThread(nullptr, 0, wave_main, nullptr, 0, nullptr);
        WakeConditionVariable(&wave_work);
    }
    bool there = t->count && (t->over || t->count >= need || t->count >= MORE); // with that much the rest may follow
    if (there) {
        uint8_t most = 26; // the loudest place fills the height, but silence stays small
        for (uint32_t i = 0; i < t->count; i++) if (t->loud[i] > most) most = t->loud[i];
        const float pitch = 4, bar = 2, each = (float)ms * 10000 / (float)STEP * pitch / w; // values under one bar
        for (uint32_t i = 0; (float)(i + 1) * pitch <= w + 0.5f; i++) {
            uint32_t a = (uint32_t)((float)i * each), b = (uint32_t)((float)(i + 1) * each);
            if (a >= t->count) break;
            if (b <= a) b = a + 1;
            float sum = 0;
            uint32_t n = 0;
            for (uint32_t k = a; k < b && k < t->count; k++, n++) sum += (float)t->loud[k];
            float high = fmaxf(2, powf(sum / (float)n / (float)most, 0.8f) * h);
            high = fminf(high, h);
            bu_rect(x + (float)i * pitch, y + (h - high) / 2, bar, high, 0, color);
        }
    }
    ReleaseSRWLockExclusive(&wave_lock);
    return there;
}

// ---- Choosing one

static HANDLE choose_thread;
static DWORD choose_id;
static volatile LONG choosing;  // the dialog is open
static SRWLOCK chosen_lock = SRWLOCK_INIT;
static wchar_t chosen[PATH];

// Not every PC can play this one; the part of Windows for it is an extra.
static bool reads_ogg(void) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows Media Foundation\\ByteStreamHandlers\\.ogg", 0, KEY_READ, &key)) return false;
    RegCloseKey(key);
    return true;
}

static DWORD WINAPI choose_main(void *owner) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    IFileOpenDialog *dialog = nullptr;
    IShellItem *item = nullptr;
    wchar_t *path = nullptr;
    const COMDLG_FILTERSPEC filter = {L"Music", reads_ogg() ? L"*.mp3;*.m4a;*.aac;*.wav;*.flac;*.wma;*.ogg" : L"*.mp3;*.m4a;*.aac;*.wav;*.flac;*.wma"};
    FILEOPENDIALOGOPTIONS options;
    if (com && SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        static const GUID own = {0x6d1c0a52, 0x3a5e, 0x4b0e, {0x9f, 0x0b, 0x52, 0x1c, 0x7e, 0x6a, 0x44, 0x10}}; // it remembers the last folder for music
        dialog->SetClientGuid(own);
        dialog->SetFileTypes(1, &filter);
        dialog->SetTitle(L"Choose music");
        if (SUCCEEDED(dialog->GetOptions(&options))) dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_NOCHANGEDIR);
        PWSTR music = nullptr;
        IShellItem *folder = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music, 0, nullptr, &music)) && SUCCEEDED(SHCreateItemFromParsingName(music, nullptr, IID_PPV_ARGS(&folder)))) dialog->SetDefaultFolder(folder);
        drop(folder);
        CoTaskMemFree(music);
        if (SUCCEEDED(dialog->Show((HWND)owner)) && SUCCEEDED(dialog->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && wcslen(path) < PATH) {
            AcquireSRWLockExclusive(&chosen_lock);
            wcscpy_s(chosen, path);
            ReleaseSRWLockExclusive(&chosen_lock);
        }
    }
    CoTaskMemFree(path);
    drop(item);
    drop(dialog);
    if (com) CoUninitialize();
    InterlockedExchange(&choosing, 0);
    ui_poke();
    return 0;
}

extern "C" void bu_choose_sound(void) {
    HWND owner = nullptr; // the window of the app, which belongs to this thread
    EnumThreadWindows(GetCurrentThreadId(), [](HWND h, LPARAM out) -> BOOL {
        wchar_t name[8] = {};
        GetClassNameW(h, name, 5);
        if (!IsWindowVisible(h) || wcscmp(name, L"Blip")) return TRUE;
        *(HWND *)out = h;
        return FALSE;
    }, (LPARAM)&owner);
    if (!owner || InterlockedExchange(&choosing, 1)) return;
    if (choose_thread) CloseHandle(choose_thread);
    choose_thread = CreateThread(nullptr, 0, choose_main, owner, 0, &choose_id);
    if (!choose_thread) InterlockedExchange(&choosing, 0);
}

extern "C" size_t bu_chosen(uint8_t *out, size_t room) {
    AcquireSRWLockExclusive(&chosen_lock);
    int n = chosen[0] && out ? WideCharToMultiByte(CP_UTF8, 0, chosen, (int)wcslen(chosen), (char *)out, room < 65536 ? (int)room : 65536, nullptr, nullptr) : 0;
    if (out) chosen[0] = 0;
    ReleaseSRWLockExclusive(&chosen_lock);
    return n > 0 ? (size_t)n : 0;
}

// The app closes: cancels the dialog, and waits for it only for a moment. It talks to our window while it goes, so messages
// have to go on here.
void choose_stop(void) {
    if (!choose_thread) return;
    const ULONGLONG until = GetTickCount64() + 2000;
    while (choosing && GetTickCount64() < until) {
        EnumThreadWindows(choose_id, [](HWND h, LPARAM) -> BOOL { if (IsWindowVisible(h)) PostMessageW(h, WM_COMMAND, IDCANCEL, 0); return TRUE; }, 0);
        if (MsgWaitForMultipleObjects(1, &choose_thread, FALSE, 50, QS_SENDMESSAGE) == WAIT_OBJECT_0) break;
        MSG m;
        PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
    CloseHandle(choose_thread);
    choose_thread = nullptr;
    chosen[0] = 0;
}
