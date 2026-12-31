// What engine.c, overlay.c and voice.c share.
#pragma once
#include <windows.h>
#include <stdint.h>
#include "engine.h"

#define SECOND 10000000LL // all times are in 100 ns units on the performance counter clock
#define RATE 48000        // sound frames a second

extern BcConfig cfg;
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

BOOL set_shape(const wchar_t *path, uint32_t wide, uint32_t high);

// The microphone without its noise.
typedef struct Cleaner Cleaner;
Cleaner *clean_open(int64_t from, int64_t to);
void clean_next(Cleaner *c, float *out, int frames);
void clean_close(Cleaner *c);

#define CHIME (RATE / 4) // frames in a chime
extern volatile int64_t chime_at; // sound frame when one was started, until it is taken out of the recording
extern const int16_t *volatile chime_samples;
void chime(uint32_t sign);

void tell(uint32_t event); // to Blood, from any thread
BOOL control_open(void);
void control_update(void);
void control_close(void);
void engine_status(BcStatus *s);
extern char phrase[128];
BOOL voice_on(void);

void overlay_open(void);
void overlay_close(void);

BOOL voice_open(void);
void voice_close(void);
