#define _POSIX_C_SOURCE 200809L
#include "spectrum.h"
#include "core.h"
#include "../../shared/audio/include/givoice_audio.h"
#include "portal.h"
#include "input.h"
#include "shortcut_presets.h"
#include "output.h"
#include "overlay.h"
#include "realtime.h"
#include "widget_positions.h"
#include "sounds.h"
#ifndef GIVOICE_VERSION
#define GIVOICE_VERSION "0.1.2"
#endif
#include <json-glib/json-glib.h>
#include <libintl.h>
#include <glib-unix.h>
#include <gtk/gtk.h>
#include <libayatana-appindicator/app-indicator.h>
#include <pulse/glib-mainloop.h>
#include <pulse/pulseaudio.h>
#include <curl/curl.h>
#include <glib/gstdio.h>
#include <math.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>

typedef enum { IDLE, CONNECTING, RECORDING, TRANSCRIBING } State;
extern int gtools_atspi_runtime_revision(void);
extern int gtools_atk_bridge_runtime_revision(void);
typedef struct {
    GtkApplication *application;
    GtkWidget *window, *status, *result, *key, *language, *model, *refresh, *terms, *rules, *similarity, *send,
        *limit, *retention, *mute, *no_verbatim, *volume, *position, *shortcut_choice, *login_start;
    AppIndicator *indicator;
    GtkWidget *menu_status, *menu_last;
    // 마지막으로 전달한 결과. 포커스가 다른 데로 가서 놓쳤을 때 트레이 메뉴에서 다시 입력한다.
    char *last_result;
    char *draft_key;
    gboolean key_masked, rendering_key;
    Settings settings, recording_settings;
    Portal portal;
    State state;
    char *config_dir, *logs_dir, *wav;
    FILE *file;
    GvUploadStream *upload; // Encodes while recording; NULL falls back to the WAV.
    guint32 bytes;
    gint64 started;
    guint timer, stop_timer;
    GtkWidget *shortcut_checks[SHORTCUT_PRESET_COUNT];
    gboolean from_shortcut;
    gboolean trigger_down;
    gboolean toggle_recording, continue_turn, restart_after_paste;
    guint turn_generation;
    guint chime_generation;
    gboolean chime_pending;
    // 지금 누르고 있는 단축키가 녹음을 시작했다면 그 시각. 오래 누른 뒤 떼면 녹음을 끝낸다.
    gint64 press_started_recording_at;
    GCancellable *cancel, *models_cancel;
    guint model_timer, model_generation;
    gulong model_changed_handler;
    Provider model_provider;
    char *draft_models[4];
    Output output;
    Overlay overlay;
    GQueue jobs;
    GPtrArray *paste_steps;
    guint paste_index, paste_timer, paste_key_phase;
    guint paste_held[8], paste_held_count;
    double input_level;
    GvLive *live;     // Realtime session of the current recording.
    guint live_timer;
    char *live_text;  // Transcript so far, shown in the widget only.
    char *live_partial, *live_confirmed;
    GvCaption *caption;
    gboolean live_view;
    Spectrum spectrum;
    double bands[5];
    gboolean pasting_text, paste_auto_send;
    gboolean closing;
    gboolean show_on_start;
    char *tray_icons[3];
    pa_glib_mainloop *audio_loop;
    pa_context *context;
    pa_stream *stream;
} App;
static App app;
typedef enum { STOP_NORMAL, STOP_CANCEL, STOP_LIMIT } StopReason;
static void stop_recording(StopReason reason);
static void start_recording(gboolean shortcut);
static void start_recording_with_sound(gboolean shortcut, gboolean play_start_sound);
static void process_results(void);
static void render_caption(GvCaption *edit);
static void cancel_jobs(void);
static void discard_settings(GtkWidget *w, void *user);
static void keyboard_done(GVariant *values, const GError *error, void *user);
static void update_submit_capture(void) {
    portal_capture_submit(&app.portal, app.state == RECORDING && !app.stop_timer && app.toggle_recording &&
                          !g_str_equal(app.settings.overlay_position, "hidden"));
}
// Hiding waits until the current event is handled: stopping and delivering pass
// through IDLE, and hiding then showing again blinks the widget.
static guint hide_idle;
static gboolean hide_overlay_later(void *user) {
    (void)user;
    hide_idle = 0;
    if (!app.closing) {
        double silent[5] = {0};
        overlay_update(&app.overlay, "hidden", "", silent, FALSE, NULL);
    }
    return G_SOURCE_REMOVE;
}
static void update_overlay(void) {
    if (app.closing)
        return;
    if (app.state == IDLE && !app.continue_turn) {
        if (!hide_idle)
            hide_idle = g_idle_add(hide_overlay_later, NULL);
        return;
    }
    if (hide_idle)
        g_source_remove(hide_idle);
    hide_idle = 0;
    g_autofree char *title = NULL;
    if (app.state == RECORDING) {
        int seconds = (g_get_monotonic_time() - app.started) / G_USEC_PER_SEC;
        title = g_strdup_printf("녹음 중 (%02d:%02d)", seconds / 60, seconds % 60);
    } else
        title = g_strdup(app.state == CONNECTING     ? "마이크 연결 중"
                         : app.state == TRANSCRIBING ? (app.paste_steps ? "입력 중..." : "변환 중...")
                         : app.continue_turn         ? "다음 녹음 준비 중..." : "");
    overlay_update(&app.overlay, app.settings.overlay_position,
                   title, app.bands,
                   app.state == RECORDING &&
                       (g_get_monotonic_time() - app.started) / G_USEC_PER_SEC >=
                           app.recording_settings.limit_minutes * 60 - 60,
                   app.live_view ? (app.live_text ? app.live_text : "") : NULL);
}
static void set_status(const char *message) {
    gtk_label_set_text(GTK_LABEL(app.status), message);
    gtk_menu_item_set_label(GTK_MENU_ITEM(app.menu_status), message);
    update_overlay();
}
static void set_state(State state) {
    if (state == IDLE && (!g_queue_is_empty(&app.jobs) || app.paste_steps))
        state = TRANSCRIBING;
    app.state = state;
    portal_capture_escape(&app.portal, state != IDLE);
    if (state != RECORDING) portal_capture_caption(&app.portal, FALSE);
    update_submit_capture();
    g_autofree char *event =
        g_strdup_printf("state=%d pending=%u", state, g_queue_get_length(&app.jobs));
    debug_log(event);
    app_indicator_set_icon_full(app.indicator,
                                app.tray_icons[state == RECORDING      ? 1
                                               : state == TRANSCRIBING ? 2
                                                                       : 0]
                                    ? app.tray_icons[state == RECORDING      ? 1
                                                     : state == TRANSCRIBING ? 2
                                                                             : 0]
                                    : "audio-input-microphone",
                                "Givoice");
    update_overlay();
}
static void show_window(GtkMenuItem *item, void *user) {
    (void)item;
    (void)user;
    gtk_window_present(GTK_WINDOW(app.window));
}
static gboolean hide_window(GtkWidget *w, GdkEvent *e, void *user) {
    (void)e;
    (void)user;
    discard_settings(w, NULL);
    gtk_widget_hide(w);
    return TRUE;
}
#ifdef GIVOICE_UPDATER
extern void givoice_launch_update(void);
extern void givoice_update_start(void);
#endif

