// seticon <exe> <ico>: puts an icon into a finished program, which Blood's build can't do.
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int wmain(int argc, wchar_t **argv) {
    FILE *f = argc == 3 ? _wfopen(argv[2], L"rb") : NULL;
    if (!f) return 2;
    static uint8_t ico[1 << 20], group[6 + 14 * 16];
    size_t size = fread(ico, 1, sizeof ico, f);
    fclose(f);
    uint16_t count;
    memcpy(&count, ico + 4, 2);
    HANDLE u = BeginUpdateResourceW(argv[1], FALSE);
    if (!u || size < 6 || count > 16) return 1;
    memcpy(group, ico, 6);
    for (uint16_t i = 0; i < count; i++) {
        const uint8_t *e = ico + 6 + 16 * i; // the file ends an entry with an offset, a program with a number
        uint32_t bytes, at;
        memcpy(&bytes, e + 8, 4);
        memcpy(&at, e + 12, 4);
        if ((uint64_t)at + bytes > size) return 1;
        uint16_t id = i + 1;
        memcpy(group + 6 + 14 * i, e, 12);
        memcpy(group + 6 + 14 * i + 12, &id, 2);
        if (!UpdateResourceW(u, (LPCWSTR)RT_ICON, MAKEINTRESOURCEW(id), 0, ico + at, bytes)) return 1;
    }
    if (!UpdateResourceW(u, (LPCWSTR)RT_GROUP_ICON, MAKEINTRESOURCEW(1), 0, group, 6 + 14 * count)) return 1;
    return EndUpdateResourceW(u, FALSE) ? 0 : 1;
}
