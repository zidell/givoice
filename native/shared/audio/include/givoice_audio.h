#ifndef GIVOICE_AUDIO_H
#define GIVOICE_AUDIO_H
#include <stddef.h>
#include <stdint.h>
#include "givoice_commands.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Optimization only: unsupported/invalid WAV or allocation failures return -1.
 * 0: unchanged; 1: trimmed WAV in *output; 2: no detected speech.
 * Input is never modified. Free output with gv_audio_free().
 * Speech: bundled Silero VAD v6.3, probability >= 0.3 in any 32 ms chunk a
 * 20 ms frame overlaps, unless it falls in a clearly quieter second group of voices; other runs of 1 s or more lose all but 300 ms edges.
 * All platforms use this identical 16 kHz mono PCM16 implementation. */
int gv_trim_wav(const uint8_t *input, size_t input_size,
                uint8_t **output, size_t *output_size);
void gv_audio_free(void *memory);
/* Numbers behind the last trim decision made on the calling thread, as one line
 * of key=value pairs for the debug log; "" when nothing was analyzed. It has
 * loudness and timing only, never audio or text. Valid until the next call. */
const char *gv_audio_report(void);

/* Upload preparation keeps the same trim policy, then encodes 16 kbps mono
 * Opus/WebM. 3: compressed WebM; other results match gv_trim_wav(). Encoding
 * failures retain the trimmed WAV or original. Local system STT uses trim only. */
int gv_prepare_upload(const uint8_t *input, size_t input_size,
                      uint8_t **output, size_t *output_size);
int gv_encode_webm(const uint8_t *input, size_t input_size,
                   uint8_t **output, size_t *output_size);

/* Streamed upload preparation: push 16 kHz mono PCM16LE while recording; each
 * 20 ms frame is analyzed and Opus-encoded immediately. Finishing applies the
 * same trim decisions as gv_trim_wav() and assembles WebM from kept packets.
 * Finish returns 3 (WebM), 2 (no speech) or -1: then use gv_prepare_upload()
 * on the recorded WAV. Push may be called from one thread at a time. */
typedef struct GvUploadStream GvUploadStream;
GvUploadStream *gv_stream_new(void);
int gv_stream_push(GvUploadStream *stream, const uint8_t *pcm16le, size_t bytes);
size_t gv_stream_samples(const GvUploadStream *stream);
/* Non-destructive snapshot before finish. One flag per 20 ms of original
 * audio after speech and loudness analysis. Returns frames written, or zero. */
size_t gv_stream_speech_map(const GvUploadStream *stream, uint8_t *out, size_t capacity);
int gv_stream_finish(GvUploadStream *stream, uint8_t **output, size_t *output_size);
void gv_stream_free(GvUploadStream *stream);

#ifdef __cplusplus
}
#endif
#endif
