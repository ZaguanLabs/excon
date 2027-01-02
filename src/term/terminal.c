#include "term/terminal.h"
#include "term/keyboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vterm.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "private.h"

static bool valid_size(int rows, int cols)
{
    return rows >= 2 && rows <= MAX_ROWS && cols >= 2 && cols <= MAX_COLS;
}

static void reply(const char *bytes, size_t len, void *data)
{
    struct mc_term *t = data;
    if (!t->failed && !t->sink(t->context, bytes, len))
        t->failed = true;
}

static int on_damage(VTermRect rect, void *data)
{
    struct mc_term *t = data;
    int start = rect.start_row < 0 ? 0 : rect.start_row;
    int end = rect.end_row > MAX_ROWS ? MAX_ROWS : rect.end_row;
    for (int r = start; r < end; r++)
        t->dirty_rows[r >> 6] |= (uint64_t)1u << (r & 63);
    return 1;
}

static void commit_title(struct mc_term *t)
{
    char clean[MC_MAX_TITLE];
    size_t out = 0;
    const uint8_t *p = (const uint8_t *)t->title_raw;
    const uint8_t *end = p + t->title_raw_len;
    bool lead = true;
    while (p < end) {
        uint32_t cp = 0;
        int n = mc_utf8_decode(p, (size_t)(end - p), &cp);
        if (n <= 0) {
            p++;
            continue;
        }
        p += n;
        if (!mc_safe_cp(cp))
            continue;
        if (lead && cp == ' ')
            continue;
        lead = false;
        uint8_t enc[4];
        size_t en = mc_utf8_encode(cp, enc);
        if (out + en >= sizeof clean)
            break;
        memcpy(clean + out, enc, en);
        out += en;
    }
    while (out > 0 && clean[out - 1] == ' ')
        out--;
    clean[out] = '\0';
    if (strcmp(t->title, clean) != 0) {
        memcpy(t->title, clean, out + 1);
        t->title_dirty = true;
    }
}

static int property(VTermProp prop, VTermValue *value, void *data)
{
    struct mc_term *t = data;
    if (prop == VTERM_PROP_ALTSCREEN) {
        t->alternate = value->boolean;
        t->selecting = t->dragging = t->searching = t->confirm = false;
        t->dirty_all = true;
    }
    if (prop == VTERM_PROP_CURSORVISIBLE)
        t->cursor = value->boolean;
    if (prop == VTERM_PROP_MOUSE)
        t->mouse = value->number != VTERM_PROP_MOUSE_NONE;
    if (prop == VTERM_PROP_TITLE) {
        VTermStringFragment f = value->string;
        if (f.initial)
            t->title_raw_len = 0;
        if (f.str && f.len && t->title_raw_len < sizeof t->title_raw - 1) {
            size_t avail = sizeof t->title_raw - 1 - t->title_raw_len;
            size_t take = f.len < avail ? f.len : avail;
            memcpy(t->title_raw + t->title_raw_len, f.str, take);
            t->title_raw_len += take;
        }
        if (f.final) {
            commit_title(t);
            t->title_raw_len = 0;
        }
    }
    return 1;
}

static int clear_history(void *data)
{
    struct mc_term *t = data;
    if (!t->alternate) {
        t->searching = t->selecting = t->dragging = false;
        memset(t->query, 0, sizeof t->query);
        mc_history_clear(&t->history);
        t->dirty_all = true;
    }
    return 1;
}

static void reset(int hard, void *data)
{
    struct mc_term *t = data;
    memset(t->modes, 0, sizeof t->modes);
    t->sync = t->application_cursor = false;
    t->alternate = t->mouse = t->confirm = false;
    t->dirty_all = true;
    if (hard) {
        clear_history(t);
        if (t->title[0]) {
            t->title[0] = '\0';
            t->title_dirty = true;
        }
        t->title_raw_len = 0;
    }
}

/* This callback runs before the engine moves either cells or wrap flags. */
static void capture(struct mc_term *t, int row)
{
    if (!mc_capture_row(t, row))
        t->failed = true;
}

static void before_scroll(VTermRect rect, int down, int right, void *data)
{
    struct mc_term *t = data;
    if (t->alternate || right || rect.start_row || rect.start_col || rect.end_col != t->cols)
        return;
    for (int i = 0; i < down && !t->failed; ++i)
        capture(t, i);
}

/* Ordinary scrolls are already captured above. Resizing uses a separate
 * engine path which pushes the excess primary rows in ascending order. */
static int pushed(int cols, const VTermScreenCell *cells, void *data)
{
    (void)cols;
    (void)cells;
    struct mc_term *t = data;
    if (t->resize_row >= 0 && !t->alternate && !t->failed)
        capture(t, t->resize_row++);
    return 1;
}

