// Real settings controls on an isolated GTK display. No microphone or API access.
#define main givoice_app_main
#define pa_context_connect fixture_connect
#define transcribe_upload fixture_transcribe
#define fetch_models fixture_models
#include "../src/main.c"
#undef main

char *fixture_transcribe(const char *path, GvUploadStream *upload, const Settings *settings,
                         GCancellable *cancel, GError **error) {
    (void)path; (void)upload; (void)settings; (void)cancel; (void)error;
    return g_strdup("");
}
int fixture_connect(pa_context *context, const char *server, pa_context_flags_t flags,
                    const pa_spawn_api *api) {
    (void)context; (void)server; (void)flags; (void)api;
    return 0;
}
char **fixture_models(const char *key, GCancellable *cancel, GError **error) {
    (void)key; (void)cancel; (void)error;
    return g_strsplit("scribe_v3,scribe_v2", ",", -1);
}
static GtkButton *find_button(GtkWidget *widget, const char *label) {
    if (GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), label))
        return GTK_BUTTON(widget);
    if (!GTK_IS_CONTAINER(widget)) return NULL;
    g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(widget));
    for (GList *item = children; item; item = item->next) {
        GtkButton *found = find_button(item->data, label);
        if (found) return found;
    }
    return NULL;
}
static void paste_key(const char *key) {
    g_assert_true(gtk_widget_is_sensitive(app.key));
    gtk_widget_grab_focus(app.key);
    g_assert_true(gtk_widget_is_focus(app.key));
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app.key));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *before = view_text(app.key);
    g_autofree char *mask = masked_api_key(app.settings.api_key);
    g_assert_cmpstr(before, ==, mask);
    gtk_text_buffer_place_cursor(buffer, &end); // Paste without selecting the mask.
    GtkClipboard *clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gtk_clipboard_set_text(clipboard, key, -1);
    g_signal_emit_by_name(app.key, "paste-clipboard");
    for (int i = 0; i < 100 && g_strcmp0(app.draft_key, key); i++) {
        g_main_context_iteration(NULL, FALSE);
        g_usleep(1000);
    }
    gtk_widget_grab_focus(app.refresh);
    g_assert_false(gtk_widget_is_focus(app.key));
    g_autofree char *visible = view_text(app.key);
    g_assert_cmpstr(visible, ==, key);
    g_assert_true(gtk_widget_is_sensitive(app.model));
}
int main(int argc, char **argv) {
    gtk_init(&argc, &argv);
    g_assert_cmpstr(g_getenv("GDK_BACKEND"), ==, "broadway");
    g_autoptr(GtkApplication) application =
        gtk_application_new("com.videostew.givoice.keytest", G_APPLICATION_NON_UNIQUE);
    g_assert_true(g_application_register(G_APPLICATION(application), NULL, NULL));
    settings_init(&app.settings);
    const char *initial = "sk-0123456OLDabcdefghij";
    const char *new_key = "sk_0123456NEWabcdefghij";
    g_free(app.settings.api_key);
    app.settings.api_key = g_strdup(initial);
    g_free(app.settings.shortcuts);
    app.settings.shortcuts = g_strdup(app.settings.shortcut);
    app.settings.sound_volume = 0;
    app.settings.mute_during_recording = FALSE;
    app.config_dir = g_dir_make_tmp("gv-key-test-XXXXXX", NULL);
    app.logs_dir = app.config_dir;
    app.closing = TRUE;
    app.portal.shortcuts = g_strdup("/fixture");
    app.audio_loop = pa_glib_mainloop_new(NULL);
    build_settings_window(application);
    rule_row("클리어, clear", "/clear", TRUE);
    rule_row("지보이스", "Givoice", FALSE);
    g_autofree char *encoded = read_rules();
    g_assert_cmpstr(encoded, ==, "클리어, clear ==> /clear\n지보이스 => Givoice");
    g_free(app.settings.replacements);
    app.settings.replacements = g_strdup(encoded);
    load_rules();
    g_autofree char *restored = read_rules();
    g_assert_cmpstr(restored, ==, encoded);
    app.indicator = g_object_new(APP_INDICATOR_TYPE, "id", "key-test", "icon-name",
                                 "audio-input-microphone", "category", "ApplicationStatus", NULL);
    app.menu_status = gtk_menu_item_new();
    gtk_widget_show_all(app.window);
    GtkButton *save = find_button(app.window, "저장");
    GtkButton *cancel = find_button(app.window, "취소");
    g_assert_nonnull(save);
    g_assert_nonnull(cancel);
    g_assert_false(gtk_widget_is_focus(app.key));
    g_autofree char *initial_mask = view_text(app.key);
    g_assert_cmpstr(initial_mask, ==, "sk-0123456***abcdefghij");
    start_recording(FALSE);
    g_assert_cmpint(app.state, ==, CONNECTING);
    g_assert_true(gtk_widget_is_sensitive(app.key));
    set_state(RECORDING);
    paste_key(new_key);
    g_assert_cmpstr(gtk_combo_box_get_active_id(GTK_COMBO_BOX(app.model)), ==, "scribe_v3");
    gtk_widget_grab_focus(app.key);
    gtk_button_clicked(save);
    g_assert_false(gtk_widget_get_visible(app.window));
    g_assert_cmpstr(app.settings.api_key, ==, new_key);
    g_assert_cmpint(app.state, ==, RECORDING);
    app.bytes = 16000;
    stop_recording(STOP_NORMAL);
    while (app.stop_timer)
        g_main_context_iteration(NULL, TRUE);
    Job *job = g_queue_peek_head(&app.jobs);
    g_assert_nonnull(job);
    g_assert_cmpstr(job->settings.api_key, ==, initial);
    show_window(NULL, NULL);
    g_autofree char *shown = view_text(app.key);
    g_assert_cmpstr(shown, ==, "sk_0123456***abcdefghij");
    g_assert_false(gtk_widget_is_focus(app.key));
    gtk_widget_grab_focus(app.key);
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app.key));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gtk_text_buffer_select_range(buffer, &end, &start);
    g_autofree char *selected = gtk_text_buffer_get_text(buffer, &start, &end, TRUE);
    g_assert_cmpstr(selected, ==, shown);
    g_signal_emit_by_name(app.key, "copy-clipboard");
    g_autofree char *copied = gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
    g_assert_cmpstr(copied, ==, shown);
    gtk_button_clicked(save);
    g_assert_cmpstr(app.settings.api_key, ==, new_key);
    show_window(NULL, NULL);
    g_assert_cmpint(app.state, ==, TRANSCRIBING);
    paste_key(initial);
    gtk_button_clicked(cancel);
    show_window(NULL, NULL);
    g_assert_cmpstr(app.draft_key, ==, new_key);
    gtk_button_clicked(save);
    Settings loaded;
    settings_init(&loaded);
    g_assert_true(settings_load(&loaded, app.config_dir, NULL));
    g_assert_cmpstr(loaded.api_key, ==, new_key);
    g_assert_cmpstr(loaded.models[PROVIDER_ELEVENLABS], ==, "scribe_v3");
    settings_clear(&loaded);
    g_unlink(app.wav);
    start_recording(FALSE);
    g_assert_cmpstr(app.recording_settings.api_key, ==, new_key);
    stop_recording(STOP_CANCEL);
    g_unlink(app.wav);
    g_autofree char *config = settings_path(app.config_dir);
    g_autofree char *user = g_build_filename(app.config_dir, "user_config.json", NULL);
    g_unlink(config);
    g_unlink(user);
    g_rmdir(app.config_dir);
    g_print("PASS: edit, paste, save during recording, queued job, reopen, cancel, reload, next recording\n");
}
