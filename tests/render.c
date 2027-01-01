#define _POSIX_C_SOURCE 200809L
#include "check.h"
#include "render/render.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

static void text_test(struct mc_frame *frame)
{
    struct capture out = {0};
    struct mc_frame cache = {0};
    CHECK(mc_console(frame, &cache, collect, &out));
    CHECK(out.used);
    out.used = 0;
    CHECK(mc_console(frame, &cache, collect, &out));
    CHECK(!out.used);
    frame->cells[1].chars[0] = 27;
    frame->cells[2].chars[0] = 0x9b;
    frame->cells[3].chars[0] = 0x202e;
    CHECK(mc_console(frame, &cache, collect, &out));
    CHECK(out.used && out.used < sizeof out.data);
    out.data[out.used] = 0;
    CHECK(strstr((const char *)out.data, "???"));
    mc_frame_free(&cache);
}

static bool cell_has_fg(const uint32_t *pixels, unsigned pitch_px, int w, int h, int row, int col,
                        int span, uint32_t bg)
{
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w * span; ++x)
            if (pixels[(size_t)(row * h + y) * pitch_px + col * w + x] != bg)
                return true;
    return false;
}

static void wr32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

static void write_file_bytes(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    CHECK(f);
    CHECK(fwrite(data, 1, len, f) == len);
    CHECK(!fclose(f));
}

static void write_gz_bytes(const char *path, const void *data, size_t len)
{
    gzFile gz = gzopen(path, "wb");
    CHECK(gz);
    CHECK(gzwrite(gz, data, (unsigned)len) == (int)len);
    CHECK(gzclose(gz) == Z_OK);
}

