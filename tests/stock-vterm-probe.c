#include <stdio.h>
#include <string.h>
#include <vterm.h>

static int seen(const char *leader, const long args[], int n, const char *intermed, char final,
                void *data)
{
    (void)leader;
    (void)args;
    (void)n;
    (void)intermed;
    (void) final;
    *(int *)data = 1;
    return 1;
}

int main(void)
{
    int hit;
    VTerm *v = vterm_new(24, 80);
    VTermScreen *s = vterm_obtain_screen(v);
    VTermStateFallbacks f = {.csi = seen};
    vterm_screen_set_unrecognised_fallbacks(s, &f, &hit);
    vterm_screen_reset(s, 1);
    const char *queries[] = {"[?u", "[>7u", "[=8;2u", "[<u", "[<1u", "[?2026h", "[?2026$p"};
    const int fallback[] = {1, 1, 0, 0, 0, 0, 0};
    int changed = 0;
    printf("Stock libvterm %d.%d.%d, cell size %zu\n", VTERM_VERSION_MAJOR, VTERM_VERSION_MINOR,
           VTERM_VERSION_PATCH, sizeof(VTermScreenCell));
    for (size_t i = 0; i < sizeof queries / sizeof *queries; ++i) {
        hit = 0;
        vterm_input_write(v, "\033", 1);
        vterm_input_write(v, queries[i], strlen(queries[i]));
        char reply[64];
        size_t n = vterm_output_read(v, reply, sizeof reply);
        printf("ESC%-10s fallback=%s reply-bytes=%zu\n", queries[i], hit ? "yes" : "no", n);
        if (hit != fallback[i])
            changed = 1;
    }
    vterm_free(v);
    if (changed) {
        fputs("Stock callback behaviour changed. Review the adapter decision.\n", stderr);
        return 77; /* A different vendor build does not invalidate the private engine. */
    }
    return 0;
}
