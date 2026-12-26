#include "check.h"
#include <limits.h>
#include <xkbcommon/xkbcommon-keysyms.h>

static void bounded(void)
{
    struct mc_history h;
    CHECK(!mc_history_init(&h, 0, MC_MAX_HISTORY));
    CHECK(!mc_history_init(&h, MC_MAX_LINES + 1, MC_MAX_HISTORY));
    CHECK(mc_history_init(&h, 3, 1024));
    CHECK(mc_history_push(&h, "some", 4, false));
    CHECK(mc_history_push(&h, "words", 5, true));
    CHECK(mc_history_push(&h, "here", 4, false));
    CHECK(!mc_history_find(&h, "wordshere", true));
    CHECK(mc_history_find(&h, "mewor", true));
    CHECK(h.top == 0);
    CHECK(mc_history_push(&h, "four", 4, false));
    CHECK(h.clipped && h.top == 1 && h.first == 1 && !mc_history_get(&h, 0));
    CHECK(mc_history_find(&h, "four", false) && h.top == 3);
    mc_history_page(&h, INT_MIN);
    CHECK(h.top == 1);
    mc_history_page(&h, INT_MAX);
    CHECK(h.top == h.next && !h.clipped);
    mc_history_destroy(&h);

    size_t limit = 10 * sizeof(*h.lines) + 2 * (sizeof(struct mc_line) + 4);
    CHECK(mc_history_init(&h, 10, limit));
    for (int i = 0; i < 100; ++i)
        CHECK(mc_history_push(&h, "abc", 3, false));
    CHECK(h.bytes == limit && h.first == 98 && h.next == 100);
    CHECK(!mc_history_push(&h, "", SIZE_MAX, false));
    CHECK(h.bytes == limit);
    mc_history_destroy(&h);
}

static void print_lines(struct mc_term *t, unsigned first, unsigned last)
{
    for (unsigned i = first; i <= last; ++i) {
        char buf[64];
        int n = snprintf(buf, sizeof buf, "row %03u\r\n", i);
        CHECK(mc_term_feed(t, buf, (size_t)n));
    }
}

static void long_answer(bool fixed)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(48, 128, collect, &out);
    CHECK(t);
    if (fixed)
        FEED(t, CSI "48;1HDraft" CSI "1;42r" CSI "H");
    print_lines(t, 1, 500);
    struct mc_history *h = mc_term_history(t);
    CHECK(h->next == (fixed ? 459 : 453));
    for (uint64_t i = 0; i < h->next; ++i) {
        char expected[32];
        snprintf(expected, sizeof expected, "row %03u", (unsigned)i + 1);
        CHECK(!strcmp(mc_history_get(h, i)->text, expected));
    }
    struct mc_key page = {.sym = XKB_KEY_Page_Up, .mods = MC_SHIFT, .action = MC_PRESS};
    CHECK(mc_term_key(t, &page));
    CHECK(h->top == h->next - 48);
    CHECK(mc_history_find(h, "row 250", true));
    print_lines(t, 501, 600);
    CHECK(h->top == 249 && !strcmp(mc_history_get(h, h->top)->text, "row 250"));
    char text[64];
    CHECK(mc_term_row(t, 47, text, sizeof text, NULL));
    CHECK(!strcmp(text, fixed ? "Draft" : ""));
    CHECK(mc_history_find(h, "row 010", true));
    CHECK(mc_history_find(h, "row 490", false));
    page.sym = XKB_KEY_Page_Down;
    while (h->top != h->next)
        CHECK(mc_term_key(t, &page));
    expect_bytes(&out, "");

    uint64_t saved = h->next;
    FEED(t, CSI "2;9r" CSI "2;1H");
    print_lines(t, 1, 100);
    CHECK(h->next == saved);
    FEED(t, CSI "?1049h" CSI "r");
    print_lines(t, 1, 100);
    FEED(t, CSI "?1049l");
    CHECK(h->next == saved);
    FEED(t, CSI "3J");
    CHECK(h->first == h->next && !mc_history_find(h, "row", true));
    mc_term_free(t);
}