static void test_psf_fonts(void)
{
    char dir[] = "/tmp/mc-psf-XXXXXX";
    CHECK(mkdtemp(dir));

    /* 1. Synthetic PSF2 (12x22, 2 glyphs: 'A' and 'æ', Unicode table, gzipped). */
    uint8_t psf2[32 + 2 * 44 + 16];
    memset(psf2, 0, sizeof psf2);
    wr32le(psf2 + 0, 0x864ab572u);
    wr32le(psf2 + 4, 0);
    wr32le(psf2 + 8, 32);
    wr32le(psf2 + 12, 1); /* PSF2_HAS_UNICODE_TABLE */
    wr32le(psf2 + 16, 2);
    wr32le(psf2 + 20, 44);
    wr32le(psf2 + 24, 22);
    wr32le(psf2 + 28, 12);
    /* Glyph 0 ('A'): solid block in middle rows. */
    for (int y = 4; y < 18; y++) {
        psf2[32 + y * 2] = 0x3c;
        psf2[32 + y * 2 + 1] = 0x80;
    }
    /* Glyph 1 ('æ'): checkerboard pattern. */
    for (int y = 4; y < 18; y++) {
        psf2[32 + 44 + y * 2] = 0xaa;
        psf2[32 + 44 + y * 2 + 1] = 0xa0;
    }
    size_t u = 32 + 2 * 44;
    psf2[u++] = 'A';
    psf2[u++] = 0xff;
    psf2[u++] = 0xc3; /* UTF-8 for U+00E6 'æ' */
    psf2[u++] = 0xa6;
    psf2[u++] = 0xff;

    char p2_path[256];
    snprintf(p2_path, sizeof p2_path, "%s/test-12x22.psfu.gz", dir);
    write_gz_bytes(p2_path, psf2, u);

    struct mc_font *f2 = mc_font_open(p2_path, 18);
    CHECK(f2 && mc_font_bitmap(f2) && mc_font_width(f2) == 12 && mc_font_height(f2) == 22 &&
          mc_font_base_height(f2) == 22);

    /* 2x integer zoom (44 px) doubles cell to 24x44. */
    struct mc_font *f2x = mc_font_open(p2_path, 44);
    CHECK(f2x && mc_font_bitmap(f2x) && mc_font_width(f2x) == 24 && mc_font_height(f2x) == 44);
    mc_font_free(f2x);

    /* Render PSF2 glyphs + bold/italic + missing Unicode fallback ('✓' and '界'). */
    struct capture out = {0};
    struct mc_term *t = mc_term_new(4, 16, collect, &out);
    struct mc_frame frame = {0}, cache = {0}, fresh = {0};
    CHECK(t);
    FEED(t, "Aæ" CSI "1mA" CSI "3mæ" CSI "0m✓界");
    CHECK(mc_term_frame(t, &frame));
    unsigned w = (unsigned)(mc_font_width(f2) * frame.cols);
    unsigned h = (unsigned)(mc_font_height(f2) * frame.rows);
    unsigned pitch = (w + 2) * 4;
    size_t bytes = (size_t)pitch * h;
    uint32_t *fb_a = calloc(1, bytes + 4), *fb_b = calloc(1, bytes + 4);
    CHECK(fb_a && fb_b);
    CHECK(mc_pixels(f2, &frame, &cache, fb_a, w, h, pitch, bytes));
    const uint32_t bg = 0x111111;
    CHECK(cell_has_fg(fb_a, pitch / 4, 12, 22, 0, 0, 1, bg)); /* 'A' from PSF2 */
    CHECK(cell_has_fg(fb_a, pitch / 4, 12, 22, 0, 1, 1, bg)); /* 'æ' from PSF2 */
    CHECK(cell_has_fg(fb_a, pitch / 4, 12, 22, 0, 2, 1, bg)); /* bold 'A' */
    CHECK(cell_has_fg(fb_a, pitch / 4, 12, 22, 0, 3, 1, bg)); /* italic 'æ' */
    CHECK(cell_has_fg(fb_a, pitch / 4, 12, 22, 0, 4, 1, bg)); /* '✓' FreeType fallback */
    CHECK(cell_has_fg(fb_a, pitch / 4, 12, 22, 0, 5, 2, bg)); /* '界' wide FreeType fallback */

    /* Incremental dirty update must match fresh full redraw byte-for-byte. */
    FEED(t, CSI "1;2H" CSI "32mA" CSI "0m");
    CHECK(mc_term_frame(t, &frame));
    CHECK(mc_pixels(f2, &frame, &cache, fb_a, w, h, pitch, bytes));
    CHECK(mc_pixels(f2, &frame, &fresh, fb_b, w, h, pitch, bytes));
    CHECK(!memcmp(fb_a, fb_b, bytes) && !fb_a[bytes / 4] && !fb_b[bytes / 4]);
    free(fb_a);
    free(fb_b);
    mc_frame_free(&frame);
    mc_frame_free(&cache);
    mc_frame_free(&fresh);
    mc_term_free(t);
    mc_font_free(f2);

    /* 2. Synthetic PSF1 (8x16, raw uncompressed). */
    uint8_t psf1[4 + 256 * 16];
    memset(psf1, 0, sizeof psf1);
    psf1[0] = 0x36;
    psf1[1] = 0x04;
    psf1[2] = 0x00; /* 256 glyphs, no unicode table */
    psf1[3] = 16;
    psf1[4 + 'X' * 16 + 7] = 0xff;
    char p1_path[256];
    snprintf(p1_path, sizeof p1_path, "%s/test-8x16.psf", dir);
    write_file_bytes(p1_path, psf1, sizeof psf1);
    struct mc_font *f1 = mc_font_open(p1_path, 16);
    CHECK(f1 && mc_font_bitmap(f1) && mc_font_width(f1) == 8 && mc_font_height(f1) == 16);
    mc_font_free(f1);

    /* 3. Security rejections: traversal, non-PSF path, truncated, huge count, bad UTF-8, zip bomb.
     */
    CHECK(!mc_font_open("../../etc/passwd.psfu", 18));
    CHECK(!mc_font_open("/etc/hosts", 18));
    CHECK(!mc_font_open("nonexistent-font-xyz.psfu.gz", 18));

    char bad_path[256];
    snprintf(bad_path, sizeof bad_path, "%s/bad.psfu", dir);
    write_file_bytes(bad_path, psf2, 16); /* truncated header */
    CHECK(!mc_font_open(bad_path, 18));

    uint8_t huge[32];
    memcpy(huge, psf2, 32);
    wr32le(huge + 16, 0x00ffffffu); /* insane glyph count */
    write_file_bytes(bad_path, huge, sizeof huge);
    CHECK(!mc_font_open(bad_path, 18));

    uint8_t bad_utf8[32 + 44 + 4];
    memcpy(bad_utf8, psf2, 32 + 44);
    wr32le(bad_utf8 + 16, 1);
    bad_utf8[32 + 44] = 0x80; /* invalid UTF-8 lead byte */
    bad_utf8[32 + 45] = 0xff;
    write_file_bytes(bad_path, bad_utf8, 32 + 44 + 2);
    CHECK(!mc_font_open(bad_path, 18));

    /* Gzip bomb (> 512 KiB uncompressed) must be rejected cleanly. */
    char bomb_path[256];
    snprintf(bomb_path, sizeof bomb_path, "%s/bomb.psfu.gz", dir);
    uint8_t *zeros = calloc(1, 600 * 1024);
    CHECK(zeros);
    write_gz_bytes(bomb_path, zeros, 600 * 1024);
    free(zeros);
    CHECK(!mc_font_open(bomb_path, 18));

    /* 4. Real system sun12x22 console font if present on host. */
    if (access("/usr/lib/kbd/consolefonts/sun12x22.psfu.gz", R_OK) == 0) {
        struct mc_font *sun = mc_font_open("sun12x22", 18);
        CHECK(sun && mc_font_bitmap(sun) && mc_font_width(sun) == 12 && mc_font_height(sun) == 22);
        mc_font_free(sun);
    }

    unlink(p2_path);
    unlink(p1_path);
    unlink(bad_path);
    unlink(bomb_path);
    rmdir(dir);
}

