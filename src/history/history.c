#define _GNU_SOURCE
#include "history.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

bool mc_history_init(struct mc_history *h, size_t capacity, size_t limit)
{
    if (!capacity || capacity > MC_MAX_LINES || limit > MC_MAX_HISTORY)
        return false;
    size_t index_bytes = capacity * sizeof(*h->lines);
    if (limit < index_bytes + sizeof(struct mc_line) + 1)
        return false;
    *h = (struct mc_history){
        .lines = calloc(capacity, sizeof(*h->lines)),
        .capacity = capacity,
        .limit = limit,
        .bytes = index_bytes,
    };
    return h->lines != NULL;
}

static void evict(struct mc_history *h)
{
    uint32_t off = h->lines[h->first % h->capacity];
    struct mc_line *line = (struct mc_line *)(h->buf + off);
    size_t size = sizeof(*line) + (size_t)line->length + 1 + (size_t)line->extra;
    h->bytes -= size;
    explicit_bzero(line, size);
    ++h->first;
    if (h->first == h->next) {
        h->head = h->tail = h->wrap = 0;
    } else {
        size_t next_off = h->lines[h->first % h->capacity];
        if (h->wrap && next_off < h->head)
            h->wrap = 0;
        h->head = next_off;
    }
    if (h->top < h->first) {
        h->top = h->first;
        h->clipped = true;
    }
}

void mc_history_clear(struct mc_history *h)
{
    if (h->buf) {
        explicit_bzero(h->buf, h->buf_cap);
        munmap(h->buf, h->buf_cap);
        h->buf = NULL;
    }
    h->buf_cap = h->head = h->tail = h->wrap = 0;
    h->first = h->next;
    h->top = h->next;
    h->bytes = h->capacity * sizeof(*h->lines);
    h->clipped = false;
}

void mc_history_destroy(struct mc_history *h)
{
    mc_history_clear(h);
    free(h->lines);
    *h = (struct mc_history){0};
}

bool mc_history_push(struct mc_history *h, const char *text, size_t len, bool continuation)
{
    return mc_history_append(h, text, len, continuation, NULL, 0);
}

