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
void heap_rest(void);
void logf_(const char *format, ...);
HMONITOR game_monitor(void);
HMONITOR primary_monitor(void);
void control_rec(void);
DWORD control_game(void); // the process of the game that runs, or 0
BOOL ring_there(void); // something is captured, for the replay or for a recording
BOOL recording(void); // video of the last moments is there to be saved
uint32_t bc_record_state(void);

// Sound frames are numbered by time: frame n was heard at n / 48000 seconds.
enum { FROM_PC = 0, FROM_MIC = 1 };
int64_t sound_next(int source);
void sound_get(int source, int64_t at, int frames, float *out); // mono; silence where nothing was recorded

BOOL day_old(FILETIME t);
// Sound of a while ago, packed without loss, in blocks that are numbered by time.
#define PAST_BLOCK 960 // frames
typedef struct Past Past;
Past *past_open(uint32_t channels, int64_t frames);
void past_add(Past *p, int64_t block, const int16_t *samples);
void past_get(const Past *p, int64_t block, int16_t *out); // silence if there was none
void past_clear(Past *p);
void past_close(Past *p);

BOOL set_shape(const wchar_t *path, uint32_t wide, uint32_t high);

// The sound tracks of a clip: the mix of all, then what it is made of, each with the volume it has in the mix.
#define BC_GAME "Game"
#define BC_CHAT "Chat"
#define BC_MIC "Mic"
typedef struct { const char *name; uint32_t volume; } BcMark; // 256 is as recorded
typedef struct Tape Tape; // a recording being written
Tape *tape_open(const wchar_t *path, uint32_t codec); // in place of a short MP4 with the same tracks
BOOL tape_add(Tape *t, uint32_t track, const uint8_t *data, uint32_t size, int64_t from, int64_t to, BOOL key); // 100 ns
BOOL tape_close(Tape *t);
BOOL mend(const wchar_t *path, uint32_t drop); // a recording in fragments becomes an ordinary MP4; without these sound tracks
BOOL finish_clip(const wchar_t *path, uint32_t wide, uint32_t high, const BcMark *marks, int count); // shape and sound tracks

// The microphone without its noise.
typedef struct Cleaner Cleaner;
Cleaner *clean_open(int64_t at);
BOOL clean_learn(Cleaner *c, int64_t from, int64_t to);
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
void overlay_rec(BOOL on); // a recording has started or ended
void overlay_rec_began(void);
void overlay_close(void);

BOOL voice_open(void);
void voice_close(void);
