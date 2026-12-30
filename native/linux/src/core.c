#define _POSIX_C_SOURCE 200809L
#include "core.h"
#include <curl/curl.h>
#include <json-glib/json-glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../shared/audio/include/givoice_audio.h"

#define FAIL(...) g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, __VA_ARGS__)
Provider provider_from_key(const char *key) {
    if (g_str_has_prefix(key, "gsk_"))
        return PROVIDER_GROQ;
    if (g_str_has_prefix(key, "sk-"))
        return PROVIDER_OPENAI;
    if (g_str_has_prefix(key, "sk_"))
        return PROVIDER_ELEVENLABS;
    return PROVIDER_NONE;
}
char *masked_api_key(const char *key) {
    glong length = g_utf8_strlen(key, -1);
    if (length <= 20)
        return g_strnfill(length, '*');
    g_autofree char *prefix = g_utf8_substring(key, 0, 10);
    g_autofree char *middle = g_strnfill(length - 20, '*');
    return g_strconcat(prefix, middle, g_utf8_offset_to_pointer(key, length - 10), NULL);
}
char *clean_text(const char *text) {
    GString *out = g_string_new(NULL);
    while (*text) {
        if (*text == '[') {
            const char *end = strchr(text, ']');
            if (end) {
                text = end + 1;
                continue;
            }
        }
        gunichar c = g_utf8_get_char(text);
        if (g_unichar_isspace(c)) {
            if (out->len && out->str[out->len - 1] != ' ')
                g_string_append_c(out, ' ');
        } else
            g_string_append_unichar(out, c);
        text = g_utf8_next_char(text);
    }
    g_strchomp(out->str);
    return g_string_free(out, FALSE);
}
gboolean split_rule(char *line, char **from, char **to, gboolean *command) {
    char *sep = strstr(line, "=>");
    *command = sep && sep > line && sep[-1] == '=';
    if (!sep)
        sep = strstr(line, "->");
    if (!sep)
        return FALSE;
    sep[*command ? -1 : 0] = 0;
    *from = g_strstrip(line);
    *to = g_strstrip(sep + 2);
    return **from != 0;
}

static char *command_key(const char *text) {
    GString *key = g_string_new(NULL);
    gboolean started = FALSE;
    gsize end = 0;
    for (; *text; text = g_utf8_next_char(text)) {
        gunichar c = g_utf8_get_char(text);
        if (g_utf8_strchr(".,!?;:…。，、！？；：‘’“”'\"「」『』（）()", -1, c))
            continue;
        if (g_unichar_isspace(c)) {
            if (started)
                g_string_append_unichar(key, c);
        } else {
            started = TRUE;
            g_string_append_unichar(key, g_unichar_tolower(c));
            end = key->len;
        }
    }
    g_string_truncate(key, end);
    return g_string_free(key, FALSE);
}

#include "../../shared/audio/include/givoice_commands.h"

