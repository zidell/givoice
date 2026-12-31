#ifndef GIVOICE_AUDIO_INTERNAL_H
#define GIVOICE_AUDIO_INTERNAL_H
#include <stddef.h>
#include <stdint.h>

/* Shared by WAV trimming and streamed uploads so both make identical decisions. */
enum { GV_FRAME_SAMPLES = 320 };
typedef struct GvVad GvVad;
GvVad *gv_vad_new(void);
void gv_vad_free(GvVad *vad);
int gv_vad_speech_map(const GvVad *vad, const int16_t *pending, size_t count, uint8_t *out);
/* Feed one zero-padded 20 ms frame in order; *nonzero: not digital zero. -1 on failure. */
int gv_analyze_frame(GvVad *vad, const int16_t *frame, uint8_t *nonzero);
/* After the last frame: keep decisions[f] only where Silero detected speech. */
int gv_vad_speech(GvVad *vad, uint8_t *decisions, size_t frames);
/* Numeric decision report for diagnostic logs; no audio content or text. */
void gv_report_clear(void);
void gv_vad_report(const GvVad *vad, const uint8_t *decisions, size_t frames);
/* decisions: per-frame nonzero flags from gv_analyze_frame. Marks removed frames with 2.
 * 2: no speech; 0: nothing removed; 1: *removed samples marked; -1: failure. */
int gv_trim_decide(GvVad *vad, uint8_t *decisions, size_t frames, size_t samples, size_t *removed);
#endif
