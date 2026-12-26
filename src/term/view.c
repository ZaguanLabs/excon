#include "private.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utf8proc.h>
#include <xkbcommon/xkbcommon.h>

/* Each saved cell has one byte for UTF-8 length, width and a style-change
 * flag. An erased cell takes no bytes in the searchable string at line end. */
enum { WIDE = 32, GAP = 64, STYLE = 128 };
struct style {
    uint8_t fg[3], bg[3], attr;
};

bool mc_capture_row(struct mc_term *t, int row)
{
    unsigned char extra[MAX_COLS * (1 + sizeof(struct style))];
    char text[MAX_COLS * 24 + 1];
    size_t n = 0, used = 0, last = 0, last_used = 0;
    const struct style def = {.fg = {221, 221, 221}, .bg = {17, 17, 17}, .attr = 0};
    struct style prev = {0};
    VTermColor raw_fg = {0}, raw_bg = {0};
    uint8_t rgb_fg[3] = {0}, rgb_bg[3] = {0};
    bool have_raw = false;
    for (int col = 0; col < t->cols; col++) {
        VTermScreenCell v = {0};
        if (!vterm_screen_get_cell(t->screen, (VTermPos){row, col}, &v))
            return false;
        if (!have_raw || !vterm_color_is_equal(&v.fg, &raw_fg)) {
            raw_fg = v.fg;
            VTermColor tmp = v.fg;
            vterm_screen_convert_color_to_rgb(t->screen, &tmp);
            rgb_fg[0] = tmp.rgb.red;
            rgb_fg[1] = tmp.rgb.green;
            rgb_fg[2] = tmp.rgb.blue;
        }
        if (!have_raw || !vterm_color_is_equal(&v.bg, &raw_bg)) {
            raw_bg = v.bg;
            VTermColor tmp = v.bg;
            vterm_screen_convert_color_to_rgb(t->screen, &tmp);
            rgb_bg[0] = tmp.rgb.red;
            rgb_bg[1] = tmp.rgb.green;
            rgb_bg[2] = tmp.rgb.blue;
        }
        have_raw = true;
        uint8_t width = v.chars[0] == UINT32_MAX ? 0 : (uint8_t)v.width;
        size_t index = used++;
        extra[index] = width == 2 ? WIDE : !width ? GAP : 0;
        struct style s = {.fg = {rgb_fg[0], rgb_fg[1], rgb_fg[2]},
                          .bg = {rgb_bg[0], rgb_bg[1], rgb_bg[2]},
                          .attr = (uint8_t)(v.attrs.bold | (v.attrs.italic << 1) |
                                            (v.attrs.reverse << 2) | (v.attrs.underline << 3))};
        if (!col || memcmp(&s, &prev, sizeof s)) {
            extra[index] |= STYLE;
            memcpy(extra + used, &s, sizeof s);
            used += sizeof s;
            prev = s;
        }
        size_t start = n;
        if (width) {
            if (!v.chars[0]) {
                text[n++] = ' ';
            } else if (v.chars[0] < 0x80 && !v.chars[1]) {
                text[n++] = (char)v.chars[0];
                last = n;
            } else {
                for (int i = 0; i < 6 && v.chars[i]; i++) {
                    uint32_t ch = v.chars[i];
                    if (ch > 0x10ffff || (ch >= 0xd800 && ch <= 0xdfff))
                        ch = 0xfffd;
                    utf8proc_ssize_t enc = utf8proc_encode_char(ch, (uint8_t *)text + n);
                    if (enc > 0) {
                        n += (size_t)enc;
                        last = n;
                    }
                }
            }
        }
        extra[index] |= (unsigned char)(n - start);
        if (last == n || width != 1 || memcmp(&s, &def, sizeof s))
            last_used = used;
    }
    bool cont = vterm_state_get_lineinfo(t->state, row)->continuation;
    return mc_history_append(&t->history, text, last, cont, extra, last_used);
}

static struct mc_cell blank(void)
{
    return (struct mc_cell){.width = 1, .fg = {221, 221, 221}, .bg = {17, 17, 17}};
}

