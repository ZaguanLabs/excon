#define _GNU_SOURCE
#include "check.h"
#include "input/keyboard.h"
#include "render/render.h"
#include "term/tabbar.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

static void press(struct mc_term *t, uint32_t sym, unsigned mods)
{
    struct mc_key k = {.sym = sym, .mods = mods, .action = MC_PRESS};
    CHECK(mc_term_key(t, &k));
}

static void test_shared_clipboard(void)
{
    struct capture out1 = {0}, out2 = {0};
    struct mc_clipboard clip = {0};
    struct mc_term *t1 = mc_term_new(6, 32, collect, &out1);
    struct mc_term *t2 = mc_term_new(6, 32, collect, &out2);
    CHECK(t1 && t2);
    mc_term_set_clipboard(t1, &clip);
    mc_term_set_clipboard(t2, &clip);

    /* Copy single line in tab 1 and paste directly into tab 2. */
    FEED(t1, "hello-tab1\r\n");
    mc_term_pointer(t1, 0, 0, 1, true, 0);
    mc_term_pointer(t1, 0, 9, 0, false, 0);
    mc_term_pointer(t1, 0, 9, 1, false, 0);
    press(t1, XKB_KEY_C, MC_CTRL | MC_SHIFT);
    expect_bytes(&out1, "");

    FEED(t2, CSI "?2004h");
    /* OSC 52 in tab 2 must not overwrite or read the shared clipboard. */
    FEED(t2, "\033]52;c;QVRUQUNL\007\033]52;c;?\033\\");
    expect_bytes(&out2, "");

    press(t2, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    expect_bytes(&out2, CSI "200~hello-tab1" CSI "201~");

    /* Copy multiline in tab 1, close tab 1, confirm & paste in tab 2. */
    FEED(t1, CSI "2J" CSI "H" "lineA\r\nlineB\r\n");
    mc_term_pointer(t1, 0, 0, 1, true, 0);
    mc_term_pointer(t1, 1, 4, 0, false, 0);
    mc_term_pointer(t1, 1, 4, 1, false, 0);
    press(t1, XKB_KEY_C, MC_CTRL | MC_SHIFT);
    mc_term_free(t1);

    /* Multiline paste still requires confirmation and survives tab 1 free. */
    press(t2, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    expect_bytes(&out2, "");
    press(t2, XKB_KEY_Return, 0);
    expect_bytes(&out2, CSI "200~lineA\nlineB" CSI "201~");

    mc_clipboard_free(&clip);
    press(t2, XKB_KEY_V, MC_CTRL | MC_SHIFT);
    expect_bytes(&out2, "");
    mc_term_free(t2);
}

static void test_osc_titles(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(6, 32, collect, &out);
    CHECK(t);
    CHECK(!strcmp(mc_term_title(t), ""));
    CHECK(!mc_term_take_title_dirty(t));

    /* OSC 2 sets title and marks dirty once. */
    FEED(t, "\033]2;  vim main.c  \007");
    CHECK(!strcmp(mc_term_title(t), "vim main.c"));
    CHECK(mc_term_take_title_dirty(t));
    CHECK(!mc_term_take_title_dirty(t));

    /* Identical title does not re-dirty. */
    FEED(t, "\033]2;vim main.c\033\\");
    CHECK(!mc_term_take_title_dirty(t));

    /* OSC 0 with fragmented multi-byte UTF-8 decodes losslessly. */
    const char utf8_osc[] = "\033]0;æøå 界\033\\";
    for (size_t i = 0; i < sizeof utf8_osc - 1; i++)
        CHECK(mc_term_feed(t, &utf8_osc[i], 1));
    CHECK(!strcmp(mc_term_title(t), "æøå 界"));
    CHECK(mc_term_take_title_dirty(t));

    /* Controls, bidi overrides, and tag chars are stripped safely. */
    FEED(t, "\033]2;ok\xe2\x80\xae\xe2\x80\x8f\xe2\x81\xa6\xf3\xa0\x81\x81\x01\x7f!\007");
    CHECK(!strcmp(mc_term_title(t), "ok!"));
    CHECK(mc_term_take_title_dirty(t));

    /* Oversized 256 KiB OSC 2 flood stays bounded with zero replies. */
    char *big = malloc(262144);
    CHECK(big);
    memset(big, 'X', 262144);
    FEED(t, "\033]2;");
    CHECK(mc_term_feed(t, big, 262144));
    FEED(t, "\033\\");
    free(big);
    CHECK(strlen(mc_term_title(t)) == MC_MAX_TITLE - 1);
    expect_bytes(&out, "");

    /* Empty OSC 2 clears title; hard reset also clears title. */
    FEED(t, "\033]2;\007");
    CHECK(!strcmp(mc_term_title(t), ""));
    FEED(t, "\033]2;temp\007");
    CHECK(!strcmp(mc_term_title(t), "temp"));
    FEED(t, "\033c");
    CHECK(!strcmp(mc_term_title(t), ""));
    expect_bytes(&out, "");
    mc_term_free(t);
}

static void check_row_invariants(const struct mc_cell *row, int cols)
{
    for (int x = 0; x < cols; x++) {
        CHECK(row[x].width <= 2);
        if (row[x].width == 2) {
            CHECK(x + 1 < cols);
            CHECK(row[x + 1].width == 0);
            x++;
        } else {
            CHECK(row[x].width == 1);
        }
    }
}

static void test_tabbar_and_render(void)
{
    struct mc_tab_info tabs[MC_MAX_TABS];
    for (int i = 0; i < MC_MAX_TABS; i++) {
        tabs[i] = (struct mc_tab_info){
            .title = (i == 0) ? "zsh" : (i == 1) ? "vim 界界界longname" : "workstation-build",
            .active = (i == 1),
            .activity = (i == 0 || i == 2),
        };
    }

    const int widths[] = {12, 20, 40, 80, 120};
    const int counts[] = {1, 2, 5, 16};
    for (size_t wi = 0; wi < sizeof widths / sizeof *widths; wi++) {
        int cols = widths[wi];
        for (size_t ci = 0; ci < sizeof counts / sizeof *counts; ci++) {
            int cnt = counts[ci];
            if (cnt == 1)
                tabs[0].active = true;
            else
                tabs[0].active = false;
            struct mc_cell cells[MC_MAX_COLS];
            struct mc_tab_layout layout;
            mc_tabbar_render(tabs, cnt, cols, true, cells, &layout);
            check_row_invariants(cells, cols);

            /* Verify hit-test matches layout bounds and never overlaps. */
            int prev_end = 0;
            for (int i = 0; i < cnt; i++) {
                if (layout.start[i] < 0)
                    continue;
                CHECK(layout.start[i] >= prev_end && layout.end[i] > layout.start[i] &&
                      layout.end[i] <= cols);
                for (int c = layout.start[i]; c < layout.end[i]; c++)
                    CHECK(mc_tabbar_hit(&layout, c) == i);
                prev_end = layout.end[i];
            }
            if (layout.plus_start >= 0) {
                CHECK(layout.plus_start >= prev_end && layout.plus_end <= cols);
                for (int c = layout.plus_start; c < layout.plus_end; c++)
                    CHECK(mc_tabbar_hit(&layout, c) == MC_TAB_HIT_NEW);
            }
            CHECK(mc_tabbar_hit(&layout, -1) == MC_TAB_HIT_NONE);
            CHECK(mc_tabbar_hit(&layout, cols) == MC_TAB_HIT_NONE);
        }
    }

    /* Verify active styling, activity indicator '*', and console + pixel rendering. */
    tabs[0] = (struct mc_tab_info){.title = "zsh", .active = false, .activity = true};
    tabs[1] = (struct mc_tab_info){.title = "vim 界", .active = true, .activity = false};
    struct mc_frame f = {.rows = 4, .cols = 40, .cells = calloc(4 * 40, sizeof(struct mc_cell))};
    CHECK(f.cells);
    for (int i = 40; i < 4 * 40; i++)
        f.cells[i] = (struct mc_cell){.chars = {' '}, .fg = {221, 221, 221}, .bg = {17, 17, 17},
                                      .width = 1};
    struct mc_tab_layout layout;
    mc_tabbar_render(tabs, 2, 40, true, f.cells, &layout);
    check_row_invariants(f.cells, 40);
    CHECK(layout.plus_start == 37 && layout.plus_end == 40);
    CHECK(f.cells[layout.start[1]].bold == 1);
    bool saw_star = false;
    for (int c = layout.start[0]; c < layout.end[0]; c++)
        if (f.cells[c].chars[0] == '*')
            saw_star = true;
    CHECK(saw_star);

    /* Console 16-color output must succeed with zero invalid '?' from valid wide chars. */
    struct capture console_out = {0};
    struct mc_frame cache = {0};
    CHECK(mc_console(&f, &cache, collect, &console_out));
    CHECK(console_out.used > 0);
    console_out.data[console_out.used] = '\0';
    CHECK(!strchr((const char *)console_out.data, '?'));
    mc_frame_free(&cache);

    /* DRM pixel rendering of composed tabbar + terminal frame succeeds cleanly. */
    struct mc_font *font = mc_font_open("monospace", 16);
    CHECK(font);
    unsigned w = (unsigned)(mc_font_width(font) * f.cols);
    unsigned h = (unsigned)(mc_font_height(font) * f.rows);
    if (h < 64)
        h = 64;
    unsigned pitch = w * 4;
    size_t bytes = (size_t)pitch * h;
    uint32_t *pix = calloc(1, bytes);
    CHECK(pix);
    CHECK(mc_pixels(font, &f, &cache, pix, w, h, pitch, bytes));
    free(pix);
    mc_frame_free(&cache);
    mc_font_free(font);

    /* Close-confirmation banner sanitizes controls and sets reverse video. */
    mc_banner_render(" Close tab 2?\x1b\x07 Enter ", 40, f.cells + 3 * 40);
    CHECK(f.cells[3 * 40].reverse && f.cells[3 * 40 + 39].reverse);
    for (int x = 0; x < 40; x++)
        CHECK(f.cells[3 * 40 + x].chars[0] != 0x1b && f.cells[3 * 40 + x].chars[0] != 0x07);
    mc_frame_free(&f);
}

static void test_tab_switch_invalidation_and_input(void)
{
    struct capture out1 = {0}, out2 = {0};
    struct mc_term *t1 = mc_term_new(4, 24, collect, &out1);
    struct mc_term *t2 = mc_term_new(4, 24, collect, &out2);
    struct mc_frame shared = {0};
    CHECK(t1 && t2);

    FEED(t1, "TAB_ONE_CONTENT");
    FEED(t2, "TAB_TWO_CONTENT");
    CHECK(mc_term_frame(t1, &shared));
    CHECK(shared.cells[4].chars[0] == 'O');
    CHECK(mc_term_frame(t2, &shared));
    CHECK(shared.cells[4].chars[0] == 'T');
    /* Switching back to t1 into the same frame buffer requires invalidation. */
    mc_term_invalidate(t1);
    CHECK(mc_term_frame(t1, &shared));
    CHECK(shared.cells[4].chars[0] == 'O');
    mc_frame_free(&shared);

    /* Verify tab shortcut matching on Norwegian layout with CapsLock/NumLock active. */
    struct mc_input *in = mc_input_new(t1, "no", NULL, NULL);
    CHECK(in);
    mc_input_sync_locks(in, true, true);
    unsigned cs = MC_CTRL | MC_SHIFT;
    CHECK(mc_input_match_key(in, KEY_LEFT, cs, cs, XKB_KEY_Left));
    CHECK(mc_input_match_key(in, KEY_RIGHT, cs, cs, XKB_KEY_Right));
    CHECK(mc_input_match_key(in, KEY_T, cs, cs, 't'));
    CHECK(mc_input_match_key(in, KEY_W, cs, cs, 'w'));
    CHECK(mc_input_match_key(in, KEY_1, cs, cs, '1'));
    CHECK(mc_input_match_key(in, KEY_9, cs, cs, '9'));
    /* Shift+Left (without Ctrl) must NOT match Ctrl+Shift+Left and still goes to app. */
    CHECK(!mc_input_match_key(in, KEY_LEFT, MC_SHIFT, cs, XKB_KEY_Left));
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_LEFT, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_LEFT, MC_RELEASE));
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_RELEASE));
    expect_bytes(&out1, CSI "1;2D");

    /* Absorbing Ctrl+Shift+Right switches to t2 without leaking release under Kitty flag 2. */
    FEED(t2, CSI ">7u");
    CHECK(mc_input_event(in, 0, KEY_LEFTCTRL, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_PRESS));
    mc_input_set_term(in, t2);
    CHECK(mc_input_absorb(in, 0, KEY_RIGHT, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_RIGHT, MC_RELEASE));
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_RELEASE));
    CHECK(mc_input_event(in, 0, KEY_LEFTCTRL, MC_RELEASE));
    CHECK(mc_input_term(in) == t2);
    /* Right arrow release must not appear in t2 output. */
    CHECK(!strstr((const char *)out2.data, "1;6:3C") && !strstr((const char *)out2.data, "1;6C"));

    /* Setting NULL term (after closing last tab) handles trailing events without crashing. */
    mc_input_set_term(in, NULL);
    CHECK(mc_input_term(in) == NULL);
    CHECK(mc_input_event(in, 0, KEY_A, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_A, MC_RELEASE));

    mc_input_free(in);
    mc_term_free(t1);
    mc_term_free(t2);
}

