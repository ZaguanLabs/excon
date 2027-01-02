#include "private.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon.h>

/* Compact RLE history style metadata (0 bytes when a row is plain default text):
 *   0x00..0x7f : run of (b + 1) plain width=1 single-codepoint cells in current style
 *   0x80       : gap cell (width=0, 0 codepoints)
 *   0x81       : wide cell (width=2, 1 codepoint)
 *   0x82..0x86 : width=1 combining cell with (b - 0x80) codepoints (2..6)
 *   0x87..0x8b : width=2 combining cell with (b - 0x85) codepoints (2..6)
 *   0xc0       : reset style to default (fg=221,221,221 bg=17,17,17 attr=0)
 *   0xc1..0xc7 : delta style mask (bit0=fg RGB, bit1=bg RGB, bit2=attr)
 *   0xc8       : reset fg to default
 *   0xc9       : reset bg to default
 *   0xe0..0xef : set fg to ANSI palette color (b & 15)
 *   0xf0..0xff : set bg to ANSI palette color (b & 15) */
enum {
    OP_GAP = 0x80,
    OP_WIDE = 0x81,
    OP_COMB1 = 0x80, /* + count (2..6) */
    OP_COMB2 = 0x85, /* + count (2..6) */
    OP_RESET = 0xc0,
    OP_DELTA = 0xc0,
    OP_FG_DEF = 0xc8,
    OP_BG_DEF = 0xc9,
    OP_FG_ANSI = 0xe0,
    OP_BG_ANSI = 0xf0,
};

struct style {
    uint8_t fg[3], bg[3], attr;
};

static const struct style DEF_STYLE = {.fg = {221, 221, 221}, .bg = {17, 17, 17}, .attr = 0};

size_t mc_utf8_encode(uint32_t ch, uint8_t out[4])
{
    if (ch > 0x10ffff || (ch >= 0xd800 && ch <= 0xdfff))
        ch = 0xfffd;
    if (ch < 0x80) {
        out[0] = (uint8_t)ch;
        return 1;
    }
    if (ch < 0x800) {
        out[0] = (uint8_t)(0xc0 | (ch >> 6));
        out[1] = (uint8_t)(0x80 | (ch & 0x3f));
        return 2;
    }
    if (ch < 0x10000) {
        out[0] = (uint8_t)(0xe0 | (ch >> 12));
        out[1] = (uint8_t)(0x80 | ((ch >> 6) & 0x3f));
        out[2] = (uint8_t)(0x80 | (ch & 0x3f));
        return 3;
    }
    out[0] = (uint8_t)(0xf0 | (ch >> 18));
    out[1] = (uint8_t)(0x80 | ((ch >> 12) & 0x3f));
    out[2] = (uint8_t)(0x80 | ((ch >> 6) & 0x3f));
    out[3] = (uint8_t)(0x80 | (ch & 0x3f));
    return 4;
}

int mc_utf8_decode(const uint8_t *p, size_t len, uint32_t *out)
{
    if (!len)
        return 0;
    uint8_t b0 = p[0];
    if (b0 < 0x80) {
        *out = b0;
        return 1;
    }
    int n = (b0 & 0xe0) == 0xc0 ? 2 : (b0 & 0xf0) == 0xe0 ? 3 : (b0 & 0xf8) == 0xf0 ? 4 : 0;
    if (!n || (size_t)n > len)
        return -1;
    uint32_t cp = b0 & (0x7fu >> n);
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xc0) != 0x80)
            return -1;
        cp = (cp << 6) | (p[i] & 0x3fu);
    }
    static const uint32_t min_cp[5] = {0, 0, 0x80, 0x800, 0x10000};
    if (cp < min_cp[n] || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
        return -1;
    *out = cp;
    return n;
}

static inline void flush_plain_run(unsigned char *extra, size_t *used, int *run)
{
    while (*run > 0) {
        int chunk = *run > 128 ? 128 : *run;
        extra[(*used)++] = (unsigned char)(chunk - 1);
        *run -= chunk;
    }
}

static bool rgb_eq(const uint8_t a[3], const uint8_t b[3])
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

static unsigned emit_color_tag(unsigned char *extra, size_t *used, uint8_t ansi, unsigned op_ansi,
                               unsigned op_def, unsigned bit)
{
    if (ansi < 16)
        extra[(*used)++] = (unsigned char)(op_ansi | ansi);
    else if (ansi == 16)
        extra[(*used)++] = (unsigned char)op_def;
    else
        return bit;
    return 0;
}

