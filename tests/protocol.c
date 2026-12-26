#include "check.h"
#include "term/keyboard.h"
#include <xkbcommon/xkbcommon-keysyms.h>

static void modes(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(8, 24, collect, &out);
    CHECK(t);
    FEED(t, CSI "?u" CSI "c");
    expect_bytes(&out, CSI "?0u" CSI "?1;2c");
    FEED(t, CSI ">1u" CSI ">7u" CSI "?u" CSI "=8;2u" CSI "?u" CSI "=8;3u" CSI "?u" CSI "<u" CSI
                "?u" CSI "<1u" CSI "?u");
    expect_bytes(&out, CSI "?7u" CSI "?15u" CSI "?7u" CSI "?1u" CSI "?0u");
    FEED(t, CSI "=31u" CSI "?u" CSI "=3;9u" CSI "?u" CSI "<u" CSI "?u");
    expect_bytes(&out, CSI "?15u" CSI "?15u" CSI "?0u");
    FEED(t, CSI ">5u" CSI "?1049h" CSI "?u" CSI ">7u" CSI "?1049l" CSI "?u");
    CHECK(!mc_term_alternate(t));
    expect_bytes(&out, CSI "?0u" CSI "?5u");
    FEED(t, CSI "?1049h" CSI "?u"
                "\033c" CSI "?u");
    CHECK(!mc_term_alternate(t));
    expect_bytes(&out, CSI "?7u" CSI "?0u");
    for (unsigned i = 0; i < MC_STACK_DEPTH + 3; ++i)
        FEED(t, CSI ">7u");
    FEED(t, CSI "<15u" CSI "?u" CSI "<99u" CSI "?u");
    expect_bytes(&out, CSI "?7u" CSI "?0u");
    FEED(t, CSI "?2026h" CSI "?2026$p");
    CHECK(mc_term_sync(t));
    FEED(t, CSI "?2026l" CSI "?2026$p");
    CHECK(!mc_term_sync(t));
    expect_bytes(&out, CSI "?2026;1$y" CSI "?2026;2$y");
    FEED(t, CSI "3;8H" CSI ">5u" CSI "=8;2u" CSI "<1u" CSI "6n");
    expect_bytes(&out, CSI "3;8R");
    /* None of these strings may themselves be interpreted as keyboard input. */
    FEED(t, "\033]52;c;?\007\033]52;c;SGVsbG8=\007\033_Gignored\033\\" CSI ">7:1u" CSI
            ">1234567890123456789012345u" CSI ">1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;1u" CSI "?u");
    expect_bytes(&out, CSI "?0u");
    mc_term_free(t);
}

static void split_controls(void)
{
    /* Codex 0.180.0 startup ordering, including the DA1 barrier. */
    const char request[] = CSI "?u" CSI "?1007$p" CSI "c" CSI "6n"
                               "\033]10;?\033\\\033]11;?\033\\" CSI ">c" CSI ">7u" CSI "?u";
    struct capture out = {0};
    for (size_t split = 0; split < sizeof request; ++split) {
        struct mc_term *t = mc_term_new(5, 12, collect, &out);
        CHECK(t);
        CHECK(mc_term_feed(t, request, split));
        CHECK(mc_term_feed(t, request + split, sizeof request - 1 - split));
        CHECK(mc_term_flags(t) == 7);
        expect_bytes(&out,
                     CSI "?0u" CSI "?1007;0$y" CSI "?1;2c" CSI "1;1R"
                         "\033]10;rgb:dddd/dddd/dddd\033\\\033]11;rgb:1111/1111/1111\033\\" CSI
                         ">0;100;0c" CSI "?7u");
        mc_term_free(t);
    }
}

static void keys(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(8, 24, collect, &out);
    CHECK(t);
    struct mc_key key = {.action = MC_PRESS, .sym = XKB_KEY_Left};
    CHECK(mc_term_key(t, &key));
    FEED(t, CSI "?1h");
    CHECK(mc_term_key(t, &key));
    key.mods = MC_SHIFT;
    CHECK(mc_term_key(t, &key));
    expect_bytes(&out, CSI "D\033OD" CSI "1;2D");

    FEED(t, CSI ">7u");
    CHECK(mc_term_key(t, &key));
    key.action = MC_REPEAT;
    CHECK(mc_term_key(t, &key));
    key.action = MC_RELEASE;
    CHECK(mc_term_key(t, &key));
    expect_bytes(&out, CSI "1;2D" CSI "1;2:2D" CSI "1;2:3D");
    key = (struct mc_key){.action = MC_PRESS,
                          .plain = 'a',
                          .shifted = 'A',
                          .base = 'q',
                          .text = "A",
                          .mods = MC_SHIFT};
    CHECK(mc_term_key(t, &key));
    key.mods |= MC_CTRL;
    CHECK(mc_term_key(t, &key));
    expect_bytes(&out, "A" CSI "97:65:113;6u");
    FEED(t, CSI "=8;2u");
    key = (struct mc_key){.sym = XKB_KEY_Shift_L, .action = MC_PRESS, .mods = MC_SHIFT};
    CHECK(mc_term_key(t, &key));
    key.mods = 0;
    key.action = MC_RELEASE;
    CHECK(mc_term_key(t, &key));
    expect_bytes(&out, CSI "57441;2u" CSI "57441;1:3u");
    out.used = sizeof out.data;
    CHECK(!mc_term_feed(t, CSI "?u", 4));
    CHECK(!mc_term_key(t, &key));
    mc_term_free(t);
}

