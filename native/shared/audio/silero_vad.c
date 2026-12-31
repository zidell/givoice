/* Silero VAD v6.3 (16 kHz) inference in portable C11, no runtime dependency.
 * Mirrors the upstream model: 512-sample chunks with 64 samples of context,
 * reflect padding, 256-point Hann STFT magnitude (hop 128), four ReLU
 * convolutions, one LSTM cell and a sigmoid output. Weights: vendor/silero_vad. */
#include "audio_internal.h"
#include "vendor/silero_vad/weights.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CHUNK = 512, CONTEXT = 64, WINDOW = 256, BINS = 129, HIDDEN = 128 };
// Lower than upstream's 0.5: preserving quiet word onsets outranks removing noise.
static const float SPEECH_THRESHOLD = 0.3f;
// Main speaker versus background voices: two groups of 3-second mean loudness.
enum { MEAN_RADIUS = 75, MIN_GROUP_FRAMES = 50 };
static const double MIN_SEPARATION = 5, MIN_DIFFERENCE_DB = 1.5;
static const double TAU = 6.283185307179586;

struct GvVad {
    float hidden[HIDDEN], cell[HIDDEN], context[CONTEXT], chunk[CHUNK];
    float hann[WINDOW], twiddle_re[WINDOW / 2], twiddle_im[WINDOW / 2];
    int reverse[WINDOW];
    size_t filled, count, capacity;
    float *probabilities; // One per 512-sample chunk.
    size_t frame_count, frame_capacity;
    float *energies; // Mean power per 20 ms frame.
    uint8_t *voiced; // Detected speech before the loudness split; report only.
    double main_mean, other_mean, main_sd, other_sd;
    int compared, split;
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

// Finish pending PCM on an independent snapshot so a failed live request
// can still finish the original upload unchanged.
int gv_vad_speech_map(const GvVad *v, const int16_t *pending, size_t count, uint8_t *out) {
    GvVad copy = *v;
    copy.capacity = v->count + 2;
    copy.frame_capacity = v->frame_count + 1;
    copy.probabilities = malloc(copy.capacity * sizeof(float));
    copy.energies = malloc(copy.frame_capacity * sizeof(float));
    copy.voiced = NULL;
    int status = -1;
    if (copy.probabilities && copy.energies) {
        if (v->count) memcpy(copy.probabilities, v->probabilities, v->count * sizeof(float));
        if (v->frame_count) memcpy(copy.energies, v->energies, v->frame_count * sizeof(float));
        if (count) {
            int16_t frame[GV_FRAME_SAMPLES] = {0};
            memcpy(frame, pending, count * sizeof(*frame));
            if (gv_analyze_frame(&copy, frame, out + v->frame_count) < 0) goto done;
        }
        for (size_t i = 0; i < copy.frame_count; i++) out[i] = copy.energies[i] > 0;
        status = gv_vad_speech(&copy, out, copy.frame_count);
    }
done:
    free(copy.probabilities);
    free(copy.energies);
    free(copy.voiced);
    return status;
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
    if (v) { free(v->probabilities); free(v->energies); free(v->voiced); }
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
/* Split detected speech into exactly two loudness groups and keep the louder
 * one, the main speaker. Levels are 3-second means over speech frames only, so
 * syllables and pauses barely move them. The split maximizes the variance
 * between groups; it applies only when the means differ by at least 1.5 dB and
 * five pooled standard deviations, otherwise there is just one speaker. The
 * quieter group must also lie nearer the recording's own background than the
 * main speaker: a voice well above a quiet room is the user trailing off. */
static int keep_main_speaker(GvVad *v, uint8_t *decisions, size_t frames) {
    if (frames > v->frame_count) return -1;
    size_t voiced = 0;
    for (size_t f = 0; f < frames; f++) voiced += decisions[f] != 0;
    if (voiced < 2 * MIN_GROUP_FRAMES) return 0;
    float *levels = malloc(frames * sizeof(*levels)), *sorted = malloc(voiced * sizeof(*sorted));
    double *power = malloc((frames + 1) * sizeof(*power)); // Running speech power.
    size_t *speech = malloc((frames + 1) * sizeof(*speech)); // Running speech frames.
    if (!levels || !sorted || !power || !speech) {
        free(levels); free(sorted); free(power); free(speech);
        return -1;
    }
    power[0] = 0; speech[0] = 0;
    double background = 0;
    for (size_t f = 0; f < frames; f++) {
        if (!decisions[f]) background += v->energies[f];
        power[f + 1] = power[f] + (decisions[f] ? v->energies[f] : 0);
        speech[f + 1] = speech[f] + (decisions[f] != 0);
    }
    size_t count = 0;
    double total = 0, total_squares = 0;
    for (size_t f = 0; f < frames; f++) {
        if (!decisions[f]) continue;
        size_t from = f > MEAN_RADIUS ? f - MEAN_RADIUS : 0;
        size_t to = f + MEAN_RADIUS < frames ? f + MEAN_RADIUS + 1 : frames;
        double mean = (power[to] - power[from]) / (double)(speech[to] - speech[from]);
        levels[f] = (float)(10 * log10(mean + 1e-3));
        sorted[count++] = levels[f];
        total += levels[f]; total_squares += (double)levels[f] * levels[f];
    }
    free(power); free(speech);
    qsort(sorted, count, sizeof(*sorted), descending);
    double sum = 0, squares = 0, best = 0, main_mean = 0, other_mean = 0, main_sd = 1, other_sd = 1;
    for (size_t k = 1; k + MIN_GROUP_FRAMES <= count; k++) { // The loudest k frames form the main group.
        double level = sorted[k - 1];
        sum += level; squares += level * level;
        if (k < MIN_GROUP_FRAMES) continue;
        double n = (double)k, m = (double)(count - k), a = sum / n, b = (total - sum) / m;
        double between = n * m * (a - b) * (a - b);
        if (between <= best) continue;
        best = between; main_mean = a; other_mean = b;
        main_sd = sqrt(fmax(squares / n - a * a, .01)); // At least 0.1 dB.
        other_sd = sqrt(fmax((total_squares - squares) / m - b * b, .01));
    }
    free(sorted);
    double difference = main_mean - other_mean;
    double deviation = sqrt((main_sd * main_sd + other_sd * other_sd) / 2);
    v->main_mean = main_mean; v->other_mean = other_mean;
    v->main_sd = main_sd; v->other_sd = other_sd;
    v->compared = 1;
    // Without any pause there is no background to attribute the quieter voice to.
    int distant = voiced < frames &&
        other_mean - 10 * log10(background / (double)(frames - voiced) + 1e-3) < difference;
    if (distant && difference >= MIN_DIFFERENCE_DB && difference >= MIN_SEPARATION * deviation) {
        v->split = 1;
        // Equally many standard deviations from both means.
        double line = (main_mean * other_sd + other_mean * main_sd) / (main_sd + other_sd);
        for (size_t f = 0; f < frames; f++) decisions[f] = decisions[f] && levels[f] >= line;
    }
    free(levels);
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
    free(v->voiced);
    v->voiced = malloc(frames);
    if (v->voiced) memcpy(v->voiced, decisions, frames);
    return keep_main_speaker(v, decisions, frames);
}

#if defined(_MSC_VER)
static __declspec(thread) char report[2048];
#else
static _Thread_local char report[2048];
#endif
enum { REPORT_STEPS = 120 };
static double dbfs(double power) { return 10 * log10(power / (32768.0 * 32768.0) + 1e-10); }
static size_t add(size_t used, const char *format, ...) {
    if (used >= sizeof(report)) return used;
    va_list arguments;
    va_start(arguments, format);
    int count = vsnprintf(report + used, sizeof(report) - used, format, arguments);
    va_end(arguments);
    return count < 0 ? used : used + (size_t)count;
}
void gv_report_clear(void) { report[0] = 0; }
const char *gv_audio_report(void) { return report; }
void gv_vad_report(const GvVad *v, const uint8_t *decisions, size_t frames) {
    gv_report_clear();
    if (!v->voiced || !frames || frames > v->frame_count) return;
    size_t voice = 0, removed_voice = 0, sent = 0;
    double background = 0;
    for (size_t f = 0; f < frames; f++) {
        voice += v->voiced[f];
        removed_voice += v->voiced[f] && decisions[f] == 2;
        sent += decisions[f] != 2;
        if (!v->voiced[f]) background += v->energies[f];
    }
    size_t used = add(0, "v=2 duration_ms=%zu voice_ms=%zu sent_ms=%zu removed_voice_ms=%zu split=%d",
                      frames * 20, voice * 20, sent * 20, removed_voice * 20, v->split);
    if (voice < frames) used = add(used, " background_db=%.1f", dbfs(background / (double)(frames - voice)));
    if (v->compared) {
        double offset = 20 * log10(32768.0), deviation = sqrt((v->main_sd * v->main_sd + v->other_sd * v->other_sd) / 2);
        used = add(used, " main_db=%.1f main_sd=%.2f other_db=%.1f other_sd=%.2f difference_db=%.2f separation=%.2f",
                   v->main_mean - offset, v->main_sd, v->other_mean - offset, v->other_sd,
                   v->main_mean - v->other_mean, (v->main_mean - v->other_mean) / deviation);
    }
    // Timeline: loudness/voice percent/sent percent, 1 second or longer steps.
    size_t step = (frames + REPORT_STEPS - 1) / REPORT_STEPS;
    if (step < 50) step = 50;
    used = add(used, " step_ms=%zu timeline=", step * 20);
    for (size_t from = 0; from < frames; from += step) {
        size_t to = from + step < frames ? from + step : frames, heard = 0, kept = 0;
        double power = 0;
        for (size_t f = from; f < to; f++) {
            power += v->energies[f]; heard += v->voiced[f]; kept += decisions[f] != 2;
        }
        used = add(used, "%s%.0f/%zu/%zu", from ? "," : "", dbfs(power / (double)(to - from)),
                   heard * 100 / (to - from), kept * 100 / (to - from));
    }
}