bool mc_capture_row(struct mc_term *t, int row)
{
    bool cont = vterm_state_get_lineinfo(t->state, row)->continuation;
    char plain_text[MAX_COLS];
    int plain_len = vterm_screen_capture_plain_ascii(t->screen, row, plain_text, t->cols);
    if (plain_len >= 0)
        return mc_history_append(&t->history, plain_text, (size_t)plain_len, cont, NULL, 0);

    int active = vterm_screen_row_active(t->screen, row);
    if (active <= 0)
        return mc_history_append(&t->history, "", 0, cont, NULL, 0);

    unsigned char stack_buf[2048];
    size_t extra_need = (size_t)active * 9 + 16;
    size_t text_need = (size_t)active * 24 + 1;
    unsigned char *heap = NULL;
    if (extra_need + text_need > sizeof stack_buf && !(heap = malloc(extra_need + text_need)))
        return false;
    unsigned char *extra = heap ? heap : stack_buf;
    char *text = (char *)(extra + extra_need);
    bool ok = false;

    struct style cur = DEF_STYLE;
    size_t n = 0, last = 0, used = 0;
    int plain_run = 0;
    bool all_plain = true;

    VTermFastCell chunk[64];
    for (int base = 0; base < active; base += 64) {
        int end = base + 64 < active ? base + 64 : active;
        if (!vterm_screen_get_row_span(t->screen, row, base, end, chunk))
            goto out;
        for (int i = 0; i < end - base; i++) {
            const VTermFastCell *v = &chunk[i];
            bool fg_diff = !rgb_eq(v->fg, cur.fg);
            bool bg_diff = !rgb_eq(v->bg, cur.bg);
            bool attr_diff = v->attr != cur.attr;
            if (fg_diff || bg_diff || attr_diff) {
                all_plain = false;
                flush_plain_run(extra, &used, &plain_run);
                if (rgb_eq(v->fg, DEF_STYLE.fg) && rgb_eq(v->bg, DEF_STYLE.bg) && !v->attr) {
                    extra[used++] = OP_RESET;
                } else {
                    unsigned delta = (attr_diff ? 4u : 0u);
                    if (fg_diff)
                        delta |= emit_color_tag(extra, &used, v->fg_ansi, OP_FG_ANSI, OP_FG_DEF, 1);
                    if (bg_diff)
                        delta |= emit_color_tag(extra, &used, v->bg_ansi, OP_BG_ANSI, OP_BG_DEF, 2);
                    if (delta) {
                        extra[used++] = (unsigned char)(OP_DELTA | delta);
                        if (delta & 1) {
                            memcpy(extra + used, v->fg, 3);
                            used += 3;
                        }
                        if (delta & 2) {
                            memcpy(extra + used, v->bg, 3);
                            used += 3;
                        }
                        if (delta & 4)
                            extra[used++] = v->attr;
                    }
                }
                memcpy(cur.fg, v->fg, 3);
                memcpy(cur.bg, v->bg, 3);
                cur.attr = v->attr;
            }

            if (!v->width) {
                all_plain = false;
                flush_plain_run(extra, &used, &plain_run);
                extra[used++] = OP_GAP;
                continue;
            }
            if (!v->chars[0]) {
                text[n++] = ' ';
                plain_run++;
                continue;
            }
            if (v->width == 1 && !v->chars[1]) {
                if (v->chars[0] < 0x80)
                    text[n++] = (char)v->chars[0];
                else
                    n += mc_utf8_encode(v->chars[0], (uint8_t *)text + n);
                last = n;
                plain_run++;
                continue;
            }
            all_plain = false;
            flush_plain_run(extra, &used, &plain_run);
            int k = 0;
            for (; k < 6 && v->chars[k]; k++)
                n += mc_utf8_encode(v->chars[k], (uint8_t *)text + n);
            last = n;
            extra[used++] =
                (unsigned char)(k == 1 ? OP_WIDE : (v->width == 2 ? OP_COMB2 : OP_COMB1) + k);
        }
    }
    flush_plain_run(extra, &used, &plain_run);

    /* Plain default-style single-codepoint rows need zero style metadata. */
    if (all_plain && last == n)
        used = 0;
    ok = mc_history_append(&t->history, text, last, cont, used ? extra : NULL, used);
out:
    free(heap);
    return ok;
}