static bool load_row(struct mc_term *t, uint64_t id, struct mc_cell *cells, bool *cont)
{
    if (id >= t->history.next) {
        uint64_t row = id - t->history.next;
        if (row >= (unsigned)t->rows)
            return false;
        *cont = vterm_state_get_lineinfo(t->state, (int)row)->continuation;
        VTermColor raw_fg = {0}, raw_bg = {0};
        uint8_t rgb_fg[3] = {0}, rgb_bg[3] = {0};
        bool have_raw = false;
        for (int x = 0; x < t->cols; x++) {
            VTermScreenCell v = {0};
            if (!vterm_screen_get_cell(t->screen, (VTermPos){(int)row, x}, &v))
                return false;
            if (!have_raw || !vterm_color_is_equal(&v.fg, &raw_fg)) {
                raw_fg = v.fg;
                VTermColor tmp = v.fg;
                vterm_screen_convert_color_to_rgb(t->screen, &tmp);
                rgb_fg[0] = tmp.rgb.red;
                rgb_fg[1] = tmp.rgb.green;
                rgb_fg[2] = tmp.rgb.blue;
            }
            if (!have_raw || !vterm_color_is_equal(&v.bg, &raw_bg)) {
                raw_bg = v.bg;
                VTermColor tmp = v.bg;
                vterm_screen_convert_color_to_rgb(t->screen, &tmp);
                rgb_bg[0] = tmp.rgb.red;
                rgb_bg[1] = tmp.rgb.green;
                rgb_bg[2] = tmp.rgb.blue;
            }
            have_raw = true;
            struct mc_cell *out = cells + x;
            *out = (struct mc_cell){
                .width = v.chars[0] == UINT32_MAX ? 0 : (uint8_t)v.width,
                .fg = {rgb_fg[0], rgb_fg[1], rgb_fg[2]},
                .bg = {rgb_bg[0], rgb_bg[1], rgb_bg[2]},
                .bold = (uint8_t)v.attrs.bold,
                .italic = (uint8_t)v.attrs.italic,
                .reverse = (uint8_t)v.attrs.reverse,
                .underline = (uint8_t)v.attrs.underline,
            };
            if (out->width)
                memcpy(out->chars, v.chars, sizeof out->chars);
        }
        return true;
    }
    const struct mc_line *line = mc_history_get(&t->history, id);
    if (!line)
        return false;
    *cont = line->continuation;
    const unsigned char *p = (const unsigned char *)line->text;
    const unsigned char *end = p + line->length, *meta = end + 1, *stop = meta + line->extra;
    struct style s = {0};
    for (int x = 0; x < t->cols; x++) {
        struct mc_cell *c = cells + x;
        *c = blank();
        if (meta == stop)
            continue;
        unsigned info = *meta++;
        if (info & STYLE) {
            if ((size_t)(stop - meta) < sizeof s)
                return false;
            memcpy(&s, meta, sizeof s);
            meta += sizeof s;
        }
        c->width = info & GAP ? 0 : info & WIDE ? 2 : 1;
        memcpy(c->fg, s.fg, 3);
        memcpy(c->bg, s.bg, 3);
        c->bold = s.attr & 1;
        c->italic = s.attr & 2;
        c->reverse = s.attr & 4;
        c->underline = s.attr >> 3;
        unsigned len = info & 31;
        if (p == end)
            continue;
        if (len > (size_t)(end - p))
            return false;
        for (int k = 0; k < 6 && len; k++) {
            utf8proc_int32_t ch;
            int n = (int)utf8proc_iterate(p, len, &ch);
            if (n <= 0 || ch < 0)
                return false;
            c->chars[k] = ch;
            p += n;
            len -= n;
        }
        if (len)
            return false;
    }
    if (t->cols > 0 && cells[t->cols - 1].width == 2)
        cells[t->cols - 1] = blank();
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

static bool safe(uint32_t ch)
{
    return ch >= 32 && !(ch >= 127 && ch < 160) && ch != 0x061c && ch != 0x200e && ch != 0x200f &&
           ch != 0x2028 && ch != 0x2029 && !(ch >= 0x202a && ch <= 0x202e) &&
           !(ch >= 0x2066 && ch <= 0x2069) && ch != 0xfeff && !(ch >= 0xe0000 && ch <= 0xe007f) &&
           ch <= 0x10ffff && !(ch >= 0xd800 && ch <= 0xdfff);
}

static bool copy_selection(struct mc_term *t)
{
    struct mc_cell cells[MAX_COLS];
    struct mc_point a, b;
    ordered(t, &a, &b);
    size_t n = 0;
    t->multi = false;
    for (uint64_t row = a.row; row <= b.row; row++) {
        bool cont;
        if (!load_row(t, row, cells, &cont))
            return false;
        if (row > a.row && !cont) {
            if (n == MC_CLIPBOARD)
                return false;
            t->clip[n++] = '\n';
            t->multi = true;
        }
        int start = row == a.row ? a.col : 0;
        int end = row == b.row ? b.col : t->cols - 1;
        if (start > 0 && !cells[start].width)
            start--;
        while (end >= start && !cells[end].chars[0])
            end--;
        for (int x = start; x <= end; x++) {
            struct mc_cell *c = cells + x;
            if (!c->width)
                continue;
            if (!c->chars[0])
                c->chars[0] = ' ';
            for (int i = 0; i < 6 && c->chars[i]; i++) {
                if (!safe(c->chars[i]))
                    continue;
                uint8_t buf[4];
                size_t count = (size_t)utf8proc_encode_char(c->chars[i], buf);
                if (count > MC_CLIPBOARD - n)
                    return false;
                memcpy(t->clip + n, buf, count);
                n += count;
            }
        }
    }
    t->clip_len = n;
    return true;
}

static void paste(struct mc_term *t)
{
    vterm_keyboard_start_paste(t->vt);
    if (!t->failed && !t->sink(t->context, t->clip, t->clip_len))
        t->failed = true;
    vterm_keyboard_end_paste(t->vt);
}

void mc_term_shortcuts(struct mc_term *t, char copy, char paste)
{
    t->copy_key = copy;
    t->paste_key = paste;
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
        if (xkb_keysym_to_lower(sym) == (unsigned)t->copy_key) {
            if (t->selecting) {
                struct mc_point a, b;
                ordered(t, &a, &b);
                t->clip_len = 0;
                explicit_bzero(t->clip, sizeof t->clip);
                t->too_long = a.row >= h->first && !copy_selection(t);
                t->selecting = t->dragging = false;
            }
        } else if (t->clip_len && !browsing) {
            if (t->multi)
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
    char copy[32];
    snprintf(copy, sizeof copy, "Ctrl+Shift+%c copy", t->copy_key - 'a' + 'A');
    if (t->confirm)
        snprintf(buffer, sizeof buffer, " Paste multiple lines? Enter confirms, Esc cancels ");
    else if (t->searching)
        snprintf(buffer, sizeof buffer, " /%s%s", t->query, t->search_miss ? " (no match)" : "");
    else if (t->too_long && top(t) == t->history.next)
        snprintf(buffer, sizeof buffer, " Copy exceeds 64 KiB clipboard limit ");
    else
        snprintf(buffer, sizeof buffer, " %s%llu rows back  %s  %s",
                 t->history.clipped ? "Earlier rows evicted | " : "",
                 (unsigned long long)(t->history.next - t->history.top),
                 t->selecting  ? copy
                 : t->too_long ? "Copy exceeds limit"
                               : "/ search   Space select",
                 "Esc live");
    const unsigned char *p = (const unsigned char *)buffer;
    for (int x = 0; x < t->cols; x++) {
        struct mc_cell c = blank();
        c.reverse = 1;
        if (*p) {
            int32_t ch;
            int n = (int)utf8proc_iterate(p, -1, &ch);
            if (n <= 0)
                break;
            p += n;
            c.chars[0] = safe(ch) ? ch : '?';
        }
        dest[x] = c;
    }
}

bool mc_term_frame(struct mc_term *t, struct mc_frame *frame)
{
    if (t->rows != frame->rows || t->cols != frame->cols || !frame->cells) {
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
    bool full = t->dirty_all || overlay || t->last_overlay || t->selecting || t->last_selecting ||
                base != t->last_base || frame->cells != t->last_frame_cells;
    for (int y = 0; y < t->rows; y++) {
        if (!full && !(t->dirty_rows[y >> 6] & ((uint64_t)1u << (y & 63))))
            continue;
        struct mc_cell *line = frame->cells + y * t->cols;
        if (y == t->rows - 1 && overlay) {
            banner(t, line);
            continue;
        }
        bool cont;
        if (!load_row(t, base + y, line, &cont))
            return false;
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
