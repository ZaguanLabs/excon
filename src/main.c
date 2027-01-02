#define _GNU_SOURCE
#include "config/config.h"
#include "display/kms.h"
#include "display/text.h"
#include "input/devices.h"
#include "pty/pty.h"
#include "render/render.h"
#include "seat/session.h"
#include "term/tabbar.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/major.h>
#include <locale.h>
#include <poll.h>
#include <pty.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef MC_VERSION
#define MC_VERSION "0.1.0-dev"
#endif

enum channel {
    BUS,
    SIGNALS,
    HOTPLUG,
    KEYS,
    CARD,
    SAVER,
    HELPER,
    TAB_BASE,
    CHANNELS = TAB_BASE + MC_MAX_TABS
};

enum helper_op {
    HELPER_SAVER_SPAWN = 1,
    HELPER_SAVER_STOP = 2,
    HELPER_SAVER_EXITED = 3,
    HELPER_SAVER_FAILED = 4,
    HELPER_TAB_SPAWN = 5,
    HELPER_TAB_STOP = 6,
    HELPER_TAB_SPAWNED = 7,
    HELPER_TAB_EXITED = 8,
    HELPER_TAB_FAILED = 9,
};

struct helper_msg {
    uint8_t op;
    uint8_t locked;
    uint16_t token;
    int32_t value; /* wstatus on EXITED, child pid on TAB_SPAWNED */
};

struct tab {
    struct mc_pty pty;
    struct mc_term *term;
    int rows, cols;
    uint8_t slot;
    uint16_t token;
    bool via_helper;
    bool helper_exited;
    bool writing;
    bool paused_read;
    bool activity;
    int64_t stall;
};

struct prof {
    unsigned w, h, hz;
    uint64_t frames, skipped, flips;
    uint64_t fg_ns, fg_max, frame_ns, frame_max, render_ns, render_max;
    uint64_t ioctl_ns, ioctl_max, wait_ns, wait_max;
    int64_t flip_at_ns, launch_t0;
    uint64_t l_check_ns, l_font_ns, l_xkb_ns, l_seat_ns, l_drm_ns, l_pty_ns;
    uint64_t l_input_ns, l_wait_ns, l_frame1_ns, l_total_ns;
    bool launch_done;
};

struct app {
    struct mc_config config;
    struct mc_session session;
    struct tab *tabs[MC_MAX_TABS];
    struct tab *by_slot[MC_MAX_TABS];
    uint16_t slot_used;
    uint16_t next_token;
    int tab_count;
    int active_tab;
    struct mc_clipboard clipboard;
    struct mc_tab_layout tab_layout;
    struct mc_pty saver_pty;
    struct mc_term *saver_term;
    struct mc_frame frame, term_frame, saver_frame, cache[2];
    struct mc_font *font;
    struct mc_device card;
    struct mc_kms kms;
    struct mc_devices devices;
    struct libseat *seat;
    struct udev *udev;
    struct udev_monitor *monitor;
    int poll_fd, signals, helper_fd, rows, cols, pixels, exit_code;
    pid_t helper_pid;
    bool text, enabled, active, failed, done, dirty, profile, has_exit_code, fallback;
    bool saver_ready, lock_ready, saver_active, saver_locked, saver_via_helper;
    bool saver_writing, saver_paused_read, bus_pending, close_confirm, exit_after_unlock;
    int64_t next_frame, sync_end, flip_end, switching, last_input, saver_stall, lock_retry_at,
        lock_due;
    struct prof prof;
    char shell[PATH_MAX], saver_path[PATH_MAX], saver_buf[256];
    char *argv0;
    char **run_argv;
    char *saver_argv[33];
    const char *stage;
};

static int64_t clock_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int64_t prof_begin(const struct app *a)
{
    return a->profile ? clock_ns() : 0;
}

static int64_t prof_end(const struct app *a, uint64_t *sum, uint64_t *max, int64_t t0)
{
    if (!a->profile)
        return 0;
    int64_t now = clock_ns();
    uint64_t dt = now > t0 ? (uint64_t)(now - t0) : 0;
    *sum += dt;
    if (dt > *max)
        *max = dt;
    return now;
}

static int64_t clock_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static struct tab *current_tab(const struct app *a)
{
    return a->tab_count > 0 && a->active_tab >= 0 && a->active_tab < a->tab_count
               ? a->tabs[a->active_tab]
               : NULL;
}

static const char *shell_basename(const struct app *a)
{
    const char *slash = strrchr(a->shell, '/');
    return (slash && slash[1]) ? slash + 1 : "shell";
}

static bool tab_bar_visible(const struct app *a)
{
    if (a->run_argv || a->config.tab_bar == MC_TAB_BAR_NEVER)
        return false;
    if (a->config.tab_bar == MC_TAB_BAR_ALWAYS)
        return true;
    return a->tab_count > 1;
}

static int term_rows(const struct app *a)
{
    int r = a->rows - (tab_bar_visible(a) ? 1 : 0);
    return r >= 2 ? r : 2;
}

static bool watch(struct app *a, int fd, enum channel ch, int op, uint32_t events)
{
    struct epoll_event event = {.events = events, .data.u32 = (uint32_t)ch};
    return epoll_ctl(a->poll_fd, op, fd, &event) == 0;
}

static void unwatch(struct app *a, int fd)
{
    if (a->poll_fd >= 0 && fd >= 0)
        epoll_ctl(a->poll_fd, EPOLL_CTL_DEL, fd, NULL);
}

static bool listen_fd(struct app *a, int fd, enum channel ch)
{
    return watch(a, fd, ch, EPOLL_CTL_ADD, EPOLLIN);
}

static bool sync_tab_watch(struct app *a, struct tab *t)
{
    if (!t || t->pty.fd < 0)
        return true;
    uint32_t events = (t->paused_read ? 0u : EPOLLIN) | (t->writing ? EPOLLOUT : 0u);
    return watch(a, t->pty.fd, (enum channel)(TAB_BASE + t->slot), EPOLL_CTL_MOD, events);
}

static bool sync_saver_watch(struct app *a)
{
    if (a->saver_pty.fd < 0)
        return true;
    uint32_t events = (a->saver_paused_read ? 0u : EPOLLIN) | (a->saver_writing ? EPOLLOUT : 0u);
    return watch(a, a->saver_pty.fd, SAVER, EPOLL_CTL_MOD, events);
}

static bool send_helper_msg(int fd, const struct helper_msg *m, const int *pass_fds, int nfds)
{
    struct iovec iov = {.iov_base = (void *)m, .iov_len = sizeof *m};
    union {
        char buf[CMSG_SPACE(2 * sizeof(int))];
        struct cmsghdr align;
    } ctrl = {0};
    struct msghdr hdr = {.msg_iov = &iov, .msg_iovlen = 1};
    if (pass_fds && nfds > 0 && nfds <= 2) {
        size_t flen = (size_t)nfds * sizeof(int);
        hdr.msg_control = ctrl.buf;
        hdr.msg_controllen = CMSG_SPACE(flen);
        struct cmsghdr *cm = CMSG_FIRSTHDR(&hdr);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(flen);
        memcpy(CMSG_DATA(cm), pass_fds, flen);
    }
    for (;;) {
        ssize_t n = sendmsg(fd, &hdr, MSG_NOSIGNAL);
        if (n == (ssize_t)sizeof *m)
            return true;
        if (n < 0 && errno == EINTR)
            continue;
        return false;
    }
}

static bool recv_helper_msg(int fd, struct helper_msg *m, int got_fds[2], int *got_n, bool nonblock)
{
    if (got_fds) {
        got_fds[0] = -1;
        got_fds[1] = -1;
    }
    if (got_n)
        *got_n = 0;
    struct iovec iov = {.iov_base = m, .iov_len = sizeof *m};
    union {
        char buf[CMSG_SPACE(2 * sizeof(int))];
        struct cmsghdr align;
    } ctrl = {0};
    struct msghdr hdr = {.msg_iov = &iov,
                         .msg_iovlen = 1,
                         .msg_control = ctrl.buf,
                         .msg_controllen = sizeof ctrl.buf};
    int flags = MSG_CMSG_CLOEXEC | (nonblock ? MSG_DONTWAIT : 0);
    for (;;) {
        ssize_t n = recvmsg(fd, &hdr, flags);
        if (n == (ssize_t)sizeof *m) {
            int count = 0;
            for (struct cmsghdr *cm = CMSG_FIRSTHDR(&hdr); cm; cm = CMSG_NXTHDR(&hdr, cm)) {
                if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS &&
                    cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
                    size_t data_len = cm->cmsg_len - CMSG_LEN(0);
                    size_t n_in = data_len / sizeof(int);
                    const unsigned char *p = CMSG_DATA(cm);
                    for (size_t i = 0; i < n_in; i++) {
                        int rfd = -1;
                        memcpy(&rfd, p + i * sizeof(int), sizeof rfd);
                        if (got_fds && count < 2)
                            got_fds[count++] = rfd;
                        else if (rfd >= 0)
                            close(rfd);
                    }
                }
            }
            if (got_n)
                *got_n = count;
            return true;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return false;
    }
}

static void close_passed_fds(int fds[2])
{
    for (int i = 0; i < 2; i++) {
        if (fds[i] >= 0) {
            close(fds[i]);
            fds[i] = -1;
        }
    }
}

static void helper_kill_child(pid_t *child)
{
    if (*child <= 0)
        return;
    pid_t p = *child;
    kill(-p, SIGHUP);
    kill(p, SIGHUP);
    int st = 0;
    for (int i = 0; i < 20; i++) {
        pid_t r = waitpid(p, &st, WNOHANG);
        if (r == p || (r < 0 && errno == ECHILD)) {
            *child = 0;
            return;
        }
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }
    kill(-p, SIGKILL);
    kill(p, SIGKILL);
    while (waitpid(p, &st, 0) < 0 && errno == EINTR) {
    }
    *child = 0;
}

static void helper_kill_all(pid_t *saver_child, pid_t tab_pids[MC_MAX_TABS])
{
    bool any = false;
    if (*saver_child > 0) {
        kill(-*saver_child, SIGHUP);
        kill(*saver_child, SIGHUP);
        any = true;
    }
    for (int i = 0; i < MC_MAX_TABS; i++) {
        if (tab_pids[i] > 0) {
            kill(-tab_pids[i], SIGHUP);
            kill(tab_pids[i], SIGHUP);
            any = true;
        }
    }
    if (!any)
        return;

    int st = 0;
    for (int round = 0; round < 20; round++) {
        pid_t r;
        while ((r = waitpid(-1, &st, WNOHANG)) > 0) {
            if (r == *saver_child)
                *saver_child = 0;
            for (int i = 0; i < MC_MAX_TABS; i++)
                if (tab_pids[i] == r)
                    tab_pids[i] = 0;
        }
        bool alive = *saver_child > 0;
        for (int i = 0; i < MC_MAX_TABS && !alive; i++)
            if (tab_pids[i] > 0)
                alive = true;
        if (!alive)
            return;
        nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
    }

    if (*saver_child > 0) {
        kill(-*saver_child, SIGKILL);
        kill(*saver_child, SIGKILL);
        while (waitpid(*saver_child, &st, 0) < 0 && errno == EINTR) {
        }
        *saver_child = 0;
    }
    for (int i = 0; i < MC_MAX_TABS; i++) {
        if (tab_pids[i] > 0) {
            kill(-tab_pids[i], SIGKILL);
            kill(tab_pids[i], SIGKILL);
            while (waitpid(tab_pids[i], &st, 0) < 0 && errno == EINTR) {
            }
            tab_pids[i] = 0;
        }
    }
}

/* Pre-NO_NEW_PRIVS child that holds only the frozen screensaver path/argv and
 * frozen user login shell path plus a single SEQPACKET socket back to Excon.
 * This preserves PAM/unix_chkpwd unlock and normal sudo/setuid tools in tabs 2+
 * while the main Excon parser/renderer runs strictly with NO_NEW_PRIVS=1. */
