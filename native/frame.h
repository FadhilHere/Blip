// How a clip is put into another shape, such as 9:16. The app makes it (frame.blood); the preview and the new file both follow it.
#pragma once
#include <stdint.h>

// A part of the picture and its place in the new one. All from 0 to 1.
typedef struct BcLayer { float x, y, w, h, to_x, to_y, to_w, to_h; } BcLayer;

typedef struct BcFrame {
    uint32_t width, height; // of the new video, even
    uint32_t blur;          // `back` fills everything, blurred
    uint32_t count;         // of the layers, 1 or 2
    BcLayer back, layers[2];
} BcFrame;
