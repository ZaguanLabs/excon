#define _POSIX_C_SOURCE 200809L
#include "input/keyboard.h"
#include "term/keyboard.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <locale.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <xkbcommon/xkbcommon.h>

enum key_state { UP, HELD, LOCAL };

struct mc_input {
    struct mc_term *term;
    struct xkb_context *ctx;
    struct xkb_keymap *map;
    struct xkb_state *state;
    struct xkb_compose_state *compose;
    xkb_mod_mask_t mod_bits[6];
    unsigned cached_mods;
    bool composing, compose_tried, locked;
    uint8_t down[MC_INPUT_SLOTS][(KEY_CNT + 3) / 4];
    uint8_t count[KEY_CNT];
    mc_switch_vt request;
    void *user;
};

static inline uint8_t key_get(const struct mc_input *in, unsigned dev, unsigned code)
{
    return (uint8_t)((in->down[dev][code >> 2] >> ((code & 3u) * 2u)) & 3u);
}

static inline void key_set(struct mc_input *in, unsigned dev, unsigned code, uint8_t val)
{
    uint8_t *slot = &in->down[dev][code >> 2];
    unsigned shift = (code & 3u) * 2u;
    *slot = (uint8_t)((*slot & ~(3u << shift)) | ((val & 3u) << shift));
}

static void reset_compose(struct mc_input *in)
{
    if (in->compose)
        xkb_compose_state_reset(in->compose);
    in->composing = false;
}

static void refresh_mods(struct mc_input *in)
{
    static const uint8_t flags[6] = {
        MC_SHIFT, MC_ALT, MC_CTRL, MC_SUPER, MC_CAPS_LOCK, MC_NUM_LOCK,
    };
    xkb_mod_mask_t eff = xkb_state_serialize_mods(in->state, XKB_STATE_MODS_EFFECTIVE);
    unsigned mods = 0;
    for (int i = 0; i < 6; i++)
        if (eff & in->mod_bits[i])
            mods |= flags[i];
    in->cached_mods = mods;
}

bool mc_input_reset(struct mc_input *in)
{
    struct xkb_state *state = xkb_state_new(in->map);
    if (!state)
        return false;
    xkb_state_unref(in->state);
    in->state = state;
    reset_compose(in);
    memset(in->down, 0, sizeof in->down);
    memset(in->count, 0, sizeof in->count);
    refresh_mods(in);
    return true;
}

static struct xkb_compose_table *open_compose(struct xkb_context *ctx)
{
    const char *locales[] = {setlocale(LC_CTYPE, NULL), "C.UTF-8", "en_US.UTF-8"};
    for (size_t i = 0; i < sizeof locales / sizeof *locales; ++i) {
        if (!locales[i] || !*locales[i])
            continue;
        struct xkb_compose_table *table =
            xkb_compose_table_new_from_locale(ctx, locales[i], XKB_COMPOSE_COMPILE_NO_FLAGS);
        if (table)
            return table;
    }
    return NULL;
}

static bool ensure_compose(struct mc_input *in)
{
    if (in->compose)
        return true;
    if (in->compose_tried)
        return false;
    in->compose_tried = true;
    struct xkb_compose_table *table = open_compose(in->ctx);
    if (!table)
        return false;
    in->compose = xkb_compose_state_new(table, XKB_COMPOSE_STATE_NO_FLAGS);
    xkb_compose_table_unref(table);
    return in->compose != NULL;
}

static bool is_compose_lead(xkb_keysym_t sym)
{
    return sym == XKB_KEY_Multi_key || (sym >= 0xfe50 && sym <= 0xfeff) || sym >= 0x01000000;
}

enum {
    XKB_CACHE_MAGIC = 0x45584b31u,
    XKB_CACHE_STAMPS = 5,
    XKB_CACHE_MAX_BYTES = 262144,
};

struct xkb_stamp {
    uint8_t present;
    uint8_t pad[7];
    uint64_t dev, ino;
    int64_t mtime_sec, mtime_nsec;
    int64_t ctime_sec, ctime_nsec;
};

struct xkb_cache_hdr {
    uint32_t magic;
    uint32_t text_len;
    char layout[32];
    char variant[32];
    struct xkb_stamp stamps[XKB_CACHE_STAMPS];
};

