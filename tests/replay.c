#include "check.h"

/* Each byte selects a synthetic operation. Replay the same workload with
 * complete and byte-at-a-time writes, without attaching to a real device. */
static const char *const operations[] = {
    "hello",
    "0123456789",
    "\r\n",
    "á",
    "æøå",
    "界",
    " ",
    "\r",
    CSI "?u",
    CSI ">7u",
    CSI "=8;2u",
    CSI "=8;3u",
    CSI "<u",
    CSI "?2026h",
    CSI "?2026l",
    CSI "?2026$p",
    CSI "1;4r",
    CSI "r",
    CSI "2;2H",
    CSI "?1049h",
    CSI "?1049l",
    CSI "3J",
    "\033c",
    CSI "c",
    CSI "6n",
    "\033]11;?\033\\",
    "\033]52;c;?\007",
    CSI "38;2;30;20;10m",
    CSI "0m",
    CSI "S",
    CSI "2J",
    CSI "H",
};

static void compare(struct mc_term *a, struct mc_term *b, int rows, int cols)
{
    CHECK(mc_term_flags(a) == mc_term_flags(b));
    CHECK(mc_term_sync(a) == mc_term_sync(b));
    CHECK(mc_term_alternate(a) == mc_term_alternate(b));
    struct mc_history *x = mc_term_history(a), *y = mc_term_history(b);
    CHECK(x->first == y->first && x->next == y->next && x->top == y->top);
    CHECK(x->bytes == y->bytes && x->bytes <= x->limit);
    for (uint64_t id = x->first; id < x->next; ++id) {
        const struct mc_line *l = mc_history_get(x, id);
        const struct mc_line *r = mc_history_get(y, id);
        CHECK(l->continuation == r->continuation && !strcmp(l->text, r->text));
    }
    for (int row = 0; row < rows; ++row) {
        char left[1024], right[1024];
        bool l, r;
        CHECK(mc_term_row(a, row, left, sizeof left, &l));
        CHECK(mc_term_row(b, row, right, sizeof right, &r));
        CHECK(l == r && !strcmp(left, right));
        for (int col = 0; col < cols; ++col) {
            struct mc_cell first, second;
            CHECK(mc_term_cell(a, row, col, &first));
            CHECK(mc_term_cell(b, row, col, &second));
            CHECK(!memcmp(first.chars, second.chars, sizeof first.chars));
            CHECK(!memcmp(first.fg, second.fg, sizeof first.fg));
            CHECK(!memcmp(first.bg, second.bg, sizeof first.bg));
            CHECK(first.width == second.width && first.bold == second.bold &&
                  first.italic == second.italic && first.underline == second.underline &&
                  first.reverse == second.reverse);
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *input, size_t len)
{
    if (len > 256)
        return 0;
    struct capture left = {0}, right = {0};
    int rows = 6, cols = 16;
    struct mc_term *a = mc_term_new(rows, cols, collect, &left);
    struct mc_term *b = mc_term_new(rows, cols, collect, &right);
    CHECK(a && b);
    for (size_t i = 0; i < len; ++i) {
        unsigned op = input[i];
        if (op >= 240) {
            rows = 5 + op % 4;
            cols = 12 + op % 11;
            CHECK(mc_term_resize(a, rows, cols) && mc_term_resize(b, rows, cols));
        } else {
            const char *s = operations[op % (sizeof operations / sizeof *operations)];
            CHECK(mc_term_feed(a, s, strlen(s)));
            for (; *s; ++s)
                CHECK(mc_term_feed(b, s, 1));
        }
        CHECK(left.used == right.used && !memcmp(left.data, right.data, left.used));
        left.used = right.used = 0;
    }
    compare(a, b, rows, cols);
    mc_term_free(a);
    mc_term_free(b);
    return 0;
}

#ifndef MC_LIBFUZZER
int main(void)
{
    uint32_t seed = 0xabcdef;
    for (int i = 0; i < 128; ++i) {
        uint8_t input[96];
        for (size_t j = 0; j < sizeof input; ++j) {
            seed = seed * 1664525u + 1013904223u;
            input[j] = seed >> 24;
        }
        LLVMFuzzerTestOneInput(input, sizeof input);
    }
}
#endif