char *apply_replacements(const char *text, const char *rules, int threshold) {
    g_autofree char *best = NULL;
    g_autofree gunichar *units = NULL;
    int score = threshold * 100 - 1;
    g_auto(GStrv) lines = g_strsplit(rules, "\n", -1);
    g_autofree char *spoken = NULL;
    for (int i = 0; lines[i]; i++) {
        if (!strstr(lines[i], "==>"))
            continue;
        g_autofree char *copy = g_strdup(lines[i]);
        char *from, *to;
        gboolean command;
        if (!split_rule(copy, &from, &to, &command) || !command)
            continue;
        if (!spoken)
            spoken = command_key(text);
        if (!*spoken)
            break;
        g_auto(GStrv) aliases = g_strsplit(from, ",", -1);
        for (int j = 0; aliases[j]; j++) {
            g_autofree char *key = command_key(aliases[j]);
            if (g_str_equal(spoken, key))
                return g_strdup(to);
            if (threshold >= 100 || !*key || strlen(spoken) > 512 || strlen(key) > 512)
                continue;
            if (!units)
                units = g_utf8_to_ucs4_fast(spoken, -1, NULL);
            g_autofree gunichar *alias = g_utf8_to_ucs4_fast(key, -1, NULL);
            int match = gv_similarity(units, g_utf8_strlen(spoken, -1), alias, g_utf8_strlen(key, -1));
            if (match > score) {
                score = match;
                g_free(best);
                best = g_strdup(to);
            }
        }
    }
    if (best)
        return g_steal_pointer(&best);
    char *result = g_strdup(text);
    for (int i = 0; lines[i]; i++) {
        char *from, *to;
        gboolean command;
        if (!split_rule(lines[i], &from, &to, &command) || command)
            continue;
        g_auto(GStrv) parts = g_strsplit(result, from, -1);
        g_free(result);
        result = g_strjoinv(to, parts);
    }
    return result;
}
static void le16(unsigned char *p, guint16 n) {
    p[0] = n;
    p[1] = n >> 8;
}
static void le32(unsigned char *p, guint32 n) {
    for (int i = 0; i < 4; i++)
        p[i] = n >> (8 * i);
}
gboolean wav_header(FILE *file, guint32 bytes) {
    unsigned char h[44] = {0};
    memcpy(h, "RIFF", 4);
    le32(h + 4, bytes + 36);
    memcpy(h + 8, "WAVEfmt ", 8);
    le32(h + 16, 16);
    le16(h + 20, 1);
    le16(h + 22, 1);
    le32(h + 24, 16000);
    le32(h + 28, 32000);
    le16(h + 32, 2);
    le16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    le32(h + 40, bytes);
    return fseek(file, 0, SEEK_SET) == 0 && fwrite(h, 1, 44, file) == 44;
}
typedef struct {
    GString *body;
    GCancellable *cancel;
    size_t limit;
} Transfer;
static size_t receive(char *data, size_t size, size_t count, void *user) {
    Transfer *t = user;
    size_t bytes = size * count;
    if (bytes > t->limit - t->body->len)
        return 0;
    g_string_append_len(t->body, data, bytes);
    return bytes;
}
static int progress(void *user, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d) {
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    return g_cancellable_is_cancelled(((Transfer *)user)->cancel);
}
static void field(curl_mime *mime, const char *name, const char *value) {
    curl_mimepart *part = curl_mime_addpart(mime);
    curl_mime_name(part, name);
    curl_mime_data(part, value, CURL_ZERO_TERMINATED);
}
static char *transcribe_single(const char *path, const Settings *s, GCancellable *cancel,
                               GError **error) {
    if (g_cancellable_set_error_if_cancelled(cancel, error))
        return NULL;
    Provider p = provider_from_key(s->api_key);
    if (!p || strpbrk(s->api_key, "\r\n")) {
        FAIL("설정에서 OpenAI, ElevenLabs 또는 Groq API 키를 입력하세요");
        return NULL;
    }
#ifndef GIVOICE_TEST_ENDPOINT
    const char *urls[] = {"", "https://api.openai.com/v1/audio/transcriptions",
                          "https://api.elevenlabs.io/v1/speech-to-text",
                          "https://api.groq.com/openai/v1/audio/transcriptions"};
#endif
    CURL *curl = curl_easy_init();
    if (!curl) {
        FAIL("네트워크 초기화 실패");
        return NULL;
    }
    curl_mime *mime = curl_mime_init(curl);
    field(mime, p == PROVIDER_ELEVENLABS ? "model_id" : "model", s->models[p]);
    if (*s->language)
        field(mime, p == PROVIDER_ELEVENLABS ? "language_code" : "language", s->language);
    if (*s->keyterms) {
        if (p == PROVIDER_ELEVENLABS) {
            g_auto(GStrv) terms = g_strsplit(s->keyterms, "\n", -1);
            for (int i = 0; terms[i]; i++)
                if (*g_strstrip(terms[i]))
                    field(mime, "keyterms", terms[i]);
        } else {
            g_auto(GStrv) terms = g_strsplit(s->keyterms, "\n", -1);
            for (int i = 0; terms[i]; i++)
                g_strstrip(terms[i]);
            g_autofree char *joined = g_strjoinv(", ", terms);
            g_autofree char *prompt = g_strdup_printf("고유명사 표기 참고: %s", joined);
            field(mime, "prompt", prompt);
        }
    }
    if (p == PROVIDER_ELEVENLABS && supports_no_verbatim(s->models[p]))
        field(mime, "no_verbatim", s->no_verbatim ? "true" : "false");
    curl_mimepart *part = curl_mime_addpart(mime);
    curl_mime_name(part, "file");
    curl_mime_filedata(part, path);
    curl_mime_type(part, g_str_has_suffix(path, ".webm") ? "audio/webm" : "audio/wav");
    g_autofree char *auth = g_strdup_printf(
        p == PROVIDER_ELEVENLABS ? "xi-api-key: %s" : "Authorization: Bearer %s", s->api_key);
    struct curl_slist *headers = curl_slist_append(NULL, auth);
    Transfer t = {g_string_new(NULL), cancel, 4 * 1024 * 1024};
#ifdef GIVOICE_TEST_ENDPOINT
    curl_easy_setopt(curl, CURLOPT_URL, GIVOICE_TEST_ENDPOINT);
#else
    curl_easy_setopt(curl, CURLOPT_URL, urls[p]);
#endif
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 180L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &t);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    CURLcode code = CURLE_OK;
    long status = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        g_string_truncate(t.body, 0);
        code = curl_easy_perform(curl);
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        g_autofree char *event = g_strdup_printf("transcription HTTP=%ld attempt=%d transport=%d",
                                                 status, attempt + 1, code);
        debug_log(event);
        if (g_cancellable_is_cancelled(cancel) ||
            (code == CURLE_OK && status != 408 && status != 429 && status < 500))
            break;
        if (attempt == 0)
            for (int i = 0; i < 10 && !g_cancellable_is_cancelled(cancel); i++)
                g_usleep(100000);
    }
    char *result = NULL;
    if (g_cancellable_set_error_if_cancelled(cancel, error)) {
    } else if (code != CURLE_OK)
        FAIL("전사 연결 실패: %s", curl_easy_strerror(code));
    else if (status < 200 || status >= 300)
        FAIL("전사 실패 (HTTP %ld). API 키·모델·사용 한도를 확인하세요. 녹음은 보관됩니다.",
             status);
    else {
        g_autoptr(JsonParser) parser = json_parser_new();
        if (json_parser_load_from_data(parser, t.body->str, t.body->len, error)) {
            JsonNode *root = json_parser_get_root(parser);
            JsonNode *node = JSON_NODE_HOLDS_OBJECT(root)
                                 ? json_object_get_member(json_node_get_object(root), "text")
                                 : NULL;
            if (node && JSON_NODE_HOLDS_VALUE(node) &&
                json_node_get_value_type(node) == G_TYPE_STRING) {
                result = clean_text(json_node_get_string(node));
                if (p != PROVIDER_ELEVENLABS && *s->keyterms) {
                    g_auto(GStrv) terms = g_strsplit(s->keyterms, "\n", -1);
                    for (int i = 0; terms[i]; i++)
                        g_strstrip(terms[i]);
                    g_autofree char *joined = g_strjoinv(", ", terms);
                    g_autofree char *echo = g_strdup_printf("고유명사 표기 참고: %s", joined);
                    g_autofree char *candidate = g_strdup(result);
                    gsize n = strlen(candidate);
                    while (n && strchr(".! ", candidate[n - 1]))
                        candidate[--n] = 0;
                    if (g_str_equal(candidate, echo)) {
                        g_free(result);
                        result = g_strdup("");
                    }
                }
            } else
                FAIL("전사 응답에 텍스트가 없습니다");
        }
    }
    g_string_free(t.body, TRUE);
    curl_slist_free_all(headers);
    curl_mime_free(mime);
    curl_easy_cleanup(curl);
    return result;
}
static char *transcribe_prepared(const char *path, const Settings *s, GCancellable *cancel, GError **error) {
    GStatBuf st;
    if (g_stat(path, &st) < 0) {
        FAIL("녹음 파일을 읽을 수 없습니다");
        return NULL;
    }
    if (st.st_size <= 24 * 1024 * 1024 || provider_from_key(s->api_key) == PROVIDER_ELEVENLABS)
        return transcribe_single(path, s, cancel, error);
    FILE *in = fopen(path, "rb");
    if (!in) {
        FAIL("녹음 파일을 열 수 없습니다");
        return NULL;
    }
    fseek(in, 44, SEEK_SET);
    GString *all = g_string_new(NULL);
    char buffer[32000];
    gboolean ok = TRUE;
    while (!feof(in) && ok) {
        if (g_cancellable_set_error_if_cancelled(cancel, error)) {
            ok = FALSE;
            break;
        }
        g_autofree char *tmp = NULL;
        int fd = g_file_open_tmp("givoice-part-XXXXXX.wav", &tmp, error);
        if (fd < 0) {
            ok = FALSE;
            break;
        }
        FILE *out = fdopen(fd, "wb");
        if (!out) {
            close(fd);
            g_unlink(tmp);
            FAIL("임시 녹음을 만들 수 없습니다");
            ok = FALSE;
            break;
        }
        guint32 bytes = 0;
        ok = wav_header(out, 0);
        for (int seconds = 0; seconds < 9 * 60 && ok; seconds++) {
            size_t n = fread(buffer, 1, sizeof(buffer), in);
            if (!n)
                break;
            ok = fwrite(buffer, 1, n, out) == n;
            bytes += n;
        }
        if (ferror(in))
            ok = FALSE;
        if (!wav_header(out, bytes))
            ok = FALSE;
        if (fclose(out) != 0)
            ok = FALSE;
        if (!ok) {
            FAIL("녹음 분할 중 파일 오류");
            g_unlink(tmp);
            break;
        }
        if (bytes) {
            g_autofree char *text = transcribe_single(tmp, s, cancel, error);
            if (!text)
                ok = FALSE;
            else if (*text) {
                if (all->len)
                    g_string_append_c(all, ' ');
                g_string_append(all, text);
            }
        }
        g_unlink(tmp);
    }
    fclose(in);
    if (!ok) {
        g_string_free(all, TRUE);
        return NULL;
    }
    return g_string_free(all, FALSE);
}
static void log_audio_preparation(const char *outcome, size_t original, size_t upload, gint64 started,
                                  gboolean streamed) {
    g_autofree char *event = g_strdup_printf(
        "audio_prepare outcome=%s original_bytes=%zu upload_bytes=%zu saved_bytes=%zu processing_ms=%.3f streamed=%d",
        outcome, original, upload, original > upload ? original - upload : 0,
        (g_get_monotonic_time() - started) / 1000.0, streamed ? 1 : 0);
    debug_log(event);
    // Same thread as the trim decision; numbers only, no audio or text.
    if (*gv_audio_report()) {
        g_autofree char *voice = g_strconcat("audio_voice ", gv_audio_report(), NULL);
        debug_log(voice);
    }
}
char *transcribe(const char *path, const Settings *s, GCancellable *cancel, GError **error) {
    return transcribe_upload(path, NULL, s, cancel, error);
}
char *transcribe_upload(const char *path, GvUploadStream *upload, const Settings *s,
                        GCancellable *cancel, GError **error) {
    gint64 started = g_get_monotonic_time();
    if (g_cancellable_set_error_if_cancelled(cancel, error)) return NULL;
    guint8 *trimmed = NULL;
    size_t trimmed_size = 0, original_size = 0;
    int result = -1;
    gboolean streamed = FALSE;
    GStatBuf file_stat;
    // The recorder writes a 44-byte header; use the stream only if it saw every sample.
    if (upload && g_stat(path, &file_stat) == 0 && file_stat.st_size >= 44 &&
        (guint64)(file_stat.st_size - 44) == (guint64)gv_stream_samples(upload) * 2) {
        original_size = (size_t)file_stat.st_size;
        result = gv_stream_finish(upload, &trimmed, &trimmed_size);
        streamed = result == 2 || result == 3;
    }
    if (!streamed) {
        g_autofree char *original = NULL;
        gsize size = 0;
        if (!g_file_get_contents(path, &original, &size, NULL))
            return transcribe_prepared(path, s, cancel, error);
        original_size = size;
        result = gv_prepare_upload((const guint8 *)original, original_size, &trimmed, &trimmed_size);
    }
    if (g_cancellable_set_error_if_cancelled(cancel, error)) {
        gv_audio_free(trimmed);
        return NULL;
    }
    if (result == 2) {
        log_audio_preparation("no_speech", original_size, 0, started, streamed);
        return g_strdup("");
    }
    if (result != 1 && result != 3) {
        gv_audio_free(trimmed);
        log_audio_preparation(result == 0 ? "unchanged" : "fallback", original_size, original_size, started,
                              streamed);
        return transcribe_prepared(path, s, cancel, error);
    }
    g_autofree char *temporary = NULL;
    int fd = g_file_open_tmp(result == 3 ? "givoice-upload-XXXXXX.webm" : "givoice-trim-XXXXXX.wav", &temporary, NULL);
    gboolean saved = FALSE;
    if (fd >= 0) {
        FILE *file = fdopen(fd, "wb");
        if (file) {
            saved = fwrite(trimmed, 1, trimmed_size, file) == trimmed_size;
            if (fclose(file) != 0) saved = FALSE;
        } else close(fd);
    }
    gv_audio_free(trimmed);
    if (!saved) {
        if (temporary) g_unlink(temporary);
        log_audio_preparation("fallback", original_size, original_size, started, streamed);
        return transcribe_prepared(path, s, cancel, error);
    }
    log_audio_preparation(result == 3 ? "compressed" : "trimmed", original_size, trimmed_size, started,
                          streamed);
    char *text = transcribe_prepared(temporary, s, cancel, error);
    g_unlink(temporary);
    return text;
}
void prune_recordings(const char *dir, int hours) {
    g_autofree char *log = g_build_filename(dir, "debug.log", NULL);
    char *contents = NULL;
    gsize length;
    if (g_file_get_contents(log, &contents, &length, NULL)) {
        g_auto(GStrv) lines = g_strsplit(contents, "\n", -1);
        g_free(contents);
        GString *kept = g_string_new(NULL);
        gint64 cutoff_ms = g_get_real_time() / 1000 - (gint64)hours * 3600 * 1000;
        for (int i = 0; lines[i]; i++)
            if (g_ascii_strtoll(lines[i], NULL, 10) >= cutoff_ms) {
                g_string_append(kept, lines[i]);
                g_string_append_c(kept, '\n');
            }
        g_file_set_contents_full(log, kept->str, kept->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600,
                                 NULL);
        g_string_free(kept, TRUE);
    }

    g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
    if (!d)
        return;
    gint64 cutoff = g_get_real_time() / G_USEC_PER_SEC - (gint64)hours * 3600;
    const char *name;
    while ((name = g_dir_read_name(d))) {
        if (!g_str_has_prefix(name, "recording-") || !g_str_has_suffix(name, ".wav"))
            continue;
        g_autofree char *path = g_build_filename(dir, name, NULL);
        GStatBuf st;
        if (g_lstat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_mtime < cutoff)
            g_unlink(path);
    }
}

