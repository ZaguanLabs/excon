#define _POSIX_C_SOURCE 200809L
#include "check.h"
#include "input/keyboard.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <pty.h>
#include <sys/stat.h>
#include <unistd.h>

struct seat {
    unsigned requests, vt;
};

static void switch_vt(void *ctx, unsigned vt)
{
    struct seat *seat = ctx;
    seat->requests++;
    seat->vt = vt;
}

static bool write_all(void *ctx, const char *data, size_t len)
{
    int fd = *(int *)ctx;
    while (len) {
        ssize_t n = write(fd, data, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        data += n;
        len -= (size_t)n;
    }
    return true;
}

static void receive(int fd, const char *expected)
{
    struct capture out = {0};
    struct pollfd p = {.fd = fd, .events = POLLIN};
    while (out.used < strlen(expected)) {
        if (poll(&p, 1, 200) != 1)
            break;
        ssize_t n = read(fd, out.data + out.used, sizeof out.data - out.used);
        CHECK(n > 0);
        out.used += (size_t)n;
    }
    expect_bytes(&out, expected);
    CHECK(poll(&p, 1, 10) == 0);
}

static void tap(struct mc_input *in, unsigned code)
{
    CHECK(mc_input_event(in, 0, code, MC_PRESS));
    CHECK(mc_input_event(in, 0, code, MC_RELEASE));
}

static void raw_pty(void)
{
    int master, slave;
    struct termios attr;
    CHECK(openpty(&master, &slave, NULL, NULL, NULL) == 0);
    CHECK(tcgetattr(slave, &attr) == 0);
    cfmakeraw(&attr);
    CHECK(tcsetattr(slave, TCSANOW, &attr) == 0);
    struct seat seat = {0};
    struct mc_term *t = mc_term_new(24, 80, write_all, &master);
    CHECK(t);
    struct mc_input *in = mc_input_new(t, "us", switch_vt, &seat);
    CHECK(in);

    tap(in, KEY_LEFT);
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_PRESS));
    tap(in, KEY_LEFT);
    tap(in, KEY_RIGHT);
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_RELEASE));
    CHECK(mc_input_event(in, 0, KEY_LEFTALT, MC_PRESS));
    tap(in, KEY_UP);
    tap(in, KEY_DOWN);
    CHECK(seat.requests == 0);
    receive(slave, CSI "D" CSI "1;2D" CSI "1;2C" CSI "1;3A" CSI "1;3B");

    CHECK(mc_input_event(in, 1, KEY_LEFTCTRL, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_F1, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_F1, MC_REPEAT));
    CHECK(mc_input_event(in, 0, KEY_LEFTALT, MC_RELEASE));
    CHECK(mc_input_event(in, 0, KEY_F1, MC_RELEASE));
    CHECK(seat.requests == 1 && seat.vt == 1);
    /* Loss of the seat may swallow the physical Ctrl release. */
    CHECK(mc_input_reset(in));
    CHECK(mc_input_event(in, 1, KEY_LEFTCTRL, MC_RELEASE));
    tap(in, KEY_A);
    receive(slave, "a");

    const char query[] = CSI "?u" CSI "c" CSI ">1u";
    CHECK(write_all(&slave, query, sizeof query - 1));
    for (size_t i = 0; i < sizeof query - 1; ++i) {
        char c;
        CHECK(read(master, &c, 1) == 1);
        CHECK(mc_term_feed(t, &c, 1));
    }
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_PRESS));
    CHECK(mc_input_event(in, 1, KEY_LEFTSHIFT, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_RELEASE));
    tap(in, KEY_ENTER);
    CHECK(mc_input_event(in, 1, KEY_LEFTSHIFT, MC_RELEASE));
    tap(in, KEY_ENTER);
    receive(slave, CSI "?0u" CSI "?1;2c" CSI "13;2u\r");

    FEED(t, CSI ">7u");
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_PRESS));
    tap(in, KEY_LEFT);
    tap(in, KEY_RIGHT);
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_RELEASE));
    CHECK(mc_input_event(in, 0, KEY_LEFTALT, MC_PRESS));
    tap(in, KEY_UP);
    tap(in, KEY_DOWN);
    CHECK(mc_input_event(in, 0, KEY_LEFTALT, MC_RELEASE));
    receive(slave, CSI "1;2D" CSI "1;2:3D" CSI "1;2C" CSI "1;2:3C" CSI "1;3A" CSI "1;3:3A" CSI
                       "1;3B" CSI "1;3:3B");
    CHECK(seat.requests == 1);
    for (int i = 0; i < 80; ++i)
        FEED(t, "entry\r\n");
    const struct mc_history *history = mc_term_history(t);
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_PRESS));
    tap(in, KEY_PAGEUP);
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_RELEASE));
    CHECK(history->top == history->next - 24);
    tap(in, KEY_SLASH);
    tap(in, KEY_E);
    tap(in, KEY_X);
    tap(in, KEY_BACKSPACE);
    tap(in, KEY_N);
    tap(in, KEY_ENTER);
    CHECK(history->top == history->next - 1);
    tap(in, KEY_N);
    CHECK(history->top == history->next - 2);
    tap(in, KEY_ESC);
    CHECK(history->top == history->next);
    receive(slave, "");
    CHECK(!mc_input_event(in, MC_INPUT_SLOTS, KEY_LEFT, MC_PRESS));
    CHECK(!mc_input_event(in, 0, KEY_CNT, MC_PRESS));
    mc_input_free(in);
    mc_term_free(t);
    close(slave);
    close(master);
}