/* Verify that a pre-NO_NEW_PRIVS helper spawned before PR_SET_NO_NEW_PRIVS=1
 * can launch tab children via SCM_RIGHTS with NoNewPrivs=0 and fchdir(cwd_fd),
 * and that the locked-down dumpable=0 parent can still read /proc/<child>/cwd. */
static void test_pre_nnp_helper_isolation(void)
{
    char dir[] = "/tmp/mc-tabcwd-XXXXXX";
    CHECK(mkdtemp(dir));

    /* Run inside an isolated child so setting PR_SET_NO_NEW_PRIVS does not affect parent tests. */
    pid_t outer = fork();
    CHECK(outer >= 0);
    if (outer == 0) {
        CHECK(prctl(PR_SET_DUMPABLE, 0) == 0);
        int sv[2] = {-1, -1};
        CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) == 0);
        pid_t helper = fork();
        CHECK(helper >= 0);
        if (helper == 0) {
            close(sv[0]);
            char msg = 0;
            struct iovec iov = {.iov_base = &msg, .iov_len = 1};
            union {
                char buf[CMSG_SPACE(2 * sizeof(int))];
                struct cmsghdr align;
            } ctrl = {0};
            struct msghdr hdr = {.msg_iov = &iov,
                                 .msg_iovlen = 1,
                                 .msg_control = ctrl.buf,
                                 .msg_controllen = sizeof ctrl.buf};
            CHECK(recvmsg(sv[1], &hdr, MSG_CMSG_CLOEXEC) == 1);
            struct cmsghdr *cm = CMSG_FIRSTHDR(&hdr);
            CHECK(cm && cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS);
            int fds[2] = {-1, -1};
            memcpy(fds, CMSG_DATA(cm), sizeof fds);
            pid_t child = fork();
            CHECK(child >= 0);
            if (child == 0) {
                CHECK(setsid() >= 0 && ioctl(fds[0], TIOCSCTTY, 0) == 0);
                CHECK(dup2(fds[0], 0) == 0 && dup2(fds[0], 1) == 1 && dup2(fds[0], 2) == 2);
                CHECK(fchdir(fds[1]) == 0);
                close(fds[0]);
                close(fds[1]);
                close(sv[1]);
                char *argv[] = {"sh", "-c",
                                "nnp=$(awk '/^NoNewPrivs:/{print $2}' /proc/self/status); "
                                "printf 'NNP=%s DIR=%s\\n' \"$nnp\" \"$(pwd -P)\"; sleep 1",
                                NULL};
                execv("/bin/sh", argv);
                _exit(127);
            }
            close(fds[0]);
            close(fds[1]);
            CHECK(write(sv[1], &child, sizeof child) == (ssize_t)sizeof child);
            int st = 0;
            while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
            }
            close(sv[1]);
            _exit(0);
        }
        close(sv[1]);
        /* Lock down the parent identically to Excon's main process. */
        CHECK(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0);
        CHECK(prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1);

        int master = -1, slave = -1;
        CHECK(openpty(&master, &slave, NULL, NULL, NULL) == 0);
        int cwd_fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        CHECK(cwd_fd >= 0);

        char msg = 1;
        struct iovec iov = {.iov_base = &msg, .iov_len = 1};
        union {
            char buf[CMSG_SPACE(2 * sizeof(int))];
            struct cmsghdr align;
        } ctrl = {0};
        struct msghdr hdr = {.msg_iov = &iov,
                             .msg_iovlen = 1,
                             .msg_control = ctrl.buf,
                             .msg_controllen = CMSG_SPACE(2 * sizeof(int))};
        struct cmsghdr *cm = CMSG_FIRSTHDR(&hdr);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(2 * sizeof(int));
        int fds[2] = {slave, cwd_fd};
        memcpy(CMSG_DATA(cm), fds, sizeof fds);
        CHECK(sendmsg(sv[0], &hdr, MSG_NOSIGNAL) == 1);
        close(slave);
        close(cwd_fd);

        pid_t child_pid = 0;
        CHECK(read(sv[0], &child_pid, sizeof child_pid) == (ssize_t)sizeof child_pid &&
              child_pid > 0);

        char buf[256] = {0};
        size_t got = 0;
        struct pollfd p = {.fd = master, .events = POLLIN};
        while (!strchr(buf, '\n') && got + 1 < sizeof buf) {
            CHECK(poll(&p, 1, 3000) > 0);
            ssize_t n = read(master, buf + got, sizeof buf - 1 - got);
            CHECK(n > 0);
            got += (size_t)n;
        }
        char expected[PATH_MAX + 32];
        snprintf(expected, sizeof expected, "NNP=0 DIR=%s", dir);
        CHECK(strstr(buf, expected) != NULL);

        /* Verify dumpable=0 + NO_NEW_PRIVS=1 parent can read /proc/<child>/cwd. */
        char proc_cwd[64];
        snprintf(proc_cwd, sizeof proc_cwd, "/proc/%ld/cwd", (long)child_pid);
        int probed = open(proc_cwd, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        CHECK(probed >= 0);
        close(probed);

        close(master);
        close(sv[0]);
        kill(child_pid, SIGHUP);
        int hst = 0;
        while (waitpid(helper, &hst, 0) < 0 && errno == EINTR) {
        }
        _exit(0);
    }

    int st = 0;
    while (waitpid(outer, &st, 0) < 0 && errno == EINTR) {
    }
    rmdir(dir);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
}

int main(void)
{
    test_shared_clipboard();
    test_osc_titles();
    test_tabbar_and_render();
    test_tab_switch_invalidation_and_input();
    test_pre_nnp_helper_isolation();
    return 0;
}