#if defined(__GNUC__) && !defined(__clang__)
#define MC_VIEW_HOT __attribute__((hot, noinline, optimize("O3")))
#define MC_VIEW_INLINE static inline __attribute__((always_inline))
#elif defined(__GNUC__)
#define MC_VIEW_HOT __attribute__((hot, noinline))
#define MC_VIEW_INLINE static inline __attribute__((always_inline))
#else
#define MC_VIEW_HOT
#define MC_VIEW_INLINE static inline
#endif

MC_VIEW_INLINE struct mc_cell blank(void)
{
    return (struct mc_cell){.fg = {221, 221, 221}, .bg = {17, 17, 17}, .width = 1};
}

MC_VIEW_INLINE void apply_style(struct mc_cell *c, const struct style *s, uint8_t width)
{
    memcpy(c->fg, s->fg, 3);
    memcpy(c->bg, s->bg, 3);
    c->width = width & 3u;
    c->bold = s->attr & 1u;
    c->italic = (s->attr >> 1) & 1u;
    c->reverse = (s->attr >> 2) & 1u;
    c->underline = (s->attr >> 3) & 3u;
    c->pad_bits = 0;
    c->pad = 0;
}

static MC_VIEW_HOT bool load_row_live(struct mc_term *t, int row, struct mc_cell *cells, bool *cont,
                                      int prev_len, int *out_len)
{
    if (row < 0 || row >= t->rows)
        return false;
    *cont = vterm_state_get_lineinfo(t->state, row)->continuation;
    int active = vterm_screen_row_active(t->screen, row);
    if (active > t->cols)
        active = t->cols;
    VTermFastCell chunk[64];
    for (int base = 0; base < active; base += 64) {
        int end = base + 64 < active ? base + 64 : active;
        if (!vterm_screen_get_row_span(t->screen, row, base, end, chunk))
            return false;
        for (int i = 0; i < end - base; i++) {
            const VTermFastCell *v = &chunk[i];
            struct mc_cell *out = cells + base + i;
            memcpy(out->chars, v->chars, sizeof out->chars);
            struct style st;
            memcpy(st.fg, v->fg, 3);
            memcpy(st.bg, v->bg, 3);
            st.attr = v->attr;
            apply_style(out, &st, v->width);
        }
    }
    int clear_end = prev_len > t->cols ? t->cols : prev_len;
    if (active < clear_end) {
        struct mc_cell blk = blank();
        for (int x = active; x < clear_end; x++)
            cells[x] = blk;
    }
    if (out_len)
        *out_len = active;
    return true;
}

static bool next_cp(const uint8_t **p, const uint8_t *end, uint32_t *out)
{
    int n = mc_utf8_decode(*p, (size_t)(end - *p), out);
    if (n <= 0)
        return false;
    *p += n;
    return true;
}

