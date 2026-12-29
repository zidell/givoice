#pragma once
#include "core.h"

typedef struct GvLive GvLive;
GvLive *gv_live_new(const char *model, const char *key, const char *language);
void gv_live_push(GvLive *session, const void *bytes, size_t size);
char *gv_live_partial(GvLive *session);
char *gv_live_continuation(const char *written, const char *next);
gboolean gv_live_failed(GvLive *session);
char *gv_live_finish(GvLive *session, gboolean (*cancelled)(void *), void *data);
void gv_live_release(char *text);
void gv_live_free(GvLive *session);

static const char *live_model(const Settings *settings) {
    Provider p = provider_from_key(settings->api_key);
    const char *model = settings->models[p];
    if ((p == PROVIDER_OPENAI && !g_strcmp0(model, "gpt-live-transcribe")) ||
        (p == PROVIDER_ELEVENLABS && (!g_strcmp0(model, "scribe_v3_live") ||
                                     !g_strcmp0(model, "scribe_v2_realtime"))))
        return model;
    return NULL;
}
