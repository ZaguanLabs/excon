#include "display/kms.h"
#include "display/text.h"
#include "input/panel_keys.h"
#include "seat/session.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>

struct client {
    struct mc_session session;
    struct libseat *seat;
    struct udev *udev;
    struct udev_monitor *monitor;
    struct mc_device card;
    struct mc_kms kms;
    struct mc_panel_keys keys;
    bool enabled, quit, failed, ready, text;
    unsigned frames;
    int64_t flip_deadline;
    const char *stage;
};

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void release(struct client *c, bool active)
{
    if (c->ready && c->text && active)
        mc_text_end();
    c->ready = false;
    if (c->card.fd >= 0) {
        if (!mc_kms_stop(&c->kms, active))
            c->failed = true;
        if (!mc_close_device(c->seat, &c->card))
            c->failed = true;
    }
    if (!mc_panel_stop(&c->keys))
        c->failed = true;
    if (c->monitor)
        c->monitor = udev_monitor_unref(c->monitor);
}

static void enable(struct libseat *seat, void *data)
{
    (void)seat;
    struct client *c = data;
    c->enabled = true;
}

static void disable(struct libseat *seat, void *data)
{
    struct client *c = data;
    c->enabled = false;
    release(c, false);
    if (libseat_disable_seat(seat))
        c->failed = true;
}

static bool acquire(struct client *c)
{
    c->stage = "foreground VT";
    if (!mc_foreground(&c->session, true))
        return false;
    c->stage = "device monitor";
    c->monitor = udev_monitor_new_from_netlink(c->udev, "udev");
    if (!c->monitor ||
        udev_monitor_filter_add_match_subsystem_devtype(c->monitor, "drm", NULL) < 0 ||
        udev_monitor_filter_add_match_subsystem_devtype(c->monitor, "input", NULL) < 0 ||
        udev_monitor_enable_receiving(c->monitor) < 0)
        return false;
    c->stage = "seat keyboard with Escape";
    if (!mc_panel_start(&c->keys, c->seat, c->udev))
        return false;
    if (c->text) {
        c->stage = "EFI text display";
        if (!mc_text_begin())
            return false;
        c->session.text = true;
        if (!mc_text_pattern())
            return false;
        ++c->frames;
        return true;
    }
    c->stage = "single DRM card";
    if (!mc_open_card(c->seat, c->udev, &c->card))
        return false;
    c->stage = "active output and XRGB8888 scanout";
    if (!mc_kms_start(&c->kms, c->card.fd))
        return false;
    c->flip_deadline = now_ms() + 2000;
    c->stage = "display events or device release";
    return true;
}

static bool hotplug(struct client *c)
{
    struct udev_device *d = udev_monitor_receive_device(c->monitor);
    if (!d)
        return errno == EAGAIN;
    const char *sub = udev_device_get_subsystem(d);
    const char *name = udev_device_get_sysname(d);
    const char *action = udev_device_get_action(d);
    bool drm = sub && !strcmp(sub, "drm");
    bool rebuild = name && !strncmp(name, "event", 5) && action &&
                   (!strcmp(action, "add") || !strcmp(action, "remove"));
    udev_device_unref(d);
    if (drm) {
        c->stage = "display topology changed";
        return false;
    }
    if (rebuild) {
        c->stage = "keyboard hotplug";
        return mc_panel_stop(&c->keys) && mc_panel_start(&c->keys, c->seat, c->udev);
    }
    return true;
}