static bool load_row(struct mc_term *t, uint64_t id, struct mc_cell *cells, bool *cont)
{
    if (id >= t->history.next) {
        uint64_t row = id - t->history.next;
        if (row >= (unsigned)t->rows)
            return false;
        return load_row_live(t, (int)row, cells, cont, t->cols, NULL);
    }

    const struct mc_line *line = mc_history_get(&t->history, id);
    if (!line)
        return false;
    *cont = line->continuation;
    const uint8_t *p = (const uint8_t *)line->text;
    const uint8_t *end = p + line->length;
    struct mc_cell blk = blank();

    if (!line->extra) {
        int x = 0;
        for (; x < t->cols && p < end; x++) {
            uint32_t ch = 0;
            if (!next_cp(&p, end, &ch))
                return false;
            cells[x] = blk;
            cells[x].chars[0] = ch;
        }
        for (; x < t->cols; x++)
            cells[x] = blk;
        return true;
    }

    const uint8_t *meta = end + 1;
    const uint8_t *stop = meta + line->extra;
    struct style s = DEF_STYLE;
    int x = 0;
    while (meta < stop && x < t->cols) {
        uint8_t op = *meta++;
        if (op < 0x80) {
            int run = (int)op + 1;
            while (run-- > 0 && x < t->cols) {
                struct mc_cell *c = cells + x++;
                memset(c->chars, 0, sizeof c->chars);
                apply_style(c, &s, 1);
                if (p < end && !next_cp(&p, end, &c->chars[0]))
                    return false;
            }
        } else if (op == OP_GAP) {
            struct mc_cell *c = cells + x++;
            memset(c->chars, 0, sizeof c->chars);
            apply_style(c, &s, 0);
        } else if (op >= OP_WIDE && op <= OP_COMB2 + 6) {
            uint8_t width = (op == OP_WIDE || op > OP_COMB1 + 6) ? 2 : 1;
            int count = op == OP_WIDE ? 1 : (width == 2 ? op - OP_COMB2 : op - OP_COMB1);
            struct mc_cell *c = cells + x++;
            memset(c->chars, 0, sizeof c->chars);
            apply_style(c, &s, width);
            for (int k = 0; k < count && p < end; k++)
                if (!next_cp(&p, end, &c->chars[k]))
                    return false;
        } else if (op == OP_RESET) {
            s = DEF_STYLE;
        } else if (op >= OP_DELTA + 1 && op <= OP_DELTA + 7) {
            unsigned delta = op & 7u;
            if (delta & 1) {
                if ((size_t)(stop - meta) < 3)
                    return false;
                memcpy(s.fg, meta, 3);
                meta += 3;
            }
            if (delta & 2) {
                if ((size_t)(stop - meta) < 3)
                    return false;
                memcpy(s.bg, meta, 3);
                meta += 3;
            }
            if (delta & 4) {
                if (meta >= stop)
                    return false;
                s.attr = *meta++;
            }
        } else if (op == OP_FG_DEF) {
            memcpy(s.fg, DEF_STYLE.fg, 3);
        } else if (op == OP_BG_DEF) {
            memcpy(s.bg, DEF_STYLE.bg, 3);
        } else if (op >= OP_FG_ANSI) {
            VTermColor c = {0};
            vterm_state_get_palette_color(t->state, op & 15, &c);
            uint8_t *dst_rgb = op < OP_BG_ANSI ? s.fg : s.bg;
            dst_rgb[0] = c.rgb.red;
            dst_rgb[1] = c.rgb.green;
            dst_rgb[2] = c.rgb.blue;
        } else {
            return false;
        }
    }
    for (; x < t->cols; x++)
        cells[x] = blk;
    if (t->cols > 0 && cells[t->cols - 1].width == 2)
        cells[t->cols - 1] = blk;
    return true;
}

static uint64_t top(const struct mc_term *t)
{
    return t->alternate ? t->history.next : t->history.top;
}

static bool before(struct mc_point a, struct mc_point b)
{
    return a.row < b.row || (a.row == b.row && a.col < b.col);
}

static void ordered(struct mc_term *t, struct mc_point *a, struct mc_point *b)
{
    bool reverse = before(t->tip, t->anchor);
    *a = reverse ? t->tip : t->anchor;
    *b = reverse ? t->anchor : t->tip;
}

bool mc_safe_cp(uint32_t ch)
{
    return ch >= 32 && !(ch >= 127 && ch < 160) && ch != 0x061c && ch != 0x200e && ch != 0x200f &&
           ch != 0x2028 && ch != 0x2029 && !(ch >= 0x202a && ch <= 0x202e) &&
           !(ch >= 0x2066 && ch <= 0x2069) && ch != 0xfeff && !(ch >= 0xe0000 && ch <= 0xe007f) &&
           ch <= 0x10ffff && !(ch >= 0xd800 && ch <= 0xdfff);
}

void mc_clipboard_free(struct mc_clipboard *clip)
{
    if (!clip)
        return;
    if (clip->data) {
        explicit_bzero(clip->data, clip->cap);
        free(clip->data);
    }
    *clip = (struct mc_clipboard){0};
}

void mc_term_set_clipboard(struct mc_term *t, struct mc_clipboard *clip)
{
    if (!t)
        return;
    t->clip = clip ? clip : &t->own_clip;
}

