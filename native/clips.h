// What the app does with finished clips: facts, cutting, small copies, and the usual file chores. Blocking calls run on a
// thread of their own; the app asks bc_job for their progress. Paths are UTF-8 C strings.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "frame.h"

typedef struct BcClip {
    uint64_t bytes;
    int64_t made_ms;          // file time, Unix milliseconds
    uint32_t duration_ms;
    uint32_t width, height;   // as recorded
    uint32_t fps;             // rounded
    uint32_t shape_wide, shape_high; // pixel shape, 1 and 1 for square
    uint32_t codec;           // 0 H.264, 1 HEVC, 2 AV1, 9 other
    uint32_t stems;           // 1 the game, 2 the voice chat and 4 the microphone are there on their own
    uint32_t levels[3];       // how loud each is in the mix, percent
} BcClip;

enum { BC_JOB_NONE = 0, BC_JOB_RUNNING = 1, BC_JOB_DONE = 2, BC_JOB_FAILED = 3 };

int32_t bc_clip_facts(const char *path, BcClip *out);    // reads only the MP4 boxes, well under a millisecond; 0 if unreadable
// Cuts without encoding again: starts at the last keyframe at or before from_ms and hides what comes before from_ms with an
// edit list, so playback starts exactly there. Writes a new file; the original stays.
int32_t bc_cut(const char *path, uint32_t from_ms, uint32_t to_ms, const char *to);
// A copy that fits in max_bytes for Discord: H.264 and AAC, at most 1080p60 and lower where the bitrate would be too low, with
// square pixels (the shape baked in). Uses the hardware encoder. from/to 0 is the whole clip.
int32_t bc_shrink(const char *path, uint32_t from_ms, uint32_t to_ms, uint64_t max_bytes, const char *to);
// A copy in another shape: H.264 and AAC, at most 60 FPS. The same range as above.
int32_t bc_reframe(const char *path, uint32_t from_ms, uint32_t to_ms, const BcFrame *frame, const char *to);
// Mixes the sound of a clip again from its tracks. Everything else in the file stays as it is.
int32_t bc_remix(const char *path, uint32_t game, uint32_t chat, uint32_t mic);
// A new video out of several clips (see project.h). Call bc_project_new, then a piece and its effects, the next piece and so
// on, then the music if there is any. All give 0 if it does not fit or is wrong. Nothing is read from the files before
// bc_project_instant or bc_project_save. One thread at a time.
void bc_project_new(void);
int32_t bc_project_piece(const char *path, uint32_t from_ms, uint32_t to_ms, uint32_t volume);
int32_t bc_project_effect(uint32_t from_ms, uint32_t to_ms, uint32_t speed, float zoom, float x, float y); // of the last piece
int32_t bc_project_music(const char *path, uint32_t volume, uint32_t clip_volume, uint32_t fade);
// 1 if the clips only have to be joined, without encoding: the same format, no effects, no music, no changed volume, and every
// piece but the first starts at a keyframe. Fast (reads only the boxes). Only for the shape 0, 0 without a limit.
int32_t bc_project_instant(void);
// Makes it, as a job like the ones above. 0, 0 is the shape of the first clip. max_bytes 0 has no limit.
int32_t bc_project_save(uint32_t width, uint32_t height, uint64_t max_bytes, const char *to);
// Where a source reader has the sound of a stem (0 the game, 1 the voice chat, 2 the microphone), or the mix for -1.
unsigned long bc_sound_stream(void *source_reader, int stem);
// 0 if the table of a sound track is damaged or the file can't be read: the AAC decoder of Windows can hang on such a track
// forever, so ask before playing it. 1 for a clip without sound. Reads only the boxes.
int32_t bc_sound_good(const char *path);
uint32_t bc_job(uint32_t *percent);       // state of the last of these; DONE and FAILED are told once
void bc_job_cancel(void);
int32_t bc_copy_file(const char *path);   // puts the file on the clipboard, as Explorer does
int32_t bc_recycle(const char *path);     // to the recycle bin, never deletes for good
int32_t bc_reveal(const char *path);      // shows it in Explorer
