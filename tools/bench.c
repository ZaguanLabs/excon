#include "input/keyboard.h"
#include "render/render.h"
#include "term/terminal.h"

#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int cmp_i64(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

struct sink_counter {
    size_t bytes, events;
};

static bool count_sink(void *ctx, const char *data, size_t len)
{
    (void)data;
    struct sink_counter *s = ctx;
    s->bytes += len;
    s->events++;
    return true;
}

struct mem_stats {
    size_t rss_kib, pss_kib, priv_kib;
};

static bool read_smaps(struct mem_stats *m)
{
    *m = (struct mem_stats){0};
    FILE *f = fopen("/proc/self/smaps_rollup", "re");
    if (!f)
        return false;
    char line[128];
    size_t pclean = 0, pdirty = 0;
    while (fgets(line, sizeof line, f)) {
        size_t v = 0;
        if (sscanf(line, "Rss: %zu kB", &v) == 1)
            m->rss_kib = v;
        else if (sscanf(line, "Pss: %zu kB", &v) == 1)
            m->pss_kib = v;
        else if (sscanf(line, "Private_Clean: %zu kB", &v) == 1)
            pclean = v;
        else if (sscanf(line, "Private_Dirty: %zu kB", &v) == 1)
            pdirty = v;
    }
    fclose(f);
    m->priv_kib = pclean + pdirty;
    return true;
}

static bool bench_keys(int events, bool loaded, double *p50_us, double *p95_us, double *p99_us,
                       double *mib_s)
{
    struct sink_counter sink = {0};
    struct mc_term *t = mc_term_new(48, 128, count_sink, &sink);
    struct mc_input *in = t ? mc_input_new(t, "us", NULL, NULL) : NULL;
    int64_t *samples = calloc((size_t)events, sizeof *samples);
    if (!t || !in || !samples) {
        free(samples);
        mc_input_free(in);
        mc_term_free(t);
        return false;
    }
    char chunk[4096];
    size_t chunk_len = 0;
    while (chunk_len + 80 < sizeof chunk) {
        int n =
            snprintf(chunk + chunk_len, sizeof chunk - chunk_len,
                     "Excon T7 throughput benchmark line %04zu 0123456789abcdef\r\n", chunk_len);
        if (n <= 0)
            break;
        chunk_len += (size_t)n;
    }
    size_t fed = 0;
    int64_t start_all = now_ns();
    for (int i = 0; i < events; ++i) {
        if (loaded) {
            if (!mc_term_feed(t, chunk, chunk_len))
                return false;
            fed += chunk_len;
        }
        unsigned code = (i & 1) ? KEY_A : KEY_B;
        int64_t t0 = now_ns();
        bool ok = mc_input_event(in, 0, code, MC_PRESS) && mc_input_event(in, 0, code, MC_RELEASE);
        int64_t t1 = now_ns();
        if (!ok)
            return false;
        samples[i] = t1 - t0;
    }
    int64_t elapsed = now_ns() - start_all;
    bool exact = sink.events == (size_t)events && sink.bytes == (size_t)events;
    qsort(samples, (size_t)events, sizeof *samples, cmp_i64);
    *p50_us = (double)samples[events / 2] / 1000.0;
    *p95_us = (double)samples[(events * 95) / 100] / 1000.0;
    *p99_us = (double)samples[(events * 99) / 100] / 1000.0;
    *mib_s = elapsed > 0 ? ((double)fed / (1024.0 * 1024.0)) / ((double)elapsed / 1e9) : 0.0;
    free(samples);
    mc_input_free(in);
    mc_term_free(t);
    return exact;
}