static unsigned argument(long value, unsigned fallback)
{
    return CSI_ARG_IS_MISSING(value) ? fallback : (unsigned)CSI_ARG(value);
}

/* Consume only owned sequences. Pass ordinary CSI, including cursor save
 * and restore, to the existing state machine exactly once. */
static int control(const char *leader, const long args[], int n, const char *intermed, char final,
                   void *data)
{
    struct mc_term *t = data;
    if (!leader || leader[1] || !n)
        return 0;
    char op = *leader;
    if (!intermed && final == 'u' && strchr("?=<>", op)) {
        struct mc_modes *m = &t->modes[t->alternate];
        for (int i = 0; i < n; ++i)
            if (CSI_ARG_HAS_MORE(args[i]))
                return 1;
        if (op == '?') {
            if (n == 1 && CSI_ARG_IS_MISSING(args[0])) {
                char buf[16];
                int len = snprintf(buf, sizeof buf, "\033[?%uu", m->current);
                reply(buf, (size_t)len, t);
            }
        } else if (n == 1 || (op == '=' && n == 2)) {
            mc_modes_change(m, op, argument(args[0], op == '<' ? 1 : 0),
                            n > 1 ? argument(args[1], 1) : 1);
        }
        return 1;
    }
    if (op != '?')
        return 0;
    if (!intermed && (final == 'h' || final == 'l')) {
        for (int i = 0; i < n; ++i) {
            if (args[i] == 2026)
                t->sync = final == 'h';
            if (args[i] == 1)
                t->application_cursor = final == 'h';
        }
    }
    if (n == 1 && args[0] == 2026 && intermed && !strcmp(intermed, "$") && final == 'p') {
        const char *status = t->sync ? "\033[?2026;1$y" : "\033[?2026;2$y";
        reply(status, strlen(status), t);
        return 1;
    }
    return 0;
}

/* Only fixed, read-only palette replies. No string supplied by the
 * application can find its way back into the PTY as keyboard input. */
static int palette(int command, VTermStringFragment frag, void *data)
{
    struct mc_term *t = data;
    if (command != 10 && command != 11)
        return 1;
    if (frag.initial) {
        t->osc_bytes = 0;
        t->osc_query = true;
    }
    if (frag.len) {
        if (t->osc_bytes || frag.len != 1 || frag.str[0] != '?')
            t->osc_query = false;
        t->osc_bytes = 1;
    }
    if (frag.final && t->osc_query && t->osc_bytes) {
        const char *color =
            command == 10 ? "\033]10;rgb:dddd/dddd/dddd\033\\" : "\033]11;rgb:1111/1111/1111\033\\";
        reply(color, strlen(color), t);
    }
    return 1;
}

static const VTermStateFallbacks hooks = {
    .pre_csi = control,
    .reset = reset,
    .before_scroll = before_scroll,
    .osc = palette,
};
static const VTermScreenCallbacks callbacks = {
    .damage = on_damage,
    .settermprop = property,
    .sb_clear = clear_history,
};

/* The pinned engine assumes a successful allocator throughout a mutation.
 * Track every live engine block. On exhaustion abandon that mutation without
 * dereferencing NULL or asking the engine to walk half-built data structures.
 * The only allocating entry points are setup, input and resize. */
static void *engine_alloc(size_t bytes, void *data)
{
    struct mc_term *t = data;
    for (size_t i = 0; i < sizeof t->blocks / sizeof t->blocks[0]; ++i) {
        if (t->blocks[i])
            continue;
        if (bytes && bytes <= 16u * 1024 * 1024 && (t->blocks[i] = calloc(1, bytes))) {
            t->block_sizes[i] = bytes;
            return t->blocks[i];
        }
        break;
    }
    t->poisoned = t->failed = true;
    if (!t->jmp_armed)
        abort();
    longjmp(t->allocation_failure, 1);
}

static void engine_free(void *block, void *data)
{
    if (!block)
        return;
    struct mc_term *t = data;
    for (size_t i = 0; i < sizeof t->blocks / sizeof t->blocks[0]; ++i) {
        if (t->blocks[i] != block)
            continue;
        explicit_bzero(block, t->block_sizes[i]);
        t->blocks[i] = NULL;
        t->block_sizes[i] = 0;
        free(block);
        return;
    }
}

