#include "givoice_audio.h"
#include "opus.h"
#include "audio_internal.h"
#include <stdlib.h>
#include <string.h>

/* A small, single-track WebM writer. Opus is encoded in 20 ms packets; clusters
 * restart every 30 seconds so the signed 16-bit block timestamp cannot wrap.
 * No runtime codec, executable, model download or platform-specific encoder. */
typedef struct { uint8_t *data; size_t size, capacity; int failed; } Buffer;
static void append(Buffer *b, const void *data, size_t count) {
    if (b->failed || count > SIZE_MAX - b->size) { b->failed = 1; return; }
    if (b->size + count > b->capacity) {
        size_t capacity = b->size + count;
        if (capacity < SIZE_MAX / 2) capacity *= 2;
        void *next = realloc(b->data, capacity);
        if (!next) { b->failed = 1; return; }
        b->data = next; b->capacity = capacity;
    }
    if (count) memcpy(b->data + b->size, data, count);
    b->size += count;
}
static void integer(Buffer *b, uint64_t value, unsigned bytes) {
    uint8_t data[8];
    for (unsigned i = 0; i < bytes; i++) data[bytes - i - 1] = (uint8_t)(value >> (8 * i));
    append(b, data, bytes);
}
static void id(Buffer *b, uint32_t value) {
    unsigned bytes = value > 0xffffff ? 4 : value > 0xffff ? 3 : value > 0xff ? 2 : 1;
    integer(b, value, bytes);
}
static void length(Buffer *b, size_t size) {
    unsigned bytes = 1;
    while (bytes < 8 && size >= ((UINT64_C(1) << (7 * bytes)) - 1)) bytes++;
    integer(b, (UINT64_C(1) << (7 * bytes)) | size, bytes);
}
static void element(Buffer *b, uint32_t tag, const void *data, size_t size) {
    id(b, tag); length(b, size); append(b, data, size);
}
static void number(Buffer *b, uint32_t tag, uint64_t value) {
    unsigned bytes = 1;
    while (bytes < 8 && value >> (8 * bytes)) bytes++;
    id(b, tag); length(b, bytes); integer(b, value, bytes);
}
static void real(Buffer *b, uint32_t tag, double value) {
    uint64_t bits; memcpy(&bits, &value, sizeof(bits));
    id(b, tag); length(b, 8); integer(b, bits, 8);
}
static void text(Buffer *b, uint32_t tag, const char *value) { element(b, tag, value, strlen(value)); }
static void master(Buffer *b, uint32_t tag, Buffer *child) {
    if (child->failed) b->failed = 1;
    element(b, tag, child->data, child->size);
    free(child->data); *child = (Buffer){0};
}
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static int pcm16(const uint8_t *wav, size_t size, const uint8_t **pcm, size_t *samples) {
    if (!wav || size < 12 || memcmp(wav, "RIFF", 4) || memcmp(wav + 8, "WAVE", 4) ||
        (uint64_t)le32(wav + 4) + 8 != size) return 0;
    int format = 0; size_t pos = 12; *pcm = NULL;
    while (pos + 8 <= size) {
        size_t count = le32(wav + pos + 4), start = pos + 8;
        if (count > size - start) return 0;
        const uint8_t *p = wav + start;
        if (!memcmp(wav + pos, "fmt ", 4)) {
            static const uint8_t guid[16] = {1,0,0,0,0,0,16,0,128,0,0,170,0,56,155,113};
            if (count < 16) return 0;
            format = (le16(p) == 1 || (le16(p) == 0xfffe && count >= 40 &&
                le16(p + 16) >= 22 && le16(p + 18) == 16 && !memcmp(p + 24, guid, 16))) &&
                le16(p + 2) == 1 && le32(p + 4) == 16000 && le32(p + 8) == 32000 &&
                le16(p + 12) == 2 && le16(p + 14) == 16;
        } else if (!memcmp(wav + pos, "data", 4)) {
            if (*pcm || count % 2) return 0;
            *pcm = p; *samples = count / 2;
        }
        pos = start + count + (count & 1);
    }
    return pos == size && format && *pcm && *samples;
}

