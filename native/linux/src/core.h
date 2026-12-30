#pragma once
#include <gio/gio.h>
#include <stdio.h>

typedef enum { PROVIDER_NONE, PROVIDER_OPENAI, PROVIDER_ELEVENLABS, PROVIDER_GROQ } Provider;
typedef struct {
    char *api_key, *language, *models[4], *keyterms, *replacements, *overlay_position, *shortcut;
    char *shortcuts; /* Newline-separated configured triggers; empty uses legacy shortcut. */
    gboolean auto_send, no_verbatim, mute_during_recording, shortcuts_enabled;
    int command_similarity, limit_minutes, retention_hours, sound_volume;
} Settings;
void settings_init(Settings *s);
void settings_clear(Settings *s);
void settings_copy(Settings *to, const Settings *from);
char *settings_path(const char *dir);
gboolean settings_load(Settings *s, const char *dir, GError **error);
gboolean settings_save(const Settings *s, const char *dir, GError **error);
Provider provider_from_key(const char *key);
gboolean supports_no_verbatim(const char *model);
char *masked_api_key(const char *key);
char *clean_text(const char *text);
gboolean split_rule(char *line, char **from, char **to, gboolean *command);
char *apply_replacements(const char *text, const char *rules, int threshold);
gboolean streaming_model(Provider p, const char *model);
extern char *const live_scribe_models[];
gboolean wav_header(FILE *file, guint32 bytes);
char *transcribe(const char *path, const Settings *s, GCancellable *cancel, GError **error);
/* upload: optional stream fed while recording; finished here, freed by the caller.
 * Falls back to preparing the WAV file when it is missing or incomplete. */
typedef struct GvUploadStream GvUploadStream;
char *transcribe_upload(const char *path, GvUploadStream *upload, const Settings *s,
                        GCancellable *cancel, GError **error);
void prune_recordings(const char *dir, int hours);
extern char *const scribe_models[];
char **fetch_models(const char *api_key, GCancellable *cancel, GError **error);

void debug_log(const char *event);
void debug_log_init(const char *dir);
typedef struct {
    char *text;
    guint keys[8];
    guint n_keys;
} PasteSegment;
GPtrArray *paste_segments(const char *text);