static void run_helper(int sock, const char *saver_path, char *const saver_argv[],
                       const char *shell_path, bool rgb, char *argv0)
{
    (void)prctl(PR_SET_DUMPABLE, 0);
    (void)prctl(PR_SET_PDEATHSIG, SIGTERM);
    (void)prctl(PR_SET_NAME, "excon-helper");
    if (argv0) {
        size_t cap = strlen(argv0);
        const char *tag = cap >= 12 ? "excon-helper" : "exh";
        size_t n = strlen(tag);
        if (n <= cap) {
            memcpy(argv0, tag, n);
            memset(argv0 + n, 0, cap - n);
        }
    }
    if (sock != 3) {
        if (dup2(sock, 3) < 0)
            _exit(126);
        close(sock);
        sock = 3;
    }
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) {
        (void)dup2(dn, STDIN_FILENO);
        (void)dup2(dn, STDOUT_FILENO);
        (void)dup2(dn, STDERR_FILENO);
        if (dn > 2 && dn != sock)
            close(dn);
    }
    (void)close_range(4u, ~0u, 0);

    bool have_saver = saver_path && saver_path[0] == '/' && saver_argv && saver_argv[0];
    bool have_shell = false;
    char shell_name[NAME_MAX + 1] = {0};
    char shell_flag[] = "-i";
    char *shell_argv[3] = {shell_name, shell_flag, NULL};
    if (shell_path && shell_path[0] == '/') {
        const char *slash = strrchr(shell_path, '/');
        if (slash && slash[1] && strlen(slash + 1) <= NAME_MAX) {
            strcpy(shell_name, slash + 1);
            have_shell = true;
        }
    }

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGHUP);
    (void)sigprocmask(SIG_SETMASK, &mask, NULL);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (sfd < 0)
        _exit(126);

    pid_t saver_child = 0;
    pid_t tab_pids[MC_MAX_TABS] = {0};
    uint16_t tab_tokens[MC_MAX_TABS] = {0};

    for (;;) {
        struct pollfd pfds[2] = {
            {.fd = sock, .events = POLLIN},
            {.fd = sfd, .events = POLLIN},
        };
        int rc = poll(pfds, 2, -1);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pfds[1].revents & POLLIN) {
            struct signalfd_siginfo si;
            bool stop_me = false;
            while (read(sfd, &si, sizeof si) == (ssize_t)sizeof si) {
                if (si.ssi_signo == SIGCHLD) {
                    int st = 0;
                    pid_t r;
                    while ((r = waitpid(-1, &st, WNOHANG)) > 0) {
                        if (r == saver_child) {
                            saver_child = 0;
                            struct helper_msg rep = {.op = HELPER_SAVER_EXITED, .value = st};
                            (void)send_helper_msg(sock, &rep, NULL, 0);
                            continue;
                        }
                        for (int i = 0; i < MC_MAX_TABS; i++) {
                            if (tab_pids[i] == r) {
                                uint16_t tok = tab_tokens[i];
                                tab_pids[i] = 0;
                                tab_tokens[i] = 0;
                                struct helper_msg rep = {
                                    .op = HELPER_TAB_EXITED, .token = tok, .value = st};
                                (void)send_helper_msg(sock, &rep, NULL, 0);
                                break;
                            }
                        }
                    }
                } else {
                    stop_me = true;
                }
            }
            if (stop_me)
                break;
        }
        if (pfds[0].revents & (POLLHUP | POLLERR))
            break;
        if (pfds[0].revents & POLLIN) {
            struct helper_msg req = {0};
            int fds[2] = {-1, -1};
            int nfds = 0;
            if (!recv_helper_msg(sock, &req, fds, &nfds, false))
                break;
            if (req.op == HELPER_SAVER_STOP) {
                close_passed_fds(fds);
                helper_kill_child(&saver_child);
            } else if (req.op == HELPER_SAVER_SPAWN && have_saver && fds[0] >= 0) {
                int slave = fds[0];
                fds[0] = -1;
                close_passed_fds(fds);
                helper_kill_child(&saver_child);
                pid_t parent = getpid();
                pid_t pid = fork();
                if (pid < 0) {
                    close(slave);
                    struct helper_msg rep = {.op = HELPER_SAVER_FAILED};
                    (void)send_helper_msg(sock, &rep, NULL, 0);
                } else if (pid == 0) {
                    if (prctl(PR_SET_PDEATHSIG, SIGHUP) || getppid() != parent)
                        _exit(126);
                    if (setsid() < 0 || ioctl(slave, TIOCSCTTY, 0) < 0)
                        _exit(126);
                    if (dup2(slave, 0) < 0 || dup2(slave, 1) < 0 || dup2(slave, 2) < 0)
                        _exit(126);
                    (void)close_range(3u, ~0u, 0);
                    sigset_t empty;
                    sigemptyset(&empty);
                    for (int i = 1; i < NSIG; i++)
                        if (i != SIGKILL && i != SIGSTOP)
                            signal(i, SIG_DFL);
                    if (sigprocmask(SIG_SETMASK, &empty, NULL) || unsetenv("COLUMNS") ||
                        unsetenv("LINES") || unsetenv("TERMCAP") || unsetenv("LIBSEAT_BACKEND") ||
                        setenv("TERM", "excon", 1) || setenv("TERM_PROGRAM", "Excon", 1) ||
                        setenv("EXCON", "1", 1) ||
                        (rgb ? setenv("COLORTERM", "truecolor", 1) : unsetenv("COLORTERM")))
                        _exit(126);
                    if (req.locked) {
                        if (setenv("EXCON_LOCK", "1", 1))
                            _exit(126);
                    } else {
                        (void)unsetenv("EXCON_LOCK");
                        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
                            _exit(126);
                    }
                    execv(saver_path, saver_argv);
                    _exit(127);
                } else {
                    close(slave);
                    saver_child = pid;
                }
            } else if (req.op == HELPER_TAB_STOP) {
                close_passed_fds(fds);
                for (int i = 0; i < MC_MAX_TABS; i++) {
                    if (tab_tokens[i] == req.token && req.token != 0) {
                        helper_kill_child(&tab_pids[i]);
                        tab_tokens[i] = 0;
                        break;
                    }
                }
            } else if (req.op == HELPER_TAB_SPAWN && have_shell && req.token != 0 && fds[0] >= 0) {
                int slot = -1;
                bool dup_tok = false;
                for (int i = 0; i < MC_MAX_TABS; i++) {
                    if (tab_tokens[i] == req.token)
                        dup_tok = true;
                    if (slot < 0 && tab_pids[i] == 0)
                        slot = i;
                }
                if (dup_tok || slot < 0) {
                    close_passed_fds(fds);
                    struct helper_msg rep = {.op = HELPER_TAB_FAILED, .token = req.token};
                    (void)send_helper_msg(sock, &rep, NULL, 0);
                    continue;
                }
                int slave = fds[0];
                int cwd_fd = fds[1];
                fds[0] = fds[1] = -1;
                pid_t parent = getpid();
                pid_t pid = fork();
                if (pid < 0) {
                    close(slave);
                    if (cwd_fd >= 0)
                        close(cwd_fd);
                    struct helper_msg rep = {.op = HELPER_TAB_FAILED, .token = req.token};
                    (void)send_helper_msg(sock, &rep, NULL, 0);
                } else if (pid == 0) {
                    if (prctl(PR_SET_PDEATHSIG, SIGHUP) || getppid() != parent)
                        _exit(126);
                    if (setsid() < 0 || ioctl(slave, TIOCSCTTY, 0) < 0)
                        _exit(126);
                    if (dup2(slave, 0) < 0 || dup2(slave, 1) < 0 || dup2(slave, 2) < 0)
                        _exit(126);
                    bool changed_dir = (cwd_fd >= 0 && fchdir(cwd_fd) == 0);
                    (void)close_range(3u, ~0u, 0);
                    sigset_t empty;
                    sigemptyset(&empty);
                    for (int i = 1; i < NSIG; i++)
                        if (i != SIGKILL && i != SIGSTOP)
                            signal(i, SIG_DFL);
                    if (sigprocmask(SIG_SETMASK, &empty, NULL) || unsetenv("COLUMNS") ||
                        unsetenv("LINES") || unsetenv("TERMCAP") || unsetenv("LIBSEAT_BACKEND") ||
                        unsetenv("EXCON_LOCK") || (changed_dir && unsetenv("PWD")) ||
                        setenv("TERM", "excon", 1) || setenv("TERM_PROGRAM", "Excon", 1) ||
                        setenv("EXCON", "1", 1) ||
                        (rgb ? setenv("COLORTERM", "truecolor", 1) : unsetenv("COLORTERM")))
                        _exit(126);
                    execv(shell_path, shell_argv);
                    _exit(127);
                } else {
                    close(slave);
                    if (cwd_fd >= 0)
                        close(cwd_fd);
                    tab_pids[slot] = pid;
                    tab_tokens[slot] = req.token;
                    struct helper_msg rep = {
                        .op = HELPER_TAB_SPAWNED, .token = req.token, .value = (int32_t)pid};
                    (void)send_helper_msg(sock, &rep, NULL, 0);
                }
            } else {
                close_passed_fds(fds);
                if (req.op == HELPER_SAVER_SPAWN) {
                    struct helper_msg rep = {.op = HELPER_SAVER_FAILED};
                    (void)send_helper_msg(sock, &rep, NULL, 0);
                } else if (req.op == HELPER_TAB_SPAWN) {
                    struct helper_msg rep = {.op = HELPER_TAB_FAILED, .token = req.token};
                    (void)send_helper_msg(sock, &rep, NULL, 0);
                }
            }
        }
    }
    helper_kill_all(&saver_child, tab_pids);
    close(sfd);
    close(sock);
    _exit(0);
}

static bool helper_start(struct app *a)
{
    if ((!a->lock_ready && a->run_argv) || a->helper_fd >= 0)
        return true;
    int sv[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0)
        return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(sv[0]);
        close(sv[1]);
        return false;
    }
    if (pid == 0) {
        close(sv[0]);
        run_helper(sv[1], a->lock_ready ? a->saver_path : "", a->lock_ready ? a->saver_argv : NULL,
                   a->run_argv ? "" : a->shell, !a->text, a->argv0);
    }
    close(sv[1]);
    int fl = fcntl(sv[0], F_GETFL);
    if (fl < 0 || fcntl(sv[0], F_SETFL, fl | O_NONBLOCK) != 0 ||
        !listen_fd(a, sv[0], HELPER)) {
        close(sv[0]);
        kill(pid, SIGTERM);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
        }
        return false;
    }
    a->helper_fd = sv[0];
    a->helper_pid = pid;
    return true;
}

static void helper_close(struct app *a)
{
    if (a->helper_fd >= 0) {
        unwatch(a, a->helper_fd);
        close(a->helper_fd);
        a->helper_fd = -1;
    }
    if (a->helper_pid > 0) {
        kill(a->helper_pid, SIGTERM);
        while (waitpid(a->helper_pid, NULL, 0) < 0 && errno == EINTR) {
        }
        a->helper_pid = 0;
    }
    for (int i = 0; i < a->tab_count; i++) {
        if (a->tabs[i]->via_helper)
            a->tabs[i]->helper_exited = true;
    }
}

static void set_close_confirm(struct app *a, bool on)
{
    if (a->close_confirm == on)
        return;
    a->close_confirm = on;
    a->devices.close_confirm = on;
    struct tab *cur = current_tab(a);
    if (!on && cur && cur->term)
        mc_term_invalidate(cur->term);
    a->dirty = true;
}

static bool sync_tabs_geometry(struct app *a, bool zoom_delay)
{
    int trows = term_rows(a);
    int cols = a->cols;
    a->devices.top_rows = tab_bar_visible(a) ? 1 : 0;
    bool any_resized = false;
    for (int i = 0; i < a->tab_count; i++) {
        struct tab *t = a->tabs[i];
        if (t->rows == trows && t->cols == cols)
            continue;
        if (!mc_term_resize(t->term, trows, cols) ||
            (t->pty.fd >= 0 && !mc_pty_resize(&t->pty, trows, cols)))
            return false;
        t->rows = trows;
        t->cols = cols;
        any_resized = true;
    }
    if (any_resized) {
        a->dirty = true;
        if (zoom_delay && a->kms.shown && !a->text)
            a->next_frame = clock_ms() + 25;
    }
    return true;
}