/* Upload stream: every 20 ms frame is analyzed and Opus-encoded as it arrives,
 * so stopping only needs the trim decision and WebM assembly. Packets of
 * removed frames are omitted; cuts sit inside padded non-speech runs. */
struct GvUploadStream {
    OpusEncoder *encoder;
    GvVad *vad;
    int delay, failed, trim;
    size_t samples, frames, capacity;
    int16_t frame[GV_FRAME_SAMPLES];
    size_t pending;
    uint8_t carry, has_carry;
    uint8_t *decisions; // Nonzero flags while recording, trim decisions at the end.
    size_t *offsets; // Packet k is packets.data[offsets[k] .. offsets[k + 1]).
    size_t packet_count, packet_capacity;
    Buffer packets;
};

GvUploadStream *gv_stream_new(void) {
    GvUploadStream *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    int error;
    s->encoder = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &error);
    s->vad = gv_vad_new();
    s->trim = 1;
    if (!s->encoder || !s->vad ||
        opus_encoder_ctl(s->encoder, OPUS_SET_BITRATE(16000)) != OPUS_OK ||
        opus_encoder_ctl(s->encoder, OPUS_SET_VBR(1)) != OPUS_OK ||
        opus_encoder_ctl(s->encoder, OPUS_GET_LOOKAHEAD(&s->delay)) != OPUS_OK) {
        gv_stream_free(s);
        return NULL;
    }
    return s;
}
void gv_stream_free(GvUploadStream *s) {
    if (!s) return;
    if (s->encoder) opus_encoder_destroy(s->encoder);
    gv_vad_free(s->vad);
    free(s->decisions); free(s->offsets); free(s->packets.data);
    free(s);
}
size_t gv_stream_speech_map(const GvUploadStream *s, uint8_t *out, size_t capacity) {
    if (!s || s->failed || !s->trim || s->has_carry || !out) return 0;
    size_t frames = s->frames + (s->pending != 0);
    if (!frames || frames > capacity) return 0;
    return gv_vad_speech_map(s->vad, s->frame, s->pending, out) == 0 ? frames : 0;
}
static int encode_packet(GvUploadStream *s, const int16_t *frame) {
    uint8_t packet[1276];
    int bytes = opus_encode(s->encoder, frame, GV_FRAME_SAMPLES, packet, sizeof(packet));
    if (bytes < 0) return -1;
    if (s->packet_count + 2 > s->packet_capacity) {
        size_t capacity = s->packet_capacity ? s->packet_capacity * 2 : 1024;
        size_t *next = realloc(s->offsets, capacity * sizeof(*next));
        if (!next) return -1;
        s->offsets = next; s->packet_capacity = capacity;
    }
    if (!s->packet_count) s->offsets[0] = 0;
    append(&s->packets, packet, (size_t)bytes);
    if (s->packets.failed) return -1;
    s->offsets[++s->packet_count] = s->packets.size;
    return 0;
}
static int finish_frame(GvUploadStream *s, size_t filled) {
    for (size_t i = filled; i < GV_FRAME_SAMPLES; i++) s->frame[i] = 0;
    if (s->frames == s->capacity) {
        size_t capacity = s->capacity ? s->capacity * 2 : 1024;
        uint8_t *decisions = realloc(s->decisions, capacity);
        if (!decisions) return -1;
        s->decisions = decisions;
        s->capacity = capacity;
    }
    s->decisions[s->frames] = 1;
    if ((s->trim && gv_analyze_frame(s->vad, s->frame, &s->decisions[s->frames]) < 0) ||
        encode_packet(s, s->frame) < 0) return -1;
    s->frames++;
    return 0;
}
int gv_stream_push(GvUploadStream *s, const uint8_t *pcm, size_t bytes) {
    if (!s || s->failed) return -1;
    size_t i = 0;
    if (s->has_carry && bytes) { // PCM16LE may arrive split inside a sample.
        s->frame[s->pending++] = (int16_t)(uint16_t)(s->carry | (unsigned)pcm[0] << 8);
        s->samples++; s->has_carry = 0; i = 1;
        if (s->pending == GV_FRAME_SAMPLES) {
            if (finish_frame(s, GV_FRAME_SAMPLES) < 0) { s->failed = 1; return -1; }
            s->pending = 0;
        }
    }
    for (; i + 1 < bytes; i += 2) {
        s->frame[s->pending++] = (int16_t)le16(pcm + i);
        s->samples++;
        if (s->pending == GV_FRAME_SAMPLES) {
            if (finish_frame(s, GV_FRAME_SAMPLES) < 0) { s->failed = 1; return -1; }
            s->pending = 0;
        }
    }
    if (i < bytes) { s->carry = pcm[i]; s->has_carry = 1; }
    return 0;
}

