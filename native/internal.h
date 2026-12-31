// What engine.c, overlay.c and voice.c share.
#pragma once
#include <windows.h>
#include <stdint.h>
#include "engine.h"

#define SECOND 10000000LL // all times are in 100 ns units on the performance counter clock
#define RATE 48000        // sound frames a second

extern BcConfig cfg;
extern DWORD main_thread;
extern HANDLE stop_event;

int64_t now(void);
void logf_(const char *format, ...);
HMONITOR game_monitor(void);
HMONITOR primary_monitor(void);
BOOL recording(void); // video of the last moments is there to be saved

// Sound frames are numbered by time: frame n was heard at n / 48000 seconds.
enum { FROM_PC = 0, FROM_MIC = 1 };
int64_t sound_next(int source);
void sound_get(int source, int64_t at, int frames, float *out); // mono; silence where nothing was recorded

void overlay_open(void);
void overlay_close(void);

BOOL voice_open(void);
void voice_close(void);