gboolean supports_no_verbatim(const char *model) {
    return g_str_equal(model, "scribe_v3") || g_str_equal(model, "scribe_v2") ||
           g_str_equal(model, "scribe_v2_medical") || g_str_equal(model, "scribe_v3_live") ||
           g_str_equal(model, "scribe_v2_realtime");
}

static gboolean transcription_model(Provider p, const char *name) {
    gboolean supported = p == PROVIDER_ELEVENLABS ? g_str_has_prefix(name, "scribe")
                         : p == PROVIDER_GROQ
                             ? g_str_has_prefix(name, "whisper-")
                             : (strstr(name, "transcribe") || g_str_equal(name, "whisper-1"));
    return supported && !strstr(name, "realtime") && !g_str_has_suffix(name, "_live") &&
           !g_regex_match_simple("-[0-9]{4}-[0-9]{2}-[0-9]{2}$", name, 0, 0);
}
static gint compare_models(gconstpointer a, gconstpointer b) {
    return g_strcmp0(*(char *const *)a, *(char *const *)b);
}
char *const scribe_models[] = {"scribe_v3", "scribe_v2", "scribe_v2_medical", "scribe_v1", NULL};
char *const live_scribe_models[] = {"scribe_v3_live", "scribe_v2_realtime", NULL};
gboolean streaming_model(Provider p, const char *model) {
    if (p == PROVIDER_OPENAI)
        return !g_strcmp0(model, "gpt-live-transcribe");
    return p == PROVIDER_ELEVENLABS && model && g_strv_contains((const char *const *)live_scribe_models, model);
}

