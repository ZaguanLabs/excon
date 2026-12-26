#include "term/terminal.h"
#include <stdlib.h>

static bool discard(void *context, const char *bytes, size_t n)
{
    (void)context;
    return bytes && n < 16384;
}

int LLVMFuzzerTestOneInput(const uint8_t *input, size_t length)
{
    if (!length || length > 32768)
        return 0;
    struct mc_term *t = mc_term_new(8, 24, discard, NULL);
    if (!t)
        return 0;
    struct mc_frame frame = {0};
    for (size_t i = 0; i < length;) {
        size_t n = 1 + (input[i] & 63);
        if (n > length - i)
            n = length - i;
        if (!mc_term_feed(t, (const char *)input + i, n))
            break;
        if ((input[i] & 31) == 0 &&
            !mc_term_resize(t, 2 + (input[i] % 22), 4 + (input[i + n - 1] % 60)))
            break;
        if (input[i] & 128)
            mc_history_page(mc_term_history(t), -1);
        if (!mc_term_frame(t, &frame))
            break;
        i += n;
    }
    mc_frame_free(&frame);
    mc_term_free(t);
    return 0;
}