static bool clip_append(struct mc_clipboard *c, size_t *n, const void *src, size_t add)
{
    if (add > MC_CLIPBOARD - *n)
        return false;
    size_t need = *n + add + 1;
    if (need > c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 256;
        while (cap < need)
            cap *= 2;
        if (cap > MC_CLIPBOARD + 1)
            cap = MC_CLIPBOARD + 1;
        char *nb = malloc(cap);
        if (!nb)
            return false;
        if (c->data) {
            if (*n)
                memcpy(nb, c->data, *n);
            explicit_bzero(c->data, c->cap);
            free(c->data);
        }
        c->data = nb;
        c->cap = cap;
    }
    memcpy(c->data + *n, src, add);
    *n += add;
    c->data[*n] = '\0';
    return true;
}

static bool copy_selection(struct mc_term *t)
{
    struct mc_cell cells[MAX_COLS];
    struct mc_point a, b;
    ordered(t, &a, &b);
    size_t n = 0;
    struct mc_clipboard *c = t->clip;
    c->multi = false;
    for (uint64_t row = a.row; row <= b.row; row++) {
        bool cont;
        if (!load_row(t, row, cells, &cont))
            return false;
        if (row > a.row && !cont) {
            char nl = '\n';
            if (!clip_append(c, &n, &nl, 1))
                return false;
            c->multi = true;
        }
        int start = row == a.row ? a.col : 0;
        int end = row == b.row ? b.col : t->cols - 1;
        if (start > 0 && !cells[start].width)
            start--;
        while (end >= start && !cells[end].chars[0])
            end--;
        for (int x = start; x <= end; x++) {
            struct mc_cell *cell = cells + x;
            if (!cell->width)
                continue;
            if (!cell->chars[0])
                cell->chars[0] = ' ';
            for (int i = 0; i < 6 && cell->chars[i]; i++) {
                if (!mc_safe_cp(cell->chars[i]))
                    continue;
                uint8_t buf[4];
                size_t count = mc_utf8_encode(cell->chars[i], buf);
                if (!clip_append(c, &n, buf, count))
                    return false;
            }
        }
    }
    c->len = n;
    return true;
}

static void paste(struct mc_term *t)
{
    struct mc_clipboard *c = t->clip;
    if (!c->data || !c->len)
        return;
    vterm_keyboard_start_paste(t->vt);
    if (!t->failed && !t->sink(t->context, c->data, c->len))
        t->failed = true;
    vterm_keyboard_end_paste(t->vt);
}

void mc_term_shortcuts(struct mc_term *t, char copy, char paste_ch)
{
    t->copy_key = copy;
    t->paste_key = paste_ch;
}

static bool clipboard_key(const struct mc_term *t, unsigned mods, uint32_t sym)
{
    sym = xkb_keysym_to_lower(sym);
    return (mods & MC_KEY_MODS) == (MC_CTRL | MC_SHIFT) &&
           (sym == (unsigned)t->copy_key || sym == (unsigned)t->paste_key);
}

static int zoom_delta(unsigned mods, uint32_t sym)
{
    if ((mods & MC_KEY_MODS) != MC_CTRL)
        return 0;
    if (sym == XKB_KEY_equal || sym == XKB_KEY_plus || sym == XKB_KEY_KP_Add)
        return 1;
    if (sym == XKB_KEY_minus || sym == XKB_KEY_KP_Subtract)
        return -1;
    if (sym == XKB_KEY_0 || sym == XKB_KEY_KP_0)
        return 2;
    return 0;
}

bool mc_term_local(const struct mc_term *t, unsigned mods, uint32_t sym)
{
    return t->confirm || t->searching || top(t) != t->history.next || clipboard_key(t, mods, sym) ||
           zoom_delta(mods, sym) != 0;
}