static void norwegian(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(8, 24, collect, &out);
    CHECK(t);
    struct mc_input *in = mc_input_new(t, "no", NULL, NULL);
    CHECK(in);
    tap(in, KEY_APOSTROPHE);
    tap(in, KEY_SEMICOLON);
    tap(in, KEY_LEFTBRACE);
    expect_bytes(&out, "æøå");
    CHECK(mc_input_event(in, 0, KEY_RIGHTALT, MC_PRESS));
    tap(in, KEY_2);
    tap(in, KEY_EQUAL);
    CHECK(mc_input_event(in, 0, KEY_RIGHTALT, MC_RELEASE));
    tap(in, KEY_E);
    expect_bytes(&out, "@é");

    /* PC-101 base layout key under Kitty alternates (flag 4): Ctrl+ø has base ';'(59). */
    FEED(t, CSI ">7u");
    CHECK(mc_input_event(in, 0, KEY_LEFTCTRL, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_SEMICOLON, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_SEMICOLON, MC_RELEASE));
    CHECK(mc_input_event(in, 0, KEY_LEFTCTRL, MC_RELEASE));
    expect_bytes(&out, CSI "248::59;5u" CSI "248::59;5:3u");
    mc_input_free(in);

    /* Layout variant and lock-key resilience (CapsLock/NumLock do not break shortcuts). */
    struct seat seat = {0};
    in = mc_input_new_variant(t, "no", "nodeadkeys", switch_vt, &seat);
    CHECK(in);
    FEED(t, CSI "<u");
    tap(in, KEY_CAPSLOCK);
    tap(in, KEY_NUMLOCK);
    /* Legacy Shift+Left stays CSI 1;2D even with CapsLock and NumLock active. */
    CHECK(mc_input_event(in, 25, KEY_LEFTSHIFT, MC_PRESS));
    CHECK(mc_input_event(in, 25, KEY_LEFT, MC_PRESS));
    CHECK(mc_input_event(in, 25, KEY_LEFT, MC_RELEASE));
    CHECK(mc_input_event(in, 25, KEY_LEFTSHIFT, MC_RELEASE));
    expect_bytes(&out, CSI "1;2D");
    /* Ctrl+Alt+F1 still triggers VT switch with locks enabled. */
    CHECK(mc_input_event(in, 25, KEY_LEFTCTRL, MC_PRESS));
    CHECK(mc_input_event(in, 25, KEY_LEFTALT, MC_PRESS));
    CHECK(mc_input_event(in, 25, KEY_F1, MC_PRESS));
    CHECK(mc_input_event(in, 25, KEY_F1, MC_RELEASE));
    CHECK(mc_input_event(in, 25, KEY_LEFTALT, MC_RELEASE));
    CHECK(mc_input_event(in, 25, KEY_LEFTCTRL, MC_RELEASE));
    CHECK(seat.requests == 1 && seat.vt == 1);
    expect_bytes(&out, "");

    /* Direct VT switch chord (when Ctrl+Alt were held prior to VT open) switches
     * without touching xkb_state modifiers and swallows the matching F2 release. */
    CHECK(mc_input_reset(in));
    mc_input_sync_locks(in, true, false);
    CHECK(mc_input_vt_switch(in, 0, KEY_F2));
    CHECK(mc_input_event(in, 0, KEY_F2, MC_RELEASE));
    CHECK(seat.requests == 2 && seat.vt == 2);
    CHECK(mc_input_mods(in) == 0);
    tap(in, KEY_A);
    expect_bytes(&out, "A");
    mc_input_sync_locks(in, false, false);
    tap(in, KEY_A);
    expect_bytes(&out, "a");

    /* Screensaver wake-key absorption: neither press nor subsequent release leaks,
     * even under Kitty event-reporting mode (flag 2), while modifier state stays synced. */
    FEED(t, CSI ">7u");
    CHECK(mc_input_absorb(in, 0, KEY_A, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_A, MC_RELEASE));
    expect_bytes(&out, "");
    CHECK(mc_input_absorb(in, 0, KEY_LEFTSHIFT, MC_PRESS));
    CHECK(mc_input_mods(in) == MC_SHIFT);
    CHECK(mc_input_event(in, 0, KEY_LEFTSHIFT, MC_RELEASE));
    CHECK(mc_input_mods(in) == 0);
    expect_bytes(&out, "");
    FEED(t, CSI "<u");
    tap(in, KEY_A);
    expect_bytes(&out, "a");

    /* Lock shortcut matching, VT-switch suppression while locked, and locked target routing. */
    CHECK(mc_input_match_key(in, KEY_L, MC_CTRL | MC_ALT, MC_CTRL | MC_ALT, 'l'));
    CHECK(mc_input_match_key(in, KEY_L, MC_CTRL | MC_ALT | MC_CAPS_LOCK, MC_CTRL | MC_ALT, 'l'));
    CHECK(!mc_input_match_key(in, KEY_L, MC_CTRL, MC_CTRL | MC_ALT, 'l'));
    CHECK(!mc_input_match_key(in, KEY_K, MC_CTRL | MC_ALT, MC_CTRL | MC_ALT, 'l'));

    struct capture lock_out = {0};
    struct mc_term *saver_t = mc_term_new(8, 24, collect, &lock_out);
    CHECK(saver_t);
    mc_input_set_locked(in, true);
    mc_input_set_term(in, saver_t);
    /* Ctrl+Alt+F1 and direct VT switch must be suppressed while locked. */
    unsigned prev_reqs = seat.requests;
    CHECK(mc_input_event(in, 0, KEY_LEFTCTRL, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_LEFTALT, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_F1, MC_PRESS));
    CHECK(mc_input_event(in, 0, KEY_F1, MC_RELEASE));
    CHECK(mc_input_event(in, 0, KEY_LEFTALT, MC_RELEASE));
    CHECK(mc_input_event(in, 0, KEY_LEFTCTRL, MC_RELEASE));
    CHECK(mc_input_vt_switch(in, 0, KEY_F2));
    CHECK(mc_input_event(in, 0, KEY_F2, MC_RELEASE));
    CHECK(seat.requests == prev_reqs);
    /* Typed characters go exclusively to saver_t, never to primary t. */
    tap(in, KEY_P);
    tap(in, KEY_W);
    expect_bytes(&out, "");
    expect_bytes(&lock_out, "pw");
    /* Unlock restores primary terminal and VT switching. */
    mc_input_set_locked(in, false);
    mc_input_set_term(in, t);
    CHECK(mc_input_vt_switch(in, 0, KEY_F3));
    CHECK(mc_input_event(in, 0, KEY_F3, MC_RELEASE));
    CHECK(seat.requests == prev_reqs + 1 && seat.vt == 3);
    tap(in, KEY_Z);
    expect_bytes(&out, "z");
    expect_bytes(&lock_out, "");
    mc_term_free(saver_t);

    mc_input_free(in);
    mc_term_free(t);
}

