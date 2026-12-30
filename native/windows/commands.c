#include "givoice_commands.h"

int gv_command_score(const uint32_t *left, int l, const uint32_t *right, int r) {
    return gv_similarity(left, l, right, r);
}