static int find_tab_index(const struct app *a, const struct tab *t)
{
    for (int i = 0; i < a->tab_count; i++)
        if (a->tabs[i] == t)
            return i;
    return -1;
}

static int find_tab_by_token(const struct app *a, uint16_t token)
{
    if (!token)
        return -1;
    for (int i = 0; i < a->tab_count; i++)
        if (a->tabs[i]->via_helper && a->tabs[i]->token == token)
            return i;
    return -1;
}

static int alloc_tab_slot(struct app *a)
{
    for (int i = 0; i < MC_MAX_TABS; i++) {
        if (!(a->slot_used & (uint16_t)(1u << i))) {
            a->slot_used |= (uint16_t)(1u << i);
            return i;
        }
    }
    return -1;
}

static uint16_t alloc_tab_token(struct app *a)
{
    for (int tries = 0; tries < 65536; tries++) {
        a->next_token++;
        if (a->next_token == 0)
            a->next_token = 1;
        if (find_tab_by_token(a, a->next_token) < 0)
            return a->next_token;
    }
    return 1;
}

static int open_proc_cwd(pid_t pid)
{
    if (pid <= 0)
        return -1;
    char path[64];
    int n = snprintf(path, sizeof path, "/proc/%ld/cwd", (long)pid);
    if (n <= 0 || (size_t)n >= sizeof path)
        return -1;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
        close(fd);
        return -1;
    }
    return fd;
}

static int open_tab_cwd(const struct tab *t)
{
    if (!t)
        return -1;
    if (t->pty.fd >= 0) {
        pid_t fg = tcgetpgrp(t->pty.fd);
        if (fg > 0) {
            int fd = open_proc_cwd(fg);
            if (fd >= 0)
                return fd;
        }
    }
    return open_proc_cwd(t->pty.pid);
}

static void tab_switch(struct app *a, int index)
{
    if (index < 0 || index >= a->tab_count)
        return;
    set_close_confirm(a, false);
    if (index == a->active_tab)
        return;
    struct tab *old = current_tab(a);
    if (old && old->term)
        (void)mc_term_focus(old->term, false);
    a->active_tab = index;
    a->devices.repeat = 0;
    struct tab *cur = a->tabs[index];
    cur->activity = false;
    mc_term_invalidate(cur->term);
    if (!a->saver_locked) {
        (void)mc_term_focus(cur->term, true);
        if (a->devices.input)
            mc_input_set_term(a->devices.input, cur->term);
    }
    a->sync_end = 0;
    a->dirty = true;
}

static bool tab_open(struct app *a)
{
    if (a->run_argv || a->helper_fd < 0 || a->tab_count >= MC_MAX_TABS)
        return false;
    int slot = alloc_tab_slot(a);
    if (slot < 0)
        return false;
    struct tab *t = calloc(1, sizeof *t);
    if (!t) {
        a->slot_used &= (uint16_t)~(1u << slot);
        return false;
    }
    t->pty.fd = -1;
    t->slot = (uint8_t)slot;

    int new_count = a->tab_count + 1;
    bool will_bar = a->config.tab_bar == MC_TAB_BAR_ALWAYS ||
                    (a->config.tab_bar == MC_TAB_BAR_AUTO && new_count > 1);
    int trows = a->rows - (will_bar ? 1 : 0);
    if (trows < 2)
        trows = 2;

    t->term = mc_term_new(trows, a->cols, mc_pty_queue, &t->pty);
    if (!t->term ||
        !mc_term_limits(t->term, a->config.lines, (size_t)a->config.mib * 1024 * 1024)) {
        mc_term_free(t->term);
        free(t);
        a->slot_used &= (uint16_t)~(1u << slot);
        return false;
    }
    mc_term_shortcuts(t->term, a->config.copy, a->config.paste);
    mc_term_set_clipboard(t->term, &a->clipboard);
    t->rows = trows;
    t->cols = a->cols;

    int cwd_fd = open_tab_cwd(current_tab(a));
    struct winsize ws = {.ws_row = (unsigned short)trows, .ws_col = (unsigned short)a->cols};
    int master = -1, slave = -1;
    if (openpty(&master, &slave, NULL, NULL, &ws) != 0) {
        if (cwd_fd >= 0)
            close(cwd_fd);
        mc_term_free(t->term);
        free(t);
        a->slot_used &= (uint16_t)~(1u << slot);
        return false;
    }
    int fl = fcntl(master, F_GETFL);
    if (fl < 0 || fcntl(master, F_SETFD, FD_CLOEXEC) != 0 ||
        fcntl(slave, F_SETFD, FD_CLOEXEC) != 0 || fcntl(master, F_SETFL, fl | O_NONBLOCK) != 0) {
        close(master);
        close(slave);
        if (cwd_fd >= 0)
            close(cwd_fd);
        mc_term_free(t->term);
        free(t);
        a->slot_used &= (uint16_t)~(1u << slot);
        return false;
    }

    uint16_t tok = alloc_tab_token(a);
    struct helper_msg req = {.op = HELPER_TAB_SPAWN, .token = tok};
    int pass[2] = {slave, cwd_fd};
    int nfds = cwd_fd >= 0 ? 2 : 1;
    bool sent = send_helper_msg(a->helper_fd, &req, pass, nfds);
    close(slave);
    if (cwd_fd >= 0)
        close(cwd_fd);
    if (!sent || !listen_fd(a, master, (enum channel)(TAB_BASE + slot))) {
        close(master);
        if (sent) {
            struct helper_msg stop = {.op = HELPER_TAB_STOP, .token = tok};
            (void)send_helper_msg(a->helper_fd, &stop, NULL, 0);
        }
        mc_term_free(t->term);
        free(t);
        a->slot_used &= (uint16_t)~(1u << slot);
        return false;
    }

    t->pty.fd = master;
    t->token = tok;
    t->via_helper = true;
    a->tabs[a->tab_count++] = t;
    a->by_slot[slot] = t;
    (void)sync_tabs_geometry(a, false);
    tab_switch(a, a->tab_count - 1);
    return true;
}

static void tab_close(struct app *a, int index, bool kill_child)
{
    if (index < 0 || index >= a->tab_count)
        return;
    set_close_confirm(a, false);
    struct tab *t = a->tabs[index];
    a->by_slot[t->slot] = NULL;
    a->slot_used &= (uint16_t)~(1u << t->slot);

    if (t->pty.fd >= 0)
        unwatch(a, t->pty.fd);
    if (t->via_helper) {
        if (t->pty.fd >= 0)
            close(t->pty.fd);
        if (kill_child && !t->helper_exited && a->helper_fd >= 0) {
            struct helper_msg req = {.op = HELPER_TAB_STOP, .token = t->token};
            (void)send_helper_msg(a->helper_fd, &req, NULL, 0);
        }
        explicit_bzero(&t->pty, sizeof t->pty);
        t->pty.fd = -1;
    } else {
        int child_status = 0;
        if (mc_pty_close_status(&t->pty, &child_status) && a->run_argv && !a->has_exit_code) {
            if (WIFEXITED(child_status)) {
                a->exit_code = WEXITSTATUS(child_status);
                a->has_exit_code = true;
            } else if (WIFSIGNALED(child_status)) {
                a->exit_code = 128 + WTERMSIG(child_status);
                a->has_exit_code = true;
            }
        }
    }

    for (int i = index; i + 1 < a->tab_count; i++)
        a->tabs[i] = a->tabs[i + 1];
    a->tabs[--a->tab_count] = NULL;
    a->devices.repeat = 0;

    if (a->tab_count == 0) {
        a->active_tab = 0;
        if (a->saver_locked) {
            a->exit_after_unlock = true;
            if (a->devices.input && a->saver_term)
                mc_input_set_term(a->devices.input, a->saver_term);
        } else {
            a->done = true;
            if (a->devices.input)
                mc_input_set_term(a->devices.input, NULL);
        }
    } else {
        bool switched = false;
        if (index < a->active_tab) {
            a->active_tab--;
        } else if (index == a->active_tab) {
            if (a->active_tab >= a->tab_count)
                a->active_tab = a->tab_count - 1;
            switched = true;
        }
        if (switched) {
            struct tab *cur = a->tabs[a->active_tab];
            cur->activity = false;
            mc_term_invalidate(cur->term);
            if (!a->saver_locked) {
                if (a->devices.input)
                    mc_input_set_term(a->devices.input, cur->term);
                (void)mc_term_focus(cur->term, true);
            }
        }
    }

    mc_term_free(t->term);
    explicit_bzero(t, sizeof *t);
    free(t);

    if (a->tab_count > 0) {
        (void)sync_tabs_geometry(a, false);
        a->sync_end = 0;
        a->dirty = true;
    }
}

static void on_tab_action(void *ctx, enum mc_tab_action action, int arg)
{
    struct app *a = ctx;
    if (a->saver_locked || a->saver_active || a->done)
        return;
    switch (action) {
    case MC_TAB_NEW:
        (void)tab_open(a);
        break;
    case MC_TAB_PREV:
        if (a->tab_count > 1)
            tab_switch(a, (a->active_tab + a->tab_count - 1) % a->tab_count);
        break;
    case MC_TAB_NEXT:
        if (a->tab_count > 1)
            tab_switch(a, (a->active_tab + 1) % a->tab_count);
        break;
    case MC_TAB_GOTO:
        if (arg >= 0 && arg < a->tab_count)
            tab_switch(a, arg);
        break;
    case MC_TAB_CLOSE_REQ:
        if (!a->run_argv && a->tab_count > 0)
            set_close_confirm(a, true);
        break;
    case MC_TAB_CLOSE_CONFIRM:
        if (a->close_confirm && a->tab_count > 0)
            tab_close(a, a->active_tab, true);
        break;
    case MC_TAB_CLOSE_CANCEL:
        set_close_confirm(a, false);
        break;
    case MC_TAB_BAR_CLICK: {
        int hit = mc_tabbar_hit(&a->tab_layout, arg);
        if (hit == MC_TAB_HIT_NEW)
            (void)tab_open(a);
        else if (hit >= 0 && hit < a->tab_count)
            tab_switch(a, hit);
        break;
    }
    }
}

static void saver_close_pty(struct app *a, bool stop_helper)
{
    if (a->saver_pty.fd >= 0) {
        unwatch(a, a->saver_pty.fd);
        if (a->saver_via_helper) {
            close(a->saver_pty.fd);
            a->saver_pty.fd = -1;
            a->saver_pty.pid = 0;
            mc_pty_cancel(&a->saver_pty);
            if (stop_helper && a->helper_fd >= 0) {
                struct helper_msg req = {.op = HELPER_SAVER_STOP};
                (void)send_helper_msg(a->helper_fd, &req, NULL, 0);
            }
        } else {
            mc_pty_close(&a->saver_pty);
        }
    } else if (!a->saver_via_helper && a->saver_pty.pid > 0) {
        mc_pty_close(&a->saver_pty);
    }
    a->saver_active = false;
    a->saver_via_helper = false;
    a->saver_writing = false;
    a->saver_paused_read = false;
    a->saver_stall = 0;
}

static void saver_show_failclosed(struct app *a, int64_t now)
{
    if (!a->saver_term)
        a->saver_term = mc_term_new(a->rows, a->cols, mc_pty_queue, &a->saver_pty);
    if (a->saver_term) {
        static const char msg[] =
            "\033[?25l\033[0m\033[2J\033[H\033[1;31mSCREEN LOCKED\033[0m\r\n"
            "Restarting lock screen...\r\n";
        (void)mc_term_feed(a->saver_term, msg, sizeof msg - 1);
        mc_input_set_term(a->devices.input, a->saver_term);
    }
    a->lock_retry_at = now + 500;
    a->sync_end = 0;
    a->dirty = true;
}

static void saver_stop(struct app *a, int64_t now)
{
    bool was_active = a->saver_active || a->saver_locked;
    saver_close_pty(a, true);
    if (a->saver_term) {
        mc_term_free(a->saver_term);
        a->saver_term = NULL;
    }
    mc_frame_free(&a->saver_frame);
    a->saver_locked = false;
    a->lock_retry_at = 0;
    a->lock_due = 0;
    a->devices.screensaver = false;
    a->devices.locked = false;
    a->devices.lock_req = false;
    a->devices.woke = false;
    a->devices.wake_motion = 0.0;
    struct tab *cur = current_tab(a);
    if (a->devices.input) {
        mc_input_set_locked(a->devices.input, false);
        if (cur && cur->term)
            mc_input_set_term(a->devices.input, cur->term);
    }
    if (a->exit_after_unlock || a->tab_count == 0) {
        a->done = true;
        return;
    }
    a->last_input = now;
    if (was_active) {
        if (cur && cur->term)
            mc_term_invalidate(cur->term);
        a->sync_end = 0;
        a->next_frame = 0;
        a->dirty = true;
    }
}