static void xkb_fill_stamp(struct xkb_stamp *out, const char *path)
{
    *out = (struct xkb_stamp){0};
    if (!path || *path != '/')
        return;
    struct stat st;
    if (stat(path, &st) != 0)
        return;
    out->present = 1;
    out->dev = (uint64_t)st.st_dev;
    out->ino = (uint64_t)st.st_ino;
    out->mtime_sec = (int64_t)st.st_mtim.tv_sec;
    out->mtime_nsec = (int64_t)st.st_mtim.tv_nsec;
    out->ctime_sec = (int64_t)st.st_ctim.tv_sec;
    out->ctime_nsec = (int64_t)st.st_ctim.tv_nsec;
}

static bool xkb_cache_enabled(const char *layout, const char *variant)
{
    const char *r = getenv("XKB_CONFIG_ROOT"), *e = getenv("XKB_CONFIG_EXTRA_PATH");
    if ((r && *r) || (e && *e) || !layout || !*layout || strlen(layout) >= 32 ||
        strchr(layout, '/') || !strcmp(layout, ".") || !strcmp(layout, ".."))
        return false;
    return !variant || strlen(variant) < 32;
}

static bool xkb_cache_paths(char root[PATH_MAX], char dir[PATH_MAX], char file[PATH_MAX])
{
    const char *xdg = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    int n;
    if (xdg && *xdg == '/')
        n = snprintf(root, PATH_MAX, "%s", xdg);
    else if (home && *home == '/')
        n = snprintf(root, PATH_MAX, "%s/.cache", home);
    else
        return false;
    if (n <= 0 || (size_t)n >= PATH_MAX)
        return false;
    n = snprintf(dir, PATH_MAX, "%s/excon", root);
    if (n <= 0 || (size_t)n >= PATH_MAX)
        return false;
    n = snprintf(file, PATH_MAX, "%s/xkb-v1", dir);
    return n > 0 && (size_t)n < PATH_MAX;
}

static void collect_xkb_stamps(struct xkb_stamp stamps[XKB_CACHE_STAMPS], const char *layout)
{
    xkb_fill_stamp(&stamps[0], "/usr/share/X11/xkb/rules/evdev");
    char p[PATH_MAX];
    int n = snprintf(p, sizeof p, "/usr/share/X11/xkb/symbols/%s", layout);
    if (n > 0 && (size_t)n < sizeof p)
        xkb_fill_stamp(&stamps[1], p);
    else
        stamps[1] = (struct xkb_stamp){0};
    xkb_fill_stamp(&stamps[2], "/etc/xkb");
    const char *xcfg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    if (xcfg && *xcfg == '/' && (n = snprintf(p, sizeof p, "%s/xkb", xcfg)) > 0 &&
        (size_t)n < sizeof p)
        xkb_fill_stamp(&stamps[3], p);
    else if (home && *home == '/' && (n = snprintf(p, sizeof p, "%s/.config/xkb", home)) > 0 &&
             (size_t)n < sizeof p)
        xkb_fill_stamp(&stamps[3], p);
    else
        stamps[3] = (struct xkb_stamp){0};
    if (home && *home == '/' && (n = snprintf(p, sizeof p, "%s/.xkb", home)) > 0 &&
        (size_t)n < sizeof p)
        xkb_fill_stamp(&stamps[4], p);
    else
        stamps[4] = (struct xkb_stamp){0};
}

