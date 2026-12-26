#include "term/terminal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon-keysyms.h>

static bool print_reply(void *ctx, const char *bytes, size_t len)
{
    (void)ctx;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)bytes[i];
        if (c == 27)
            fputs("ESC", stdout);
        else if (c >= 32 && c <= 126)
            putchar(c);
        else
            printf("\\x%02x", c);
    }
    return true;
}

static bool demo(struct mc_term *t)
{
    const char setup[] = "\033[48;1HDraft stays here\033[1;42r\033[H";
    if (!mc_term_feed(t, setup, sizeof setup - 1))
        return false;
    for (int i = 1; i <= 500; ++i) {
        char buf[64];
        int n = snprintf(buf, sizeof buf, "Synthetic answer, line %03d\r\n", i);
        if (!mc_term_feed(t, buf, (size_t)n))
            return false;
    }
    struct mc_history *h = mc_term_history(t);
    printf("128 x 48, six fixed rows. History contains %lu lines.\n",
           (unsigned long)(h->next - h->first));
    struct mc_key key = {.action = MC_PRESS, .mods = MC_SHIFT, .sym = XKB_KEY_Page_Up};
    if (!mc_term_key(t, &key))
        return false;
    const struct mc_line *line = mc_history_get(h, h->top);
    if (!line)
        return false;
    printf("Shift+PgUp    %s\n", line->text);
    if (!mc_history_find(h, "line 010", true))
        return false;
    printf("Search 010    %s\n", mc_history_get(h, h->top)->text);
    char draft[64];
    if (!mc_term_row(t, 47, draft, sizeof draft, NULL))
        return false;
    printf("Bottom row    %s\n", draft);
    key.sym = XKB_KEY_End;
    key.mods = 0;
    if (!mc_term_key(t, &key))
        return false;
    const char query[] = "\033[?u\033[c\033[>7u";
    printf("Negotiation   ");
    if (!mc_term_feed(t, query, sizeof query - 1))
        return false;
    puts("");
    const struct {
        const char *label;
        unsigned mods, sym;
    } keys[] = {
        {"Shift+Left ", MC_SHIFT, XKB_KEY_Left},   {"Shift+Right", MC_SHIFT, XKB_KEY_Right},
        {"Alt+Up     ", MC_ALT, XKB_KEY_Up},       {"Alt+Down   ", MC_ALT, XKB_KEY_Down},
        {"Shift+Enter", MC_SHIFT, XKB_KEY_Return},
    };
    for (size_t i = 0; i < sizeof keys / sizeof *keys; ++i) {
        printf("%s   ", keys[i].label);
        key.sym = keys[i].sym;
        key.mods = keys[i].mods;
        if (!mc_term_key(t, &key))
            return false;
        puts("");
    }
    return true;
}

int main(void)
{
    struct mc_term *term = mc_term_new(48, 128, print_reply, NULL);
    bool ok = term && demo(term);
    mc_term_free(term);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