static char *installed_executable(GError **error) {
#ifdef GIVOICE_UPDATER
    const char *installed = g_getenv("GIVOICE_INSTALLED_LAUNCHER");
    if (installed && g_path_is_absolute(installed))
        return g_strdup(installed);
#endif
    return g_file_read_link("/proc/self/exe", error);
}
static void open_logs(GtkMenuItem *item, void *user) {
    (void)item;
    (void)user;
    g_autofree char *uri = g_filename_to_uri(app.logs_dir, NULL, NULL);
    g_autoptr(GError) error = NULL;
    if (!g_app_info_launch_default_for_uri(uri, NULL, &error))
        set_status(error->message);
}
static void quit(GtkMenuItem *item, void *user) {
    (void)item;
    (void)user;
    g_application_quit(G_APPLICATION(app.application));
}
static void restart(GtkMenuItem *item, void *user) {
    (void)item;
    (void)user;
    g_autofree char *exe = installed_executable(NULL);
    if (exe) {
        char pid[32];
        g_snprintf(pid, sizeof(pid), "%d", (int)getpid());
        const char *argv[] = {exe, "--restart-delayed", pid, NULL};
        g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, NULL);
        g_application_quit(G_APPLICATION(app.application));
    }
}
static void toggle(GtkWidget *button, void *user) {
    (void)button;
    (void)user;
    if (app.stop_timer) return;
    app.continue_turn = app.restart_after_paste = FALSE;
    ++app.turn_generation;
    if (app.state == RECORDING || app.state == CONNECTING)
        stop_recording(STOP_NORMAL);
    else if (app.state == IDLE || app.state == TRANSCRIBING) {
        start_recording(FALSE);
        app.toggle_recording = TRUE;
        update_submit_capture();
    }
}
static void cancel_action(GtkWidget *button, void *user) {
    (void)button;
    (void)user;
    app.continue_turn = app.restart_after_paste = FALSE;
    ++app.turn_generation;
    if (app.state == RECORDING || app.state == CONNECTING)
        stop_recording(STOP_CANCEL);
    cancel_jobs();
    if (app.state != RECORDING && app.state != CONNECTING)
        set_status("취소했습니다. 녹음 원본은 보관됩니다.");
}
static gboolean key_press(GtkWidget *w, GdkEventKey *event, void *user) {
    (void)w;
    (void)user;
    if (event->keyval == GDK_KEY_Escape) {
        cancel_action(NULL, NULL);
        return TRUE;
    }
    return FALSE;
}
// 길게 누르면 키를 뗄 때, 짧게 누르면 다시 누를 때 종료를 요청한다.
#define HOLD_TO_TALK_US G_USEC_PER_SEC
static void shortcut(const char *id, gboolean pressed, void *user) {
    (void)user;
    if (g_str_equal(id, "delete-caption")) {
        if (pressed && app.portal.caption_active && app.live && app.live_partial) {
            if (!app.caption) app.caption = gv_caption_new();
            gv_caption_delete(app.caption, app.live_partial);
            render_caption(app.caption);
        }
        return;
    }
    if (g_str_equal(id, "submit")) {
        if (pressed && !app.stop_timer && app.portal.submit_active) {
            ++app.turn_generation;
            app.continue_turn = TRUE;
            stop_recording(STOP_NORMAL);
        }
        return;
    }
    if (g_str_equal(id, "cancel")) {
        if (pressed)
            cancel_action(NULL, NULL);
        return;
    }
    if (!g_str_equal(id, "record"))
        return;
    if (pressed && app.trigger_down)
        return;
    app.trigger_down = pressed;
    if (app.stop_timer) return;
    debug_log(pressed ? "record shortcut pressed" : "record shortcut released");
    if (pressed) {
        app.continue_turn = app.restart_after_paste = FALSE;
        ++app.turn_generation;
        if (app.state == IDLE || app.state == TRANSCRIBING) {
            start_recording(TRUE);
            if (app.state == RECORDING || app.state == CONNECTING)
                app.press_started_recording_at = g_get_monotonic_time();
        } else if (app.state == RECORDING || app.state == CONNECTING) {
            stop_recording(STOP_NORMAL);
        }
        return;
    }
    // 짧게 눌렀다 떼면 다시 누를 때까지 녹음한다.
    gint64 held_since = app.press_started_recording_at;
    app.press_started_recording_at = 0;
    if (held_since && g_get_monotonic_time() - held_since >= HOLD_TO_TALK_US &&
        (app.state == RECORDING || app.state == CONNECTING))
        stop_recording(STOP_NORMAL);
    else if (held_since && (app.state == RECORDING || app.state == CONNECTING)) {
        app.toggle_recording = TRUE;
        update_submit_capture();
    }
}
static void binding_done(GVariant *values, const GError *error, void *user) {
    (void)user;
    if (error) {
        set_status(error->message);
        return;
    }
    app.settings.shortcuts_enabled = TRUE;
    app.trigger_down = FALSE;
    settings_save(&app.settings, app.config_dir, NULL);
    g_autofree char *registered = g_strdup_printf(
        "record shortcut registration response trigger=%s session=%s",
        app.settings.shortcut, app.portal.shortcuts ? app.portal.shortcuts : "none");
    debug_log(registered);
    GString *message = g_string_new("전역 단축키: ");
    g_autoptr(GVariant) items =
        g_variant_lookup_value(values, "shortcuts", G_VARIANT_TYPE("a(sa{sv})"));
    if (items)
        for (gsize i = 0; i < g_variant_n_children(items); i++) {
            g_autoptr(GVariant) item = g_variant_get_child_value(items, i);
            const char *id;
            GVariant *opts;
            g_variant_get(item, "(&s@a{sv})", &id, &opts);
            const char *trigger = NULL;
            if (g_str_equal(id, "record") &&
                g_variant_lookup(opts, "trigger_description", "&s", &trigger))
                g_string_append(message, trigger);
            g_variant_unref(opts);
        }
    set_status(message->str);
    g_string_free(message, TRUE);
}
static char *selected_recording_shortcuts(const char *primary) {
    GString *list = g_string_new(primary);
    for (guint i = 0; i < SHORTCUT_PRESET_COUNT; i++) {
        if (app.shortcut_checks[i] && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.shortcut_checks[i])) &&
            g_strcmp0(primary, shortcut_presets[i].trigger)) {
            g_string_append_c(list, '\n');
            g_string_append(list, shortcut_presets[i].trigger);
        }
    }
    g_auto(GStrv) stored = g_strsplit(app.settings.shortcuts ? app.settings.shortcuts : "", "\n", -1);
    for (guint i = 0; stored[i]; i++) {
        if (*stored[i] && g_strcmp0(primary, stored[i]) && !shortcut_preset(stored[i])) {
            g_string_append_c(list, '\n'); g_string_append(list, stored[i]);
        }
    }
    return g_string_free(list, FALSE);
}
static void restore_shortcut_checks(void) {
    g_auto(GStrv) values = g_strsplit(app.settings.shortcuts ? app.settings.shortcuts : "", "\n", -1);
    for (guint i = 0; i < SHORTCUT_PRESET_COUNT; i++)
        if (app.shortcut_checks[i]) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.shortcut_checks[i]),
            g_strcmp0(app.settings.shortcut, shortcut_presets[i].trigger) &&
            g_strv_contains((const char *const *)values, shortcut_presets[i].trigger));
}
static void bind_shortcuts(GtkWidget *w, void *user) {
    (void)w;
    (void)user;
    g_free(app.portal.preferred_trigger);
    const char *selected = app.shortcut_choice
                               ? gtk_combo_box_get_active_id(GTK_COMBO_BOX(app.shortcut_choice))
                               : NULL;
    app.portal.preferred_trigger = g_strdup(selected ? selected : app.settings.shortcut);
    g_free(app.portal.preferred_triggers);
    app.portal.preferred_triggers = app.shortcut_choice ?
        selected_recording_shortcuts(selected ? selected : app.settings.shortcut) : g_strdup(app.settings.shortcuts);
    if ((selected && g_strcmp0(selected, app.settings.shortcut)) ||
        g_strcmp0(app.portal.preferred_triggers, app.settings.shortcuts)) {
        if (selected) { g_free(app.settings.shortcut); app.settings.shortcut = g_strdup(selected); }
        g_free(app.settings.shortcuts);
        app.settings.shortcuts = g_strdup(app.portal.preferred_triggers);
        settings_save(&app.settings, app.config_dir, NULL);
    }
    set_status("시스템 단축키 창에서 등록을 완료하세요. 완료 전에는 녹음 키가 동작하지 않습니다.");
    portal_bind(&app.portal, binding_done, NULL);
}
static gboolean capture_shortcut(GtkWidget *dialog, GdkEventKey *event, void *user) {
    GtkWidget *label = user;
    g_autofree char *diagnostic = g_strdup_printf(
        "shortcut capture key=%s code=%u modifier=%u state=%u",
        gdk_keyval_name(event->keyval) ? gdk_keyval_name(event->keyval) : "unknown",
        event->hardware_keycode, event->is_modifier, event->state);
    debug_log(diagnostic);
    if (event->keyval == GDK_KEY_Escape) {
        gtk_widget_destroy(dialog);
        return TRUE;
    }
    (void)label;
    guint keyval = gdk_keyval_to_lower(event->keyval);
    GdkModifierType mods = event->is_modifier ? 0 :
        event->state & gtk_accelerator_get_default_mod_mask();
    if (!event->is_modifier && !gtk_accelerator_valid(keyval, mods))
        return TRUE;
    const char *name = gdk_keyval_name(keyval);
    if (!name)
        return TRUE;
    g_autofree char *trigger = g_strconcat(mods & GDK_CONTROL_MASK ? "CTRL+" : "",
                                         mods & GDK_MOD1_MASK ? "ALT+" : "",
                                         mods & GDK_SHIFT_MASK ? "SHIFT+" : "",
                                         mods & GDK_SUPER_MASK ? "LOGO+" : "", name, NULL);
    g_autofree char *display = gtk_accelerator_get_label(keyval, mods);
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.shortcut_choice), trigger)) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app.shortcut_choice), trigger, display);
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.shortcut_choice), trigger);
    }
    gtk_widget_destroy(dialog);
    return TRUE;
}
static void capture_closed(GtkWidget *dialog, void *user) {
    (void)dialog;
    (void)user;
    if (app.settings.shortcuts_enabled && !app.closing) {
        g_free(app.portal.preferred_trigger);
        app.portal.preferred_trigger = g_strdup(app.settings.shortcut);
        g_free(app.portal.preferred_triggers);
        app.portal.preferred_triggers = g_strdup(app.settings.shortcuts);
        portal_bind(&app.portal, binding_done, NULL);
    }
}
static void choose_shortcut(GtkWidget *w, void *user) {
    (void)w;
    (void)user;
    portal_pause_shortcuts(&app.portal);
    app.trigger_down = FALSE;
    GtkWidget *dialog = gtk_dialog_new_with_buttons("녹음 키 지정", GTK_WINDOW(app.window),
                                                  GTK_DIALOG_MODAL, "취소", GTK_RESPONSE_CANCEL,
                                                  NULL);
    GtkWidget *label = gtk_label_new("녹음에 사용할 키를 누르세요. Esc는 취소입니다.");
    gtk_container_set_border_width(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                                   24);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), label);
    g_signal_connect(dialog, "key-press-event", G_CALLBACK(capture_shortcut), label);
    g_signal_connect_swapped(dialog, "response", G_CALLBACK(gtk_widget_destroy), dialog);
    g_signal_connect(dialog, "destroy", G_CALLBACK(capture_closed), NULL);
    gtk_widget_show_all(dialog);
}
static void application_action(GSimpleAction *action, GVariant *parameter, void *user) {
    (void)parameter;
    (void)user;
    const char *name = g_action_get_name(G_ACTION(action));
    if (g_str_equal(name, "cancel")) {
        cancel_action(NULL, NULL);
    } else if (g_str_equal(name, "enable-keyboard")) {
        portal_enable_keyboard(&app.portal, keyboard_done, NULL);
    } else if (app.window) {
        show_window(NULL, NULL);
        if (g_str_equal(name, "choose-shortcut"))
            choose_shortcut(NULL, NULL);
    }
}
static void close_settings(GtkWidget *w, void *user) {
    discard_settings(w, user);
    gtk_widget_hide(app.window);
}
static void keyboard_done(GVariant *values, const GError *error, void *user) {
    (void)values;
    (void)user;
    debug_log(error ? "automatic input keyboard permission failed" :
                     "automatic input keyboard permission ready");
    set_status(error
                   ? error->message
                   : "자동 붙여넣기 사용 가능. 입력할 앱에 커서를 두고 전역 단축키로 녹음하세요.");
    if (error)
        debug_log(error->message);
    if (!app.closing)
        process_results();
}
static void keyboard_closed(void *user) {
    (void)user;
    if (app.closing)
        return;
    app.pasting_text = FALSE;
    app.paste_key_phase = app.paste_held_count = 0;
    set_status("자동 붙여넣기 연결이 끊겨 복구 중입니다…");
    // Restore only a previously granted permission. The portal still decides
    // whether the saved grant is valid and handles any required consent.
    if (app.portal.keyboard_restore_token && *app.portal.keyboard_restore_token) {
        debug_log("automatic input keyboard session restoring after close");
        portal_enable_keyboard(&app.portal, keyboard_done, NULL);
    }
}
static void shortcuts_closed(void *user) {
    (void)user;
    if (app.closing || !app.settings.shortcuts_enabled)
        return;
    debug_log("record shortcut session restoring after portal restart");
    bind_shortcuts(NULL, NULL);
}
static void enable_keyboard(GtkWidget *w, void *user) {
    (void)w;
    (void)user;
    portal_enable_keyboard(&app.portal, keyboard_done, NULL);
}
static char *view_text(GtkWidget *view) {
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(b, &start, &end);
    return gtk_text_buffer_get_text(b, &start, &end, FALSE);
}
static gboolean send_key(int symbol, gboolean pressed) {
    g_autoptr(GError) error = NULL;
    if (!portal_key(&app.portal, symbol, pressed, &error)) {
        set_status(error->message);
        return FALSE;
    }
    return TRUE;
}
typedef struct {
    Settings settings;
    char *path, *text;
    GvUploadStream *upload;
    GError *error;
    GCancellable *cancel;
    gboolean paste, ready, submit;
    GvLive *live;
    GvCaption *caption;
    guint turn_generation;
    guint references;
} Job;
// What the finished job will type, shown in the widget until it is typed.
static void show_final_text(Job *j) {
    if (!app.live_view || app.state == RECORDING || app.state == CONNECTING || !j->text ||
        g_queue_peek_tail(&app.jobs) != j)
        return;
    g_free(app.live_text);
    app.live_text = apply_replacements(j->text, j->settings.replacements, j->settings.command_similarity);
    g_autofree char *event =
        g_strdup_printf("final text characters=%ld", g_utf8_strlen(app.live_text, -1));
    debug_log(event);
    update_overlay();
}
static void job_free(void *data) {
    Job *j = data;
    if (--j->references)
        return;
    settings_clear(&j->settings);
    g_free(j->path);
    gv_stream_free(j->upload);
    gv_live_free(j->live);
    gv_caption_free(j->caption);
    g_free(j->text);
    g_clear_error(&j->error);
    g_clear_object(&j->cancel);
    g_free(j);
}
static void release_paste_keys(void) {
    while (app.paste_held_count)
        send_key(app.paste_held[--app.paste_held_count], FALSE);
    app.paste_key_phase = 0;
}
static gboolean maybe_start_next_turn(void) {
    if (!app.continue_turn || !app.restart_after_paste || app.paste_steps ||
        !g_queue_is_empty(&app.jobs) || app.state == RECORDING || app.state == CONNECTING)
        return FALSE;
    app.continue_turn = app.restart_after_paste = FALSE;
    start_recording_with_sound(TRUE, FALSE);
    app.toggle_recording = TRUE;
    update_submit_capture();
    if (app.state != RECORDING && app.state != CONNECTING) set_state(IDLE);
    return TRUE;
}
static gboolean live_tick(void *user) {
    (void)user;
    // Words keep arriving after the key is released, so follow them until the result.
    Job *j = g_queue_peek_tail(&app.jobs);
    GvLive *live = app.live ? app.live : j && !j->ready ? j->live : NULL;
    if (!live)
        return G_SOURCE_CONTINUE;
    char *confirmed = gv_live_confirmed(live);
    char *text = gv_live_partial(live);
    if (!confirmed && !text)
        return G_SOURCE_CONTINUE;
    if (confirmed) {
        g_free(app.live_confirmed);
        app.live_confirmed = g_strdup(confirmed);
        gv_live_release(confirmed);
    }
    if (text && app.live_partial && (!*text || g_str_equal(text, "..."))) {
        // The widget holds its last line across empty interim updates.
        gv_live_release(text);
        text = NULL;
    }
    if (text) {
        g_free(app.live_partial);
        app.live_partial = g_strdup(text);
        if (g_str_has_suffix(text, "...")) {
            app.live_partial[strlen(text) - 3] = 0;
            g_strchomp(app.live_partial);
        }
        g_autofree char *event =
            g_strdup_printf("live text characters=%ld", g_utf8_strlen(text, -1));
        debug_log(event);
        gv_live_release(text);
    }
    if (!app.live_partial)
        return G_SOURCE_CONTINUE;
    render_caption(app.live ? app.caption : j->caption);
    return G_SOURCE_CONTINUE;
}
static void render_caption(GvCaption *edit) {
    char *edited = edit ? gv_caption_apply(edit, app.live_partial) : NULL;
    const char *line = edited ? edited : app.live_partial;
    size_t sure = app.live_confirmed && g_str_has_prefix(line, app.live_confirmed)
                      ? strlen(app.live_confirmed) : 0;
    g_free(app.live_text);
    app.live_text = *line ? g_strdup_printf("%.*s\x1f%s", (int)sure, line, line + sure) : g_strdup(edit ? "\x1f" : "");
    portal_capture_caption(&app.portal, app.live && app.live_view && app.state == RECORDING &&
                           *line && g_strcmp0(app.settings.overlay_position, "hidden") != 0);
    gv_live_release(edited);
    update_overlay();
}
static void live_stop_updates(void) {
    if (app.live_timer)
        g_source_remove(app.live_timer);
    app.live_timer = 0;
}
static void live_clear(void) {
    live_stop_updates();
    g_clear_pointer(&app.live, gv_live_free);
    g_clear_pointer(&app.caption, gv_caption_free);
    portal_capture_caption(&app.portal, FALSE);
    g_clear_pointer(&app.live_text, g_free);
    g_clear_pointer(&app.live_partial, g_free);
    g_clear_pointer(&app.live_confirmed, g_free);
    app.live_view = FALSE;
}
static void finish_paste(gboolean success) {
    release_paste_keys();
    debug_log(success ? "automatic input completed" : "automatic input failed");
    g_clear_pointer(&app.paste_steps, g_ptr_array_unref);
    app.paste_timer = 0;
    app.paste_index = 0;
    app.pasting_text = FALSE;
    if (!success) app.continue_turn = app.restart_after_paste = FALSE;
    if (success && maybe_start_next_turn()) return;
    if (app.state != RECORDING && app.state != CONNECTING) {
        set_state(IDLE);
        if (success)
            set_status("입력 완료");
        process_results();
    }
}
static gboolean paste_tick(void *user) {
    (void)user;
    if (app.portal.submit_down) return G_SOURCE_CONTINUE;
    // Never type a transcript into the API key field.
    if (!app.paste_key_phase && app.key && gtk_widget_has_focus(app.key)) {
        finish_paste(FALSE);
        set_status("API 키 입력 중이라 자동 입력을 중지했습니다. 전사 결과 탭에서 확인하세요.");
        return G_SOURCE_REMOVE;
    }
    if ((app.state == RECORDING || app.state == CONNECTING) && !app.paste_key_phase)
        return G_SOURCE_CONTINUE;
    if (app.portal.keyboard_pending)
        return G_SOURCE_CONTINUE;
    if (!app.portal.keyboard) {
        set_status("키보드 권한이 해제되었습니다. 결과를 복사해 붙여넣으세요.");
        finish_paste(FALSE);
        return G_SOURCE_REMOVE;
    }
    if (app.paste_index >= app.paste_steps->len) {
        finish_paste(TRUE);
        return G_SOURCE_REMOVE;
    }
    PasteSegment *segment = g_ptr_array_index(app.paste_steps, app.paste_index);
    gboolean ok = TRUE;
    if (segment->text && !app.pasting_text) {
        gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), segment->text, -1);
        g_autoptr(GError) error = NULL;
        if (!portal_set_text(&app.portal, segment->text, &error)) {
            set_status(error->message);
            finish_paste(FALSE);
            return G_SOURCE_REMOVE;
        }
        app.pasting_text = TRUE;
        return G_SOURCE_CONTINUE;
    }
    // IBus/Wayland processes modifier updates asynchronously. Give the main loop
    // a turn between *every* press and release, including Ctrl-down before V-down.
    // Sleeping after both presses cannot prevent a bare V from reaching the app.
    const guint paste_keys[] = {GDK_KEY_Control_L, GDK_KEY_v};
    const guint *keys = segment->text ? paste_keys : segment->keys;
    guint count = segment->text ? G_N_ELEMENTS(paste_keys) : segment->n_keys;
    if (app.paste_key_phase < count) {
        guint key = keys[app.paste_key_phase];
        ok = send_key(key, TRUE);
        if (ok) app.paste_held[app.paste_held_count++] = key;
    } else if (app.paste_held_count) {
        ok = send_key(app.paste_held[--app.paste_held_count], FALSE);
    }
    if (!ok) {
        finish_paste(FALSE);
        return G_SOURCE_REMOVE;
    }
    if (++app.paste_key_phase >= count * 2) {
        app.paste_key_phase = 0;
        app.pasting_text = FALSE;
        ++app.paste_index;
    }
    return G_SOURCE_CONTINUE;
}
static void update_last_result_item(void) {
    if (!app.last_result) {
        gtk_menu_item_set_label(GTK_MENU_ITEM(app.menu_last), "다시 붙여넣기 (결과 없음)");
        gtk_widget_set_sensitive(app.menu_last, FALSE);
        return;
    }
    g_autofree char *line = g_strdup(app.last_result);
    g_strdelimit(line, "\r\n\t", ' ');
    gboolean long_text = g_utf8_strlen(line, -1) > 24;
    g_autofree char *preview = g_utf8_substring(line, 0, MIN(g_utf8_strlen(line, -1), 24));
    g_autofree char *label =
        g_strdup_printf("다시 붙여넣기: “%s%s”", preview, long_text ? "…" : "");
    gtk_menu_item_set_label(GTK_MENU_ITEM(app.menu_last), label);
    gtk_widget_set_sensitive(app.menu_last, TRUE);
}
// 트레이 메뉴가 닫히면 포커스는 사용자가 마지막으로 쓰던 창으로 돌아가니, 거기에 다시 입력한다.
// 첫 입력 때 Enter만 제자리에 들어갔을 수 있어, 두 번 전송되지 않도록 자동 Enter는 붙이지 않는다.
static void paste_last_result(GtkMenuItem *item, void *user) {
    (void)item;
    (void)user;
    if (!app.last_result)
        return;
    if (app.state != IDLE || app.paste_steps) {
        set_status("녹음이나 입력이 끝난 뒤 다시 붙여넣으세요");
        return;
    }
    g_autofree char *event = g_strdup_printf("last result pasted again characters=%ld",
                                             g_utf8_strlen(app.last_result, -1));
    debug_log(event);
    if (!app.portal.keyboard) {
        gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), app.last_result, -1);
        set_status("자동 붙여넣기 권한이 없습니다. 결과를 복사했으니 Ctrl+V로 붙여넣으세요.");
        return;
    }
    app.live_view = FALSE;
    app.paste_steps = paste_segments(app.last_result);
    app.paste_index = 0;
    app.pasting_text = FALSE;
    app.paste_timer = g_timeout_add(150, paste_tick, NULL);
    set_state(TRANSCRIBING);
    set_status("마지막 결과를 다시 입력하고 있습니다…");
}
static void deliver(Job *j) {
    gboolean resume = j->submit && j->turn_generation == app.turn_generation && app.continue_turn;
    if (j->error) {
        if (resume) app.continue_turn = FALSE;
        set_status(g_error_matches(j->error, G_IO_ERROR, G_IO_ERROR_CANCELLED)
                       ? "취소했습니다. 녹음 원본은 보관됩니다."
                       : j->error->message);
        return;
    }
    g_autofree char *text = apply_replacements(j->text, j->settings.replacements, j->settings.command_similarity);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(app.result)), text, -1);
    gboolean blank = TRUE;
    for (const char *p = text; *p; p = g_utf8_next_char(p))
        if (!g_unichar_isspace(g_utf8_get_char(p))) { blank = FALSE; break; }
    if (blank) {
        if (resume) app.restart_after_paste = TRUE;
        set_status("인식된 음성이 없습니다");
        return;
    }
    g_free(app.last_result);
    app.last_result = g_strdup(text);
    update_last_result_item();
    if (j->paste && app.portal.keyboard) {
        gboolean send = j->settings.auto_send;
        app.restart_after_paste = resume;
        debug_log(send ? "automatic input queued with Enter" :
                                         "automatic input queued");
        g_autofree char *with_enter =
            g_strconcat(text, send ? "[enter]" : "", NULL);
        app.paste_steps = paste_segments(with_enter);
        app.paste_index = 0;
        app.pasting_text = FALSE;
        app.paste_timer = g_timeout_add(150, paste_tick, NULL);
        set_state(TRANSCRIBING);
        set_status("인식한 내용을 입력하고 있습니다…");
    } else {
        if (resume) app.continue_turn = FALSE;
        debug_log(j->paste ? "delivery copied only: keyboard permission missing" :
                             "delivery copied only: recording started from settings");
        gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), text, -1);
        set_status(j->paste
                       ? "자동 붙여넣기 권한이 없습니다. 권한을 허용하거나 Ctrl+V로 붙여넣으세요."
                       : "전사 완료. 결과를 복사하고 Ctrl+V로 붙여넣으세요.");
        // Keep focus in the target app even if permission was revoked while
        // transcribing. The clipboard and tray status provide the fallback.
    }
}
static void process_results(void) {
    if (app.state == RECORDING || app.state == CONNECTING || app.paste_steps ||
        app.portal.keyboard_pending)
        return;
    while (!g_queue_is_empty(&app.jobs)) {
        Job *j = g_queue_peek_head(&app.jobs);
        if (!j->ready)
            return;
        // The words stay until the widget hides; shrinking it first looks like a jump.
        g_queue_pop_head(&app.jobs);
        set_state(IDLE);
        if (!g_cancellable_is_cancelled(j->cancel))
            deliver(j);
        job_free(j);
        if (app.paste_steps)
            return;
    }
    maybe_start_next_turn();
}
static void cancel_jobs(void) {
    release_paste_keys();
    for (GList *node = app.jobs.head; node; node = node->next)
        g_cancellable_cancel(((Job *)node->data)->cancel);
    if (app.paste_timer) {
        g_source_remove(app.paste_timer);
        app.paste_timer = 0;
    }
    g_clear_pointer(&app.paste_steps, g_ptr_array_unref);
    app.pasting_text = FALSE;
    if (app.state != RECORDING && app.state != CONNECTING)
        set_state(IDLE);
    process_results();
}
static gboolean live_cancelled(void *cancel) {
    return g_cancellable_is_cancelled(cancel);
}
static void transcribe_worker(GTask *task, void *source, void *data, GCancellable *cancel) {
    (void)source;
    Job *j = data;
    GError *error = NULL;
    char *text = NULL;
    if (j->live) {
        size_t frames = (gv_stream_samples(j->upload) + 319) / 320;
        g_autofree uint8_t *speech = g_new(uint8_t, frames);
        frames = gv_stream_speech_map(j->upload, speech, frames);
        char *live = gv_live_finish(j->live, speech, frames, live_cancelled, cancel);
        if (live) {
            text = g_strdup(live);
            gv_live_release(live);
        } else if (!g_cancellable_is_cancelled(cancel)) {
            // Keep the recording usable with the provider's regular model.
            debug_log("realtime transcription failed; using the recorded audio");
            Provider p = provider_from_key(j->settings.api_key);
            g_free(j->settings.models[p]);
            j->settings.models[p] =
                g_strdup(p == PROVIDER_OPENAI ? "gpt-4o-mini-transcribe" : "scribe_v3");
        }
    }
    if (!text)
        text = transcribe_upload(j->path, j->upload, &j->settings, cancel, &error);
    if (text)
        g_task_return_pointer(task, text, g_free);
    else
        g_task_return_error(task, error);
}
static void transcribed(GObject *obj, GAsyncResult *result, void *user) {
    (void)obj;
    (void)user;
    GTask *task = G_TASK(result);
    Job *j = g_task_get_task_data(task);
    j->text = g_task_propagate_pointer(task, &j->error);
    if (j->text && j->caption) {
        char *edited = gv_caption_apply(j->caption, j->text);
        g_free(j->text);
        j->text = g_strdup(edited);
        gv_live_release(edited);
    }
    j->ready = TRUE;
    show_final_text(j);
    debug_log(j->error ? "transcription finished error" : "transcription finished success");
    process_results();
}
static void chime_done(GObject *obj, GAsyncResult *result, void *user) {
    (void)obj;
    g_task_propagate_boolean(G_TASK(result), NULL);
    if (GPOINTER_TO_UINT(user) != app.chime_generation) return;
    app.chime_pending = FALSE;
    if ((app.state == RECORDING || app.state == CONNECTING) && app.settings.mute_during_recording)
        output_mute(&app.output);
}
static void play_recording_sound(SoundCue cue) {
    if (app.settings.sound_volume <= 0) return;
    app.chime_pending = TRUE;
    sound_play(cue, app.settings.sound_volume, chime_done,
               GUINT_TO_POINTER(++app.chime_generation));
}
static void audio_clear(void) {
    if (app.stream) {
        pa_stream_set_state_callback(app.stream, NULL, NULL);
        pa_stream_set_read_callback(app.stream, NULL, NULL);
        pa_stream_disconnect(app.stream);
        pa_stream_unref(app.stream);
        app.stream = NULL;
    }
    if (app.context) {
        pa_context_set_state_callback(app.context, NULL, NULL);
        pa_context_disconnect(app.context);
        pa_context_unref(app.context);
        app.context = NULL;
    }
}
static gboolean recording_tick(void *user) {
    (void)user;
    if (app.state != RECORDING && app.state != CONNECTING)
        return G_SOURCE_REMOVE;
    int seconds = (g_get_monotonic_time() - app.started) / G_USEC_PER_SEC;
    if (seconds >= app.recording_settings.limit_minutes * 60) {
        app.timer = 0;
        stop_recording(STOP_LIMIT);
        return G_SOURCE_REMOVE;
    }
    if (app.state == RECORDING) {
        g_autofree char *message = g_strdup_printf(
            "녹음 중 %02d:%02d — %s", seconds / 60, seconds % 60,
            app.press_started_recording_at &&
                    g_get_monotonic_time() - app.press_started_recording_at >= HOLD_TO_TALK_US
                ? "단축키를 놓으면 전사"
                : "다시 누르면 전사");
        set_status(message);
    }
    return G_SOURCE_CONTINUE;
}
static void audio_read(pa_stream *stream, size_t available, void *user) {
    (void)available;
    (void)user;
    const void *data;
    size_t size;
    if (pa_stream_peek(stream, &data, &size) < 0) {
        stop_recording(STOP_CANCEL);
        set_status("마이크 데이터를 읽지 못했습니다");
        return;
    }
    gboolean ok = TRUE;
    if (data && size && app.file) {
        ok = fwrite(data, 1, size, app.file) == size;
        if (ok)
            app.bytes += size;
        if (app.live)
            gv_live_push(app.live, data, size);
        if (ok && app.upload && gv_stream_push(app.upload, data, size) < 0) {
            debug_log("upload stream failed; WAV preparation will be used");
            g_clear_pointer(&app.upload, gv_stream_free);
        }
        double sum = 0;
        const unsigned char *pcm = data;
        for (size_t i = 0; i + 1 < size; i += 2) {
            gint16 sample = (gint16)((guint16)pcm[i] | ((guint16)pcm[i + 1] << 8));
            double n = sample / 32768.0;
            sum += n * n;
            spectrum_sample(&app.spectrum, n);
        }
        app.input_level = size ? MIN(1.0, sqrt(sum / (size / 2))) : 0;
        if (widget_minimal(app.settings.overlay_position))
            spectrum_instant_levels(&app.spectrum, app.bands);
        else
            spectrum_levels(&app.spectrum, app.bands);
        update_overlay();
    }
    pa_stream_drop(stream);
    if (!ok) {
        stop_recording(STOP_CANCEL);
        set_status("녹음 저장 실패. 디스크 여유 공간을 확인하세요.");
    }
}
static void stream_state(pa_stream *stream, void *user) {
    (void)user;
    pa_stream_state_t state = pa_stream_get_state(stream);
    if (state == PA_STREAM_READY) {
        set_state(RECORDING);
        set_status("녹음 중…");
    } else if (state == PA_STREAM_FAILED) {
        stop_recording(STOP_CANCEL);
        set_status("마이크 녹음 연결 실패. 우분투 소리 설정을 확인하세요.");
    }
}
static void context_state(pa_context *context, void *user) {
    (void)user;
    pa_context_state_t state = pa_context_get_state(context);
    if (state == PA_CONTEXT_READY) {
        spectrum_init(&app.spectrum, 16000);
        memset(app.bands, 0, sizeof(app.bands));
        pa_sample_spec spec = {PA_SAMPLE_S16LE, 16000, 1};
        app.stream = pa_stream_new(context, "Givoice microphone", &spec, NULL);
        if (!app.stream) {
            stop_recording(STOP_CANCEL);
            set_status("녹음 스트림 생성 실패");
            return;
        }
        pa_stream_set_state_callback(app.stream, stream_state, NULL);
        pa_stream_set_read_callback(app.stream, audio_read, NULL);
        pa_buffer_attr attr = {.maxlength = (uint32_t)-1,
                               .tlength = (uint32_t)-1,
                               .prebuf = (uint32_t)-1,
                               .minreq = (uint32_t)-1,
                               .fragsize = widget_minimal(app.settings.overlay_position) ? 640 : 3200};
        if (pa_stream_connect_record(app.stream, NULL, &attr, PA_STREAM_ADJUST_LATENCY) < 0) {
            stop_recording(STOP_CANCEL);
            set_status("마이크 연결 실패");
        }
    } else if (state == PA_CONTEXT_FAILED) {
        stop_recording(STOP_CANCEL);
        set_status("오디오 서버 연결 실패. PipeWire 또는 PulseAudio가 실행 중인지 확인하세요.");
    }
}
static void start_recording(gboolean from_shortcut) {
    start_recording_with_sound(from_shortcut, TRUE);
}
static void start_recording_with_sound(gboolean from_shortcut, gboolean play_start_sound) {
    if (app.state == RECORDING || app.state == CONNECTING)
        return;
    app.toggle_recording = FALSE;
    if (!provider_from_key(app.settings.api_key)) {
        set_status("설정에서 API 키를 입력하고 저장하세요");
        if (!from_shortcut)
            show_window(NULL, NULL);
        return;
    }
    if (from_shortcut && (app.portal.keyboard_pending || !app.portal.keyboard)) {
        debug_log("shortcut recording deferred: keyboard permission unavailable");
        set_status("자동 붙여넣기 권한을 연결 중입니다. 허용 후 입력할 곳에서 녹음 키를 다시 누르세요.");
        if (!app.portal.keyboard_pending)
            portal_enable_keyboard(&app.portal, keyboard_done, NULL);
        // Permission dialogs can move focus. Require a fresh shortcut press
        // after the user returns to the intended text field.
        return;
    }
    g_autofree char *stamp =
        g_strdup_printf("recording-%" G_GINT64_FORMAT "-XXXXXX.wav", g_get_real_time());
    g_free(app.wav);
    app.wav = g_build_filename(app.logs_dir, stamp, NULL);
    int fd = g_mkstemp_full(app.wav, O_RDWR, 0600);
    if (fd < 0) {
        set_status("녹음 파일을 만들 수 없습니다");
        return;
    }
    app.file = fdopen(fd, "w+b");
    if (!app.file) {
        close(fd);
        set_status("녹음 파일을 열 수 없습니다");
        return;
    }
    if (!wav_header(app.file, 0)) {
        fclose(app.file);
        app.file = NULL;
        set_status("녹음 헤더 저장 실패");
        return;
    }
    // A settings save during dictation must not send this recording to another account.
    settings_copy(&app.recording_settings, &app.settings);
    app.bytes = 0;
    gv_stream_free(app.upload);
    app.upload = gv_stream_new();
    live_clear();
    Provider provider = provider_from_key(app.recording_settings.api_key);
    if (streaming_model(provider, app.recording_settings.models[provider])) {
        app.live = gv_live_new(app.recording_settings.models[provider], app.recording_settings.api_key,
                               app.recording_settings.language, app.recording_settings.keyterms,
                               app.recording_settings.no_verbatim);
        app.live_view = TRUE;
        app.live_timer = g_timeout_add(100, live_tick, NULL);
    }
    app.started = g_get_monotonic_time();
    debug_log("recording started");
    if (play_start_sound && app.settings.sound_volume > 0)
        play_recording_sound(SOUND_START);
    else if (!app.chime_pending && app.settings.mute_during_recording)
        output_mute(&app.output);
    app.from_shortcut = from_shortcut;
    set_state(CONNECTING);
    set_status("마이크 연결 중…");
    app.context = pa_context_new(pa_glib_mainloop_get_api(app.audio_loop), "Givoice");
    if (!app.context) {
        stop_recording(STOP_CANCEL);
        set_status("오디오 초기화 실패");
        return;
    }
    pa_context_set_state_callback(app.context, context_state, NULL);
    app.timer = g_timeout_add_seconds(1, recording_tick, NULL);
    if (pa_context_connect(app.context, NULL, PA_CONTEXT_NOFLAGS, NULL) < 0) {
        stop_recording(STOP_CANCEL);
        set_status("오디오 서버 연결 실패");
    }
}
static void finish_recording(StopReason reason);
static gboolean finish_after_tail(void *user) {
    (void)user;
    app.stop_timer = 0;
    finish_recording(STOP_NORMAL);
    return G_SOURCE_REMOVE;
}
static void stop_recording(StopReason reason) {
    // Keep the microphone open for the last syllable. Both normal and Space
    // cues must wait until the capture callback is disconnected.
    if (reason == STOP_NORMAL && app.state == RECORDING) {
        if (!app.stop_timer) {
            app.stop_timer = g_timeout_add(100, finish_after_tail, NULL);
            update_submit_capture();
        }
        return;
    }
    g_clear_handle_id(&app.stop_timer, g_source_remove);
    finish_recording(reason);
}
static void finish_recording(StopReason reason) {
    gboolean cancel = reason == STOP_CANCEL;
    if (app.state != RECORDING && app.state != CONNECTING)
        return;
    app.press_started_recording_at = 0;
    audio_clear();
    output_restore(&app.output);
    // Acknowledge Space before file finalization or transcription. Automatic
    // next turns stay silent and wait for this cue before muting output again.
    if (reason == STOP_LIMIT)
        sound_play(SOUND_LIMIT, 100, NULL, NULL);
    else if (!cancel)
        play_recording_sound(app.continue_turn ? SOUND_SPACE : SOUND_STOP);
    app.input_level = 0;
    memset(app.bands, 0, sizeof(app.bands));
    debug_log(cancel ? "recording cancelled" : "recording stopped");
    if (app.timer) {
        g_source_remove(app.timer);
        app.timer = 0;
    }
    gboolean ok = app.file && wav_header(app.file, app.bytes);
    if (app.file) {
        if (fclose(app.file) != 0)
            ok = FALSE;
        app.file = NULL;
    }
    // Only a completed, non-cancelled recording hands its stream to a job.
    GvUploadStream *upload = g_steal_pointer(&app.upload);
    GvLive *live = g_steal_pointer(&app.live);
    // The timer keeps following the finishing session; live_clear ends it.
    if (!ok || cancel || app.bytes < 9600) {
        g_clear_pointer(&live, gv_live_free);
        live_clear();
        g_clear_pointer(&upload, gv_stream_free);
        settings_clear(&app.recording_settings);
        app.recording_settings = (Settings){0};
    }
    set_state(IDLE);
    if (!ok) {
        app.continue_turn = FALSE;
        set_status("녹음 파일 저장 실패");
        return;
    }
    if (cancel) {
        set_status("녹음을 취소했습니다. 원본은 보관됩니다.");
        process_results();
        return;
    }
    if (app.bytes < 9600) {
        app.restart_after_paste = app.continue_turn;
        set_status("녹음이 너무 짧습니다. 조금 더 길게 말하세요.");
        process_results();
        return;
    }
    Job *j = g_new0(Job, 1);
    j->settings = app.recording_settings;
    app.recording_settings = (Settings){0};
    j->path = g_strdup(app.wav);
    j->upload = upload;
    j->live = live;
    j->caption = g_steal_pointer(&app.caption);
    j->submit = app.continue_turn;
    j->paste = app.from_shortcut || j->submit;
    j->turn_generation = app.turn_generation;
    j->cancel = g_cancellable_new();
    j->references = 2;
    g_queue_push_tail(&app.jobs, j);
    GTask *task = g_task_new(NULL, j->cancel, transcribed, NULL);
    g_task_set_task_data(task, j, job_free);
    g_task_set_return_on_cancel(task, FALSE);
    set_state(TRANSCRIBING);
    set_status("음성을 전사하고 있습니다…");
    g_task_run_in_thread(task, transcribe_worker);
    g_object_unref(task);
}
typedef struct {
    char *key;
    guint generation;
} ModelJob;
static void model_job_free(void *user) {
    ModelJob *j = user;
    g_free(j->key);
    g_free(j);
}
static void selected_model(GtkComboBox *widget, void *user) {
    (void)user;
    const char *id = gtk_combo_box_get_active_id(widget);
    if (app.no_verbatim)
        gtk_widget_set_sensitive(app.no_verbatim, app.model_provider == PROVIDER_ELEVENLABS && id &&
                                                      supports_no_verbatim(id));
    if (id && app.model_provider) {
        g_free(app.draft_models[app.model_provider]);
        app.draft_models[app.model_provider] = g_strdup(id);
    }
}
static void populate_models(Provider p, char *const *names) {
    const char *chosen = app.draft_models[p] ? app.draft_models[p] : app.settings.models[p];
    g_autofree char *keep = g_strdup(chosen);
    g_signal_handler_block(app.model, app.model_changed_handler);
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(app.model));
    for (int i = 0; names[i]; i++)
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app.model), names[i], names[i]);
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.model), keep))
        gtk_combo_box_set_active(GTK_COMBO_BOX(app.model), 0);
    g_signal_handler_unblock(app.model, app.model_changed_handler);
    selected_model(GTK_COMBO_BOX(app.model), NULL);
}
static void default_models(Provider p) {
    char *openai[] = {"gpt-4o-mini-transcribe", "gpt-4o-transcribe", "whisper-1", "gpt-live-transcribe", NULL};
    char *eleven[] = {"scribe_v3", "scribe_v3_live", "scribe_v2", "scribe_v2_realtime",
                      "scribe_v2_medical", "scribe_v1", NULL};
    char *groq[] = {"whisper-large-v3-turbo", "whisper-large-v3", NULL};
    populate_models(p, p == PROVIDER_OPENAI       ? openai
                       : p == PROVIDER_ELEVENLABS ? eleven
                                                  : groq);
}
static void models_worker(GTask *task, void *source, void *data, GCancellable *cancel) {
    (void)source;
    ModelJob *j = data;
    GError *error = NULL;
    char **names = fetch_models(j->key, cancel, &error);
    if (names)
        g_task_return_pointer(task, names, (GDestroyNotify)g_strfreev);
    else
        g_task_return_error(task, error);
}
static void models_ready(GObject *obj, GAsyncResult *result, void *user) {
    (void)obj;
    (void)user;
    GTask *task = G_TASK(result);
    ModelJob *j = g_task_get_task_data(task);
    g_autoptr(GError) error = NULL;
    g_auto(GStrv) names = g_task_propagate_pointer(task, &error);
    if (j->generation != app.model_generation ||
        g_strcmp0(j->key, app.draft_key))
        return;
    g_clear_object(&app.models_cancel);
    gtk_widget_set_sensitive(app.refresh, TRUE);
    if (error) {
        if (app.state == IDLE)
            set_status(error->message);
        return;
    }
    populate_models(provider_from_key(j->key), names);
    if (app.state == IDLE)
        set_status("모델 목록을 불러왔습니다. 모델을 선택하고 설정을 저장하세요.");
}
static gboolean refresh_models(void *user) {
    (void)user;
    app.model_timer = 0;
    const char *key = app.draft_key;
    if (!provider_from_key(key) || strlen(key) < 8 || strpbrk(key, "\r\n"))
        return G_SOURCE_REMOVE;
    if (app.models_cancel) {
        g_cancellable_cancel(app.models_cancel);
        g_clear_object(&app.models_cancel);
    }
    app.models_cancel = g_cancellable_new();
    ModelJob *j = g_new0(ModelJob, 1);
    j->key = g_strdup(key);
    j->generation = ++app.model_generation;
    GTask *task = g_task_new(NULL, app.models_cancel, models_ready, NULL);
    g_task_set_task_data(task, j, model_job_free);
    gtk_widget_set_sensitive(app.refresh, FALSE);
    if (app.state == IDLE)
        set_status("모델 목록을 불러오는 중…");
    g_task_run_in_thread(task, models_worker);
    g_object_unref(task);
    return G_SOURCE_REMOVE;
}
static void refresh_clicked(GtkWidget *w, void *user) {
    (void)w;
    (void)user;
    if (app.model_timer) {
        g_source_remove(app.model_timer);
        app.model_timer = 0;
    }
    refresh_models(NULL);
}
static void provider_changed(void) {
    ++app.model_generation;
    if (app.models_cancel) {
        g_cancellable_cancel(app.models_cancel);
        g_clear_object(&app.models_cancel);
    }
    if (app.model_timer) {
        g_source_remove(app.model_timer);
        app.model_timer = 0;
    }
    Provider p = provider_from_key(app.draft_key);
    gtk_widget_set_sensitive(app.refresh, p != PROVIDER_NONE);
    gtk_widget_set_sensitive(app.model, p != PROVIDER_NONE);
    if (p != app.model_provider) {
        app.model_provider = p;
        default_models(p);
    }
    if (p)
        app.model_timer = g_timeout_add(600, refresh_models, NULL);
}
// 로그인 시 자동 실행은 설정 파일에 따로 두지 않고 XDG autostart 항목 자체를 상태로 쓴다.
static char *autostart_path(void) {
    return g_build_filename(g_get_user_config_dir(), "autostart", "com.videostew.givoice.desktop",
                            NULL);
}
static gboolean login_start_enabled(void) {
    g_autofree char *path = autostart_path();
    g_autoptr(GKeyFile) file = g_key_file_new();
    return g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL) &&
           !g_key_file_get_boolean(file, G_KEY_FILE_DESKTOP_GROUP, G_KEY_FILE_DESKTOP_KEY_HIDDEN,
                                   NULL);
}
static gboolean set_login_start(gboolean enabled, GError **error) {
    g_autofree char *path = autostart_path();
    if (!enabled) {
        if (g_unlink(path) == 0 || errno == ENOENT)
            return TRUE;
        int code = errno;
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(code), "%s", g_strerror(code));
        return FALSE;
    }
    // 지금 실행 중인 설치본(~/.local/bin 또는 /usr/bin)을 그대로 띄운다.
    g_autofree char *exe = installed_executable(error);
    if (!exe)
        return FALSE;
    if (g_str_has_suffix(exe, " (deleted)"))
        exe[strlen(exe) - strlen(" (deleted)")] = '\0';
    GString *command = g_string_new("\"");
    for (const char *c = exe; *c; c++) {
        if (*c == '%')
            g_string_append_c(command, '%');
        else if (strchr("\"`$\\", *c))
            g_string_append_c(command, '\\');
        g_string_append_c(command, *c);
    }
    g_string_append_c(command, '"');
    g_autofree char *exec = g_string_free(command, FALSE);
    g_autoptr(GKeyFile) file = g_key_file_new();
    const char *group = G_KEY_FILE_DESKTOP_GROUP;
    g_key_file_set_string(file, group, G_KEY_FILE_DESKTOP_KEY_TYPE, "Application");
    g_key_file_set_string(file, group, G_KEY_FILE_DESKTOP_KEY_NAME, "Givoice");
    g_key_file_set_string(file, group, G_KEY_FILE_DESKTOP_KEY_EXEC, exec);
    g_key_file_set_string(file, group, G_KEY_FILE_DESKTOP_KEY_ICON, "audio-input-microphone");
    g_key_file_set_boolean(file, group, G_KEY_FILE_DESKTOP_KEY_TERMINAL, FALSE);
    g_key_file_set_boolean(file, group, "X-GNOME-Autostart-enabled", TRUE);
    g_autofree char *dir = g_path_get_dirname(path);
    if (g_mkdir_with_parents(dir, 0700) < 0) {
        int code = errno;
        g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(code), "%s", g_strerror(code));
        return FALSE;
    }
    return g_key_file_save_to_file(file, path, error);
}
// Only render the saved mask on entry, save or discard. Focus changes never hide a draft.
static void reset_key_field(void) {
    if (app.language && gtk_widget_is_focus(app.key))
        gtk_widget_grab_focus(app.language);
    g_free(app.draft_key);
    app.draft_key = g_strdup(app.settings.api_key);
    app.key_masked = *app.draft_key != 0;
    g_autofree char *masked = masked_api_key(app.draft_key);
    app.rendering_key = TRUE;
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(app.key)), masked, -1);
    app.rendering_key = FALSE;
}
static void rule_row(const char *from, const char *to, gboolean command) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *kind = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(kind), "치환 단어");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(kind), "명령어 치환");
    gtk_combo_box_set_active(GTK_COMBO_BOX(kind), command);
    gtk_box_pack_start(GTK_BOX(row), kind, FALSE, FALSE, 0);
    for (int i = 0; i < 2; i++) {
        GtkWidget *field = gtk_entry_new();
        gtk_entry_set_width_chars(GTK_ENTRY(field), 8);
        gtk_entry_set_text(GTK_ENTRY(field), i ? to : from);
        gtk_entry_set_placeholder_text(GTK_ENTRY(field), i ? "입력할 내용" : "말할 표현");
        gtk_box_pack_start(GTK_BOX(row), field, TRUE, TRUE, 0);
    }
    GtkWidget *remove = gtk_button_new_with_label("×");
    gtk_widget_set_tooltip_text(remove, "이 규칙 삭제");
    g_signal_connect_swapped(remove, "clicked", G_CALLBACK(gtk_widget_destroy), row);
    gtk_box_pack_start(GTK_BOX(row), remove, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app.rules), row, FALSE, FALSE, 0);
    gtk_widget_show_all(row);
}

