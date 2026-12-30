#include "overlay.h"
#include "widget_positions.h"
#include <gtk/gtk.h>
#include <glib-unix.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <pango/pangocairo.h>
static GtkWidget *window;
static guint animation_timer;
static char *title;
static double phase;
static double levels[5];
static gboolean recording, time_warning;
static char *last_position;
static double widget_scale = 1.0;
static gboolean minimal;
static char *live_text; // Caption beside the widget; NULL or empty draws none.
// Realtime words are shown inside the widget, which widens up to this around
// them on the widget's side of the screen: -1 left, 0 centre, 1 right.
static int caption_align;
// The widget only widens: reach_goal is how long the text has ever been and
// reach eases towards it. The scroll follows the end of the current text, held
// still through small revisions. caption_skip drops text that is long gone.
static double reach, reach_goal, follow, follow_goal;
static long caption_skip;
static char elapsed[16] = "00:00";
static const char *spinner_frames[] = {"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧"};
static void apply_scale(void);
static void reset_caption(void);
static int widget_width(void) { return minimal ? 69 : 260; }
static int widget_height(void) { return minimal ? 30 : 52; }
// The window always has room for the widened widget: a popup resized while
// hidden is mapped at its old position, which pushed the widget off the screen.
static int window_width(void) { return minimal ? 416 : 468; }
static int window_height(void) { return widget_height(); }
static int aligned(int width) { // Offset of something this wide inside the window.
    return (window_width() - width) * (caption_align + 1) / 2;
}
static int widget_pixels(double logical) {
    return (int)round(logical * widget_scale);
}
void overlay_init(Overlay *overlay) {
    overlay->executable = g_file_read_link("/proc/self/exe", NULL);
}
void overlay_update(Overlay *overlay, const char *position, const char *text, const double bands[5],
                    gboolean warning, const char *live) {
    if (!overlay->process && g_str_equal(position, "hidden"))
        return;
    if (!overlay->process) {
        GSubprocessLauncher *launcher = g_subprocess_launcher_new(
            G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
            G_SUBPROCESS_FLAGS_STDERR_SILENCE);
        // XWayland permits positioning an unfocused native popup on GNOME/Wayland.
        g_subprocess_launcher_setenv(launcher, "GDK_BACKEND", "x11", TRUE);
        overlay->process =
            g_subprocess_launcher_spawn(launcher, NULL, overlay->executable, "--overlay", NULL);
        g_object_unref(launcher);
        if (!overlay->process)
            return;
    }
    g_autofree char *spoken = g_strdup(live ? live : "");
    g_strdelimit(spoken, "\r\n\t", ' ');
    g_autofree char *line = g_strdup_printf("%s\t%.4f,%.4f,%.4f,%.4f,%.4f\t%d\t%s\t%s%s\n", position,
                                             bands[0], bands[1], bands[2], bands[3], bands[4], warning, text,
                                             live ? ">" : "", spoken);
    GOutputStream *stream = g_subprocess_get_stdin_pipe(overlay->process);
    g_autoptr(GError) error = NULL;
    if (!g_output_stream_write_all(stream, line, strlen(line), NULL, NULL, &error))
        g_clear_object(&overlay->process);
}
void overlay_close(Overlay *overlay) {
    if (overlay->process) {
        g_output_stream_close(g_subprocess_get_stdin_pipe(overlay->process), NULL, NULL);
        g_clear_object(&overlay->process);
    }
    g_clear_pointer(&overlay->executable, g_free);
}
static gboolean root_cardinals(const char *name, long *values, int count) {
    guchar *data = NULL;
    GdkAtom type;
    gint format = 0, length = 0;
    if (!gdk_property_get(gdk_get_default_root_window(), gdk_atom_intern_static_string(name),
                          gdk_atom_intern_static_string("CARDINAL"), 0, count * 4, FALSE, &type,
                          &format, &length, &data))
        return FALSE;
    // Xlib returns 32-bit X properties as C longs.
    gboolean valid = format == 32 && length >= (gint)(count * sizeof(long));
    if (valid)
        memcpy(values, data, count * sizeof(long));
    g_free(data);
    return valid;
}
// KWin publishes _NET_DESKTOP_GEOMETRY/_NET_WORKAREA in logical pixels, while
// a scaled XWayland (kwinrc [Xwayland] Scale) uses device pixels. GDK then
// clips the logical workarea to the device-pixel monitor, so on a 1.25x 4K
// display the widget is centred in a 3072x1728 corner of a 3840x2160 screen.
// Scale the published workarea into the root window's pixel space first.
static void monitor_area(GdkMonitor *monitor, GdkRectangle *area) {
    GdkRectangle geometry;
    gdk_monitor_get_geometry(monitor, &geometry);
    gdk_monitor_get_workarea(monitor, area);
    long desktop[2], work[4];
    GdkWindow *root = gdk_get_default_root_window();
    int root_width = gdk_window_get_width(root), root_height = gdk_window_get_height(root);
    if (!root_cardinals("_NET_DESKTOP_GEOMETRY", desktop, 2) || desktop[0] <= 0 ||
        desktop[1] <= 0 || (desktop[0] == root_width && desktop[1] == root_height))
        return;
    if (!root_cardinals("_NET_WORKAREA", work, 4)) {
        *area = geometry;
        return;
    }
    double sx = (double)root_width / desktop[0], sy = (double)root_height / desktop[1];
    GdkRectangle scaled = {(int)lround(work[0] * sx), (int)lround(work[1] * sy),
                           (int)lround(work[2] * sx), (int)lround(work[3] * sy)};
    if (!gdk_rectangle_intersect(&scaled, &geometry, area))
        *area = geometry;
}
static gboolean input(GIOChannel *channel, GIOCondition condition, void *user);
static gboolean drain_input(void *channel) {
    input(channel, G_IO_IN, NULL);
    return G_SOURCE_REMOVE;
}
static gboolean input(GIOChannel *channel, GIOCondition condition, void *user) {
    (void)user;
    if (condition & (G_IO_HUP | G_IO_ERR)) {
        gtk_main_quit();
        return G_SOURCE_REMOVE;
    }
    char *line = NULL;
    gsize length;
    GIOStatus status = g_io_channel_read_line(channel, &line, &length, NULL, NULL);
    if (status != G_IO_STATUS_NORMAL) {
        g_free(line);
        if (status == G_IO_STATUS_EOF || status == G_IO_STATUS_ERROR) {
            gtk_main_quit();
            return G_SOURCE_REMOVE;
        }
        return G_SOURCE_CONTINUE;
    }
    if (g_io_channel_get_buffer_condition(channel) & G_IO_IN)
        g_idle_add(drain_input, channel);
    g_auto(GStrv) parts = g_strsplit(line, "\t", 5);
    g_free(line);
    if (!parts[0] || !parts[1] || !parts[2] || !parts[3] || !parts[4])
        return G_SOURCE_CONTINUE;
    g_strchomp(parts[4]);
    if (g_str_equal(parts[0], "hidden")) {
        gtk_widget_hide(window);
        return G_SOURCE_CONTINUE;
    }
    g_free(title);
    title = g_strdup(parts[3]);
    time_warning = atoi(parts[2]) != 0;
    g_auto(GStrv) values = g_strsplit(parts[1], ",", 5);
    memset(levels, 0, sizeof(levels));
    for (int i = 0; i < 5 && values[i]; i++)
        levels[i] = CLAMP(g_ascii_strtod(values[i], NULL), 0, 1);
    gboolean was_recording = recording;
    recording = g_str_has_prefix(title, "녹음 중");
    if ((recording && !was_recording) || g_str_has_prefix(title, "마이크 연결"))
        g_strlcpy(elapsed, "00:00", sizeof(elapsed));
    const char *clock = strchr(title, '(');
    unsigned minutes, seconds;
    if (recording && clock && sscanf(clock + 1, "%u:%u", &minutes, &seconds) == 2)
        g_snprintf(elapsed, sizeof(elapsed), "%02u:%02u", minutes, seconds);
    gboolean next_minimal = widget_minimal(parts[0]);
    gboolean next_live = parts[4][0] == '>';
    gboolean resized = minimal != next_minimal;
    const char *side = widget_direction(parts[0]);
    caption_align = strstr(side, "left") ? -1 : strstr(side, "right") ? 1 : 0;
    gboolean fresh = !next_live || g_str_has_prefix(title, "마이크 연결") || (recording && !was_recording);
    if (fresh)
        reset_caption();
    // A momentary blank while listening must not shrink the widget back.
    if (fresh || !recording || parts[4][1]) {
        g_free(live_text);
        live_text = next_live ? g_strdup(parts[4] + 1) : NULL;
    }
    if (resized) {
        minimal = next_minimal;
        apply_scale();
        g_clear_pointer(&last_position, g_free);
    }
    if (!recording)
        memset(levels, 0, sizeof(levels));
    gtk_widget_queue_draw(window);
    gboolean reposition = !gtk_widget_get_visible(window) || g_strcmp0(last_position, parts[0]);
    g_free(last_position);
    last_position = g_strdup(parts[0]);
    if (!reposition)
        return G_SOURCE_CONTINUE;
    GdkDisplay *display = gdk_display_get_default();
    GdkSeat *seat = gdk_display_get_default_seat(display);
    gint x = 0, y = 0;
    gdk_device_get_position(gdk_seat_get_pointer(seat), NULL, &x, &y);
    GdkMonitor *monitor = gdk_display_get_monitor_at_point(display, x, y);
    GdkRectangle area;
    monitor_area(monitor, &area);
    int width = widget_pixels(widget_width()), height = widget_pixels(widget_height());
    int margin = widget_pixels(minimal ? 8 : 40);
    const char *direction = widget_direction(parts[0]);
    x = area.x + (area.width - width) / 2;
    y = area.y + area.height - height - margin;
    if (strstr(direction, "left")) x = area.x + margin;
    else if (strstr(direction, "right")) x = area.x + area.width - width - margin;
    if (g_str_has_prefix(direction, "top")) y = area.y + margin;
    else if (g_str_equal(direction, "center")) y = area.y + (area.height - height) / 2;
    // The widget stays where it is inside the wider window.
    x -= widget_pixels(aligned(widget_width()));
    gtk_window_move(GTK_WINDOW(window), x, y);
    gtk_widget_show_all(window);
    cairo_region_t *empty = cairo_region_create();
    gdk_window_input_shape_combine_region(gtk_widget_get_window(window), empty, 0, 0);
    cairo_region_destroy(empty);
    return G_SOURCE_CONTINUE;
}
// Geometry, colours, and waveform are ported from native/windows/src/overlay.rs
// and native/macos/Sources/Givoice/RecordingOverlay.swift.
static void pill(cairo_t *cr, double x, double y, double width, double height) {
    double radius = MIN(width, height) / 2;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + width - radius, y + radius, radius, -G_PI / 2, 0);
    cairo_arc(cr, x + width - radius, y + height - radius, radius, 0, G_PI / 2);
    cairo_arc(cr, x + radius, y + height - radius, radius, G_PI / 2, G_PI);
    cairo_arc(cr, x + radius, y + radius, radius, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
}
static void draw_text(cairo_t *cr, const char *text, int x, int y, double red, double green,
                      double blue) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_resolution(pango_layout_get_context(layout), 96.0);
    PangoFontDescription *font = pango_font_description_from_string("Sans 10.5");
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, text, -1);
    if (recording && g_str_has_prefix(text, "녹음 중 ")) {
        const char *time = strchr(text, '(');
        if (time) {
            PangoAttrList *attributes = pango_attr_list_new();
            PangoAttribute *color = pango_attr_foreground_new(time_warning ? 0xffff : 0x8d8d,
                                                              time_warning ? 0x5959 : 0x8d8d,
                                                              time_warning ? 0x5959 : 0x8d8d);
            color->start_index = time - text;
            color->end_index = strlen(text);
            pango_attr_list_insert(attributes, color);
            pango_layout_set_attributes(layout, attributes);
            pango_attr_list_unref(attributes);
        }
    }
    pango_layout_set_width(layout, 165 * PANGO_SCALE);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    cairo_set_source_rgb(cr, red, green, blue);
    PangoRectangle ink;
    pango_layout_get_pixel_extents(layout, &ink, NULL);
    // Center visible glyphs rather than a font-dependent line box.
    cairo_move_to(cr, x, y - ink.y - ink.height / 2.0);
    pango_cairo_show_layout(cr, layout);
    pango_font_description_free(font);
    g_object_unref(layout);
}
static void reset_caption(void) {
    reach = reach_goal = follow = follow_goal = 0;
    caption_skip = 0;
}
static int text_width(PangoLayout *layout, const char *value, int bytes) {
    pango_layout_set_text(layout, value, bytes);
    PangoRectangle extent;
    pango_layout_get_pixel_extents(layout, NULL, &extent);
    return extent.width;
}
// The widget with one line of words in it, lead pixels from its left edge and
// tail pixels from its right. It grows with the speech, then old words slide
// out to the left. Returns the widget's left edge and width.
static void draw_words(cairo_t *cr, double lead, double tail, double *left, double *wide) {
    g_autofree char *words = g_strdup(live_text);
    char *unsure = strchr(words, '\x1f');
    if (unsure)
        memmove(unsure, unsure + 1, strlen(unsure));
    long length = g_utf8_strlen(words, -1);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    pango_cairo_context_set_resolution(pango_layout_get_context(layout), 96.0);
    PangoFontDescription *font = pango_font_description_from_string("Sans 10.5");
    pango_layout_set_font_description(layout, font);
    pango_layout_set_single_paragraph_mode(layout, TRUE);
    if (caption_skip > length)
        reset_caption();
    const char *start = g_utf8_offset_to_pointer(words, caption_skip);
    if (length - caption_skip > 160) {
        const char *next = g_utf8_offset_to_pointer(words, length - 80);
        double removed = text_width(layout, start, next - start);
        reach = MAX(0, reach - removed);
        reach_goal = MAX(0, reach_goal - removed);
        follow = MAX(0, follow - removed);
        follow_goal = MAX(0, follow_goal - removed);
        caption_skip = length - 80;
        start = next;
    }
    double length_now = text_width(layout, start, -1);
    // Reserve about three Hangul glyphs as soon as any bar rises by a pixel.
    // Anchor the gap to the measured end so sustained sound cannot scroll forever.
    double gap = 40;
    double target = length_now;
    for (int i = 0; recording && i < 5; i++)
        if (levels[i] * 24 >= 1)
            target = length_now + gap;
    reach_goal = MAX(reach_goal, target);
    reach += (reach_goal - reach) * 0.15;
    // A much shorter revision comes back into view instead of staying scrolled away.
    follow_goal = MAX(target, MIN(follow_goal, length_now + gap));
    follow += (follow_goal - follow) * 0.15;
    if (!recording) // The finished text appears at its end without sliding there.
        follow = follow_goal = length_now;
    double inner = window_width() - lead - tail;
    double width = MAX(widget_width(), lead + MIN(inner, reach) + tail);
    double room = width - lead - tail;
    double scroll = MAX(0, follow - room);
    double x = (window_width() - width) * (caption_align + 1) / 2;
    int height = widget_height();
    cairo_set_source_rgba(cr, 0.1, 0.1, 0.1, 0.9);
    pill(cr, x, 0, width, height);
    cairo_fill(cr);
    // Center a reference glyph on the dot's line, so changing words never shift.
    PangoRectangle ink_box;
    PangoLayout *reference = pango_layout_copy(layout);
    pango_layout_set_text(reference, "가", -1);
    pango_layout_get_pixel_extents(reference, &ink_box, NULL);
    g_object_unref(reference);
    double middle = minimal ? 15 : 25;
    cairo_save(cr);
    cairo_rectangle(cr, x + lead, 0, room, height);
    cairo_clip(cr);
    // Plain clip: a gradient source renders unevenly on the XWayland window.
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_move_to(cr, x + lead - scroll, middle - ink_box.y - ink_box.height / 2.0);
    if (unsure) { // Underlined until the service settles these words.
        PangoAttrList *marks = pango_attr_list_new();
        PangoAttribute *line = pango_attr_underline_new(PANGO_UNDERLINE_SINGLE);
        line->start_index = MAX(0, unsure - start);
        pango_attr_list_insert(marks, line);
        pango_layout_set_attributes(layout, marks);
        pango_attr_list_unref(marks);
    }
    pango_cairo_show_layout(cr, layout);
    cairo_restore(cr);
    pango_font_description_free(font);
    g_object_unref(layout);
    *left = x;
    *wide = width;
}
// Recording level while listening, a breathing dot while the result is made.
static void draw_minimal_dot(cairo_t *cr, double x, double y) {
    if (recording) {
        double level = 0;
        for (int i = 0; i < 5; i++) level = MAX(level, levels[i]);
        cairo_set_source_rgb(cr, 1, 0.28, 0.28);
        cairo_arc(cr, x, y, 3 + CLAMP(level, 0, 1) * 3, 0, 2 * G_PI);
    } else {
        double alpha = 0.3 + 0.6 * (0.5 + 0.5 * cos(phase * G_PI / 4));
        cairo_set_source_rgba(cr, 1, 1, 1, alpha);
        cairo_arc(cr, x, y, 4, 0, 2 * G_PI);
    }
    cairo_fill(cr);
}
static void draw_bars(cairo_t *cr, double x) {
    cairo_set_source_rgb(cr, 1, recording ? 0.28 : 1, recording ? 0.28 : 1);
    for (int i = 0; i < 5; i++) {
        double height = 4 + levels[i] * 24;
        pill(cr, x + i * 7, (52 - height) / 2, 3, height);
        cairo_fill(cr);
    }
}
// The dot or spinner on the left of the normal widget.
static void draw_mark(cairo_t *cr, double x) {
    if (recording) {
        cairo_set_source_rgb(cr, 1, 0.28, 0.28);
        cairo_arc(cr, x + 25, 25, 6, 0, 2 * G_PI);
        cairo_fill(cr);
    } else if (title && g_str_has_prefix(title, "변환")) {
        draw_text(cr, spinner_frames[((int)phase) % 8], x + 18, 26, 0.69, 0.69, 0.69);
    }
}
static gboolean draw(GtkWidget *widget, cairo_t *cr, void *user) {
    (void)widget;
    (void)user;
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, widget_scale, widget_scale);
    if (live_text && *live_text) { // Words take the place of the clock or title.
        double x, width;
        if (minimal) {
            draw_words(cr, 25, 12, &x, &width);
            draw_minimal_dot(cr, x + 14, 15);
        } else {
            draw_words(cr, 40, 62, &x, &width);
            draw_mark(cr, x);
            draw_bars(cr, x + width - 50);
        }
        return TRUE;
    }
    reset_caption();
    // Everything below draws the widget in its own coordinates.
    cairo_translate(cr, aligned(widget_width()), 0);
    cairo_set_source_rgba(cr, 0.1, 0.1, 0.1, 0.9);
    pill(cr, 0, 0, widget_width(), widget_height());
    cairo_fill(cr);
    if (minimal) {
        draw_minimal_dot(cr, 14, 15);
        draw_text(cr, elapsed, 25, 15, 1, time_warning ? 0.35 : 1, time_warning ? 0.35 : 1);
        return TRUE;
    }
    draw_mark(cr, 0);
    draw_text(cr, title ? title : "",
              recording || (title && g_str_has_prefix(title, "변환")) ? 40 : 20, 26, 1, 1, 1);
    draw_bars(cr, 210);
    return TRUE;
}
static gboolean tick(void *user) {
    (void)user;
    phase += 0.128;
    if (gtk_widget_get_visible(window))
        gtk_widget_queue_draw(window);
    return G_SOURCE_CONTINUE;
}
static void start_animation(GtkWidget *widget, void *user) {
    (void)widget;
    (void)user;
    if (!animation_timer)
        animation_timer = g_timeout_add(16, tick, NULL);
}
static void stop_animation(GtkWidget *widget, void *user) {
    (void)widget;
    (void)user;
    if (animation_timer) {
        g_source_remove(animation_timer);
        animation_timer = 0;
    }
}
static void session_xauthority(void) {
    // GUI launchers normally inherit this. Source/dev shells may retain an old
    // XAUTHORITY after GNOME restarts; use the current local Mutter session.
    const char *authority = g_getenv("XAUTHORITY");
    if (authority && g_file_test(authority, G_FILE_TEST_IS_REGULAR))
        return;
    const char *display = g_getenv("DISPLAY");
    if (!display || display[0] != ':')
        return;
    g_autoptr(GDir) directory = g_dir_open(g_get_user_runtime_dir(), 0, NULL);
    if (!directory)
        return;
    const char *name;
    while ((name = g_dir_read_name(directory)))
        if (g_str_has_prefix(name, ".mutter-Xwaylandauth.")) {
            g_autofree char *path = g_build_filename(g_get_user_runtime_dir(), name, NULL);
            g_setenv("XAUTHORITY", path, TRUE);
            break;
        }
}
static GtkWidget *canvas;
// GTK scales X11 backing buffers for integer GDK_SCALE. Fractional KDE
// scaling is exposed as font DPI (XSETTINGS Xft/DPI) instead; scale the whole
// drawing with it. Enlarge the widget by another 20% only on KDE.
static void apply_scale(void) {
    double dpi = gdk_screen_get_resolution(gdk_screen_get_default());
    const char *desktop = g_getenv("XDG_CURRENT_DESKTOP");
    g_auto(GStrv) desktops = g_strsplit(desktop ? desktop : "", ":", -1);
    gboolean kde = FALSE;
    for (int i = 0; desktops[i]; i++)
        kde |= g_ascii_strcasecmp(desktops[i], "KDE") == 0;
    widget_scale = (kde ? 1.2 : 1.0) * (dpi > 0 ? CLAMP(dpi / 96.0, 1.0, 4.0) : 1.0);
    gtk_widget_set_size_request(canvas, widget_pixels(window_width()), widget_pixels(window_height()));
    gtk_window_set_default_size(GTK_WINDOW(window), widget_pixels(window_width()), widget_pixels(window_height()));
    gtk_window_resize(GTK_WINDOW(window), widget_pixels(window_width()), widget_pixels(window_height()));
}
static void resolution_changed(G_GNUC_UNUSED GdkScreen *screen, G_GNUC_UNUSED GParamSpec *pspec,
                               G_GNUC_UNUSED void *user) {
    apply_scale();
    // Recompute the position for the new size on the next update.
    g_clear_pointer(&last_position, g_free);
    gtk_widget_queue_draw(window);
}
int overlay_run(void) {
    session_xauthority();
    if (!gtk_init_check(NULL, NULL))
        return 1;
    window = gtk_window_new(GTK_WINDOW_POPUP);
    gtk_window_set_title(GTK_WINDOW(window), "Givoice widget");
    canvas = gtk_drawing_area_new();
    gtk_container_add(GTK_CONTAINER(window), canvas);
    apply_scale();
    // The overlay outlives display changes; follow OS scale changes live.
    g_signal_connect(gdk_screen_get_default(), "notify::resolution", G_CALLBACK(resolution_changed), NULL);
    gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
    gtk_window_set_accept_focus(GTK_WINDOW(window), FALSE);
    gtk_window_set_focus_on_map(GTK_WINDOW(window), FALSE);
    gtk_window_set_keep_above(GTK_WINDOW(window), TRUE);
    gtk_widget_set_app_paintable(window, TRUE);
    GdkVisual *visual = gdk_screen_get_rgba_visual(gtk_widget_get_screen(window));
    if (visual)
        gtk_widget_set_visual(window, visual);
    g_signal_connect(window, "draw", G_CALLBACK(draw), NULL);
    g_signal_connect(window, "show", G_CALLBACK(start_animation), NULL);
    g_signal_connect(window, "hide", G_CALLBACK(stop_animation), NULL);
    GIOChannel *channel = g_io_channel_unix_new(STDIN_FILENO);
    g_io_channel_set_close_on_unref(channel, FALSE);
    g_io_add_watch(channel, G_IO_IN | G_IO_HUP | G_IO_ERR, input, NULL);
    gtk_main();
    stop_animation(window, NULL);
    g_io_channel_unref(channel);
    g_free(title);
    g_free(live_text);
    g_free(last_position);
    return 0;
}
