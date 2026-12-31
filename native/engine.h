// The Windows side of blip: screen capture, encoding, sound and MP4 files.
// Blood decides what to do and when; everything that touches COM, the GPU or foreign threads stays here.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum {
    BC_EVENT_QUIT = 0,
    BC_EVENT_SAVE = 1,       // the save hotkey was pressed
    BC_EVENT_SAVED = 2,      // a clip was written
    BC_EVENT_SAVE_FAILED = 3,
    BC_EVENT_STATS = 4,      // once per stats interval
    BC_EVENT_HEARD = 5,      // someone spoke, see bc_heard
};

enum { BC_H264 = 0, BC_HEVC = 1, BC_AV1 = 2 };

// The sign over the game
enum { BC_SIGN_OFF = 0, BC_SIGN_READY = 1, BC_SIGN_SAVING = 2, BC_SIGN_SAVED = 3, BC_SIGN_FAILED = 4 };
enum { BC_SHOW_NEVER = 0, BC_SHOW_ON_SAVE = 1, BC_SHOW_ALWAYS = 2 };

// Sounds. AUTO is only in a game that hides the sign.
enum { BC_SOUND_NEVER = 0, BC_SOUND_AUTO = 1, BC_SOUND_ALWAYS = 2 };

typedef struct BcConfig {
    uint32_t fps;
    uint32_t mbps;           // for H.264; HEVC gets two thirds and AV1 half
    uint32_t codec;
    uint32_t seconds;        // length of the replay
    uint32_t mic;            // 1 records the default microphone too
    uint32_t stats_seconds;
    uint32_t voice;
    uint32_t sign;           // BC_SHOW_...
    uint32_t sign_corner;    // 0 top left, 1 top right, 2 bottom left, 3 bottom right
    uint32_t sign_size;      // 0 small, 1 medium
    uint32_t sign_everywhere; // for tests: also without a game
    uint32_t shape_wide;     // the shape new clips are shown in, 0:0 for that of the screen
    uint32_t shape_high;
    uint32_t sound;          // BC_SOUND_...
    uint32_t clean_mic;      // takes steady noise out of the microphone in clips
} BcConfig;

typedef struct BcStats {
    uint64_t private_bytes;
    uint64_t working_set;    // private, what Task Manager shows
    uint64_t ring_bytes;     // encoded video held now
    uint64_t cpu_ms;         // CPU time since the program started
    uint32_t ring_ms;        // length of the video held now
    uint32_t handles;
    uint32_t frames;         // the rest counts since the last call
    uint32_t fresh;
    uint32_t late;
    uint32_t refused;
    uint32_t sessions;       // encoder sessions since the start, 1 if nothing ever broke
    uint32_t rebuilds;       // capture rebuilt with the replay kept
} BcStats;

int32_t bc_start(const BcConfig *config);
int32_t bc_next_event(void);
int32_t bc_save(const char *path, uint32_t seconds);
void bc_stats(BcStats *out);
void bc_stop(void);
void bc_log_open(const char *path);
void bc_log(const char *text);
void bc_sign(uint32_t sign);
int32_t bc_heard(uint8_t *out, size_t size);         // what was said, returns its length
int32_t bc_heard_from_pc(uint8_t *out, size_t size); // what the PC played during it
int32_t bc_shape(const char *path, uint32_t wide, uint32_t high); // changes how a finished clip is shown
void bc_test_sound(uint32_t source, const char *path);
