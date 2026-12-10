#define _POSIX_C_SOURCE 200809L
#include "core.h"
#include "../../shared/audio/include/givoice_audio.h"
#include <curl/curl.h>
#include <glib/gstdio.h>
#include <unistd.h>
#include <string.h>
int main(int argc, char **argv) {
    if (argc != 4)
        return 2;
    curl_global_init(CURL_GLOBAL_DEFAULT);
    const char *log_dir = g_getenv("GIVOICE_TEST_LOG_DIR");
    if (log_dir) debug_log_init(log_dir);
    Settings s;
    settings_init(&s);
    g_free(s.api_key);
    s.api_key = g_strdup(argv[1]);
    Provider p = provider_from_key(s.api_key);
    g_free(s.models[p]);
    s.models[p] = g_strdup(argv[2]);
    g_free(s.keyterms);
    s.keyterms = g_strdup("Givoice\n우분투");
    if (g_str_equal(argv[3], "models")) {
        g_autoptr(GCancellable) cancel = g_cancellable_new();
        g_autoptr(GError) error = NULL;
        g_auto(GStrv) names = fetch_models(s.api_key, cancel, &error);
        if (error)
            g_printerr("%s\n", error->message);
        else
            for (int i = 0; names[i]; i++)
                printf("%s\n", names[i]);
        settings_clear(&s);
        curl_global_cleanup();
        return error ? 1 : 0;
    }
    char *path = NULL;
    int fd = g_file_open_tmp("givoice-http-XXXXXX.wav", &path, NULL);
    FILE *f = fdopen(fd, "w+b");
    guint32 bytes = g_str_equal(argv[3], "large") ? 25 * 1024 * 1024 : g_str_equal(argv[3], "silent") ? 300 * 32000 : 16000;
    wav_header(f, 0);
    char zero[32000] = {0};
    g_autofree char *sample = NULL;
    gsize sample_size = 0;
    // streamed: feed the recorder's stream as well; partial: it missed audio.
    gboolean streamed = g_str_has_prefix(argv[3], "streamed");
    gboolean trimmed = streamed || g_str_equal(argv[3], "trimmed");
    if (g_str_equal(argv[3], "large") || trimmed) {
        if (!g_file_get_contents(g_getenv("GIVOICE_SPEECH_FIXTURE"), &sample, &sample_size, NULL) || sample_size <= 44)
            return 2;
    }
    if (trimmed) {
        for (int n = 0; n < 150; n++) fwrite(zero, 1, sizeof(zero), f);
        fwrite(sample + 44, 1, sample_size - 44, f);
        for (int n = 0; n < 150; n++) fwrite(zero, 1, sizeof(zero), f);
        bytes = 300 * 32000 + sample_size - 44;
    } else for (guint32 n = 0; n < bytes;) {
        const char *data = sample ? sample + 44 : zero;
        guint32 size = MIN(bytes - n, sample ? sample_size - 44 : sizeof(zero));
        fwrite(data, 1, size, f);
        n += size;
    }
    wav_header(f, bytes);
    fclose(f);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_autoptr(GError) error = NULL;
    GvUploadStream *upload = NULL;
    if (streamed) {
        g_autofree char *pcm = NULL;
        gsize size = 0;
        if (!g_file_get_contents(path, &pcm, &size, NULL) || !(upload = gv_stream_new()))
            return 2;
        gsize end = g_str_equal(argv[3], "streamed-partial") ? size - 640 : size;
        for (gsize at = 44; at < end; at += 3201) // Odd chunks split samples.
            if (gv_stream_push(upload, (const guint8 *)pcm + at, MIN(3201, end - at)) < 0)
                return 2;
    }
    g_autofree char *text = transcribe_upload(path, upload, &s, cancel, &error);
    gv_stream_free(upload);
    if (error)
        g_printerr("%s\n", error->message);
    else
        // Machine-readable UTF-8 output must not depend on GLib's locale conversion.
        printf("%s\n", text);
    g_unlink(path);
    g_free(path);
    settings_clear(&s);
    curl_global_cleanup();
    return error ? 1 : 0;
}