static bool ring_grow(struct mc_history *h, size_t need)
{
    size_t used = h->first == h->next ? 0
                  : h->wrap           ? (h->wrap - h->head) + h->tail
                                      : h->tail - h->head;
    size_t min_cap = used + need;
    size_t cap = h->buf_cap ? h->buf_cap : 16384;
    while (cap < min_cap)
        cap = cap < 262144 ? cap * 2 : cap + (cap >> 2);
    cap = (cap + 4095u) & ~(size_t)4095u;

    /* Fast zero-copy page-table growth when contiguous from offset 0. */
    if (h->buf && !h->wrap && !h->head) {
        void *nb = mremap(h->buf, h->buf_cap, cap, MREMAP_MAYMOVE);
        if (nb == MAP_FAILED)
            return false;
        h->buf = nb;
        h->buf_cap = cap;
        return true;
    }

    void *nb_raw = mmap(NULL, cap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (nb_raw == MAP_FAILED)
        return false;
    uint8_t *nb = nb_raw;
    if (h->first < h->next) {
        if (h->wrap) {
            size_t upper = h->wrap - h->head;
            memcpy(nb, h->buf + h->head, upper);
            if (h->tail)
                memcpy(nb + upper, h->buf, h->tail);
            for (uint64_t id = h->first; id < h->next; ++id) {
                uint32_t *slot = &h->lines[id % h->capacity];
                *slot = *slot >= h->head ? (uint32_t)(*slot - h->head)
                                         : (uint32_t)(*slot + upper);
            }
        } else {
            memcpy(nb, h->buf + h->head, used);
            if (h->head) {
                for (uint64_t id = h->first; id < h->next; ++id)
                    h->lines[id % h->capacity] -= (uint32_t)h->head;
            }
        }
    }
    if (h->buf) {
        explicit_bzero(h->buf, h->buf_cap);
        munmap(h->buf, h->buf_cap);
    }
    h->buf = nb;
    h->buf_cap = cap;
    h->head = 0;
    h->tail = used;
    h->wrap = 0;
    return true;
}

static bool ring_alloc(struct mc_history *h, size_t aligned, size_t *out_off)
{
    if (h->first == h->next) {
        h->head = h->tail = h->wrap = 0;
        if (aligned <= h->buf_cap) {
            *out_off = 0;
            h->tail = aligned;
            return true;
        }
        if (!ring_grow(h, aligned))
            return false;
        *out_off = 0;
        h->tail = aligned;
        return true;
    }
    if (!h->wrap) {
        if (aligned <= h->buf_cap - h->tail) {
            *out_off = h->tail;
            h->tail += aligned;
            return true;
        }
        if (aligned <= h->head) {
            h->wrap = h->tail;
            *out_off = 0;
            h->tail = aligned;
            return true;
        }
    } else if (aligned <= h->head - h->tail) {
        *out_off = h->tail;
        h->tail += aligned;
        return true;
    }
    if (!ring_grow(h, aligned))
        return false;
    *out_off = h->tail;
    h->tail += aligned;
    return true;
}

bool mc_history_append(struct mc_history *h, const char *text, size_t len, bool continuation,
                       const void *extra, size_t extra_len)
{
    size_t max = h->limit - h->capacity * sizeof(*h->lines) - sizeof(struct mc_line) - 1;
    if (len > max || extra_len > max - len || (!extra && extra_len))
        return false;
    size_t size = sizeof(struct mc_line) + len + 1 + extra_len;
    size_t aligned = (size + 3u) & ~(size_t)3u;

    bool live = h->top == h->next;
    while (h->next - h->first >= h->capacity || size > h->limit - h->bytes)
        evict(h);

    size_t off = 0;
    if (!ring_alloc(h, aligned, &off))
        return false;

    struct mc_line *line = (struct mc_line *)(h->buf + off);
    line->length = (uint32_t)len;
    line->extra = (uint32_t)extra_len;
    line->continuation = continuation;
    if (len)
        memcpy(line->text, text, len);
    line->text[len] = '\0';
    if (extra_len)
        memcpy(line->text + len + 1, extra, extra_len);

    h->lines[h->next % h->capacity] = (uint32_t)off;
    h->bytes += size;
    ++h->next;
    if (live)
        h->top = h->next;
    return true;
}

const struct mc_line *mc_history_get(const struct mc_history *h, uint64_t id)
{
    if (id < h->first || id >= h->next)
        return NULL;
    return (const struct mc_line *)(h->buf + h->lines[id % h->capacity]);
}

void mc_history_page(struct mc_history *h, int rows)
{
    if (rows < 0) {
        uint64_t n = -(int64_t)rows;
        h->top = n > h->top - h->first ? h->first : h->top - n;
    } else {
        uint64_t n = (unsigned)rows;
        h->top = n > h->next - h->top ? h->next : h->top + n;
    }
    if (h->top == h->next)
        h->clipped = false;
}

/* Search one logical (possibly soft-wrapped) line [start_id..end_id]. */
static bool match_span(const struct mc_history *h, uint64_t start_id, uint64_t end_id,
                       const char *query, size_t len, const uint16_t *prefix, bool backwards,
                       uint64_t limit_top, uint64_t *found_out)
{
    if (start_id == end_id) {
        if (backwards ? start_id >= limit_top : start_id <= limit_top)
            return false;
        const struct mc_line *line = mc_history_get(h, start_id);
        if (line->length >= len && memmem(line->text, line->length, query, len)) {
            *found_out = start_id;
            return true;
        }
        return false;
    }
    uint64_t source[MC_MAX_QUERY];
    size_t pos = 0, matched = 0;
    uint64_t found = h->next;
    for (uint64_t id = start_id; id <= end_id; ++id) {
        const struct mc_line *line = mc_history_get(h, id);
        for (size_t i = 0; i < line->length; ++i) {
            char c = line->text[i];
            source[pos] = id;
            if (++pos == len)
                pos = 0;
            while (matched && query[matched] != c)
                matched = prefix[matched - 1];
            if (query[matched] == c)
                ++matched;
            if (matched == len) {
                uint64_t match_row = source[pos];
                if (backwards && match_row < limit_top)
                    found = match_row;
                if (!backwards && match_row > limit_top) {
                    *found_out = match_row;
                    return true;
                }
                matched = prefix[matched - 1];
            }
        }
    }
    if (found == h->next)
        return false;
    *found_out = found;
    return true;
}

/* Linear-time literal search, including matches across soft wraps. Uses SIMD
 * memmem on single-row logical lines and directional scanning for early exit. */
bool mc_history_find(struct mc_history *h, const char *query, bool backwards)
{
    size_t len = strnlen(query, MC_MAX_QUERY + 1);
    if (!len || len > MC_MAX_QUERY || h->first >= h->next)
        return false;
    uint16_t prefix[MC_MAX_QUERY];
    prefix[0] = 0;
    bool prefix_ready = false;

    if (backwards) {
        if (h->top <= h->first)
            return false;
        uint64_t cur = h->top - 1;
        /* Extend forward to end of cur's logical line in case match starts < top
         * and ends on a continuation row >= top. */
        while (cur + 1 < h->next && mc_history_get(h, cur + 1)->continuation)
            ++cur;
        for (;;) {
            uint64_t end_id = cur;
            uint64_t start_id = cur;
            while (start_id > h->first && mc_history_get(h, start_id)->continuation)
                --start_id;
            if (start_id < end_id && !prefix_ready) {
                for (size_t i = 1, k = 0; i < len; ++i) {
                    while (k && query[k] != query[i])
                        k = prefix[k - 1];
                    if (query[k] == query[i])
                        ++k;
                    prefix[i] = (uint16_t)k;
                }
                prefix_ready = true;
            }
            uint64_t found = h->next;
            if (match_span(h, start_id, end_id, query, len, prefix, true, h->top, &found)) {
                h->top = found;
                return true;
            }
            if (start_id == h->first)
                return false;
            cur = start_id - 1;
        }
    } else {
        if (h->top + 1 >= h->next)
            return false;
        uint64_t cur = h->top + 1;
        /* Walk back to the start of cur's logical line if it is a continuation. */
        while (cur > h->first && mc_history_get(h, cur)->continuation)
            --cur;
        while (cur < h->next) {
            uint64_t start_id = cur;
            uint64_t end_id = cur;
            while (end_id + 1 < h->next && mc_history_get(h, end_id + 1)->continuation)
                ++end_id;
            if (start_id < end_id && !prefix_ready) {
                for (size_t i = 1, k = 0; i < len; ++i) {
                    while (k && query[k] != query[i])
                        k = prefix[k - 1];
                    if (query[k] == query[i])
                        ++k;
                    prefix[i] = (uint16_t)k;
                }
                prefix_ready = true;
            }
            uint64_t found = h->next;
            if (match_span(h, start_id, end_id, query, len, prefix, false, h->top, &found)) {
                h->top = found;
                return true;
            }
            cur = end_id + 1;
        }
        return false;
    }
}