static struct xkb_keymap *xkb_cache_load(struct xkb_context *ctx, const char *layout,
                                         const char *variant)
{
    if (!xkb_cache_enabled(layout, variant))
        return NULL;
    char root[PATH_MAX], dir[PATH_MAX], path[PATH_MAX];
    if (!xkb_cache_paths(root, dir, path))
        return NULL;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
        (st.st_mode & 0002) || st.st_size <= (off_t)sizeof(struct xkb_cache_hdr) ||
        st.st_size > XKB_CACHE_MAX_BYTES) {
        close(fd);
        return NULL;
    }
    size_t total = (size_t)st.st_size;
    char *buf = malloc(total);
    if (!buf) {
        close(fd);
        return NULL;
    }
    size_t got = 0;
    while (got < total) {
        ssize_t r = read(fd, buf + got, total - got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    close(fd);
    if (got != total) {
        free(buf);
        return NULL;
    }
    struct xkb_cache_hdr hdr;
    memcpy(&hdr, buf, sizeof hdr);
    struct xkb_stamp cur[XKB_CACHE_STAMPS];
    collect_xkb_stamps(cur, layout);
    const char *v = variant ? variant : "";
    bool valid = hdr.magic == XKB_CACHE_MAGIC && hdr.layout[sizeof hdr.layout - 1] == '\0' &&
                 hdr.variant[sizeof hdr.variant - 1] == '\0' && !strcmp(hdr.layout, layout) &&
                 !strcmp(hdr.variant, v) && !memcmp(hdr.stamps, cur, sizeof cur) &&
                 hdr.text_len > 0 && sizeof hdr + hdr.text_len == total;
    struct xkb_keymap *map = NULL;
    if (valid)
        map = xkb_keymap_new_from_buffer(ctx, buf + sizeof hdr, hdr.text_len,
                                         XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    free(buf);
    return map;
}

static void xkb_cache_save(struct xkb_keymap *map, const char *layout, const char *variant)
{
    if (!xkb_cache_enabled(layout, variant))
        return;
    char root[PATH_MAX], dir[PATH_MAX], final_path[PATH_MAX];
    if (!xkb_cache_paths(root, dir, final_path))
        return;
    (void)mkdir(root, 0700);
    (void)mkdir(dir, 0700);
    struct stat dst;
    if (lstat(dir, &dst) != 0 || !S_ISDIR(dst.st_mode) || dst.st_uid != getuid())
        return;

    char *text = xkb_keymap_get_as_string(map, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (!text)
        return;
    size_t tlen = strlen(text);
    if (!tlen || sizeof(struct xkb_cache_hdr) + tlen > XKB_CACHE_MAX_BYTES) {
        free(text);
        return;
    }
    struct xkb_cache_hdr hdr = {.magic = XKB_CACHE_MAGIC, .text_len = (uint32_t)tlen};
    snprintf(hdr.layout, sizeof hdr.layout, "%s", layout);
    if (variant)
        snprintf(hdr.variant, sizeof hdr.variant, "%s", variant);
    collect_xkb_stamps(hdr.stamps, layout);

    static unsigned seq = 0;
    char tmp_path[PATH_MAX];
    int tn = snprintf(tmp_path, sizeof tmp_path, "%s/xkb-v1.%ld.%u", dir, (long)getpid(), ++seq);
    if (tn > 0 && (size_t)tn < sizeof tmp_path) {
        int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd >= 0) {
            const uint8_t *parts[2] = {(const uint8_t *)&hdr, (const uint8_t *)text};
            size_t lens[2] = {sizeof hdr, tlen};
            bool ok = true;
            for (int p = 0; p < 2 && ok; p++) {
                size_t done = 0;
                while (done < lens[p]) {
                    ssize_t w = write(fd, parts[p] + done, lens[p] - done);
                    if (w < 0 && errno == EINTR)
                        continue;
                    if (w <= 0) {
                        ok = false;
                        break;
                    }
                    done += (size_t)w;
                }
            }
            if (close(fd) != 0 || !ok || rename(tmp_path, final_path) != 0)
                unlink(tmp_path);
        }
    }
    free(text);
}

struct mc_input *mc_input_new_variant(struct mc_term *term, const char *layout, const char *variant,
                                      mc_switch_vt request, void *ctx)
{
    struct mc_input *in = calloc(1, sizeof *in);
    if (!in)
        return NULL;
    in->term = term;
    in->request = request;
    in->user = ctx;
    in->ctx = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
    if (!in->ctx)
        goto fail;
    const char *var = variant && *variant ? variant : NULL;
    in->map = xkb_cache_load(in->ctx, layout, var);
    if (!in->map) {
        struct xkb_rule_names names = {.layout = layout, .variant = var};
        in->map = xkb_keymap_new_from_names(in->ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (!in->map)
            goto fail;
        xkb_cache_save(in->map, layout, var);
    }
    static const char *const mod_names[6] = {
        XKB_MOD_NAME_SHIFT, XKB_MOD_NAME_ALT,  XKB_MOD_NAME_CTRL,
        XKB_MOD_NAME_LOGO,  XKB_MOD_NAME_CAPS, XKB_MOD_NAME_NUM,
    };
    for (int i = 0; i < 6; i++) {
        xkb_mod_index_t idx = xkb_keymap_mod_get_index(in->map, mod_names[i]);
        in->mod_bits[i] = idx != XKB_MOD_INVALID ? ((xkb_mod_mask_t)1u << idx) : 0;
    }
    if (mc_input_reset(in)) {
        malloc_trim(0);
        return in;
    }
fail:
    mc_input_free(in);
    return NULL;
}

struct mc_input *mc_input_new(struct mc_term *term, const char *layout, mc_switch_vt request,
                              void *ctx)
{
    return mc_input_new_variant(term, layout, NULL, request, ctx);
}

void mc_input_free(struct mc_input *in)
{
    if (!in)
        return;
    xkb_compose_state_unref(in->compose);
    xkb_state_unref(in->state);
    xkb_keymap_unref(in->map);
    xkb_context_unref(in->ctx);
    free(in);
    malloc_trim(0);
}

static uint32_t level(struct mc_input *in, xkb_keycode_t key, xkb_layout_index_t group,
                      xkb_level_index_t index)
{
    const xkb_keysym_t *syms;
    if (xkb_keymap_key_get_syms_by_level(in->map, key, group, index, &syms) != 1)
        return 0;
    return xkb_keysym_to_utf32(syms[0]);
}

/* Standard PC-101 US base layout key for Kitty alternate-key reporting. */
static uint32_t pc101_base(unsigned code)
{
    static const uint8_t map[KEY_SPACE + 1] = {
        [KEY_1] = '1',         [KEY_2] = '2',          [KEY_3] = '3',        [KEY_4] = '4',
        [KEY_5] = '5',         [KEY_6] = '6',          [KEY_7] = '7',        [KEY_8] = '8',
        [KEY_9] = '9',         [KEY_0] = '0',          [KEY_MINUS] = '-',    [KEY_EQUAL] = '=',
        [KEY_Q] = 'q',         [KEY_W] = 'w',          [KEY_E] = 'e',        [KEY_R] = 'r',
        [KEY_T] = 't',         [KEY_Y] = 'y',          [KEY_U] = 'u',        [KEY_I] = 'i',
        [KEY_O] = 'o',         [KEY_P] = 'p',          [KEY_LEFTBRACE] = '[',
        [KEY_RIGHTBRACE] = ']', [KEY_A] = 'a',         [KEY_S] = 's',        [KEY_D] = 'd',
        [KEY_F] = 'f',         [KEY_G] = 'g',          [KEY_H] = 'h',        [KEY_J] = 'j',
        [KEY_K] = 'k',         [KEY_L] = 'l',          [KEY_SEMICOLON] = ';',
        [KEY_APOSTROPHE] = '\'', [KEY_GRAVE] = '`',    [KEY_BACKSLASH] = '\\',
        [KEY_Z] = 'z',         [KEY_X] = 'x',          [KEY_C] = 'c',        [KEY_V] = 'v',
        [KEY_B] = 'b',         [KEY_N] = 'n',          [KEY_M] = 'm',        [KEY_COMMA] = ',',
        [KEY_DOT] = '.',       [KEY_SLASH] = '/',      [KEY_SPACE] = ' ',
    };
    return code <= KEY_SPACE ? map[code] : 0;
}

static inline unsigned function_number(unsigned code)
{
    if (code >= KEY_F1 && code <= KEY_F10)
        return code - KEY_F1 + 1;
    return code == KEY_F11 ? 11 : code == KEY_F12 ? 12 : 0;
}

bool mc_input_event(struct mc_input *in, unsigned device, unsigned code, enum mc_action action)
{
    if (device >= MC_INPUT_SLOTS || code >= KEY_CNT || action < MC_PRESS || action > MC_RELEASE)
        return false;
    uint8_t prev = key_get(in, device, code);
    xkb_keycode_t key = code + 8;
    if ((prev == UP) != (action == MC_PRESS))
        return true; /* Duplicate press or stale event after a seat transition. */
    bool local = prev == LOCAL;
    if (action == MC_PRESS) {
        key_set(in, device, code, HELD);
        if (++in->count[code] == 1 &&
            (xkb_state_update_key(in->state, key, XKB_KEY_DOWN) & XKB_STATE_MODS_EFFECTIVE))
            refresh_mods(in);
    } else if (action == MC_RELEASE) {
        key_set(in, device, code, UP);
        if (--in->count[code] == 0 &&
            (xkb_state_update_key(in->state, key, XKB_KEY_UP) & XKB_STATE_MODS_EFFECTIVE))
            refresh_mods(in);
    }
    if (local && action != MC_REPEAT)
        return true;
    if (!in->term)
        return true;

    unsigned flags = mc_term_flags(in->term);
    if (action == MC_RELEASE && !(flags & MC_EVENTS))
        return mc_term_ok(in->term);

    unsigned mods = in->cached_mods;
    unsigned kmods = mods & MC_KEY_MODS;
    if (local && action == MC_REPEAT &&
        !mc_term_local(in->term, mods, xkb_state_key_get_one_sym(in->state, key)) &&
        !(kmods == MC_SHIFT && (code == KEY_PAGEUP || code == KEY_PAGEDOWN)))
        return true;
    unsigned vt = function_number(code);
    if (action == MC_PRESS && vt && kmods == (MC_CTRL | MC_ALT)) {
        key_set(in, device, code, LOCAL);
        reset_compose(in);
        if (!in->locked && in->request)
            in->request(in->user, vt);
        return true;
    }
    if (action == MC_PRESS && !mc_term_alternate(in->term)) {
        const struct mc_history *history = mc_term_history(in->term);
        bool paging = kmods == MC_SHIFT && (code == KEY_PAGEUP || code == KEY_PAGEDOWN);
        /* Swallow the matching release even if this press leaves history. */
        if (paging || history->top != history->next)
            key_set(in, device, code, LOCAL);
    }

    xkb_keysym_t sym = xkb_state_key_get_one_sym(in->state, key);
    if (action == MC_PRESS && mc_term_local(in->term, mods, sym)) {
        key_set(in, device, code, LOCAL);
        reset_compose(in);
    }

    /* Fast path for plain printable ASCII without active compose or Kitty all-keys. */
    if (!in->composing && sym >= 0x20 && sym <= 0x7e && !(flags & MC_ALL_KEYS) &&
        !(kmods & (MC_CTRL | MC_ALT | MC_SUPER))) {
        char ascii[2] = {(char)sym, '\0'};
        struct mc_key event = {
            .sym = sym,
            .mods = mods,
            .action = action,
            .text = ascii,
        };
        return mc_term_key(in->term, &event);
    }

    xkb_layout_index_t group = xkb_state_key_get_layout(in->state, key);
    if (group == XKB_LAYOUT_INVALID)
        return true;
    char text[64];
    int len = xkb_state_key_get_utf8(in->state, key, text, sizeof text);
    if (action != MC_RELEASE && !(kmods & (MC_CTRL | MC_ALT | MC_SUPER)) &&
        !(flags & MC_ALL_KEYS) && (in->composing || is_compose_lead(sym)) && ensure_compose(in) &&
        xkb_compose_state_feed(in->compose, sym) == XKB_COMPOSE_FEED_ACCEPTED) {
        switch (xkb_compose_state_get_status(in->compose)) {
        case XKB_COMPOSE_COMPOSING:
            in->composing = true;
            return true;
        case XKB_COMPOSE_CANCELLED:
            reset_compose(in);
            return true;
        case XKB_COMPOSE_COMPOSED:
            len = xkb_compose_state_get_utf8(in->compose, text, sizeof text);
            reset_compose(in);
            break;
        case XKB_COMPOSE_NOTHING:
            in->composing = false;
            break;
        }
    }
    if (len < 0 || (size_t)len >= sizeof text)
        return false;
    text[len] = '\0';
    bool need_alts = (flags & MC_ALL_KEYS) || (kmods & (MC_ALT | MC_CTRL | MC_SUPER));
    uint32_t plain = 0, shifted = 0, base = 0;
    if (need_alts) {
        plain = level(in, key, group, 0);
        if (flags & MC_ALTERNATES) {
            shifted = level(in, key, group, 1);
            base = pc101_base(code);
            if (!base)
                base = level(in, key, 0, 0);
        } else if (kmods & MC_SHIFT) {
            shifted = level(in, key, group, 1);
        }
    }
    struct mc_key event = {
        .sym = sym,
        .mods = mods,
        .action = action,
        .text = text,
        .plain = plain,
        .shifted = shifted,
        .base = base,
    };
    return mc_term_key(in->term, &event);
}

bool mc_input_absorb(struct mc_input *in, unsigned device, unsigned code, enum mc_action action)
{
    if (!in || device >= MC_INPUT_SLOTS || code >= KEY_CNT ||
        (action != MC_PRESS && action != MC_RELEASE))
        return false;
    uint8_t prev = key_get(in, device, code);
    xkb_keycode_t key = code + 8;
    if ((prev == UP) != (action == MC_PRESS))
        return true;
    if (action == MC_PRESS) {
        key_set(in, device, code, LOCAL);
        if (++in->count[code] == 1 &&
            (xkb_state_update_key(in->state, key, XKB_KEY_DOWN) & XKB_STATE_MODS_EFFECTIVE))
            refresh_mods(in);
        reset_compose(in);
    } else {
        key_set(in, device, code, UP);
        if (--in->count[code] == 0 &&
            (xkb_state_update_key(in->state, key, XKB_KEY_UP) & XKB_STATE_MODS_EFFECTIVE))
            refresh_mods(in);
    }
    return true;
}

bool mc_input_vt_switch(struct mc_input *in, unsigned device, unsigned code)
{
    if (!in || device >= MC_INPUT_SLOTS || code >= KEY_CNT)
        return false;
    unsigned vt = function_number(code);
    if (!vt)
        return false;
    if (key_get(in, device, code) != UP)
        return true;
    key_set(in, device, code, LOCAL);
    if (++in->count[code] == 1 &&
        (xkb_state_update_key(in->state, code + 8, XKB_KEY_DOWN) & XKB_STATE_MODS_EFFECTIVE))
        refresh_mods(in);
    reset_compose(in);
    if (!in->locked && in->request)
        in->request(in->user, vt);
    return true;
}

void mc_input_set_term(struct mc_input *in, struct mc_term *term)
{
    if (!in)
        return;
    in->term = term;
    reset_compose(in);
}

struct mc_term *mc_input_term(const struct mc_input *in)
{
    return in ? in->term : NULL;
}

void mc_input_set_locked(struct mc_input *in, bool locked)
{
    if (in)
        in->locked = locked;
}

bool mc_input_match_key(const struct mc_input *in, unsigned code, unsigned live_mods,
                        unsigned want_mods, uint32_t want_sym)
{
    if (!in || code >= KEY_CNT || !want_mods || !want_sym)
        return false;
    if ((live_mods & MC_KEY_MODS) != (want_mods & MC_KEY_MODS))
        return false;
    xkb_keycode_t key = code + 8;
    xkb_layout_index_t group = xkb_state_key_get_layout(in->state, key);
    if (group != XKB_LAYOUT_INVALID) {
        const xkb_keysym_t *syms = NULL;
        if (xkb_keymap_key_get_syms_by_level(in->map, key, group, 0, &syms) == 1 &&
            xkb_keysym_to_lower(syms[0]) == want_sym)
            return true;
    }
    xkb_keysym_t sym = xkb_keysym_to_lower(xkb_state_key_get_one_sym(in->state, key));
    return sym == want_sym;
}

void mc_input_sync_locks(struct mc_input *in, bool caps, bool num)
{
    if (!in)
        return;
    xkb_mod_mask_t locked = xkb_state_serialize_mods(in->state, XKB_STATE_MODS_LOCKED);
    if (in->mod_bits[4]) {
        if (caps)
            locked |= in->mod_bits[4];
        else
            locked &= ~in->mod_bits[4];
    }
    if (in->mod_bits[5]) {
        if (num)
            locked |= in->mod_bits[5];
        else
            locked &= ~in->mod_bits[5];
    }
    xkb_state_update_mask(in->state, xkb_state_serialize_mods(in->state, XKB_STATE_MODS_DEPRESSED),
                          xkb_state_serialize_mods(in->state, XKB_STATE_MODS_LATCHED), locked,
                          xkb_state_serialize_layout(in->state, XKB_STATE_LAYOUT_DEPRESSED),
                          xkb_state_serialize_layout(in->state, XKB_STATE_LAYOUT_LATCHED),
                          xkb_state_serialize_layout(in->state, XKB_STATE_LAYOUT_LOCKED));
    refresh_mods(in);
}

unsigned mc_input_mods(struct mc_input *in)
{
    return in->cached_mods & MC_KEY_MODS;
}

bool mc_input_repeats(struct mc_input *in, unsigned code)
{
    return code < KEY_CNT && !function_number(code) && xkb_keymap_key_repeats(in->map, code + 8);
}
