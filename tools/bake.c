// Writes the speech model the way it is used in memory, so that Blip can map the file instead of copying it: bake <file> <baked>
#include <stdio.h>
#include "../voice/bloodvoice.h"

int main(int count, char **words) {
    char error[256] = "";
    if (count == 3 && bv_bake(words[1], words[2], error, sizeof error)) return 0;
    fprintf(stderr, "bake: %s\n", error);
    return 1;
}
