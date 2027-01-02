#include "tabbar.h"
#include "private.h"

#include <stdio.h>
#include <string.h>
#include <utf8proc.h>

static struct mc_cell make_cell(uint32_t ch, uint8_t width, const uint8_t fg[3],
                                const uint8_t bg[3], bool bold)
{
    struct mc_cell c = {0};
    c.chars[0] = ch;
    memcpy(c.fg, fg, 3);
    memcpy(c.bg, bg, 3);
    c.width = width;
    c.bold = bold ? 1u : 0u;
    return c;
}

static int cp_width(uint32_t cp)
{
    if (!mc_safe_cp(cp))
        return 0;
    if (utf8proc_category((utf8proc_int32_t)cp) == UTF8PROC_CATEGORY_CF)
        return 0;
    int w = utf8proc_charwidth((utf8proc_int32_t)cp);
    return (w == 1 || w == 2) ? w : 0;
}

static int text_width(const char *s)
{
    if (!s || !*s)
        return 0;
    const uint8_t *p = (const uint8_t *)s;
    size_t rem = strlen(s);
    int total = 0;
    while (rem) {
        uint32_t cp = 0;
        int n = mc_utf8_decode(p, rem, &cp);
        if (n <= 0) {
            p++;
            rem--;
            continue;
        }
        p += n;
        rem -= (size_t)n;
        total += cp_width(cp);
    }
    return total;
}

static int put_ascii(struct mc_cell *cells, int col, int limit, const char *s, const uint8_t fg[3],
                     const uint8_t bg[3], bool bold)
{
    while (*s && col < limit)
        cells[col++] = make_cell((uint32_t)(unsigned char)*s++, 1, fg, bg, bold);
    return col;
}

static int put_utf8_fit(struct mc_cell *cells, int col, int limit, const char *s,
                        const uint8_t fg[3], const uint8_t bg[3], bool bold)
{
    if (!s || !*s || col >= limit)
        return col;
    int max_w = limit - col;
    int full_w = text_width(s);
    bool trunc = full_w > max_w;
    int draw_limit = trunc ? (max_w > 1 ? limit - 1 : col) : limit;

    const uint8_t *p = (const uint8_t *)s;
    size_t rem = strlen(s);
    while (rem && col < draw_limit) {
        uint32_t cp = 0;
        int n = mc_utf8_decode(p, rem, &cp);
        if (n <= 0) {
            p++;
            rem--;
            continue;
        }
        p += n;
        rem -= (size_t)n;
        int w = cp_width(cp);
        if (!w)
            continue;
        if (col + w > draw_limit)
            break;
        cells[col++] = make_cell(cp, (uint8_t)w, fg, bg, bold);
        if (w == 2)
            cells[col++] = make_cell(0, 0, fg, bg, bold);
    }
    if (trunc && col < limit)
        cells[col++] = make_cell(0x2026u, 1, fg, bg, bold);
    return col;
}

void mc_tabbar_render(const struct mc_tab_info *tabs, int count, int cols, bool can_add,
                      struct mc_cell *cells, struct mc_tab_layout *layout)
{
    static const uint8_t BAR_FG[3] = {140, 146, 158};
    static const uint8_t BAR_BG[3] = {28, 30, 36};
    static const uint8_t ACT_FG[3] = {255, 255, 255};
    static const uint8_t ACT_BG[3] = {32, 78, 178};
    static const uint8_t INACT_FG[3] = {185, 191, 202};
    static const uint8_t INACT_BG[3] = {38, 41, 49};
    static const uint8_t DOT_FG[3] = {245, 205, 85};
    static const uint8_t SEP_FG[3] = {82, 88, 100};
    static const uint8_t PLUS_FG[3] = {180, 188, 200};
    static const uint8_t PLUS_BG[3] = {46, 50, 60};

    if (layout) {
        layout->count = 0;
        layout->plus_start = -1;
        layout->plus_end = -1;
        for (int i = 0; i < MC_MAX_TABS; i++)
            layout->start[i] = layout->end[i] = -1;
    }
    if (!cells || cols <= 0)
        return;

    struct mc_cell bg_cell = make_cell(' ', 1, BAR_FG, BAR_BG, false);
    for (int x = 0; x < cols; x++)
        cells[x] = bg_cell;

    if (!tabs || count <= 0)
        return;
    if (count > MC_MAX_TABS)
        count = MC_MAX_TABS;
    if (layout)
        layout->count = count;

    int active = 0;
    for (int i = 0; i < count; i++) {
        if (tabs[i].active) {
            active = i;
            break;
        }
    }

    int avail = cols;
    if (can_add && count < MC_MAX_TABS && cols >= count * 4 + 4) {
        int ps = cols - 3;
        cells[ps] = make_cell(' ', 1, PLUS_FG, PLUS_BG, true);
        cells[ps + 1] = make_cell('+', 1, PLUS_FG, PLUS_BG, true);
        cells[ps + 2] = make_cell(' ', 1, PLUS_FG, PLUS_BG, true);
        if (layout) {
            layout->plus_start = ps;
            layout->plus_end = cols;
        }
        avail = cols - 4;
    }