int main(int argc, char **argv)
{
    bool check_mode = argc == 2 && !strcmp(argv[1], "--check");
    int events = check_mode ? 500 : 10000;

    double idle_p50, idle_p95, idle_p99, unused_mib;
    double load_p50, load_p95, load_p99, load_mib;
    if (!bench_keys(events, false, &idle_p50, &idle_p95, &idle_p99, &unused_mib))
        return 1;
    if (!bench_keys(events, true, &load_p50, &load_p95, &load_p99, &load_mib))
        return 1;

    /* Measure 1920x1080 rendering, idle zero-damage cost, and empty vs full history memory. */
    struct sink_counter sink = {0};
    struct mc_font *font = mc_font_open("monospace", 18);
    if (!font)
        return 1;
    int rows = 1080 / mc_font_height(font);
    int cols = 1920 / mc_font_width(font);
    struct mc_term *t = mc_term_new(rows, cols, count_sink, &sink);
    struct mc_frame frame = {0}, cache = {0};
    if (!t)
        return 1;
    struct mem_stats mem_empty = {0}, mem_full = {0};
    read_smaps(&mem_empty);

    size_t scanout_bytes = (size_t)1920 * 1080 * 4;
    uint32_t *fb = calloc(1, scanout_bytes);
    if (!fb)
        return 1;
    for (int r = 0; r < rows; ++r) {
        char line[160];
        int n = snprintf(line, sizeof line,
                         "Row %02d: æøå 界 \033[38;2;40;180;220mExcon\033[0m\r\n", r);
        mc_term_feed(t, line, (size_t)n);
    }
    int64_t r0 = now_ns();
    bool ok = mc_term_frame(t, &frame) &&
              mc_pixels(font, &frame, &cache, fb, 1920, 1080, 1920 * 4, scanout_bytes);
    int64_t r1 = now_ns();
    mc_term_feed(t, "Incremental line update\r\n", 25);
    int64_t r2 = now_ns();
    ok = ok && mc_term_frame(t, &frame) &&
         mc_pixels(font, &frame, &cache, fb, 1920, 1080, 1920 * 4, scanout_bytes);
    int64_t r3 = now_ns();

    /* Fill full 10,000-row history and sample settled memory. */
    int hist_rows = check_mode ? 2000 : 12000;
    for (int i = 0; i < hist_rows; ++i) {
        char line[128];
        int n = snprintf(line, sizeof line,
                         "History entry %05d with UTF-8 æøå and colour \033[32mOK\033[0m\r\n", i);
        ok = ok && mc_term_feed(t, line, (size_t)n);
    }
    struct mc_history *h = mc_term_history(t);
    read_smaps(&mem_full);

    double full_ms = (double)(r1 - r0) / 1e6;
    double inc_ms = (double)(r3 - r2) / 1e6;
    printf("Excon T7 benchmark (%d key events, 1920x1080 -> %dx%d grid)\n", events, cols, rows);
    printf("Idle keys      p50=%.2f us  p95=%.2f us  p99=%.2f us  (budget p95 < 2000 us)\n",
           idle_p50, idle_p95, idle_p99);
    printf("Loaded keys    p50=%.2f us  p95=%.2f us  p99=%.2f us  stream=%.1f MiB/s (budget p99 < "
           "16000 us)\n",
           load_p50, load_p95, load_p99, load_mib);
    printf("1080p render   full=%.2f ms  incremental=%.2f ms  scanout=%.1f MiB\n", full_ms, inc_ms,
           (double)scanout_bytes / (1024.0 * 1024.0));
    printf("Memory empty   private=%.2f MiB  PSS=%.2f MiB  RSS=%.2f MiB  (budget <= 20 MiB)\n",
           (double)mem_empty.priv_kib / 1024.0, (double)mem_empty.pss_kib / 1024.0,
           (double)mem_empty.rss_kib / 1024.0);
    printf(
        "Memory full    private=%.2f MiB  PSS=%.2f MiB  RSS=%.2f MiB  (incl. %.1f MiB scanout)\n",
        (double)mem_full.priv_kib / 1024.0, (double)mem_full.pss_kib / 1024.0,
        (double)mem_full.rss_kib / 1024.0, (double)scanout_bytes / (1024.0 * 1024.0));
    printf("History ring   rows=%llu (cap %d)  bytes=%.2f MiB (cap %.0f MiB)\n",
           (unsigned long long)(h->next - h->first), MC_MAX_LINES,
           (double)h->bytes / (1024.0 * 1024.0), (double)MC_MAX_HISTORY / (1024.0 * 1024.0));

    bool within_budget = ok && idle_p95 < 2000.0 && load_p99 < 16000.0 &&
                         (h->next - h->first) <= MC_MAX_LINES && h->bytes <= MC_MAX_HISTORY;
    free(fb);
    mc_frame_free(&cache);
    mc_frame_free(&frame);
    mc_term_free(t);
    mc_font_free(font);
    return within_budget ? 0 : 1;
}