/* Suspend the screensaver child across seat pause/VT disable while preserving
 * a->saver_locked so resume immediately re-locks before exposing any tab. */
static void saver_suspend(struct app *a)
{
    a->lock_due = 0;
    saver_close_pty(a, true);
    if (!a->saver_locked) {
        if (a->saver_term) {
            mc_term_free(a->saver_term);
            a->saver_term = NULL;
        }
        mc_frame_free(&a->saver_frame);
        a->devices.screensaver = false;
        a->devices.woke = false;
        a->devices.wake_motion = 0.0;
    }
}

static void saver_start(struct app *a, int64_t now, bool locked, bool seamless)
{
    if (locked ? !a->lock_ready : !a->saver_ready)
        return;
    if (a->saver_active || !a->active || a->switching || (a->tab_count == 0 && !a->saver_locked))
        return;
    set_close_confirm(a, false);
    if (locked) {
        a->lock_due = 0;
        a->saver_locked = true;
        a->devices.locked = true;
        a->devices.screensaver = true;
        a->devices.pointer = false;
        a->devices.woke = false;
        a->devices.wake_motion = 0.0;
        a->devices.repeat = 0;
        mc_input_set_locked(a->devices.input, true);
    }
    if (a->saver_term) {
        mc_term_free(a->saver_term);
        a->saver_term = NULL;
    }
    a->saver_term = mc_term_new(a->rows, a->cols, mc_pty_queue, &a->saver_pty);
    if (!a->saver_term || !mc_term_limits(a->saver_term, 1, 64 * 1024)) {
        if (locked)
            saver_show_failclosed(a, now);
        else
            saver_stop(a, now);
        return;
    }

    if (locked) {
        mc_input_set_term(a->devices.input, a->saver_term);
        struct winsize ws = {.ws_row = (unsigned short)a->rows,
                             .ws_col = (unsigned short)a->cols};
        int master = -1, slave = -1;
        if (a->helper_fd < 0 || openpty(&master, &slave, NULL, NULL, &ws) != 0) {
            saver_show_failclosed(a, now);
            return;
        }
        int fl = fcntl(master, F_GETFL);
        if (fl < 0 || fcntl(master, F_SETFD, FD_CLOEXEC) != 0 ||
            fcntl(slave, F_SETFD, FD_CLOEXEC) != 0 || fcntl(master, F_SETFL, fl | O_NONBLOCK) != 0) {
            close(master);
            close(slave);
            saver_show_failclosed(a, now);
            return;
        }
        struct helper_msg req = {.op = HELPER_SAVER_SPAWN, .locked = 1};
        bool sent = send_helper_msg(a->helper_fd, &req, &slave, 1);
        close(slave);
        if (!sent || !listen_fd(a, master, SAVER)) {
            close(master);
            saver_show_failclosed(a, now);
            return;
        }
        a->saver_pty.fd = master;
        a->saver_pty.pid = 0;
        a->saver_pty.start = a->saver_pty.length = 0;
        a->saver_via_helper = true;
        a->saver_active = true;
        a->lock_retry_at = 0;
        a->sync_end = 0;
        if (!seamless)
            a->dirty = true;
        return;
    }

    if (!mc_pty_open_argv(&a->saver_pty, a->saver_path, a->saver_argv, a->rows, a->cols, !a->text) ||
        !listen_fd(a, a->saver_pty.fd, SAVER)) {
        saver_stop(a, now);
        return;
    }
    a->saver_via_helper = false;
    a->saver_active = true;
    a->devices.screensaver = true;
    a->devices.pointer = false;
    a->devices.woke = false;
    a->devices.wake_motion = 0.0;
    a->devices.repeat = 0;
    a->sync_end = 0;
    a->dirty = true;
}

/* Escalate an unlocked grace-period screensaver into locked mode without
 * exposing any terminal or flashing a blank frame. */
static void saver_escalate_lock(struct app *a, int64_t now)
{
    a->lock_due = 0;
    a->saver_locked = true;
    a->devices.locked = true;
    a->devices.screensaver = true;
    a->devices.woke = false;
    a->devices.repeat = 0;
    mc_input_set_locked(a->devices.input, true);
    saver_close_pty(a, false);
    saver_start(a, now, true, true);
}

static bool read_tab_pty(struct app *a, struct tab *t);

static void handle_helper(struct app *a, int64_t now)
{
    struct helper_msg rep = {0};
    while (a->helper_fd >= 0 && recv_helper_msg(a->helper_fd, &rep, NULL, NULL, true)) {
        if (rep.op == HELPER_SAVER_EXITED) {
            if (a->saver_locked) {
                if (WIFEXITED(rep.value) && WEXITSTATUS(rep.value) == 0) {
                    saver_stop(a, now);
                } else {
                    saver_close_pty(a, false);
                    saver_show_failclosed(a, now);
                }
            } else {
                saver_stop(a, now);
            }
        } else if (rep.op == HELPER_SAVER_FAILED && a->saver_locked) {
            saver_close_pty(a, false);
            saver_show_failclosed(a, now);
        } else if (rep.op == HELPER_TAB_SPAWNED) {
            int idx = find_tab_by_token(a, rep.token);
            if (idx >= 0)
                a->tabs[idx]->pty.pid = (pid_t)rep.value;
        } else if (rep.op == HELPER_TAB_EXITED || rep.op == HELPER_TAB_FAILED) {
            int idx = find_tab_by_token(a, rep.token);
            if (idx >= 0) {
                struct tab *t = a->tabs[idx];
                t->helper_exited = true;
                if (rep.op == HELPER_TAB_EXITED)
                    (void)read_tab_pty(a, t);
                idx = find_tab_by_token(a, rep.token);
                if (idx >= 0)
                    tab_close(a, idx, false);
            }
        }
    }
}

static bool console_write(void *ctx, const char *data, size_t length)
{
    (void)ctx;
    return mc_text_write(data, length);
}

static bool frame_matches_cache(const struct mc_frame *f, const struct mc_frame *c)
{
    if (!f->cells || !c->cells || f->rows != c->rows || f->cols != c->cols ||
        f->cursor != c->cursor ||
        (f->cursor && (f->cursor_row != c->cursor_row || f->cursor_col != c->cursor_col)))
        return false;
    size_t total = (size_t)f->rows * (size_t)f->cols;
    size_t cur = (f->cursor && f->cursor_row >= 0 && f->cursor_col >= 0 &&
                  f->cursor_row < f->rows && f->cursor_col < f->cols)
                     ? (size_t)f->cursor_row * (size_t)f->cols + (size_t)f->cursor_col
                     : total;
    if (cur && memcmp(f->cells, c->cells, cur * sizeof *f->cells) != 0)
        return false;
    if (cur == total)
        return true;
    struct mc_cell expected = f->cells[cur];
    expected.reverse = !expected.reverse;
    return memcmp(&expected, &c->cells[cur], sizeof expected) == 0 &&
           (cur + 1 == total ||
            memcmp(f->cells + cur + 1, c->cells + cur + 1, (total - cur - 1) * sizeof *f->cells) ==
                0);
}

static bool ensure_frame_size(struct mc_frame *f, int rows, int cols)
{
    if (f->cells && f->rows == rows && f->cols == cols)
        return true;
    struct mc_cell *cells = calloc((size_t)rows * (size_t)cols, sizeof *cells);
    if (!cells)
        return false;
    free(f->cells);
    *f = (struct mc_frame){.rows = rows, .cols = cols, .cells = cells};
    return true;
}

static bool show(struct app *a, int64_t now)
{
    bool show_saver = (a->saver_active || a->saver_locked) && a->saver_term;
    struct tab *cur = current_tab(a);
    if (!show_saver && (!cur || !cur->term))
        return true;

    struct mc_frame *f = show_saver ? &a->saver_frame : &a->frame;
    int64_t t0 = prof_begin(a);
    if (show_saver) {
        if (!mc_term_frame(a->saver_term, f))
            return false;
    } else {
        bool bar = tab_bar_visible(a);
        bool compose = bar || a->close_confirm;
        if (!compose) {
            if (!mc_term_frame(cur->term, f))
                return false;
        } else {
            if (!mc_term_frame(cur->term, &a->term_frame) ||
                !ensure_frame_size(f, a->rows, a->cols))
                return false;
            int top_off = bar ? 1 : 0;
            if (bar) {
                struct mc_tab_info info[MC_MAX_TABS];
                const char *fallback = shell_basename(a);
                for (int i = 0; i < a->tab_count; i++) {
                    const char *title = mc_term_title(a->tabs[i]->term);
                    info[i] = (struct mc_tab_info){
                        .title = (title && title[0]) ? title : fallback,
                        .active = (i == a->active_tab),
                        .activity = a->tabs[i]->activity,
                    };
                }
                mc_tabbar_render(info, a->tab_count, a->cols, !a->run_argv && a->helper_fd >= 0,
                                 f->cells, &a->tab_layout);
            }
            int copy_rows = a->term_frame.rows;
            if (copy_rows > a->rows - top_off)
                copy_rows = a->rows - top_off;
            if (copy_rows > 0 && a->term_frame.cols == a->cols) {
                memcpy(f->cells + (size_t)top_off * (size_t)a->cols, a->term_frame.cells,
                       (size_t)copy_rows * (size_t)a->cols * sizeof *f->cells);
            }
            f->cursor = a->term_frame.cursor && !a->close_confirm;
            f->cursor_row = a->term_frame.cursor_row + top_off;
            f->cursor_col = a->term_frame.cursor_col;
            if (a->close_confirm) {
                char msg[96];
                if (a->tab_count == 1)
                    snprintf(msg, sizeof msg,
                             " Close last tab (exits Excon)? Enter confirms, Esc cancels ");
                else
                    snprintf(msg, sizeof msg, " Close tab %d? Enter confirms, Esc cancels ",
                             a->active_tab + 1);
                mc_banner_render(msg, a->cols, f->cells + (size_t)(a->rows - 1) * (size_t)a->cols);
            }
        }
    }
    prof_end(a, &a->prof.frame_ns, &a->prof.frame_max, t0);
    struct mc_devices *d = &a->devices;
    int ptr_idx = -1;
    struct mc_cell ptr_saved = {0};
    if (!show_saver && d->pointer && d->x >= 0 && d->y >= 0 && d->x < a->cols &&
        d->y < a->rows) {
        int px = (int)d->x;
        ptr_idx = (int)d->y * a->cols + px;
        if (!f->cells[ptr_idx].width && px > 0)
            ptr_idx--;
        ptr_saved = f->cells[ptr_idx];
        f->cells[ptr_idx].reverse = !f->cells[ptr_idx].reverse;
        f->cells[ptr_idx].underline = 1;
    }
    bool ok = true;
    if (a->text) {
        ok = mc_console(f, &a->cache[0], console_write, NULL);
        if (ok && a->profile)
            a->prof.frames++;
    } else {
        if (a->kms.shown && frame_matches_cache(f, &a->cache[a->kms.next ^ 1])) {
            if (a->profile)
                a->prof.skipped++;
            a->dirty = false;
            a->sync_end = 0;
            if (ptr_idx >= 0)
                f->cells[ptr_idx] = ptr_saved;
            return true;
        }
        unsigned index = a->kms.next;
        struct mc_buffer *b = &a->kms.buffers[index];
        drmModeModeInfo *m = &a->kms.mode;
        int64_t r0 = prof_begin(a);
        ok = mc_pixels(a->font, f, &a->cache[index], b->pixels, m->hdisplay, m->vdisplay, b->pitch,
                       b->bytes);
        if (ok)
            prof_end(a, &a->prof.render_ns, &a->prof.render_max, r0);
        if (ok) {
            int64_t p0 = prof_begin(a);
            if (!mc_kms_present(&a->kms)) {
                a->stage = "DRM present";
                ok = false;
            } else if (a->profile) {
                int64_t p1 = prof_end(a, &a->prof.ioctl_ns, &a->prof.ioctl_max, p0);
                a->prof.frames++;
                if (a->kms.pending)
                    a->prof.flip_at_ns = p1;
            }
        }
        if (ok)
            a->flip_end = now + 2000;
    }
    if (ptr_idx >= 0)
        f->cells[ptr_idx] = ptr_saved;
    if (!ok)
        return false;
    a->next_frame = a->text ? now + 20 : 0;
    a->dirty = false;
    a->sync_end = 0;
    return true;
}

