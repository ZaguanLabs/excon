#ifndef MC_HISTORY_H
#define MC_HISTORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { MC_MAX_LINES = 10000, MC_MAX_HISTORY = 16 * 1024 * 1024, MC_MAX_QUERY = 256 };

struct mc_line {
    uint32_t length, extra;
    bool continuation;
    char text[];
};

/* The retained IDs form [first, next). next is also the live viewport. */
struct mc_history {
    uint32_t *lines;
    uint8_t *buf;
    size_t buf_cap, head, tail, wrap;
    size_t capacity, limit, bytes;
    uint64_t first, next, top;
    bool clipped;
};

bool mc_history_init(struct mc_history *h, size_t capacity, size_t limit);
void mc_history_clear(struct mc_history *h);
void mc_history_destroy(struct mc_history *h);
bool mc_history_append(struct mc_history *h, const char *text, size_t len, bool continuation,
                       const void *extra, size_t extra_len);
bool mc_history_push(struct mc_history *h, const char *text, size_t len, bool continuation);
/* Returned storage is borrowed until the next mutation. */
const struct mc_line *mc_history_get(const struct mc_history *h, uint64_t id);
void mc_history_page(struct mc_history *h, int rows);
bool mc_history_find(struct mc_history *h, const char *query, bool backwards);

#endif
