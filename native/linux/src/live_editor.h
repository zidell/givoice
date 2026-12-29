#pragma once
#include <atspi/atspi.h>

// Use character offsets (not UTF-8 bytes). Keep no copy of surrounding text.
typedef struct {
    guint refs;
    AtspiAccessible *window, *field;
    gint start;
    const char *rejection;
    gboolean confirmed_only;
} LiveEditor;

static gboolean editor_can_revise(const LiveEditor *editor) {
    return editor && !editor->confirmed_only;
}

static void editor_free(LiveEditor *editor) {
    if (!editor || --editor->refs) return;
    g_object_unref(editor->window);
    g_object_unref(editor->field);
    g_free(editor);
}

static gboolean editor_state(AtspiAccessible *obj, AtspiStateType state) {
    AtspiStateSet *states = atspi_accessible_get_state_set(obj);
    gboolean result = states && atspi_state_set_contains(states, state);
    g_clear_object(&states);
    return result;
}

static LiveEditor *editor_find(AtspiAccessible *window, AtspiAccessible *node, int depth, gint64 until,
                               gboolean web) {
    if (depth > 32 || g_get_monotonic_time() >= until) return NULL;
    AtspiRole role = atspi_accessible_get_role(node, NULL);
    web |= role == ATSPI_ROLE_DOCUMENT_WEB || role == ATSPI_ROLE_DOCUMENT_FRAME;
    if (editor_state(node, ATSPI_STATE_FOCUSED) && editor_state(node, ATSPI_STATE_EDITABLE) &&
        role != ATSPI_ROLE_PASSWORD_TEXT) {
        AtspiText *text = atspi_accessible_get_text_iface(node);
        if (!text) return NULL;
        gint start = atspi_text_get_caret_offset(text, NULL);
        gint selections = atspi_text_get_n_selections(text, NULL);
        g_object_unref(text);
        if (start < 0 || selections != 0) return NULL;
        LiveEditor *editor = g_new0(LiveEditor, 1);
        // A readable initial caret does not imply stable selection offsets after a paste.
        AtspiEditableText *edit = atspi_accessible_get_editable_text_iface(node);
        gboolean revise = !web && edit && (role == ATSPI_ROLE_ENTRY || role == ATSPI_ROLE_TEXT) &&
                          editor_state(node, ATSPI_STATE_SINGLE_LINE);
        g_clear_object(&edit);
        *editor = (LiveEditor){1, g_object_ref(window), g_object_ref(node), start, NULL, !revise};
        return editor;
    }
    if (editor_state(node, ATSPI_STATE_MANAGES_DESCENDANTS)) return NULL;
    gint count = atspi_accessible_get_child_count(node, NULL);
    for (int i = 0; i < count && g_get_monotonic_time() < until; i++) {
        AtspiAccessible *child = atspi_accessible_get_child_at_index(node, i, NULL);
        if (!child) continue;
        LiveEditor *editor = editor_find(window, child, depth + 1, until, web);
        g_object_unref(child);
        if (editor) return editor;
    }
    return NULL;
}

static LiveEditor *editor_capture(void) {
    // atspi_init marks itself initialized even when the bus connection fails.
    // A subsequent desktop lookup in that state aborts the client.
    static int init = -1;
    if (init < 0) init = atspi_init();
    if (init > 1) return NULL;
    atspi_set_timeout(100, 100);
    AtspiAccessible *desktop = atspi_get_desktop(0);
    if (!desktop) return NULL;
    LiveEditor *editor = NULL;
    gint64 until = g_get_monotonic_time() + 150000;
    int apps = atspi_accessible_get_child_count(desktop, NULL);
    for (int i = 0; !editor && i < apps && g_get_monotonic_time() < until; i++) {
        AtspiAccessible *root = atspi_accessible_get_child_at_index(desktop, i, NULL);
        if (!root) continue;
        int count = atspi_accessible_get_child_count(root, NULL);
        for (int j = 0; !editor && j < count && g_get_monotonic_time() < until; j++) {
            AtspiAccessible *window = atspi_accessible_get_child_at_index(root, j, NULL);
            if (!window) continue;
            if (editor_state(window, ATSPI_STATE_ACTIVE)) editor = editor_find(window, window, 0, until, FALSE);
            g_object_unref(window);
        }
        g_object_unref(root);
    }
    g_object_unref(desktop);
    return editor;
}

// Validate immediately before Ctrl+V. Only select the range owned by this turn.
typedef enum { EDIT_VERIFY, EDIT_REPLACE, EDIT_APPEND } EditorAction;
static gboolean editor_prepare(LiveEditor *editor, const char *written, EditorAction action) {
    if (action == EDIT_REPLACE && !editor_can_revise(editor)) return FALSE;
    if (!editor) return TRUE;
    editor->rejection = "live check: inactive or non-editable field";
    atspi_accessible_clear_cache(editor->window);
    atspi_accessible_clear_cache(editor->field);
    if (!editor_state(editor->window, ATSPI_STATE_ACTIVE) ||
        !editor_state(editor->field, ATSPI_STATE_FOCUSED) ||
        !editor_state(editor->field, ATSPI_STATE_EDITABLE) ||
        atspi_accessible_get_role(editor->field, NULL) == ATSPI_ROLE_PASSWORD_TEXT) return FALSE;
    editor->rejection = "live check: text interface unavailable";
    AtspiText *text = atspi_accessible_get_text_iface(editor->field);
    if (!text) return FALSE;
    gint end = editor->start + g_utf8_strlen(written, -1);
    editor->rejection = "live check: caret or selection mismatch";
    gint caret = atspi_text_get_caret_offset(text, NULL);
    gboolean ok = caret >= 0 && atspi_text_get_n_selections(text, NULL) == 0;
    // A plain extension at the end doesn't depend on how the editor rendered earlier text.
    gboolean append = action == EDIT_APPEND && (editor->confirmed_only ||
                      (*written && caret > editor->start && caret == atspi_text_get_character_count(text, NULL)));
    ok = ok && (append || caret == end);
    if (ok && !append && *written) {
        g_autofree char *current = atspi_text_get_text(text, editor->start, end, NULL);
        editor->rejection = "live check: prior text mismatch";
        ok = !g_strcmp0(current, written);
        if (ok && action == EDIT_REPLACE) {
            editor->rejection = "live check: cannot select correction range";
            ok = atspi_text_add_selection(text, editor->start, end, NULL);
            AtspiRange *selection = ok ? atspi_text_get_selection(text, 0, NULL) : NULL;
            ok = selection && selection->start_offset == editor->start && selection->end_offset == end;
            g_free(selection);
        }
    }
    g_object_unref(text);
    if (ok) editor->rejection = NULL;
    return ok;
}
