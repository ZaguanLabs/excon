#include "check.h"
#include "term/keyboard.h"
#include <term.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>

static void check_key(const char *cap, uint32_t sym, unsigned mods, bool app_cursor)
{
    const char *expected = tigetstr(cap);
    CHECK(expected && expected != (char *)-1);
    struct capture out = {0};
    struct mc_key k = {.sym = sym, .mods = mods, .action = MC_PRESS};
    CHECK(mc_encode_key(&k, 0, app_cursor, collect, &out));
    expect_bytes(&out, expected);
}

static void check_str(const char *cap)
{
    const char *v = tigetstr(cap);
    CHECK(v && v != (char *)-1);
}

int main(void)
{
    /* Expect TERMINFO pointing at a freshly compiled excon.ti directory. */
    int err = 0;
    CHECK(setupterm("excon", STDOUT_FILENO, &err) == 0 && err == 1);

    /* Verify declared numeric and boolean capabilities. */
    CHECK(tigetnum("colors") == 256);
    CHECK(tigetnum("pairs") == 65536);
    CHECK(tigetnum("it") == 8);
    CHECK(tigetflag("am") == 1 && tigetflag("bce") == 1 && tigetflag("xenl") == 1);
    CHECK(tigetflag("AX") == 1 && tigetflag("RGB") == 1 && tigetflag("Tc") == 1);

    /* Verify every declared key sequence matches mc_encode_key(). */
    check_key("kcub1", XKB_KEY_Left, 0, true);
    check_key("kcud1", XKB_KEY_Down, 0, true);
    check_key("kcuf1", XKB_KEY_Right, 0, true);
    check_key("kcuu1", XKB_KEY_Up, 0, true);
    check_key("khome", XKB_KEY_Home, 0, true);
    check_key("kend", XKB_KEY_End, 0, true);
    check_key("kb2", XKB_KEY_Begin, 0, true);
    check_key("kbs", XKB_KEY_BackSpace, 0, false);
    check_key("kcbt", XKB_KEY_ISO_Left_Tab, MC_SHIFT, false);
    check_key("kich1", XKB_KEY_Insert, 0, false);
    check_key("kdch1", XKB_KEY_Delete, 0, false);
    check_key("kpp", XKB_KEY_Page_Up, 0, false);
    check_key("knp", XKB_KEY_Page_Down, 0, false);
    check_key("kLFT", XKB_KEY_Left, MC_SHIFT, false);
    check_key("kRIT", XKB_KEY_Right, MC_SHIFT, false);
    check_key("kUP", XKB_KEY_Up, MC_SHIFT, false);
    check_key("kDN", XKB_KEY_Down, MC_SHIFT, false);
    const uint32_t fkeys[12] = {XKB_KEY_F1, XKB_KEY_F2,  XKB_KEY_F3,  XKB_KEY_F4,
                                XKB_KEY_F5, XKB_KEY_F6,  XKB_KEY_F7,  XKB_KEY_F8,
                                XKB_KEY_F9, XKB_KEY_F10, XKB_KEY_F11, XKB_KEY_F12};
    for (int i = 0; i < 12; ++i) {
        char cap[8];
        snprintf(cap, sizeof cap, "kf%d", i + 1);
        check_key(cap, fkeys[i], 0, false);
    }

    /* Verify output capabilities against the terminal engine. */
    const char *caps[] = {"smcup", "rmcup", "smkx", "rmkx", "E3", "civis", "cnorm", "bold",  "sitm",
                          "smul",  "rev",   "sgr0", "BE",   "BD", "PS",    "PE",    "kmous", "XM"};
    for (size_t i = 0; i < sizeof caps / sizeof *caps; ++i)
        check_str(caps[i]);

    struct capture out = {0};
    struct mc_term *t = mc_term_new(6, 20, collect, &out);
    CHECK(t);
    const char *smcup = tigetstr("smcup");
    const char *rmcup = tigetstr("rmcup");
    const char *bold = tigetstr("bold");
    const char *sitm = tigetstr("sitm");
    const char *smul = tigetstr("smul");
    const char *sgr0 = tigetstr("sgr0");
    const char *e3 = tigetstr("E3");

    CHECK(mc_term_feed(t, smcup, strlen(smcup)) && mc_term_alternate(t));
    CHECK(mc_term_feed(t, rmcup, strlen(rmcup)) && !mc_term_alternate(t));
    CHECK(mc_term_feed(t, bold, strlen(bold)));
    CHECK(mc_term_feed(t, sitm, strlen(sitm)));
    CHECK(mc_term_feed(t, smul, strlen(smul)));
    const char *rgb = tparm((char *)tigetstr("setrgbf"), 12, 34, 56);
    CHECK(rgb && mc_term_feed(t, rgb, strlen(rgb)));
    FEED(t, "X");
    CHECK(mc_term_feed(t, sgr0, strlen(sgr0)));
    struct mc_cell cell;
    CHECK(mc_term_cell(t, 0, 0, &cell));
    CHECK(cell.chars[0] == 'X' && cell.bold && cell.italic && cell.underline);
    CHECK(cell.fg[0] == 12 && cell.fg[1] == 34 && cell.fg[2] == 56);

    for (int i = 0; i < 10; ++i)
        FEED(t, "hist\r\n");
    CHECK(mc_term_history(t)->next > 0);
    CHECK(mc_term_feed(t, e3, strlen(e3)));
    CHECK(mc_term_history(t)->first == mc_term_history(t)->next);

    mc_term_free(t);
    del_curterm(cur_term);
    return 0;
}
