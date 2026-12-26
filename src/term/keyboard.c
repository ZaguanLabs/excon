#include "term/keyboard.h"

#include <stdio.h>
#include <string.h>
#include <xkbcommon/xkbcommon-keysyms.h>

void mc_modes_change(struct mc_modes *m, char op, unsigned value, unsigned how)
{
    if (op == '<') {
        if (value > m->depth)
            *m = (struct mc_modes){0};
        else if (value) {
            m->depth -= value;
            m->current = m->saved[m->depth];
        }
        return;
    }
    value &= MC_SUPPORTED_FLAGS;
    if (op == '>') {
        if (m->depth == MC_STACK_DEPTH) {
            --m->depth;
            memmove(m->saved, m->saved + 1, m->depth * sizeof(*m->saved));
        }
        m->saved[m->depth++] = m->current;
        m->current = value;
    } else if (op == '=') {
        switch (how) {
        case 1:
            m->current = value;
            break;
        case 2:
            m->current |= value;
            break;
        case 3:
            m->current &= ~value;
            break;
        }
    }
}

enum key_kind {
    KEY_NAV,
    KEY_CORE,
    KEY_FUNC,
    KEY_MOD_ONLY,
    KEY_KP_CHAR,
    KEY_KP_NAV,
};

struct functional {
    uint32_t sym;
    unsigned code;
    char final;
    enum key_kind kind;
    unsigned legacy_code;
    char legacy_final;
};

static const struct functional special[] = {
    {XKB_KEY_Up, 1, 'A', KEY_NAV, 0, 0},
    {XKB_KEY_Down, 1, 'B', KEY_NAV, 0, 0},
    {XKB_KEY_Right, 1, 'C', KEY_NAV, 0, 0},
    {XKB_KEY_Left, 1, 'D', KEY_NAV, 0, 0},
    {XKB_KEY_Begin, 1, 'E', KEY_NAV, 0, 0},
    {XKB_KEY_Home, 1, 'H', KEY_NAV, 0, 0},
    {XKB_KEY_End, 1, 'F', KEY_NAV, 0, 0},
    {XKB_KEY_Insert, 2, '~', KEY_NAV, 0, 0},
    {XKB_KEY_Delete, 3, '~', KEY_NAV, 0, 0},
    {XKB_KEY_Page_Up, 5, '~', KEY_NAV, 0, 0},
    {XKB_KEY_Page_Down, 6, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F1, 1, 'P', KEY_NAV, 0, 0},
    {XKB_KEY_F2, 1, 'Q', KEY_NAV, 0, 0},
    {XKB_KEY_F3, 13, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F4, 1, 'S', KEY_NAV, 0, 0},
    {XKB_KEY_F5, 15, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F6, 17, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F7, 18, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F8, 19, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F9, 20, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F10, 21, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F11, 23, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F12, 24, '~', KEY_NAV, 0, 0},
    {XKB_KEY_F13, 57376, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F14, 57377, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F15, 57378, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F16, 57379, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F17, 57380, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F18, 57381, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F19, 57382, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F20, 57383, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F21, 57384, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F22, 57385, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F23, 57386, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F24, 57387, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F25, 57388, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F26, 57389, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F27, 57390, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F28, 57391, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F29, 57392, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F30, 57393, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F31, 57394, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F32, 57395, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F33, 57396, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F34, 57397, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_F35, 57398, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_Return, 13, 'u', KEY_CORE, 0, 0},
    {XKB_KEY_Tab, 9, 'u', KEY_CORE, 0, 0},
    {XKB_KEY_ISO_Left_Tab, 9, 'u', KEY_CORE, 0, 0},
    {XKB_KEY_BackSpace, 127, 'u', KEY_CORE, 0, 0},
    {XKB_KEY_Escape, 27, 'u', KEY_CORE, 0, 0},
    {XKB_KEY_Print, 57361, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_Pause, 57362, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_Menu, 57363, 'u', KEY_FUNC, 0, 0},
    {XKB_KEY_Caps_Lock, 57358, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Scroll_Lock, 57359, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Num_Lock, 57360, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Shift_L, 57441, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Control_L, 57442, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Alt_L, 57443, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Super_L, 57444, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Hyper_L, 57445, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Meta_L, 57446, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Shift_R, 57447, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Control_R, 57448, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Alt_R, 57449, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Super_R, 57450, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Hyper_R, 57451, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_Meta_R, 57452, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_ISO_Level3_Shift, 57453, 'u', KEY_MOD_ONLY, 0, 0},
    {XKB_KEY_KP_0, 57399, 'u', KEY_KP_CHAR, '0', 0},
    {XKB_KEY_KP_1, 57400, 'u', KEY_KP_CHAR, '1', 0},
    {XKB_KEY_KP_2, 57401, 'u', KEY_KP_CHAR, '2', 0},
    {XKB_KEY_KP_3, 57402, 'u', KEY_KP_CHAR, '3', 0},
    {XKB_KEY_KP_4, 57403, 'u', KEY_KP_CHAR, '4', 0},
    {XKB_KEY_KP_5, 57404, 'u', KEY_KP_CHAR, '5', 0},
    {XKB_KEY_KP_6, 57405, 'u', KEY_KP_CHAR, '6', 0},
    {XKB_KEY_KP_7, 57406, 'u', KEY_KP_CHAR, '7', 0},
    {XKB_KEY_KP_8, 57407, 'u', KEY_KP_CHAR, '8', 0},
    {XKB_KEY_KP_9, 57408, 'u', KEY_KP_CHAR, '9', 0},
    {XKB_KEY_KP_Decimal, 57409, 'u', KEY_KP_CHAR, '.', 0},
    {XKB_KEY_KP_Divide, 57410, 'u', KEY_KP_CHAR, '/', 0},
    {XKB_KEY_KP_Multiply, 57411, 'u', KEY_KP_CHAR, '*', 0},
    {XKB_KEY_KP_Subtract, 57412, 'u', KEY_KP_CHAR, '-', 0},
    {XKB_KEY_KP_Add, 57413, 'u', KEY_KP_CHAR, '+', 0},
    {XKB_KEY_KP_Enter, 57414, 'u', KEY_KP_CHAR, '\r', 0},
    {XKB_KEY_KP_Equal, 57415, 'u', KEY_KP_CHAR, '=', 0},
    {XKB_KEY_KP_Separator, 57416, 'u', KEY_KP_CHAR, ',', 0},
    {XKB_KEY_KP_Left, 57417, 'u', KEY_KP_NAV, 1, 'D'},
    {XKB_KEY_KP_Right, 57418, 'u', KEY_KP_NAV, 1, 'C'},
    {XKB_KEY_KP_Up, 57419, 'u', KEY_KP_NAV, 1, 'A'},
    {XKB_KEY_KP_Down, 57420, 'u', KEY_KP_NAV, 1, 'B'},
    {XKB_KEY_KP_Page_Up, 57421, 'u', KEY_KP_NAV, 5, '~'},
    {XKB_KEY_KP_Page_Down, 57422, 'u', KEY_KP_NAV, 6, '~'},
    {XKB_KEY_KP_Home, 57423, 'u', KEY_KP_NAV, 1, 'H'},
    {XKB_KEY_KP_End, 57424, 'u', KEY_KP_NAV, 1, 'F'},
    {XKB_KEY_KP_Insert, 57425, 'u', KEY_KP_NAV, 2, '~'},
    {XKB_KEY_KP_Delete, 57426, 'u', KEY_KP_NAV, 3, '~'},
    {XKB_KEY_KP_Begin, 57427, 'u', KEY_KP_NAV, 1, 'E'},
};

