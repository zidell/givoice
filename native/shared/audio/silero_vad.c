/* Silero VAD v6.3 (16 kHz) inference in portable C11, no runtime dependency.
 * Mirrors the upstream model: 512-sample chunks with 64 samples of context,
 * reflect padding, 256-point Hann STFT magnitude (hop 128), four ReLU
 * convolutions, one LSTM cell and a sigmoid output. Weights: vendor/silero_vad. */
#include "audio_internal.h"
#include "vendor/silero_vad/weights.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { CHUNK = 512, CONTEXT = 64, WINDOW = 256, BINS = 129, HIDDEN = 128 };
// Lower than upstream's 0.5: preserving quiet word onsets outranks removing noise.
static const float SPEECH_THRESHOLD = 0.3f;
// Nearby voices: 12 dB below the loudest voice (power ratio), judged on 300 ms
// means. The reference needs 1 s of speech in total.
static const float VOICE_POWER_RATIO = 0.0631f;
enum { LEVEL_RADIUS = 7, REFERENCE_FRAMES = 50 };
static const double TAU = 6.283185307179586;

struct GvVad {
    float hidden[HIDDEN], cell[HIDDEN], context[CONTEXT], chunk[CHUNK];
    float hann[WINDOW], twiddle_re[WINDOW / 2], twiddle_im[WINDOW / 2];
    int reverse[WINDOW];
    size_t filled, count, capacity;
    float *probabilities; // One per 512-sample chunk.
    size_t frame_count, frame_capacity;
    float *energies; // Mean power per 20 ms frame.
};

static float dot(const float *a, const float *b, int n) {
    float lanes[8] = {0}; // Eight independent sums vectorize without -ffast-math.
    int i = 0;
    for (; i + 8 <= n; i += 8)
        for (int j = 0; j < 8; j++) lanes[j] += a[i + j] * b[i + j];
    float sum = ((lanes[0] + lanes[1]) + (lanes[2] + lanes[3])) + ((lanes[4] + lanes[5]) + (lanes[6] + lanes[7]));
    for (; i < n; i++) sum += a[i] * b[i];
    return sum;
}
static float relu(float x) { return x > 0 ? x : 0; }
static float sigmoid(float x) { return 1.f / (1.f + expf(-x)); }

// |DFT(hann * x)| for bins 0..128, stored at magnitude[bin * 4 + t].
static void spectrum(const GvVad *v, const float *x, float *magnitude, int t) {
    float re[WINDOW], im[WINDOW];
    for (int k = 0; k < WINDOW; k++) { re[v->reverse[k]] = x[k] * v->hann[k]; im[v->reverse[k]] = 0; }
    for (int length = 2; length <= WINDOW; length <<= 1) {
        int half = length / 2, step = WINDOW / length;
        for (int i = 0; i < WINDOW; i += length)
            for (int j = 0; j < half; j++) {
                float wr = v->twiddle_re[j * step], wi = v->twiddle_im[j * step];
                float ar = re[i + j + half], ai = im[i + j + half];
                float tr = ar * wr - ai * wi, ti = ar * wi + ai * wr;
                re[i + j + half] = re[i + j] - tr; im[i + j + half] = im[i + j] - ti;
                re[i + j] += tr; im[i + j] += ti;
            }
    }
    for (int b = 0; b < BINS; b++) magnitude[b * 4 + t] = sqrtf(re[b] * re[b] + im[b] * im[b]);
}

// Conv1d, kernel 3, padding 1, then ReLU. in: [ci][ti], out: [co][to].
static void convolve(const float *weight, const float *bias, const float *in, int ci, int ti,
                     float *out, int co, int stride, int to) {
    float window[4 * BINS * 3]; // [t][i][k], matching weight[o][i][k].
    for (int t = 0; t < to; t++)
        for (int i = 0; i < ci; i++)
            for (int k = 0; k < 3; k++) {
                int p = t * stride + k - 1;
                window[(t * ci + i) * 3 + k] = p >= 0 && p < ti ? in[i * ti + p] : 0;
            }
    for (int o = 0; o < co; o++)
        for (int t = 0; t < to; t++)
            out[o * to + t] = relu(bias[o] + dot(weight + o * ci * 3, window + t * ci * 3, ci * 3));
}

static float infer(GvVad *v) {
    float x[CONTEXT + CHUNK + CONTEXT];
    memcpy(x, v->context, sizeof(v->context));
    memcpy(x + CONTEXT, v->chunk, sizeof(v->chunk));
    for (int i = 0; i < CONTEXT; i++) x[CONTEXT + CHUNK + i] = x[CONTEXT + CHUNK - 2 - i]; // Reflect.
    memcpy(v->context, v->chunk + CHUNK - CONTEXT, sizeof(v->context));
    float magnitude[BINS * 4], a1[128 * 4], a2[64 * 2], a3[64], a4[128], gates[4 * HIDDEN];
    for (int t = 0; t < 4; t++) spectrum(v, x + t * 128, magnitude, t);
    convolve(gv_silero_conv1_weight, gv_silero_conv1_bias, magnitude, BINS, 4, a1, 128, 1, 4);
    convolve(gv_silero_conv2_weight, gv_silero_conv2_bias, a1, 128, 4, a2, 64, 2, 2);
    convolve(gv_silero_conv3_weight, gv_silero_conv3_bias, a2, 64, 2, a3, 64, 2, 1);
    convolve(gv_silero_conv4_weight, gv_silero_conv4_bias, a3, 64, 1, a4, 128, 1, 1);
    for (int j = 0; j < 4 * HIDDEN; j++)
        gates[j] = gv_silero_lstm_bias_ih[j] + gv_silero_lstm_bias_hh[j] +
            dot(gv_silero_lstm_weight_ih + j * 128, a4, 128) +
            dot(gv_silero_lstm_weight_hh + j * HIDDEN, v->hidden, HIDDEN);
    float out = gv_silero_final_conv_bias[0];
    for (int k = 0; k < HIDDEN; k++) {
        float input = sigmoid(gates[k]), forget = sigmoid(gates[HIDDEN + k]);
        float candidate = tanhf(gates[2 * HIDDEN + k]), output = sigmoid(gates[3 * HIDDEN + k]);
        v->cell[k] = forget * v->cell[k] + input * candidate;
        v->hidden[k] = output * tanhf(v->cell[k]);
        out += gv_silero_final_conv_weight[k] * relu(v->hidden[k]);
    }
    return sigmoid(out);
}

