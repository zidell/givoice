#ifndef GIVOICE_AUDIO_H
#define GIVOICE_AUDIO_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Optimization only: unsupported/invalid WAV or allocation failures return -1.
 * 0: unchanged; 1: trimmed WAV in *output; 2: no detected speech.
 * Input is never modified. Free output with gv_audio_free().
 * Background is the quieter blocks' mean RMS power in each recording;
 * compare 200 ms averages without periodicity/spectral/impulse prediction.
 * All platforms use this identical 16 kHz mono PCM16 implementation. */
int gv_trim_wav(const uint8_t *input, size_t input_size,
                uint8_t **output, size_t *output_size);
void gv_audio_free(void *memory);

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
int gv_stream_finish(GvUploadStream *stream, uint8_t **output, size_t *output_size);
void gv_stream_free(GvUploadStream *stream);

#ifdef __cplusplus
}
#endif
#endif