static void xkb_cache(void)
{
    char dir[] = "/tmp/mc-xkbcache-XXXXXX";
    CHECK(mkdtemp(dir));
    char *old_xdg = getenv("XDG_CACHE_HOME");
    char *saved_xdg = old_xdg ? strdup(old_xdg) : NULL;
    CHECK(setenv("XDG_CACHE_HOME", dir, 1) == 0);

    struct capture out = {0};
    struct mc_term *t = mc_term_new(8, 24, collect, &out);
    CHECK(t);

    /* Cold compile writes 0600 cache file; ordinary keys do not require compose. */
    struct mc_input *in = mc_input_new(t, "no", NULL, NULL);
    CHECK(in);
    tap(in, KEY_A);
    tap(in, KEY_ENTER);
    expect_bytes(&out, "a\r");
    mc_input_free(in);

    char sub[256], file[280];
    snprintf(sub, sizeof sub, "%s/excon", dir);
    snprintf(file, sizeof file, "%s/excon/xkb-v1", dir);
    struct stat st;
    CHECK(stat(file, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);

    /* Warm cache hit preserves Norwegian keys and lazy dead-key compose. */
    in = mc_input_new(t, "no", NULL, NULL);
    CHECK(in);
    tap(in, KEY_APOSTROPHE);
    tap(in, KEY_SEMICOLON);
    tap(in, KEY_LEFTBRACE);
    CHECK(mc_input_event(in, 0, KEY_RIGHTALT, MC_PRESS));
    tap(in, KEY_EQUAL);
    CHECK(mc_input_event(in, 0, KEY_RIGHTALT, MC_RELEASE));
    tap(in, KEY_E);
    expect_bytes(&out, "æøåé");
    mc_input_free(in);

    /* Corrupt or world-writable cache file falls back cleanly to rule compilation. */
    int fd = open(file, O_WRONLY | O_TRUNC, 0600);
    CHECK(fd >= 0 && write(fd, "bad", 3) == 3 && close(fd) == 0);
    in = mc_input_new(t, "no", NULL, NULL);
    CHECK(in);
    tap(in, KEY_A);
    expect_bytes(&out, "a");
    mc_input_free(in);
    CHECK(chmod(file, 0666) == 0);
    in = mc_input_new(t, "no", NULL, NULL);
    CHECK(in);
    mc_input_free(in);

    unlink(file);
    rmdir(sub);
    rmdir(dir);
    if (saved_xdg) {
        setenv("XDG_CACHE_HOME", saved_xdg, 1);
        free(saved_xdg);
    } else {
        unsetenv("XDG_CACHE_HOME");
    }
    mc_term_free(t);
}

int main(void)
{
    raw_pty();
    norwegian();
    xkb_cache();
}