static bool run(struct client *c, int signals, int seconds)
{
    int64_t end = now_ms() + seconds * 1000;
    int bus = libseat_get_fd(c->seat);
    if (bus < 0)
        return false;
    while (!c->quit) {
        /* Dispatch queued D-Bus messages even if a synchronous seat operation
         * already drained the socket. Ignore readiness from a previous VT. */
        if (libseat_dispatch(c->seat, 0) < 0 || c->failed)
            return false;
        int64_t now = now_ms();
        if (now >= end)
            break;
        if (c->enabled && !c->ready) {
            if (!acquire(c))
                return false;
            c->ready = true;
            continue;
        }
        int64_t deadline = end;
        if (c->kms.pending && c->flip_deadline < end) {
            deadline = c->flip_deadline;
            if (now >= deadline) {
                c->stage = "page flip timed out";
                return false;
            }
        }
        struct pollfd fds[] = {{bus, POLLIN, 0},
                               {signals, POLLIN, 0},
                               {c->monitor ? udev_monitor_get_fd(c->monitor) : -1, POLLIN, 0},
                               {c->keys.input ? libinput_get_fd(c->keys.input) : -1, POLLIN, 0},
                               {c->card.fd, POLLIN, 0}};
        if (poll(fds, sizeof fds / sizeof *fds, (int)(deadline - now)) < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))
            return false;
        if (fds[0].revents & POLLIN)
            continue;
        if (fds[1].revents & POLLIN)
            break;
        for (size_t i = 0; i < sizeof fds / sizeof *fds; ++i)
            if (fds[i].revents & (POLLERR | POLLHUP | POLLNVAL))
                return false;
        if (fds[2].revents) {
            if (!hotplug(c))
                return false;
            continue;
        }
        if (fds[3].revents && !mc_panel_dispatch(&c->keys, &c->quit)) {
            c->stage = "keyboard input or VT switch";
            return false;
        }
        if (fds[4].revents) {
            bool pending = c->kms.pending;
            if (!mc_kms_dispatch(&c->kms))
                return false;
            if (pending && !c->kms.pending)
                c->frames++;
        }
    }
    return c->frames > 0;
}

static bool preview(struct client *c, int seconds)
{
    static const struct libseat_seat_listener listener = {enable, disable};
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGHUP);
    sigaddset(&mask, SIGTSTP);
    c->stage = "signal and session setup";
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0 || setenv("LIBSEAT_BACKEND", "logind", 1) ||
        setenv("XDG_SESSION_ID", c->session.id, 1) || unsetenv("XDG_SESSION_TYPE") ||
        unsetenv("DBUS_SYSTEM_BUS_ADDRESS"))
        return false;
    int signals = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (signals < 0)
        return false;
    c->stage = "logind seat control";
    c->udev = udev_new();
    bool ok = c->udev && (c->seat = libseat_open_seat(&listener, c)) && run(c, signals, seconds);
    release(c, c->enabled && mc_foreground(&c->session, true));
    if (c->seat && libseat_close_seat(c->seat))
        ok = false;
    if (c->udev)
        udev_unref(c->udev);
    close(signals);
    if (c->enabled && !mc_foreground(&c->session, false)) {
        c->stage = "text VT restoration";
        return false;
    }
    return ok && !c->failed;
}

int main(int argc, char **argv)
{
    if (prctl(PR_SET_DUMPABLE, 0) != 0 || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        return 1;
    bool check = argc == 2 && !strcmp(argv[1], "--check");
    bool text = argc >= 2 && !strcmp(argv[1], "--text");
    bool start = (argc == 2 || argc == 3) && (text || !strcmp(argv[1], "--run"));
    long seconds = 15;
    if (start && argc == 3) {
        char *end;
        seconds = strtol(argv[2], &end, 10);
        if (*end || seconds < 1 || seconds > 300)
            start = false;
    }
    if (!check && !start) {
        fprintf(stderr, "Usage: excon-display --check | --run [1..300] | --text [1..300]\n"
                        "Local display test only. Escape exits. Default duration is 15 seconds.\n");
        return 2;
    }
    struct client client = {.card.fd = -1, .text = text};
    if (!mc_session_check(&client.session)) {
        fprintf(stderr, "Requires an unprivileged foreground login on an active seat0 text VT.\n");
        return 1;
    }
    bool ok = check || preview(&client, (int)seconds);
    free(client.session.id);
    if (check)
        puts("Local VT checks passed. No devices taken.");
    else if (!ok)
        fprintf(stderr, "Display test failed during %s.\n", client.stage);
    else
        printf("Completed %u display cycle(s).\n", client.frames);
    return ok ? 0 : 1;
}
