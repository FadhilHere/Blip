/* Speech trigger for bloodclip: TinyASR + Silero VAD (static library bloodvoice.lib, /MD).
   All audio is 16 kHz mono float in [-1, 1]. One caller thread at a time per engine. */
#ifndef BLOODVOICE_H
#define BLOODVOICE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct BvEngine BvEngine;

/* Loads from disk (UTF-8 paths, uncompressed files). NULL on failure with the reason in err (may be NULL).
   phrase (UTF-8) is what recognition is biased to; NULL or "" for no bias. */
BvEngine *bv_open(const char *asr_path, const char *vad_path, const char *phrase, char *err, size_t err_len);
void bv_close(BvEngine *);

/* Speech probability of the next 512 samples of a continuous stream. 0 on a NULL argument or an internal error. */
float bv_vad(BvEngine *, const float *pcm);
void bv_vad_reset(BvEngine *);

/* Text of one finished segment (at most 10 minutes), as UTF-8 with a NUL. Adds 0.3 s of silence on both sides itself.
   Returns the length written without the NUL (cut at a character if out is too small), 0 for no speech, -1 on error.
   Does not touch the state of bv_vad. */
int32_t bv_transcribe(BvEngine *, const float *pcm, size_t samples, char *out, size_t out_len);

/* Writes the recognizer `from` as it is laid out in memory. bv_open maps such a file instead of copying it, so it costs
   no memory of its own, and Windows can drop what is not used. For x86-64. 0 on failure with the reason in err. */
int32_t bv_bake(const char *from, const char *to, char *err, size_t err_len);

#ifdef __cplusplus
}
#endif
#endif