    /* If even 1 col per tab doesn't fit, render a sliding window around active. */
    int first = 0, last = count;
    if (avail < count) {
        first = active - avail / 2;
        if (first < 0)
            first = 0;
        if (first + avail > count)
            first = count - avail;
        last = first + avail;
    }
    int vis = last - first;
    int sep = (vis > 1 && avail >= vis * 5) ? 1 : 0;
    int budget = avail - sep * (vis - 1);

    int want[MC_MAX_TABS] = {0};
    int width[MC_MAX_TABS] = {0};
    int sum = 0;
    for (int i = first; i < last; i++) {
        int num_len = (i + 1 >= 10) ? 2 : 1;
        int dot_len = (!tabs[i].active && tabs[i].activity) ? 1 : 0;
        int title_w = text_width(tabs[i].title);
        int w = 1 + num_len + dot_len + (title_w > 0 ? 2 + title_w : 0) + 1;
        if (w < 3)
            w = 3;
        if (w > 28)
            w = 28;
        want[i] = w;
        sum += w;
    }

    if (sum <= budget) {
        for (int i = first; i < last; i++)
            width[i] = want[i];
    } else {
        /* Water-filling: keep short tabs intact while shrinking wider tabs evenly. */
        int lo = 1, hi = 28;
        while (lo < hi) {
            int mid = (lo + hi + 1) / 2;
            int tot = 0;
            for (int i = first; i < last; i++)
                tot += want[i] < mid ? want[i] : mid;
            if (tot <= budget)
                lo = mid;
            else
                hi = mid - 1;
        }
        int used = 0;
        for (int i = first; i < last; i++) {
            width[i] = want[i] < lo ? want[i] : lo;
            used += width[i];
        }
        int extra = budget - used;
        for (int i = first; i < last && extra > 0; i++) {
            if (width[i] < want[i]) {
                width[i]++;
                extra--;
            }
        }
    }

    int x = 0;
    for (int i = first; i < last && x < avail; i++) {
        int w = width[i];
        if (x + w > avail)
            w = avail - x;
        if (w <= 0)
            break;

        bool act = tabs[i].active;
        bool dot = !act && tabs[i].activity;
        const uint8_t *fg = act ? ACT_FG : INACT_FG;
        const uint8_t *bg = act ? ACT_BG : INACT_BG;

        if (layout) {
            layout->start[i] = x;
            layout->end[i] = x + w;
        }
        for (int k = 0; k < w; k++)
            cells[x + k] = make_cell(' ', 1, fg, bg, act);

        char num[4];
        int num_len = snprintf(num, sizeof num, "%d", i + 1);
        int cur = x;
        int end = x + w;

        if (w == 1) {
            char ch = (i < 9) ? (char)('1' + i) : (char)('A' + (i - 9));
            cells[cur] = make_cell((uint32_t)(unsigned char)ch, 1, fg, bg, act);
        } else if (w < num_len + 2) {
            put_ascii(cells, cur, end, num, fg, bg, act);
        } else {
            cur++; /* left padding */
            cur = put_ascii(cells, cur, end, num, fg, bg, act);
            if (dot && cur + 1 < end)
                cells[cur++] = make_cell('*', 1, DOT_FG, bg, true);
            int right_pad = 1;
            int text_end = end - right_pad;
            if (tabs[i].title && tabs[i].title[0] && cur + 3 <= text_end) {
                cur = put_ascii(cells, cur, text_end, ": ", fg, bg, act);
                (void)put_utf8_fit(cells, cur, text_end, tabs[i].title, fg, bg, act);
            }
        }

        x += w;
        if (sep && i + 1 < last && x < avail)
            cells[x++] = make_cell(0x2502u, 1, SEP_FG, BAR_BG, false);
    }
}

int mc_tabbar_hit(const struct mc_tab_layout *layout, int col)
{
    if (!layout || col < 0)
        return MC_TAB_HIT_NONE;
    if (layout->plus_start >= 0 && col >= layout->plus_start && col < layout->plus_end)
        return MC_TAB_HIT_NEW;
    for (int i = 0; i < layout->count && i < MC_MAX_TABS; i++) {
        if (layout->start[i] >= 0 && col >= layout->start[i] && col < layout->end[i])
            return i;
    }
    return MC_TAB_HIT_NONE;
}

void mc_banner_render(const char *msg, int cols, struct mc_cell *cells)
{
    static const uint8_t DEF_FG[3] = {221, 221, 221};
    static const uint8_t DEF_BG[3] = {17, 17, 17};
    if (!cells || cols <= 0)
        return;
    const uint8_t *p = msg ? (const uint8_t *)msg : (const uint8_t *)"";
    size_t rem = msg ? strlen(msg) : 0;
    for (int x = 0; x < cols; x++) {
        struct mc_cell c = make_cell(0, 1, DEF_FG, DEF_BG, false);
        c.reverse = 1;
        if (rem) {
            uint32_t ch = 0;
            int n = mc_utf8_decode(p, rem, &ch);
            if (n <= 0) {
                rem = 0;
            } else {
                p += n;
                rem -= (size_t)n;
                c.chars[0] = mc_safe_cp(ch) ? ch : '?';
            }
        }
        cells[x] = c;
    }
}