static bool geometry(struct app *a)
{
    int rows, cols;
    if (a->text) {
        if (!mc_text_size(&rows, &cols))
            return false;
    } else {
        rows = a->kms.mode.vdisplay / mc_font_height(a->font);
        cols = a->kms.mode.hdisplay / mc_font_width(a->font);
        if (rows > MC_MAX_ROWS)
            rows = MC_MAX_ROWS;
        if (cols > MC_MAX_COLS)
            cols = MC_MAX_COLS;
    }
    if (rows < 3 || cols < 12)
        return false;
    bool resized = (a->rows != rows || a->cols != cols);
    a->rows = rows;
    a->cols = cols;
    if (!sync_tabs_geometry(a, resized))
        return false;
    if (resized && (a->saver_active || a->saver_locked) && a->saver_term &&
        (!mc_term_resize(a->saver_term, rows, cols) ||
         (a->saver_pty.fd >= 0 && !mc_pty_resize(&a->saver_pty, rows, cols)))) {
        if (!a->saver_locked)
            saver_stop(a, clock_ms());
    }
    a->devices.x = cols / 2;
    a->devices.y = rows / 2;
    a->devices.cell_w = a->text ? 9 : mc_font_width(a->font);
    a->devices.cell_h = a->text ? 18 : mc_font_height(a->font);
    mc_frame_free(&a->cache[0]);
    mc_frame_free(&a->cache[1]);
    a->dirty = true;
    return true;
}

static bool zoom(struct app *a)
{
    struct tab *cur = current_tab(a);
    if (!cur || !cur->term)
        return true;
    int change = mc_term_zoom(cur->term);
    if (!change || a->text)
        return true;
    int size;
    if (mc_font_bitmap(a->font)) {
        int base = mc_font_base_height(a->font);
        int cur_scale = mc_font_height(a->font) / base;
        int next = change == 2 ? 1 : cur_scale + change;
        if (next < 1 || next > 3 || next == cur_scale)
            return true;
        size = next * base;
    } else {
        size = change == 2 ? a->config.pixels : a->pixels + change;
    }
    if (size < 8 || size > 48 || size == a->pixels)
        return true;
    struct mc_font *font = mc_font_open(a->config.font, size);
    if (!font)
        return true;
    if (mc_font_width(font) * 12 > a->kms.mode.hdisplay ||
        mc_font_height(font) * 3 > a->kms.mode.vdisplay) {
        mc_font_free(font);
        return true;
    }
    mc_font_free(a->font);
    a->font = font;
    a->pixels = size;
    return geometry(a);
}

static void release(struct app *a, bool active)
{
    set_close_confirm(a, false);
    saver_suspend(a);
    if (a->card.fd >= 0) {
        unwatch(a, a->card.fd);
        if (!mc_kms_stop(&a->kms, active))
            a->failed = true;
        if (!mc_close_device(a->seat, &a->card))
            a->failed = true;
    }
    if (a->text && a->session.text && active)
        mc_text_end();
    if (a->devices.panel.input)
        unwatch(a, libinput_get_fd(a->devices.panel.input));
    if (!mc_devices_stop(&a->devices))
        a->failed = true;
    if (a->monitor) {
        unwatch(a, udev_monitor_get_fd(a->monitor));
        a->monitor = udev_monitor_unref(a->monitor);
    }
    mc_frame_free(&a->cache[0]);
    mc_frame_free(&a->cache[1]);
    a->active = false;
}

static void enable(struct libseat *seat, void *ctx)
{
    (void)seat;
    struct app *a = ctx;
    a->enabled = true;
}

static void disable(struct libseat *seat, void *ctx)
{
    struct app *a = ctx;
    a->enabled = false;
    a->switching = 0;
    struct tab *cur = current_tab(a);
    if (a->active && cur && cur->term && !mc_term_focus(cur->term, false))
        a->failed = true;
    release(a, false);
    if (libseat_disable_seat(seat))
        a->failed = true;
}

static bool input_start(struct app *a)
{
    if (!mc_panel_open(&a->devices.panel, a->seat, a->udev, true))
        return false;
    mc_devices_sync(&a->devices);
    return listen_fd(a, libinput_get_fd(a->devices.panel.input), KEYS);
}

static bool monitor_start(struct app *a)
{
    a->stage = "device monitoring";
    a->monitor = udev_monitor_new_from_netlink(a->udev, "udev");
    return a->monitor &&
           udev_monitor_filter_add_match_subsystem_devtype(a->monitor, "input", NULL) >= 0 &&
           (a->text ||
            udev_monitor_filter_add_match_subsystem_devtype(a->monitor, "drm", NULL) >= 0) &&
           udev_monitor_enable_receiving(a->monitor) >= 0 &&
           listen_fd(a, udev_monitor_get_fd(a->monitor), HOTPLUG);
}

static bool change(struct app *a)
{
    struct udev_device *d = udev_monitor_receive_device(a->monitor);
    if (!d)
        return errno == EAGAIN;
    const char *sub = udev_device_get_subsystem(d), *name = udev_device_get_sysname(d);
    const char *action = udev_device_get_action(d);
    bool drm = sub && !strcmp(sub, "drm");
    bool rebuild = name && !strncmp(name, "event", 5) && action &&
                   (!strcmp(action, "add") || !strcmp(action, "remove"));
    udev_device_unref(d);
    if (drm) {
        a->stage = "DRM topology change";
        return false;
    }
    if (rebuild) {
        a->stage = "input hotplug";
        if (a->devices.panel.input)
            unwatch(a, libinput_get_fd(a->devices.panel.input));
        if (!mc_devices_stop(&a->devices) || !input_start(a))
            return false;
        a->devices.screensaver = a->saver_active || a->saver_locked;
        a->devices.locked = a->saver_locked;
        a->devices.close_confirm = a->close_confirm;
        a->devices.top_rows = tab_bar_visible(a) ? 1 : 0;
        mc_input_set_locked(a->devices.input, a->saver_locked);
        if (a->saver_locked && a->saver_term)
            mc_input_set_term(a->devices.input, a->saver_term);
        else if (current_tab(a) && current_tab(a)->term)
            mc_input_set_term(a->devices.input, current_tab(a)->term);
        a->stage = "session";
    }
    return true;
}

static void switch_vt(void *ctx, unsigned vt)
{
    struct app *a = ctx;
    if (!a->enabled || a->saver_locked || vt == a->session.vt || a->switching)
        return;
    /* The kernel can hand off scanout before logind's pause signal reaches
     * our bus. Defer presentation without treating a request as a grant. */
    a->switching = clock_ms() + 500;
    a->bus_pending = true;
    if (libseat_switch_session(a->seat, (int)vt) < 0) {
        a->stage = "VT switch";
        a->failed = true;
    }
}

static bool read_tab_pty(struct app *a, struct tab *t)
{
    if (!t || t->pty.fd < 0)
        return true;
    bool is_active = (t == current_tab(a));
    /* Cap each read to 4 KiB (N_TTY_BUF_SIZE) so even worst-case query reply
     * amplification (~15x from DECRQSS SGR -> ~60 KiB) fits with >2x headroom
     * inside MC_QUEUE/2 (128 KiB) before backpressure pauses EPOLLIN. */
    char bytes[4096];
    int64_t limit = clock_ms() + (is_active ? 3 : 2);
    for (int i = 0; i <= 256; i++) {
        if (t->pty.length > MC_QUEUE / 2) {
            if (!t->paused_read) {
                t->paused_read = true;
                if (!sync_tab_watch(a, t))
                    return false;
            }
            break;
        }
        if (i == 256 || (i && (i & 7) == 0 && clock_ms() >= limit))
            break;
        ssize_t n = read(t->pty.fd, bytes, sizeof bytes);
        if (n == 0 || (n < 0 && errno == EIO)) {
            int idx = find_tab_index(a, t);
            if (idx >= 0)
                tab_close(a, idx, !t->helper_exited);
            return true;
        }
        if (n < 0)
            return errno == EAGAIN || errno == EINTR;
        if (!mc_term_feed(t->term, bytes, (size_t)n)) {
            if (a->tab_count > 1) {
                int idx = find_tab_index(a, t);
                if (idx >= 0)
                    tab_close(a, idx, true);
                return true;
            }
            return false;
        }
        bool title_changed = mc_term_take_title_dirty(t->term);
        if (!a->saver_active && !a->saver_locked) {
            if (is_active) {
                a->dirty = true;
                if (!mc_term_sync(t->term))
                    a->sync_end = 0;
            } else {
                if (title_changed && tab_bar_visible(a))
                    a->dirty = true;
                if (!t->activity) {
                    t->activity = true;
                    if (tab_bar_visible(a))
                        a->dirty = true;
                }
            }
        }
    }
    return true;
}

static void read_saver_pty(struct app *a, int64_t now)
{
    if (!a->saver_active || a->saver_pty.fd < 0)
        return;
    /* 4 KiB matches N_TTY_BUF_SIZE while staying well within the MC_QUEUE/2
     * (128 KiB) worst-case query reply amplification headroom (~15x). */
    char bytes[4096];
    int64_t limit = now + 3;
    for (int i = 0; i <= 256; i++) {
        if (a->saver_pty.length > MC_QUEUE / 2) {
            if (!a->saver_paused_read) {
                a->saver_paused_read = true;
                if (!sync_saver_watch(a)) {
                    if (a->saver_locked)
                        saver_close_pty(a, false);
                    else
                        saver_stop(a, clock_ms());
                }
            }
            break;
        }
        if (i == 256 || (i && (i & 7) == 0 && clock_ms() >= limit))
            break;
        ssize_t n = read(a->saver_pty.fd, bytes, sizeof bytes);
        if (n == 0 || (n < 0 && errno == EIO)) {
            if (a->saver_locked)
                saver_close_pty(a, false);
            else
                saver_stop(a, clock_ms());
            return;
        }
        if (n < 0) {
            if (errno != EAGAIN && errno != EINTR) {
                if (a->saver_locked)
                    saver_close_pty(a, false);
                else
                    saver_stop(a, clock_ms());
            }
            return;
        }
        if (!mc_term_feed(a->saver_term, bytes, (size_t)n)) {
            if (a->saver_locked) {
                saver_close_pty(a, true);
                saver_show_failclosed(a, clock_ms());
            } else {
                saver_stop(a, clock_ms());
            }
            return;
        }
        a->dirty = true;
        if (!mc_term_sync(a->saver_term))
            a->sync_end = 0;
    }
}

static void send_saver_pty(struct app *a, int64_t now)
{
    if (!a->saver_active || a->saver_pty.fd < 0)
        return;
    size_t before = a->saver_pty.length;
    enum mc_flush st = mc_pty_flush_status(&a->saver_pty);
    if (st != MC_FLUSH_OK) {
        if (a->saver_locked)
            saver_close_pty(a, false);
        else
            saver_stop(a, now);
        return;
    }
    if (before != a->saver_pty.length || !a->saver_pty.length)
        a->saver_stall = 0;
    bool waiting = a->saver_pty.length != 0;
    if (waiting && !a->saver_stall)
        a->saver_stall = now + 5000;
    if (a->saver_stall && a->saver_stall <= now) {
        mc_pty_cancel(&a->saver_pty);
        a->saver_stall = 0;
        waiting = false;
    }
    bool resume = a->saver_paused_read && a->saver_pty.length <= MC_QUEUE / 4;
    if (waiting != a->saver_writing || resume) {
        a->saver_writing = waiting;
        if (resume)
            a->saver_paused_read = false;
        if (!sync_saver_watch(a)) {
            if (a->saver_locked)
                saver_close_pty(a, false);
            else
                saver_stop(a, now);
        }
    }
}

