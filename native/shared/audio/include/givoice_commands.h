#pragma once
#include <stdint.h>

// Compare short command aliases, never long dictation. Callers check exact
// matches first, including aliases longer than this bound.
static inline int gv_units(const uint32_t *text, int length, uint32_t *out) {
    int n = 0;
    for (int i = 0; i < length; i++) {
        uint32_t c = text[i];
        if (c >= 0xac00 && c <= 0xd7a3) {
            c -= 0xac00;
            out[n++] = 0x1100 + c / 588;
            out[n++] = 0x1161 + c / 28 % 21;
            if (c % 28) out[n++] = 0x11a7 + c % 28;
        } else out[n++] = c;
    }
    return n;
}

// Levenshtein similarity in basis points. A tie keeps the first rule.
static inline int gv_similarity(const uint32_t *left, int l, const uint32_t *right, int r) {
    if (l < 1 || r < 1 || l > 128 || r > 128) return 0;
    uint32_t a[384], b[384];
    int n = gv_units(left, l, a), m = gv_units(right, r, b);
    int row[385];
    for (int j = 0; j <= m; j++) row[j] = j;
    for (int i = 1; i <= n; i++) {
        int diagonal = row[0];
        row[0] = i;
        for (int j = 1; j <= m; j++) {
            int edit = diagonal + (a[i-1] != b[j-1]);
            diagonal = row[j];
            if (edit > diagonal + 1) edit = diagonal + 1;
            if (edit > row[j-1] + 1) edit = row[j-1] + 1;
            row[j] = edit;
        }
    }
    int longest = n > m ? n : m;
    return (longest - row[m]) * 10000 / longest;
}
