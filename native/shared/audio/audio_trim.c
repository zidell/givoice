#include "givoice_audio.h"
#include "fvad.h"
#include <stdlib.h>
#include <string.h>

enum { FRAME_SAMPLES = 320, LONG_GAP_FRAMES = 50, PAD_FRAMES = 15,
       NOISE_RUN_FRAMES = 15, MIN_NOISE_FRAMES = 25, NOISE_BLIP_FRAMES = 10,
       NOISE_WINDOW_FRAMES = 50, NOISE_STEP_FRAMES = 25 };
static int compare_power(const void *left, const void *right) {
    double a = *(const double *)left, b = *(const double *)right;
    return (a > b) - (a < b);
}
static uint16_t read16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t read32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Preserve periodic voiced sounds even when their level is close to background.
 * Inspect 30 ms at 8 kHz (decimation is for this guard only; uploaded samples
 * never change). Normalized autocorrelation makes the guard gain independent.
 * Called only inside otherwise steady, low-energy candidate windows. */
static int periodic_voice(const uint8_t *pcm, size_t samples, size_t frame) {
    size_t start = frame * FRAME_SAMPLES;
    if (start + 480 > samples) start = samples - 480;
    double signal[240], mean = 0;
    for (size_t i = 0; i < 240; i++) {
        signal[i] = (int16_t)read16(pcm + (start + i * 2) * 2);
        mean += signal[i];
    }
    mean /= 240;
    for (size_t i = 0; i < 240; i++) signal[i] -= mean;
    for (size_t lag = 20; lag <= 120; lag += 2) {
        double correlation = 0, left = 0, right = 0;
        for (size_t i = lag; i < 240; i++) {
            double a = signal[i], b = signal[i - lag];
            correlation += a * b; left += a * a; right += b * b;
        }
        if (correlation > 0 && correlation * correlation > 0.1225 * left * right)
            return 1; // Normalized positive correlation > 0.35.
    }
    return 0;
}

/* A whole second must stay within 3 dB. Return 1 for steady noise, 2 for
 * periodic voice evidence, 0 for varying/ambiguous sound. This avoids a
 * frame-wise amplitude gate that would cut individual soft syllables. */
static int steady_noise(const uint8_t *pcm, size_t samples, const double *power,
                        size_t start, double ceiling, double *level) {
    double low = power[start], high = low, total = 0;
    for (size_t f = start; f < start + NOISE_WINDOW_FRAMES; f++) {
        if (power[f] < low) low = power[f];
        if (power[f] > high) high = power[f];
        total += power[f];
    }
    if (low < 1 || high > low * 2 || high > ceiling) return 0;
    *level = total / NOISE_WINDOW_FRAMES;
    for (size_t f = start; f < start + NOISE_WINDOW_FRAMES; f += 5)
        if (periodic_voice(pcm, samples, f)) return 2;
    return 1;
}

