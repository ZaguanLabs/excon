#define _GNU_SOURCE
#include "check.h"
#include "pty/pty.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static void child(void)
{
    struct winsize size;
    CHECK(isatty(0) && isatty(1) && isatty(2));
    CHECK(tcgetsid(0) == getpid() && tcgetpgrp(0) == getpgrp());
    CHECK(fcntl(126, F_GETFD) < 0 && errno == EBADF);
    CHECK(!strcmp(getenv("TERM"), "excon") && !strcmp(getenv("EXCON"), "1"));
    CHECK(!getenv("COLUMNS") && !getenv("LINES") && !getenv("COLORTERM") &&
          !getenv("LIBSEAT_BACKEND"));
    CHECK(!ioctl(0, TIOCGWINSZ, &size) && size.ws_row == 24 && size.ws_col == 80);
    CHECK(write(1, "READY", 5) == 5);
    char c;
    CHECK(read(0, &c, 1) == 1 && c == '!');
    CHECK(!ioctl(0, TIOCGWINSZ, &size) && size.ws_row == 50 && size.ws_col == 132);
    CHECK(write(1, "RESIZED", 7) == 7);
}

static void receive(int fd, const char *expected)
{
    char bytes[256] = {0};
    size_t off = 0;
    while (!strstr(bytes, expected)) {
        struct pollfd poller = {.fd = fd, .events = POLLIN};
        CHECK(poll(&poller, 1, 3000) > 0);
        ssize_t n = read(fd, bytes + off, sizeof bytes - off - 1);
        CHECK(n > 0);
        off += (size_t)n;
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "-i")) {
        child();
        return 0;
    }
    struct mc_pty *p = calloc(1, sizeof *p);
    CHECK(p);
    CHECK(setenv("COLUMNS", "50", 1) == 0 && setenv("LINES", "40", 1) == 0 &&
          setenv("LIBSEAT_BACKEND", "logind", 1) == 0);
    CHECK(dup2(0, 126) == 126);
    CHECK(!mc_pty_open(p, "relative", 24, 80, false));
    CHECK(!mc_pty_open(p, "/tmp", 24, 80, false));
    CHECK(mc_pty_open(p, "/proc/self/exe", 24, 80, false));
    close(126);
    receive(p->fd, "READY");
    CHECK(!mc_pty_resize(p, 1, 8));
    CHECK(mc_pty_resize(p, 50, 132));
    p->start = MC_QUEUE - 1;
    CHECK(mc_pty_queue(p, "!\n", 2));
    CHECK(!mc_pty_queue(p, "x", MC_QUEUE));
    CHECK(p->length == 2 && mc_pty_flush(p) && !p->length);
    receive(p->fd, "RESIZED");
    pid_t pid = p->pid;
    mc_pty_close(p);
    CHECK(waitpid(pid, NULL, WNOHANG) == -1 && errno == ECHILD);
    CHECK(getenv("COLUMNS") && getenv("LINES"));
    free(p);
    return 0;
}
