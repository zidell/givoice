#include "givoice_audio.h"
#include "audio_internal.h"
#include <stdlib.h>
#include <string.h>

enum { FRAME_SAMPLES = GV_FRAME_SAMPLES, LONG_GAP_FRAMES = 50, PAD_FRAMES = 15 };
static uint16_t read16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t read32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write16(uint8_t *p, uint16_t n) { p[0] = (uint8_t)n; p[1] = (uint8_t)(n >> 8); }
static void write32(uint8_t *p, uint32_t n) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(n >> (i * 8));
}
/* Shared by WAV trimming and streamed uploads: decisions holds per-frame
 * nonzero flags; Silero keeps only detected speech. Marks removed frames with 2.
 * 2: no speech; 0: nothing removed; 1: *removed samples marked; -1: failure. */
static int decide(GvVad *vad, uint8_t *decisions, size_t frames, size_t samples, size_t *removed) {
    *removed = 0;
    // Short utterances never need this optimization; preserve even a whispered "yes".
    if (samples < FRAME_SAMPLES * LONG_GAP_FRAMES) return 0;
    if (gv_vad_speech(vad, decisions, frames) < 0) return -1;
    size_t voiced = 0;
    for (size_t f = 0; f < frames; f++) voiced += decisions[f] != 0;
    if (!voiced) {
        memset(decisions, 2, frames);
        return 2;
    }
    for (size_t f = 0; f < frames;) {
        if (decisions[f]) { f++; continue; }
        size_t start = f;
        while (f < frames && !decisions[f]) f++;
        if (f - start < LONG_GAP_FRAMES) continue;
        size_t from = start ? start + PAD_FRAMES : start;
        size_t to = f < frames ? f - PAD_FRAMES : f;
        for (size_t j = from; j < to; j++) {
            decisions[j] = 2; // Remove only the interior of a long non-speech run.
            size_t available = samples - j * FRAME_SAMPLES;
            *removed += available < FRAME_SAMPLES ? available : FRAME_SAMPLES;
        }
    }
    return *removed ? 1 : 0;
}
int gv_trim_decide(GvVad *vad, uint8_t *decisions, size_t frames, size_t samples, size_t *removed) {
    gv_report_clear();
    int result = decide(vad, decisions, frames, samples, removed);
    if (result >= 0) gv_vad_report(vad, decisions, frames);
    return result;
}
void gv_audio_free(void *memory) { free(memory); }

int gv_trim_wav(const uint8_t *input, size_t size, uint8_t **output, size_t *output_size) {
    if (!output || !output_size) return -1;
    *output = NULL; *output_size = 0;
    gv_report_clear();
    if (!input || size < 12 || memcmp(input, "RIFF", 4) || memcmp(input + 8, "WAVE", 4)) return -1;
    // Walk RIFF chunks: macOS/Windows may put metadata or an extended fmt before data.
    if ((uint64_t)read32(input + 4) + 8 != size) return -1;
    const uint8_t *pcm = NULL;
    size_t pcm_size = 0;
    int valid_format = 0;
    size_t pos = 12;
    while (pos + 8 <= size) {
        uint32_t length = read32(input + pos + 4);
        size_t start = pos + 8;
        if (length > size - start) return -1;
        if (!memcmp(input + pos, "fmt ", 4)) {
            if (length < 16) return -1;
            const uint8_t *fmt = input + start;
            static const uint8_t pcm_guid[16] = {1,0,0,0,0,0,16,0,128,0,0,170,0,56,155,113};
            int integer_pcm = read16(fmt) == 1 ||
                (read16(fmt) == 0xfffe && length >= 40 && read16(fmt + 16) >= 22 &&
                 read16(fmt + 18) == 16 && !memcmp(fmt + 24, pcm_guid, sizeof(pcm_guid)));
            valid_format = integer_pcm && read16(fmt + 2) == 1 &&
                read32(fmt + 4) == 16000 && read32(fmt + 8) == 32000 &&
                read16(fmt + 12) == 2 && read16(fmt + 14) == 16;
        } else if (!memcmp(input + pos, "data", 4)) {
            if (pcm) return -1;
            pcm = input + start; pcm_size = length;
        }
        pos = start + length + (length & 1u);
    }
    if (pos != size || !valid_format || !pcm || pcm_size % 2) return -1;
    size_t samples = pcm_size / 2;
    // Short utterances never need this optimization; preserve even a whispered "yes".
    if (samples < FRAME_SAMPLES * LONG_GAP_FRAMES) return 0;
    size_t frames = (samples + FRAME_SAMPLES - 1) / FRAME_SAMPLES;
    uint8_t *decisions = calloc(frames, 1);
    GvVad *vad = gv_vad_new();
    if (!decisions || !vad) { free(decisions); gv_vad_free(vad); return -1; }
    int16_t frame[FRAME_SAMPLES];
    for (size_t f = 0; f < frames; f++) {
        for (size_t i = 0; i < FRAME_SAMPLES; i++) {
            size_t sample = f * FRAME_SAMPLES + i;
            frame[i] = sample < samples ? (int16_t)read16(pcm + sample * 2) : 0;
        }
        if (gv_analyze_frame(vad, frame, &decisions[f]) < 0) {
            free(decisions); gv_vad_free(vad); return -1;
        }
    }
    size_t removed = 0;
    int decided = gv_trim_decide(vad, decisions, frames, samples, &removed);
    gv_vad_free(vad);
    if (decided != 1) { free(decisions); return decided; }
    size_t bytes = (samples - removed) * 2;
    uint8_t *result = malloc(44 + bytes);
    if (!result) { free(decisions); return -1; }
    memcpy(result, "RIFF", 4); write32(result + 4, (uint32_t)(bytes + 36));
    memcpy(result + 8, "WAVEfmt ", 8); write32(result + 16, 16);
    write16(result + 20, 1); write16(result + 22, 1);
    write32(result + 24, 16000); write32(result + 28, 32000);
    write16(result + 32, 2); write16(result + 34, 16);
    memcpy(result + 36, "data", 4); write32(result + 40, (uint32_t)bytes);
    size_t dest = 44;
    for (size_t f = 0; f < frames; f++) {
        if (decisions[f] == 2) continue;
        size_t available = samples - f * FRAME_SAMPLES;
        size_t count = available < FRAME_SAMPLES ? available : FRAME_SAMPLES;
        memcpy(result + dest, pcm + f * FRAME_SAMPLES * 2, count * 2);
        dest += count * 2;
    }
    free(decisions);
    *output = result; *output_size = dest;
    return 1;
}