static bool send_tab_pty(struct app *a, struct tab *t, int64_t now)
{
    if (!t || t->pty.fd < 0)
        return true;
    size_t before = t->pty.length;
    enum mc_flush st = mc_pty_flush_status(&t->pty);
    if (st == MC_FLUSH_EOF) {
        int idx = find_tab_index(a, t);
        if (idx >= 0)
            tab_close(a, idx, !t->helper_exited);
        return true;
    }
    if (st == MC_FLUSH_ERR) {
        if (a->tab_count > 1) {
            int idx = find_tab_index(a, t);
            if (idx >= 0)
                tab_close(a, idx, true);
            return true;
        }
        return false;
    }
    if (before != t->pty.length || !t->pty.length)
        t->stall = 0;
    bool waiting = t->pty.length != 0;
    if (waiting && !t->stall)
        t->stall = now + 5000;
    if (t->stall && t->stall <= now) {
        /* Cancel a stalled outgoing transfer cleanly rather than dropping half
         * a sequence or hanging seat control. */
        mc_pty_cancel(&t->pty);
        t->stall = 0;
        waiting = false;
    }
    bool resume = t->paused_read && t->pty.length <= MC_QUEUE / 4;
    if (waiting != t->writing || resume) {
        t->writing = waiting;
        if (resume)
            t->paused_read = false;
        if (!sync_tab_watch(a, t))
            return false;
    }
    return true;
}

static int64_t earlier(int64_t a, int64_t b)
{
    return a && a < b ? a : b;
}

/* Briefly coalesce the child's initial startup output (shell prompt or TUI
 * capability probe + first screen) before the first scanout so Frame #1 shows
 * live content immediately without flashing a blank screen. */
static bool wait_initial_output(struct app *a, int64_t spawn_ms)
{
    int64_t hard_end = spawn_ms + 40;
    int64_t settle_end = 0;

    for (;;) {
        if (libseat_dispatch(a->seat, 0) < 0 || a->failed)
            return false;
        if (a->done || !a->enabled || a->switching || a->tab_count == 0)
            return true;

        struct tab *t0 = a->tabs[0];
        size_t q_before = t0->pty.length;
        a->dirty = false;
        if (!read_tab_pty(a, t0))
            return false;
        if (a->done || a->tab_count == 0)
            return true;
        t0 = a->tabs[0];
        bool replied = t0->pty.length > q_before;
        int64_t now = clock_ms();
        if (!send_tab_pty(a, t0, now))
            return false;
        if (a->done || a->tab_count == 0)
            return true;

        if (a->dirty) {
            if (replied || mc_term_sync(t0->term))
                settle_end = 0;
            else
                settle_end = now + 1;
        }

        int64_t due = hard_end;
        if (settle_end && settle_end < due)
            due = settle_end;
        if (now >= due)
            return true;

        int timeout = (int)(due - now);
        struct epoll_event events[CHANNELS];
        int n = epoll_wait(a->poll_fd, events, CHANNELS, timeout);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return false;
        if (n == 0)
            return true;

        uint32_t ready[CHANNELS] = {0};
        for (int i = 0; i < n; i++)
            ready[events[i].data.u32] |= events[i].events;
        if (ready[BUS] & (EPOLLHUP | EPOLLERR))
            return false;
        if (ready[BUS])
            continue;
        if (ready[SIGNALS]) {
            struct signalfd_siginfo sig;
            if (read(a->signals, &sig, sizeof sig) != sizeof sig)
                return false;
            if (sig.ssi_signo == SIGWINCH) {
                if (a->text && !geometry(a))
                    return false;
            } else if (sig.ssi_signo == SIGCHLD) {
                if (a->tab_count > 0 && !a->tabs[0]->via_helper &&
                    sig.ssi_pid == (unsigned)a->tabs[0]->pty.pid &&
                    (sig.ssi_code == CLD_EXITED || sig.ssi_code == CLD_KILLED ||
                     sig.ssi_code == CLD_DUMPED)) {
                    if (!read_tab_pty(a, a->tabs[0]))
                        return false;
                    if (a->tab_count > 0)
                        tab_close(a, 0, false);
                    return true;
                }
            } else {
                a->done = true;
                return true;
            }
            continue;
        }
        if ((ready[HOTPLUG] | ready[CARD] | ready[KEYS]) & (EPOLLERR | EPOLLHUP))
            return false;
        if (ready[HOTPLUG]) {
            if (!change(a))
                return false;
            continue;
        }
        if (ready[KEYS]) {
            struct tab *cur = current_tab(a);
            size_t kq_before = cur ? cur->pty.length : 0;
            int64_t key_now = clock_ms();
            if (!mc_devices_read(&a->devices, cur ? cur->term : NULL, &a->config, a->rows, a->cols,
                                 key_now))
                return false;
            if (a->done)
                return true;
            cur = current_tab(a);
            bool typed = cur && cur->pty.length > kq_before;
            if (cur && !send_tab_pty(a, cur, key_now))
                return false;
            if (typed || a->switching || a->tab_count > 1) {
                a->last_input = key_now;
                return true;
            }
        }
    }
}

static bool acquire(struct app *a)
{
    bool fresh_pty = a->tab_count > 0 && a->tabs[0]->pty.fd < 0;
    bool prof_launch = a->profile && !a->prof.launch_done;
    if (prof_launch && a->prof.launch_t0) {
        int64_t now_ns = clock_ns();
        uint64_t used = a->prof.l_check_ns;
        uint64_t elapsed = now_ns > a->prof.launch_t0 ? (uint64_t)(now_ns - a->prof.launch_t0) : 0;
        a->prof.l_seat_ns = elapsed > used ? elapsed - used : 0;
    }

    a->stage = "foreground VT ownership";
    if (!mc_foreground(&a->session, true))
        return false;

    int64_t t_drm = prof_launch ? clock_ns() : 0;
    if (!a->text) {
        a->stage = "DRM output";
        if (!mc_open_card(a->seat, a->udev, &a->card) ||
            !mc_kms_probe_mode(&a->kms, a->card.fd, a->config.max_refresh) ||
            !listen_fd(a, a->card.fd, CARD))
            return false;
        a->prof.w = a->kms.mode.hdisplay;
        a->prof.h = a->kms.mode.vdisplay;
        a->prof.hz = a->kms.mode.vrefresh;
    }
    a->stage = "geometry";
    if (!geometry(a))
        return false;
    if (prof_launch)
        a->prof.l_drm_ns = (uint64_t)(clock_ns() - t_drm);

    if (fresh_pty) {
        /* Launch the initial child immediately once the exact grid geometry is
         * known so shell/app startup runs in parallel with buffer allocation
         * and input setup. */
        struct tab *t0 = a->tabs[0];
        int64_t t_pty = prof_launch ? clock_ns() : 0;
        a->stage = "interactive PTY";
        bool opened = a->run_argv ? mc_pty_open_argv(&t0->pty, a->shell, a->run_argv, t0->rows,
                                                     t0->cols, !a->text)
                                  : mc_pty_open(&t0->pty, a->shell, t0->rows, t0->cols, !a->text);
        if (!opened || !listen_fd(a, t0->pty.fd, (enum channel)(TAB_BASE + t0->slot)))
            return false;
        /* Fork the frozen pre-NO_NEW_PRIVS helper before locking down Excon so
         * PAM unlock (exconsaver --lock) and additional tab shells (sudo/su)
         * remain fully functional while Excon runs under PR_SET_NO_NEW_PRIVS. */
        if (!helper_start(a))
            return false;
        /* Lock down the parent parser/renderer after spawning the initial child
         * and helper so Excon itself can never gain privileges via exec. */
        if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
            return false;
        int64_t spawn_ms = clock_ms();
        if (prof_launch)
            a->prof.l_pty_ns = (uint64_t)(clock_ns() - t_pty);

        if (!a->text) {
            int64_t t_buf = prof_launch ? clock_ns() : 0;
            a->stage = "DRM buffer";
            if (!mc_kms_alloc_buffer(&a->kms, 0))
                return false;
            if (prof_launch)
                a->prof.l_drm_ns += (uint64_t)(clock_ns() - t_buf);
        }

        int64_t t_in = prof_launch ? clock_ns() : 0;
        if (!monitor_start(a))
            return false;
        a->stage = "seat keyboard";
        if (!input_start(a))
            return false;
        if (prof_launch)
            a->prof.l_input_ns = (uint64_t)(clock_ns() - t_in);

        int64_t t_wait = prof_launch ? clock_ns() : 0;
        a->stage = "initial output";
        if (!wait_initial_output(a, spawn_ms))
            return false;
        if (prof_launch)
            a->prof.l_wait_ns = (uint64_t)(clock_ns() - t_wait);
        if (a->done || !a->enabled) {
            if (prof_launch && a->done) {
                int64_t done_ns = clock_ns();
                a->prof.l_total_ns =
                    done_ns > a->prof.launch_t0 ? (uint64_t)(done_ns - a->prof.launch_t0) : 0;
                a->prof.launch_done = true;
            }
            return true;
        }

        int64_t t_f1 = prof_launch ? clock_ns() : 0;
        if (a->text) {
            a->stage = "text console";
            if (!mc_text_begin())
                return false;
            a->session.text = true;
        }
        a->stage = "first frame";
        if (!a->switching && !show(a, clock_ms()))
            return false;
        if (prof_launch) {
            int64_t done_ns = clock_ns();
            a->prof.l_frame1_ns = (uint64_t)(done_ns - t_f1);
            a->prof.l_total_ns =
                done_ns > a->prof.launch_t0 ? (uint64_t)(done_ns - a->prof.launch_t0) : 0;
            a->prof.launch_done = true;
        }
        if (!a->text) {
            a->stage = "DRM backbuffer";
            if (!mc_kms_alloc_buffer(&a->kms, 1))
                return false;
        }
        if (a->switching)
            a->dirty = true;
    } else {
        /* VT switch resume: paint the active terminal immediately before
         * allocating the backbuffer or re-attaching input devices. */
        if (a->text) {
            a->stage = "text console";
            if (!mc_text_begin())
                return false;
            a->session.text = true;
        } else {
            a->stage = "DRM buffer";
            if (!mc_kms_alloc_buffer(&a->kms, 0))
                return false;
        }
        a->stage = "first frame";
        struct tab *cur = current_tab(a);
        if (a->saver_locked) {
            a->active = true;
            saver_start(a, clock_ms(), true, false);
            if (!show(a, clock_ms()))
                return false;
        } else {
            if (cur && cur->term) {
                mc_term_invalidate(cur->term);
                if (a->devices.input)
                    mc_input_set_term(a->devices.input, cur->term);
                if (!mc_term_focus(cur->term, true))
                    return false;
            }
            if (!show(a, clock_ms()))
                return false;
        }
        if (!a->text) {
            a->stage = "DRM backbuffer";
            if (!mc_kms_alloc_buffer(&a->kms, 1))
                return false;
        }
        if (!monitor_start(a))
            return false;
        a->stage = "seat keyboard";
        if (!input_start(a))
            return false;
    }

    a->active = true;
    a->last_input = clock_ms();
    a->stage = "session";
    return true;
}