static void add_rule(GtkWidget *widget, void *data) {
    (void)widget;
    (void)data;
    rule_row("", "", FALSE);
}

static void load_rules(void) {
    g_autoptr(GList) rows = gtk_container_get_children(GTK_CONTAINER(app.rules));
    for (GList *row = rows; row; row = row->next)
        gtk_widget_destroy(row->data);
    g_auto(GStrv) lines = g_strsplit(app.settings.replacements, "\n", -1);
    gboolean any = FALSE;
    for (int i = 0; lines[i]; i++) {
        char *from, *to;
        gboolean command;
        if (split_rule(lines[i], &from, &to, &command)) {
            rule_row(from, to, command);
            any = TRUE;
        }
    }
    if (!any)
        rule_row("", "", FALSE);
}

static char *read_rules(void) {
    g_autoptr(GString) rules = g_string_new(NULL);
    g_autoptr(GList) rows = gtk_container_get_children(GTK_CONTAINER(app.rules));
    for (GList *row = rows; row; row = row->next) {
        g_autoptr(GList) fields = gtk_container_get_children(GTK_CONTAINER(row->data));
        gboolean command = gtk_combo_box_get_active(GTK_COMBO_BOX(fields->data)) == 1;
        g_autofree char *from = g_strdup(gtk_entry_get_text(GTK_ENTRY(fields->next->data)));
        g_autofree char *to = g_strdup(gtk_entry_get_text(GTK_ENTRY(fields->next->next->data)));
        g_strstrip(from);
        g_strstrip(to);
        if (!*from && !*to)
            continue;
        if (!*from || strstr(from, "=>") || (command && !*to))
            return NULL;
        g_string_append_printf(rules, "%s%s %s %s", rules->len ? "\n" : "", from,
                               command ? "==>" : "=>", to);
    }
    return g_string_free(g_steal_pointer(&rules), FALSE);
}