static bool init_engine(struct mc_term *t)
{
    if (setjmp(t->allocation_failure)) {
        t->jmp_armed = false;
        return false;
    }
    t->jmp_armed = true;
    static const VTermAllocatorFunctions allocator = {engine_alloc, engine_free};
    const struct VTermBuilder builder = {
        .rows = t->rows, .cols = t->cols, .allocator = &allocator, .allocdata = t};
    t->vt = vterm_build(&builder);
    vterm_set_utf8(t->vt, 1);
    t->state = vterm_obtain_state(t->vt);
    t->screen = vterm_obtain_screen(t->vt);
    vterm_screen_enable_altscreen(t->screen, 1);
    vterm_screen_set_damage_merge(t->screen, VTERM_DAMAGE_ROW);
    vterm_screen_set_callbacks(t->screen, &callbacks, t);
    vterm_screen_set_unrecognised_fallbacks(t->screen, &hooks, t);
    vterm_output_set_callback(t->vt, reply, t);
    VTermColor fg, bg;
    vterm_color_rgb(&fg, 221, 221, 221);
    vterm_color_rgb(&bg, 17, 17, 17);
    vterm_state_set_default_colors(t->state, &fg, &bg);
    vterm_screen_reset(t->screen, 1);
    t->dirty_all = true;
    t->jmp_armed = false;
    return true;
}

struct mc_term *mc_term_new(int rows, int cols, mc_sink sink, void *context)
{
    if (!valid_size(rows, cols) || !sink)
        return NULL;
    struct mc_term *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    if (!mc_history_init(&t->history, MC_MAX_LINES, MC_MAX_HISTORY)) {
        free(t);
        return NULL;
    }
    t->rows = rows;
    t->cols = cols;
    t->resize_row = -1;
    t->cursor = true;
    t->clip = &t->own_clip;
    mc_term_shortcuts(t, 'c', 'v');
    t->sink = sink;
    t->context = context;
    if (!init_engine(t)) {
        mc_term_free(t);
        return NULL;
    }
    return t;
}

void mc_term_free(struct mc_term *t)
{
    if (t) {
        if (!t->poisoned)
            vterm_free(t->vt);
        for (size_t i = 0; i < sizeof t->blocks / sizeof t->blocks[0]; ++i) {
            if (t->blocks[i]) {
                explicit_bzero(t->blocks[i], t->block_sizes[i]);
                free(t->blocks[i]);
            }
        }
        mc_history_destroy(&t->history);
        mc_clipboard_free(&t->own_clip);
        explicit_bzero(t, sizeof *t);
        free(t);
    }
}

bool mc_term_feed(struct mc_term *t, const char *bytes, size_t len)
{
    if (t->failed || (!bytes && len))
        return false;
    if (setjmp(t->allocation_failure)) {
        t->jmp_armed = false;
        return false;
    }
    t->jmp_armed = true;
    if (len && vterm_input_write(t->vt, bytes, len) != len)
        t->failed = true;
    vterm_screen_flush_damage(t->screen);
    t->jmp_armed = false;
    return !t->failed;
}

bool mc_term_resize(struct mc_term *t, int rows, int cols)
{
    if (t->failed || !valid_size(rows, cols))
        return false;
    t->selecting = t->dragging = false;
    if (setjmp(t->allocation_failure)) {
        t->jmp_armed = false;
        return false;
    }
    t->jmp_armed = true;
    /* Avoid a second copy of every line on the ordinary scroll path. */
    VTermScreenCallbacks resizing = callbacks;
    resizing.sb_pushline = pushed;
    vterm_screen_set_callbacks(t->screen, &resizing, t);
    t->resize_row = 0;
    vterm_set_size(t->vt, rows, cols);
    vterm_screen_set_callbacks(t->screen, &callbacks, t);
    t->rows = rows;
    t->cols = cols;
    t->resize_row = -1;
    t->dirty_all = true;
    t->jmp_armed = false;
    return !t->failed;
}

static void search_update(struct mc_term *t)
{
    struct mc_history *h = &t->history;
    uint64_t origin = t->search_origin < h->first ? h->first : t->search_origin;
    if (!t->query[0]) {
        h->top = origin;
        t->search_miss = false;
        return;
    }
    h->top = h->next;
    t->search_miss = !mc_history_find(h, t->query, true);
    if (t->search_miss)
        h->top = origin;
}

static void edit_query(struct mc_term *t, const struct mc_key *key)
{
    struct mc_history *h = &t->history;
    size_t n = strlen(t->query);
    switch (key->sym) {
    case XKB_KEY_Escape:
        h->top = t->search_origin < h->first ? h->first : t->search_origin;
        t->searching = t->search_miss = false;
        break;
    case XKB_KEY_Return:
        if (t->query[0]) {
            uint64_t restore = h->top;
            h->top = h->next;
            if (!mc_history_find(h, t->query, true))
                h->top = restore;
        }
        t->searching = t->search_miss = false;
        break;
    case XKB_KEY_BackSpace:
        if (n) {
            do {
                --n;
            } while (n && ((unsigned char)t->query[n] & 0xc0) == 0x80);
            t->query[n] = 0;
            search_update(t);
        }
        break;
    default:
        if (key->text && !((key->mods & MC_KEY_MODS) & ~MC_SHIFT)) {
            size_t add = strlen(key->text);
            if (add && add <= MC_MAX_QUERY - n) {
                memcpy(t->query + n, key->text, add + 1);
                search_update(t);
            }
        }
    }
}