static void extended_keys_and_locks(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(8, 24, collect, &out);
    CHECK(t);

    /* Legacy mode ignores lock modifiers and avoids leaking CSI-u for common keys. */
    struct mc_key key = {
        .action = MC_PRESS, .sym = XKB_KEY_Left, .mods = MC_SHIFT | MC_CAPS_LOCK | MC_NUM_LOCK};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_Return, .mods = MC_SHIFT};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_ISO_Left_Tab, .mods = MC_SHIFT};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_BackSpace, .mods = MC_CTRL};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_KP_5};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_KP_Enter};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_Begin};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){
        .action = MC_PRESS, .plain = '6', .shifted = '^', .mods = MC_CTRL | MC_SHIFT};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .plain = '/', .mods = MC_CTRL};
    CHECK(mc_term_key(t, &key));
    expect_bytes(&out, CSI "1;2D\r" CSI "Z\0105\r" CSI "E\036\037");

    /* Kitty disambiguate + events reports modified Enter repeat/release, locks, keypad, F13+. */
    FEED(t, CSI ">3u");
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_Return, .mods = MC_SHIFT};
    CHECK(mc_term_key(t, &key));
    key.action = MC_REPEAT;
    CHECK(mc_term_key(t, &key));
    key.action = MC_RELEASE;
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_Left, .mods = MC_SHIFT | MC_CAPS_LOCK};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_KP_5};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_KP_Left};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_F13};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_Menu};
    CHECK(mc_term_key(t, &key));
    expect_bytes(&out, CSI "13;2u" CSI "13;2:2u" CSI "13;2:3u" CSI "1;66D" CSI "57404u" CSI
                           "57417u" CSI "57376u" CSI "57363u");

    /* All-keys mode reports lock keys and lock bits on plain printable keys. */
    FEED(t, CSI "=8;2u");
    key = (struct mc_key){.action = MC_PRESS, .sym = XKB_KEY_Caps_Lock, .mods = MC_CAPS_LOCK};
    CHECK(mc_term_key(t, &key));
    key = (struct mc_key){
        .action = MC_PRESS, .plain = 'a', .text = "A", .mods = MC_CAPS_LOCK | MC_NUM_LOCK};
    CHECK(mc_term_key(t, &key));
    expect_bytes(&out, CSI "57358;65u" CSI "97;193u");
    mc_term_free(t);
}

static void c1_utf8_and_resize_regression(void)
{
    /* Regression for libFuzzer crash: UTF-8 C1 control (U+0080) caused negative width
     * and cursor col = -1, aborting inside resize_buffer. */
    static const unsigned char crash_input[] = {0x00, 0x00, 0x00, 0x00, 0xc2, 0xc2, 0xc2, 0xc2,
                                                0xc2, 0xc2, 0xc2, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                0x00, 0x20, 0x00, 0x00, 0x00, 0x2e, 0x00, 0x00,
                                                0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00};
    struct capture out = {0};
    struct mc_term *t = mc_term_new(8, 24, collect, &out);
    CHECK(t);
    for (size_t i = 0; i < sizeof crash_input;) {
        size_t n = 1 + (crash_input[i] & 63);
        if (n > sizeof crash_input - i)
            n = sizeof crash_input - i;
        CHECK(mc_term_feed(t, (const char *)crash_input + i, n));
        if ((crash_input[i] & 31) == 0)
            CHECK(mc_term_resize(t, 2 + (crash_input[i] % 22), 4 + (crash_input[i + n - 1] % 60)));
        i += n;
    }
    /* Direct UTF-8 C1 range U+0080..U+009F and invalid >U+10FFFF UTF-8. */
    FEED(t, "\xc2\x80\xc2\x9b\xc2\x9f\xf7\xbf\xbf\xbf\xfc\x84\x80\x80\x80\x80OK");
    CHECK(mc_term_resize(t, 4, 10));
    CHECK(mc_term_resize(t, 8, 24));
    mc_term_free(t);
}

int main(void)
{
    modes();
    split_controls();
    keys();
    extended_keys_and_locks();
    c1_utf8_and_resize_regression();
}
