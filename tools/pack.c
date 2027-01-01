// Compresses a file for the installer with what Windows has built in: pack <file> <packed>
#include <windows.h>
#include <compressapi.h>
#include <stdio.h>
#include <stdlib.h>

int wmain(int count, wchar_t **words) {
    FILE *f = count == 3 ? _wfopen(words[1], L"rb") : NULL;
    if (!f) return 1;
    fseek(f, 0, SEEK_END);
    size_t size = (size_t)ftell(f);
    rewind(f);
    void *in = malloc(size), *out = malloc(size + 65536);
    SIZE_T packed = 0;
    COMPRESSOR_HANDLE c;
    DWORD block = 64 << 20;
    if (!in || !out || fread(in, 1, size, f) != size) return 1;
    fclose(f);
    if (!CreateCompressor(COMPRESS_ALGORITHM_LZMS, NULL, &c)) return 1;
    SetCompressorInformation(c, COMPRESS_INFORMATION_CLASS_BLOCK_SIZE, &block, sizeof block);
    if (!Compress(c, in, size, out, size + 65536, &packed)) return 1;
    f = _wfopen(words[2], L"wb");
    return !f || fwrite(out, 1, packed, f) != packed || fclose(f);
}