static bool csi(mc_sink sink, void *ctx, unsigned code, char final, unsigned mods,
                enum mc_action action, uint32_t shifted, uint32_t base)
{
    char bytes[80], alt[32] = "", event[8] = "";
    if (shifted && base)
        snprintf(alt, sizeof alt, ":%u:%u", shifted, base);
    else if (shifted)
        snprintf(alt, sizeof alt, ":%u", shifted);
    else if (base)
        snprintf(alt, sizeof alt, "::%u", base);
    if (action != MC_PRESS)
        snprintf(event, sizeof event, ":%u", (unsigned)action);
    int n;
    if (mods || action != MC_PRESS)
        n = snprintf(bytes, sizeof bytes, "\033[%u%s;%u%s%c", code, alt, mods + 1, event, final);
    else if (code == 1 && final != 'u')
        n = snprintf(bytes, sizeof bytes, "\033[%c", final);
    else
        n = snprintf(bytes, sizeof bytes, "\033[%u%s%c", code, alt, final);
    return n > 0 && (size_t)n < sizeof bytes && sink(ctx, bytes, (size_t)n);
}

static int legacy_ctrl_byte(const struct mc_key *key, unsigned key_mods)
{
    uint32_t ch = key->plain;
    if ((key_mods & MC_SHIFT) &&
        (key->shifted == '@' || key->shifted == '^' || key->shifted == '_'))
        ch = key->shifted;
    if (ch == ' ' || ch == '2')
        return 0;
    if (ch >= '@' && ch <= 'z')
        return (int)(ch & 31);
    if (ch >= '3' && ch <= '7')
        return (int)(ch - '3' + 27);
    if (ch == '/')
        return 31;
    if (ch == '8')
        return 127;
    return -1;
}

