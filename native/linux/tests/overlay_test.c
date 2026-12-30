#include "../src/overlay.c"
static void assert_text_centered(cairo_surface_t *surface) {
    cairo_surface_flush(surface);
    guchar *pixels = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    int top = 52, bottom = -1;
    for (int y = 0; y < 52; y++)
        for (int x = 40; x < 205; x++) {
            guchar *pixel = pixels + y * stride + x * 4;
            if (pixel[0] > 200 && pixel[1] > 200 && pixel[2] > 200) {
                top = MIN(top, y);
                bottom = MAX(bottom, y);
            }
        }
    g_assert_cmpint(bottom, >, top);
    g_assert_cmpfloat(fabs((top + bottom + 1) / 2.0 - 26), <=, 1);
}
int main(int argc, char **argv) {
    caption_align = -1; // The widget is drawn at the left of its wider window.
    title = g_strdup("녹음 중 (00:12)");
    recording = TRUE;
    for (int i = 0; i < 5; i++)
        levels[i] = 0.5;
    phase = 0;
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 260, 52);
    cairo_t *cr = cairo_create(surface);
    draw(NULL, cr, NULL);
    assert_text_centered(surface);
    // Recording bars depend only on their frequency band, never animation phase.
    cairo_surface_flush(surface);
    int bytes = cairo_image_surface_get_stride(surface) * 52;
    guchar *before = g_memdup2(cairo_image_surface_get_data(surface), bytes);
    phase = 9;
    draw(NULL, cr, NULL);
    cairo_surface_flush(surface);
    g_assert_cmpmem(before, bytes, cairo_image_surface_get_data(surface), bytes);
    g_free(before);

    cairo_surface_flush(surface);
    guchar *data = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    g_assert_cmpint(data[3], ==, 0);
    g_assert_cmpint(data[26 * stride + 130 * 4 + 3], >, 200);
    for (int i = 0; i < 5; i++) {
        int bar = 26 * stride + (211 + i * 7) * 4;
        g_assert_cmpint(data[bar + 2], >, 200);
        g_assert_cmpint(data[26 * stride + (215 + i * 7) * 4 + 2], <, 60);
    }
    if (argc >= 2)
        g_assert_cmpint(cairo_surface_write_to_png(surface, argv[1]), ==, CAIRO_STATUS_SUCCESS);
    g_free(title);
    title = g_strdup("변환 중...");
    recording = FALSE;
    draw(NULL, cr, NULL);
    assert_text_centered(surface);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    g_free(title);
    title = g_strdup("녹음 중 (00:12)");
    recording = TRUE;
    widget_scale = 1.4;
    g_assert_cmpint(widget_pixels(260), ==, 364);
    g_assert_cmpint(widget_pixels(52), ==, 73);
    surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 364, 73);
    cr = cairo_create(surface);
    draw(NULL, cr, NULL);
    cairo_surface_flush(surface);
    data = cairo_image_surface_get_data(surface);
    stride = cairo_image_surface_get_stride(surface);
    g_assert_cmpint(data[3], ==, 0);
    g_assert_cmpint(data[36 * stride + 355 * 4 + 3], >, 200);
    g_assert_cmpint(data[36 * stride + 296 * 4 + 2], >, 200);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    g_free(title);
    title = NULL;
    widget_scale = 1;
    minimal = TRUE;
    g_strlcpy(elapsed, "00:12", sizeof(elapsed));
    memset(levels, 0, sizeof(levels));
    levels[4] = 1;
    surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, widget_width(), widget_height());
    cr = cairo_create(surface);
    draw(NULL, cr, NULL);
    cairo_surface_flush(surface);
    data = cairo_image_surface_get_data(surface);
    stride = cairo_image_surface_get_stride(surface);
    g_assert_cmpint(widget_width(), ==, 69);
    g_assert_cmpint(widget_height(), ==, 30);
    g_assert_cmpint(data[3], ==, 0);
    g_assert_cmpint(data[15 * stride + 14 * 4 + 2], >, 200);
    g_assert_cmpint(data[10 * stride + 14 * 4 + 2], >, 200); // Smaller 12px maximum dot.
    g_assert_cmpint(data[8 * stride + 14 * 4 + 2], <, 60); // Do not exceed the new maximum.
    memset(levels, 0, sizeof(levels));
    draw(NULL, cr, NULL);
    cairo_surface_flush(surface);
    g_assert_cmpint(data[15 * stride + 14 * 4 + 2], >, 200); // Quiet input stays visible.
    g_assert_cmpint(data[10 * stride + 14 * 4 + 2], <, 60); // Quiet input shrinks the dot.
    levels[4] = 1; // Restore the loud preview; any band can drive the dot.
    draw(NULL, cr, NULL);
    if (argc == 3)
        g_assert_cmpint(cairo_surface_write_to_png(surface, argv[2]), ==, CAIRO_STATUS_SUCCESS);
    title = g_strdup("변환 중...");
    recording = FALSE;
    memset(levels, 0, sizeof(levels));
    phase = 0;
    draw(NULL, cr, NULL);
    cairo_surface_flush(surface);
    g_assert_cmpint(data[15 * stride + 14 * 4], >, 200); // White, not red.
    g_assert_cmpint(data[15 * stride + 14 * 4 + 2], >, 200);
    bytes = cairo_image_surface_get_stride(surface) * widget_height();
    before = g_memdup2(cairo_image_surface_get_data(surface), bytes);
    phase = 4; // Dim opacity, never fully hidden.
    draw(NULL, cr, NULL);
    cairo_surface_flush(surface);
    g_assert_true(memcmp(before, cairo_image_surface_get_data(surface), bytes) != 0);
    g_assert_cmpint(data[15 * stride + 14 * 4 + 2], >, 60);
    g_assert_cmpint(data[15 * stride + 14 * 4 + 2], <, 150);
    g_free(before);
    phase = 2;
    draw(NULL, cr, NULL);
    cairo_surface_flush(surface);
    g_assert_cmpint(data[15 * stride + 14 * 4 + 2], >, 150);
    g_assert_cmpint(data[15 * stride + 14 * 4 + 2], <, 220);
    // Pasting and microphone setup must retain the white dot between turns.
    const char *pending_titles[] = {"입력 중...", "마이크 연결 중", "다음 녹음 준비 중..."};
    for (unsigned i = 0; i < G_N_ELEMENTS(pending_titles); i++) {
        g_free(title);
        title = g_strdup(pending_titles[i]);
        phase = 4;
        draw(NULL, cr, NULL);
        cairo_surface_flush(surface);
        g_assert_cmpint(data[15 * stride + 14 * 4 + 2], >, 60);
    }
    phase = 0;
    draw(NULL, cr, NULL);
    if (argc == 3) {
        g_autofree char *processing = g_strconcat(argv[2], ".processing.png", NULL);
        g_assert_cmpint(cairo_surface_write_to_png(surface, processing), ==, CAIRO_STATUS_SUCCESS);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    // Live captions widen both widgets. The minimal clock stays beside them.
    g_free(title);
    title = g_strdup("녹음 중 (00:12)");
    recording = TRUE;
    widget_scale = 1;
    for (int i = 0; i < 5; i++)
        levels[i] = 0.5;
    live_text = g_strdup("오늘은 위젯 안에서 말이 쭉 늘어나며 흘러가는 모습을 확인합니다. 긴 문장으로 넓어진 자막 영역까지 가득 채웁니다.");
    for (int small = 1; small >= 0; small--) {
        minimal = small;
        g_assert_cmpint(window_width(), ==, small ? 465 : 570);
        g_assert_cmpint(widget_width(), ==, small ? 69 : 260);
        caption_align = 0;
        g_assert_cmpint(aligned(widget_width()), ==, small ? 198 : 155);
        caption_align = -1;
        memset(levels, 0, sizeof(levels));
        reset_caption();
        surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, window_width(), window_height());
        if (small) {
            char *words = live_text;
            live_text = g_strdup("");
            cr = cairo_create(surface);
            draw(NULL, cr, NULL);
            cairo_destroy(cr);
            cairo_surface_flush(surface);
            before = g_memdup2(cairo_image_surface_get_data(surface),
                               cairo_image_surface_get_stride(surface) * window_height());
            g_free(live_text);
            live_text = words;
        }
        for (int frame = 0; frame < 60; frame++) {
            cr = cairo_create(surface);
            cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
            cairo_paint(cr);
            draw(NULL, cr, NULL);
            cairo_destroy(cr);
        }
        cairo_surface_flush(surface);
        data = cairo_image_surface_get_data(surface);
        stride = cairo_image_surface_get_stride(surface);
        int row = window_height() / 2;
        g_assert_cmpint(data[row * stride + (window_width() - 20) * 4 + 3], >, 200); // Widened.
        g_assert_cmpint(data[row * stride + (small ? 14 : 25) * 4 + 2], >, 200); // Dot stays.
        if (small) {
            // Compare the clock ink, excluding the rounded right edge of the idle pill.
            for (int y = 6; y < 24; y++) {
                int offset = y * stride + 25 * 4;
                g_assert_cmpmem(before + offset, 39 * 4, data + offset, 39 * 4);
            }
            g_free(before);
        }
        double end = reach_goal;
        g_assert_cmpfloat(end, >, window_width());
        levels[2] = 0.5;
        cr = cairo_create(surface);
        draw(NULL, cr, NULL);
        g_assert_cmpfloat(reach, >, end);
        for (int frame = 0; frame < 60; frame++)
            draw(NULL, cr, NULL);
        double expected = end + (small ? 12 : 40);
        g_assert_cmpfloat_with_epsilon(reach, expected, 0.1);
        levels[2] = 0;
        draw(NULL, cr, NULL);
        g_assert_cmpfloat(reach_goal, ==, expected);
        char *original = live_text;
        live_text = g_strdup("교정으로 짧아진 문장");
        for (int frame = 0; frame < 20; frame++) {
            double previous = reach;
            draw(NULL, cr, NULL);
            g_assert_cmpfloat(reach, >=, previous);
            g_assert_cmpfloat(reach_goal, ==, expected);
        }
        recording = FALSE;
        draw(NULL, cr, NULL);
        g_assert_cmpfloat(reach, ==, expected);
        g_free(live_text);
        live_text = g_strnfill(220, 'W');
        draw(NULL, cr, NULL);
        double longest = reach;
        draw(NULL, cr, NULL);
        g_assert_cmpint(caption_skip, >, 0);
        g_assert_cmpfloat(reach, ==, longest);
        g_free(live_text);
        live_text = original;
        draw(NULL, cr, NULL);
        g_assert_cmpfloat(reach, ==, longest);
        reset_caption();
        draw(NULL, cr, NULL);
        g_assert_cmpfloat(reach, ==, end);
        recording = TRUE;
        cairo_destroy(cr);
        if (argc >= 3)
            g_assert_cmpint(cairo_surface_write_to_png(surface, small ? "live-minimal.png" : "live-normal.png"),
                            ==, CAIRO_STATUS_SUCCESS);
        cairo_surface_destroy(surface);
    }
    g_clear_pointer(&live_text, g_free);
    g_free(title);
    title = NULL;
    g_print(
        "PASS: normal/scaled widget, transparent corners, spectrum bars; minimal 69x30 time/reactive dot and smooth persistent white pending dot\n");
    return 0;
}