static void adaptive_noise(const uint8_t *pcm, size_t samples, size_t frames,
                            const double *power, uint8_t *decisions,
                            double *scratch, double vad_floor) {
    size_t candidates = 0;
    // Do not infer background from the full-recording average: speech occupancy
    // would raise that threshold. Learn it only from stationary one-second runs.
    for (size_t f = 0; f + NOISE_WINDOW_FRAMES <= frames; f += NOISE_STEP_FRAMES) {
        double level;
        if (steady_noise(pcm, samples, power, f, 1e30, &level) == 1) scratch[candidates++] = level;
    }
    if (!candidates) return;
    qsort(scratch, candidates, sizeof(*scratch), compare_power);
    double floor = scratch[candidates / 5]; // Lower 20th percentile, not speech peaks.
    if (vad_floor >= 1 && vad_floor < floor) floor = vad_floor;

    // Require sustained foreground contrast, never a single click. Ambiguous
    // low-contrast recordings retain the original VAD decisions.
    size_t foreground = 0;
    for (size_t f = 0; f < frames && foreground < 5; f++) {
        if (decisions[f] && power[f] >= floor * 4) foreground++;
        else foreground = 0;
    }
    if (foreground < 5) return; // 100 ms continuously at background +6 dB.
    for (size_t f = 0; f + NOISE_WINDOW_FRAMES <= frames; f += NOISE_STEP_FRAMES) {
        double level;
        int kind = steady_noise(pcm, samples, power, f, floor * 2, &level);
        if (!kind) continue;
        // Accumulate before applying: overlapping noise windows must never
        // overwrite periodic speech protection or bridge a quiet vowel.
        for (size_t i = f; i < f + NOISE_WINDOW_FRAMES; i++)
            decisions[i] |= kind == 2 ? 4 : 2;
    }
    for (size_t f = 0; f < frames; f++)
        decisions[f] = decisions[f] & 4 ? 1 : decisions[f] & 2 ? 0 : decisions[f];
}
static void write16(uint8_t *p, uint16_t n) { p[0] = (uint8_t)n; p[1] = (uint8_t)(n >> 8); }
static void write32(uint8_t *p, uint32_t n) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(n >> (i * 8));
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
    Fvad *vad = fvad_new();
    if (!decisions || !power || !background || !vad) {
        free(decisions); free(power); free(background);
        if (vad) fvad_free(vad);
        return -1;
    }
    fvad_set_mode(vad, 0); // Quality mode protects quiet speech, including speech mixed with noise.
    fvad_set_sample_rate(vad, 16000);
    size_t voiced = 0;
    int16_t frame[FRAME_SAMPLES];
    for (size_t f = 0; f < frames; f++) {
        double energy = 0;
        for (size_t i = 0; i < FRAME_SAMPLES; i++) {
            size_t sample = f * FRAME_SAMPLES + i;
            frame[i] = sample < samples ? (int16_t)read16(pcm + sample * 2) : 0;
            energy += (double)frame[i] * frame[i];
        }
        power[f] = energy / FRAME_SAMPLES;
        int speech = fvad_process(vad, frame, FRAME_SAMPLES);
        if (speech < 0) {
            free(decisions); free(power); free(background); fvad_free(vad); return -1;
        }
        if (power[f] == 0) speech = 0; // VAD hangover cannot make digital zero into speech.
        decisions[f] = (uint8_t)speech;
        voiced += speech != 0;
    }
    fvad_free(vad);
    // Learn this recording's background only from >=300 ms VAD-negative runs.
    // A fixed dBFS cutoff would wrongly reject a quiet microphone or speaker.
    size_t noise_frames = 0;
    for (size_t f = 0; f < frames;) {
        if (decisions[f]) { f++; continue; }
        size_t start = f;
        while (f < frames && !decisions[f]) f++;
        if (f - start >= NOISE_RUN_FRAMES)
            for (size_t j = start; j < f; j++) background[noise_frames++] = power[j];
    }
    double noise_floor = 0;
    if (noise_frames >= MIN_NOISE_FRAMES) {
        qsort(background, noise_frames, sizeof(*background), compare_power);
        double floor = background[noise_frames / 2];
        if (floor < 1) floor = 1;
        noise_floor = floor;
        double threshold = floor * 4; // About 6 dB above the measured background.
        double strongest_voice = 0;
        for (size_t f = 0; f < frames; f++)
            if (decisions[f] && power[f] > strongest_voice) strongest_voice = power[f];
        // Only suppress weak impulses shorter than 200 ms. Never gate an entire
        // sustained speech run by amplitude; a quiet word can be meaningful.
        // Low-contrast recordings retain the VAD decisions without this filter.
        if (strongest_voice >= threshold) {
            for (size_t f = 0; f < frames;) {
                if (!decisions[f]) { f++; continue; }
                size_t start = f;
                double peak = 0;
                while (f < frames && decisions[f]) {
                    if (power[f] > peak) peak = power[f];
                    f++;
                }
                if (f - start < NOISE_BLIP_FRAMES && peak < threshold) {
                    memset(decisions + start, 0, f - start);
                    voiced -= f - start;
                }
            }
        }
    }
    if (voiced) {
        adaptive_noise(pcm, samples, frames, power, decisions, background, noise_floor);
        voiced = 0;
        for (size_t f = 0; f < frames; f++) voiced += decisions[f] != 0;
    }
    free(power);
    free(background);
    if (!voiced) { free(decisions); return 2; }
    size_t removed = 0;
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
            removed += available < FRAME_SAMPLES ? available : FRAME_SAMPLES;
        }
    }
    if (!removed) { free(decisions); return 0; }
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