static int write_webm(GvUploadStream *s, size_t kept_samples, uint8_t **output, size_t *output_size) {
    size_t total = s->packet_count, kept_packets = 0;
    // Packet k mostly carries source frame k (shifted by the encoder lookahead);
    // flush packets after the source follow the final frame's decision.
    #define KEPT(k) (s->decisions[(k) < s->frames ? (k) : s->frames - 1] != 2)
    for (size_t k = 0; k < total; k++) kept_packets += KEPT(k);
    uint64_t decoded = (uint64_t)kept_packets * GV_FRAME_SAMPLES - (uint64_t)s->delay;
    if (kept_samples > decoded) kept_samples = (size_t)decoded; // Tail removed: no flush packets.
    Buffer result = {0}, header = {0}, info = {0}, tracks = {0}, track = {0}, audio = {0}, cluster = {0};
    number(&header, 0x4286, 1); number(&header, 0x42f7, 1);
    number(&header, 0x42f2, 4); number(&header, 0x42f3, 8);
    text(&header, 0x4282, "webm"); number(&header, 0x4287, 4); number(&header, 0x4285, 2);
    master(&result, 0x1a45dfa3, &header);
    id(&result, 0x18538067); integer(&result, UINT64_C(0x01ffffffffffffff), 8); // Unknown segment length.
    number(&info, 0x2ad7b1, 1000000); text(&info, 0x4d80, "Givoice"); text(&info, 0x5741, "Givoice");
    real(&info, 0x4489, kept_samples / 16.0); master(&result, 0x1549a966, &info);
    number(&track, 0xd7, 1); number(&track, 0x73c5, 1); number(&track, 0x83, 2);
    text(&track, 0x86, "A_OPUS");
    uint8_t opus_head[19] = {'O','p','u','s','H','e','a','d',1,1,0,0,0x80,0x3e,0,0,0,0,0};
    unsigned skip = (unsigned)s->delay * 3; // OpusHead always counts at 48 kHz.
    opus_head[10] = (uint8_t)skip; opus_head[11] = (uint8_t)(skip >> 8);
    element(&track, 0x63a2, opus_head, sizeof(opus_head));
    number(&track, 0x56aa, (uint64_t)s->delay * 1000000000 / 16000);
    number(&track, 0x56bb, 80000000);
    real(&audio, 0xb5, 48000); number(&audio, 0x9f, 1);
    master(&track, 0xe1, &audio); master(&tracks, 0xae, &track); master(&result, 0x1654ae6b, &tracks);
    size_t f = 0;
    for (size_t k = 0; k < total && !result.failed; k++) {
        if (!KEPT(k)) continue;
        if (f % 1500 == 0) {
            if (f) master(&result, 0x1f43b675, &cluster);
            number(&cluster, 0xe7, f * 20);
        }
        Buffer block = {0};
        integer(&block, 0x81, 1); integer(&block, (f % 1500) * 20, 2); integer(&block, 0, 1);
        append(&block, s->packets.data + s->offsets[k], s->offsets[k + 1] - s->offsets[k]);
        if (++f == kept_packets) {
            Buffer group = {0}; master(&group, 0xa1, &block);
            // Discard only the padded final samples after the encoder lookahead.
            uint64_t padding = (decoded - kept_samples) * UINT64_C(1000000000) / 16000;
            // DiscardPadding is a signed EBML integer; use eight bytes so a
            // positive duration never acquires a negative sign bit.
            id(&group, 0x75a2); length(&group, 8); integer(&group, padding, 8);
            master(&cluster, 0xa0, &group);
        } else master(&cluster, 0xa3, &block);
        if (cluster.failed) result.failed = 1;
    }
    #undef KEPT
    master(&result, 0x1f43b675, &cluster);
    if (result.failed) { free(result.data); return -1; }
    *output = result.data; *output_size = result.size;
    return 3;
}

