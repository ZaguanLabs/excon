#include "input/keyboard.h"
#include "term/keyboard.h"

#include <linux/input-event-codes.h>
#include <locale.h>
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
    uint8_t down[MC_INPUT_SLOTS][KEY_CNT], count[KEY_CNT];
    mc_switch_vt request;
    void *user;
};

bool mc_input_reset(struct mc_input *in)
{
    struct xkb_state *state = xkb_state_new(in->map);
    if (!state)
        return false;
    xkb_state_unref(in->state);
    in->state = state;
    xkb_compose_state_reset(in->compose);
    memset(in->down, 0, sizeof in->down);
    memset(in->count, 0, sizeof in->count);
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
    struct xkb_compose_table *table = open_compose(in->ctx);
    if (!table)
        goto fail;
    in->compose = xkb_compose_state_new(table, XKB_COMPOSE_STATE_NO_FLAGS);
    xkb_compose_table_unref(table);
    if (in->compose && mc_input_reset(in))
        return in;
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
}

static unsigned modifiers(struct xkb_state *s)
{
    unsigned mods = 0;
    if (xkb_state_mod_name_is_active(s, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MC_SHIFT;
    if (xkb_state_mod_name_is_active(s, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MC_ALT;
    if (xkb_state_mod_name_is_active(s, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MC_CTRL;
    if (xkb_state_mod_name_is_active(s, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MC_SUPER;
    if (xkb_state_mod_name_is_active(s, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MC_CAPS_LOCK;
    if (xkb_state_mod_name_is_active(s, XKB_MOD_NAME_NUM, XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= MC_NUM_LOCK;
    return mods;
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
    switch (code) {
    case KEY_1:
        return '1';
    case KEY_2:
        return '2';
    case KEY_3:
        return '3';
    case KEY_4:
        return '4';
    case KEY_5:
        return '5';
    case KEY_6:
        return '6';
    case KEY_7:
        return '7';
    case KEY_8:
        return '8';
    case KEY_9:
        return '9';
    case KEY_0:
        return '0';
    case KEY_MINUS:
        return '-';
    case KEY_EQUAL:
        return '=';
    case KEY_Q:
        return 'q';
    case KEY_W:
        return 'w';
    case KEY_E:
        return 'e';
    case KEY_R:
        return 'r';
    case KEY_T:
        return 't';
    case KEY_Y:
        return 'y';
    case KEY_U:
        return 'u';
    case KEY_I:
        return 'i';
    case KEY_O:
        return 'o';
    case KEY_P:
        return 'p';
    case KEY_LEFTBRACE:
        return '[';
    case KEY_RIGHTBRACE:
        return ']';
    case KEY_A:
        return 'a';
    case KEY_S:
        return 's';
    case KEY_D:
        return 'd';
    case KEY_F:
        return 'f';
    case KEY_G:
        return 'g';
    case KEY_H:
        return 'h';
    case KEY_J:
        return 'j';
    case KEY_K:
        return 'k';
    case KEY_L:
        return 'l';
    case KEY_SEMICOLON:
        return ';';
    case KEY_APOSTROPHE:
        return '\'';
    case KEY_GRAVE:
        return '`';
    case KEY_BACKSLASH:
        return '\\';
    case KEY_Z:
        return 'z';
    case KEY_X:
        return 'x';
    case KEY_C:
        return 'c';
    case KEY_V:
        return 'v';
    case KEY_B:
        return 'b';
    case KEY_N:
        return 'n';
    case KEY_M:
        return 'm';
    case KEY_COMMA:
        return ',';
    case KEY_DOT:
        return '.';
    case KEY_SLASH:
        return '/';
    case KEY_SPACE:
        return ' ';
    default:
        return 0;
    }
}

static unsigned function_number(unsigned code)
{
    if (code >= KEY_F1 && code <= KEY_F10)
        return code - KEY_F1 + 1;
    return code == KEY_F11 ? 11 : code == KEY_F12 ? 12 : 0;
}

bool mc_input_event(struct mc_input *in, unsigned device, unsigned code, enum mc_action action)
{
    if (device >= MC_INPUT_SLOTS || code >= KEY_CNT || action < MC_PRESS || action > MC_RELEASE)
        return false;
    uint8_t *held = &in->down[device][code];
    xkb_keycode_t key = code + 8;
    if ((*held == UP) != (action == MC_PRESS))
        return true; /* Duplicate press or stale event after a seat transition. */
    bool local = *held == LOCAL;
    if (action == MC_PRESS) {
        *held = HELD;
        if (++in->count[code] == 1)
            xkb_state_update_key(in->state, key, XKB_KEY_DOWN);
    } else if (action == MC_RELEASE) {
        *held = UP;
        if (--in->count[code] == 0)
            xkb_state_update_key(in->state, key, XKB_KEY_UP);
    }
    if (local && action != MC_REPEAT)
        return true;
    unsigned mods = modifiers(in->state);
    unsigned kmods = mods & MC_KEY_MODS;
    if (local && action == MC_REPEAT &&
        !mc_term_local(in->term, mods, xkb_state_key_get_one_sym(in->state, key)) &&
        !(kmods == MC_SHIFT && (code == KEY_PAGEUP || code == KEY_PAGEDOWN)))
        return true;
    unsigned vt = function_number(code);
    if (action == MC_PRESS && vt && kmods == (MC_CTRL | MC_ALT)) {
        *held = LOCAL;
        xkb_compose_state_reset(in->compose);
        if (in->request)
            in->request(in->user, vt);
        return true;
    }
    if (action == MC_PRESS && !mc_term_alternate(in->term)) {
        const struct mc_history *history = mc_term_history(in->term);
        bool paging = kmods == MC_SHIFT && (code == KEY_PAGEUP || code == KEY_PAGEDOWN);
        /* Swallow the matching release even if this press leaves history. */
        if (paging || history->top != history->next)
            *held = LOCAL;
    }

    xkb_keysym_t sym = xkb_state_key_get_one_sym(in->state, key);
    if (action == MC_PRESS && mc_term_local(in->term, mods, sym)) {
        *held = LOCAL;
        xkb_compose_state_reset(in->compose);
    }
    xkb_layout_index_t group = xkb_state_key_get_layout(in->state, key);
    if (group == XKB_LAYOUT_INVALID)
        return true;
    char text[64] = {0};
    int len = xkb_state_key_get_utf8(in->state, key, text, sizeof text);
    if (action != MC_RELEASE && !(kmods & (MC_CTRL | MC_ALT | MC_SUPER)) &&
        !(mc_term_flags(in->term) & MC_ALL_KEYS) &&
        xkb_compose_state_feed(in->compose, sym) == XKB_COMPOSE_FEED_ACCEPTED) {
        switch (xkb_compose_state_get_status(in->compose)) {
        case XKB_COMPOSE_COMPOSING:
            return true;
        case XKB_COMPOSE_CANCELLED:
            xkb_compose_state_reset(in->compose);
            return true;
        case XKB_COMPOSE_COMPOSED:
            len = xkb_compose_state_get_utf8(in->compose, text, sizeof text);
            xkb_compose_state_reset(in->compose);
            break;
        case XKB_COMPOSE_NOTHING:
            break;
        }
    }
    if (len < 0 || (size_t)len >= sizeof text)
        return false;
    uint32_t base = pc101_base(code);
    if (!base)
        base = level(in, key, 0, 0);
    struct mc_key event = {
        .sym = sym,
        .mods = mods,
        .action = action,
        .text = text,
        .plain = level(in, key, group, 0),
        .shifted = level(in, key, group, 1),
        .base = base,
    };
    return mc_term_key(in->term, &event);
}

bool mc_input_vt_switch(struct mc_input *in, unsigned device, unsigned code)
{
    if (!in || device >= MC_INPUT_SLOTS || code >= KEY_CNT)
        return false;
    unsigned vt = function_number(code);
    if (!vt)
        return false;
    uint8_t *held = &in->down[device][code];
    if (*held != UP)
        return true;
    *held = LOCAL;
    if (++in->count[code] == 1)
        xkb_state_update_key(in->state, code + 8, XKB_KEY_DOWN);
    xkb_compose_state_reset(in->compose);
    if (in->request)
        in->request(in->user, vt);
    return true;
}

void mc_input_sync_locks(struct mc_input *in, bool caps, bool num)
{
    if (!in)
        return;
    xkb_mod_mask_t locked = xkb_state_serialize_mods(in->state, XKB_STATE_MODS_LOCKED);
    xkb_mod_index_t ci = xkb_keymap_mod_get_index(in->map, XKB_MOD_NAME_CAPS);
    xkb_mod_index_t ni = xkb_keymap_mod_get_index(in->map, XKB_MOD_NAME_NUM);
    if (ci != XKB_MOD_INVALID) {
        if (caps)
            locked |= (xkb_mod_mask_t)1u << ci;
        else
            locked &= ~((xkb_mod_mask_t)1u << ci);
    }
    if (ni != XKB_MOD_INVALID) {
        if (num)
            locked |= (xkb_mod_mask_t)1u << ni;
        else
            locked &= ~((xkb_mod_mask_t)1u << ni);
    }
    xkb_state_update_mask(in->state, xkb_state_serialize_mods(in->state, XKB_STATE_MODS_DEPRESSED),
                          xkb_state_serialize_mods(in->state, XKB_STATE_MODS_LATCHED), locked,
                          xkb_state_serialize_layout(in->state, XKB_STATE_LAYOUT_DEPRESSED),
                          xkb_state_serialize_layout(in->state, XKB_STATE_LAYOUT_LATCHED),
                          xkb_state_serialize_layout(in->state, XKB_STATE_LAYOUT_LOCKED));
}

unsigned mc_input_mods(struct mc_input *in)
{
    return modifiers(in->state) & MC_KEY_MODS;
}

bool mc_input_repeats(struct mc_input *in, unsigned code)
{
    return code < KEY_CNT && !function_number(code) && xkb_keymap_key_repeats(in->map, code + 8);
}
