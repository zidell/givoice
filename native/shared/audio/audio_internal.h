#ifndef GIVOICE_AUDIO_INTERNAL_H
#define GIVOICE_AUDIO_INTERNAL_H
#include <stddef.h>
#include <stdint.h>

/* Shared by WAV trimming and streamed uploads so both make identical decisions. */
enum { GV_FRAME_SAMPLES = 320 };
struct Fvad;
struct Fvad *gv_vad_new(void);
/* VAD and mean power for one zero-padded 20 ms frame. -1 on VAD failure. */
int gv_analyze_frame(struct Fvad *vad, const int16_t *frame, double *power, uint8_t *decision);
/* decisions: per-frame VAD results. Marks removed frames with 2.
 * 2: no speech; 0: nothing removed; 1: *removed samples marked. */
int gv_trim_decide(uint8_t *decisions, const double *power, double *scratch,
                   size_t frames, size_t samples, size_t *removed);
#endif
