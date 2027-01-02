// Exercise production turn handling without microphone access, network requests,
// clipboard changes or injected desktop keys. Only invisible GTK objects exist.
#define transcribe fixture_transcribe
#define transcribe_upload(path, upload, settings, cancel, error) \
    fixture_transcribe(path, settings, cancel, error)
#define portal_key fixture_key
#define portal_set_text fixture_text
#define pa_context_connect fixture_connect
#define gtk_clipboard_set_text fixture_clipboard
#define sound_play fixture_sound_play
#define output_mute fixture_output_mute
#define overlay_update fixture_overlay_update
#define gv_live_partial fixture_live_partial
#define gv_live_confirmed fixture_live_confirmed
#define gv_live_finish fixture_live_finish
#define gv_live_free fixture_live_free
#define gv_live_release fixture_live_release
#define main givoice_app_main
#include "../src/main.c"
#undef main

static int sent_enters, sent_texts;
static GString *typed;
static const char *live_partial_text, *live_final_text;
static const char *live_confirmed_text;
char *fixture_live_confirmed(GvLive *live) {
    (void)live;
    char *copy = g_strdup(live_confirmed_text);
    live_confirmed_text = NULL;
    return copy;
}
char *fixture_live_partial(GvLive *live) {
    (void)live;
    char *copy = g_strdup(live_partial_text);
    live_partial_text = NULL;
    return copy;
}
char *fixture_live_finish(GvLive *live, const uint8_t *speech, size_t frames, gboolean (*cancelled)(void *), void *data) {
    (void)speech; (void)frames;
    (void)live; (void)cancelled; (void)data;
    return g_strdup(live_final_text); // NULL: the connection failed.
}
void fixture_live_free(GvLive *live) { (void)live; }
void fixture_live_release(char *value) { g_free(value); }
static SoundCue last_cue;
static int cue_count, mute_requests, last_sound_volume;
static GAsyncReadyCallback pending_chime;
static gpointer pending_chime_user;
static gboolean watch_continuous_overlay;
static gboolean saw_input_overlay, saw_connecting_overlay;
void fixture_overlay_update(Overlay *overlay, const char *position, const char *text,
                            const double bands[5], gboolean warning, const char *live) {
    (void)overlay; (void)bands; (void)warning; (void)live;
    if (watch_continuous_overlay) {
        g_assert_cmpstr(position, !=, "hidden");
        saw_input_overlay |= g_str_has_prefix(text, "입력");
        saw_connecting_overlay |= g_str_has_prefix(text, "마이크 연결");
    }
}
static gboolean fail_transcription, empty_transcription, whitespace_transcription;
void fixture_sound_play(SoundCue cue, int volume, GAsyncReadyCallback done, gpointer user) {
    last_cue = cue;
    cue_count++;
    last_sound_volume = volume;
    pending_chime = done;
    pending_chime_user = user;
}
void fixture_output_mute(Output *output) {
    (void)output;
    mute_requests++;
}
void fixture_clipboard(GtkClipboard *clipboard, const gchar *text, gint length) {
    (void)clipboard; (void)text; (void)length;
}
char *fixture_transcribe(const char *path, const Settings *settings,
                        GCancellable *cancel, GError **error) {
    (void)path; (void)settings; (void)cancel;
    if (fail_transcription) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "fixture error");
        return NULL;
    }
    return g_strdup(empty_transcription ? "" : whitespace_transcription ? " \n\t　" : "다음 턴 검사");
}
gboolean fixture_key(Portal *portal, int symbol, gboolean down, GError **error) {
    (void)portal; (void)error;
    if (symbol == GDK_KEY_Return && down) sent_enters++;
    return TRUE;
}
gboolean fixture_text(Portal *portal, const char *text, GError **error) {
    (void)portal; (void)error;
    if (typed)
        g_string_append_printf(typed, "%s|", text);
    else
        g_assert_cmpstr(text, ==, "다음 턴 검사");
    sent_texts++;
    return TRUE;
}
int fixture_connect(pa_context *context, const char *server, pa_context_flags_t flags,
                    const pa_spawn_api *api) {
    (void)context; (void)server; (void)flags; (void)api;
    return 0;
}
static void recording(gboolean toggle) {
    app.toggle_recording = toggle;
    app.from_shortcut = TRUE;
    settings_copy(&app.recording_settings, &app.settings);
    app.file = tmpfile();
    g_assert_nonnull(app.file);
    app.bytes = 16000;
    app.started = g_get_monotonic_time();
    set_state(RECORDING);
}
static void wait_for_tail(void) {
    gint64 deadline = g_get_monotonic_time() + G_USEC_PER_SEC;
    while (app.stop_timer && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, FALSE);
        g_usleep(1000);
    }
    g_assert_cmpuint(app.stop_timer, ==, 0);
}
static void wait_for_result(void) {
    wait_for_tail();
    gint64 deadline = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
    while (!g_queue_is_empty(&app.jobs) && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(NULL, FALSE);
        g_usleep(1000);
    }
    g_assert_true(g_queue_is_empty(&app.jobs));
    if (app.paste_timer) {
        g_source_remove(app.paste_timer);
        app.paste_timer = 0;
    }
}
static void drain_paste(void) {
    for (int i = 0; i < 100 && app.paste_steps; i++) paste_tick(NULL);
    g_assert_null(app.paste_steps);
}
static void reset(void);
static void live_turns(void) {
    typed = g_string_new(NULL);
    app.settings.auto_send = TRUE;
    recording(TRUE);
    app.live = (GvLive *)&app;
    app.live_view = TRUE;
    live_partial_text = "나의 대답은? 응.";
    live_tick(NULL);
    g_assert_cmpstr(app.live_text, ==, "\x1f나의 대답은? 응.");
    live_partial_text = "나의 대답은? 응 맞네.";
    live_tick(NULL);
    g_assert_cmpstr(app.live_text, ==, "\x1f나의 대답은? 응 맞네.");
    live_partial_text = "나의 대답은? 응";
    live_tick(NULL);
    live_confirmed_text = "나의 대답은? 응";
    live_tick(NULL);
    g_assert_cmpstr(app.live_text, ==, "나의 대답은? 응\x1f");
    live_final_text = "나의 대답은? 응";
    stop_recording(STOP_NORMAL);
    wait_for_result();
    drain_paste();
    g_assert_cmpstr(typed->str, ==, "나의 대답은? 응|");
    reset();
    live_clear();
    g_string_truncate(typed, 0);
    recording(TRUE);
    app.live = (GvLive *)&app;
    app.live_view = TRUE;
    live_partial_text = "오늘 날씨😊 ...";
    live_tick(NULL);
    g_assert_true(app.portal.caption_active);
    shortcut("delete-caption", TRUE, NULL);
    shortcut("delete-caption", TRUE, NULL);
    g_assert_cmpstr(app.live_text, ==, "\x1f오늘 날");
    live_partial_text = "오늘 날씨. 다시";
    live_tick(NULL);
    g_assert_cmpstr(app.live_text, ==, "\x1f오늘 날 다시");
    live_final_text = "오늘 날씨. 다시 말해";
    stop_recording(STOP_NORMAL);
    wait_for_result();
    drain_paste();
    g_assert_false(app.portal.caption_active);
    g_assert_cmpstr(typed->str, ==, "오늘 날 다시 말해|");
    reset();
    live_clear();
    g_string_truncate(typed, 0);
    recording(TRUE);
    app.live = (GvLive *)&app;
    app.live_view = TRUE;
    live_partial_text = "끝";
    live_tick(NULL);
    shortcut("delete-caption", TRUE, NULL);
    g_assert_false(app.portal.caption_active);
    g_assert_cmpstr(app.live_text, ==, "\x1f");
    live_final_text = "끝.";
    stop_recording(STOP_NORMAL);
    wait_for_result();
    drain_paste();
    g_assert_cmpstr(typed->str, ==, "");
    reset();
    live_clear();
    // The realtime adapter decides which late commits to publish.
    Job pending = {.live = (GvLive *)&app};
    g_queue_push_tail(&app.jobs, &pending);
    live_partial_text = live_confirmed_text = "끝. 음.";
    live_tick(NULL);
    g_assert_cmpstr(app.live_text, ==, "끝. 음.\x1f");
    g_queue_pop_head(&app.jobs);
    live_clear();
    // The second round loses the connection and uses the recorded audio.
    for (int lost = 0; lost < 2; lost++) {
        g_string_truncate(typed, 0);
        recording(TRUE);
        app.live = (GvLive *)&app; // Opaque to the fixtures.
        app.live_view = TRUE;
        live_partial_text = "첫 문장. 둘";
        live_tick(NULL);
        g_assert_cmpstr(app.live_text, ==, "\x1f첫 문장. 둘");
        g_assert_null(app.paste_steps); // Nothing reaches the editor while speaking.
        live_final_text = lost ? NULL : "첫 문장. 둘째.";
        stop_recording(STOP_NORMAL);
        wait_for_result();
        drain_paste();
        g_assert_cmpstr(typed->str, ==, lost ? "다음 턴 검사|" : "첫 문장. 둘째.|");
        g_assert_cmpint(sent_enters, ==, 1);
        reset();
    }
    recording(TRUE);
    app.live = (GvLive *)&app;
    cancel_action(NULL, NULL);
    g_assert_null(app.live);
    g_assert_null(app.paste_steps);
    reset();
    g_string_free(typed, TRUE);
    typed = NULL;
    app.settings.auto_send = FALSE;
    g_print("PASS: realtime text stays in the widget until finish, connection fallback, cancel\n");
}
static void complete_chime(GAsyncReadyCallback callback, gpointer user) {
    g_assert_nonnull(callback);
    GTask *chime = g_task_new(NULL, NULL, NULL, NULL);
    g_task_return_boolean(chime, TRUE);
    callback(NULL, G_ASYNC_RESULT(chime), user);
    g_object_unref(chime);
}
static void reset(void) {
    cancel_action(NULL, NULL);
    app.toggle_recording = FALSE;
    app.portal.submit_down = FALSE;
    fail_transcription = empty_transcription = whitespace_transcription = FALSE;
    sent_enters = sent_texts = 0;
    cue_count = mute_requests = last_sound_volume = 0;
    pending_chime = NULL;
    pending_chime_user = NULL;
    app.chime_pending = FALSE;
    ++app.chime_generation;
}
int main(int argc, char **argv) {
    gtk_init(&argc, &argv);
    settings_init(&app.settings);
    app.settings.auto_send = FALSE;
    app.settings.sound_volume = 100;
    app.settings.mute_during_recording = TRUE;
    g_free(app.settings.api_key);
    app.settings.api_key = g_strdup("gsk_fixture_no_network");
    app.closing = TRUE; // No overlay subprocess/window in this fixture.
    add_key_field(gtk_grid_new());
    app.model = gtk_combo_box_text_new();
    app.refresh = gtk_button_new(); app.status = gtk_label_new("");
    app.menu_status = gtk_menu_item_new(); app.menu_last = gtk_menu_item_new();
    app.result = gtk_text_view_new();
    app.indicator = app_indicator_new_with_path("givoice-turn-fixture", "audio-input-microphone",
                                    APP_INDICATOR_CATEGORY_APPLICATION_STATUS, NULL);
    app.logs_dir = g_dir_make_tmp("givoice-turn-XXXXXX", NULL);
    app.wav = g_build_filename(app.logs_dir, "fixture.wav", NULL);
    app.portal.keyboard = g_strdup("/fixture/keyboard");
    app.audio_loop = pa_glib_mainloop_new(NULL);

    start_recording(TRUE);
    g_assert_cmpint(cue_count, ==, 1); // A user-started session still plays its cue.
    g_assert_cmpint(last_cue, ==, SOUND_START);
    GAsyncReadyCallback old_chime = pending_chime;
    gpointer old_chime_user = pending_chime_user;
    reset();

    recording(FALSE);
    g_assert_false(app.portal.submit_active); // Hold mode.
    shortcut("submit", TRUE, NULL);
    g_assert_cmpint(app.state, ==, RECORDING);
    reset();
    g_free(app.settings.overlay_position);
    app.settings.overlay_position = g_strdup("hidden");
    recording(TRUE);
    g_assert_false(app.portal.submit_active);
    reset();
    g_free(app.settings.overlay_position);
    app.settings.overlay_position = g_strdup("bottom_center");

    live_turns();

    for (int turn = 0; turn < 4; turn++) {
        app.settings.auto_send = turn >= 2; // Two consecutive turns for each setting.
        recording(TRUE);
        app.closing = FALSE;
        watch_continuous_overlay = TRUE;
        saw_input_overlay = saw_connecting_overlay = FALSE;
        g_assert_true(app.portal.submit_active);
        gint64 before = g_get_monotonic_time();
        shortcut("submit", TRUE, NULL);
        g_assert_cmpint(cue_count, ==, 0);
        g_assert_cmpint(app.state, ==, RECORDING);
        guint timer = app.stop_timer;
        shortcut("submit", TRUE, NULL);
        g_assert_cmpuint(app.stop_timer, ==, timer);
        wait_for_tail();
        g_assert_cmpint(g_get_monotonic_time() - before, >=, 100000);
        g_assert_cmpint(cue_count, ==, 1);
        g_assert_cmpint(last_cue, ==, SOUND_SPACE);
        g_assert_cmpint(last_sound_volume, ==, app.settings.sound_volume);
        complete_chime(old_chime, old_chime_user); // A stale cue cannot mute this turn.
        g_assert_true(app.chime_pending);
        g_assert_cmpint(mute_requests, ==, 0);
        shortcut("submit", TRUE, NULL); // A repeat cannot create another job or cue.
        g_assert_cmpint(cue_count, ==, 1);
        if (turn % 2 == 0) {
            complete_chime(pending_chime, pending_chime_user); // Slow STT: cue ends first.
            g_assert_false(app.chime_pending);
            g_assert_cmpint(mute_requests, ==, 0); // No recording to mute while awaiting STT.
        }
        g_assert_cmpuint(g_queue_get_length(&app.jobs), ==, 1);
        g_assert_false(app.portal.submit_active);
        wait_for_result();
        g_assert_true(app.restart_after_paste);
        app.portal.submit_down = TRUE;
        paste_tick(NULL);
        g_assert_cmpint(sent_texts, ==, 0); // Wait until physical Space is released.
        app.portal.submit_down = FALSE;
        drain_paste();
        g_assert_cmpint(sent_texts, ==, 1);
        g_assert_cmpint(sent_enters, ==, app.settings.auto_send ? 1 : 0);
        g_assert_cmpint(cue_count, ==, 1);
        g_assert_cmpint(last_cue, ==, SOUND_SPACE);
        g_assert_cmpint(last_sound_volume, ==, app.settings.sound_volume);
        if (turn % 2 != 0) {
            g_assert_cmpint(mute_requests, ==, 0); // Fast STT: do not mute an unfinished cue.
            complete_chime(pending_chime, pending_chime_user);
        }
        g_assert_cmpint(mute_requests, ==, 1); // The silent restart still mutes after the cue.
        g_assert_cmpint(app.state, ==, CONNECTING); // Restart after input, with or without send.
        g_assert_true(app.toggle_recording);
        g_assert_true(saw_input_overlay);
        g_assert_true(saw_connecting_overlay);
        watch_continuous_overlay = FALSE;
        app.closing = TRUE;
        reset();
    }

    toggle(NULL, NULL); // Tray/UI starts in toggle mode, too.
    g_assert_true(app.toggle_recording);
    g_assert_false(app.from_shortcut);
    app.bytes = 16000;
    set_state(RECORDING);
    shortcut("submit", TRUE, NULL);
    wait_for_result();
    drain_paste();
    g_assert_cmpint(sent_enters, ==, 1);
    g_assert_cmpint(app.state, ==, CONNECTING);
    reset();

    recording(TRUE);
    shortcut("submit", TRUE, NULL);
    wait_for_result();
    g_free(app.settings.api_key);
    app.settings.api_key = g_strdup(""); // Failure to start the next turn settles idle.
    drain_paste();
    g_assert_cmpint(sent_enters, ==, 1);
    g_assert_cmpint(app.state, ==, IDLE);
    g_free(app.settings.api_key);
    app.settings.api_key = g_strdup("gsk_fixture_no_network");
    reset();

    recording(TRUE);
    shortcut("submit", TRUE, NULL);
    wait_for_result();
    cancel_action(NULL, NULL); // Esc during queued input cancels restart and send.
    g_assert_null(app.paste_steps);
    g_assert_false(app.continue_turn);
    g_assert_cmpint(app.state, ==, IDLE);
    g_assert_cmpint(sent_enters, ==, 0);
    reset();

    recording(TRUE);
    shortcut("submit", TRUE, NULL);
    wait_for_result();
    app.continue_turn = app.restart_after_paste = FALSE; // Manual toggle stops chaining.
    drain_paste();
    g_assert_cmpint(app.state, ==, IDLE);
    reset();

    fail_transcription = TRUE;
    recording(TRUE);
    shortcut("submit", TRUE, NULL);
    wait_for_result();
    g_assert_false(app.continue_turn);
    g_assert_null(app.paste_steps);
    g_assert_cmpint(sent_enters, ==, 0);
    reset();
    for (int blank = 0; blank < 3; blank++) {
        empty_transcription = blank == 0;
        whitespace_transcription = blank == 1;
        if (blank == 2) {
            g_free(app.settings.replacements);
            app.settings.replacements = g_strdup("다음 턴 검사 =>");
        }
        recording(TRUE);
        shortcut("submit", TRUE, NULL);
        wait_for_result();
        g_assert_cmpint(app.state, ==, CONNECTING);
        g_assert_true(app.toggle_recording);
        g_assert_null(app.paste_steps);
        g_assert_cmpint(sent_texts, ==, 0);
        g_assert_cmpint(sent_enters, ==, 0);
        g_assert_cmpint(cue_count, ==, 1);
        reset();
    }
    g_free(app.settings.replacements);
    app.settings.replacements = g_strdup("");
    recording(TRUE);
    app.bytes = 0;
    app.settings.sound_volume = 0;
    shortcut("submit", TRUE, NULL);
    wait_for_tail();
    g_assert_cmpint(app.state, ==, CONNECTING);
    g_assert_true(g_queue_is_empty(&app.jobs));
    g_assert_cmpint(sent_enters, ==, 0);
    g_assert_cmpint(cue_count, ==, 0);
    g_assert_cmpint(mute_requests, ==, 1);
    app.settings.sound_volume = 100;
    reset();
    empty_transcription = TRUE;
    recording(TRUE);
    gint64 before = g_get_monotonic_time();
    stop_recording(STOP_NORMAL);
    g_assert_cmpint(cue_count, ==, 0);
    wait_for_tail();
    g_assert_cmpint(g_get_monotonic_time() - before, >=, 100000);
    g_assert_cmpint(cue_count, ==, 1);
    g_assert_cmpint(last_cue, ==, SOUND_STOP);
    wait_for_result();
    g_assert_cmpint(app.state, ==, IDLE);
    reset();
    recording(TRUE);
    stop_recording(STOP_NORMAL);
    stop_recording(STOP_CANCEL);
    g_assert_cmpuint(app.stop_timer, ==, 0);
    g_assert_cmpint(cue_count, ==, 0);
    reset();
    empty_transcription = TRUE;
    recording(TRUE);
    stop_recording(STOP_LIMIT);
    g_assert_cmpint(cue_count, ==, 1);
    g_assert_cmpint(last_cue, ==, SOUND_LIMIT);
    wait_for_result();
    g_assert_cmpint(app.state, ==, IDLE);
    reset();

    g_print("PASS: toggle/hold/hidden capture, repeated Space, release before paste, "
            "auto_send on/off, one Space cue after 100 ms, silent next turn, stale cue ignored, mute after cue, "
            "restart after input with uninterrupted overlay, Esc/manual stop, errors/empty text\n");
    pa_glib_mainloop_free(app.audio_loop);
    g_remove(app.wav); g_rmdir(app.logs_dir);
    return 0;
}