bool mc_view_key(struct mc_term *t, const struct mc_key *key)
{
    uint32_t sym = key->sym;
    struct mc_history *h = &t->history;
    bool browsing = top(t) != h->next;
    if (t->confirm) {
        if (sym == XKB_KEY_Return)
            paste(t);
        if (sym == XKB_KEY_Escape || sym == XKB_KEY_Return)
            t->confirm = false;
        return true;
    }
    if (clipboard_key(t, key->mods, sym)) {
        if (key->action != MC_PRESS)
            return true;
        struct mc_clipboard *c = t->clip;
        if (xkb_keysym_to_lower(sym) == (unsigned)t->copy_key) {
            if (t->selecting) {
                struct mc_point a, b;
                ordered(t, &a, &b);
                c->len = 0;
                c->multi = false;
                if (c->data)
                    explicit_bzero(c->data, c->cap);
                t->too_long = a.row >= h->first && !copy_selection(t);
                t->selecting = t->dragging = false;
            }
        } else if (c->len && !browsing) {
            if (c->multi)
                t->confirm = true;
            else
                paste(t);
        }
        return true;
    }
    int zd = zoom_delta(key->mods, sym);
    if (zd) {
        if (key->action != MC_RELEASE)
            t->zoom = zd;
        return true;
    }
    if (key->action == MC_RELEASE)
        return false;
    if (t->selecting && sym == XKB_KEY_Escape) {
        t->selecting = t->dragging = false;
        return true;
    }
    if (!browsing)
        return false;
    if (sym == XKB_KEY_space) {
        t->selecting = !t->selecting;
        t->tip = t->anchor = (struct mc_point){h->top, 0};
        return true;
    }
    if (!t->selecting)
        return false;
    switch (sym) {
    case XKB_KEY_Left:
        if (t->tip.col > 0)
            t->tip.col--;
        break;
    case XKB_KEY_Right:
        if (t->tip.col < t->cols - 1)
            t->tip.col++;
        break;
    case XKB_KEY_Up:
        if (t->tip.row > h->first)
            t->tip.row--;
        break;
    case XKB_KEY_Down:
        if (t->tip.row + 1 < h->next)
            t->tip.row++;
        break;
    case XKB_KEY_Page_Up: {
        uint64_t step = (uint64_t)(t->rows > 1 ? t->rows - 1 : 1);
        t->tip.row = t->tip.row > h->first + step ? t->tip.row - step : h->first;
        break;
    }
    case XKB_KEY_Page_Down: {
        uint64_t step = (uint64_t)(t->rows > 1 ? t->rows - 1 : 1);
        t->tip.row = t->tip.row + step < h->next ? t->tip.row + step : h->next - 1;
        break;
    }
    case XKB_KEY_Home:
        t->tip.col = 0;
        break;
    case XKB_KEY_End:
        t->tip.col = t->cols - 1;
        break;
    default:
        return true;
    }
    if (t->tip.row < h->top)
        h->top = t->tip.row;
    if (t->tip.row >= h->top + t->rows - 1)
        h->top = t->tip.row - t->rows + 2;
    return true;
}

void mc_term_pointer(struct mc_term *t, int row, int col, int button, bool pressed, unsigned mods)
{
    if (row < 0 || row >= t->rows || col < 0 || col >= t->cols || t->confirm || t->searching)
        return;
    if (t->mouse && top(t) == t->history.next && !(mods & MC_SHIFT) && !t->dragging) {
        vterm_mouse_move(t->vt, row, col, mods & 7);
        if (button)
            vterm_mouse_button(t->vt, button, pressed, mods & 7);
        return;
    }
    struct mc_point p = {top(t) + row, col};
    if (button == 1 && pressed) {
        t->selecting = t->dragging = true;
        t->anchor = t->tip = p;
    } else if (t->dragging) {
        t->tip = p;
        if (button == 1 && !pressed)
            t->dragging = false;
    } else if (pressed && !t->alternate && (button == 4 || button == 5))
        mc_history_page(&t->history, button == 4 ? -3 : 3);
}

bool mc_term_dragging(const struct mc_term *t)
{
    return t && t->dragging;
}

void mc_term_invalidate(struct mc_term *t)
{
    if (t)
        t->dirty_all = true;
}

bool mc_term_focus(struct mc_term *t, bool active)
{
    if (active)
        vterm_state_focus_in(t->state);
    else {
        t->dragging = false;
        t->confirm = false;
        vterm_state_focus_out(t->state);
    }
    return !t->failed;
}

int mc_term_zoom(struct mc_term *t)
{
    int result = t->zoom;
    t->zoom = 0;
    return result;
}

bool mc_term_limits(struct mc_term *t, size_t lines, size_t bytes)
{
    if (t->history.next)
        return false;
    struct mc_history h;
    if (!mc_history_init(&h, lines, bytes))
        return false;
    mc_history_destroy(&t->history);
    t->history = h;
    return true;
}