static void save_settings(GtkWidget *w, void *user) {
    (void)w;
    (void)user;
    Settings next;
    settings_copy(&next, &app.settings);
    g_free(next.api_key);
    next.api_key = g_strdup(app.draft_key);
    g_free(next.language);
    next.language = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(app.language)));
    Provider p = provider_from_key(next.api_key);
    if (*next.api_key && !p) {
        settings_clear(&next);
        set_status("API 키 형식을 확인하세요 (sk-, sk_, gsk_)");
        return;
    }
    for (int i = 1; i < 4; i++)
        if (app.draft_models[i]) {
            g_free(next.models[i]);
            next.models[i] = g_strdup(app.draft_models[i]);
        }
    if (p) {
        const char *model = gtk_combo_box_get_active_id(GTK_COMBO_BOX(app.model));
        g_free(next.models[p]);
        next.models[p] = g_strdup(model ? model : "");
        if (!*next.models[p]) {
            settings_clear(&next);
            set_status("모델을 선택하세요");
            return;
        }
    }
    g_free(next.keyterms);
    g_autofree char *terms = view_text(app.terms);
    g_auto(GStrv) entries = g_strsplit(terms, "\n", -1);
    GString *normalized = g_string_new(NULL);
    guint count = 0;
    for (int i = 0; entries[i] && count < 100; i++) {
        char *term = g_strstrip(entries[i]);
        if (*term) {
            if (count++)
                g_string_append_c(normalized, '\n');
            g_string_append(normalized, term);
        }
    }
    next.keyterms = g_string_free(normalized, FALSE);
    g_free(next.replacements);
    next.replacements = read_rules();
    if (!next.replacements) {
        settings_clear(&next);
        set_status("왼쪽 표현과 명령어의 입력 내용을 확인하세요");
        return;
    }
    if (strchr(next.api_key, '\n') || strchr(next.api_key, '\r')) {
        settings_clear(&next);
        set_status("API 키에는 줄바꿈을 넣을 수 없습니다");
        return;
    }
    next.command_similarity = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app.similarity));
    next.auto_send = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.send));
    next.no_verbatim = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.no_verbatim));
    next.mute_during_recording = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.mute));
    next.sound_volume = lrint(gtk_range_get_value(GTK_RANGE(app.volume)));
    g_free(next.overlay_position);
    next.overlay_position = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(app.position)));
    g_free(next.shortcut);
    next.shortcut = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(app.shortcut_choice)));
    g_free(next.shortcuts);
    next.shortcuts = selected_recording_shortcuts(next.shortcut);
    gboolean rebind = g_strcmp0(next.shortcuts, app.settings.shortcuts) != 0 || !app.portal.shortcuts ||
                      g_strcmp0(next.shortcut, app.settings.shortcut) != 0;
    next.limit_minutes = atoi(gtk_combo_box_get_active_id(GTK_COMBO_BOX(app.limit)));
    next.retention_hours = atoi(gtk_combo_box_get_active_id(GTK_COMBO_BOX(app.retention)));
    g_autoptr(GError) error = NULL;
    if (!settings_save(&next, app.config_dir, &error)) {
        settings_clear(&next);
        set_status(error->message);
        return;
    }
    settings_clear(&app.settings);
    app.settings = next;
    if (app.live && app.live_partial) render_caption(app.caption);
    reset_key_field();
    update_submit_capture();
    prune_recordings(app.logs_dir, next.retention_hours);
    gboolean login_start = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(app.login_start));
    g_autoptr(GError) login_error = NULL;
    if (login_start != login_start_enabled() && !set_login_start(login_start, &login_error)) {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.login_start), login_start_enabled());
        g_autofree char *message =
            g_strdup_printf("로그인 시 자동 실행을 바꾸지 못했습니다: %s", login_error->message);
        set_status(message);
    } else
        set_status("설정 저장됨");
    if (rebind)
        bind_shortcuts(NULL, NULL);
    // macOS·Windows처럼 저장하면 창을 닫는다. 자동 실행 등록이 실패했으면 오류를 보이도록 남긴다.
    if (!login_error)
        gtk_widget_hide(app.window);
}
static void replacement_help(GtkWidget *w, void *user) {
    (void)w;
    (void)user;
    GtkWidget *dialog =
        gtk_message_dialog_new(GTK_WINDOW(app.window), GTK_DIALOG_MODAL, GTK_MESSAGE_INFO,
                               GTK_BUTTONS_CLOSE, "단어 및 치환 사용법");
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(dialog),
        "선호 단어 · 사람 이름이나 제품명을 한 줄에 하나씩 적으세요.\n"
        "인식 서비스에 힌트로 보내며 표기가 보장되지는 않습니다.\n"
        "\n"
        "치환 단어 · 문장 안에서도 왼쪽 단어를 오른쪽 표기로 바꿉니다.\n"
        "예를 들어 지보이스를 Givoice로 등록하면 지보이스 실행도 Givoice 실행으로 바뀝니다.\n"
        "대소문자를 구분하고 등록 순서대로 적용합니다. 오른쪽을 비우면 해당 단어를 지웁니다.\n"
        "\n"
        "명령어 치환 · 발화 전체를 비교합니다. 기본 100%는 정확히 일치해야 합니다.\n"
        "왼쪽에 클리어, clear를 쓰고 오른쪽에 /clear를 쓰세요.\n"
        "유사도를 낮추면 오타도 허용합니다. 한글은 자모로 비교합니다.\n"
        "왼쪽의 여러 표현은 쉼표로 구분합니다. 대소문자와 문장부호는 무시합니다.\n"
        "가장 비슷한 명령어를 적용하고 동점이면 먼저 등록한 것을 씁니다.\n"
        "\n오른쪽에 [enter], [tab], "
        "[esc], [backspace], [delete], 화살표, home/end, pageup/pagedown, f1~f12\n[ctrl+k], "
        "[cmd+k], [alt+tab], [ctrl+shift+p]\ncmd는 Linux에서 Ctrl로 동작합니다. 모르는 대괄호 "
        "내용은 글자로 남습니다.");
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}
static void discard_settings(GtkWidget *w, void *user) {
    (void)w;
    (void)user;
    reset_key_field();
    provider_changed();
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.language), app.settings.language);
    for (int i = 1; i < 4; i++) {
        g_free(app.draft_models[i]);
        app.draft_models[i] = g_strdup(app.settings.models[i]);
    }
    default_models(provider_from_key(app.settings.api_key));
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(app.terms)),
                             app.settings.keyterms, -1);
    load_rules();
    if (app.similarity) gtk_spin_button_set_value(GTK_SPIN_BUTTON(app.similarity), app.settings.command_similarity);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.send), app.settings.auto_send);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.no_verbatim), app.settings.no_verbatim);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.mute), app.settings.mute_during_recording);
    gtk_range_set_value(GTK_RANGE(app.volume), app.settings.sound_volume);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.login_start), login_start_enabled());
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.position), app.settings.overlay_position);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.shortcut_choice), app.settings.shortcut);
    restore_shortcut_checks();
    g_autofree char *limit = g_strdup_printf("%d", app.settings.limit_minutes),
                    *retention = g_strdup_printf("%d", app.settings.retention_hours);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.limit), limit);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.retention), retention);
    set_status("변경을 취소했습니다");
}
static void create_tray_icons(void) {
    const char *names[] = {"idle", "recording", "transcribing"};
    const guint8 colors[3][3] = {{14, 165, 233}, {232, 52, 52}, {240, 158, 32}};
    g_autofree char *dir = g_build_filename(g_get_user_cache_dir(), "givoice", NULL);
    g_mkdir_with_parents(dir, 0700);
    GInputStream *data =
        g_memory_input_stream_new_from_data(givoice_menu, sizeof(givoice_menu), NULL);
    GdkPixbuf *source = gdk_pixbuf_new_from_stream(data, NULL, NULL);
    g_object_unref(data);
    if (!source)
        return;
    // Use the original menu asset and Windows crop/tints, rather than a new icon.
    GdkPixbuf *cropped = gdk_pixbuf_new_subpixbuf(source, 5, 5, 54, 54);
    GdkPixbuf *icon = gdk_pixbuf_scale_simple(cropped, 64, 64, GDK_INTERP_BILINEAR);
    g_object_unref(cropped);
    g_object_unref(source);
    for (int i = 0; i < 3; i++) {
        app.tray_icons[i] = g_strdup_printf("%s/%s.png", dir, names[i]);
        GdkPixbuf *tinted = gdk_pixbuf_copy(icon);
        guchar *pixels = gdk_pixbuf_get_pixels(tinted);
        int stride = gdk_pixbuf_get_rowstride(tinted), channels = gdk_pixbuf_get_n_channels(tinted);
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++)
                for (int c = 0; c < 3; c++)
                    pixels[y * stride + x * channels + c] = colors[i][c];
        gdk_pixbuf_save(tinted, app.tray_icons[i], "png", NULL, NULL);
        g_object_unref(tinted);
    }
    g_object_unref(icon);
}
static gboolean signal_quit(void *user) {
    (void)user;
    g_application_quit(G_APPLICATION(app.application));
    return G_SOURCE_CONTINUE;
}
static GtkWidget *button(GtkWidget *box, const char *label, GCallback cb) {
    GtkWidget *w = gtk_button_new_with_label(label);
    gtk_box_pack_start(GTK_BOX(box), w, FALSE, FALSE, 0);
    g_signal_connect(w, "clicked", cb, NULL);
    return w;
}
static void key_text_changed(GtkTextBuffer *buffer, gpointer data) {
    (void)buffer;
    (void)data;
    if (app.rendering_key)
        return;
    app.key_masked = FALSE;
    g_free(app.draft_key);
    app.draft_key = view_text(app.key);
    g_strstrip(app.draft_key);
    provider_changed();
}
// The buffer only ever contains a saved mask or user-provided replacement text.
// Editing any part of the mask replaces it in full, even without selecting it first.
static void insert_key(GtkTextBuffer *buffer, GtkTextIter *where, gchar *text, gint length,
                       gpointer data) {
    (void)text;
    (void)length;
    (void)data;
    if (app.rendering_key || !app.key_masked)
        return;
    app.rendering_key = TRUE;
    gtk_text_buffer_set_text(buffer, "", 0);
    gtk_text_buffer_get_start_iter(buffer, where);
    app.rendering_key = FALSE;
}
static void delete_key(GtkTextBuffer *buffer, GtkTextIter *start, GtkTextIter *end, gpointer data) {
    (void)data;
    if (app.key_masked && !app.rendering_key)
        gtk_text_buffer_get_bounds(buffer, start, end);
}
static void add_key_field(GtkWidget *grid) {
    GtkWidget *label = gtk_label_new("API 키");
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), label, 0, 0, 1, 1);
    app.key = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(app.key), GTK_WRAP_CHAR);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(app.key), FALSE);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(app.key), 6);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(app.key), 6);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(app.key), 5);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(app.key), 5);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(scroll), "input-area");
    gtk_style_context_add_class(gtk_widget_get_style_context(app.key), "input-area");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scroll, -1, 88);
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_container_add(GTK_CONTAINER(scroll), app.key);
    gtk_grid_attach(GTK_GRID(grid), scroll, 1, 0, 1, 1);
    reset_key_field();
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(app.key));
    g_signal_connect(buffer, "insert-text", G_CALLBACK(insert_key), NULL);
    g_signal_connect(buffer, "delete-range", G_CALLBACK(delete_key), NULL);
    g_signal_connect(buffer, "changed", G_CALLBACK(key_text_changed), NULL);
}
static GtkWidget *text_view(GtkWidget *box, const char *label, const char *text, int height) {
    gtk_box_pack_start(GTK_BOX(box), gtk_label_new(label), FALSE, FALSE, 0);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL), *view = gtk_text_view_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(scroll), "input-area");
    gtk_style_context_add_class(gtk_widget_get_style_context(view), "input-area");
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 10);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 10);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 8);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view), 8);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), text, -1);
    gtk_widget_set_size_request(scroll, -1, height);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
    return view;
}
static GtkWidget *combo(GtkWidget *box, const char *label, const char **ids, const char **labels,
                        int n, int active) {
    gtk_box_pack_start(GTK_BOX(box), gtk_label_new(label), FALSE, FALSE, 0);
    GtkWidget *w = gtk_combo_box_text_new();
    for (int i = 0; i < n; i++)
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(w), ids[i], labels[i]);
    g_autofree char *id = g_strdup_printf("%d", active);
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(w), id);
    gtk_box_pack_start(GTK_BOX(box), w, FALSE, FALSE, 0);
    return w;
}
// 드래그 중에는 숫자만 바꾸고, 손을 떼거나 키보드로 옮긴 뒤 그 볼륨으로 들려준다.
static gboolean preview_start_sound(GtkWidget *scale, GdkEvent *event, void *user) {
    (void)user;
    if (event->type == GDK_KEY_RELEASE) {
        switch (event->key.keyval) {
        case GDK_KEY_Left: case GDK_KEY_Right: case GDK_KEY_Up: case GDK_KEY_Down:
        case GDK_KEY_Page_Up: case GDK_KEY_Page_Down: case GDK_KEY_Home: case GDK_KEY_End:
            break;
        default:
            return FALSE;
        }
    }
    sound_play(SOUND_START, lrint(gtk_range_get_value(GTK_RANGE(scale))), NULL, NULL);
    return FALSE;
}
static void form_row(GtkWidget *grid, int row, const char *label, GtkWidget *widget) {
    if (gtk_widget_get_parent(widget)) {
        g_object_ref(widget);
        gtk_container_remove(GTK_CONTAINER(gtk_widget_get_parent(widget)), widget);
    }
    GtkWidget *title = gtk_label_new(label);
    gtk_widget_set_halign(title, GTK_ALIGN_START);
    gtk_widget_set_valign(title, GTK_ALIGN_CENTER);
    gtk_grid_attach(GTK_GRID(grid), title, 0, row, 1, 1);
    gtk_widget_set_hexpand(widget, TRUE);
    gtk_grid_attach(GTK_GRID(grid), widget, 1, row, 1, 1);
    g_object_unref(widget);
}
static GtkWidget *detach(GtkWidget *widget) {
    g_object_ref(widget);
    gtk_container_remove(GTK_CONTAINER(gtk_widget_get_parent(widget)), widget);
    return widget;
}
// One settings tab: a scrollable column.
static GtkWidget *settings_page(GtkWidget *tabs, const char *title) {
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroll), page);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_container_set_border_width(GTK_CONTAINER(page), 12);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), scroll, gtk_label_new(title));
    return page;
}
static GtkWidget *form_grid(GtkWidget *page) {
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 16);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_box_pack_start(GTK_BOX(page), grid, FALSE, FALSE, 0);
    return grid;
}
static gboolean prune_tick(void *user) {
    (void)user;
    prune_recordings(app.logs_dir, app.settings.retention_hours);
    return G_SOURCE_CONTINUE;
}
static char *language_name(const char *code) {
    g_autoptr(JsonParser) parser = json_parser_new();
    if (json_parser_load_from_file(parser, "/usr/share/iso-codes/json/iso_639-2.json", NULL)) {
        JsonNode *root = json_parser_get_root(parser);
        JsonNode *entries = JSON_NODE_HOLDS_OBJECT(root)
                                ? json_object_get_member(json_node_get_object(root), "639-2")
                                : NULL;
        if (entries && JSON_NODE_HOLDS_ARRAY(entries)) {
            JsonArray *array = json_node_get_array(entries);
            for (guint i = 0; i < json_array_get_length(array); i++) {
                JsonObject *language = json_array_get_object_element(array, i);
                if (json_object_has_member(language, "alpha_2") &&
                    g_str_equal(json_object_get_string_member(language, "alpha_2"), code))
                    return g_strdup(
                        dgettext("iso_639-2", json_object_get_string_member(language, "name")));
            }
        }
    }
    return g_strdup(code);
}
static void build_settings_window(GtkApplication *application) {
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(
        css,
        "scrolledwindow.input-area { border: 1px solid alpha(@theme_fg_color, 0.28); "
        "border-radius: 5px; }"
        "textview.input-area, textview.input-area text { background-color: "
        "mix(@theme_base_color, @theme_fg_color, 0.06); color: @theme_text_color; }"
        "textview.input-area:focus { border-color: @theme_selected_bg_color; }"
        "notebook > header tab { padding: 6px 14px; margin-right: 6px; }",
        -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    app.window = gtk_application_window_new(application);
    gtk_window_set_title(GTK_WINDOW(app.window), "Givoice 설정");
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(app.window), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(app.window), 620, 620);
    g_signal_connect(app.window, "delete-event", G_CALLBACK(hide_window), NULL);
    g_signal_connect(app.window, "key-press-event", G_CALLBACK(key_press), NULL);
    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_container_set_border_width(GTK_CONTAINER(outer), 18);
    gtk_container_add(GTK_CONTAINER(app.window), outer);
    GtkWidget *title = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(title), "<big><b>Givoice</b></big>  ·  Ubuntu");
    gtk_box_pack_start(GTK_BOX(outer), title, FALSE, FALSE, 0);
    gtk_widget_set_no_show_all(title, TRUE);
    app.status = gtk_label_new("준비됨 — API 키를 설정하고 저장하세요");
    gtk_label_set_line_wrap(GTK_LABEL(app.status), TRUE);
    gtk_box_pack_start(GTK_BOX(outer), app.status, FALSE, FALSE, 0);
    GtkWidget *tabs = gtk_notebook_new();
    gtk_box_pack_start(GTK_BOX(outer), tabs, TRUE, TRUE, 0);
    GtkWidget *settings = settings_page(tabs, "API 키·모델");
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_box_pack_start(GTK_BOX(settings), grid, FALSE, FALSE, 0);
    add_key_field(grid);
    app.language = gtk_combo_box_text_new();
    bindtextdomain("iso_639-2", "/usr/share/locale");
    bind_textdomain_codeset("iso_639-2", "UTF-8");
    const char *language_codes =
        "af ar hy az be bs bg ca zh hr cs da nl en et fi fr gl de el he hi hu id it ja kn kk ko lv "
        "lt mk ms mr mi ne no fa pl pt ro ru sr sk sl es sw sv tl ta th tr uk ur vi cy";
    g_auto(GStrv) languages = g_strsplit(language_codes, " ", -1);
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app.language), "", "자동 감지");
    for (int i = 0; languages[i]; i++) {
        g_autofree char *name = language_name(languages[i]);
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app.language), languages[i], name);
    }
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.language), app.settings.language)) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app.language), app.settings.language,
                                  app.settings.language);
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.language), app.settings.language);
    }
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new("인식 언어"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), app.language, 1, 1, 1, 1);
    GtkWidget *links = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(settings), links, FALSE, FALSE, 0);
    const char *link_titles[] = {"ElevenLabs 키 ↗", "OpenAI 키 ↗", "Groq 키 ↗"},
               *link_urls[] = {"https://elevenlabs.io/app/developers/api-keys",
                               "https://platform.openai.com/api-keys",
                               "https://console.groq.com/keys"};
    for (int i = 0; i < 3; i++)
        gtk_box_pack_start(GTK_BOX(links),
                           gtk_link_button_new_with_label(link_urls[i], link_titles[i]), FALSE,
                           FALSE, 0);
    Provider p = provider_from_key(app.settings.api_key);
    GtkWidget *model_label = gtk_label_new("모델"),
              *model_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(model_label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), model_label, 0, 2, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), model_row, 1, 2, 1, 1);
    app.model = gtk_combo_box_text_new();
    gtk_widget_set_hexpand(app.model, TRUE);
    gtk_box_pack_start(GTK_BOX(model_row), app.model, TRUE, TRUE, 0);
    app.refresh = button(model_row, "새로고침", G_CALLBACK(refresh_clicked));
    app.model_changed_handler =
        g_signal_connect(app.model, "changed", G_CALLBACK(selected_model), NULL);
    app.model_provider = p;
    default_models(p);
    app.shortcut_choice = gtk_combo_box_text_new();
    for (guint i = 0; i < SHORTCUT_PRESET_COUNT; i++)
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app.shortcut_choice),
            shortcut_presets[i].trigger, shortcut_presets[i].label);
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.shortcut_choice), app.settings.shortcut)) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app.shortcut_choice), app.settings.shortcut,
                                  app.settings.shortcut);
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.shortcut_choice), app.settings.shortcut);
    }
    gtk_box_pack_start(GTK_BOX(settings),
                       gtk_label_new("녹음 단축키 (최종 키는 시스템 권한 창에서 변경)"), FALSE,
                       FALSE, 0);
    gtk_box_pack_start(GTK_BOX(settings), app.shortcut_choice, FALSE, FALSE, 0);
    button(settings, "키를 눌러 지정", G_CALLBACK(choose_shortcut));
    app.send = gtk_check_button_new_with_label("자동 붙여넣기 후 Enter 키 누르기");
    if (app.similarity) gtk_spin_button_set_value(GTK_SPIN_BUTTON(app.similarity), app.settings.command_similarity);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.send), app.settings.auto_send);
    gtk_box_pack_start(GTK_BOX(settings), app.send, FALSE, FALSE, 0);
    const char *limits[] = {"10", "20", "30", "60"},
               *limit_labels[] = {"10분", "20분", "30분", "60분"};
    app.limit =
        combo(settings, "최대 녹음 시간", limits, limit_labels, 4, app.settings.limit_minutes);
    const char *hours[] = {"1", "24", "168", "720"},
               *hour_labels[] = {"1시간", "1일", "7일", "30일"};
    app.retention =
        combo(settings, "녹음 보관 기간", hours, hour_labels, 4, app.settings.retention_hours);
    app.position = gtk_combo_box_text_new();
    for (guint i = 0; i < G_N_ELEMENTS(widget_positions); i++)
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(app.position), widget_positions[i].code,
                                  widget_positions[i].label);
    if (!gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.position), app.settings.overlay_position))
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(app.position), "bottom_center");
    gtk_box_pack_start(GTK_BOX(settings), gtk_label_new("녹음 위젯 위치"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(settings), app.position, FALSE, FALSE, 0);
    app.terms =
        text_view(settings, "인식 단어 (한 줄에 하나, 최대 100개)", app.settings.keyterms, 70);
    app.rules = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_tooltip_text(app.rules, "치환 단어는 문장 안에서도, 명령어 치환은 해당 말만 했을 때 적용합니다. 여러 명령어 표현은 쉼표로 구분하세요.");
    load_rules();
    app.no_verbatim = gtk_check_button_new_with_label("군더더기 말 제거 (ElevenLabs)");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.no_verbatim), app.settings.no_verbatim);
    gtk_box_pack_start(GTK_BOX(settings), app.no_verbatim, FALSE, FALSE, 0);
    app.mute = gtk_check_button_new_with_label("녹음 중 시스템 소리 음소거");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.mute), app.settings.mute_during_recording);
    gtk_box_pack_start(GTK_BOX(settings), app.mute, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(settings),
                       gtk_label_new("녹음 효과음 음량 (0: 끔, 100: 기본, 200: 최대)"), FALSE,
                       FALSE, 0);
    app.volume = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 200, 1);
    gtk_range_set_value(GTK_RANGE(app.volume), app.settings.sound_volume);
    gtk_scale_set_digits(GTK_SCALE(app.volume), 0);
    g_signal_connect(app.volume, "button-release-event", G_CALLBACK(preview_start_sound), NULL);
    g_signal_connect(app.volume, "key-release-event", G_CALLBACK(preview_start_sound), NULL);
    gtk_box_pack_start(GTK_BOX(settings), app.volume, FALSE, FALSE, 0);
    button(settings, "설정 저장", G_CALLBACK(save_settings));
    button(settings, "변경 취소", G_CALLBACK(discard_settings));
    GtkWidget *words_scroll = gtk_widget_get_parent(app.terms);
    detach(app.shortcut_choice);
    detach(app.limit);
    detach(app.retention);
    detach(app.position);
    detach(words_scroll);
    g_object_ref_sink(app.rules);
    detach(app.no_verbatim);
    detach(app.mute);
    detach(app.send);
    detach(app.volume);
    detach(grid);
    detach(links);
    GList *old = gtk_container_get_children(GTK_CONTAINER(settings));
    for (GList *node = old; node; node = node->next)
        gtk_widget_destroy(node->data);
    g_list_free(old);
    gtk_box_pack_start(GTK_BOX(settings), grid, FALSE, FALSE, 0);
    g_object_unref(grid);
    gtk_box_pack_start(GTK_BOX(settings), links, FALSE, FALSE, 0);
    g_object_unref(links);
    gtk_box_pack_start(GTK_BOX(settings), app.no_verbatim, FALSE, FALSE, 0);
    g_object_unref(app.no_verbatim);

    GtkWidget *integration = settings_page(tabs, "권한");
    GtkWidget *help = gtk_label_new(
        "자동 입력을 사용하려면 아래에서 키보드 권한을 허용하세요.\n"
        "권한 없이도 결과를 복사해 Ctrl+V로 입력할 수 있습니다.\n"
        "마이크는 시스템 소리 설정의 기본 입력 장치를 사용합니다.");
    gtk_label_set_line_wrap(GTK_LABEL(help), TRUE);
    gtk_label_set_xalign(GTK_LABEL(help), 0);
    gtk_box_pack_start(GTK_BOX(integration), help, FALSE, FALSE, 0);
    button(integration, "자동 붙여넣기 권한 허용", G_CALLBACK(enable_keyboard));

    GtkWidget *input = settings_page(tabs, "입력");
    GtkWidget *compact = form_grid(input);
    GtkWidget *shortcut_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start(GTK_BOX(shortcut_row), app.shortcut_choice, TRUE, TRUE, 0);
    g_object_unref(app.shortcut_choice);
    GtkWidget *more = gtk_menu_button_new();
    gtk_button_set_label(GTK_BUTTON(more), "추가");
    gtk_widget_set_tooltip_text(more, "여러 녹음 단축키를 동시에 사용합니다");
    GtkWidget *popover = gtk_popover_new(more);
    GtkWidget *choices = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_set_border_width(GTK_CONTAINER(choices), 10);
    for (guint i = 0; i < SHORTCUT_PRESET_COUNT; i++) {
        app.shortcut_checks[i] = gtk_check_button_new_with_label(shortcut_presets[i].label);
        gtk_box_pack_start(GTK_BOX(choices), app.shortcut_checks[i], FALSE, FALSE, 0);
    }
    restore_shortcut_checks();
    gtk_container_add(GTK_CONTAINER(popover), choices);
    gtk_widget_show_all(choices);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(more), popover);
    gtk_box_pack_start(GTK_BOX(shortcut_row), more, FALSE, FALSE, 0);
    button(shortcut_row, "키 지정", G_CALLBACK(choose_shortcut));
    g_object_ref_sink(shortcut_row);
    form_row(compact, 0, "녹음 단축키", shortcut_row);
    form_row(compact, 1, "녹음 시간 제한", app.limit);
    form_row(compact, 2, "녹음 위젯 위치", app.position);
    form_row(compact, 3, "녹음 효과음", app.volume);
    gtk_grid_attach(GTK_GRID(compact), app.mute, 1, 4, 1, 1);
    g_object_unref(app.mute);
    gtk_grid_attach(GTK_GRID(compact), app.send, 1, 5, 1, 1);
    g_object_unref(app.send);
    app.login_start = gtk_check_button_new_with_label("로그인 시 자동 실행");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app.login_start), login_start_enabled());
    gtk_grid_attach(GTK_GRID(compact), app.login_start, 1, 6, 1, 1);

    GtkWidget *live_input = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(live_input), "항상 버블로 표시");
    gtk_combo_box_set_active(GTK_COMBO_BOX(live_input), 0);
    gtk_widget_set_sensitive(live_input, FALSE);
    gtk_widget_set_hexpand(live_input, TRUE);
    GtkWidget *live_label = gtk_label_new("실시간 입력");
    gtk_widget_set_halign(live_label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(compact), live_label, 0, 7, 1, 1);
    gtk_grid_attach(GTK_GRID(compact), live_input, 1, 7, 1, 1);
    GtkWidget *live_help = gtk_label_new("Linux에서는 항상 버블로 표시하는 방식만 지원합니다.");
    gtk_label_set_line_wrap(GTK_LABEL(live_help), TRUE);
    gtk_label_set_xalign(GTK_LABEL(live_help), 0);
    gtk_grid_attach(GTK_GRID(compact), live_help, 1, 8, 1, 1);

    GtkWidget *words = settings_page(tabs, "단어·치환");
    GtkWidget *words_grid = form_grid(words);
    form_row(words_grid, 0, "선호 단어\n인식 힌트", words_scroll);
    form_row(words_grid, 1, "단어 및 명령어", app.rules);
    GtkWidget *help_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    button(help_row, "+ 추가", G_CALLBACK(add_rule));
    button(help_row, "사용법", G_CALLBACK(replacement_help));
    gtk_box_pack_start(GTK_BOX(help_row), gtk_label_new("명령어 유사도(%)"), FALSE, FALSE, 6);
    app.similarity = gtk_spin_button_new_with_range(1, 100, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(app.similarity), app.settings.command_similarity);
    gtk_box_pack_start(GTK_BOX(help_row), app.similarity, FALSE, FALSE, 0);
    gtk_grid_attach(GTK_GRID(words_grid), help_row, 1, 2, 1, 1);

    GtkWidget *report = settings_page(tabs, "오류 신고");
    GtkWidget *how = gtk_label_new(
        "문제 상황을 적어 support@gitools.net 으로 보내 주세요.\n"
        "필요하면 로그 폴더의 debug.log를 첨부하세요. 녹음 파일에는 목소리가 담겨 있습니다.");
    gtk_label_set_line_wrap(GTK_LABEL(how), TRUE);
    gtk_label_set_xalign(GTK_LABEL(how), 0);
    gtk_box_pack_start(GTK_BOX(report), how, FALSE, FALSE, 0);
    GtkWidget *mail = gtk_link_button_new_with_label(
        "mailto:support@gitools.net?subject=%5Bgivoice%20linux%5D%20report", "메일 작성");
    gtk_box_pack_start(GTK_BOX(report), mail, FALSE, FALSE, 0);
    button(report, "로그·녹음 폴더 열기", G_CALLBACK(open_logs));
    GtkWidget *keep = form_grid(report);
    form_row(keep, 0, "로그·녹음 보존", app.retention);

    // One pair of buttons for every tab.
    GtkWidget *save_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(save_row, GTK_ALIGN_END);
    // 버튼 순서는 Qt 대화상자처럼 데스크톱 관례를 따른다: KDE는 저장·취소, GNOME 등은 취소·저장.
    const char *desktop = g_getenv("XDG_CURRENT_DESKTOP");
    gboolean kde = desktop && strstr(desktop, "KDE");
    if (kde)
        button(save_row, "저장", G_CALLBACK(save_settings));
    GtkWidget *cancel = button(save_row, "취소", G_CALLBACK(close_settings));
    gtk_widget_set_tooltip_text(cancel, "저장하지 않은 변경을 버리고 설정 창을 닫습니다.");
    if (!kde)
        button(save_row, "저장", G_CALLBACK(save_settings));
    gtk_box_pack_start(GTK_BOX(outer), save_row, FALSE, FALSE, 0);
    GtkWidget *result_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(result_box), 12);
    gtk_notebook_append_page(GTK_NOTEBOOK(tabs), result_box, gtk_label_new("전사 결과"));
    app.result = text_view(result_box, "최근 전사 결과", "", 180);
    gtk_widget_set_sensitive(app.model, p != PROVIDER_NONE);
    gtk_widget_set_sensitive(app.refresh, p != PROVIDER_NONE);
    gtk_window_set_focus(GTK_WINDOW(app.window), cancel);
}
static void activate(GtkApplication *application, void *user) {
    (void)user;
    if (app.window) {
        show_window(NULL, NULL);
        return;
    }
    app.application = application;
    debug_log_init(app.logs_dir);
    debug_log("app start");
    build_settings_window(application);
    GtkWidget *menu = gtk_menu_new();
    app.menu_status = gtk_menu_item_new_with_label("준비됨");
    gtk_widget_set_sensitive(app.menu_status, FALSE);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), app.menu_status);
    app.menu_last = gtk_menu_item_new_with_label("");
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), app.menu_last);
    g_signal_connect(app.menu_last, "activate", G_CALLBACK(paste_last_result), NULL);
    update_last_result_item();
    const char *names[] = {"설정 / 결과",    "녹음 시작 / 종료", "취소",
                           "로그·녹음 폴더", "다시 시작",        "종료"};
    GCallback callbacks[] = {G_CALLBACK(show_window),   G_CALLBACK(toggle),
                             G_CALLBACK(cancel_action), G_CALLBACK(open_logs),
                             G_CALLBACK(restart),       G_CALLBACK(quit)};
    for (int i = 0; i < 6; i++) {
        GtkWidget *item = gtk_menu_item_new_with_label(names[i]);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        g_signal_connect(item, "activate", callbacks[i], NULL);
    }
    gtk_widget_show_all(menu);
    create_tray_icons();
    app.indicator = g_object_new(APP_INDICATOR_TYPE, "id", "givoice", "icon-name",
                                 "audio-input-microphone", "category", "ApplicationStatus", NULL);
    app_indicator_set_status(app.indicator, APP_INDICATOR_STATUS_ACTIVE);
    app_indicator_set_menu(app.indicator, GTK_MENU(menu));