bool mc_encode_key(const struct mc_key *key, unsigned flags, bool application_cursor, mc_sink sink,
                   void *ctx)
{
    const unsigned key_mods = key->mods & MC_KEY_MODS;
    const unsigned kitty_mods = key->mods & (MC_KEY_MODS | MC_CAPS_LOCK | MC_NUM_LOCK);
    bool all = flags & MC_ALL_KEYS;
    bool enhanced = all || (flags & MC_DISAMBIGUATE);
    if (key->action == MC_RELEASE && !(flags & MC_EVENTS))
        return true;
    enum mc_action action = flags & MC_EVENTS ? key->action : MC_PRESS;
    for (size_t i = 0; i < sizeof special / sizeof *special; ++i) {
        const struct functional *f = &special[i];
        if (f->sym != key->sym)
            continue;
        if (f->kind == KEY_MOD_ONLY)
            return !all || csi(sink, ctx, f->code, f->final, kitty_mods, action, 0, 0);
        if (f->kind == KEY_FUNC) {
            if (!enhanced)
                return true;
            unsigned m = key_mods || all || action != MC_PRESS ? kitty_mods : 0;
            return csi(sink, ctx, f->code, f->final, m, action, 0, 0);
        }
        if (f->kind == KEY_KP_CHAR) {
            if (enhanced) {
                unsigned m = key_mods || all || action != MC_PRESS ? kitty_mods : 0;
                return csi(sink, ctx, f->code, f->final, m, action, 0, 0);
            }
            if (key->action == MC_RELEASE)
                return true;
            if (key_mods == MC_ALT) {
                char pair[] = {27, (char)f->legacy_code};
                return sink(ctx, pair, sizeof pair);
            }
            if (!key_mods || (key_mods == MC_SHIFT && f->legacy_code == '\r')) {
                char ch = (char)f->legacy_code;
                return sink(ctx, &ch, 1);
            }
            return true;
        }
        if (f->kind == KEY_KP_NAV) {
            if (enhanced) {
                unsigned m = key_mods || all || action != MC_PRESS ? kitty_mods : 0;
                return csi(sink, ctx, f->code, f->final, m, action, 0, 0);
            }
            if (!key_mods && action == MC_PRESS && application_cursor && f->legacy_code == 1) {
                char ss3[] = {27, 'O', f->legacy_final};
                return sink(ctx, ss3, sizeof ss3);
            }
            if (key->action == MC_RELEASE && !(flags & MC_EVENTS))
                return true;
            return csi(sink, ctx, f->legacy_code, f->legacy_final, key_mods, action, 0, 0);
        }
        if (f->kind == KEY_CORE && !all) {
            if (!key_mods && (f->code != 27 || !enhanced)) {
                if (key->action == MC_RELEASE)
                    return true;
                char ch = (char)f->code;
                return sink(ctx, &ch, 1);
            }
            if (!enhanced) {
                if (key->action == MC_RELEASE)
                    return true;
                if (key_mods == MC_SHIFT && f->code == 9)
                    return sink(ctx, "\033[Z", 3);
                if (key_mods == MC_ALT) {
                    char pair[] = {27, (char)f->code};
                    return sink(ctx, pair, sizeof pair);
                }
                if (key_mods == MC_SHIFT && (f->code == 13 || f->code == 127)) {
                    char ch = (char)f->code;
                    return sink(ctx, &ch, 1);
                }
                if (key_mods == MC_CTRL && f->code == 127)
                    return sink(ctx, "\010", 1);
                if (key_mods == (MC_CTRL | MC_ALT) && f->code == 127)
                    return sink(ctx, "\033\010", 2);
            }
        }
        if (!key_mods && action == MC_PRESS && !enhanced &&
            ((key->sym >= XKB_KEY_F1 && key->sym <= XKB_KEY_F4) ||
             (application_cursor && f->code == 1))) {
            char ss3[] = {27, 'O', f->sym == XKB_KEY_F3 ? 'R' : f->final};
            return sink(ctx, ss3, sizeof ss3);
        }
        unsigned m = enhanced ? (key_mods || all || action != MC_PRESS ? kitty_mods : 0) : key_mods;
        return csi(sink, ctx, f->code, f->final, m, action, 0, 0);
    }

    /* Printable input and composed text keep their normal UTF-8 encoding. */
    if (!all && !(key_mods & (MC_ALT | MC_CTRL | MC_SUPER)))
        return !key->text || !*key->text || key->action == MC_RELEASE ||
               sink(ctx, key->text, strlen(key->text));
    if (!key->plain)
        return true;
    if (!enhanced && !(key_mods & MC_SUPER)) {
        if (key->action == MC_RELEASE)
            return true;
        char bytes[64] = {27};
        size_t used = (key_mods & MC_ALT) ? 1 : 0;
        if (key_mods & MC_CTRL) {
            int ctrl = legacy_ctrl_byte(key, key_mods);
            if (ctrl >= 0) {
                bytes[used++] = (char)ctrl;
                return sink(ctx, bytes, used);
            }
        }
        if (!(key_mods & MC_CTRL) && key->text) {
            size_t len = strlen(key->text);
            if (len > sizeof bytes - used)
                return false;
            memcpy(bytes + used, key->text, len);
            return sink(ctx, bytes, used + len);
        }
    }

    bool alternates = flags & MC_ALTERNATES;
    uint32_t shifted = alternates && (key_mods & MC_SHIFT) ? key->shifted : 0;
    uint32_t base = alternates ? key->base : 0;
    return csi(sink, ctx, key->plain, 'u', kitty_mods, action, shifted == key->plain ? 0 : shifted,
               base == key->plain ? 0 : base);
}
