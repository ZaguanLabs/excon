#include "check.h"
#include <xkbcommon/xkbcommon-keysyms.h>

static void key(struct mc_term *t, uint32_t sym, unsigned mods)
{
    struct mc_key k = {.sym = sym, .mods = mods, .action = MC_PRESS};
    CHECK(mc_term_key(t, &k));
}

int main(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(8, 64, collect, &out);
    CHECK(t);

    /* Establish a canary secret in the session-local clipboard. */
    FEED(t, "CANARY_CLIP_918273\r\n");
    mc_term_pointer(t, 0, 0, 1, true, 0);
    mc_term_pointer(t, 0, 17, 0, false, 0);
    mc_term_pointer(t, 0, 17, 1, false, 0);
    key(t, XKB_KEY_C, MC_CTRL | MC_SHIFT);
    expect_bytes(&out, "");

    /* Untrusted escape sequences must never read/write clipboard, echo payloads,
     * execute commands, open files, or corrupt terminal state. */
    FEED(t, "\033]52;c;?\007"
            "\033]52;c;?\033\\"
            "\033]52;p;?\007"
            "\033]52;c;QVRUQUNLX09WRVJXUklURQ==\007"
            "\033]52;c;QVRUQUNLX1NU\033\\"
            "\033]8;;file:///etc/passwd\033\\click\033]8;;\033\\"
            "\033_Ga=T,f=100,t=f;L2V0Yy9wYXNzd2Q=\033\\"
            "\033P+q544e\033\\"
            "\033^private message\033\\"
            "\033Xstart of string\033\\"
            "\005"
            "\033]10;?;rm -rf /\033\\"
            "\033]11;?;echo pwn\007"
            "\033]10;rgb:ffff/0000/0000\033\\" CSI ">999999999999999999999u" CSI
            "1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20m");
    expect_bytes(&out, "");
    /* Unknown DECRQSS payload must never be echoed back. */
    FEED(t, "\033P$qevil_payload\033\\");
    expect_bytes(&out, "\033P0$r\033\\");

    /* Oversized OSC, DCS, and APC strings (256 KiB each) must be bounded and ignored. */
    char *big = malloc(262144);
    CHECK(big);
    memset(big, 'A', 262144);
    const char *starts[] = {"\033]2;", "\033P", "\033_G"};
    for (size_t i = 0; i < sizeof starts / sizeof *starts; ++i) {
        CHECK(mc_term_feed(t, starts[i], strlen(starts[i])));
        CHECK(mc_term_feed(t, big, 262144));
        FEED(t, "\033\\");
    }
    free(big);
    expect_bytes(&out, "");

    /* Verify clipboard canary is intact and terminal still answers standard queries. */
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    expect_bytes(&out, "CANARY_CLIP_918273");
    FEED(t, CSI "?u");
    expect_bytes(&out, CSI "?0u");

    /* Embedded control bytes cannot terminate bracketed paste early. */
    FEED(t, CSI "?2004h" CSI "2J" CSI "H"
                "safe\x1b[201~evil\r\n");
    struct mc_frame f = {0};
    CHECK(mc_term_frame(t, &f));
    /* Directly inject ESC and C1 CSI into cells to confirm copy_selection strips them. */
    mc_term_pointer(t, 0, 0, 1, true, 0);
    mc_term_pointer(t, 0, 12, 0, false, 0);
    mc_term_pointer(t, 0, 12, 1, false, 0);
    key(t, XKB_KEY_C, MC_CTRL | MC_SHIFT);
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    CHECK(out.used >= 12);
    CHECK(!memcmp(out.data, CSI "200~", 6));
    CHECK(!memcmp(out.data + out.used - 6, CSI "201~", 6));
    /* No raw ESC byte inside the pasted payload between brackets. */
    CHECK(!memchr(out.data + 6, 0x1b, out.used - 12));
    out.used = 0;
    mc_frame_free(&f);
    mc_term_free(t);

    /* A subsequent session starts with empty history and empty clipboard. */
    t = mc_term_new(8, 64, collect, &out);
    CHECK(t);
    CHECK(mc_term_history(t)->first == mc_term_history(t)->next);
    CHECK(!mc_history_find(mc_term_history(t), "CANARY", true));
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    expect_bytes(&out, "");

    /* Regression 1: REP (CSI b) infinite loop on fresh/reset terminal & wide char at right edge. */
    FEED(t, CSI "b" CSI "99999b\033c" CSI "b");
    FEED(t, CSI "1;63H界" CSI "10b");

    /* Regression 2: pen.c SGR 38/48 and colon subparameter OOB array reads & getpen bounds. */
    FEED(t, CSI "38m" CSI "48m" CSI "4:m" CSI "38;2;1;2m" CSI "38;5;99999m" CSI
                "38;2;99999;99999;99999m" CSI "1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;38m" CSI
                "1;1;1;1;1;1;1;1;1;1;1;1;1;1;1;48m" CSI "1:1:1:1:1:1:1:1:1:1:1:1:1:1:1:4m");
    FEED(t, CSI "1;3;4:3;5;7;8;9;11;38;2;10;20;30;48;2;40;50;60;73m\033P$qm\033\\");
    CHECK(out.used > 0);
    out.used = 0;

    /* Regression 3: DECRQSS signed-char left-shift UB with high bytes. */
    FEED(t, "\033P$q\xff\xff\xff\033\\");
    expect_bytes(&out, "\033P0$r\033\\");

    /* Regression 4: S8C1T must not switch UTF-8 bracketed paste replies to raw 0x9B. */
    FEED(t, "\033 G" CSI "?2004h" CSI "2J" CSI "H"
            "ok\xe2\x80\xae\xe2\x80\x8f\xd8\x9c\xe2\x81\xa6\xf3\xa0\x81\x81!");
    mc_term_pointer(t, 0, 0, 1, true, 0);
    mc_term_pointer(t, 0, 10, 0, false, 0);
    mc_term_pointer(t, 0, 10, 1, false, 0);
    key(t, XKB_KEY_C, MC_CTRL | MC_SHIFT);
    key(t, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    expect_bytes(&out, CSI "200~ok!" CSI "201~");
    mc_term_free(t);

    /* Regression 5: DECSC/DECRC + DECSTBM/DECSLRM + shrink resize + DECDWL/ICH OOB & memmove. */
    t = mc_term_new(48, 128, collect, &out);
    CHECK(t);
    FEED(t, CSI "48;128H\0337" CSI "?69h" CSI "40;48r" CSI "100;128s");
    CHECK(mc_term_resize(t, 8, 16));
    FEED(t, "\0338\033#6\033H" CSI "5S" CSI "5T" CSI "5@" CSI "5P" CSI "5L" CSI "5M"
            "text\r\n");
    /* DECDWL with cursor past half-width followed by ICH/DCH/EL. */
    FEED(t, CSI "?69l" CSI "r" CSI "1;15H\033#6" CSI "5@" CSI "5P" CSI "1K" CSI "K");
    out.used = 0;

    /* Regression 6: 1 KiB worst-case DECRQSS SGR burst stays within MC_QUEUE/2 headroom. */
    FEED(t, CSI "1;3;4:3;5;7;8;9;11;38;2;100;150;200;48;2;110;160;210;73m");
    char burst[1024];
    size_t pos = 0;
    while (pos + 7 <= sizeof burst) {
        memcpy(burst + pos, "\033P$qm\033\\", 7);
        pos += 7;
    }
    CHECK(mc_term_feed(t, burst, pos));
    CHECK(out.used > 0 && out.used < 32768);
    mc_term_free(t);
    return 0;
}
