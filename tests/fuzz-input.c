#include "render/render.h"
#include "term/terminal.h"
#include <stdlib.h>
#include <xkbcommon/xkbcommon-keysyms.h>

static bool discard(void *context, const char *bytes, size_t n)
{
    (void)context;
    return bytes && n < 65536;
}

static const uint32_t syms[] = {
    XKB_KEY_Up,        XKB_KEY_Down,    XKB_KEY_Left,      XKB_KEY_Right,  XKB_KEY_Home,
    XKB_KEY_End,       XKB_KEY_Page_Up, XKB_KEY_Page_Down, XKB_KEY_Return, XKB_KEY_Tab,
    XKB_KEY_BackSpace, XKB_KEY_Escape,  XKB_KEY_space,     XKB_KEY_slash,  XKB_KEY_n,
    XKB_KEY_N,         XKB_KEY_c,       XKB_KEY_v,         XKB_KEY_equal,  XKB_KEY_minus,
    XKB_KEY_0,         XKB_KEY_a,       XKB_KEY_F1,        XKB_KEY_F13,    XKB_KEY_KP_Enter,
    XKB_KEY_KP_Left,   XKB_KEY_Begin,   XKB_KEY_Caps_Lock,
};

int LLVMFuzzerTestOneInput(const uint8_t *input, size_t length)
{
    if (!length || length > 8192)
        return 0;
    struct mc_term *t = mc_term_new(8, 24, discard, NULL);
    if (!t)
        return 0;
    struct mc_frame frame = {0}, cache = {0};
    for (size_t i = 0; i < length;) {
        uint8_t op = input[i++];
        if (op < 96) {
            size_t n = 1 + (op & 31);
            if (n > length - i)
                n = length - i;
            if (!mc_term_feed(t, (const char *)input + i, n))
                break;
            i += n;
        } else if (op < 160 && i + 2 <= length) {
            uint8_t a = input[i++], b = input[i++];
            char txt[2] = {(char)(32 + (a % 95)), 0};
            struct mc_key k = {
                .sym = syms[a % (sizeof syms / sizeof *syms)],
                .plain = (uint32_t)txt[0],
                .shifted = (uint32_t)txt[0],
                .base = (uint32_t)txt[0],
                .mods = (b & 15) | ((b & 16) ? MC_CAPS_LOCK : 0) | ((b & 32) ? MC_NUM_LOCK : 0),
                .action = (enum mc_action)(1 + (b % 3)),
                .text = txt,
            };
            if (!mc_term_key(t, &k))
                break;
        } else if (op < 200 && i + 3 <= length) {
            int row = input[i++] % 10;
            int col = input[i++] % 30;
            uint8_t flags = input[i++];
            mc_term_pointer(t, row, col, flags % 6, (flags & 8) != 0, flags & 7);
        } else if (op < 220 && i + 2 <= length) {
            int r = 2 + (input[i++] % 24);
            int c = 4 + (input[i++] % 64);
            if (!mc_term_resize(t, r, c))
                break;
        } else if (op < 236) {
            if (!mc_term_focus(t, (op & 1) != 0))
                break;
        } else {
            if (!mc_term_frame(t, &frame))
                break;
            if (!mc_console(&frame, &cache, discard, NULL))
                break;
        }
    }
    mc_frame_free(&cache);
    mc_frame_free(&frame);
    mc_term_free(t);
    return 0;
}