static bool loop(struct app *a)
{
    bool bus_ready = true;
    while (!a->done) {
        if (bus_ready || a->bus_pending) {
            bus_ready = false;
            a->bus_pending = false;
            if (libseat_dispatch(a->seat, 0) < 0 || a->failed)
                return false;
        }
        if (a->enabled && !a->active) {
            if (!acquire(a))
                return false;
            bus_ready = true;
            continue;
        }
        int64_t now = clock_ms(), due = INT64_MAX;
        struct mc_devices *d = &a->devices;
        if (a->switching && now >= a->switching) {
            if (!mc_foreground(&a->session, true))
                return false;
            a->switching = 0;
        }
        due = earlier(a->switching, due);
        if (a->active && !a->switching && d->repeat) {
            if (now >= d->repeat) {
                if (!mc_input_event(d->input, d->slot, d->code, MC_REPEAT))
                    return false;
                d->repeat = now + 1000 / a->config.rate;
                a->last_input = now;
                a->dirty = true;
            }
            due = earlier(d->repeat, due);
        }
        for (int s = 0; s < MC_MAX_TABS && !a->done; s++) {
            struct tab *t = a->by_slot[s];
            if (!t)
                continue;
            if (!send_tab_pty(a, t, now))
                return false;
            if (a->by_slot[s])
                due = earlier(a->by_slot[s]->stall, due);
        }
        if (a->done)
            break;
        send_saver_pty(a, now);
        due = earlier(a->saver_stall, due);
        if (a->saver_locked && !a->saver_active && a->lock_retry_at && a->active && !a->switching) {
            if (now >= a->lock_retry_at)
                saver_start(a, now, true, false);
            else
                due = earlier(a->lock_retry_at, due);
        }
        if (a->saver_active && !a->saver_locked && a->lock_due && a->active && !a->switching) {
            if (now >= a->lock_due)
                saver_escalate_lock(a, now);
            else
                due = earlier(a->lock_due, due);
        }
        if (a->saver_ready && !a->saver_active && !a->saver_locked && a->active && !a->switching &&
            a->tab_count > 0) {
            int64_t saver_due = a->last_input + (int64_t)a->config.screensaver_timeout * 1000;
            if (now >= saver_due) {
                bool lock_now =
                    a->config.screensaver_lock && a->config.screensaver_lock_delay == 0;
                saver_start(a, now, lock_now, false);
                if (a->saver_active && !lock_now && a->config.screensaver_lock &&
                    a->config.screensaver_lock_delay > 0) {
                    a->lock_due = now + (int64_t)a->config.screensaver_lock_delay * 1000;
                    due = earlier(a->lock_due, due);
                }
            } else {
                due = earlier(saver_due, due);
            }
        }
        if (a->active && !a->switching) {
            if (!a->saver_locked && !zoom(a))
                return false;
            struct tab *cur = current_tab(a);
            struct mc_term *view = ((a->saver_active || a->saver_locked) && a->saver_term)
                                       ? a->saver_term
                                       : (cur ? cur->term : NULL);
            if (a->kms.pending) {
                if (now >= a->flip_end) {
                    a->stage = "page flip timeout";
                    return false;
                }
                due = earlier(a->flip_end, due);
            } else if (a->dirty && view) {
                if (mc_term_sync(view) && !a->sync_end)
                    a->sync_end = now + 145;
                int64_t at = mc_term_sync(view) ? a->sync_end : a->next_frame;
                if (now >= at) {
                    int64_t f0 = prof_begin(a);
                    bool fg = mc_foreground(&a->session, true);
                    prof_end(a, &a->prof.fg_ns, &a->prof.fg_max, f0);
                    if (!fg || !show(a, now)) {
                        if (mc_foreground(&a->session, true))
                            return false;
                        a->switching = now + 500;
                        due = earlier(a->switching, due);
                    }
                    if (a->kms.pending)
                        due = earlier(a->flip_end, due);
                } else
                    due = earlier(at, due);
            }
        }
        now = clock_ms();
        int timeout = -1;
        if (due != INT64_MAX) {
            int64_t diff = due > now ? due - now : 0;
            timeout = diff > INT_MAX ? INT_MAX : (int)diff;
        }
        struct epoll_event events[CHANNELS];
        int n = epoll_wait(a->poll_fd, events, CHANNELS, timeout);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return false;
        uint32_t ready[CHANNELS] = {0};
        for (int i = 0; i < n; i++) {
            if (events[i].data.u32 < CHANNELS)
                ready[events[i].data.u32] |= events[i].events;
        }
        if (ready[BUS] & (EPOLLHUP | EPOLLERR))
            return false;
        if (ready[BUS]) {
            bus_ready = true;
            continue;
        }
        if (ready[SIGNALS]) {
            struct signalfd_siginfo sig;
            while (!a->done) {
                ssize_t sr = read(a->signals, &sig, sizeof sig);
                if (sr < 0 && errno == EAGAIN)
                    break;
                if (sr != (ssize_t)sizeof sig)
                    return false;
                if (sig.ssi_signo == SIGWINCH) {
                    if (a->active && a->text && !geometry(a))
                        return false;
                } else if (sig.ssi_signo == SIGCHLD) {
                    if (sig.ssi_code == CLD_EXITED || sig.ssi_code == CLD_KILLED ||
                        sig.ssi_code == CLD_DUMPED) {
                        bool handled = false;
                        for (int i = 0; i < a->tab_count; i++) {
                            if (!a->tabs[i]->via_helper &&
                                sig.ssi_pid == (unsigned)a->tabs[i]->pty.pid) {
                                struct tab *t = a->tabs[i];
                                if (!read_tab_pty(a, t))
                                    return false;
                                int idx = find_tab_index(a, t);
                                if (idx >= 0)
                                    tab_close(a, idx, false);
                                handled = true;
                                break;
                            }
                        }
                        if (!handled && a->saver_active && !a->saver_via_helper &&
                            sig.ssi_pid == (unsigned)a->saver_pty.pid) {
                            saver_stop(a, clock_ms());
                        } else if (!handled && a->helper_pid > 0 &&
                                   sig.ssi_pid == (unsigned)a->helper_pid) {
                            int64_t h_now = clock_ms();
                            helper_close(a);
                            if (a->saver_locked) {
                                saver_close_pty(a, false);
                                saver_show_failclosed(a, h_now);
                            }
                        }
                    }
                } else {
                    a->done = true;
                }
            }
            continue;
        }
        if ((ready[HOTPLUG] | ready[CARD] | ready[KEYS]) & (EPOLLERR | EPOLLHUP))
            return false;
        if (ready[HOTPLUG]) {
            if (!change(a))
                return false;
            continue;
        }
        if (ready[KEYS]) {
            d->activity = false;
            d->woke = false;
            d->lock_req = false;
            int64_t key_now = clock_ms();
            struct tab *cur = current_tab(a);
            struct mc_term *ptr_term = (a->saver_locked && a->saver_term)
                                           ? a->saver_term
                                           : (cur ? cur->term : NULL);
            if (!mc_devices_read(d, ptr_term, &a->config, a->rows, a->cols, key_now))
                return false;
            if (d->activity)
                a->last_input = key_now;
            if (a->done)
                break;
            if (d->lock_req && a->lock_ready && !a->saver_locked) {
                if (a->saver_active)
                    saver_escalate_lock(a, key_now);
                else
                    saver_start(a, key_now, true, false);
            } else if (a->saver_active && !a->saver_locked && d->woke) {
                saver_stop(a, key_now);
            } else if (!a->saver_active && !a->saver_locked) {
                a->dirty = true;
            }
        }
        if (ready[HELPER] & (EPOLLIN | EPOLLHUP | EPOLLERR)) {
            int64_t h_now = clock_ms();
            if (ready[HELPER] & EPOLLIN)
                handle_helper(a, h_now);
            if (ready[HELPER] & (EPOLLHUP | EPOLLERR)) {
                helper_close(a);
                if (a->saver_locked) {
                    saver_close_pty(a, false);
                    saver_show_failclosed(a, h_now);
                }
            }
            if (a->done)
                break;
        }
        if (ready[CARD]) {
            bool was_pending = a->kms.pending;
            if (!mc_kms_dispatch(&a->kms)) {
                a->stage = "DRM dispatch";
                return false;
            }
            if (a->profile && was_pending && !a->kms.pending && a->prof.flip_at_ns) {
                prof_end(a, &a->prof.wait_ns, &a->prof.wait_max, a->prof.flip_at_ns);
                a->prof.flips++;
                a->prof.flip_at_ns = 0;
            }
        }
        for (int s = 0; s < MC_MAX_TABS && !a->done; s++) {
            if ((ready[TAB_BASE + s] & (EPOLLIN | EPOLLERR | EPOLLHUP)) && a->by_slot[s]) {
                if (!read_tab_pty(a, a->by_slot[s]))
                    return false;
            }
        }
        if (ready[SAVER] & (EPOLLIN | EPOLLERR | EPOLLHUP))
            read_saver_pty(a, clock_ms());
    }
    return !a->failed;
}

static bool prepare(struct app *a)
{
    a->stage = "event loop";
    sigset_t mask;
    sigemptyset(&mask);
    static const uint8_t sigs[] = {SIGTERM, SIGHUP, SIGINT, SIGTSTP, SIGWINCH, SIGCHLD, SIGQUIT};
    for (size_t i = 0; i < sizeof sigs; i++)
        sigaddset(&mask, sigs[i]);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) || signal(SIGCHLD, SIG_DFL) == SIG_ERR)
        return false;
    a->poll_fd = epoll_create1(EPOLL_CLOEXEC);
    a->signals = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (a->poll_fd < 0 || a->signals < 0 || !listen_fd(a, a->signals, SIGNALS))
        return false;
    a->stage = "logind seat control";
    if (setenv("LIBSEAT_BACKEND", "logind", 1) || setenv("XDG_SESSION_ID", a->session.id, 1) ||
        unsetenv("XDG_SESSION_TYPE") || unsetenv("DBUS_SYSTEM_BUS_ADDRESS"))
        return false;
    static const struct libseat_seat_listener listener = {enable, disable};
    a->udev = udev_new();
    return a->udev && (a->seat = libseat_open_seat(&listener, a)) &&
           listen_fd(a, libseat_get_fd(a->seat), BUS);
}

static bool finish(struct app *a)
{
    a->exit_after_unlock = false;
    saver_stop(a, clock_ms());
    /* Close helper-owned tab PTYs first, then stop the helper so all remaining
     * helper children receive SIGHUP and are reaped together in parallel. */
    for (int i = a->tab_count - 1; i >= 0; i--) {
        if (a->tabs[i]->via_helper)
            tab_close(a, i, false);
    }
    helper_close(a);
    release(a, a->enabled && mc_foreground(&a->session, true));
    if (a->seat && libseat_close_seat(a->seat))
        a->failed = true;
    if (a->enabled && !mc_foreground(&a->session, false)) {
        fprintf(stderr, "VT restoration not verified after %s.\n", a->stage);
        a->stage = "VT restoration";
        a->failed = true;
    }
    while (a->tab_count > 0)
        tab_close(a, a->tab_count - 1, true);
    if (a->signals >= 0)
        close(a->signals);
    if (a->poll_fd >= 0)
        close(a->poll_fd);
    mc_input_free(a->devices.input);
    mc_clipboard_free(&a->clipboard);
    mc_frame_free(&a->term_frame);
    mc_frame_free(&a->frame);
    for (int i = 0; i < 2; i++)
        mc_frame_free(&a->cache[i]);
    mc_font_free(a->font);
    if (a->udev)
        udev_unref(a->udev);
    if (a->profile && a->prof.launch_done) {
        fprintf(stderr,
                "Excon launch (total=%5.2f ms: check=%.2f [font=%.2f xkb=%.2f] seat=%.2f "
                "drm=%.2f pty=%.2f input=%.2f wait=%.2f frame1=%.2f)\n",
                (double)a->prof.l_total_ns / 1e6, (double)a->prof.l_check_ns / 1e6,
                (double)a->prof.l_font_ns / 1e6, (double)a->prof.l_xkb_ns / 1e6,
                (double)a->prof.l_seat_ns / 1e6, (double)a->prof.l_drm_ns / 1e6,
                (double)a->prof.l_pty_ns / 1e6, (double)a->prof.l_input_ns / 1e6,
                (double)a->prof.l_wait_ns / 1e6, (double)a->prof.l_frame1_ns / 1e6);
    }
    if (a->profile && (a->prof.frames || a->prof.skipped)) {
        uint64_t f = a->prof.frames ? a->prof.frames : 1;
        uint64_t fl = a->prof.flips ? a->prof.flips : 1;
        uint64_t all = a->prof.frames + a->prof.skipped;
        if (!all)
            all = 1;
        fprintf(stderr,
                "Excon profile (%ux%u @ %u Hz, grid=%dx%d, frames=%llu, skipped=%llu, "
                "flips=%llu)\n",
                a->prof.w, a->prof.h, a->prof.hz, a->cols, a->rows,
                (unsigned long long)a->prof.frames, (unsigned long long)a->prof.skipped,
                (unsigned long long)a->prof.flips);
        const struct {
            const char *name;
            uint64_t sum, div, max;
        } rows[] = {
            {"mc_foreground", a->prof.fg_ns, all, a->prof.fg_max},
            {"mc_term_frame", a->prof.frame_ns, all, a->prof.frame_max},
            {"mc_pixels    ", a->prof.render_ns, f, a->prof.render_max},
            {"drmPageFlip  ", a->prof.ioctl_ns, f, a->prof.ioctl_max},
            {"vblank wait  ", a->prof.wait_ns, fl, a->prof.wait_max},
        };
        for (size_t i = 0; i < sizeof rows / sizeof *rows; i++)
            fprintf(stderr, "  %s : avg=%6.1f us  max=%6.1f us\n", rows[i].name,
                    (double)rows[i].sum / (double)rows[i].div / 1000.0,
                    (double)rows[i].max / 1000.0);
    }
    free(a->session.id);
    return !a->failed;
}

