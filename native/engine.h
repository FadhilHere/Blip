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
    BC_EVENT_RELOAD = 6,     // the app changed the settings
    BC_EVENT_RECORD = 7,     // start a recording, or stop the one that runs
    BC_EVENT_RECORDED = 8,   // a recording was written
    BC_EVENT_RECORD_FAILED = 9,
};

enum { BC_H264 = 0, BC_HEVC = 1, BC_AV1 = 2 };

// The sign over the game
enum { BC_SIGN_OFF = 0, BC_SIGN_READY = 1, BC_SIGN_SAVING = 2, BC_SIGN_SAVED = 3, BC_SIGN_FAILED = 4 };
enum { BC_SHOW_NEVER = 0, BC_SHOW_ON_SAVE = 1, BC_SHOW_ALWAYS = 2 };

// Sounds. AUTO is only in a game that hides the sign.
enum { BC_SOUND_NEVER = 0, BC_SOUND_AUTO = 1, BC_SOUND_ALWAYS = 2 };

// What is recorded of the PC. Without a game it is always everything.
enum { BC_PC_ALL = 0, BC_PC_GAME_CHAT = 1, BC_PC_GAME = 2 };

typedef struct BcConfig {
    uint32_t fps;
    uint32_t mbps;           // 0 chooses, see bc_auto_mbps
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
    uint32_t mic_volume;     // percent, in clips
    uint32_t pc_volume;
    uint32_t height;         // of the video, 0 for that of the screen; never larger than the screen
    uint32_t key;            // virtual key that saves, 0 for none
    uint32_t key_mods;       // 1 Ctrl, 2 Shift, 4 Alt
    uint32_t open_key;       // opens the app, the same way
    uint32_t open_mods;
    uint32_t replay;         // 0 only shows the tray icon
    uint32_t tray;           // 0 in tests: no icon, no app
    uint32_t patient;        // waits for an older recorder to end
    uint32_t tracks;         // game, voice chat and microphone also on their own
    uint32_t chime_volume;   // percent, of Blip's own sounds
    uint32_t rec_key;        // starts and stops a recording, the same way
    uint32_t rec_mods;
    uint32_t panel_key;      // opens the flyout
    uint32_t panel_mods;
    uint32_t rec_stop;       // ends a recording when its game closes
    uint32_t pc_sound;       // BC_PC_...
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

// What the app may see of the recorder, and ask of it
typedef struct BcStatus {
    uint64_t ram;            // private working set in bytes
    uint64_t ring_bytes;
    uint32_t on;             // a clip could be saved now
    uint32_t ring_ms;
    uint32_t width, height, fps, codec, kbps; // of the video
    uint32_t saved, failed;  // clips since the start
    uint32_t heard;          // counts bc_heard_was
    uint32_t voice;          // listens
    uint32_t key_taken;      // the save key belongs to another program
    uint32_t open_taken;     // and the one that opens the app
    uint32_t rec_taken, panel_taken; // the same for the other two
    uint32_t rec;            // BC_REC_...
    uint32_t rec_ms;         // length of the recording so far
    uint32_t recorded, rec_failed; // recordings since the start
    uint32_t unused;
    uint64_t rec_bytes;      // and the size of the one that runs
    float pc_level, mic_level; // loudest of the last moment, 0 to 1
} BcStatus;
enum { BC_REC_NONE = 0, BC_REC_ON = 1, BC_REC_ENDING = 2 };
#define BC_HEARD 6
enum { BC_ASK_SAVE = 0, BC_ASK_RELOAD = 1, BC_ASK_QUIT = 2, BC_ASK_KEYS_OFF = 3, BC_ASK_KEYS_ON = 4, BC_ASK_WATCH = 5, BC_ASK_RECORD = 6 };

int32_t bc_ask(uint32_t what);          // 0 if no recorder runs
int32_t bc_ask_save(uint32_t seconds);  // only the last seconds, 0 for the whole replay
uint32_t bc_wanted(void);               // what bc_ask_save said, for the save event that just came
#define BC_SECONDS 1200
void bc_flyout_closed(void);
int32_t bc_loud(uint8_t *out, size_t size);
int32_t bc_pick_folder(uint8_t *out, size_t size);
uint64_t bc_disk_free(const char *folder); // bytes, 0 if unknown; the folder need not exist yet
int32_t bc_status(BcStatus *out);       // the same
int32_t bc_status_text(uint32_t which, uint32_t *verdict, uint8_t *out, size_t size);
int32_t bc_autostart(uint32_t set);
int32_t bc_run(const char *arguments);  // this program again
void bc_say(const char *text);
uint32_t bc_auto_mbps(uint32_t width, uint32_t height, uint32_t fps, uint32_t codec);

int32_t bc_start(const BcConfig *config);
int32_t bc_update(const BcConfig *config); // 0 if this needs a new start
void bc_phrase(const char *phrase);     // before bc_start: what the voice recognition expects
// Before bc_start: the device to record, 0 for what the PC plays and 1 for the microphone. Else, and while it is not there, it is
// the one Windows uses.
void bc_sound_device(uint32_t source, const char *id);
size_t bc_sound_devices(uint32_t source, uint8_t *out, size_t size); // a line for each: its id, a tab and its name
int32_t bc_game(uint8_t *out, size_t size); // title of the game being played, or 0
void bc_reload_soon(void);              // gives the app time to see the status first
void bc_heard_was(uint32_t verdict, const char *text);
int32_t bc_next_event(void);
int32_t bc_save(const char *path, uint32_t seconds);
int32_t bc_record(const char *path);    // writes everything from now on, until bc_record_end; an event tells how it went
void bc_record_end(void);
// Marks this moment in the recording that runs: a line "<file>\t<ms>\t<key or voice>" at the end of the file `list`.
void bc_mark(const char *list, uint32_t by_voice);
uint32_t bc_record_state(void);         // BC_REC_...
void bc_recover(const char *folder);    // makes recordings whole that were cut off, here and one folder down
void bc_stats(BcStats *out);
void bc_stop(void);
// New versions, in care.c. The work runs on a thread of its own.
enum { BC_RELEASE_NONE = 0, BC_RELEASE_CHECKING = 1, BC_RELEASE_CURRENT = 2, BC_RELEASE_FOUND = 3, BC_RELEASE_LOADING = 4,
       BC_RELEASE_STARTED = 5, BC_RELEASE_NO_ANSWER = 6, BC_RELEASE_NOT_LOADED = 7, BC_RELEASE_REFUSED = 8 };
void bc_tidy(void);                     // what Blip left in the temporary folder more than a day ago
void bc_release_check(uint32_t asked);  // else a recent answer is enough, and a failure stays quiet
void bc_release_get(void);              // downloads the newest one and starts its installer
uint32_t bc_release_state(uint32_t *percent, uint32_t *major, uint32_t *minor, uint32_t *patch);
void bc_release_page(void);
int32_t bc_version(uint8_t *out, size_t size);
int32_t bc_report(const char *path);    // writes what helps to find a problem

void bc_log_open(const char *path);
void bc_log(const char *text);
void bc_sign(uint32_t sign);
void bc_chime_try(uint32_t volume);     // plays one, from the app
int32_t bc_heard(uint8_t *out, size_t size);         // what was said, returns its length
int32_t bc_heard_from_pc(uint8_t *out, size_t size); // what the PC played during it
int32_t bc_shape(const char *path, uint32_t wide, uint32_t high); // changes how a finished clip is shown
void bc_test_sound(uint32_t source, const char *path);
