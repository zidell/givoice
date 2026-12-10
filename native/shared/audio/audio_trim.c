#include "givoice_audio.h"
#include "fvad.h"
#include "audio_internal.h"
#include <stdlib.h>
#include <string.h>

enum { FRAME_SAMPLES = GV_FRAME_SAMPLES, LONG_GAP_FRAMES = 50, PAD_FRAMES = 15 };
static int compare_power(const void *left, const void *right) {
    double a = *(const double *)left, b = *(const double *)right;
    return (a > b) - (a < b);
}
static uint16_t read16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t read32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Compare smoothed RMS volume with this recording's quieter-block average.
 * No periodicity, spectral or impulse prediction; short noises may be retained. */
static void adaptive_noise(size_t frames, const double *power,
                            uint8_t *decisions, double *scratch) {
    enum { BLOCK = 10 };
    size_t blocks = 0;
    for (size_t f = 0; f < frames; f += BLOCK) {
        size_t end = f + BLOCK < frames ? f + BLOCK : frames;
        double total = 0;
        for (size_t i = f; i < end; i++) total += power[i];
        scratch[blocks++] = total / (end - f);
    }
    qsort(scratch, blocks, sizeof(*scratch), compare_power);
    size_t quiet = (blocks + 1) / 2;
    double background = 0;
    for (size_t i = 0; i < quiet; i++) background += scratch[i];
    background /= quiet;
    if (background < 1) background = 1;
    double threshold = background * 1.5; // About +1.8 dB above the quieter-block average.
    if (scratch[blocks - 1] <= threshold) return; // No useful relative separation.
    for (size_t f = 0; f < frames; f += BLOCK) {
        size_t end = f + BLOCK < frames ? f + BLOCK : frames;
        double total = 0;
        for (size_t i = f; i < end; i++) total += power[i];
        int speech = total / (end - f) > threshold;
        for (size_t i = f; i < end; i++) decisions[i] = speech && power[i] != 0;
    }
}
static void write16(uint8_t *p, uint16_t n) { p[0] = (uint8_t)n; p[1] = (uint8_t)(n >> 8); }
static void write32(uint8_t *p, uint32_t n) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(n >> (i * 8));
}
Fvad *gv_vad_new(void) {
    Fvad *vad = fvad_new();
    if (!vad) return NULL;
    fvad_set_mode(vad, 0); // Quality mode protects quiet speech, including speech mixed with noise.
    fvad_set_sample_rate(vad, 16000);
    return vad;
}
int gv_analyze_frame(Fvad *vad, const int16_t *frame, double *power, uint8_t *decision) {
    double energy = 0;
    for (size_t i = 0; i < FRAME_SAMPLES; i++) energy += (double)frame[i] * frame[i];
    *power = energy / FRAME_SAMPLES;
    int speech = fvad_process(vad, frame, FRAME_SAMPLES);
    if (speech < 0) return -1;
    *decision = *power != 0 && speech; // VAD hangover cannot make digital zero into speech.
    return 0;
}

/* Shared by WAV trimming and streamed uploads: decisions holds per-frame VAD
 * results (digital zero already non-speech). Marks removed frames with 2.
 * 2: no speech; 0: nothing removed; 1: *removed samples marked. */
int gv_trim_decide(uint8_t *decisions, const double *power, double *scratch,
                   size_t frames, size_t samples, size_t *removed) {
    *removed = 0;
    // Short utterances never need this optimization; preserve even a whispered "yes".
    if (samples < FRAME_SAMPLES * LONG_GAP_FRAMES) return 0;
    size_t voiced = 0;
    for (size_t f = 0; f < frames; f++) voiced += decisions[f] != 0;
    if (voiced) {
        adaptive_noise(frames, power, decisions, scratch);
        voiced = 0;
        for (size_t f = 0; f < frames; f++) voiced += decisions[f] != 0;
    }
    if (!voiced) return 2;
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
void gv_audio_free(void *memory) { free(memory); }

int gv_trim_wav(const uint8_t *input, size_t size, uint8_t **output, size_t *output_size) {
    if (!output || !output_size) return -1;
    *output = NULL; *output_size = 0;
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
    double *power = malloc(frames * sizeof(*power));
    double *background = malloc(frames * sizeof(*background));
    Fvad *vad = gv_vad_new();
    if (!decisions || !power || !background || !vad) {
        free(decisions); free(power); free(background);
        if (vad) fvad_free(vad);
        return -1;
    }
    int16_t frame[FRAME_SAMPLES];
    for (size_t f = 0; f < frames; f++) {
        for (size_t i = 0; i < FRAME_SAMPLES; i++) {
            size_t sample = f * FRAME_SAMPLES + i;
            frame[i] = sample < samples ? (int16_t)read16(pcm + sample * 2) : 0;
        }
        if (gv_analyze_frame(vad, frame, &power[f], &decisions[f]) < 0) {
            free(decisions); free(power); free(background); fvad_free(vad); return -1;
        }
    }
    fvad_free(vad);
    size_t removed = 0;
    int decided = gv_trim_decide(decisions, power, background, frames, samples, &removed);
    free(power);
    free(background);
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