static bool executable_file(const char *path)
{
    struct stat st;
    return path && *path == '/' && stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
           access(path, X_OK) == 0;
}

static bool resolve_command(const char *cmd, char out[PATH_MAX])
{
    if (!cmd || !*cmd || !strcmp(cmd, ".") || !strcmp(cmd, ".."))
        return false;
    if (strchr(cmd, '/')) {
        if (*cmd == '/') {
            if (strlen(cmd) >= PATH_MAX || !executable_file(cmd))
                return false;
            strcpy(out, cmd);
            return true;
        }
        return realpath(cmd, out) && executable_file(out);
    }
    const char *path = getenv("PATH");
    if (!path || !*path)
        path = "/usr/local/bin:/usr/bin:/bin";
    size_t cmd_len = strlen(cmd);
    const char *p = path;
    while (*p) {
        const char *sep = strchr(p, ':');
        size_t dir_len = sep ? (size_t)(sep - p) : strlen(p);
        if (dir_len > 0 && p[0] == '/') {
            while (dir_len > 1 && p[dir_len - 1] == '/')
                dir_len--;
            size_t off = dir_len + (dir_len > 1);
            if (off + cmd_len < PATH_MAX) {
                memcpy(out, p, dir_len);
                if (dir_len > 1)
                    out[dir_len] = '/';
                memcpy(out + off, cmd, cmd_len + 1);
                if (executable_file(out))
                    return true;
            }
        }
        if (!sep)
            break;
        p = sep + 1;
    }
    return false;
}

static bool resolve_screensaver(struct app *a)
{
    if (a->config.screensaver[0]) {
        strcpy(a->saver_buf, a->config.screensaver);
        size_t argc = 0;
        char *p = a->saver_buf;
        while (*p) {
            while (*p == ' ')
                p++;
            if (!*p)
                break;
            if (argc >= sizeof a->saver_argv / sizeof *a->saver_argv - 1)
                return false;
            a->saver_argv[argc++] = p;
            while (*p && *p != ' ')
                p++;
            if (*p)
                *p++ = '\0';
        }
        a->saver_argv[argc] = NULL;
        return argc > 0 && resolve_command(a->saver_argv[0], a->saver_path);
    }
    if (a->config.lock_mods && resolve_command("exconsaver", a->saver_path)) {
        strcpy(a->saver_buf, "exconsaver");
        a->saver_argv[0] = a->saver_buf;
        a->saver_argv[1] = NULL;
        return true;
    }
    return false;
}

static bool should_passthrough(void)
{
    const char *term = getenv("TERM");
    if (getenv("EXCON") || getenv("SSH_CONNECTION") || getenv("SSH_TTY") || getenv("SSH_CLIENT") ||
        getenv("KITTY_WINDOW_ID") || (term && strstr(term, "kitty")))
        return true;
    struct stat st;
    if (fstat(STDIN_FILENO, &st) != 0 || !S_ISCHR(st.st_mode) || major(st.st_rdev) != TTY_MAJOR)
        return true;
    return false;
}

static void usage(void)
{
    puts("Usage: excon [--check] [--defaults] [--profile] [--fallback]\n"
         "             [--run <command> [args...]] [--version] [--help]\n"
         "Run from an active local Linux VT. Ctrl+Alt+F1 switches to tty1.");
}

static bool check(struct app *a, bool defaults, bool verbose)
{
    a->stage = "configuration";
    if (!mc_config_read(&a->config, defaults))
        return false;
    int active = mc_drm_outputs();
    a->text = a->config.backend == MC_TEXT || (a->config.backend == MC_AUTO && active != 1);
    a->pixels = a->config.pixels;
    bool terminfo = mc_terminfo_ok("excon");
    bool target = false;
    if (a->run_argv) {
        target = resolve_command(a->run_argv[0], a->shell);
    } else {
        struct passwd *pw = getpwuid(getuid());
        if (pw && pw->pw_shell && *pw->pw_shell == '/' && strlen(pw->pw_shell) < sizeof a->shell) {
            strcpy(a->shell, pw->pw_shell);
            target = executable_file(a->shell);
        }
    }
    bool saver_ok = resolve_screensaver(a);
    bool saver_not_self = !target || strcmp(a->saver_path, a->shell) != 0;
    a->saver_ready = saver_ok && a->config.screensaver[0] && a->config.screensaver_timeout > 0 &&
                     saver_not_self;
    a->lock_ready = saver_ok && saver_not_self;
    bool local = mc_session_check(&a->session);
    int rows = 24, cols = 80;
    if (local && a->text)
        local = mc_text_size(&rows, &cols);
    if (!a->text || verbose) {
        int64_t tf = prof_begin(a);
        a->font = mc_font_open(a->config.font, a->pixels);
        if (a->profile)
            a->prof.l_font_ns = (uint64_t)(clock_ns() - tf);
    }

    struct tab *t0 = calloc(1, sizeof *t0);
    if (!t0)
        return false;
    t0->pty.fd = -1;
    t0->slot = (uint8_t)alloc_tab_slot(a);
    t0->rows = rows;
    t0->cols = cols;
    t0->term = mc_term_new(rows, cols, mc_pty_queue, &t0->pty);
    if (!t0->term ||
        !mc_term_limits(t0->term, a->config.lines, (size_t)a->config.mib * 1024 * 1024)) {
        mc_term_free(t0->term);
        free(t0);
        return false;
    }
    mc_term_shortcuts(t0->term, a->config.copy, a->config.paste);
    mc_term_set_clipboard(t0->term, &a->clipboard);
    a->tabs[0] = t0;
    a->by_slot[t0->slot] = t0;
    a->tab_count = 1;
    a->active_tab = 0;

    a->devices.on_tab = on_tab_action;
    a->devices.tab_ctx = a;
    a->devices.tabs_enabled = !a->run_argv;
    {
        int64_t tx = prof_begin(a);
        a->devices.input =
            mc_input_new_variant(t0->term, a->config.layout, a->config.variant, switch_vt, a);
        if (a->profile)
            a->prof.l_xkb_ns = (uint64_t)(clock_ns() - tx);
    }
    if (verbose) {
        printf("Config %s\nBackend %s (%d enabled DRM outputs)\nLayout %s%s%s %s\nFont %s\n"
               "Terminfo %s\n",
               defaults              ? "defaults"
               : a->config.from_file ? "file OK"
                                     : "defaults (no user file)",
               a->text ? "text" : "drm", active, a->config.layout, a->config.variant[0] ? "/" : "",
               a->config.variant, a->devices.input ? "OK" : "unavailable",
               a->font   ? "OK"
               : a->text ? "unused"
                         : "unavailable",
               terminfo ? "OK" : "missing");
        if (a->run_argv) {
            if (target)
                printf("Command OK (%s)\n", a->shell);
            else
                puts("Command unavailable");
        } else {
            const char *tb = a->config.tab_bar == MC_TAB_BAR_ALWAYS ? "always"
                             : a->config.tab_bar == MC_TAB_BAR_NEVER ? "never"
                                                                     : "auto";
            printf("Shell %s\nTabs OK (max=%d, bar=%s)\n", target ? "OK" : "unavailable",
                   MC_MAX_TABS, tb);
        }
        if (a->config.screensaver[0]) {
            if (!saver_ok)
                puts("Screensaver unavailable");
            else if (a->config.screensaver_timeout > 0)
                printf("Screensaver OK (%s, %ds)\n", a->saver_path, a->config.screensaver_timeout);
            else
                printf("Screensaver OK (%s, off)\n", a->saver_path);
        }
        char idle_desc[32];
        if (!a->config.screensaver_lock)
            strcpy(idle_desc, "unlock");
        else if (a->config.screensaver_lock_delay > 0)
            snprintf(idle_desc, sizeof idle_desc, "lock+%ds", a->config.screensaver_lock_delay);
        else
            strcpy(idle_desc, "lock");
        if (a->config.lock_mods) {
            if (a->lock_ready)
                printf("Lock OK (%s, key=%s, idle=%s)\n", a->saver_path, a->config.lock_key,
                       idle_desc);
            else
                printf("Lock unavailable (key=%s)\n", a->config.lock_key);
        } else {
            printf("Lock key off (idle=%s)\n", idle_desc);
        }
        printf("Active local VT %s\n", local ? "yes" : "no");
        if (a->fallback)
            printf("Passthrough %s\n", should_passthrough() ? "yes (direct exec)" : "no");
    }
    if (a->fallback && should_passthrough()) {
        if (!target) {
            a->stage = "command lookup";
            return false;
        }
        return true;
    }
    if (!local || getenv("EXCON"))
        a->stage = "unprivileged foreground VT login required";
    else if (!target)
        a->stage = a->run_argv ? "command lookup" : "login shell";
    else if (a->config.screensaver_timeout > 0 && !saver_ok)
        a->stage = "screensaver lookup";
    else if (!terminfo)
        a->stage = "missing excon terminfo";
    else if (!a->devices.input)
        a->stage = "keyboard layout";
    else if (!a->text && (active != 1 || !a->font))
        a->stage = "DRM output or font";
    else
        return true;
    return false;
}

int main(int argc, char **argv)
{
    bool verbose = false, defaults = false, profile = false, fallback = false;
    char **run_argv = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--check"))
            verbose = true;
        else if (!strcmp(argv[i], "--defaults"))
            defaults = true;
        else if (!strcmp(argv[i], "--profile"))
            profile = true;
        else if (!strcmp(argv[i], "--fallback"))
            fallback = true;
        else if (!strcmp(argv[i], "--run")) {
            if (i + 1 >= argc || !argv[i + 1][0]) {
                usage();
                return 2;
            }
            run_argv = &argv[i + 1];
            break;
        } else if (!strcmp(argv[i], "--version")) {
            puts("Excon " MC_VERSION);
            return 0;
        } else {
            usage();
            return strcmp(argv[i], "--help") ? 2 : 0;
        }
    }
    if (fallback && !run_argv) {
        usage();
        return 2;
    }
    if (fallback && !verbose && should_passthrough()) {
        char cmd_path[PATH_MAX];
        if (!resolve_command(run_argv[0], cmd_path)) {
            fprintf(stderr, "Excon stopped during command lookup.\n");
            return 1;
        }
        execv(cmd_path, run_argv);
        fprintf(stderr, "Excon stopped during command exec.\n");
        return 126;
    }
    if (prctl(PR_SET_DUMPABLE, 0) != 0)
        return 1;
    setlocale(LC_ALL, "");
    struct app *a = calloc(1, sizeof *a);
    if (!a)
        return 1;
    a->profile = profile;
    a->fallback = fallback;
    if (profile)
        a->prof.launch_t0 = clock_ns();
    a->argv0 = argv[0];
    a->run_argv = run_argv;
    a->saver_pty.fd = a->signals = a->poll_fd = a->card.fd = a->helper_fd = -1;
    bool ok = check(a, defaults, verbose);
    if (ok && profile)
        a->prof.l_check_ns = (uint64_t)(clock_ns() - a->prof.launch_t0);
    if (ok && !verbose)
        ok = prepare(a) && loop(a);
    if (!finish(a))
        ok = false;
    if (!ok)
        fprintf(stderr, "Excon stopped during %s.\n", a->stage);
    int rc = ok ? (a->run_argv && a->has_exit_code ? a->exit_code : 0) : 1;
    free(a);
    return rc;
}