bool mc_term_key(struct mc_term *t, const struct mc_key *key)
{
    if (t->failed)
        return false;
    unsigned kmods = key->mods & MC_KEY_MODS;
    struct mc_history *h = &t->history;
    if (t->confirm) {
        if (key->action == MC_PRESS)
            mc_view_key(t, key);
        return !t->failed;
    }
    if (!t->alternate && t->searching) {
        if (key->action != MC_RELEASE)
            edit_query(t, key);
        return true;
    }
    if (key->action == MC_PRESS)
        t->too_long = false;
    if (mc_view_key(t, key))
        return !t->failed;
    if (!t->alternate && kmods == MC_SHIFT &&
        (key->sym == XKB_KEY_Page_Up || key->sym == XKB_KEY_Page_Down)) {
        if (key->action != MC_RELEASE)
            mc_history_page(h, key->sym == XKB_KEY_Page_Up ? -t->rows : t->rows);
        return true;
    }
    if (!t->alternate && h->top != h->next) {
        if (key->action == MC_RELEASE)
            return true;
        switch (key->sym) {
        case XKB_KEY_slash:
            t->query[0] = 0;
            t->search_origin = h->top;
            t->search_miss = false;
            t->searching = true;
            break;
        case XKB_KEY_n:
            mc_history_find(h, t->query, true);
            break;
        case XKB_KEY_N:
            mc_history_find(h, t->query, false);
            break;
        case XKB_KEY_Up:
            mc_history_page(h, -1);
            break;
        case XKB_KEY_Down:
            mc_history_page(h, 1);
            break;
        case XKB_KEY_Home:
            h->top = h->first;
            break;
        case XKB_KEY_End:
        case XKB_KEY_Escape:
            h->top = h->next;
            h->clipped = false;
            break;
        }
        return true;
    }
    if (!mc_encode_key(key, mc_term_flags(t), t->application_cursor, t->sink, t->context))
        t->failed = true;
    return !t->failed;
}

unsigned mc_term_flags(const struct mc_term *t)
{
    return t->modes[t->alternate].current;
}
bool mc_term_ok(const struct mc_term *t)
{
    return !t->failed;
}
bool mc_term_alternate(const struct mc_term *t)
{
    return t->alternate;
}
bool mc_term_sync(const struct mc_term *t)
{
    return t->sync;
}
struct mc_history *mc_term_history(struct mc_term *t)
{
    return &t->history;
}
const char *mc_term_title(const struct mc_term *t)
{
    return t ? t->title : "";
}
bool mc_term_take_title_dirty(struct mc_term *t)
{
    if (!t || !t->title_dirty)
        return false;
    t->title_dirty = false;
    return true;
}

bool mc_term_row(const struct mc_term *t, int row, char *out, size_t len, bool *continuation)
{
    if (row < 0 || row >= t->rows || !len || !out)
        return false;
    VTermRect rect = {row, row + 1, 0, t->cols};
    size_t n = vterm_screen_get_text(t->screen, out, len - 1, rect);
    if (n >= len)
        return false;
    out[n] = 0;
    if (continuation)
        *continuation = vterm_state_get_lineinfo(t->state, row)->continuation;
    return true;
}

bool mc_term_cell(const struct mc_term *t, int row, int col, struct mc_cell *out)
{
    if (row < 0 || row >= t->rows || col < 0 || col >= t->cols || !out)
        return false;
    VTermScreenCell v = {0};
    if (!vterm_screen_get_cell(t->screen, (VTermPos){row, col}, &v))
        return false;
    vterm_screen_convert_color_to_rgb(t->screen, &v.fg);
    vterm_screen_convert_color_to_rgb(t->screen, &v.bg);
    *out = (struct mc_cell){
        .width = v.chars[0] == UINT32_MAX ? 0 : (uint8_t)v.width,
        .fg = {v.fg.rgb.red, v.fg.rgb.green, v.fg.rgb.blue},
        .bg = {v.bg.rgb.red, v.bg.rgb.green, v.bg.rgb.blue},
        .bold = (uint8_t)v.attrs.bold,
        .italic = (uint8_t)v.attrs.italic,
        .reverse = (uint8_t)v.attrs.reverse,
        .underline = (uint8_t)v.attrs.underline,
    };
    if (out->width)
        memcpy(out->chars, v.chars, sizeof out->chars);
    return true;
}