static void banner(struct mc_term *t, struct mc_cell *dest)
{
    char buffer[MC_MAX_QUERY + 128];
    const char *msg = buffer;
    if (t->confirm) {
        msg = " Paste multiple lines? Enter confirms, Esc cancels ";
    } else if (t->searching) {
        snprintf(buffer, sizeof buffer, " /%s%s", t->query, t->search_miss ? " (no match)" : "");
    } else if (t->too_long && top(t) == t->history.next) {
        msg = " Copy exceeds 64 KiB clipboard limit ";
    } else {
        char copy[] = "Ctrl+Shift+C copy";
        copy[11] = (char)(t->copy_key - 'a' + 'A');
        snprintf(buffer, sizeof buffer, " %s%llu rows back  %s  Esc live",
                 t->history.clipped ? "Earlier rows evicted | " : "",
                 (unsigned long long)(t->history.next - t->history.top),
                 t->selecting  ? copy
                 : t->too_long ? "Copy exceeds limit"
                               : "/ search   Space select");
    }
    const uint8_t *p = (const uint8_t *)msg;
    size_t rem = strlen(msg);
    for (int x = 0; x < t->cols; x++) {
        struct mc_cell c = blank();
        c.reverse = 1;
        if (rem) {
            uint32_t ch = 0;
            int n = mc_utf8_decode(p, rem, &ch);
            if (n <= 0)
                break;
            p += n;
            rem -= (size_t)n;
            c.chars[0] = mc_safe_cp(ch) ? ch : '?';
        }
        dest[x] = c;
    }
}

bool mc_term_frame(struct mc_term *t, struct mc_frame *frame)
{
    bool realloced = (t->rows != frame->rows || t->cols != frame->cols || !frame->cells);
    if (realloced) {
        struct mc_cell *cells = calloc((size_t)t->rows * t->cols, sizeof *cells);
        if (!cells)
            return false;
        free(frame->cells);
        *frame = (struct mc_frame){.rows = t->rows, .cols = t->cols, .cells = cells};
        t->dirty_all = true;
    }
    uint64_t base = top(t);
    struct mc_point a, b;
    ordered(t, &a, &b);
    if (a.row < t->history.first)
        t->selecting = t->dragging = false;
    bool overlay = base != t->history.next || t->confirm || t->searching || t->too_long;
    bool same_buf = !realloced && frame->cells == t->last_frame_cells;
    bool full = t->dirty_all || overlay || t->last_overlay || t->selecting || t->last_selecting ||
                base != t->last_base || !same_buf;
    bool live_plain = (base == t->history.next) && !t->selecting;
    bool fast_live = live_plain && !full;
    for (int y = 0; y < t->rows; y++) {
        if (!full && !(t->dirty_rows[y >> 6] & ((uint64_t)1u << (y & 63))))
            continue;
        struct mc_cell *line = frame->cells + y * t->cols;
        if (y == t->rows - 1 && overlay) {
            banner(t, line);
            t->frame_row_len[y] = (uint16_t)t->cols;
            continue;
        }
        bool cont;
        if (base + (uint64_t)y >= t->history.next) {
            int prev_len = fast_live ? t->frame_row_len[y] : t->cols;
            int new_len = t->cols;
            if (!load_row_live(t, (int)(base + (uint64_t)y - t->history.next), line, &cont,
                               prev_len, &new_len))
                return false;
            t->frame_row_len[y] = t->selecting ? (uint16_t)t->cols : (uint16_t)new_len;
        } else {
            if (!load_row(t, base + y, line, &cont))
                return false;
            t->frame_row_len[y] = (uint16_t)t->cols;
        }
        if (t->selecting && base + y >= a.row && base + y <= b.row)
            for (int x = 0; x < t->cols; x++) {
                struct mc_point point = {base + y, x};
                if (!before(point, a) && !before(b, point))
                    line[x].reverse = !line[x].reverse;
            }
    }
    t->dirty_all = false;
    memset(t->dirty_rows, 0, sizeof t->dirty_rows);
    t->last_overlay = overlay;
    t->last_selecting = t->selecting;
    t->last_base = base;
    t->last_frame_cells = frame->cells;
    VTermPos pos;
    vterm_state_get_cursorpos(t->state, &pos);
    frame->cursor = t->cursor && !overlay && pos.row >= 0 && pos.col >= 0 && pos.row < t->rows &&
                    pos.col < t->cols;
    frame->cursor_row = pos.row;
    frame->cursor_col = pos.col;
    return !t->failed;
}

void mc_frame_free(struct mc_frame *frame)
{
    free(frame->cells);
    *frame = (struct mc_frame){0};
}
