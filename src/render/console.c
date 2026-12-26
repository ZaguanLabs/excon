#include "render.h"
#include <stdio.h>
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
static int colour(const uint8_t rgb[3])
{
    static const uint8_t palette[16][3] = {
        {0, 0, 0},     {170, 0, 0},    {0, 170, 0},    {170, 85, 0},
        {0, 0, 170},   {170, 0, 170},  {0, 170, 170},  {170, 170, 170},
        {85, 85, 85},  {255, 85, 85},  {85, 255, 85},  {255, 255, 85},
        {85, 85, 255}, {255, 85, 255}, {85, 255, 255}, {255, 255, 255}};
    int best = 0, dist = 1000000;
    for (int i = 0; i < 16; ++i) {
        int sum = 0;
        for (int k = 0; k < 3; ++k) {
            int d = (int)palette[i][k] - rgb[k];
            sum += d * d;
        }
        if (sum < dist) {
            best = i;
            dist = sum;
        }
    }
    return best;
}

static int glyph(char *out, const struct mc_cell *c, bool pad_wide)
{
    uint32_t ch = c->chars[0];
    if (!ch)
        ch = ' ';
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
    int len = (int)utf8proc_encode_char(ch, (uint8_t *)out);
    if (len <= 0) {
        out[0] = '?';
        len = 1;
    }
    /* Linux VTs render every glyph in one cell; pad wide cells to keep columns aligned. */
    if (c->width == 2 && pad_wide)
        out[len++] = ' ';
    return len;
}

bool mc_console(const struct mc_frame *frame, struct mc_frame *cache, mc_sink output, void *ctx)
{
    if (!frame->cells || frame->cols < 1 || frame->cols > MC_MAX_COLS || frame->rows < 1 ||
        frame->rows > MC_MAX_ROWS || !mc_cache(cache, frame))
        return false;
    bool changed = false;
    for (int row = 0; row < frame->rows; row++) {
        const struct mc_cell *line = frame->cells + row * frame->cols;
        struct mc_cell *old = cache->cells + row * frame->cols;
        size_t bytes = (size_t)frame->cols * sizeof *old;
        if (!memcmp(line, old, bytes))
            continue;
        char buf[64 * MC_MAX_COLS + 64];
        size_t n = (size_t)snprintf(buf, sizeof buf, "\033[%d;1H", row + 1);
        int last = -1;
        for (int col = 0; col < frame->cols; col++) {
            const struct mc_cell *c = &line[col];
            if (!c->width)
                continue;
            int fg = colour(c->reverse ? c->bg : c->fg);
            int bg = colour(c->reverse ? c->fg : c->bg);
            int attr = fg | (bg << 4) | (c->bold << 8) | (!!c->underline << 9) | (c->italic << 10);
            if (last != attr) {
                int len =
                    snprintf(buf + n, sizeof buf - n, "\033[0%s%s%s;%d;%dm", c->bold ? ";1" : "",
                             c->underline ? ";4" : "", c->italic ? ";3" : "",
                             fg < 8 ? 30 + fg : 90 + fg - 8, bg < 8 ? 40 + bg : 100 + bg - 8);
                if (len < 0 || (size_t)len + 8 >= sizeof buf - n)
                    return false;
                n += (size_t)len;
                last = attr;
            }
            if (n + 16 >= sizeof buf)
                return false;
            n += (size_t)glyph(buf + n, c, col + 1 < frame->cols);
        }
        memcpy(buf + n, "\033[0m", 4);
        if (!output(ctx, buf, n + 4))
            return false;
        memcpy(old, line, bytes);
        changed = true;
    }
    /* Never leave the physical cursor hidden after an uncatchable kill. */
    int y = frame->cursor ? frame->cursor_row : frame->rows - 1;
    int x = frame->cursor ? frame->cursor_col : frame->cols - 1;
    if (changed || cache->cursor_row != y || cache->cursor_col != x) {
        char pos[48];
        int n = snprintf(pos, sizeof pos, "\033[%d;%dH", y + 1, x + 1);
        if (!output(ctx, pos, (size_t)n))
            return false;
        cache->cursor_row = y;
        cache->cursor_col = x;
    }
    return true;
}