static JsonNode *member(JsonNode *node, const char *key) {
    return node && JSON_NODE_HOLDS_OBJECT(node)
               ? json_object_get_member(json_node_get_object(node), key) : NULL;
}

// The public upload schema lists examples, not an exhaustive catalog.
static char **scribe_catalog(JsonNode *root, GError **error) {
    const char *path[] = {"paths", "/v1/speech-to-text", "post", "requestBody",
                          "content", "multipart/form-data", "schema", NULL};
    JsonNode *schema = root;
    for (int i = 0; path[i]; i++)
        schema = member(schema, path[i]);
    JsonNode *ref = member(schema, "$ref");
    if (ref && JSON_NODE_HOLDS_VALUE(ref) && json_node_get_value_type(ref) == G_TYPE_STRING) {
        const char *prefix = "#/components/schemas/";
        const char *name = json_node_get_string(ref);
        if (g_str_has_prefix(name, prefix))
            schema = member(member(member(root, "components"), "schemas"), name + strlen(prefix));
    }
    JsonNode *model = member(member(schema, "properties"), "model_id");
    g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
    const char *fields[] = {"enum", "examples", NULL};
    for (int i = 0; fields[i]; i++) {
        JsonNode *items = member(model, fields[i]);
        if (!items || !JSON_NODE_HOLDS_ARRAY(items))
            continue;
        JsonArray *array = json_node_get_array(items);
        for (guint j = 0; j < json_array_get_length(array); j++) {
            JsonNode *item = json_array_get_element(array, j);
            if (!JSON_NODE_HOLDS_VALUE(item) || json_node_get_value_type(item) != G_TYPE_STRING)
                continue;
            const char *id = json_node_get_string(item);
            if (g_regex_match_simple("^scribe_[a-z0-9_]+$", id, 0, 0) &&
                transcription_model(PROVIDER_ELEVENLABS, id) &&
                !g_ptr_array_find_with_equal_func(names, id, (GEqualFunc)g_str_equal, NULL))
                g_ptr_array_add(names, g_strdup(id));
        }
    }
    if (!names->len) {
        FAIL("ElevenLabs 공개 명세에서 전사 모델을 찾지 못했습니다");
        return NULL;
    }
    for (int i = 0; scribe_models[i]; i++)
        if (!g_ptr_array_find_with_equal_func(names, scribe_models[i], (GEqualFunc)g_str_equal, NULL))
            g_ptr_array_add(names, g_strdup(scribe_models[i]));
    for (int i = 0; live_scribe_models[i]; i++)
        g_ptr_array_add(names, g_strdup(live_scribe_models[i]));
    g_ptr_array_sort(names, compare_models);
    g_ptr_array_add(names, NULL);
    return (char **)g_ptr_array_free(g_steal_pointer(&names), FALSE);
}

