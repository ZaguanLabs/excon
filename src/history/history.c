#include "history.h"

#include <stdlib.h>
#include <string.h>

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
    struct mc_line *line = h->lines[h->first % h->capacity];
    size_t size = sizeof(*line) + line->length + 1 + line->extra;
    h->bytes -= size;
    explicit_bzero(line, size);
    free(line);
    h->lines[h->first % h->capacity] = NULL;
    ++h->first;
    if (h->top < h->first) {
        h->top = h->first;
        h->clipped = true;
    }
}

void mc_history_clear(struct mc_history *h)
{
    while (h->first < h->next)
        evict(h);
    h->top = h->next;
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

bool mc_history_append(struct mc_history *h, const char *text, size_t len, bool continuation,
                       const void *extra, size_t extra_len)
{
    size_t max = h->limit - h->capacity * sizeof(*h->lines) - sizeof(struct mc_line) - 1;
    if (len > max || extra_len > max - len || (!extra && extra_len))
        return false;
    size_t size = sizeof(struct mc_line) + len + 1 + extra_len;
    struct mc_line *line = malloc(size);
    if (!line)
        return false;
    line->length = len;
    line->extra = extra_len;
    if (extra_len)
        memcpy(line->text + len + 1, extra, extra_len);
    line->continuation = continuation;
    memcpy(line->text, text, len);
    line->text[len] = '\0';

    bool live = h->top == h->next;
    while (h->next - h->first >= h->capacity || size > h->limit - h->bytes)
        evict(h);
    h->lines[h->next % h->capacity] = line;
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
    return h->lines[id % h->capacity];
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

/* Linear-time literal search, including matches across soft wraps. No
 * concatenation of the ring and no matching across hard newlines. */
bool mc_history_find(struct mc_history *h, const char *query, bool backwards)
{
    size_t len = strnlen(query, MC_MAX_QUERY + 1);
    if (!len || len > MC_MAX_QUERY)
        return false;
    size_t prefix[MC_MAX_QUERY] = {0};
    uint64_t source[MC_MAX_QUERY];
    for (size_t i = 1, k = 0; i < len; ++i) {
        while (k && query[k] != query[i])
            k = prefix[k - 1];
        if (query[k] == query[i])
            ++k;
        prefix[i] = k;
    }

    size_t pos = 0, matched = 0;
    uint64_t found = h->next;
    for (uint64_t id = h->first; id < h->next; ++id) {
        const struct mc_line *line = mc_history_get(h, id);
        if (!line->continuation)
            matched = 0;
        for (size_t i = 0; i < line->length; ++i) {
            char c = line->text[i];
            source[pos++ % len] = id;
            while (matched && query[matched] != c)
                matched = prefix[matched - 1];
            if (query[matched] == c)
                ++matched;
            if (matched == len) {
                uint64_t start = source[pos % len];
                if (backwards && start < h->top)
                    found = start;
                if (!backwards && start > h->top) {
                    h->top = start;
                    return true;
                }
                matched = prefix[matched - 1];
            }
        }
    }
    if (found == h->next)
        return false;
    h->top = found;
    return true;
}
