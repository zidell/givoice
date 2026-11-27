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
 * Background is estimated per recording; only confidently stationary noise
 * is additionally cleared, with quiet periodic speech protected.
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

#ifdef __cplusplus
}
#endif
#endif
