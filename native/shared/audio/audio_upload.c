#include "givoice_audio.h"
#include "opus.h"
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

int gv_encode_webm(const uint8_t *input, size_t size, uint8_t **output, size_t *output_size) {
    if (!output || !output_size) return -1;
    *output = NULL; *output_size = 0;
    const uint8_t *pcm; size_t samples = 0;
    // Keep sub-frame captures as WAV. Some decoders cannot apply pre-skip and
    // end padding to the same packet reliably; meaningful speech is longer.
    if (!pcm16(input, size, &pcm, &samples) || samples < 320) return -1;
    int error, delay = 0;
    OpusEncoder *encoder = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &error);
    if (!encoder) return -1;
    if (opus_encoder_ctl(encoder, OPUS_SET_BITRATE(16000)) != OPUS_OK ||
        opus_encoder_ctl(encoder, OPUS_SET_VBR(1)) != OPUS_OK ||
        opus_encoder_ctl(encoder, OPUS_GET_LOOKAHEAD(&delay)) != OPUS_OK) {
        opus_encoder_destroy(encoder); return -1;
    }
    Buffer result = {0}, header = {0}, info = {0}, tracks = {0}, track = {0}, audio = {0}, cluster = {0};
    number(&header, 0x4286, 1); number(&header, 0x42f7, 1);
    number(&header, 0x42f2, 4); number(&header, 0x42f3, 8);
    text(&header, 0x4282, "webm"); number(&header, 0x4287, 4); number(&header, 0x4285, 2);
    master(&result, 0x1a45dfa3, &header);
    id(&result, 0x18538067); integer(&result, UINT64_C(0x01ffffffffffffff), 8); // Unknown segment length.
    number(&info, 0x2ad7b1, 1000000); text(&info, 0x4d80, "Givoice"); text(&info, 0x5741, "Givoice");
    real(&info, 0x4489, samples / 16.0); master(&result, 0x1549a966, &info);
    number(&track, 0xd7, 1); number(&track, 0x73c5, 1); number(&track, 0x83, 2);
    text(&track, 0x86, "A_OPUS");
    uint8_t opus_head[19] = {'O','p','u','s','H','e','a','d',1,1,0,0,0x80,0x3e,0,0,0,0,0};
    unsigned skip = (unsigned)delay * 3; // OpusHead always counts at 48 kHz.
    opus_head[10] = (uint8_t)skip; opus_head[11] = (uint8_t)(skip >> 8);
    element(&track, 0x63a2, opus_head, sizeof(opus_head));
    number(&track, 0x56aa, (uint64_t)delay * 1000000000 / 16000);
    number(&track, 0x56bb, 80000000);
    real(&audio, 0xb5, 48000); number(&audio, 0x9f, 1);
    master(&track, 0xe1, &audio); master(&tracks, 0xae, &track); master(&result, 0x1654ae6b, &tracks);
    size_t frames = (samples + (size_t)delay + 319) / 320;
    for (size_t f = 0; f < frames && !result.failed; f++) {
        if (f % 1500 == 0) {
            if (f) master(&result, 0x1f43b675, &cluster);
            number(&cluster, 0xe7, f * 20);
        }
        int16_t frame[320]; uint8_t packet[1276];
        for (size_t i = 0; i < 320; i++) {
            size_t sample = f * 320 + i;
            frame[i] = sample < samples ? (int16_t)le16(pcm + sample * 2) : 0;
        }
        int bytes = opus_encode(encoder, frame, 320, packet, sizeof(packet));
        if (bytes < 0) { result.failed = 1; break; }
        Buffer block = {0};
        integer(&block, 0x81, 1); integer(&block, (f % 1500) * 20, 2); integer(&block, 0, 1);
        append(&block, packet, (size_t)bytes);
        if (f + 1 == frames) {
            Buffer group = {0}; master(&group, 0xa1, &block);
            // Flush encoder lookahead, then discard only the padded final samples.
            uint64_t padding = (frames * 320 - samples - (size_t)delay) * UINT64_C(1000000000) / 16000;
            // DiscardPadding is a signed EBML integer; use eight bytes so a
            // positive duration never acquires a negative sign bit.
            id(&group, 0x75a2); length(&group, 8); integer(&group, padding, 8);
            master(&cluster, 0xa0, &group);
        } else master(&cluster, 0xa3, &block);
        if (cluster.failed) result.failed = 1;
    }
    master(&result, 0x1f43b675, &cluster);
    opus_encoder_destroy(encoder);
    if (result.failed) { free(result.data); return -1; }
    *output = result.data; *output_size = result.size;
    return 1;
}

int gv_prepare_upload(const uint8_t *input, size_t size, uint8_t **output, size_t *output_size) {
    if (!output || !output_size) return -1;
    int trimmed = gv_trim_wav(input, size, output, output_size);
    if (trimmed == 2) return 2;
    uint8_t *webm = NULL; size_t bytes = 0;
    if (gv_encode_webm(trimmed == 1 ? *output : input, trimmed == 1 ? *output_size : size,
                       &webm, &bytes) == 1) {
        // Platform splitters accept PCM WAV only. If an unusually long input
        // exceeds the API upload budget even after encoding, retain that WAV
        // path so its existing chunking/fallback behavior remains valid.
        if (bytes > 24u * 1024u * 1024u) { gv_audio_free(webm); return trimmed; }
        gv_audio_free(*output); *output = webm; *output_size = bytes;
        return 3;
    }
    return trimmed;
}
