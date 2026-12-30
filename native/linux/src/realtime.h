#pragma once
#include "core.h"

typedef struct GvLive GvLive;
GvLive *gv_live_new(const char *model, const char *key, const char *language,
                    const char *keyterms, int no_verbatim);
void gv_live_push(GvLive *session, const void *bytes, size_t size);
char *gv_live_partial(GvLive *session);
char *gv_live_confirmed(GvLive *session);
gboolean gv_live_failed(GvLive *session);
char *gv_live_finish(GvLive *session, double quiet_tail, gboolean (*cancelled)(void *), void *data);
void gv_live_release(char *text);
void gv_live_free(GvLive *session);
