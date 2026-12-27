#include "input/keyboard.h"
#include "term/keyboard.h"

#include <linux/input-event-codes.h>
#include <locale.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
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
    bool composing;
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
    struct xkb_rule_names names = {.layout = layout,
                                   .variant = variant && *variant ? variant : NULL};
    in->map = xkb_keymap_new_from_names(in->ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!in->map)
        goto fail;
    static const char *const mod_names[6] = {
        XKB_MOD_NAME_SHIFT, XKB_MOD_NAME_ALT,  XKB_MOD_NAME_CTRL,
        XKB_MOD_NAME_LOGO,  XKB_MOD_NAME_CAPS, XKB_MOD_NAME_NUM,
    };
    for (int i = 0; i < 6; i++) {
        xkb_mod_index_t idx = xkb_keymap_mod_get_index(in->map, mod_names[i]);
        in->mod_bits[i] = idx != XKB_MOD_INVALID ? ((xkb_mod_mask_t)1u << idx) : 0;
    }
    struct xkb_compose_table *table = open_compose(in->ctx);
    if (!table)
        goto fail;
    in->compose = xkb_compose_state_new(table, XKB_COMPOSE_STATE_NO_FLAGS);
    xkb_compose_table_unref(table);
    if (in->compose && mc_input_reset(in)) {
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
        if (in->request)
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
        !(flags & MC_ALL_KEYS) && (in->composing || sym >= 0x1000) &&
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
    if (in->request)
        in->request(in->user, vt);
    return true;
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
