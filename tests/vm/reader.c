/* Synthetic TUI peer exercising Codex 0.180.0 startup probes, inline scrollback,
 * Kitty keyboard negotiation, altscreen, synchronized updates and clean teardown. */
#define _DEFAULT_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static int check_infocmp(const char *term)
{
    pid_t pid = fork();
    if (pid < 0)
        return 0;
    if (pid == 0) {
        freopen("/dev/null", "w", stdout);
        freopen("/dev/null", "w", stderr);
        execlp("infocmp", "infocmp", term, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    return waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void mark(const char *s)
{
    FILE *f = fopen("/run/result/stage", "w");
    if (!f)
        exit(1);
    fprintf(f, "%s\n", s);
    fclose(f);
}

static int expect(const char *label, const char *bytes)
{
    const char *orig = bytes;
    char got[128] = {0};
    size_t n = 0;
    while (*bytes) {
        char ch;
        struct pollfd fd = {.fd = 0, .events = POLLIN};
        if (poll(&fd, 1, 10000) != 1 || read(0, &ch, 1) != 1) {
            FILE *f = fopen("/run/result/stage", "w");
            if (f) {
                fprintf(f, "timeout at %s got=%zu\n", label, n);
                fclose(f);
            }
            return 0;
        }
        if (n < sizeof got - 1)
            got[n++] = ch;
        if (ch != *bytes++) {
            FILE *f = fopen("/run/result/stage", "w");
            if (f) {
                fprintf(f, "mismatch at %s exp=", label);
                for (const char *p = orig; *p; ++p)
                    fprintf(f, "%02x ", (unsigned char)*p);
                fprintf(f, "got=");
                for (size_t i = 0; i < n; ++i)
                    fprintf(f, "%02x ", (unsigned char)got[i]);
                fputc('\n', f);
                fclose(f);
            }
            return 0;
        }
    }
    return 1;
}

int main(void)
{
    struct termios saved, raw;
    if (tcgetattr(0, &saved) || !getenv("TERM") || strcmp(getenv("TERM"), "excon") ||
        !check_infocmp(getenv("TERM")))
        return 1;
    raw = saved;
    cfmakeraw(&raw);
    if (tcsetattr(0, TCSAFLUSH, &raw))
        return 1;
    setbuf(stdout, NULL);

    /* Codex 0.180.0 startup capability probe ordering with DA1 barrier. */
    printf("\033[H\033[?u\033[?1007$p\033[c\033[6n\033]10;?\033\\\033]11;?\033\\\033[>c");
    int ok = expect("probe", "\033[?0u\033[?1007;0$y\033[?1;2c\033[1;1R"
                             "\033]10;rgb:dddd/dddd/dddd\033\\\033]11;rgb:1111/1111/1111\033\\"
                             "\033[>0;100;0c");

    /* Inline fixed-prompt layout: 500 numbered lines above a fixed draft row. */
    if (ok) {
        printf("\033[24;1HDRAFT\033[1;20r\033[H");
        for (int i = 1; i <= 500; i++)
            printf("marker%03d   Test line\r\n", i);
        printf("\033[r");
        mark("navigate");
        ok = expect("nav", "\033[1;2D\033[1;2C\033[1;3A\033[1;3B");
    }

    /* Negotiate Kitty flags 7 (disambiguate + events + alternates) after
     * the previous synthetic chord's 60 ms hold-time release finishes. */
    if (ok) {
        usleep(150000);
        printf("\033[>7u\033[?u");
        ok = expect("push7", "\033[?7u");
    }
    if (ok) {
        mark("shiftenter");
        ok = expect("shiftenter", "\033[13;2u\033[13;2:3u\r");
    }

    /* Exercise alternate screen and synchronized update framing, then pop flags. */
    if (ok) {
        printf("\033[?1049h\033[?2026h\033[HAltScreen\033[?2026l\033[?1049l\033[<u\033[?u");
        ok = expect("pop0", "\033[?0u");
    }

    printf("\r\n");
    tcsetattr(0, TCSAFLUSH, &saved);
    if (ok)
        mark("pass");
    return !ok;
}