char **fetch_models(const char *api_key, GCancellable *cancel, GError **error) {
    if (g_cancellable_set_error_if_cancelled(cancel, error))
        return NULL;
    Provider p = provider_from_key(api_key);
    if (!p || strpbrk(api_key, "\r\n")) {
        FAIL("API 키 형식을 확인하세요 (sk-, sk_, gsk_)");
        return NULL;
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        FAIL("네트워크 초기화 실패");
        return NULL;
    }
    gboolean public_schema = p == PROVIDER_ELEVENLABS;
    g_autofree char *auth = public_schema ? NULL : g_strdup_printf("Authorization: Bearer %s", api_key);
    struct curl_slist *headers = auth ? curl_slist_append(NULL, auth) : NULL;
    Transfer t = {g_string_new(NULL), cancel, (public_schema ? 16 : 4) * 1024 * 1024};
#ifdef GIVOICE_TEST_ENDPOINT
    curl_easy_setopt(curl, CURLOPT_URL, GIVOICE_TEST_ENDPOINT);
#else
    const char *urls[] = {"", "https://api.openai.com/v1/models",
                          "https://api.elevenlabs.io/openapi.json",
                          "https://api.groq.com/openai/v1/models"};
    curl_easy_setopt(curl, CURLOPT_URL, urls[p]);
#endif
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &t);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &t);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    CURLcode code = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    char **result = NULL;
    if (g_cancellable_set_error_if_cancelled(cancel, error)) {
    } else if (code != CURLE_OK)
        FAIL("모델 목록 연결 실패: %s", curl_easy_strerror(code));
    else if (public_schema && (status < 200 || status >= 300))
        FAIL("ElevenLabs 공개 명세 요청 실패 (HTTP %ld)", status);
    else if (status < 200 || status >= 300)
        FAIL("모델 목록 요청 실패 (HTTP %ld). API 키와 권한을 확인하세요.", status);
    else {
        g_autoptr(JsonParser) parser = json_parser_new();
        if (json_parser_load_from_data(parser, t.body->str, t.body->len, error)) {
            JsonNode *root = json_parser_get_root(parser);
            JsonNode *items = member(root, "data");
            if (public_schema)
                result = scribe_catalog(root, error);
            else if (!items || !JSON_NODE_HOLDS_ARRAY(items))
                FAIL("모델 목록 응답 형식이 올바르지 않습니다");
            else {
                GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
                JsonArray *array = json_node_get_array(items);
                for (guint i = 0; i < json_array_get_length(array); i++) {
                    JsonNode *item = json_array_get_element(array, i);
                    JsonNode *id = member(item, "id");
                    if (id && JSON_NODE_HOLDS_VALUE(id) &&
                        json_node_get_value_type(id) == G_TYPE_STRING) {
                        const char *name = json_node_get_string(id);
                        if (transcription_model(p, name) &&
                            !g_ptr_array_find_with_equal_func(names, name, (GEqualFunc)g_str_equal,
                                                              NULL))
                            g_ptr_array_add(names, g_strdup(name));
                    }
                }
                if (!names->len) {
                    FAIL("이 API 키에서 사용할 수 있는 음성 인식 모델이 없습니다");
                    g_ptr_array_unref(names);
                } else {
                    g_ptr_array_sort(names, compare_models);
                    g_ptr_array_add(names, NULL);
                    result = (char **)g_ptr_array_free(names, FALSE);
                }
            }
        }
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    g_string_free(t.body, TRUE);
    return result;
}