int main(void)
{
    struct capture out = {0};
    struct mc_term *t = mc_term_new(5, 24, collect, &out);
    struct mc_frame frame = {0}, cache = {0}, fresh = {0};
    CHECK(t);
    FEED(t, "æøå─┐ é 界" CSI "31;1mRed" CSI "0m\r\n" CSI "38;5;208m256" CSI "38;2;12;200;90mRGB" CSI
            "0m\xee\x80\x80\xff\xfe");
    CHECK(mc_term_frame(t, &frame));
    struct mc_font *font = mc_font_open("monospace", 16);
    CHECK(font && !mc_font_bitmap(font) && !mc_font_open("monospace", 256));
    unsigned w = mc_font_width(font) * frame.cols, h = mc_font_height(font) * frame.rows;
    unsigned pitch = (w + 3) * 4;
    size_t bytes = pitch * h;
    uint32_t *a = calloc(1, bytes + 4), *b = calloc(1, bytes + 4);
    CHECK(a && b);
    CHECK(!mc_pixels(font, &frame, &cache, a, w, h, pitch, bytes - 1));
    CHECK(mc_pixels(font, &frame, &cache, a, w, h, pitch, bytes));
    CHECK(memcmp(a, b, bytes));
    /* Verify box drawing, combining accent, and CJK fallback all rendered visible pixels. */
    const uint32_t bg = 0x111111;
    CHECK(cell_has_fg(a, pitch / 4, mc_font_width(font), mc_font_height(font), 0, 3, 1, bg));
    CHECK(cell_has_fg(a, pitch / 4, mc_font_width(font), mc_font_height(font), 0, 6, 1, bg));
    CHECK(cell_has_fg(a, pitch / 4, mc_font_width(font), mc_font_height(font), 0, 8, 2, bg));
    FEED(t, CSI "2;3H" CSI "7;4;3mHello" CSI "0m" CSI "1;7H" CSI "K");
    CHECK(mc_term_frame(t, &frame));
    CHECK(mc_pixels(font, &frame, &cache, a, w, h, pitch, bytes));
    CHECK(mc_pixels(font, &frame, &fresh, b, w, h, pitch, bytes));
    CHECK(!memcmp(a, b, bytes) && !a[bytes / 4] && !b[bytes / 4]);

    /* HarfBuzz shaping & incremental ligature boundary updates (edit + cursor across -> ===). */
    FEED(t, CSI "2J" CSI "H"
                "a -> b != c === d");
    CHECK(mc_term_frame(t, &frame));
    CHECK(mc_pixels(font, &frame, &cache, a, w, h, pitch, bytes));
    /* Move cursor onto '>' of "->", then break ligature, then restore and move cursor off. */
    FEED(t, CSI "1;4H");
    CHECK(mc_term_frame(t, &frame));
    CHECK(mc_pixels(font, &frame, &cache, a, w, h, pitch, bytes));
    mc_frame_free(&fresh);
    CHECK(mc_pixels(font, &frame, &fresh, b, w, h, pitch, bytes));
    CHECK(!memcmp(a, b, bytes));
    FEED(t, "x" CSI "1;4H>" CSI "1;1H");
    CHECK(mc_term_frame(t, &frame));
    CHECK(mc_pixels(font, &frame, &cache, a, w, h, pitch, bytes));
    mc_frame_free(&fresh);
    CHECK(mc_pixels(font, &frame, &fresh, b, w, h, pitch, bytes));
    CHECK(!memcmp(a, b, bytes) && !a[bytes / 4] && !b[bytes / 4]);

    /* Pixel-exact block elements, non-ASCII glyph cache, and incremental parity next to ligatures. */
    FEED(t, CSI "2J" CSI "H" CSI "38;2;200;80;40;48;2;20;40;60m"
                "▀▄█▌▐▁▃▅▇▉▋▎▔▕▖▗▘▙▚▛▜▝▞▟\r\n"
                "a->█->b ⣿⣿░░▒▒▓▓──││" CSI "0m");
    CHECK(mc_term_frame(t, &frame));
    CHECK(mc_pixels(font, &frame, &cache, a, w, h, pitch, bytes));
    mc_frame_free(&fresh);
    CHECK(mc_pixels(font, &frame, &fresh, b, w, h, pitch, bytes));
    CHECK(!memcmp(a, b, bytes));
    int fw = mc_font_width(font), fh = mc_font_height(font);
    uint32_t blk_fg = 0xc85028u, blk_bg = 0x14283cu;
    /* Col 0 '▀': top pixel fg, bottom pixel bg; col 1 '▄': top bg, bottom fg; col 2 '█': all fg. */
    CHECK(a[0] == blk_fg && a[(size_t)(fh - 1) * (pitch / 4)] == blk_bg);
    CHECK(a[fw] == blk_bg && a[(size_t)(fh - 1) * (pitch / 4) + fw] == blk_fg);
    CHECK(a[2 * fw] == blk_fg && a[(size_t)(fh - 1) * (pitch / 4) + 2 * fw] == blk_fg);
    /* Incremental edit inside block run and beside ligature must match fresh redraw identically. */
    FEED(t, CSI "1;1H" CSI "38;2;10;200;30;48;2;5;10;15m▀" CSI "2;4H▀" CSI "2;2H>");
    CHECK(mc_term_frame(t, &frame));
    CHECK(mc_pixels(font, &frame, &cache, a, w, h, pitch, bytes));
    mc_frame_free(&fresh);
    CHECK(mc_pixels(font, &frame, &fresh, b, w, h, pitch, bytes));
    CHECK(!memcmp(a, b, bytes) && !a[bytes / 4] && !b[bytes / 4]);

    text_test(&frame);
    free(a);
    free(b);
    mc_frame_free(&frame);
    mc_frame_free(&cache);
    mc_frame_free(&fresh);
    mc_font_free(font);
    mc_term_free(t);

    /* Verify font resolution cache (miss -> save -> warm hit byte-identical, plus corrupt/unsafe fallback). */
    char cache_dir[] = "/tmp/mc-fcache-XXXXXX";
    CHECK(mkdtemp(cache_dir));
    char *old_xdg = getenv("XDG_CACHE_HOME");
    char *saved_xdg = old_xdg ? strdup(old_xdg) : NULL;
    CHECK(setenv("XDG_CACHE_HOME", cache_dir, 1) == 0);

    struct mc_term *tc = mc_term_new(5, 24, collect, &out);
    struct mc_frame fc = {0}, cc1 = {0}, cc2 = {0};
    CHECK(tc);
    FEED(tc, "Hi " CSI "1mB" CSI "3mI" CSI "0m æøå 界");
    CHECK(mc_term_frame(tc, &fc));
    struct mc_font *f_cold = mc_font_open("monospace", 16);
    CHECK(f_cold);
    unsigned cw = (unsigned)(mc_font_width(f_cold) * fc.cols);
    unsigned ch = (unsigned)(mc_font_height(f_cold) * fc.rows);
    unsigned cpitch = cw * 4;
    size_t cbytes = (size_t)cpitch * ch;
    uint32_t *pix1 = calloc(1, cbytes), *pix2 = calloc(1, cbytes);
    CHECK(pix1 && pix2);
    CHECK(mc_pixels(f_cold, &fc, &cc1, pix1, cw, ch, cpitch, cbytes));
    char fcache_file[280], fcache_sub[256];
    snprintf(fcache_sub, sizeof fcache_sub, "%s/excon", cache_dir);
    snprintf(fcache_file, sizeof fcache_file, "%s/excon/font-v1", cache_dir);
    struct stat fst;
    CHECK(stat(fcache_file, &fst) == 0 && S_ISREG(fst.st_mode) && (fst.st_mode & 0777) == 0600);
    mc_font_free(f_cold);

    /* Warm cache hit must reproduce identical pixels (including bold, italic, and CJK fallback). */
    struct mc_font *f_warm = mc_font_open("monospace", 16);
    CHECK(f_warm && mc_font_width(f_warm) * fc.cols == (int)cw &&
          mc_font_height(f_warm) * fc.rows == (int)ch);
    CHECK(mc_pixels(f_warm, &fc, &cc2, pix2, cw, ch, cpitch, cbytes));
    CHECK(!memcmp(pix1, pix2, cbytes));
    mc_font_free(f_warm);

    /* Corrupt or world-writable cache file must be rejected cleanly and fall back to Fontconfig. */
    write_file_bytes(fcache_file, "corrupt", 7);
    struct mc_font *f_recover = mc_font_open("monospace", 16);
    CHECK(f_recover);
    mc_font_free(f_recover);
    CHECK(chmod(fcache_file, 0666) == 0);
    struct mc_font *f_unsafe = mc_font_open("monospace", 16);
    CHECK(f_unsafe);
    mc_font_free(f_unsafe);

    unlink(fcache_file);
    rmdir(fcache_sub);
    rmdir(cache_dir);
    if (saved_xdg) {
        setenv("XDG_CACHE_HOME", saved_xdg, 1);
        free(saved_xdg);
    } else {
        unsetenv("XDG_CACHE_HOME");
    }
    free(pix1);
    free(pix2);
    mc_frame_free(&fc);
    mc_frame_free(&cc1);
    mc_frame_free(&cc2);
    mc_term_free(tc);

    test_psf_fonts();
    return 0;
}
