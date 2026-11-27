#pragma once
#include <string.h>
typedef struct { const char *code, *label; } WidgetPosition;
static const WidgetPosition widget_positions[] = {
    {"hidden", "표시 안 함"},
    {"top_left", "기본 · 상단 왼쪽"}, {"top_center", "기본 · 상단 중앙"},
    {"top_right", "기본 · 상단 오른쪽"}, {"center", "기본 · 정중앙"},
    {"bottom_left", "기본 · 하단 왼쪽"}, {"bottom_center", "기본 · 하단 중앙"},
    {"bottom_right", "기본 · 하단 오른쪽"},
    {"minimal_top_left", "미니멀 · 상단 왼쪽"}, {"minimal_top_center", "미니멀 · 상단 중앙"},
    {"minimal_top_right", "미니멀 · 상단 오른쪽"}, {"minimal_center", "미니멀 · 정중앙"},
    {"minimal_bottom_left", "미니멀 · 하단 왼쪽"}, {"minimal_bottom_center", "미니멀 · 하단 중앙"},
    {"minimal_bottom_right", "미니멀 · 하단 오른쪽"}
};
static inline int widget_position_valid(const char *position) {
    for (unsigned i = 0; i < sizeof(widget_positions) / sizeof(widget_positions[0]); i++)
        if (!strcmp(position, widget_positions[i].code)) return 1;
    return 0;
}
static inline int widget_minimal(const char *position) { return !strncmp(position, "minimal_", 8); }
static inline const char *widget_direction(const char *position) {
    return widget_minimal(position) ? position + 8 : position;
}