GvVad *gv_vad_new(void) {
    GvVad *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    for (int k = 0; k < WINDOW; k++) {
        v->hann[k] = (float)(0.5 - 0.5 * cos(TAU * k / WINDOW)); // Periodic Hann, as torch.hann_window.
        int r = 0;
        for (int b = 0; b < 8; b++) if (k >> b & 1) r |= 1 << (7 - b);
        v->reverse[k] = r;
    }
    for (int k = 0; k < WINDOW / 2; k++) {
        v->twiddle_re[k] = (float)cos(TAU * k / WINDOW);
        v->twiddle_im[k] = (float)-sin(TAU * k / WINDOW);
    }
    return v;
}
void gv_vad_free(GvVad *v) {
    if (v) { free(v->probabilities); free(v->energies); }
    free(v);
}
static int finish_chunk(GvVad *v) {
    if (v->count == v->capacity) {
        size_t capacity = v->capacity ? v->capacity * 2 : 1024;
        float *grown = realloc(v->probabilities, capacity * sizeof(*grown));
        if (!grown) return -1;
        v->probabilities = grown; v->capacity = capacity;
    }
    v->probabilities[v->count++] = infer(v);
    v->filled = 0;
    return 0;
}
int gv_analyze_frame(GvVad *v, const int16_t *frame, uint8_t *nonzero) {
    int any = 0;
    if (v->frame_count == v->frame_capacity) {
        size_t capacity = v->frame_capacity ? v->frame_capacity * 2 : 1024;
        float *grown = realloc(v->energies, capacity * sizeof(*grown));
        if (!grown) return -1;
        v->energies = grown; v->frame_capacity = capacity;
    }
    double energy = 0;
    for (size_t i = 0; i < GV_FRAME_SAMPLES; i++) energy += (double)frame[i] * frame[i];
    v->energies[v->frame_count++] = (float)(energy / GV_FRAME_SAMPLES);
    for (size_t i = 0; i < GV_FRAME_SAMPLES; i++) {
        any |= frame[i] != 0;
        v->chunk[v->filled++] = frame[i] / 32768.f;
        if (v->filled == CHUNK && finish_chunk(v) < 0) return -1;
    }
    *nonzero = (uint8_t)any;
    return 0;
}
static int descending(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x < y) - (x > y);
}
/* The microphone's owner is the loudest voice. Drop speech clearly below it,
 * such as nearby conversations, by level alone. Trimming still pads each cut
 * and keeps short gaps, so soft word endings survive. The reference is a level
 * reached for one second in total, so a click cannot become it; with less
 * speech nothing is dropped. */
static int keep_loudest_voice(const GvVad *v, uint8_t *decisions, size_t frames) {
    if (frames > v->frame_count) return -1;
    size_t voiced = 0;
    for (size_t f = 0; f < frames; f++) voiced += decisions[f] != 0;
    if (voiced < REFERENCE_FRAMES) return 0;
    float *levels = malloc(frames * sizeof(*levels)), *sorted = malloc(voiced * sizeof(*sorted));
    if (!levels || !sorted) { free(levels); free(sorted); return -1; }
    size_t count = 0;
    for (size_t f = 0; f < frames; f++) { // Centered 300 ms mean power.
        size_t from = f > LEVEL_RADIUS ? f - LEVEL_RADIUS : 0;
        size_t to = f + LEVEL_RADIUS < frames ? f + LEVEL_RADIUS + 1 : frames;
        double sum = 0;
        for (size_t j = from; j < to; j++) sum += v->energies[j];
        levels[f] = (float)(sum / (double)(to - from));
        if (decisions[f]) sorted[count++] = levels[f];
    }
    qsort(sorted, count, sizeof(*sorted), descending);
    float threshold = sorted[REFERENCE_FRAMES - 1] * VOICE_POWER_RATIO;
    for (size_t f = 0; f < frames; f++) decisions[f] = decisions[f] && levels[f] >= threshold;
    free(levels); free(sorted);
    return 0;
}
int gv_vad_speech(GvVad *v, uint8_t *decisions, size_t frames) {
    if (v->filled) {
        memset(v->chunk + v->filled, 0, (CHUNK - v->filled) * sizeof(float));
        if (finish_chunk(v) < 0) return -1;
    }
    if (!v->count) return -1;
    for (size_t f = 0; f < frames; f++) {
        size_t first = f * GV_FRAME_SAMPLES / CHUNK;
        size_t last = (f * GV_FRAME_SAMPLES + GV_FRAME_SAMPLES - 1) / CHUNK;
        if (last >= v->count) last = v->count - 1;
        float best = 0;
        for (size_t k = first; k <= last && k < v->count; k++)
            if (v->probabilities[k] > best) best = v->probabilities[k];
        // A frame is speech when any chunk it overlaps is; digital zero never is.
        decisions[f] = decisions[f] && best >= SPEECH_THRESHOLD;
    }
    return keep_loudest_voice(v, decisions, frames);
}