static GMutex log_mutex;
static char *log_directory;
void debug_log_init(const char *dir) {
    g_free(log_directory);
    log_directory = g_strdup(dir);
}
void debug_log(const char *event) {
    if (!log_directory)
        return;
    g_autofree char *path = g_build_filename(log_directory, "debug.log", NULL);
    g_mutex_lock(&log_mutex);
    GStatBuf log_stat;
    if (g_stat(path, &log_stat) == 0 && log_stat.st_size >= 4 * 1024 * 1024) {
        g_autofree char *previous = g_strconcat(path, ".1", NULL);
        g_rename(path, previous);
    }
    FILE *file = fopen(path, "a");
    if (file) {
        g_chmod(path, 0600);
        fprintf(file, "%" G_GINT64_FORMAT " pid=%ld %s\n", g_get_real_time() / 1000,
                (long)getpid(), event);
        fclose(file);
    }
    g_mutex_unlock(&log_mutex);
}

#include <X11/keysym.h>
static guint modifier_symbol(const char *name) {
    if (g_str_equal(name, "ctrl") || g_str_equal(name, "control") || g_str_equal(name, "cmd") ||
        g_str_equal(name, "command"))
        return XK_Control_L;
    if (g_str_equal(name, "alt") || g_str_equal(name, "option") || g_str_equal(name, "opt"))
        return XK_Alt_L;
    if (g_str_equal(name, "shift"))
        return XK_Shift_L;
    if (g_str_equal(name, "win") || g_str_equal(name, "super") || g_str_equal(name, "meta"))
        return XK_Super_L;
    return 0;
}
static guint key_symbol(const char *name) {
    const char *names[] = {"enter",     "return",  "tab",        "space",     "spacebar",
                           "esc",       "escape",  "backspace",  "delete",    "del",
                           "up",        "arrowup", "down",       "arrowdown", "left",
                           "arrowleft", "right",   "arrowright", "home",      "end",
                           "pageup",    "pgup",    "pagedown",   "pgdn",      "pgdown"};
    const guint codes[] = {XK_Return,  XK_Return,  XK_Tab,       XK_space,     XK_space,
                           XK_Escape,  XK_Escape,  XK_BackSpace, XK_Delete,    XK_Delete,
                           XK_Up,      XK_Up,      XK_Down,      XK_Down,      XK_Left,
                           XK_Left,    XK_Right,   XK_Right,     XK_Home,      XK_End,
                           XK_Page_Up, XK_Page_Up, XK_Page_Down, XK_Page_Down, XK_Page_Down};
    for (guint i = 0; i < G_N_ELEMENTS(names); i++)
        if (g_str_equal(name, names[i]))
            return codes[i];
    if (name[0] == 'f') {
        char *end = NULL;
        int n = strtol(name + 1, &end, 10);
        if (end && !*end && n >= 1 && n <= 12)
            return XK_F1 + n - 1;
    }
    if (strlen(name) == 1 && g_ascii_isalnum(name[0]))
        return (guint)name[0];
    return 0;
}
static gboolean parse_key_token(const char *body, PasteSegment *segment) {
    GString *normalized = g_string_new(NULL);
    for (const char *p = body; *p; p++)
        if (!g_ascii_isspace(*p))
            g_string_append_c(normalized, g_ascii_tolower(*p));
    g_auto(GStrv) parts = g_strsplit_set(normalized->str, "+-", -1);
    g_string_free(normalized, TRUE);
    guint key = 0;
    gboolean single = FALSE;
    for (int i = 0; parts[i]; i++) {
        if (!*parts[i])
            continue;
        guint modifier = modifier_symbol(parts[i]);
        if (modifier) {
            gboolean seen = FALSE;
            for (guint n = 0; n < segment->n_keys; n++)
                if (segment->keys[n] == modifier)
                    seen = TRUE;
            if (!seen && segment->n_keys < 7)
                segment->keys[segment->n_keys++] = modifier;
        } else {
            if (key)
                return FALSE;
            key = key_symbol(parts[i]);
            if (!key)
                return FALSE;
            single = strlen(parts[i]) == 1;
        }
    }
    if (!key || (single && !segment->n_keys))
        return FALSE;
    segment->keys[segment->n_keys++] = key;
    return TRUE;
}
static void segment_free(void *data) {
    PasteSegment *s = data;
    g_free(s->text);
    g_free(s);
}
GPtrArray *paste_segments(const char *text) {
    GPtrArray *result = g_ptr_array_new_with_free_func(segment_free);
    GString *buffer = g_string_new(NULL);
    const char *rest = text;
    while (*rest) {
        if (*rest == '[') {
            const char *close = strchr(rest + 1, ']');
            if (close) {
                g_autofree char *body = g_strndup(rest + 1, close - rest - 1);
                PasteSegment *segment = g_new0(PasteSegment, 1);
                if (parse_key_token(body, segment)) {
                    if (buffer->len) {
                        PasteSegment *part = g_new0(PasteSegment, 1);
                        part->text = g_strdup(buffer->str);
                        g_ptr_array_add(result, part);
                        g_string_truncate(buffer, 0);
                    }
                    g_ptr_array_add(result, segment);
                    rest = close + 1;
                    continue;
                }
                g_free(segment);
            }
        }
        g_string_append_c(buffer, *rest++);
    }
    if (buffer->len) {
        PasteSegment *part = g_new0(PasteSegment, 1);
        part->text = g_strdup(buffer->str);
        g_ptr_array_add(result, part);
    }
    g_string_free(buffer, TRUE);
    return result;
}
