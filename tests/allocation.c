#include "check.h"
static int fail_at, count;
void *__real_calloc(size_t count, size_t size);
void *__wrap_calloc(size_t n, size_t size)
{
    if (++count == fail_at)
        return NULL;
    return __real_calloc(n, size);
}

int main(void)
{
    for (fail_at = 1; fail_at < 64; fail_at++) {
        count = 0;
        struct capture out = {0};
        struct mc_term *t = mc_term_new(8, 24, collect, &out);
        if (t) {
            bool ok = mc_term_resize(t, 16, 50);
            if (ok)
                CHECK(mc_term_feed(t, "test", 4));
            else
                CHECK(!mc_term_feed(t, ".", 1));
            mc_term_free(t);
        }
        if (count < fail_at) {
            CHECK(fail_at > 15);
            return 0;
        }
    }
    return 1;
}
