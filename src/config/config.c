#include "config.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool number(const char *s, int min, int max, int *out)
{
    char *end;
    long n = strtol(s, &end, 10);
    if (!isdigit((unsigned char)*s) || *end || n < min || n > max)
        return false;
    *out = (int)n;
    return true;
}

/* Parse a screensaver timeout: "0" / "off", plain seconds ("300"), or
 * suffixed/compound durations ("30s", "5m", "1h", "1m30s"). Bounded to 5..86400s. */
static bool duration(const char *s, int *out)
{
    if (!strcmp(s, "0") || !strcmp(s, "off")) {
        *out = 0;
        return true;
    }
    if (!isdigit((unsigned char)*s))
        return false;
    const char *p = s;
    long total = 0;
    int last_rank = 4; /* 3=h, 2=m, 1=s */
    while (*p) {
        if (!isdigit((unsigned char)*p))
            return false;
        char *end = NULL;
        errno = 0;
        long v = strtol(p, &end, 10);
        if (errno || end == p || v < 0 || v > 86400)
            return false;
        long mult = 1;
        int rank = 1;
        if (*end == '\0') {
            if (p != s)
                return false; /* bare trailing number after a suffixed unit */
            p = end;
        } else {
            if (*end == 'h') {
                mult = 3600;
                rank = 3;
            } else if (*end == 'm') {
                mult = 60;
                rank = 2;
            } else if (*end == 's') {
                mult = 1;
                rank = 1;
            } else {
                return false;
            }
            if (rank >= last_rank)
                return false;
            last_rank = rank;
            p = end + 1;
        }
        if (v > (86400 - total) / mult)
            return false;
        total += v * mult;
    }
    if (total < 5 || total > 86400)
        return false;
    *out = (int)total;
    return true;
}

static bool ident(const char *val, size_t max_len)
{
    return strlen(val) < max_len && !val[strspn(val, "abcdefghijklmnopqrstuvwxyz0123456789_-")];
}

static bool value(struct mc_config *c, const char *key, const char *val)
{
    if (!*val)
        return false;
    if (!strcmp(key, "backend")) {
        if (!strcmp(val, "auto"))
            c->backend = MC_AUTO;
        else if (!strcmp(val, "text"))
            c->backend = MC_TEXT;
        else if (!strcmp(val, "drm"))
            c->backend = MC_DRM;
        else
            return false;
        return true;
    }
    if (!strcmp(key, "refresh")) {
        if (!strcmp(val, "current"))
            c->max_refresh = false;
        else if (!strcmp(val, "max"))
            c->max_refresh = true;
        else
            return false;
        return true;
    }
    if (!strcmp(key, "layout") || !strcmp(key, "variant")) {
        char *dst = *key == 'l' ? c->layout : c->variant;
        if (!ident(val, sizeof c->layout))
            return false;
        strcpy(dst, val);
        return true;
    }
    if (!strcmp(key, "font")) {
        if (strlen(val) >= sizeof c->font)
            return false;
        for (const unsigned char *p = (const unsigned char *)val; *p; p++)
            if (*p < 32 || *p == 127)
                return false;
        strcpy(c->font, val);
        return true;
    }
    if (!strcmp(key, "screensaver")) {
        if (strlen(val) >= sizeof c->screensaver)
            return false;
        bool has_nonspace = false;
        for (const unsigned char *p = (const unsigned char *)val; *p; p++) {
            if (*p < 32 || *p >= 127)
                return false;
            if (*p != ' ')
                has_nonspace = true;
        }
        if (!has_nonspace)
            return false;
        strcpy(c->screensaver, val);
        return true;
    }
    if (!strcmp(key, "screensaver_timeout"))
        return duration(val, &c->screensaver_timeout);
    static const struct {
        char name[16];
        int16_t min, max;
        uint16_t off;
    } nums[] = {
        {"font_size", 8, 48, offsetof(struct mc_config, pixels)},
        {"history_lines", 1, 10000, offsetof(struct mc_config, lines)},
        {"history_mib", 1, 16, offsetof(struct mc_config, mib)},
        {"repeat_delay_ms", 150, 2000, offsetof(struct mc_config, delay)},
        {"repeat_hz", 1, 60, offsetof(struct mc_config, rate)},
    };
    for (size_t i = 0; i < sizeof nums / sizeof *nums; i++)
        if (!strcmp(key, nums[i].name))
            return number(val, nums[i].min, nums[i].max, (int *)((char *)c + nums[i].off));
    if (!strcmp(key, "copy_key") || !strcmp(key, "paste_key")) {
        if (val[1] || *val < 'a' || *val > 'z')
            return false;
        if (*key == 'c')
            c->copy = *val;
        else
            c->paste = *val;
        return true;
    }
    return false;
}

