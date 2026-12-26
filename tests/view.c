#include "check.h"
#include "input/keyboard.h"
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>

static void key(struct mc_term *t, uint32_t sym, unsigned mods)
{
    struct mc_key k = {.sym = sym, .mods = mods, .action = MC_PRESS};
    CHECK(mc_term_key(t, &k));
}

static void clipboard(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(5, 32, collect, &out);
    struct mc_frame f = {0};
    CHECK(t);
    FEED(t, CSI "?2004h"
                "one\r\ntwo\r\n"
                "\033]52;c;QXR0YWNr\007");
    mc_term_pointer(t, 0, 0, 1, true, 0);
    mc_term_pointer(t, 1, 2, 0, false, 0);
    mc_term_pointer(t, 1, 2, 1, false, 0);
    CHECK(mc_term_frame(t, &f));
    CHECK(f.cells[0].reverse && f.cells[34].reverse && !f.cells[35].reverse);
    key(t, XKB_KEY_C, MC_CTRL | MC_SHIFT);
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    CHECK(mc_term_frame(t, &f) && !f.cursor);
    key(t, XKB_KEY_Escape, 0);
    expect_bytes(&out, "");
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    key(t, XKB_KEY_Return, 0);
    expect_bytes(&out, CSI "200~one\ntwo" CSI "201~");
    FEED(t, CSI "?2004l");
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    key(t, XKB_KEY_Return, 0);
    expect_bytes(&out, "one\ntwo");
    FEED(t, CSI "?1004h" CSI "?1000h" CSI "?1006h");
    CHECK(mc_term_focus(t, false) && mc_term_focus(t, true));
    expect_bytes(&out, CSI "O" CSI "I");
    mc_term_pointer(t, 2, 4, 1, true, 0);
    mc_term_pointer(t, 2, 4, 1, false, 0);
    expect_bytes(&out, CSI "<0;5;3M" CSI "<0;5;3m");
    mc_frame_free(&f);
    mc_term_free(t);
}

static void viewport(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(4, 16, collect, &out);
    struct mc_frame f = {0};
    CHECK(t && mc_term_limits(t, 10, 10240));
    FEED(t, CSI "1;38;2;43;62;99m"
                "æ界é" CSI "0m"
                "\r\nsecond\r\nthird\r\nfour\r\nfive\r\n");
    key(t, XKB_KEY_Page_Up, MC_SHIFT);
    CHECK(mc_term_frame(t, &f) && !f.cursor);
    CHECK(f.cells[0].chars[0] == 230 && f.cells[0].fg[1] == 62 && f.cells[0].bold);
    CHECK(f.cells[1].width == 2 && !f.cells[2].width && f.cells[3].chars[1] == 0x301);
    FEED(t, "more\r\n");
    CHECK(mc_term_frame(t, &f) && f.cells[0].chars[0] == 230);
    key(t, XKB_KEY_space, 0);
    key(t, XKB_KEY_End, 0);
    key(t, XKB_KEY_C, MC_CTRL | MC_SHIFT);
    key(t, XKB_KEY_Escape, 0);
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    expect_bytes(&out, "æ界é");
    key(t, XKB_KEY_equal, MC_CTRL);
    CHECK(mc_term_zoom(t) == 1 && !mc_term_zoom(t));
    mc_term_pointer(t, 1, 0, 4, true, 0);
    CHECK(mc_term_frame(t, &f) && !f.cursor);
    for (int i = 0; i < 20; i++)
        FEED(t, "line\r\n");
    CHECK(mc_term_frame(t, &f) && mc_term_history(t)->clipped);
    key(t, XKB_KEY_Escape, 0);
    CHECK(mc_term_frame(t, &f) && f.cursor);
    mc_frame_free(&f);
    mc_term_free(t);
}

static void physical(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(4, 16, collect, &out);
    struct mc_input *in = mc_input_new(t, "us", NULL, NULL);
    CHECK(t && in);
    FEED(t, "copy\r\n1\r\n2\r\n3\r\n4\r\n");
    mc_term_pointer(t, 0, 0, 4, true, 0);
    key(t, XKB_KEY_space, 0);
    key(t, XKB_KEY_End, 0);
    for (int i = 0; i < 2; ++i) {
        CHECK(mc_input_event(in, 0, KEY_LEFTCTRL, MC_PRESS));
        CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_PRESS));
        CHECK(mc_input_event(in, 0, i ? KEY_V : KEY_C, MC_PRESS));
        CHECK(mc_input_event(in, 0, i ? KEY_V : KEY_C, MC_RELEASE));
        CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_RELEASE));
        CHECK(mc_input_event(in, 0, KEY_LEFTCTRL, MC_RELEASE));
        if (!i)
            key(t, XKB_KEY_Escape, 0);
    }
    expect_bytes(&out, "copy");
    mc_input_free(in);
    mc_term_free(t);
}

static void soft_wrap_and_paste_safety(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(4, 8, collect, &out);
    CHECK(t);
    FEED(t, CSI "?2004h"
                "abcdefghijkl\r\n");
    /* Select across the soft wrap from (0,0) to (1,3): must join without newline. */
    mc_term_pointer(t, 0, 0, 1, true, 0);
    mc_term_pointer(t, 1, 3, 0, false, 0);
    mc_term_pointer(t, 1, 3, 1, false, 0);
    key(t, XKB_KEY_C, MC_CTRL | MC_SHIFT);
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    expect_bytes(&out, CSI "200~abcdefghijkl" CSI "201~");

    /* Norwegian Ctrl++ zoom and keypad zoom. */
    key(t, XKB_KEY_plus, MC_CTRL);
    CHECK(mc_term_zoom(t) == 1);
    key(t, XKB_KEY_KP_Subtract, MC_CTRL);
    CHECK(mc_term_zoom(t) == -1);
    key(t, XKB_KEY_KP_0, MC_CTRL);
    CHECK(mc_term_zoom(t) == 2);

    /* Once history has rows, mc_term_limits refuses reallocation cleanly. */
    for (int i = 0; i < 6; ++i)
        FEED(t, "push\r\n");
    CHECK(mc_term_limits(t, 10, 10240) == false);
    mc_term_free(t);

    t = mc_term_new(4, 16, collect, &out);
    CHECK(t && mc_term_limits(t, 8, 10240));
    for (int i = 0; i < 12; ++i)
        FEED(t, "hist\r\n");
    key(t, XKB_KEY_Page_Up, MC_SHIFT);
    key(t, XKB_KEY_space, 0);
    key(t, XKB_KEY_Page_Down, 0);
    key(t, XKB_KEY_Page_Up, 0);
    /* Evict the anchored row; copying must not leak evicted content. */
    for (int i = 0; i < 12; ++i)
        FEED(t, "newer\r\n");
    key(t, XKB_KEY_C, MC_CTRL | MC_SHIFT);
    key(t, XKB_KEY_Escape, 0);
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    expect_bytes(&out, "");
    mc_term_free(t);
}

int main(void)
{
    clipboard();
    viewport();
    physical();
    soft_wrap_and_paste_safety();
    return 0;
}