int gv_stream_finish(GvUploadStream *s, uint8_t **output, size_t *output_size) {
    if (!output || !output_size) return -1;
    *output = NULL; *output_size = 0;
    gv_report_clear();
    if (!s) return -1;
    // Keep sub-frame captures as WAV. Some decoders cannot apply pre-skip and
    // end padding to the same packet reliably; meaningful speech is longer.
    int usable = !s->failed && !s->has_carry && s->samples >= GV_FRAME_SAMPLES;
    s->failed = 1; // A finished stream cannot accept more audio.
    if (!usable) return -1;
    size_t source_frames = s->frames;
    if (s->pending) {
        if (finish_frame(s, s->pending) < 0) return -1;
        source_frames = s->frames; s->pending = 0;
    }
    // Flush the encoder lookahead with silent packets.
    static const int16_t silence[GV_FRAME_SAMPLES];
    size_t needed = (s->samples + (size_t)s->delay + GV_FRAME_SAMPLES - 1) / GV_FRAME_SAMPLES;
    while (s->packet_count < needed)
        if (encode_packet(s, silence) < 0) return -1;
    size_t removed = 0;
    if (s->trim) {
        int decided = gv_trim_decide(s->vad, s->decisions, source_frames, s->samples, &removed);
        if (decided < 0) return -1;
        if (decided == 2) return 2;
    } else memset(s->decisions, 0, source_frames);
    int result = write_webm(s, s->samples - removed, output, output_size);
    // Platform splitters accept PCM WAV only. If an unusually long input
    // exceeds the API upload budget even after encoding, callers fall back to
    // the WAV path so its existing chunking/fallback behavior remains valid.
    if (result == 3 && *output_size > 24u * 1024u * 1024u) {
        gv_audio_free(*output); *output = NULL; *output_size = 0; return -1;
    }
    return result;
}
size_t gv_stream_samples(const GvUploadStream *s) { return s ? s->samples : 0; }

static int encode_wav(const uint8_t *input, size_t size, int trim, uint8_t **output, size_t *output_size) {
    const uint8_t *pcm; size_t samples = 0;
    if (!pcm16(input, size, &pcm, &samples)) return -1;
    GvUploadStream *s = gv_stream_new();
    if (!s) return -1;
    s->trim = trim;
    int result = gv_stream_push(s, pcm, samples * 2) < 0 ? -1 : gv_stream_finish(s, output, output_size);
    gv_stream_free(s);
    return result;
}
int gv_encode_webm(const uint8_t *input, size_t size, uint8_t **output, size_t *output_size) {
    if (!output || !output_size) return -1;
    int result = encode_wav(input, size, 0, output, output_size);
    return result == 3 ? 1 : -1;
}

int gv_prepare_upload(const uint8_t *input, size_t size, uint8_t **output, size_t *output_size) {
    if (!output || !output_size) return -1;
    int result = encode_wav(input, size, 1, output, output_size);
    if (result == 2 || result == 3) return result;
    // Encoding unavailable: retain the trimmed WAV or the original.
    return gv_trim_wav(input, size, output, output_size);
}
