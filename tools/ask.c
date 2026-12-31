// Asks a running recorder something, like the app does: ask <0 save, 1 reload, 2 quit>. For tests.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

int wmain(int argc, wchar_t **argv) {
    HWND w = FindWindowW(L"BlipControl", NULL);
    int ok = w && argc == 2 && PostMessageW(w, WM_APP + 100 + _wtoi(argv[1]), 0, 0);
    puts(ok ? "asked" : "no recorder");
    return !ok;
}