bool mc_config_parse(struct mc_config *c, const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return errno == ENOENT;
    struct stat st;
    char buf[8193];
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == getuid() &&
              !(st.st_mode & 0002) && st.st_size >= 0 && st.st_size <= 8192;
    ssize_t n = ok ? read(fd, buf, sizeof buf) : -1;
    close(fd);
    if (n < 0 || (size_t)n >= sizeof buf || n != st.st_size || memchr(buf, 0, (size_t)n)) {
        fprintf(stderr, "Unreadable or oversized configuration file.\n");
        return false;
    }
    buf[n] = 0;
    char *start = buf, *line;
    unsigned count = 0;
    while ((line = strsep(&start, "\n"))) {
        ++count;
        if (!*line || *line == '#')
            continue;
        char *key = strsep(&line, "=");
        if (!line || !value(c, key, line)) {
            fprintf(stderr, "Invalid configuration on line %u.\n", count);
            return false;
        }
    }
    if (c->copy == c->paste) {
        fprintf(stderr, "copy_key and paste_key must differ.\n");
        return false;
    }
    if (c->screensaver_timeout > 0 && !c->screensaver[0]) {
        fprintf(stderr, "screensaver_timeout requires screensaver.\n");
        return false;
    }
    c->from_file = true;
    return true;
}

static void system_layout(struct mc_config *c)
{
    int fd = open("/etc/vconsole.conf", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    char text[4096];
    ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0)
        return;
    text[n] = '\0';
    bool have_xkb = false;
    char *cur = text, *buf;
    while ((buf = strsep(&cur, "\n"))) {
        bool xkb = !strncmp(buf, "XKBLAYOUT=", 10);
        bool var = !strncmp(buf, "XKBVARIANT=", 11);
        bool keymap = !strncmp(buf, "KEYMAP=", 7);
        if (!xkb && !var && !keymap)
            continue;
        char *p = strchr(buf, '=') + 1;
        if (*p == '"' || *p == 39)
            p++;
        p[strcspn(p, "\n\"', ")] = 0;
        if (xkb) {
            if (value(c, "layout", p))
                have_xkb = true;
        } else if (var) {
            value(c, "variant", p);
        } else if (!have_xkb && strlen(p) >= 2 && (!p[2] || p[2] == '-' || p[2] == '_')) {
            p[2] = 0;
            value(c, "layout", !strcmp(p, "uk") ? "gb" : p);
        }
    }
}

bool mc_config_read(struct mc_config *c, bool defaults)
{
    *c = (struct mc_config){.layout = "us",
                            .font = "monospace",
                            .pixels = 18,
                            .lines = 10000,
                            .mib = 16,
                            .delay = 400,
                            .rate = 28,
                            .copy = 'c',
                            .paste = 'v'};
    if (defaults)
        return true;
    system_layout(c);
    const char *dir = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char path[PATH_MAX];
    if ((!dir || *dir != '/') && (!home || *home != '/'))
        return false;
    int n = dir && *dir == '/' ? snprintf(path, sizeof path, "%s/excon/config", dir)
                               : snprintf(path, sizeof path, "%s/.config/excon/config", home);
    return n > 0 && (size_t)n < sizeof path && mc_config_parse(c, path);
}