#ifdef GIVOICE_UPDATER
    givoice_update_start();
#endif
    app.audio_loop = pa_glib_mainloop_new(NULL);
    output_init(&app.output, app.audio_loop);
    overlay_init(&app.overlay);
    g_autoptr(GError) error = NULL;
    if (!portal_init(&app.portal, shortcut, NULL, &error))
        set_status(error->message);
    app.portal.keycode_for_keysym = input_keycode;
    app.portal.trace = debug_log;
    app.portal.keyboard_closed = keyboard_closed;
    app.portal.shortcuts_closed = shortcuts_closed;
    app.portal.keyboard_token_path = portal_keyboard_token_path(app.config_dir);
    g_file_get_contents(app.portal.keyboard_token_path, &app.portal.keyboard_restore_token,
                        NULL, NULL);
    set_state(IDLE);
    gtk_widget_show_all(app.window);
    if (provider_from_key(app.settings.api_key) && !app.show_on_start)
        gtk_widget_hide(app.window);
    if (provider_from_key(app.settings.api_key))
        app.model_timer = g_timeout_add(100, refresh_models, NULL);
    g_application_hold(G_APPLICATION(application));
    g_unix_signal_add(SIGTERM, signal_quit, NULL);
    g_unix_signal_add(SIGINT, signal_quit, NULL);
    g_timeout_add_seconds(60, prune_tick, NULL);
    if (app.settings.shortcuts_enabled)
        bind_shortcuts(NULL, NULL);
    if (app.portal.keyboard_restore_token && *app.portal.keyboard_restore_token)
        portal_enable_keyboard(&app.portal, keyboard_done, NULL);
}
int main(int argc, char **argv) {
    if (gtools_atspi_runtime_revision() != 1 || gtools_atk_bridge_runtime_revision() != 1) {
        fputs("Givoice accessibility runtime mismatch\n", stderr);
        return 1;
    }
#ifdef GIVOICE_UPDATER
    if (argc == 2 && g_str_has_prefix(argv[1], "--update-probe="))
        return !g_str_equal(argv[1], "--update-probe=" GIVOICE_VERSION);
    if (argc == 1 || (argc == 2 && (g_str_equal(argv[1], "--settings") ||
                                    g_str_equal(argv[1], "--version"))) ||
        (argc == 3 && g_str_equal(argv[1], "--restart-delayed")))
        givoice_launch_update();
#endif
    // Handle discovery without starting GTK, recording, or permission portals.
    if (argc == 2 && g_str_equal(argv[1], "--config-path")) {
        g_autofree char *dir = g_build_filename(g_get_user_config_dir(), "givoice", NULL);
        g_autofree char *path = settings_path(dir);
        puts(path);
        return 0;
    }
    if (argc == 2 && (g_str_equal(argv[1], "--help") || g_str_equal(argv[1], "-h"))) {
        puts("Givoice voice input\n"
             "  --config-path  Print the active preferences path; no GUI is started\n"
             "  --settings     Open Settings\n"
             "  --version      Print version\n"
             "Offline settings guide: <install prefix>/share/doc/givoice/readme.txt\n"
             "Quit before editing preferences; relaunch afterward.");
        return 0;
    }
    if (argc == 2 && g_str_equal(argv[1], "--settings")) {
        app.show_on_start = TRUE;
        argc = 1;
    }
    if (argc == 3 && g_str_equal(argv[1], "--restart-delayed")) {
        pid_t old_pid = (pid_t)g_ascii_strtoll(argv[2], NULL, 10);
        if (old_pid > 0)
            for (int i = 0; i < 50 && kill(old_pid, 0) == 0; i++)
                g_usleep(100000);
        argc = 1;
    }
    if (argc == 2 && g_str_equal(argv[1], "--overlay"))
        return overlay_run();
    if (argc == 2 && g_str_equal(argv[1], "--version")) {
        puts("Givoice Linux " GIVOICE_VERSION);
        return 0;
    }
    signal(SIGPIPE, SIG_IGN);
    umask(0077);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    settings_init(&app.settings);
    app.config_dir = g_build_filename(g_get_user_config_dir(), "givoice", NULL);
    app.logs_dir = g_build_filename(g_get_user_data_dir(), "givoice", "logs", NULL);
    if (g_mkdir_with_parents(app.logs_dir, 0700) < 0) {
        fputs("Cannot create recordings directory\n", stderr);
        return 1;
    }
    g_autoptr(GError) error = NULL;
    if (!settings_load(&app.settings, app.config_dir, &error)) {
        g_printerr("Cannot load settings: %s\n", error->message);
        settings_clear(&app.settings);
        g_free(app.config_dir);
        g_free(app.logs_dir);
        curl_global_cleanup();
        return 1;
    }
    prune_recordings(app.logs_dir, app.settings.retention_hours);
    // 설치 위치가 바뀌어도 등록된 자동 실행 항목이 지금 실행본을 가리키게 한다.
    if (login_start_enabled() && !set_login_start(TRUE, &error)) {
        g_printerr("Cannot refresh login startup: %s\n", error->message);
        g_clear_error(&error);
    }
    GtkApplication *application =
        gtk_application_new("com.videostew.givoice", G_APPLICATION_DEFAULT_FLAGS);
    const GActionEntry actions[] = {
        {.name = "settings", .activate = application_action},
        {.name = "choose-shortcut", .activate = application_action},
        {.name = "enable-keyboard", .activate = application_action},
        {.name = "cancel", .activate = application_action},
    };
    g_action_map_add_action_entries(G_ACTION_MAP(application), actions, G_N_ELEMENTS(actions), NULL);
    g_signal_connect(application, "activate", G_CALLBACK(activate), NULL);
    int status = g_application_run(G_APPLICATION(application), argc, argv);
    app.closing = TRUE;
    if (app.state == RECORDING || app.state == CONNECTING)
        stop_recording(STOP_CANCEL);
    if (app.cancel)
        g_cancellable_cancel(app.cancel);
    if (app.models_cancel)
        g_cancellable_cancel(app.models_cancel);
    // 이미 떠 있는 앱에 요청만 넘긴 두 번째 실행은 창·트레이를 만들지 않았다.
    if (app.window)
        cancel_jobs();
    output_close(&app.output);
    overlay_close(&app.overlay);
    // Worker callbacks are no longer dispatched after shutdown. The process owns their lifetime.
    audio_clear();
    portal_clear(&app.portal);
    if (app.audio_loop)
        pa_glib_mainloop_free(app.audio_loop);
    g_object_unref(application);
    settings_clear(&app.settings);
    g_free(app.config_dir);
    g_free(app.logs_dir);
    g_clear_pointer(&app.upload, gv_stream_free);
    g_free(app.wav);
    g_free(app.last_result);
    g_free(app.draft_key);
    // libcurl may still be in use by a cancelled worker; process exit releases it.
    return status;
}