static void fragments(void)
{
    const char stream[] = "ABCDEFGHIJKL\r\n" CSI "1;38;2;42;96;111m"
                          "æøå界é" CSI "0m\r\nend";
    for (size_t split = 0; split <= sizeof stream; ++split) {
        struct capture out = {0};
        struct mc_term *t = mc_term_new(2, 8, collect, &out);
        CHECK(t);
        if (split == sizeof stream) {
            for (size_t i = 0; i < sizeof stream - 1; ++i)
                CHECK(mc_term_feed(t, stream + i, 1));
        } else {
            CHECK(mc_term_feed(t, stream, split));
            CHECK(mc_term_feed(t, stream + split, sizeof stream - 1 - split));
        }
        struct mc_history *h = mc_term_history(t);
        CHECK(h->next == 2 && mc_history_get(h, 1)->continuation);
        CHECK(mc_history_find(h, "GHIJ", true));
        char row[32];
        bool cont;
        CHECK(mc_term_row(t, 0, row, sizeof row, &cont));
        CHECK(!strcmp(row, "æøå界é") && !cont);
        struct mc_cell cell;
        CHECK(mc_term_cell(t, 0, 3, &cell));
        CHECK(cell.width == 2 && cell.chars[0] == 0x754c && cell.bold);
        CHECK(cell.fg[0] == 42 && cell.fg[1] == 96 && cell.fg[2] == 111);
        CHECK(mc_term_cell(t, 0, 4, &cell) && cell.width == 0);
        CHECK(mc_term_cell(t, 0, 5, &cell) && cell.chars[1] == 0x301);
        CHECK(mc_term_resize(t, 4, 12));
        CHECK(mc_term_resize(t, 2, 8));
        CHECK(mc_term_row(t, 1, row, sizeof row, NULL) && !strcmp(row, "end"));
        CHECK(!mc_term_resize(t, 0, 8) && !mc_term_resize(t, 2, INT_MAX));
        CHECK(!mc_term_cell(t, 0, 8, &cell));
        CHECK(!mc_term_row(t, -1, row, sizeof row, NULL));
        mc_term_free(t);
    }
}

static void edge_combining_mark(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(2, 4, collect, &out);
    CHECK(t);
    FEED(t, "123a");
    FEED(t, "\xcc");
    FEED(t, "\x81");
    FEED(t, "b");
    char row[16];
    bool continuation;
    CHECK(mc_term_row(t, 0, row, sizeof row, NULL));
    CHECK(!strcmp(row, "123a\xcc\x81"));
    CHECK(mc_term_row(t, 1, row, sizeof row, &continuation));
    CHECK(continuation && !strcmp(row, "b"));
    mc_term_free(t);
}

static void wide_narrow_resize_and_incremental_search(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(4, 8, collect, &out);
    CHECK(t);
    FEED(t, "123456界\r\n");
    CHECK(mc_term_resize(t, 4, 7));
    struct mc_cell cell;
    CHECK(mc_term_cell(t, 0, 6, &cell));
    CHECK(cell.chars[0] == 0 && cell.width == 1); /* Wide char was cleared, not split. */
    CHECK(mc_term_resize(t, 4, 8));
    mc_term_free(t);

    /* Test incremental search preview, miss indicator, and Esc restoring origin. */
    t = mc_term_new(4, 32, collect, &out);
    CHECK(t);
    print_lines(t, 1, 20);
    struct mc_history *h = mc_term_history(t);
    struct mc_key k = {.action = MC_PRESS, .sym = XKB_KEY_Page_Up, .mods = MC_SHIFT};
    CHECK(mc_term_key(t, &k));
    uint64_t origin = h->top;
    k = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_slash, .text = "/"};
    CHECK(mc_term_key(t, &k));
    const char *word = "row 005";
    for (const char *p = word; *p; ++p) {
        char ch[2] = {*p, 0};
        k = (struct mc_key){.action = MC_PRESS, .sym = (uint32_t)*p, .text = ch};
        CHECK(mc_term_key(t, &k));
    }
    CHECK(h->top == 4); /* Incremental jump before Enter! */
    k = (struct mc_key){.action = MC_PRESS, .sym = 'z', .text = "z"};
    CHECK(mc_term_key(t, &k));
    CHECK(h->top == origin); /* No match restores origin. */
    k = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_BackSpace};
    CHECK(mc_term_key(t, &k));
    CHECK(h->top == 4); /* BackSpace restores match. */
    k = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_Escape};
    CHECK(mc_term_key(t, &k));
    CHECK(h->top == origin); /* Esc cancels search, stays in history at origin. */
    CHECK(mc_term_key(t, &k));
    CHECK(h->top == h->next); /* Second Esc returns to live output. */
    expect_bytes(&out, "");
    mc_term_free(t);
}

static void limit_saturation(void)
{
    /* Independently exceed both 10,000-row limit and byte limit. */
    struct mc_history h;
    CHECK(mc_history_init(&h, MC_MAX_LINES, MC_MAX_HISTORY));
    for (int i = 0; i < MC_MAX_LINES + 50; ++i) {
        char buf[32];
        int n = snprintf(buf, sizeof buf, "line-%05d", i);
        CHECK(mc_history_push(&h, buf, (size_t)n, false));
    }
    CHECK(h.next - h.first == MC_MAX_LINES);
    CHECK(h.first == 50 && h.bytes <= MC_MAX_HISTORY);
    CHECK(!strcmp(mc_history_get(&h, h.first)->text, "line-00050"));
    mc_history_destroy(&h);
}

int main(void)
{
    bounded();
    long_answer(true);
    long_answer(false);
    fragments();
    edge_combining_mark();
    wide_narrow_resize_and_incremental_search();
    limit_saturation();
}
