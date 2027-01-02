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

/* Parse a duration: "0" / "off", plain seconds ("300"), or suffixed/compound
 * durations ("30s", "5m", "1h", "1m30s"). Bounded to min_sec..86400s. */
static bool duration(const char *s, int min_sec, int *out)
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
    if (total < min_sec || total > 86400)
        return false;
    *out = (int)total;
    return true;
}

static bool ieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a++) != tolower((unsigned char)*b++))
            return false;
    }
    return *a == *b;
}

static bool parse_bool(const char *s, bool *out)
{
    if (ieq(s, "true") || ieq(s, "yes") || ieq(s, "on") || !strcmp(s, "1")) {
        *out = true;
        return true;
    }
    if (ieq(s, "false") || ieq(s, "no") || ieq(s, "off") || !strcmp(s, "0")) {
        *out = false;
        return true;
    }
    return false;
}

/* Parse a configurable lock shortcut (e.g. "ctrl+alt+l", "Ctrl-Alt-l", "super+l", "off").
 * Modifier bits match MC_SHIFT(1), MC_ALT(2), MC_CTRL(4), MC_SUPER(8); keysyms match XKB. */
static bool parse_lock_key(struct mc_config *c, const char *val)
{
    if (ieq(val, "off") || ieq(val, "none")) {
        c->lock_mods = 0;
        c->lock_sym = 0;
        strcpy(c->lock_key, "off");
        return true;
    }
    if (strlen(val) >= sizeof c->lock_key)
        return false;

    unsigned mods = 0;
    uint32_t sym = 0;
    char key_norm[16] = {0};
    const char *p = val;
    while (*p) {
        const char *q = p;
        while (*q && *q != '+' && *q != '-')
            q++;
        size_t len = (size_t)(q - p);
        if (len == 0 || len >= sizeof key_norm)
            return false;
        char tok[16];
        for (size_t i = 0; i < len; i++)
            tok[i] = (char)tolower((unsigned char)p[i]);
        tok[len] = '\0';

        if (*q) {
            unsigned bit = 0;
            if (!strcmp(tok, "ctrl") || !strcmp(tok, "control"))
                bit = 4u;
            else if (!strcmp(tok, "alt") || !strcmp(tok, "mod1"))
                bit = 2u;
            else if (!strcmp(tok, "shift"))
                bit = 1u;
            else if (!strcmp(tok, "super") || !strcmp(tok, "meta") || !strcmp(tok, "mod4"))
                bit = 8u;
            else
                return false;
            if (mods & bit)
                return false;
            mods |= bit;
            p = q + 1;
            if (!*p)
                return false;
        } else {
            if (!mods)
                return false;
            if (len == 1 && ((tok[0] >= 'a' && tok[0] <= 'z') || (tok[0] >= '0' && tok[0] <= '9'))) {
                sym = (uint32_t)(unsigned char)tok[0];
                strcpy(key_norm, tok);
            } else if (!strcmp(tok, "space")) {
                sym = 0x0020u;
                strcpy(key_norm, "space");
            } else if (!strcmp(tok, "return") || !strcmp(tok, "enter")) {
                sym = 0xff0du;
                strcpy(key_norm, "return");
            } else if (!strcmp(tok, "backspace")) {
                sym = 0xff08u;
                strcpy(key_norm, "backspace");
            } else if (!strcmp(tok, "delete") || !strcmp(tok, "del")) {
                sym = 0xffffu;
                strcpy(key_norm, "delete");
            } else if (!strcmp(tok, "pause")) {
                sym = 0xff13u;
                strcpy(key_norm, "pause");
            } else if (!strcmp(tok, "scroll_lock")) {
                sym = 0xff14u;
                strcpy(key_norm, "scroll_lock");
            } else if (tok[0] == 'f' && isdigit((unsigned char)tok[1])) {
                int fn = 0;
                if (!number(tok + 1, 1, 12, &fn))
                    return false;
                sym = 0xffbeu + (uint32_t)(fn - 1);
                snprintf(key_norm, sizeof key_norm, "f%d", fn);
            } else {
                return false;
            }
            p = q;
        }
    }
    if (!mods || !sym)
        return false;
    /* Reserve Ctrl+Alt+F1..F12 for VT switching and Ctrl+0 for font zoom reset. */
    if (mods == (4u | 2u) && sym >= 0xffbeu && sym <= 0xffc9u)
        return false;
    if (mods == 4u && sym == '0')
        return false;

    c->lock_mods = mods;
    c->lock_sym = sym;
    char out[32] = {0};
    int n = snprintf(out, sizeof out, "%s%s%s%s%s", (mods & 4u) ? "ctrl+" : "",
                     (mods & 2u) ? "alt+" : "", (mods & 1u) ? "shift+" : "",
                     (mods & 8u) ? "super+" : "", key_norm);
    if (n <= 0 || (size_t)n >= sizeof out)
        return false;
    strcpy(c->lock_key, out);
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
    if (!strcmp(key, "tab_bar")) {
        if (!strcmp(val, "auto"))
            c->tab_bar = MC_TAB_BAR_AUTO;
        else if (!strcmp(val, "always"))
            c->tab_bar = MC_TAB_BAR_ALWAYS;
        else if (!strcmp(val, "never"))
            c->tab_bar = MC_TAB_BAR_NEVER;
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
        return duration(val, 5, &c->screensaver_timeout);
    if (!strcmp(key, "screensaver_lock_delay"))
        return duration(val, 1, &c->screensaver_lock_delay);
    if (!strcmp(key, "screensaver_lock"))
        return parse_bool(val, &c->screensaver_lock);
    if (!strcmp(key, "lock_key"))
        return parse_lock_key(c, val);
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
    if (c->lock_mods == (4u | 1u) &&
        (c->lock_sym == (uint32_t)(unsigned char)c->copy ||
         c->lock_sym == (uint32_t)(unsigned char)c->paste)) {
        fprintf(stderr, "lock_key conflicts with copy_key or paste_key.\n");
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
                            .lock_key = "ctrl+alt+l",
                            .pixels = 18,
                            .lines = 10000,
                            .mib = 16,
                            .delay = 400,
                            .rate = 28,
                            .lock_mods = 4u | 2u,
                            .lock_sym = 'l',
                            .copy = 'c',
                            .paste = 'v',
                            .screensaver_lock = true};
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
