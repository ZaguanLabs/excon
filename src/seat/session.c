#define _GNU_SOURCE
#include "session.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <linux/kd.h>
#include <linux/major.h>
#include <linux/vt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/capability.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <systemd/sd-login.h>
#include <termios.h>
#include <unistd.h>

static bool unprivileged(void)
{
    uid_t ruid, euid, suid;
    gid_t rgid, egid, sgid;
    if (getpid() <= 1 || getauxval(AT_SECURE) != 0 || getresuid(&ruid, &euid, &suid) != 0 ||
        getresgid(&rgid, &egid, &sgid) != 0 || !ruid || !rgid || ruid != euid || euid != suid ||
        rgid != egid || egid != sgid)
        return false;
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0) != 0 && errno != EINVAL)
        return false;
    cap_t current = cap_get_proc(), empty = cap_init();
    /* pam_systemd can grant CAP_WAKE_ALARM to ordinary local logins.
     * Drop it in this process only. Refuse any additional capabilities. */
    cap_value_t wake = CAP_WAKE_ALARM;
    bool ok = current && empty && cap_set_flag(current, CAP_EFFECTIVE, 1, &wake, CAP_CLEAR) == 0 &&
              cap_set_flag(current, CAP_PERMITTED, 1, &wake, CAP_CLEAR) == 0 &&
              cap_set_flag(current, CAP_INHERITABLE, 1, &wake, CAP_CLEAR) == 0 &&
              cap_compare(current, empty) == 0 && cap_set_proc(empty) == 0;
    cap_free(current);
    cap_free(empty);
    return ok;
}

bool mc_foreground(const struct mc_session *s, bool graphics)
{
    struct vt_stat state;
    struct vt_mode mode;
    int kd, keyboard;
    return tcgetpgrp(STDIN_FILENO) == getpgrp() && tcgetsid(STDIN_FILENO) == getsid(0) &&
           ioctl(STDIN_FILENO, VT_GETSTATE, &state) == 0 && state.v_active == s->vt &&
           ioctl(STDIN_FILENO, VT_GETMODE, &mode) == 0 &&
           mode.mode == (graphics ? VT_PROCESS : VT_AUTO) &&
           ioctl(STDIN_FILENO, KDGETMODE, &kd) == 0 &&
           kd == (graphics && !s->text ? KD_GRAPHICS : KD_TEXT) &&
           ioctl(STDIN_FILENO, KDGKBMODE, &keyboard) == 0 &&
           keyboard == (graphics ? K_OFF : s->keyboard_mode) && sd_session_is_active(s->id) > 0;
}

/* Require UTF-8 VT mode (K_UNICODE). Accepting 8-bit K_XLATE would allow UTF-8
 * continuation bytes such as 0x9B to be parsed as C1 CSI by the kernel VT. */
static bool default_keyboard(int mode)
{
    char value;
    int fd = open("/sys/module/vt/parameters/default_utf8", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    bool ok = read(fd, &value, 1) == 1 && value == '1' && mode == K_UNICODE;
    close(fd);
    return ok;
}

bool mc_session_check(struct mc_session *s)
{
    struct stat st;
    uid_t uid;
    char *seat = NULL, *type = NULL;
    *s = (struct mc_session){0};
    int fl = fcntl(STDIN_FILENO, F_GETFL);
    bool ok = unprivileged() && fl >= 0 && (fl & O_ACCMODE) == O_RDWR &&
              fstat(STDIN_FILENO, &st) == 0 && S_ISCHR(st.st_mode) &&
              major(st.st_rdev) == TTY_MAJOR && sd_pid_get_session(0, &s->id) >= 0 &&
              sd_session_get_uid(s->id, &uid) >= 0 && uid == getuid() &&
              sd_session_is_remote(s->id) == 0 && sd_session_get_type(s->id, &type) >= 0 &&
              !strcmp(type, "tty") && sd_session_get_seat(s->id, &seat) >= 0 &&
              !strcmp(seat, "seat0") && sd_session_get_vt(s->id, &s->vt) >= 0 && s->vt &&
              s->vt == minor(st.st_rdev) &&
              ioctl(STDIN_FILENO, KDGKBMODE, &s->keyboard_mode) == 0 &&
              default_keyboard(s->keyboard_mode) && mc_foreground(s, false);
    free(seat);
    free(type);
    if (!ok) {
        free(s->id);
        s->id = NULL;
    }
    return ok;
}

bool mc_open_device(struct libseat *seat, const char *path, struct mc_device *device)
{
    int fd;
    int id = libseat_open_device(seat, path, &fd);
    if (id < 0)
        return false;
    *device = (struct mc_device){.id = id, .fd = fd};
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0 ||
        fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
        mc_close_device(seat, device);
        return false;
    }
    return true;
}

