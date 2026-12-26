#ifndef MC_TEST_H
#define MC_TEST_H

#include "term/terminal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr);                      \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
#define FEED(t, literal) CHECK(mc_term_feed(t, literal, sizeof(literal) - 1))
#define CSI "\033["

struct capture {
    unsigned char data[4096];
    size_t used;
};

static inline bool collect(void *ctx, const char *data, size_t len)
{
    struct capture *c = ctx;
    if (len > sizeof c->data - c->used)
        return false;
    memcpy(c->data + c->used, data, len);
    c->used += len;
    return true;
}

static inline void expect_bytes(struct capture *c, const char *expected)
{
    if (c->used != strlen(expected) || memcmp(c->data, expected, c->used)) {
        fprintf(stderr, "Got %zu bytes, expected %zu. Hex:", c->used, strlen(expected));
        for (size_t i = 0; i < c->used; ++i)
            fprintf(stderr, " %02x", c->data[i]);
        fputc('\n', stderr);
        exit(1);
    }
    c->used = 0;
}
#endif
