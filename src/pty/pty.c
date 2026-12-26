#define _GNU_SOURCE
#include "pty.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pty.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static bool dimensions(int rows, int cols)
{
    return rows >= 2 && rows <= 256 && cols >= 2 && cols <= 512;
}

bool mc_pty_open_argv(struct mc_pty *p, const char *path, char *const argv[], int rows, int cols,
                      bool rgb)
{
    struct stat st;
    if (!p || !path || *path != '/' || !argv || !argv[0] || !*argv[0] || !dimensions(rows, cols) ||
        stat(path, &st) != 0 || !S_ISREG(st.st_mode) || access(path, X_OK))
        return false;
    struct winsize ws = {.ws_row = rows, .ws_col = cols};
    int master;
    pid_t parent = getpid();
    pid_t pid = forkpty(&master, NULL, NULL, &ws);
    if (pid < 0)
        return false;
    if (!pid) {
        if (prctl(PR_SET_PDEATHSIG, SIGHUP) || getppid() != parent)
            _exit(126);
        if (close_range(3, UINT_MAX, 0))
            _exit(126);
        sigset_t empty;
        sigemptyset(&empty);
        for (int i = 1; i < NSIG; i++)
            if (i != SIGKILL && i != SIGSTOP)
                signal(i, SIG_DFL);
        if (sigprocmask(SIG_SETMASK, &empty, NULL) || unsetenv("COLUMNS") || unsetenv("LINES") ||
            unsetenv("TERMCAP") || unsetenv("LIBSEAT_BACKEND") || setenv("TERM", "excon", 1) ||
            setenv("TERM_PROGRAM", "Excon", 1) || setenv("EXCON", "1", 1) ||
            (rgb ? setenv("COLORTERM", "truecolor", 1) : unsetenv("COLORTERM")))
            _exit(126);
        execv(path, argv);
        _exit(127);
    }
    p->fd = master;
    p->pid = pid;
    p->start = p->length = 0;
    int flags = fcntl(master, F_GETFL);
    if (flags < 0 || fcntl(master, F_SETFD, FD_CLOEXEC) ||
        fcntl(master, F_SETFL, flags | O_NONBLOCK)) {
        mc_pty_close(p);
        return false;
    }
    return true;
}

bool mc_pty_open(struct mc_pty *p, const char *path, int rows, int cols, bool rgb)
{
    if (!path || *path != '/')
        return false;
    const char *slash = strrchr(path, '/');
    if (!slash || !slash[1])
        return false;
    size_t len = strlen(slash + 1);
    if (len >= NAME_MAX + 1)
        return false;
    char name[NAME_MAX + 1];
    memcpy(name, slash + 1, len + 1);
    char flag[] = "-i";
    char *argv[] = {name, flag, NULL};
    return mc_pty_open_argv(p, path, argv, rows, cols, rgb);
}

bool mc_pty_queue(void *data, const char *bytes, size_t n)
{
    struct mc_pty *p = data;
    if (!n)
        return true;
    if (!bytes || n > sizeof p->queue - p->length)
        return false;
    size_t end = (p->start + p->length) % sizeof p->queue;
    size_t first = sizeof p->queue - end;
    if (first > n)
        first = n;
    memcpy(p->queue + end, bytes, first);
    memcpy(p->queue, bytes + first, n - first);
    p->length += n;
    return true;
}

enum mc_flush mc_pty_flush_status(struct mc_pty *p)
{
    while (p->length) {
        size_t n = sizeof p->queue - p->start;
        if (n > p->length)
            n = p->length;
        ssize_t written = write(p->fd, p->queue + p->start, n);
        if (written < 0 && errno == EINTR)
            continue;
        if (written < 0 && errno == EAGAIN)
            return MC_FLUSH_OK;
        if (written < 0 && (errno == EIO || errno == EPIPE))
            return MC_FLUSH_EOF;
        if (written <= 0)
            return MC_FLUSH_ERR;
        explicit_bzero(p->queue + p->start, (size_t)written);
        p->start = (p->start + written) % sizeof p->queue;
        p->length -= written;
    }
    return MC_FLUSH_OK;
}

bool mc_pty_flush(struct mc_pty *p)
{
    return mc_pty_flush_status(p) == MC_FLUSH_OK;
}

void mc_pty_cancel(struct mc_pty *p)
{
    explicit_bzero(p->queue, sizeof p->queue);
    p->start = p->length = 0;
}

bool mc_pty_resize(struct mc_pty *p, int rows, int cols)
{
    if (!dimensions(rows, cols))
        return false;
    struct winsize ws = {.ws_row = rows, .ws_col = cols};
    return ioctl(p->fd, TIOCSWINSZ, &ws) == 0;
}

bool mc_pty_close_status(struct mc_pty *p, int *status)
{
    bool have_status = false;
    int st = 0;
    if (p->pid > 0) {
        pid_t r = waitpid(p->pid, &st, WNOHANG);
        if (r == p->pid) {
            have_status = true;
            p->pid = 0;
        } else if (r < 0 && errno == ECHILD) {
            p->pid = 0;
        }
    }
    if (p->fd >= 0)
        close(p->fd);
    if (p->pid > 0) {
        /* Give a child that just closed the slave PTY a brief grace window to
         * finish exiting before SIGHUP so its real exit code is preserved. */
        for (int i = 0; i < 10 && p->pid > 0; i++) {
            nanosleep(&(struct timespec){.tv_nsec = 5000000}, NULL);
            pid_t r = waitpid(p->pid, &st, WNOHANG);
            if (r == p->pid) {
                have_status = true;
                p->pid = 0;
            } else if (r < 0 && errno == ECHILD) {
                p->pid = 0;
            }
        }
    }
    if (p->pid > 0) {
        kill(-p->pid, SIGHUP);
        kill(p->pid, SIGHUP);
        for (int i = 0; i < 50; i++) {
            pid_t r = waitpid(p->pid, &st, WNOHANG);
            if (r == p->pid) {
                have_status = true;
                p->pid = 0;
                break;
            }
            if (r < 0 && errno == ECHILD) {
                p->pid = 0;
                break;
            }
            nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
        }
        if (p->pid > 0) {
            kill(-p->pid, SIGKILL);
            kill(p->pid, SIGKILL);
            pid_t r;
            while ((r = waitpid(p->pid, &st, 0)) < 0 && errno == EINTR) {
            }
            if (r == p->pid)
                have_status = true;
        }
    }
    explicit_bzero(p, sizeof *p);
    p->fd = -1;
    if (status && have_status)
        *status = st;
    return have_status;
}

void mc_pty_close(struct mc_pty *p)
{
    (void)mc_pty_close_status(p, NULL);
}