bool mc_close_device(struct libseat *seat, struct mc_device *device)
{
    /* The logind backend needs the still-open descriptor for fstat. */
    bool ok = libseat_close_device(seat, device->id) == 0;
    if (close(device->fd))
        ok = false;
    *device = (struct mc_device){.id = -1, .fd = -1};
    return ok;
}

bool mc_on_seat0(struct udev_device *device)
{
    const char *seat = udev_device_get_property_value(device, "ID_SEAT");
    return !seat || !strcmp(seat, "seat0");
}

static bool sysfs_line(const char *path, const char *expected)
{
    FILE *f = fopen(path, "re");
    char buf[32];
    if (!f)
        return false;
    bool ok = fgets(buf, sizeof buf, f) &&
              (!strcmp(buf, expected) ||
               (strncmp(buf, expected, strlen(expected)) == 0 && buf[strlen(expected)] == '\n'));
    fclose(f);
    return ok;
}

static bool valid_card_name(const char *s)
{
    if (!s || strncmp(s, "card", 4) != 0 || !isdigit((unsigned char)s[4]))
        return false;
    for (const char *p = s + 4; *p; ++p)
        if (!isdigit((unsigned char)*p))
            return false;
    return true;
}

static int card_enabled_outputs(const char *sysname)
{
    if (!valid_card_name(sysname))
        return -1;
    char pattern[128];
    int n = snprintf(pattern, sizeof pattern, "/sys/class/drm/%s-*/enabled", sysname);
    if (n <= 0 || (size_t)n >= sizeof pattern)
        return -1;
    glob_t files = {0};
    int res = glob(pattern, 0, NULL, &files);
    if (res && res != GLOB_NOMATCH)
        return -1;
    int count = 0;
    for (size_t i = 0; i < files.gl_pathc; ++i) {
        if (!sysfs_line(files.gl_pathv[i], "enabled"))
            continue;
        char status[PATH_MAX];
        size_t len = strlen(files.gl_pathv[i]);
        if (len > 7 && len < sizeof status) {
            memcpy(status, files.gl_pathv[i], len - 7);
            memcpy(status + len - 7, "status", 7);
            if (!sysfs_line(status, "connected"))
                continue;
        }
        count++;
    }
    globfree(&files);
    return count;
}

bool mc_open_card(struct libseat *seat, struct udev *udev, struct mc_device *card)
{
    struct udev_enumerate *list = udev_enumerate_new(udev);
    if (!list)
        return false;
    bool ok = udev_enumerate_add_match_subsystem(list, "drm") >= 0 &&
              udev_enumerate_add_match_sysname(list, "card[0-9]*") >= 0 &&
              udev_enumerate_scan_devices(list) >= 0;
    struct udev_list_entry *entry;
    struct udev_device *chosen = NULL, *fallback = NULL;
    unsigned cards = 0;
    udev_list_entry_foreach(entry, udev_enumerate_get_list_entry(list))
    {
        struct udev_device *dev =
            udev_device_new_from_syspath(udev, udev_list_entry_get_name(entry));
        if (!dev) {
            ok = false;
            break;
        }
        const char *node = udev_device_get_devnode(dev);
        const char *sysname = udev_device_get_sysname(dev);
        if (node && sysname && !strncmp(node, "/dev/dri/card", 13) && mc_on_seat0(dev)) {
            cards++;
            if (!fallback)
                fallback = udev_device_ref(dev);
            int active = card_enabled_outputs(sysname);
            if (active < 0)
                ok = false;
            else if (active == 1) {
                if (chosen)
                    ok = false;
                else
                    chosen = udev_device_ref(dev);
            } else if (active > 1)
                ok = false;
        }
        udev_device_unref(dev);
    }
    struct udev_device *target = chosen ? chosen : (cards == 1 ? fallback : NULL);
    ok = ok && target && mc_open_device(seat, udev_device_get_devnode(target), card);
    udev_device_unref(chosen);
    udev_device_unref(fallback);
    udev_enumerate_unref(list);
    return ok;
}
