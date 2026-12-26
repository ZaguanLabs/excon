#include "render.h"
#include <stdlib.h>
#include <string.h>
#include <utf8proc.h>

bool mc_cache(struct mc_frame *cache, const struct mc_frame *frame)
{
    if (cache->rows == frame->rows && cache->cols == frame->cols && cache->cells)
        return true;
    mc_frame_free(cache);
    cache->cells = calloc((size_t)frame->rows * frame->cols, sizeof *cache->cells);
    if (!cache->cells)
        return false;
    cache->rows = frame->rows;
    cache->cols = frame->cols;
    return true;
}

/* Linux VTs use the console palette. Pick the nearest ANSI colour and
 * keep bright foregrounds distinct even on a 16-colour text display. */
static int colour(const uint8_t rgb[3], uint32_t *last_key, int *last_val)
{
    uint32_t key = ((uint32_t)rgb[0] << 16) | ((uint32_t)rgb[1] << 8) | rgb[2];
    if (key == *last_key)
        return *last_val;
    static const uint8_t palette[16][3] = {
        {0, 0, 0},     {170, 0, 0},    {0, 170, 0},    {170, 85, 0},
        {0, 0, 170},   {170, 0, 170},  {0, 170, 170},  {170, 170, 170},
        {85, 85, 85},  {255, 85, 85},  {85, 255, 85},  {255, 255, 85},
        {85, 85, 255}, {255, 85, 255}, {85, 255, 255}, {255, 255, 255}};
    int best = 0, dist = 1000000;
    for (int i = 0; i < 16; ++i) {
        int dr = (int)palette[i][0] - rgb[0];
        int dg = (int)palette[i][1] - rgb[1];
        int db = (int)palette[i][2] - rgb[2];
        int sum = dr * dr + dg * dg + db * db;
        if (sum < dist) {
            best = i;
            dist = sum;
        }
    }
    *last_key = key;
    *last_val = best;
    return best;
}

static int glyph(char *out, const struct mc_cell *c, bool pad_wide)
{
    uint32_t ch = c->chars[0];
    if (!ch)
        ch = ' ';
    if (!c->chars[1] && ch >= 32 && ch < 127 && c->width == 1) {
        out[0] = (char)ch;
        return 1;
    }
    if (c->chars[1]) {
        utf8proc_int32_t pair[2] = {(int32_t)ch, (int32_t)c->chars[1]};
        if (ch <= 0x10ffff && c->chars[1] <= 0x10ffff &&
            utf8proc_normalize_utf32(pair, 2, UTF8PROC_COMPOSE) == 1)
            ch = (uint32_t)pair[0];
    }
    /* No application control bytes, strings or escape sequences reach the
     * outer terminal. This also excludes Linux console private controls. */
    if (ch < 32 || (ch >= 127 && ch < 160) || ch > 0xffff || (ch >= 0xd800 && ch <= 0xdfff) ||
        utf8proc_category(ch) == UTF8PROC_CATEGORY_CF || utf8proc_charwidth(ch) != c->width) {
        out[0] = '?';
        if (c->width == 2 && pad_wide) {
            out[1] = ' ';
            return 2;
        }
        return 1;
    }
    int len;
    if (ch < 0x80) {
        out[0] = (char)ch;
        len = 1;
    } else if (ch < 0x800) {
        out[0] = (char)(0xc0 | (ch >> 6));
        out[1] = (char)(0x80 | (ch & 0x3f));
        len = 2;
    } else {
        out[0] = (char)(0xe0 | (ch >> 12));
        out[1] = (char)(0x80 | ((ch >> 6) & 0x3f));
        out[2] = (char)(0x80 | (ch & 0x3f));
        len = 3;
    }
    /* Linux VTs render every glyph in one cell; pad wide cells to keep columns aligned. */
    if (c->width == 2 && pad_wide)
        out[len++] = ' ';
    return len;
}

static char *put_uint(char *p, unsigned v)
{
    char *s = p;
    do {
        *p++ = (char)('0' + (v % 10));
        v /= 10;
    } while (v);
    for (char *e = p - 1; s < e; s++, e--) {
        char t = *s;
        *s = *e;
        *e = t;
    }
    return p;
}

bool mc_console(const struct mc_frame *frame, struct mc_frame *cache, mc_sink output, void *ctx)
{
    if (!frame->cells || frame->cols < 1 || frame->cols > MC_MAX_COLS || frame->rows < 1 ||
        frame->rows > MC_MAX_ROWS || !mc_cache(cache, frame))
        return false;
    bool changed = false;
    uint32_t fg_key = UINT32_MAX, bg_key = UINT32_MAX;
    int fg_val = 7, bg_val = 0;
    char buf[4096];

    for (int row = 0; row < frame->rows; row++) {
        const struct mc_cell *line = frame->cells + row * frame->cols;
        struct mc_cell *old = cache->cells + row * frame->cols;
        size_t bytes = (size_t)frame->cols * sizeof *old;
        if (!memcmp(line, old, bytes))
            continue;
        char *p = buf;
        *p++ = '\033';
        *p++ = '[';
        p = put_uint(p, (unsigned)(row + 1));
        *p++ = ';';
        *p++ = '1';
        *p++ = 'H';
        int last = -1;
        for (int col = 0; col < frame->cols; col++) {
            const struct mc_cell *c = &line[col];
            if (!c->width)
                continue;
            if ((size_t)(p - buf) > sizeof buf - 48) {
                if (!output(ctx, buf, (size_t)(p - buf)))
                    return false;
                p = buf;
            }
            int fg = colour(c->reverse ? c->bg : c->fg, &fg_key, &fg_val);
            int bg = colour(c->reverse ? c->fg : c->bg, &bg_key, &bg_val);
            int attr = fg | (bg << 4) | (c->bold << 8) | (!!c->underline << 9) | (c->italic << 10);
            if (last != attr) {
                *p++ = '\033';
                *p++ = '[';
                *p++ = '0';
                if (c->bold) {
                    *p++ = ';';
                    *p++ = '1';
                }
                if (c->underline) {
                    *p++ = ';';
                    *p++ = '4';
                }
                if (c->italic) {
                    *p++ = ';';
                    *p++ = '3';
                }
                *p++ = ';';
                p = put_uint(p, (unsigned)(fg < 8 ? 30 + fg : 90 + fg - 8));
                *p++ = ';';
                p = put_uint(p, (unsigned)(bg < 8 ? 40 + bg : 100 + bg - 8));
                *p++ = 'm';
                last = attr;
            }
            p += glyph(p, c, col + 1 < frame->cols);
        }
        memcpy(p, "\033[0m", 4);
        p += 4;
        if (!output(ctx, buf, (size_t)(p - buf)))
            return false;
        memcpy(old, line, bytes);
        changed = true;
    }
    /* Never leave the physical cursor hidden after an uncatchable kill. */
    int y = frame->cursor ? frame->cursor_row : frame->rows - 1;
    int x = frame->cursor ? frame->cursor_col : frame->cols - 1;
    if (changed || cache->cursor_row != y || cache->cursor_col != x) {
        char pos[32];
        char *p = pos;
        *p++ = '\033';
        *p++ = '[';
        p = put_uint(p, (unsigned)(y + 1));
        *p++ = ';';
        p = put_uint(p, (unsigned)(x + 1));
        *p++ = 'H';
        if (!output(ctx, pos, (size_t)(p - pos)))
            return false;
        cache->cursor_row = y;
        cache->cursor_col = x;
    }
    return true;
}
