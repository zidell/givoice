// Run only inside a private D-Bus session and Broadway display.
#include <gtk/gtk.h>
#include <glib-unix.h>
#include "../src/live_editor.h"
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>

static gboolean paste(gpointer entry) {
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), "사과는", -1);
    g_signal_emit_by_name(entry, "paste-clipboard");
    return G_SOURCE_REMOVE;
}
static void fixture(void) {
    alarm(12);
    gtk_init(NULL, NULL);
    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWidget *entry = gtk_entry_new();
    gtk_container_add(GTK_CONTAINER(window), entry);
    gtk_widget_show_all(window);
    gtk_widget_grab_focus(entry);
    gtk_entry_set_text(GTK_ENTRY(entry), "앞🍎뒤");
    gtk_editable_set_position(GTK_EDITABLE(entry), 2);
    GdkEvent *event = gdk_event_new(GDK_FOCUS_CHANGE);
    event->focus_change.window = g_object_ref(gtk_widget_get_window(window));
    event->focus_change.in = TRUE;
    gtk_widget_send_focus_change(window, event);
    gdk_event_free(event);
    g_unix_signal_add(SIGUSR1, paste, entry);
    gtk_main();
}

int main(void) {
    g_assert_cmpstr(g_getenv("GDK_BACKEND"), ==, "broadway");
    pid_t child = fork();
    g_assert_cmpint(child, >=, 0);
    if (!child) { fixture(); return 0; }
    LiveEditor *editor = NULL;
    for (int i = 0; i < 50 && !editor; i++) {
        g_usleep(50000);
        while (g_main_context_iteration(NULL, FALSE)) {}
        editor = editor_capture();
    }
    g_assert_nonnull(editor);
    g_assert_true(editor_can_revise(editor));
    LiveEditor *web = editor_find(editor->window, editor->field, 0, g_get_monotonic_time() + 150000, TRUE);
    g_assert_nonnull(web);
    g_assert_false(editor_can_revise(web));
    g_assert_cmpint(editor->start, ==, 2);
    AtspiEditableText *edit = atspi_accessible_get_editable_text_iface(editor->field);
    AtspiText *text = atspi_accessible_get_text_iface(editor->field);
    g_assert_true(atspi_editable_text_insert_text(edit, 2, "사과를", strlen("사과를"), NULL));
    g_assert_true(atspi_text_set_caret_offset(text, 5, NULL));
    g_assert_false(editor_prepare(editor, "사과", EDIT_APPEND));
    g_assert_true(editor_prepare(web, "사과", EDIT_APPEND));
    g_assert_false(editor_prepare(web, "사과를", EDIT_REPLACE));
    g_assert_false(editor_prepare(editor, "사과는", EDIT_REPLACE));
    g_assert_false(editor_prepare(editor, "사과", EDIT_REPLACE));
    g_assert_true(editor_prepare(editor, "사과를", EDIT_VERIFY));
    g_assert_cmpint(atspi_text_get_n_selections(text, NULL), ==, 0);
    g_assert_true(editor_prepare(editor, "사과를", EDIT_REPLACE));
    AtspiRange *range = atspi_text_get_selection(text, 0, NULL);
    g_assert_nonnull(range);
    g_assert_cmpint(range->start_offset, ==, 2);
    g_assert_cmpint(range->end_offset, ==, 5);
    g_assert_false(editor_prepare(web, "사과를", EDIT_APPEND));
    editor_free(web);
    g_assert_false(editor_prepare(editor, "사과를", EDIT_APPEND));
    g_assert_false(editor_prepare(editor, "사과를", EDIT_REPLACE));
    g_free(range);
    kill(child, SIGUSR1);
    for (int i = 0; i < 50 && !editor_prepare(editor, "사과는", EDIT_VERIFY); i++) g_usleep(10000);
    g_assert_true(editor_prepare(editor, "사과는", EDIT_VERIFY));
    g_autofree char *result = atspi_text_get_text(text, 0, -1, NULL);
    g_assert_cmpstr(result, ==, "앞🍎사과는뒤");
    g_assert_true(atspi_text_set_caret_offset(text, 6, NULL));
    g_assert_true(editor_prepare(editor, "사과는", EDIT_APPEND));
    g_assert_false(editor_prepare(editor, "사과는", EDIT_VERIFY));
    g_assert_false(editor_prepare(editor, "사과는", EDIT_REPLACE));
    g_object_unref(edit);
    g_object_unref(text);
    editor_free(editor);
    kill(child, SIGTERM);
    waitpid(child, NULL, 0);
    g_print("PASS: focused GTK editor, Unicode offsets, changed text, caret and selection guards\n");
}
