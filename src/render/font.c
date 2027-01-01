#define _GNU_SOURCE
#include "render.h"
#include "display/pattern.h"
#include <errno.h>
#include <fcntl.h>
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#include FT_TRUETYPE_TABLES_H
#include <hb-ft.h>
#include <hb-ot.h>
#include <hb.h>
#include <limits.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utf8proc.h>
#include <zlib.h>

enum {
    GLYPHS = 1024,
    UC_CACHE = 512,
    GLYPH_SLAB_INIT = 8192,
    GLYPH_SLAB_MAX = 262144,
    FACES = 28,
    PSF_MAX_FILE = 262144,
    PSF_MAX_RAW = 524288,
    PSF_MAX_GLYPHS = 4096,
    PSF_MAP_CAP = 16384,
    PSF_MAP_LIMIT = 8192,
};

struct uc_slot {
    uint32_t ch;
    uint32_t gid;
    uint16_t slot_plus1;
    uint8_t face_id, synth, style;
};

struct glyph {
    uint32_t gid;
    uint32_t alpha_off; /* UINT32_MAX when bitmap is empty */
    uint8_t face_id, synth, w, h;
    int16_t left, top;
};

struct face_info {
    FT_Face ft;
    hb_font_t *hb;
    uint64_t gsub_latin1[4]; /* codepoints 0..255 whose gid participates in active GSUB */
    uint32_t ascii_gid[96];  /* cached FT_Get_Char_Index for 0x20..0x7f */
    uint8_t hb_state;        /* 0=unchecked, 1=no active GSUB, 2=active GSUB */
    uint8_t gsub_above255;   /* 1 if any glyph outside 0..255 participates in GSUB */
};

struct style_spec {
    char *path;
    int index;
    uint8_t synth;
    int8_t face_id; /* -1=unopened, -2=failed, >=0=index in faces[] */
};

struct fb_font {
    uint32_t path_off; /* offset in fb_strings */
    int index;
    int8_t face_id; /* -1=unopened, -2=failed, >=0=index in faces[] */
    uint8_t has_astral;
    uint64_t bmp_pages[4]; /* 256-bit mask of 256-codepoint BMP pages */
};

struct psf_entry {
    uint32_t cp;
    uint16_t glyph;
    uint8_t used;
};

struct psf {
    uint8_t *bitmaps;
    uint32_t glyphs, w, h, row_bytes, charsize;
    int16_t ascii[256];
    struct psf_entry *map;
    size_t map_count;
};

struct mc_font {
    FT_Library lib;
    struct face_info faces[FACES];
    struct style_spec styles[4];
    struct fb_font *fallbacks;
    char *fb_strings;
    int fb_count;
    hb_buffer_t *hb_buf;
    int loaded, pixels, ft_pixels, w, h, baseline, scale;
    bool has_psf, ft_tried, fb_loaded, any_gsub, any_gsub_latin, any_gsub_above255;
    uint64_t any_gsub_latin1[4];
    char family[128];
    struct psf psf;
    struct glyph *cache;
    int16_t ascii_slot[4][96]; /* direct glyph cache slot for ASCII 0x20..0x7f per style */
    struct uc_slot uc_cache[UC_CACHE]; /* direct glyph cache for non-ASCII codepoints */
    uint8_t *glyph_slab;
    size_t slab_used, slab_cap;
    uint32_t *band;
    size_t band_cap;
    uint32_t *bg_line;
    size_t bg_line_stride;
    uint32_t bg_line_width;
};

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void psf_free(struct psf *p)
{
    free(p->bitmaps);
    free(p->map);
    *p = (struct psf){0};
}

static void psf_map_insert(struct psf *p, uint32_t cp, uint32_t glyph)
{
    if (glyph >= p->glyphs || cp > 0x10ffff)
        return;
    if (cp < 256) {
        if (p->ascii[cp] < 0)
            p->ascii[cp] = (int16_t)glyph;
        return;
    }
    if (!p->map || p->map_count >= PSF_MAP_LIMIT)
        return;
    size_t slot = ((size_t)cp * 2654435761u) & (PSF_MAP_CAP - 1);
    for (size_t i = 0; i < PSF_MAP_CAP; i++) {
        struct psf_entry *e = &p->map[(slot + i) & (PSF_MAP_CAP - 1)];
        if (!e->used) {
            e->cp = cp;
            e->glyph = (uint16_t)glyph;
            e->used = 1;
            p->map_count++;
            return;
        }
        if (e->cp == cp)
            return;
    }
}

static int psf_lookup(const struct psf *p, uint32_t cp)
{
    if (cp < 256)
        return p->ascii[cp];
    if (!p->map)
        return -1;
    size_t slot = ((size_t)cp * 2654435761u) & (PSF_MAP_CAP - 1);
    for (size_t i = 0; i < PSF_MAP_CAP; i++) {
        const struct psf_entry *e = &p->map[(slot + i) & (PSF_MAP_CAP - 1)];
        if (!e->used)
            return -1;
        if (e->cp == cp)
            return e->glyph;
    }
    return -1;
}

static int psf_utf8_decode(const uint8_t *p, size_t len, uint32_t *out)
{
    uint8_t b0 = p[0];
    if (b0 < 0x80) {
        *out = b0;
        return 1;
    }
    int n = (b0 & 0xe0) == 0xc0 ? 2 : (b0 & 0xf0) == 0xe0 ? 3 : (b0 & 0xf8) == 0xf0 ? 4 : 0;
    if (!n || (size_t)n > len)
        return -1;
    uint32_t cp = b0 & (0x7fu >> n);
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xc0) != 0x80)
            return -1;
        cp = (cp << 6) | (p[i] & 0x3fu);
    }
    static const uint32_t min_cp[5] = {0, 0, 0x80, 0x800, 0x10000};
    if (cp < min_cp[n] || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
        return -1;
    *out = cp;
    return n;
}

static bool psf_parse(struct psf *p, const uint8_t *data, size_t len)
{
    *p = (struct psf){0};
    for (int i = 0; i < 256; i++)
        p->ascii[i] = -1;

    bool is_psf2 = false, has_map = false;
    uint32_t hdr = 0;
    if (len >= 4 && data[0] == 0x36 && data[1] == 0x04) {
        uint8_t mode = data[2], charsize = data[3];
        uint32_t glyphs = (mode & 0x01) ? 512u : 256u;
        if (charsize < 6 || charsize > 64 || (size_t)4 + (size_t)glyphs * charsize > len)
            goto fail;
        p->glyphs = glyphs;
        p->w = 8;
        p->h = charsize;
        p->row_bytes = 1;
        p->charsize = charsize;
        hdr = 4;
        has_map = (mode & 0x06) != 0;
    } else if (len >= 32 && rd32le(data) == 0x864ab572u) {
        uint32_t ver = rd32le(data + 4);
        hdr = rd32le(data + 8);
        uint32_t flags = rd32le(data + 12);
        uint32_t glyphs = rd32le(data + 16);
        uint32_t charsize = rd32le(data + 20);
        uint32_t h = rd32le(data + 24);
        uint32_t w = rd32le(data + 28);
        uint32_t row_bytes = (w + 7u) / 8u;
        if (ver != 0 || hdr < 32 || hdr > len || !glyphs || glyphs > PSF_MAX_GLYPHS || w < 4 ||
            w > 32 || h < 6 || h > 64 || charsize < row_bytes * h || charsize > 4096 ||
            (uint64_t)hdr + (uint64_t)glyphs * charsize > len)
            goto fail;
        p->glyphs = glyphs;
        p->w = w;
        p->h = h;
        p->row_bytes = row_bytes;
        p->charsize = charsize;
        is_psf2 = true;
        has_map = (flags & 0x01) != 0;
    } else {
        goto fail;
    }

    size_t bytes = (size_t)p->glyphs * p->charsize;
    p->bitmaps = malloc(bytes);
    if (!p->bitmaps)
        goto fail;
    memcpy(p->bitmaps, data + hdr, bytes);
    if (!has_map) {
        for (uint32_t g = 0; g < p->glyphs; g++)
            psf_map_insert(p, g, g);
        return true;
    }
    p->map = calloc(PSF_MAP_CAP, sizeof *p->map);
    if (!p->map)
        goto fail;
    size_t pos = hdr + bytes;
    uint32_t g = 0;
    bool in_seq = false;
    while (pos < len && g < p->glyphs) {
        if (!is_psf2) {
            if (pos + 2 > len)
                break;
            uint16_t cp = rd16le(data + pos);
            pos += 2;
            if (cp == 0xffff) {
                g++;
                in_seq = false;
            } else if (cp == 0xfffe) {
                in_seq = true;
            } else if (!in_seq) {
                psf_map_insert(p, cp, g);
            }
        } else {
            uint8_t b = data[pos];
            if (b == 0xff || b == 0xfe) {
                pos++;
                if (b == 0xff) {
                    g++;
                    in_seq = false;
                } else {
                    in_seq = true;
                }
            } else {
                uint32_t cp = 0;
                int n = psf_utf8_decode(data + pos, len - pos, &cp);
                if (n <= 0)
                    goto fail;
                if (!in_seq)
                    psf_map_insert(p, cp, g);
                pos += (size_t)n;
            }
        }
    }
    return true;

fail:
    psf_free(p);
    return false;
}

static bool inflate_bounded(const uint8_t *in, size_t in_len, uint8_t **out, size_t *out_len)
{
    z_stream zs = {0};
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK)
        return false;
    size_t cap = 65536;
    uint8_t *buf = malloc(cap);
    if (!buf) {
        inflateEnd(&zs);
        return false;
    }
    zs.next_in = (Bytef *)in;
    zs.avail_in = (uInt)in_len;
    size_t total = 0;
    int rc = Z_OK;
    while (rc == Z_OK) {
        if (total == cap) {
            if (cap >= PSF_MAX_RAW) {
                rc = Z_BUF_ERROR;
                break;
            }
            size_t next = cap * 2;
            if (next > PSF_MAX_RAW)
                next = PSF_MAX_RAW;
            uint8_t *grown = realloc(buf, next);
            if (!grown) {
                rc = Z_MEM_ERROR;
                break;
            }
            buf = grown;
            cap = next;
        }
        zs.next_out = buf + total;
        zs.avail_out = (uInt)(cap - total);
        rc = inflate(&zs, Z_NO_FLUSH);
        total = cap - zs.avail_out;
    }
    inflateEnd(&zs);
    if (rc != Z_STREAM_END || total < 4) {
        free(buf);
        return false;
    }
    *out = buf;
    *out_len = total;
    return true;
}

static bool load_psf_file(struct psf *p, const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 4 ||
        st.st_size > PSF_MAX_FILE) {
        close(fd);
        return false;
    }
    size_t raw_len = (size_t)st.st_size;
    uint8_t *raw = malloc(raw_len);
    if (!raw) {
        close(fd);
        return false;
    }
    size_t got = 0;
    while (got < raw_len) {
        ssize_t n = read(fd, raw + got, raw_len - got);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    close(fd);
    if (got != raw_len) {
        free(raw);
        return false;
    }
    uint8_t *unpacked = NULL;
    const uint8_t *src = raw;
    size_t src_len = raw_len;
    bool ok = true;
    if (raw_len >= 2 && raw[0] == 0x1f && raw[1] == 0x8b) {
        ok = inflate_bounded(raw, raw_len, &unpacked, &src_len);
        src = unpacked;
    }
    if (ok)
        ok = psf_parse(p, src, src_len);
    free(unpacked);
    free(raw);
    return ok;
}

static bool ends_with(const char *s, const char *suffix)
{
    size_t sl = strlen(s), xl = strlen(suffix);
    return sl >= xl && !strcmp(s + sl - xl, suffix);
}

static bool has_psf_ext(const char *s)
{
    return ends_with(s, ".psfu.gz") || ends_with(s, ".psfu") || ends_with(s, ".psf.gz") ||
           ends_with(s, ".psf");
}

static bool resolve_psf(const char *spec, char out[PATH_MAX], bool *explicit_psf)
{
    *explicit_psf = spec[0] == '/' || has_psf_ext(spec);
    if (spec[0] == '/') {
        if (!has_psf_ext(spec) || strlen(spec) >= PATH_MAX)
            return false;
        strcpy(out, spec);
        return true;
    }
    if (strchr(spec, '/') || strstr(spec, ".."))
        return false;
    static const char *const dirs[] = {"/usr/lib/kbd/consolefonts", "/usr/share/kbd/consolefonts"};
    static const char *const exts[] = {".psfu.gz", ".psfu", ".psf.gz", ".psf"};
    bool have_ext = *explicit_psf;
    for (size_t d = 0; d < sizeof dirs / sizeof *dirs; d++) {
        size_t n_ext = have_ext ? 1 : sizeof exts / sizeof *exts;
        for (size_t e = 0; e < n_ext; e++) {
            int n = snprintf(out, PATH_MAX, "%s/%s%s", dirs[d], spec, have_ext ? "" : exts[e]);
            if (n > 0 && (size_t)n < PATH_MAX && access(out, R_OK) == 0)
                return true;
        }
    }
    return false;
}

static void reset_glyph_cache(struct mc_font *f)
{
    if (f->cache)
        memset(f->cache, 0, GLYPHS * sizeof *f->cache);
    memset(f->ascii_slot, -1, sizeof f->ascii_slot);
    memset(f->uc_cache, 0, sizeof f->uc_cache);
    f->slab_used = 0;
}

void mc_font_free(struct mc_font *f)
{
    if (!f)
        return;
    free(f->cache);
    free(f->glyph_slab);
    if (f->hb_buf)
        hb_buffer_destroy(f->hb_buf);
    for (int i = 0; i < f->loaded; i++) {
        if (f->faces[i].hb)
            hb_font_destroy(f->faces[i].hb);
        if (f->faces[i].ft)
            FT_Done_Face(f->faces[i].ft);
    }
    for (int s = 0; s < 4; s++)
        free(f->styles[s].path);
    free(f->fallbacks);
    free(f->fb_strings);
    if (f->lib)
        FT_Done_FreeType(f->lib);
    psf_free(&f->psf);
    if (f->band)
        explicit_bzero(f->band, f->band_cap * sizeof *f->band);
    free(f->band);
    free(f->bg_line);
    free(f);
    malloc_trim(0);
}

static FT_Face open_ft_file(struct mc_font *f, const char *file, int idx)
{
    FT_Face face;
    if (FT_New_Face(f->lib, file, idx, &face))
        return NULL;
    if (FT_Set_Pixel_Sizes(face, 0, f->ft_pixels) || !FT_IS_SCALABLE(face)) {
        FT_Done_Face(face);
        return NULL;
    }
    return face;
}

static int register_face(struct mc_font *f, FT_Face face)
{
    if (f->loaded >= FACES) {
        FT_Done_Face(face);
        return -1;
    }
    int fid = f->loaded++;
    struct face_info *fi = &f->faces[fid];
    *fi = (struct face_info){.ft = face};
    for (unsigned c = 0; c < 96; c++)
        fi->ascii_gid[c] = FT_Get_Char_Index(face, c + 0x20u);
    return fid;
}

/* Lazily inspect GSUB active lookups (calt/liga/clig/rlig/ccmp/locl) so
 * HarfBuzz stays completely untouched until a shapeable multi-cell run hits
 * a face with an OpenType GSUB table, and plain runs without GSUB input
 * glyphs bypass hb_shape() with mathematically identical output. */
static void ensure_harfbuzz(struct mc_font *f, int fid)
{
    if (fid < 0 || fid >= f->loaded)
        return;
    struct face_info *fi = &f->faces[fid];
    if (fi->hb_state != 0)
        return;
    FT_ULong gsub_len = 0;
    if (FT_Load_Sfnt_Table(fi->ft, FT_MAKE_TAG('G', 'S', 'U', 'B'), 0, NULL, &gsub_len) != 0 ||
        gsub_len == 0) {
        fi->hb_state = 1;
        return;
    }
    hb_font_t *hf = hb_ft_font_create_referenced(fi->ft);
    if (!hf) {
        fi->hb_state = 1;
        return;
    }
    hb_face_t *hbface = hb_font_get_face(hf);
    if (!hb_ot_layout_has_substitution(hbface)) {
        hb_font_destroy(hf);
        fi->hb_state = 1;
        return;
    }
    static const hb_tag_t feats[] = {
        HB_TAG('c', 'a', 'l', 't'), HB_TAG('l', 'i', 'g', 'a'), HB_TAG('c', 'l', 'i', 'g'),
        HB_TAG('r', 'l', 'i', 'g'), 0,
    };
    hb_set_t *lookups = hb_set_create();
    hb_set_t *inputs = hb_set_create();
    if (!lookups || !inputs) {
        hb_set_destroy(lookups);
        hb_set_destroy(inputs);
        hb_font_destroy(hf);
        fi->hb_state = 1;
        return;
    }
    hb_ot_layout_collect_lookups(hbface, HB_OT_TAG_GSUB, NULL, NULL, feats, lookups);
    hb_codepoint_t li = HB_SET_VALUE_INVALID;
    while (hb_set_next(lookups, &li))
        hb_ot_layout_lookup_collect_glyphs(hbface, HB_OT_TAG_GSUB, li, inputs, inputs, inputs,
                                           NULL);

    unsigned latin_hits = 0, above255_hits = 0;
    FT_UInt g = 0;
    for (FT_ULong cp = FT_Get_First_Char(fi->ft, &g); g; cp = FT_Get_Next_Char(fi->ft, cp, &g)) {
        if (!hb_set_has(inputs, g))
            continue;
        if (cp < 256) {
            fi->gsub_latin1[cp >> 6] |= 1ULL << (cp & 63);
            latin_hits++;
        } else {
            above255_hits++;
        }
    }
    fi->gsub_above255 = above255_hits > 0 ? 1 : 0;
    hb_set_destroy(inputs);
    hb_set_destroy(lookups);

    hb_ft_font_set_load_flags(hf, FT_LOAD_NO_BITMAP);
    fi->hb = hf;
    fi->hb_state = 2;
    for (int w = 0; w < 4; w++)
        f->any_gsub_latin1[w] |= fi->gsub_latin1[w];
    if (latin_hits)
        f->any_gsub_latin = true;
    if (fi->gsub_above255)
        f->any_gsub_above255 = true;
    if (latin_hits || fi->gsub_above255)
        f->any_gsub = true;
}

static FcPattern *fc_make_pat(FcConfig *cfg, const FcChar8 *family, int style, bool scalable_only)
{
    FcPattern *pat = FcPatternCreate();
    if (!pat)
        return NULL;
    FcPatternAddString(pat, FC_FAMILY, family);
    FcPatternAddInteger(pat, FC_SPACING, FC_MONO);
    if (scalable_only)
        FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
    if (style >= 0) {
        FcPatternAddInteger(pat, FC_WEIGHT, (style & 1) ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
        FcPatternAddInteger(pat, FC_SLANT, (style & 2) ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    }
    FcConfigSubstitute(cfg, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    return pat;
}

static const char *fc_str(FcPattern *pat, const char *obj)
{
    FcChar8 *s = NULL;
    return FcPatternGetString(pat, obj, 0, &s) == FcResultMatch ? (const char *)s : NULL;
}

static int fc_int(FcPattern *pat, const char *obj, int def)
{
    int v = def;
    FcPatternGetInteger(pat, obj, 0, &v);
    return v;
}

static bool same_dir_path(const char *a, size_t a_dir_len, const char *b)
{
    const char *slash = strrchr(b, '/');
    size_t b_dir_len = slash ? (size_t)(slash - b) : 0;
    return a_dir_len == b_dir_len && !memcmp(a, b, a_dir_len);
}

static void record_style_specs(struct mc_font *f, FcConfig *cfg, FcPattern *base)
{
    for (int s = 1; s < 4; s++) {
        f->styles[s].face_id = -2;
        f->styles[s].synth = (uint8_t)s;
    }
    const char *base_family = fc_str(base, FC_FAMILY);
    const char *base_file = fc_str(base, FC_FILE);
    if (!base_family || !base_file)
        return;
    int base_idx = fc_int(base, FC_INDEX, 0);
    const char *slash = strrchr(base_file, '/');
    size_t base_dir_len = slash ? (size_t)(slash - base_file) : 0;

    FcPattern *lpat = FcPatternCreate();
    FcObjectSet *os = FcObjectSetBuild(FC_FILE, FC_INDEX, FC_WEIGHT, FC_SLANT, (char *)0);
    if (!lpat || !os) {
        if (lpat)
            FcPatternDestroy(lpat);
        if (os)
            FcObjectSetDestroy(os);
        return;
    }
    FcPatternAddString(lpat, FC_FAMILY, (const FcChar8 *)base_family);
    FcPatternAddBool(lpat, FC_SCALABLE, FcTrue);
    FcFontSet *list = FcFontList(cfg, lpat, os);
    FcObjectSetDestroy(os);
    FcPatternDestroy(lpat);
    if (!list)
        return;

    for (int s = 1; s < 4; s++) {
        bool want_bold = (s & 1) != 0;
        bool want_italic = (s & 2) != 0;
        const char *best_file = NULL;
        int best_idx = 0, best_weight = FC_WEIGHT_REGULAR, best_slant = FC_SLANT_ROMAN;
        int best_score = INT_MAX;
        for (int i = 0; i < list->nfont; i++) {
            const char *mfile = fc_str(list->fonts[i], FC_FILE);
            if (!mfile)
                continue;
            int midx = fc_int(list->fonts[i], FC_INDEX, 0);
            if (!strcmp(mfile, base_file) && midx == base_idx)
                continue;
            int mw = fc_int(list->fonts[i], FC_WEIGHT, FC_WEIGHT_REGULAR);
            int msl = fc_int(list->fonts[i], FC_SLANT, FC_SLANT_ROMAN);
            bool is_bold = mw >= FC_WEIGHT_SEMIBOLD;
            bool is_italic = msl != FC_SLANT_ROMAN;
            if (want_bold && !want_italic && (!is_bold || is_italic))
                continue;
            if (!want_bold && want_italic && (is_bold || !is_italic))
                continue;
            if (want_bold && want_italic && !is_bold && !is_italic)
                continue;
            int target_w = want_bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR;
            int wdiff = mw > target_w ? mw - target_w : target_w - mw;
            int score = wdiff * 4;
            if (want_bold && !is_bold)
                score += 10000;
            if (want_italic && !is_italic)
                score += 10000;
            if (!same_dir_path(base_file, base_dir_len, mfile))
                score += 1;
            if (score < best_score) {
                best_score = score;
                best_file = mfile;
                best_idx = midx;
                best_weight = mw;
                best_slant = msl;
            }
        }
        if (best_file) {
            char *dup = strdup(best_file);
            if (dup) {
                f->styles[s].path = dup;
                f->styles[s].index = best_idx;
                f->styles[s].face_id = -1; /* lazy open */
                uint8_t synth = 0;
                if (want_bold && best_weight < FC_WEIGHT_SEMIBOLD)
                    synth |= 1u;
                if (want_italic && best_slant == FC_SLANT_ROMAN)
                    synth |= 2u;
                f->styles[s].synth = synth;
            }
        }
    }
    FcFontSetDestroy(list);
}

static void record_fallbacks(struct mc_font *f, FcFontSet *set, const char *primary_file,
                             int primary_idx)
{
    if (!set || set->nfont <= 0)
        return;
    size_t str_bytes = 0;
    int count = 0;
    for (int i = 0; i < set->nfont; i++) {
        const char *file = fc_str(set->fonts[i], FC_FILE);
        if (!file)
            continue;
        if (primary_file && !strcmp(file, primary_file) &&
            fc_int(set->fonts[i], FC_INDEX, 0) == primary_idx)
            continue;
        str_bytes += strlen(file) + 1;
        count++;
    }
    if (!count)
        return;
    struct fb_font *fbs = calloc((size_t)count, sizeof *fbs);
    char *strs = malloc(str_bytes);
    if (!fbs || !strs) {
        free(fbs);
        free(strs);
        return;
    }
    size_t off = 0;
    int k = 0;
    for (int i = 0; i < set->nfont; i++) {
        const char *file = fc_str(set->fonts[i], FC_FILE);
        if (!file)
            continue;
        int idx = fc_int(set->fonts[i], FC_INDEX, 0);
        if (primary_file && !strcmp(file, primary_file) && idx == primary_idx)
            continue;
        size_t len = strlen(file) + 1;
        memcpy(strs + off, file, len);
        struct fb_font *fb = &fbs[k++];
        fb->path_off = (uint32_t)off;
        fb->index = idx;
        fb->face_id = -1;
        off += len;

        FcCharSet *cs = NULL;
        if (FcPatternGetCharSet(set->fonts[i], FC_CHARSET, 0, &cs) == FcResultMatch && cs) {
            FcChar32 map[FC_CHARSET_MAP_SIZE];
            FcChar32 next = 0;
            for (FcChar32 base = FcCharSetFirstPage(cs, map, &next); base != FC_CHARSET_DONE;
                 base = FcCharSetNextPage(cs, map, &next)) {
                if (base < 0x10000u) {
                    unsigned page = base >> 8;
                    fb->bmp_pages[page >> 6] |= 1ULL << (page & 63);
                } else {
                    fb->has_astral = 1;
                }
            }
        } else {
            memset(fb->bmp_pages, 0xff, sizeof fb->bmp_pages);
            fb->has_astral = 1;
        }
    }
    f->fallbacks = fbs;
    f->fb_strings = strs;
    f->fb_count = k;
}

enum {
    FONT_CACHE_MAGIC = 0x45464331u,
    FONT_CACHE_STAMPS = 9,
    FONT_CACHE_MAX_BYTES = 65536,
    FONT_CACHE_MAX_FBS = 256,
};

struct stat_stamp {
    uint8_t present;
    uint8_t pad[7];
    uint64_t dev, ino;
    int64_t mtime_sec, mtime_nsec;
    int64_t ctime_sec, ctime_nsec;
};

struct font_cache_style {
    uint32_t path_off;
    int32_t index;
    uint8_t synth;
    uint8_t pad[3];
};

struct font_cache_fb {
    uint32_t path_off;
    int32_t index;
    uint8_t has_astral;
    uint8_t pad[3];
    uint64_t bmp_pages[4];
};

struct font_cache_hdr {
    uint32_t magic;
    uint32_t str_bytes;
    uint32_t fb_count;
    uint8_t fb_cached;
    uint8_t pad[3];
    char family[128];
    struct stat_stamp stamps[FONT_CACHE_STAMPS];
    struct font_cache_style styles[4];
};

static void fill_stamp(struct stat_stamp *out, const char *path)
{
    *out = (struct stat_stamp){0};
    if (!path || *path != '/')
        return;
    struct stat st;
    if (stat(path, &st) != 0)
        return;
    out->present = 1;
    out->dev = (uint64_t)st.st_dev;
    out->ino = (uint64_t)st.st_ino;
    out->mtime_sec = (int64_t)st.st_mtim.tv_sec;
    out->mtime_nsec = (int64_t)st.st_mtim.tv_nsec;
    out->ctime_sec = (int64_t)st.st_ctim.tv_sec;
    out->ctime_nsec = (int64_t)st.st_ctim.tv_nsec;
}

static bool font_cache_enabled(void)
{
    const char *f = getenv("FONTCONFIG_FILE"), *p = getenv("FONTCONFIG_PATH");
    return (!f || !*f) && (!p || !*p);
}

static bool font_cache_paths(char root[PATH_MAX], char dir[PATH_MAX], char file[PATH_MAX])
{
    const char *xdg = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    int n;
    if (xdg && *xdg == '/')
        n = snprintf(root, PATH_MAX, "%s", xdg);
    else if (home && *home == '/')
        n = snprintf(root, PATH_MAX, "%s/.cache", home);
    else
        return false;
    if (n <= 0 || (size_t)n >= PATH_MAX)
        return false;
    n = snprintf(dir, PATH_MAX, "%s/excon", root);
    if (n <= 0 || (size_t)n >= PATH_MAX)
        return false;
    n = snprintf(file, PATH_MAX, "%s/font-v1", dir);
    return n > 0 && (size_t)n < PATH_MAX;
}

static void collect_fc_stamps(struct stat_stamp stamps[FONT_CACHE_STAMPS])
{
    static const char *const sys_paths[5] = {
        "/etc/fonts/fonts.conf", "/etc/fonts/conf.d",     "/var/cache/fontconfig",
        "/usr/share/fonts",      "/usr/local/share/fonts",
    };
    for (int i = 0; i < 5; i++)
        fill_stamp(&stamps[i], sys_paths[i]);
    const char *home = getenv("HOME");
    const char *xcfg = getenv("XDG_CONFIG_HOME");
    const char *xcache = getenv("XDG_CACHE_HOME");
    const char *xdata = getenv("XDG_DATA_HOME");
    char p[PATH_MAX];
    int n;
    if (xcfg && *xcfg == '/' && (n = snprintf(p, sizeof p, "%s/fontconfig", xcfg)) > 0 &&
        (size_t)n < sizeof p)
        fill_stamp(&stamps[5], p);
    else if (home && *home == '/' &&
             (n = snprintf(p, sizeof p, "%s/.config/fontconfig", home)) > 0 && (size_t)n < sizeof p)
        fill_stamp(&stamps[5], p);
    else
        stamps[5] = (struct stat_stamp){0};

    if (xcache && *xcache == '/' && (n = snprintf(p, sizeof p, "%s/fontconfig", xcache)) > 0 &&
        (size_t)n < sizeof p)
        fill_stamp(&stamps[6], p);
    else if (home && *home == '/' &&
             (n = snprintf(p, sizeof p, "%s/.cache/fontconfig", home)) > 0 && (size_t)n < sizeof p)
        fill_stamp(&stamps[6], p);
    else
        stamps[6] = (struct stat_stamp){0};

    if (xdata && *xdata == '/' && (n = snprintf(p, sizeof p, "%s/fonts", xdata)) > 0 &&
        (size_t)n < sizeof p)
        fill_stamp(&stamps[7], p);
    else if (home && *home == '/' &&
             (n = snprintf(p, sizeof p, "%s/.local/share/fonts", home)) > 0 && (size_t)n < sizeof p)
        fill_stamp(&stamps[7], p);
    else
        stamps[7] = (struct stat_stamp){0};

    if (home && *home == '/' && (n = snprintf(p, sizeof p, "%s/.fonts", home)) > 0 &&
        (size_t)n < sizeof p)
        fill_stamp(&stamps[8], p);
    else
        stamps[8] = (struct stat_stamp){0};
}

static bool font_cache_load(struct mc_font *f, const char *family, bool want_styles)
{
    if (!font_cache_enabled() || strlen(family) >= sizeof((struct font_cache_hdr *)0)->family)
        return false;
    char root[PATH_MAX], dir[PATH_MAX], path[PATH_MAX];
    if (!font_cache_paths(root, dir, path))
        return false;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
        (st.st_mode & 0002) || st.st_size < (off_t)sizeof(struct font_cache_hdr) ||
        st.st_size > FONT_CACHE_MAX_BYTES) {
        close(fd);
        return false;
    }
    size_t total = (size_t)st.st_size;
    uint8_t *buf = malloc(total);
    if (!buf) {
        close(fd);
        return false;
    }
    size_t got = 0;
    while (got < total) {
        ssize_t n = read(fd, buf + got, total - got);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    close(fd);
    if (got != total) {
        free(buf);
        return false;
    }
    struct font_cache_hdr hdr;
    memcpy(&hdr, buf, sizeof hdr);
    struct stat_stamp cur[FONT_CACHE_STAMPS];
    collect_fc_stamps(cur);
    bool valid = hdr.magic == FONT_CACHE_MAGIC && hdr.family[sizeof hdr.family - 1] == '\0' &&
                 !strcmp(hdr.family, family) && !memcmp(hdr.stamps, cur, sizeof cur) &&
                 hdr.fb_count <= FONT_CACHE_MAX_FBS;
    size_t fbs_bytes = (size_t)hdr.fb_count * sizeof(struct font_cache_fb);
    if (!valid || sizeof hdr + fbs_bytes + hdr.str_bytes != total || !hdr.str_bytes) {
        free(buf);
        return false;
    }
    const char *strtab = (const char *)(buf + sizeof hdr + fbs_bytes);
    if (strtab[hdr.str_bytes - 1] != '\0' || hdr.styles[0].path_off >= hdr.str_bytes ||
        hdr.styles[0].index < 0 || strtab[hdr.styles[0].path_off] != '/') {
        free(buf);
        return false;
    }
    const char *primary_path = strtab + hdr.styles[0].path_off;
    FT_Face face = open_ft_file(f, primary_path, hdr.styles[0].index);
    if (!face) {
        free(buf);
        return false;
    }
    if (register_face(f, face) != 0) {
        free(buf);
        return false;
    }
    f->styles[0] = (struct style_spec){
        .path = strdup(primary_path), .index = hdr.styles[0].index, .face_id = 0, .synth = 0};
    if (want_styles) {
        for (int s = 1; s < 4; s++) {
            uint32_t off = hdr.styles[s].path_off;
            if (off < hdr.str_bytes && hdr.styles[s].index >= 0 && strtab[off] == '/') {
                char *dup = strdup(strtab + off);
                if (dup) {
                    f->styles[s].path = dup;
                    f->styles[s].index = hdr.styles[s].index;
                    f->styles[s].face_id = -1;
                    f->styles[s].synth = hdr.styles[s].synth & 3u;
                }
            }
        }
    }
    if (hdr.fb_cached) {
        f->fb_loaded = true;
        if (hdr.fb_count > 0) {
            size_t fb_str_bytes = 0;
            bool fbs_ok = true;
            const uint8_t *fb_raw = buf + sizeof hdr;
            for (uint32_t i = 0; i < hdr.fb_count; i++) {
                struct font_cache_fb cf;
                memcpy(&cf, fb_raw + (size_t)i * sizeof cf, sizeof cf);
                if (cf.path_off >= hdr.str_bytes || cf.index < 0 || strtab[cf.path_off] != '/') {
                    fbs_ok = false;
                    break;
                }
                fb_str_bytes += strlen(strtab + cf.path_off) + 1;
            }
            if (fbs_ok && fb_str_bytes > 0) {
                struct fb_font *fbs = calloc(hdr.fb_count, sizeof *fbs);
                char *strs = malloc(fb_str_bytes);
                if (fbs && strs) {
                    size_t off = 0;
                    for (uint32_t i = 0; i < hdr.fb_count; i++) {
                        struct font_cache_fb cf;
                        memcpy(&cf, fb_raw + (size_t)i * sizeof cf, sizeof cf);
                        const char *fp = strtab + cf.path_off;
                        size_t flen = strlen(fp) + 1;
                        memcpy(strs + off, fp, flen);
                        fbs[i].path_off = (uint32_t)off;
                        fbs[i].index = cf.index;
                        fbs[i].face_id = -1;
                        fbs[i].has_astral = cf.has_astral ? 1 : 0;
                        memcpy(fbs[i].bmp_pages, cf.bmp_pages, sizeof fbs[i].bmp_pages);
                        off += flen;
                    }
                    f->fallbacks = fbs;
                    f->fb_strings = strs;
                    f->fb_count = (int)hdr.fb_count;
                } else {
                    free(fbs);
                    free(strs);
                    f->fb_loaded = false;
                }
            } else if (!fbs_ok) {
                f->fb_loaded = false;
            }
        }
    }
    free(buf);
    return true;
}

static void font_cache_save(const struct mc_font *f)
{
    if (!font_cache_enabled() || !f->family[0] || !f->styles[0].path)
        return;
    char root[PATH_MAX], dir[PATH_MAX], final_path[PATH_MAX];
    if (!font_cache_paths(root, dir, final_path))
        return;
    (void)mkdir(root, 0700);
    (void)mkdir(dir, 0700);
    struct stat dst;
    if (lstat(dir, &dst) != 0 || !S_ISDIR(dst.st_mode) || dst.st_uid != getuid())
        return;

    struct font_cache_hdr hdr = {.magic = FONT_CACHE_MAGIC, .fb_cached = f->fb_loaded ? 1 : 0};
    memcpy(hdr.family, f->family, sizeof hdr.family);
    hdr.family[sizeof hdr.family - 1] = '\0';
    collect_fc_stamps(hdr.stamps);

    size_t str_bytes = 0;
    for (int s = 0; s < 4; s++) {
        if (f->styles[s].path && f->styles[s].path[0] == '/') {
            hdr.styles[s].path_off = (uint32_t)str_bytes;
            hdr.styles[s].index = f->styles[s].index;
            hdr.styles[s].synth = f->styles[s].synth;
            str_bytes += strlen(f->styles[s].path) + 1;
        } else {
            hdr.styles[s].path_off = UINT32_MAX;
            hdr.styles[s].index = 0;
            hdr.styles[s].synth = (uint8_t)s;
        }
    }

    uint32_t fb_n = 0;
    size_t fb_str_bytes = 0;
    if (f->fb_loaded && f->fallbacks && f->fb_strings && f->fb_count > 0) {
        for (int i = 0; i < f->fb_count && fb_n < FONT_CACHE_MAX_FBS; i++) {
            const char *fp = f->fb_strings + f->fallbacks[i].path_off;
            size_t flen = strlen(fp) + 1;
            size_t next_total = sizeof hdr + (size_t)(fb_n + 1) * sizeof(struct font_cache_fb) +
                                str_bytes + fb_str_bytes + flen;
            if (next_total > FONT_CACHE_MAX_BYTES)
                break;
            fb_str_bytes += flen;
            fb_n++;
        }
        if ((int)fb_n < f->fb_count) {
            hdr.fb_cached = 0;
            fb_n = 0;
            fb_str_bytes = 0;
        }
    }
    hdr.fb_count = fb_n;
    hdr.str_bytes = (uint32_t)(str_bytes + fb_str_bytes);
    size_t total = sizeof hdr + (size_t)fb_n * sizeof(struct font_cache_fb) + hdr.str_bytes;
    if (total > FONT_CACHE_MAX_BYTES)
        return;

    uint8_t *buf = malloc(total);
    if (!buf)
        return;
    memcpy(buf, &hdr, sizeof hdr);
    size_t pos = sizeof hdr;
    size_t soff = str_bytes;
    for (uint32_t i = 0; i < fb_n; i++) {
        const struct fb_font *fb = &f->fallbacks[i];
        struct font_cache_fb cf = {
            .path_off = (uint32_t)soff,
            .index = fb->index,
            .has_astral = fb->has_astral,
        };
        memcpy(cf.bmp_pages, fb->bmp_pages, sizeof cf.bmp_pages);
        memcpy(buf + pos, &cf, sizeof cf);
        pos += sizeof cf;
        soff += strlen(f->fb_strings + fb->path_off) + 1;
    }
    for (int s = 0; s < 4; s++) {
        if (f->styles[s].path && f->styles[s].path[0] == '/') {
            size_t len = strlen(f->styles[s].path) + 1;
            memcpy(buf + pos, f->styles[s].path, len);
            pos += len;
        }
    }
    for (uint32_t i = 0; i < fb_n; i++) {
        const char *fp = f->fb_strings + f->fallbacks[i].path_off;
        size_t len = strlen(fp) + 1;
        memcpy(buf + pos, fp, len);
        pos += len;
    }

    static unsigned seq = 0;
    char tmp_path[PATH_MAX];
    int tn = snprintf(tmp_path, sizeof tmp_path, "%s/font-v1.%ld.%u", dir, (long)getpid(), ++seq);
    if (tn > 0 && (size_t)tn < sizeof tmp_path) {
        int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd >= 0) {
            size_t done = 0;
            while (done < total) {
                ssize_t w = write(fd, buf + done, total - done);
                if (w < 0 && errno == EINTR)
                    continue;
                if (w <= 0)
                    break;
                done += (size_t)w;
            }
            bool ok = close(fd) == 0 && done == total;
            if (!ok || rename(tmp_path, final_path) != 0)
                unlink(tmp_path);
        }
    }
    free(buf);
}

static bool init_freetype(struct mc_font *f, const char *family, int ft_pixels, bool want_styles)
{
    f->ft_tried = true;
    f->ft_pixels = ft_pixels < 8 ? 8 : ft_pixels > 48 ? 48 : ft_pixels;
    if (!f->family[0])
        snprintf(f->family, sizeof f->family, "%s", family);
    if (!f->lib && FT_Init_FreeType(&f->lib))
        return false;
    if (font_cache_load(f, family, want_styles))
        return true;

    FcConfig *cfg = FcInitLoadConfigAndFonts();
    if (!cfg)
        return false;
    FcPattern *pat = fc_make_pat(cfg, (const FcChar8 *)family, -1, true);
    if (!pat) {
        FcConfigDestroy(cfg);
        FcFini();
        return false;
    }
    FcResult result;
    FcPattern *match = FcFontMatch(cfg, pat, &result);

    bool ok = false;
    if (match) {
        const char *file = fc_str(match, FC_FILE);
        int idx = fc_int(match, FC_INDEX, 0);
        if (file) {
            FT_Face face = open_ft_file(f, file, idx);
            if (face && register_face(f, face) == 0) {
                f->styles[0] = (struct style_spec){
                    .path = strdup(file), .index = idx, .face_id = 0, .synth = 0};
                if (want_styles)
                    record_style_specs(f, cfg, match);
                ok = true;
            }
        }
        FcPatternDestroy(match);
    }
    if (!ok) {
        FcFontSet *set = FcFontSort(cfg, pat, FcTrue, NULL, &result);
        if (set) {
            for (int i = 0; i < set->nfont; i++) {
                const char *file = fc_str(set->fonts[i], FC_FILE);
                if (!file)
                    continue;
                int idx = fc_int(set->fonts[i], FC_INDEX, 0);
                FT_Face face = open_ft_file(f, file, idx);
                if (!face)
                    continue;
                if (register_face(f, face) == 0) {
                    f->styles[0] = (struct style_spec){
                        .path = strdup(file), .index = idx, .face_id = 0, .synth = 0};
                    if (want_styles)
                        record_style_specs(f, cfg, set->fonts[i]);
                    record_fallbacks(f, set, file, idx);
                    f->fb_loaded = true;
                    ok = true;
                }
                break;
            }
            FcFontSetDestroy(set);
        }
    }
    FcPatternDestroy(pat);
    FcConfigDestroy(cfg);
    FcFini();
    malloc_trim(0);
    if (ok && want_styles)
        font_cache_save(f);
    return ok;
}

static void init_fallbacks(struct mc_font *f)
{
    f->fb_loaded = true;
    FcConfig *cfg = FcInitLoadConfigAndFonts();
    if (!cfg)
        return;
    const char *fam = f->family[0] ? f->family : "monospace";
    FcPattern *pat = fc_make_pat(cfg, (const FcChar8 *)fam, -1, false);
    if (pat) {
        FcResult result;
        FcFontSet *set = FcFontSort(cfg, pat, FcTrue, NULL, &result);
        if (set) {
            record_fallbacks(f, set, f->styles[0].path, f->styles[0].index);
            FcFontSetDestroy(set);
        }
        FcPatternDestroy(pat);
    }
    FcConfigDestroy(cfg);
    FcFini();
    malloc_trim(0);
    if (!f->has_psf && f->styles[0].path)
        font_cache_save(f);
}

static int ensure_style_face(struct mc_font *f, unsigned s)
{
    s &= 3u;
    struct style_spec *sp = &f->styles[s];
    if (sp->face_id >= 0)
        return sp->face_id;
    if (sp->face_id == -2 || !sp->path)
        return 0;
    FT_Face face = open_ft_file(f, sp->path, sp->index);
    if (!face) {
        sp->face_id = -2;
        sp->synth = (uint8_t)s;
        return 0;
    }
    int fid = register_face(f, face);
    if (fid < 0) {
        sp->face_id = -2;
        sp->synth = (uint8_t)s;
        return 0;
    }
    sp->face_id = (int8_t)fid;
    return fid;
}

#ifdef __GNUC__
__attribute__((noinline))
#endif
static int load_fallback(struct mc_font *f, uint32_t ch, FT_UInt *out_gid)
{
    if (!f->fb_loaded)
        init_fallbacks(f);
    if (!f->fallbacks || f->loaded >= FACES)
        return -1;
    bool astral = ch >= 0x10000u;
    unsigned page = astral ? 0 : (ch >> 8);
    uint64_t page_bit = 1ULL << (page & 63);
    unsigned page_word = page >> 6;
    for (int i = 0; i < f->fb_count; i++) {
        struct fb_font *fb = &f->fallbacks[i];
        if (fb->face_id != -1)
            continue;
        if (astral ? !fb->has_astral : !(fb->bmp_pages[page_word] & page_bit))
            continue;
        FT_Face face = open_ft_file(f, f->fb_strings + fb->path_off, fb->index);
        if (!face) {
            fb->face_id = -2;
            continue;
        }
        FT_UInt index = FT_Get_Char_Index(face, ch);
        if (!index) {
            FT_Done_Face(face);
            continue;
        }
        int fid = register_face(f, face);
        if (fid < 0)
            return -1;
        fb->face_id = (int8_t)fid;
        *out_gid = index;
        return fid;
    }
    return -1;
}

struct mc_font *mc_font_open(const char *family, int pixels)
{
    if (!family || !*family || pixels < 8 || pixels > 48)
        return NULL;
    struct mc_font *f = calloc(1, sizeof *f);
    if (!f)
        return NULL;
    f->pixels = pixels;
    for (int s = 0; s < 4; s++) {
        f->styles[s].face_id = -2;
        f->styles[s].synth = (uint8_t)s;
    }
    memset(f->ascii_slot, -1, sizeof f->ascii_slot);

    char psf_path[PATH_MAX];
    bool explicit_psf = false;
    if (resolve_psf(family, psf_path, &explicit_psf)) {
        if (!load_psf_file(&f->psf, psf_path))
            goto fail;
        int scale = pixels >= (int)f->psf.h * 2 ? pixels / (int)f->psf.h : 1;
        if (scale > 3)
            scale = 3;
        while (scale > 1 && ((int)f->psf.w * scale > 64 || (int)f->psf.h * scale > 96))
            scale--;
        f->has_psf = true;
        f->scale = scale;
        f->w = (int)f->psf.w * scale;
        f->h = (int)f->psf.h * scale;
        f->baseline = (f->h * 4) / 5;
        if (f->w < 3 || f->w > 64 || f->h < 5 || f->h > 96)
            goto fail;
        /* FreeType fallback for glyphs absent from PSF is loaded lazily on miss. */
        return f;
    }
    if (explicit_psf)
        goto fail;

    if (!init_freetype(f, family, pixels, true))
        goto fail;
    FT_Face face = f->faces[0].ft;
    if (FT_Load_Char(face, 'M', FT_LOAD_DEFAULT))
        goto fail;
    f->w = (face->glyph->advance.x + 63) >> 6;
    f->h = (face->size->metrics.height + 63) >> 6;
    f->baseline = (face->size->metrics.ascender + 63) >> 6;
    if (f->w < 3 || f->w > 64 || f->h < 5 || f->h > 96)
        goto fail;
    return f;
fail:
    mc_font_free(f);
    return NULL;
}

int mc_font_width(const struct mc_font *f)
{
    return f->w;
}

int mc_font_height(const struct mc_font *f)
{
    return f->h;
}

bool mc_font_bitmap(const struct mc_font *f)
{
    return f->has_psf;
}

int mc_font_base_height(const struct mc_font *f)
{
    return f->has_psf ? (int)f->psf.h : f->h;
}

static bool slab_alloc(struct mc_font *f, size_t size, uint32_t *out_off)
{
    if (!size) {
        *out_off = UINT32_MAX;
        return true;
    }
    if (size > GLYPH_SLAB_MAX)
        return false;
    if (f->slab_used + size > f->slab_cap) {
        size_t need = f->slab_used + size;
        if (need <= GLYPH_SLAB_MAX) {
            size_t cap = f->slab_cap ? f->slab_cap * 2 : GLYPH_SLAB_INIT;
            while (cap < need)
                cap *= 2;
            if (cap > GLYPH_SLAB_MAX)
                cap = GLYPH_SLAB_MAX;
            uint8_t *ns = realloc(f->glyph_slab, cap);
            if (!ns)
                return false;
            f->glyph_slab = ns;
            f->slab_cap = cap;
        } else {
            reset_glyph_cache(f);
        }
    }
    *out_off = (uint32_t)f->slab_used;
    f->slab_used += size;
    return true;
}

static struct glyph *render_glyph(struct mc_font *f, int face_id, FT_UInt gid, unsigned synth,
                                  int *out_slot)
{
    if (face_id < 0 || face_id >= f->loaded)
        return NULL;
    if (!f->cache) {
        f->cache = calloc(GLYPHS, sizeof *f->cache);
        if (!f->cache)
            return NULL;
    }
    size_t slot = (((size_t)gid * 2654435761u) ^ ((size_t)face_id * 2246822519u) ^
                   ((size_t)synth * 3266489917u)) &
                  (GLYPHS - 1);
    struct glyph *g = &f->cache[slot];
    if ((g->h || g->w == 0xff) && g->gid == gid && g->face_id == (uint8_t)face_id &&
        g->synth == (uint8_t)synth) {
        if (out_slot)
            *out_slot = (int)slot;
        return g;
    }

    FT_Face face = f->faces[face_id].ft;
    if (FT_Load_Glyph(face, gid, FT_LOAD_NO_BITMAP)) {
        *g = (struct glyph){.gid = gid,
                            .alpha_off = UINT32_MAX,
                            .face_id = (uint8_t)face_id,
                            .synth = (uint8_t)synth,
                            .w = 0xff,
                            .h = 0};
        if (out_slot)
            *out_slot = (int)slot;
        return g;
    }
    FT_GlyphSlot slot_ft = face->glyph;
    if (synth & 1)
        FT_GlyphSlot_Embolden(slot_ft);
    if (synth & 2)
        FT_GlyphSlot_Oblique(slot_ft);
    if (FT_Render_Glyph(slot_ft, FT_RENDER_MODE_NORMAL))
        return NULL;
    FT_Bitmap *b = &slot_ft->bitmap;
    if (b->width > 255 || b->rows > 96 || b->pitch < (int)b->width ||
        b->pixel_mode != FT_PIXEL_MODE_GRAY || slot_ft->bitmap_left < -256 ||
        slot_ft->bitmap_left > 256 || slot_ft->bitmap_top < -256 || slot_ft->bitmap_top > 256)
        return NULL;
    size_t size = (size_t)b->width * b->rows;
    uint32_t off = UINT32_MAX;
    if (!slab_alloc(f, size, &off))
        return NULL;
    if (size) {
        uint8_t *dst = f->glyph_slab + off;
        if (b->pitch == (int)b->width)
            memcpy(dst, b->buffer, size);
        else
            for (unsigned y = 0; y < b->rows; y++)
                memcpy(dst + y * b->width, b->buffer + y * b->pitch, b->width);
    }
    g = &f->cache[slot];
    *g = (struct glyph){
        .gid = gid,
        .alpha_off = off,
        .face_id = (uint8_t)face_id,
        .synth = (uint8_t)synth,
        .w = size ? (uint8_t)b->width : 0xff,
        .h = (uint8_t)b->rows,
        .left = (int16_t)slot_ft->bitmap_left,
        .top = (int16_t)slot_ft->bitmap_top,
    };
    if (out_slot)
        *out_slot = (int)slot;
    return g;
}

static struct glyph *lookup(struct mc_font *f, uint32_t ch, unsigned style)
{
    unsigned s = style & 3u;
    if (!f->loaded) {
        if (!f->has_psf || f->ft_tried)
            return NULL;
        if (!init_freetype(f, "monospace", (f->h * 4) / 5, false))
            return NULL;
    }
    size_t uc_idx = 0;
    if (ch >= 0x20 && ch < 0x80) {
        int16_t cached = f->ascii_slot[s][ch - 0x20];
        if (cached >= 0 && f->cache) {
            int fid = f->styles[s].face_id >= 0 ? f->styles[s].face_id : 0;
            struct glyph *g = &f->cache[cached];
            uint32_t expected_gid = f->faces[fid].ascii_gid[ch - 0x20];
            if (expected_gid && g->gid == expected_gid && g->face_id == (uint8_t)fid &&
                g->synth == f->styles[s].synth)
                return g;
        }
    } else if (ch >= 0x80) {
        uc_idx = (((size_t)ch * 2654435761u) ^ ((size_t)s * 2246822519u)) & (UC_CACHE - 1);
        const struct uc_slot *u = &f->uc_cache[uc_idx];
        if (u->slot_plus1 && u->ch == ch && u->style == (uint8_t)s && f->cache) {
            struct glyph *g = &f->cache[u->slot_plus1 - 1];
            if ((g->h || g->w == 0xff) && g->gid == u->gid && g->face_id == u->face_id &&
                g->synth == u->synth)
                return g;
        }
    }
    int primary_fid = ensure_style_face(f, s);
    int slot = -1;
    struct glyph *g = NULL;
    FT_UInt gid = (ch >= 0x20 && ch < 0x80) ? f->faces[primary_fid].ascii_gid[ch - 0x20]
                                            : FT_Get_Char_Index(f->faces[primary_fid].ft, ch);
    if (gid) {
        g = render_glyph(f, primary_fid, gid, f->styles[s].synth, &slot);
        if (g && ch >= 0x20 && ch < 0x80 && slot >= 0)
            f->ascii_slot[s][ch - 0x20] = (int16_t)slot;
    } else {
        for (int i = 0; i < f->loaded; i++) {
            if (i == primary_fid)
                continue;
            gid = (ch >= 0x20 && ch < 0x80) ? f->faces[i].ascii_gid[ch - 0x20]
                                            : FT_Get_Char_Index(f->faces[i].ft, ch);
            if (gid) {
                g = render_glyph(f, i, gid, s, &slot);
                break;
            }
        }
        if (!g) {
            int fb = load_fallback(f, ch, &gid);
            if (fb >= 0)
                g = render_glyph(f, fb, gid, s, &slot);
        }
        if (!g) {
            gid = FT_Get_Char_Index(f->faces[primary_fid].ft, 0xfffd);
            g = render_glyph(f, primary_fid, gid, f->styles[s].synth, &slot);
        }
    }
    if (g && ch >= 0x80 && slot >= 0)
        f->uc_cache[uc_idx] = (struct uc_slot){
            .ch = ch,
            .gid = g->gid,
            .slot_plus1 = (uint16_t)(slot + 1),
            .face_id = g->face_id,
            .synth = g->synth,
            .style = (uint8_t)s,
        };
    return g;
}

#if defined(__GNUC__) && !defined(__clang__)
#define MC_HOT __attribute__((hot, noinline, optimize("O3", "no-tree-loop-distribute-patterns")))
#define MC_INLINE static inline __attribute__((always_inline))
#elif defined(__GNUC__)
#define MC_HOT __attribute__((hot, noinline))
#define MC_INLINE static inline __attribute__((always_inline))
#else
#define MC_HOT
#define MC_INLINE static inline
#endif

#if defined(__GNUC__) || defined(__clang__)
typedef uint32_t mc_v4u32 __attribute__((vector_size(16), aligned(4), __may_alias__));
#endif

MC_INLINE uint32_t rgb(const uint8_t *v)
{
    return ((uint32_t)v[0] << 16) | ((uint32_t)v[1] << 8) | v[2];
}

static MC_HOT void fill_box(uint32_t *dst, int stride, int width, int height, uint32_t bg, uint32_t fg,
                            bool underline)
{
    for (int y = 0; y < height; y++) {
        uint32_t fill = (underline && y == height - 2) ? fg : bg;
        uint32_t *line = dst + (size_t)y * (size_t)stride;
        for (int x = 0; x < width; x++)
            line[x] = fill;
    }
}

MC_INLINE bool is_solid_block(uint32_t ch)
{
    return (ch >= 0x2580u && ch <= 0x2590u) || (ch >= 0x2594u && ch <= 0x259fu);
}

static MC_HOT void paint_block_span(uint32_t ch, uint32_t fg, uint32_t bg, bool underline,
                                    uint32_t *dst, int stride, int cell_w, int count, int h)
{
    int ul_y = underline ? h - 2 : -1;
    if (ch == 0x2588u) {
        int total_w = cell_w * count;
        for (int y = 0; y < h; y++) {
            uint32_t *line = dst + (size_t)y * (size_t)stride;
            for (int x = 0; x < total_w; x++)
                line[x] = fg;
        }
        return;
    }
    if (ch == 0x2580u || (ch >= 0x2581u && ch <= 0x2587u) || ch == 0x2594u) {
        int total_w = cell_w * count;
        int split;
        uint32_t top_c, bot_c;
        if (ch == 0x2580u) {
            split = h / 2;
            top_c = fg;
            bot_c = bg;
        } else if (ch == 0x2594u) {
            split = (h + 4) / 8;
            if (split < 1)
                split = 1;
            top_c = fg;
            bot_c = bg;
        } else {
            int k = (int)(ch - 0x2580u);
            split = h - (h * k + 4) / 8;
            top_c = bg;
            bot_c = fg;
        }
        for (int y = 0; y < split; y++) {
            uint32_t c = (y == ul_y) ? fg : top_c;
            uint32_t *line = dst + (size_t)y * (size_t)stride;
            for (int x = 0; x < total_w; x++)
                line[x] = c;
        }
        for (int y = split; y < h; y++) {
            uint32_t c = (y == ul_y) ? fg : bot_c;
            uint32_t *line = dst + (size_t)y * (size_t)stride;
            for (int x = 0; x < total_w; x++)
                line[x] = c;
        }
        return;
    }
    if ((ch >= 0x2589u && ch <= 0x2590u) || ch == 0x2595u) {
        int split_x;
        uint32_t left_c, right_c;
        if (ch == 0x2590u) {
            split_x = (cell_w * 4 + 4) / 8;
            left_c = bg;
            right_c = fg;
        } else if (ch == 0x2595u) {
            int rw = (cell_w + 4) / 8;
            if (rw < 1)
                rw = 1;
            split_x = cell_w - rw;
            left_c = bg;
            right_c = fg;
        } else {
            int n = (int)(0x2590u - ch);
            split_x = (cell_w * n + 4) / 8;
            left_c = fg;
            right_c = bg;
        }
        for (int y = 0; y < h; y++) {
            uint32_t *row = dst + (size_t)y * (size_t)stride;
            if (y == ul_y) {
                int total_w = cell_w * count;
                for (int x = 0; x < total_w; x++)
                    row[x] = fg;
                continue;
            }
            for (int k = 0; k < count; k++) {
                uint32_t *line = row + (size_t)k * (size_t)cell_w;
                for (int x = 0; x < split_x; x++)
                    line[x] = left_c;
                for (int x = split_x; x < cell_w; x++)
                    line[x] = right_c;
            }
        }
        return;
    }
    /* Quadrant blocks U+2596..U+259F: bit0=UL, bit1=UR, bit2=LL, bit3=LR */
    static const uint8_t quad[10] = {4, 8, 1, 13, 9, 7, 11, 2, 6, 14};
    uint8_t m = quad[ch - 0x2596u];
    int sx = cell_w / 2, sy = h / 2;
    uint32_t ul = (m & 1) ? fg : bg, ur = (m & 2) ? fg : bg;
    uint32_t ll = (m & 4) ? fg : bg, lr = (m & 8) ? fg : bg;
    for (int y = 0; y < h; y++) {
        uint32_t *row = dst + (size_t)y * (size_t)stride;
        if (y == ul_y) {
            int total_w = cell_w * count;
            for (int x = 0; x < total_w; x++)
                row[x] = fg;
            continue;
        }
        uint32_t lc = y < sy ? ul : ll, rc = y < sy ? ur : lr;
        for (int k = 0; k < count; k++) {
            uint32_t *line = row + (size_t)k * (size_t)cell_w;
            for (int x = 0; x < sx; x++)
                line[x] = lc;
            for (int x = sx; x < cell_w; x++)
                line[x] = rc;
        }
    }
}

struct row_span {
    uint32_t x0;
    uint32_t band_x;
    uint32_t active_px;
    uint32_t tail_px;
};

struct half_run {
    uint32_t x0;
    uint32_t px;
    uint32_t top;
    uint32_t bot;
};

/* Branch-free vector fill for WC PCIe framebuffers: bursts 64-byte chunks for
 * long runs and uses an overlapping 16-byte tail for short cell spans (>= 4px)
 * so there are zero scalar 4B/8B alignment branches and zero -Oz rep stos. */
MC_INLINE void fill_wc_u32(uint32_t *restrict dst, size_t px, uint32_t color)
{
#if defined(__GNUC__) || defined(__clang__)
    if (px >= 4) {
        mc_v4u32 v = {color, color, color, color};
        size_t i = 0;
        for (; i + 16 < px; i += 16) {
            *(mc_v4u32 *)(dst + i + 0) = v;
            *(mc_v4u32 *)(dst + i + 4) = v;
            *(mc_v4u32 *)(dst + i + 8) = v;
            *(mc_v4u32 *)(dst + i + 12) = v;
        }
        for (; i + 4 < px; i += 4)
            *(mc_v4u32 *)(dst + i) = v;
        *(mc_v4u32 *)(dst + px - 4) = v;
        return;
    }
#endif
    for (size_t i = 0; i < px; i++)
        dst[i] = color;
}

/* Branch-free vector stream for WC PCIe framebuffers: zero alignment branches,
 * zero -Oz rep movsb, zero GOT memcpy call overhead. */
MC_INLINE void copy_wc_pixels(uint32_t *restrict dst, const uint32_t *restrict src, size_t px)
{
#if defined(__GNUC__) || defined(__clang__)
    if (px >= 4) {
        size_t i = 0;
        for (; i + 16 < px; i += 16) {
            mc_v4u32 v0 = *(const mc_v4u32 *)(src + i + 0);
            mc_v4u32 v1 = *(const mc_v4u32 *)(src + i + 4);
            mc_v4u32 v2 = *(const mc_v4u32 *)(src + i + 8);
            mc_v4u32 v3 = *(const mc_v4u32 *)(src + i + 12);
            *(mc_v4u32 *)(dst + i + 0) = v0;
            *(mc_v4u32 *)(dst + i + 4) = v1;
            *(mc_v4u32 *)(dst + i + 8) = v2;
            *(mc_v4u32 *)(dst + i + 12) = v3;
        }
        for (; i + 4 < px; i += 4)
            *(mc_v4u32 *)(dst + i) = *(const mc_v4u32 *)(src + i);
        *(mc_v4u32 *)(dst + px - 4) = *(const mc_v4u32 *)(src + px - 4);
        return;
    }
#endif
    for (size_t i = 0; i < px; i++)
        dst[i] = src[i];
}

/* Direct register-to-VRAM y-outer scanline streamer for rows made solely of
 * blanks, U+2580 upper half blocks, and U+2588 full blocks: zero f->band
 * writes/reads and zero L1d evictions while streaming left-to-right. */
static MC_HOT void paint_half_runs_to_fb(uint32_t *restrict dst_fb, size_t fb_stride,
                                         const struct half_run *restrict runs, int nruns, int h)
{
    int half_h = h / 2;
    for (int y = 0; y < half_h; y++) {
        uint32_t *fb_row = dst_fb + (size_t)y * fb_stride;
        for (int i = 0; i < nruns; i++)
            fill_wc_u32(fb_row + runs[i].x0, runs[i].px, runs[i].top);
    }
    for (int y = half_h; y < h; y++) {
        uint32_t *fb_row = dst_fb + (size_t)y * fb_stride;
        for (int i = 0; i < nruns; i++)
            fill_wc_u32(fb_row + runs[i].x0, runs[i].px, runs[i].bot);
    }
}

static MC_HOT void blit_row_spans_to_fb(uint32_t *restrict dst_fb, size_t fb_stride,
                                        const uint32_t *restrict band, size_t packed_px,
                                        const uint32_t *restrict bg_line,
                                        const struct row_span *restrict spans, int nspans, int h)
{
    for (int y = 0; y < h; y++) {
        uint32_t *fb_row = dst_fb + (size_t)y * fb_stride;
        const uint32_t *band_row = band + (size_t)y * packed_px;
        for (int i = 0; i < nspans; i++) {
            size_t x0 = spans[i].x0;
            size_t apx = spans[i].active_px;
            size_t tpx = spans[i].tail_px;
            if (apx)
                copy_wc_pixels(fb_row + x0, band_row + spans[i].band_x, apx);
            if (tpx)
                copy_wc_pixels(fb_row + x0 + apx, bg_line + x0 + apx, tpx);
        }
    }
}

static MC_HOT void blit_glyph(const struct glyph *g, const uint8_t *slab, int origin_x, int origin_y,
                              uint32_t fg, uint32_t *dst, int stride, int width, int height)
{
    if (!g || g->alpha_off == UINT32_MAX || !g->h)
        return;
    int gw = g->w, gh = g->h;
    int left = origin_x + g->left;
    int top = origin_y - g->top;
    int y0 = top < 0 ? -top : 0;
    int y1 = top + gh > height ? height - top : gh;
    int x0 = left < 0 ? -left : 0;
    int x1 = left + gw > width ? width - left : gw;
    if (y0 >= y1 || x0 >= x1)
        return;
    const uint32_t fg_rb = fg & 0xff00ffu;
    const uint32_t fg_g = fg & 0xff00u;
    const uint8_t *base = slab + g->alpha_off;
    for (int y = y0; y < y1; y++) {
        uint32_t *line = dst + (size_t)(top + y) * (size_t)stride + left;
        const uint8_t *alpha = base + (size_t)y * (size_t)gw;
        for (int x = x0; x < x1; x++) {
            unsigned a = alpha[x];
            if (!a)
                continue;
            if (a == 255) {
                line[x] = fg;
            } else {
                uint32_t bg = line[x];
                unsigned b = 255u - a;
                line[x] = ((((fg_rb * a + (bg & 0xff00ffu) * b) >> 8) & 0xff00ffu) |
                           (((fg_g * a + (bg & 0xff00u) * b) >> 8) & 0xff00u));
            }
        }
    }
}

static void paint_psf_glyph(const struct mc_font *f, int glyph_idx, unsigned style, uint32_t fg,
                            uint32_t *dst, int stride, int width)
{
    const struct psf *p = &f->psf;
    const uint8_t *bm = p->bitmaps + (size_t)glyph_idx * p->charsize;
    int bw = (int)p->w, bh = (int)p->h, rb = (int)p->row_bytes, sc = f->scale;
    bool bold = (style & 1) != 0, italic = (style & 2) != 0;
    for (int by = 0; by < bh; by++) {
        const uint8_t *row = bm + (size_t)by * (size_t)rb;
        int slant = italic ? (bh / 2 - by) / 6 : 0;
        for (int bx = 0; bx < bw; bx++) {
            bool on = (row[bx >> 3] & (0x80u >> (bx & 7))) != 0;
            if (!on && bold && bx > 0)
                on = (row[(bx - 1) >> 3] & (0x80u >> ((bx - 1) & 7))) != 0;
            if (!on)
                continue;
            int sx = (bx + slant) * sc;
            if (sx < 0 || sx + sc > width)
                continue;
            for (int sy = 0; sy < sc; sy++) {
                uint32_t *line = dst + (size_t)(by * sc + sy) * (size_t)stride + sx;
                for (int k = 0; k < sc; k++)
                    line[k] = fg;
            }
        }
    }
}

static void paint_ft_glyph(struct mc_font *f, uint32_t ch, unsigned style, bool combining,
                           uint32_t fg, uint32_t *dst, int stride, int width)
{
    struct glyph *g = lookup(f, ch, style);
    if (!g)
        return;
    int ox = combining && g->left < 0 ? f->w : 0;
    blit_glyph(g, f->glyph_slab, ox, f->baseline, fg, dst, stride, width, f->h);
}

static void paint(struct mc_font *f, const struct mc_cell *cell, uint32_t *dst, int stride,
                  int width)
{
    uint32_t fg = rgb(cell->reverse ? cell->bg : cell->fg);
    uint32_t bg = rgb(cell->reverse ? cell->fg : cell->bg);
    fill_box(dst, stride, width, f->h, bg, fg, cell->underline != 0);
    if (!cell->chars[0] || (cell->chars[0] == ' ' && !cell->chars[1]))
        return;
    unsigned style = (unsigned)cell->bold | ((unsigned)cell->italic << 1);
    int start = 0;
    if (f->has_psf && cell->width <= 1) {
        int gi = -1;
        if (cell->chars[1] && !cell->chars[2] && cell->chars[0] <= 0x10ffff &&
            cell->chars[1] <= 0x10ffff) {
            utf8proc_int32_t pair[2] = {(int32_t)cell->chars[0], (int32_t)cell->chars[1]};
            if (utf8proc_normalize_utf32(pair, 2, UTF8PROC_COMPOSE) == 1 && pair[0] >= 0) {
                gi = psf_lookup(&f->psf, (uint32_t)pair[0]);
                if (gi >= 0) {
                    paint_psf_glyph(f, gi, style, fg, dst, stride, width);
                    return;
                }
            }
        }
        gi = psf_lookup(&f->psf, cell->chars[0]);
        if (gi >= 0) {
            paint_psf_glyph(f, gi, style, fg, dst, stride, width);
            start = 1;
        }
    }
    for (int i = start; i < 6 && cell->chars[i]; i++) {
        if (cell->chars[i] == ' ')
            continue;
        paint_ft_glyph(f, cell->chars[i], style, i > 0, fg, dst, stride, width);
    }
}

MC_INLINE bool cell_nonblank(const struct mc_cell *c)
{
    return c->width > 0 && c->chars[0] != 0 && !(c->chars[0] == ' ' && !c->chars[1]);
}

MC_INLINE bool cell_default_blank(const struct mc_cell *c)
{
    return c->width == 1 && (!c->chars[0] || (c->chars[0] == ' ' && !c->chars[1])) &&
           !c->underline &&
           (c->reverse ? (c->fg[0] == 17 && c->fg[1] == 17 && c->fg[2] == 17)
                       : (c->bg[0] == 17 && c->bg[1] == 17 && c->bg[2] == 17));
}

MC_INLINE bool same_run_style(const struct mc_cell *a, const struct mc_cell *b)
{
    return a->bold == b->bold && a->italic == b->italic && a->reverse == b->reverse &&
           a->underline == b->underline && !memcmp(a->fg, b->fg, 3) && !memcmp(a->bg, b->bg, 3);
}

static inline bool cell_in_face(const struct face_info *fi, const struct mc_cell *c)
{
    if (c->width != 1 || !c->chars[0] || c->chars[0] == ' ')
        return false;
    uint32_t ch = c->chars[0];
    if (ch >= 0x20 && ch < 0x80) {
        if (!fi->ascii_gid[ch - 0x20])
            return false;
    } else if (!FT_Get_Char_Index(fi->ft, ch)) {
        return false;
    }
    for (int i = 1; i < 6 && c->chars[i]; i++)
        if (!FT_Get_Char_Index(fi->ft, c->chars[i]))
            return false;
    return true;
}

MC_INLINE bool is_complex_script(uint32_t ch)
{
    if (ch < 0x0590u)
        return false;
    /* General symbols, box drawing, block elements, geometric shapes, and
     * Braille (U+2000..U+2BFF excluding ZWJ/ZWNJ and combining symbol marks)
     * are standalone cells without complex script shaping. */
    if (ch >= 0x2000u && ch <= 0x2bffu)
        return ch == 0x200cu || ch == 0x200du || (ch >= 0x20d0u && ch <= 0x20ffu);
    return true;
}

MC_INLINE bool cell_may_shape(const struct mc_font *f, const struct mc_cell *c)
{
    if (c->width != 1 || !c->chars[0] || c->chars[0] == ' ')
        return false;
    if (c->chars[1])
        return true;
    uint32_t ch = c->chars[0];
    if (is_solid_block(ch))
        return false;
    if (ch < 256u)
        return (f->any_gsub_latin1[ch >> 6] & (1ULL << (ch & 63))) != 0;
    return f->any_gsub_above255 || is_complex_script(ch);
}

static bool run_needs_shaping(const struct face_info *fi, const struct mc_cell *cells, int len)
{
    for (int k = 0; k < len; k++) {
        if (cells[k].chars[1])
            return true;
        uint32_t ch = cells[k].chars[0];
        if (ch < 256) {
            if (fi->gsub_latin1[ch >> 6] & (1ULL << (ch & 63)))
                return true;
        } else if (fi->gsub_above255 || is_complex_script(ch)) {
            return true;
        }
    }
    return false;
}

#ifdef __GNUC__
__attribute__((noinline))
#endif
static void paint_shaped_run(struct mc_font *f, const struct mc_cell *cells, int len, unsigned s,
                             int fid, uint32_t *dst, int stride)
{
    uint32_t fg = rgb(cells[0].reverse ? cells[0].bg : cells[0].fg);
    uint32_t bg = rgb(cells[0].reverse ? cells[0].fg : cells[0].bg);
    int run_w = len * f->w;
    fill_box(dst, stride, run_w, f->h, bg, fg, cells[0].underline != 0);

    if (!f->hb_buf) {
        f->hb_buf = hb_buffer_create();
        if (!f->hb_buf)
            return;
    }
    hb_buffer_reset(f->hb_buf);
    hb_buffer_set_content_type(f->hb_buf, HB_BUFFER_CONTENT_TYPE_UNICODE);
    hb_buffer_set_direction(f->hb_buf, HB_DIRECTION_LTR);
    for (int k = 0; k < len; k++)
        for (int j = 0; j < 6 && cells[k].chars[j]; j++)
            hb_buffer_add(f->hb_buf, cells[k].chars[j], (unsigned)k);
    hb_buffer_guess_segment_properties(f->hb_buf);

    static const hb_feature_t features[] = {
        {HB_TAG('c', 'a', 'l', 't'), 1, 0, (unsigned)-1},
        {HB_TAG('l', 'i', 'g', 'a'), 1, 0, (unsigned)-1},
        {HB_TAG('c', 'l', 'i', 'g'), 1, 0, (unsigned)-1},
        {HB_TAG('k', 'e', 'r', 'n'), 0, 0, (unsigned)-1},
    };
    hb_shape(f->faces[fid].hb, f->hb_buf, features, (unsigned)(sizeof features / sizeof *features));

    unsigned nglyphs = 0;
    const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(f->hb_buf, &nglyphs);
    const hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(f->hb_buf, &nglyphs);
    unsigned synth = f->styles[s].synth;
    int pen_x = 0;
    for (unsigned i = 0; i < nglyphs; i++) {
        if (info[i].cluster >= (unsigned)len)
            continue;
        if (i == 0 || info[i].cluster != info[i - 1].cluster)
            pen_x = (int)info[i].cluster * f->w;
        struct glyph *g = render_glyph(f, fid, info[i].codepoint, synth, NULL);
        int ox = pen_x + ((pos[i].x_offset + 32) >> 6);
        int oy = f->baseline - ((pos[i].y_offset + 32) >> 6);
        blit_glyph(g, f->glyph_slab, ox, oy, fg, dst, stride, run_w, f->h);
        pen_x += (pos[i].x_advance + 32) >> 6;
    }
}

static bool ensure_band(struct mc_font *f, size_t pixels)
{
    if (f->band_cap >= pixels)
        return true;
    uint32_t *buf = malloc(pixels * sizeof *buf);
    if (!buf)
        return false;
    free(f->band);
    f->band = buf;
    f->band_cap = pixels;
    return true;
}

static bool ensure_bg_line(struct mc_font *f, size_t fb_stride, uint32_t width, uint32_t margin_bg)
{
    if (f->bg_line && f->bg_line_stride == fb_stride && f->bg_line_width == width)
        return true;
    uint32_t *line = malloc(fb_stride * sizeof *line);
    if (!line)
        return false;
    for (size_t x = 0; x < width; x++)
        line[x] = margin_bg;
    for (size_t x = width; x < fb_stride; x++)
        line[x] = 0;
    free(f->bg_line);
    f->bg_line = line;
    f->bg_line_stride = fb_stride;
    f->bg_line_width = width;
    return true;
}

MC_INLINE bool cell_eq(const struct mc_cell *a, const struct mc_cell *b)
{
#if defined(__GNUC__) || defined(__clang__)
    mc_v4u32 d = (*(const mc_v4u32 *)a ^ *(const mc_v4u32 *)b) |
                 (*((const mc_v4u32 *)a + 1) ^ *((const mc_v4u32 *)b + 1));
    return (d[0] | d[1] | d[2] | d[3]) == 0;
#else
    uint64_t x[4], y[4];
    memcpy(x, a, 32);
    memcpy(y, b, 32);
    return ((x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2]) | (x[3] ^ y[3])) == 0;
#endif
}

MC_INLINE void cell_copy(struct mc_cell *dst, const struct mc_cell *src)
{
#if defined(__GNUC__) || defined(__clang__)
    mc_v4u32 v0 = *(const mc_v4u32 *)src;
    mc_v4u32 v1 = *((const mc_v4u32 *)src + 1);
    *(mc_v4u32 *)dst = v0;
    *((mc_v4u32 *)dst + 1) = v1;
#else
    *dst = *src;
#endif
}

MC_INLINE bool diff_row_fast(const struct mc_font *f, const struct mc_cell *restrict src,
                             struct mc_cell *restrict dst, int cols, int cur_col,
                             bool check_expand, uint8_t *restrict dirty, int *first_dirty,
                             int *last_dirty, bool *need_expand, bool *has_wide)
{
    bool any = false, expand = false, wide = false;
    int first = cols, last = -1;
    if (cur_col < 0) {
        for (int col = 0; col < cols; col++) {
            if (!cell_eq(&src[col], &dst[col])) {
                if (check_expand && (cell_may_shape(f, &dst[col]) || cell_may_shape(f, &src[col])))
                    expand = true;
                if (dst[col].width != 1 || src[col].width != 1)
                    wide = true;
                cell_copy(&dst[col], &src[col]);
                dirty[col] = 2;
                any = true;
                if (col < first)
                    first = col;
                last = col;
            } else {
                dirty[col] = 0;
            }
        }
    } else {
        for (int col = 0; col < cols; col++) {
            struct mc_cell c;
            cell_copy(&c, &src[col]);
            if (col == cur_col)
                c.reverse = !c.reverse;
            if (!cell_eq(&c, &dst[col])) {
                if (check_expand && (cell_may_shape(f, &dst[col]) || cell_may_shape(f, &c)))
                    expand = true;
                if (dst[col].width != 1 || c.width != 1)
                    wide = true;
                cell_copy(&dst[col], &c);
                dirty[col] = 2;
                any = true;
                if (col < first)
                    first = col;
                last = col;
            } else {
                dirty[col] = 0;
            }
        }
    }
    *first_dirty = first;
    *last_dirty = last;
    *need_expand = expand;
    *has_wide = wide;
    return any;
}

MC_INLINE void fill_u32_run(uint32_t *restrict dst, int n, uint32_t color)
{
    for (int x = 0; x < n; x++)
        dst[x] = color;
}

static MC_HOT bool render_rows_hot(struct mc_font *f, const struct mc_frame *frame,
                                   struct mc_frame *cache, uint32_t *pixels, uint32_t width,
                                   size_t fb_stride, size_t grid_w, bool fresh)
{
    const int cols = frame->cols;
    const int rows = frame->rows;
    const int fw = f->w;
    const int fh = f->h;
    const int half_h = fh / 2;
    const size_t row_bytes = (size_t)cols * sizeof(struct mc_cell);
    const bool check_expand = !f->has_psf;

    if (!fresh && !f->has_psf && f->loaded > 0 && f->faces[0].hb_state == 0)
        ensure_harfbuzz(f, 0);

    for (int row = 0; row < rows; row++) {
        int base = row * cols;
        bool cur_row = frame->cursor && row == frame->cursor_row;
        bool old_cur_row = !fresh && cache->cursor && row == cache->cursor_row;
        const struct mc_cell *src = frame->cells + base;
        struct mc_cell *dst = cache->cells + base;
        if (!fresh && !cur_row && !old_cur_row && memcmp(src, dst, row_bytes) == 0)
            continue;

        uint8_t dirty[MC_MAX_COLS];
        bool any = false, need_expand = false, has_wide = false;
        int first_dirty = cols, last_dirty = -1;
        if (fresh) {
            memcpy(dst, src, row_bytes);
            if (cur_row && frame->cursor_col >= 0 && frame->cursor_col < cols)
                dst[frame->cursor_col].reverse = !dst[frame->cursor_col].reverse;
            memset(dirty, 2, (size_t)cols);
            any = true;
            first_dirty = 0;
            last_dirty = cols - 1;
        } else {
            int cur_col = cur_row ? frame->cursor_col : -1;
            any = diff_row_fast(f, src, dst, cols, cur_col, check_expand, dirty, &first_dirty,
                                &last_dirty, &need_expand, &has_wide);
        }
        if (!any)
            continue;
        /* Expand dirty spans only across neighboring cells that can actually
         * participate in GSUB/complex shaping so partial edits and cursor
         * motion cleanly break/reform ligatures without smearing unrelated
         * TUI/block/Braille cells across the row. */
        if (need_expand) {
            for (int col = first_dirty; col < cols - 1; col++) {
                if (!dirty[col] || dirty[col + 1])
                    continue;
                if (cell_may_shape(f, &dst[col + 1]) &&
                    (dirty[col] == 2 || same_run_style(&dst[col], &dst[col + 1]))) {
                    dirty[col + 1] = 1;
                    if (col + 1 > last_dirty)
                        last_dirty = col + 1;
                }
            }
            for (int col = last_dirty; col > 0; col--) {
                if (!dirty[col] || dirty[col - 1])
                    continue;
                if (cell_may_shape(f, &dst[col - 1]) &&
                    (dirty[col] == 2 || same_run_style(&dst[col], &dst[col - 1]))) {
                    dirty[col - 1] = 1;
                    if (col - 1 < first_dirty)
                        first_dirty = col - 1;
                }
            }
        }
        /* Keep wide-character cell pairs intact across partial updates. */
        if (has_wide) {
            for (int col = first_dirty; col <= last_dirty; col++) {
                if (!dirty[col])
                    continue;
                if (!dst[col].width && col > 0) {
                    dirty[col - 1] = 1;
                    if (col - 1 < first_dirty)
                        first_dirty = col - 1;
                }
                if (dst[col].width == 2 && col + 1 < cols) {
                    dirty[col + 1] = 1;
                    if (col + 1 > last_dirty)
                        last_dirty = col + 1;
                }
            }
        }

        /* Fast path: when every dirty cell on this row is a plain blank, U+2580
         * upper-half block, or U+2588 full block without underline, stream
         * directly from XMM registers in y-outer left-to-right order (zero
         * f->band traffic and zero L1d evictions). */
        if (!f->has_psf && !has_wide) {
            struct half_run runs[MC_MAX_COLS + 2];
            int nruns = 0;
            bool all_half = true;
            for (int c = first_dirty; c <= last_dirty; c++) {
                if (!dirty[c])
                    continue;
                const struct mc_cell *cell = &dst[c];
                if (cell->width != 1 || cell->underline) {
                    all_half = false;
                    break;
                }
                uint32_t top_c, bot_c;
                if (!cell_nonblank(cell)) {
                    uint32_t bg = rgb(cell->reverse ? cell->fg : cell->bg);
                    top_c = bg;
                    bot_c = bg;
                } else if (!cell->chars[1] && cell->chars[0] == 0x2580u) {
                    top_c = rgb(cell->reverse ? cell->bg : cell->fg);
                    bot_c = rgb(cell->reverse ? cell->fg : cell->bg);
                } else if (!cell->chars[1] && cell->chars[0] == 0x2588u) {
                    uint32_t fg = rgb(cell->reverse ? cell->bg : cell->fg);
                    top_c = fg;
                    bot_c = fg;
                } else {
                    all_half = false;
                    break;
                }
                uint32_t x0 = (uint32_t)((size_t)c * (size_t)fw);
                if (nruns > 0 && runs[nruns - 1].x0 + runs[nruns - 1].px == x0 &&
                    runs[nruns - 1].top == top_c && runs[nruns - 1].bot == bot_c) {
                    runs[nruns - 1].px += (uint32_t)fw;
                } else {
                    runs[nruns++] = (struct half_run){
                        .x0 = x0,
                        .px = (uint32_t)fw,
                        .top = top_c,
                        .bot = bot_c,
                    };
                }
            }
            if (all_half) {
                if (grid_w < fb_stride &&
                    (fresh || (first_dirty == 0 && last_dirty == cols - 1))) {
                    bool full_span = true;
                    if (!fresh) {
                        for (int c = 0; c < cols; c++) {
                            if (!dirty[c]) {
                                full_span = false;
                                break;
                            }
                        }
                    }
                    if (full_span) {
                        if (grid_w < (size_t)width) {
                            uint32_t mx = (uint32_t)grid_w;
                            uint32_t mpx = (uint32_t)((size_t)width - grid_w);
                            if (nruns > 0 && runs[nruns - 1].x0 + runs[nruns - 1].px == mx &&
                                runs[nruns - 1].top == 0x111111u &&
                                runs[nruns - 1].bot == 0x111111u) {
                                runs[nruns - 1].px += mpx;
                            } else {
                                runs[nruns++] = (struct half_run){
                                    .x0 = mx,
                                    .px = mpx,
                                    .top = 0x111111u,
                                    .bot = 0x111111u,
                                };
                            }
                        }
                        if ((size_t)width < fb_stride) {
                            runs[nruns++] = (struct half_run){
                                .x0 = width,
                                .px = (uint32_t)(fb_stride - (size_t)width),
                                .top = 0,
                                .bot = 0,
                            };
                        }
                    }
                }
                if (nruns) {
                    size_t row_y = (size_t)row * (size_t)fh;
                    paint_half_runs_to_fb(pixels + row_y * fb_stride, fb_stride, runs, nruns, fh);
                }
                continue;
            }
        }

        /* Collect all dirty spans for this row so we render them into the
         * L2-resident row band and then stream scanline-by-scanline (y-outer,
         * span-inner) left-to-right into WC PCIe VRAM. */
        struct row_span spans[MC_MAX_COLS];
        uint16_t span_c0[MC_MAX_COLS], span_aend[MC_MAX_COLS];
        int nspans = 0;
        size_t packed_px = 0;
        int col = first_dirty;
        while (col <= last_dirty) {
            if (!dirty[col]) {
                col++;
                continue;
            }
            int c0 = col;
            while (col <= last_dirty && dirty[col])
                col++;
            int c1 = col;

            int active_end = c1;
            while (active_end > c0 && cell_default_blank(&dst[active_end - 1]))
                active_end--;

            size_t x0 = (size_t)c0 * (size_t)fw;
            size_t active_px = (size_t)(active_end - c0) * (size_t)fw;
            size_t span_end_px = (c0 == 0 && c1 == cols)                     ? fb_stride
                                 : (c1 == cols && grid_w < fb_stride && fresh) ? fb_stride
                                                                               : (size_t)c1 * (size_t)fw;
            size_t tail_px = span_end_px > x0 + active_px ? span_end_px - (x0 + active_px) : 0;

            spans[nspans] = (struct row_span){
                .x0 = (uint32_t)x0,
                .band_x = (uint32_t)packed_px,
                .active_px = (uint32_t)active_px,
                .tail_px = (uint32_t)tail_px,
            };
            span_c0[nspans] = (uint16_t)c0;
            span_aend[nspans] = (uint16_t)active_end;
            packed_px += active_px;
            nspans++;
        }

        if (packed_px) {
            if (!ensure_band(f, packed_px * (size_t)fh))
                return false;
            int stride = (int)packed_px;
            for (int si = 0; si < nspans; si++) {
                int c0 = span_c0[si], active_end = span_aend[si];
                if (active_end <= c0)
                    continue;
                uint32_t *out = f->band + spans[si].band_x;
                for (int c = c0; c < active_end;) {
                    /* Coalesce runs of identical blank cells into a single fill_box. */
                    if (dst[c].width == 1 && !cell_nonblank(&dst[c])) {
                        int b1 = c + 1;
                        while (b1 < active_end && dst[b1].width == 1 && !cell_nonblank(&dst[b1]) &&
                               same_run_style(&dst[c], &dst[b1]))
                            b1++;
                        uint32_t fg = rgb(dst[c].reverse ? dst[c].bg : dst[c].fg);
                        uint32_t bg = rgb(dst[c].reverse ? dst[c].fg : dst[c].bg);
                        int run_w = (b1 - c) * fw;
                        uint32_t *base_out = out + (size_t)(c - c0) * (size_t)fw;
                        if (!dst[c].underline) {
                            for (int y = 0; y < fh; y++)
                                fill_u32_run(base_out + (size_t)y * (size_t)stride, run_w, bg);
                        } else {
                            fill_box(base_out, stride, run_w, fh, bg, fg, true);
                        }
                        c = b1;
                        continue;
                    }
                    /* Direct pixel-exact rendering for solid Unicode Block Elements
                     * (U+2580..U+2590, U+2594..U+259F): zero double-fill, zero cmap
                     * lookup, zero alpha-blending, and seamless tiling at all sizes. */
                    if (!f->has_psf && dst[c].width == 1 && !dst[c].chars[1] &&
                        is_solid_block(dst[c].chars[0])) {
                        uint32_t ch = dst[c].chars[0];
                        int b1 = c + 1;
                        while (b1 < active_end && dst[b1].width == 1 && !dst[b1].chars[1] &&
                               dst[b1].chars[0] == ch && same_run_style(&dst[c], &dst[b1]))
                            b1++;
                        uint32_t fg = rgb(dst[c].reverse ? dst[c].bg : dst[c].fg);
                        uint32_t bg = rgb(dst[c].reverse ? dst[c].fg : dst[c].bg);
                        uint32_t *base_out = out + (size_t)(c - c0) * (size_t)fw;
                        if (ch == 0x2580u && !dst[c].underline) {
                            int run_w = (b1 - c) * fw;
                            for (int y = 0; y < half_h; y++)
                                fill_u32_run(base_out + (size_t)y * (size_t)stride, run_w, fg);
                            for (int y = half_h; y < fh; y++)
                                fill_u32_run(base_out + (size_t)y * (size_t)stride, run_w, bg);
                        } else {
                            paint_block_span(ch, fg, bg, dst[c].underline != 0, base_out, stride,
                                             fw, b1 - c, fh);
                        }
                        c = b1;
                        continue;
                    }
                    if (!f->has_psf && c + 1 < active_end && dst[c].width == 1 &&
                        cell_nonblank(&dst[c]) && same_run_style(&dst[c], &dst[c + 1])) {
                        unsigned s = (unsigned)dst[c].bold | ((unsigned)dst[c].italic << 1);
                        int fid = ensure_style_face(f, s);
                        ensure_harfbuzz(f, fid);
                        struct face_info *fi = &f->faces[fid];
                        if (fi->hb_state == 2 && cell_may_shape(f, &dst[c]) &&
                            cell_in_face(fi, &dst[c])) {
                            int r1 = c + 1;
                            while (r1 < active_end && same_run_style(&dst[c], &dst[r1]) &&
                                   !(!dst[r1].chars[1] && is_solid_block(dst[r1].chars[0])) &&
                                   cell_in_face(fi, &dst[r1]))
                                r1++;
                            if (r1 - c >= 2) {
                                if (run_needs_shaping(fi, dst + c, r1 - c)) {
                                    paint_shaped_run(f, dst + c, r1 - c, s, fid,
                                                     out + (size_t)(c - c0) * (size_t)fw, stride);
                                } else {
                                    for (int k = c; k < r1; k++)
                                        paint(f, &dst[k], out + (size_t)(k - c0) * (size_t)fw,
                                              stride, fw);
                                }
                                c = r1;
                                continue;
                            }
                        }
                    }
                    if (!dst[c].width && c > c0 && dst[c - 1].width == 2) {
                        c++;
                        continue;
                    }
                    int span = dst[c].width == 2 && c + 1 < cols ? 2 : 1;
                    if (c + span > active_end)
                        span = active_end - c;
                    struct mc_cell cell = dst[c];
                    if (!cell.width)
                        memset(cell.chars, 0, sizeof cell.chars);
                    paint(f, &cell, out + (size_t)(c - c0) * (size_t)fw, stride, span * fw);
                    c++;
                }
            }
        }

        if (nspans) {
            size_t row_y = (size_t)row * (size_t)fh;
            blit_row_spans_to_fb(pixels + row_y * fb_stride, fb_stride, f->band, packed_px,
                                 f->bg_line, spans, nspans, fh);
        }
    }
    return true;
}

bool mc_pixels(struct mc_font *f, const struct mc_frame *frame, struct mc_frame *cache,
               uint32_t *pixels, uint32_t width, uint32_t height, uint32_t pitch, uint64_t size)
{
    if (!f || !pixels || !frame->cells || !mc_surface_valid(width, height, pitch, size) ||
        frame->cols < 1 || frame->rows < 1 || frame->cols > MC_MAX_COLS ||
        frame->rows > MC_MAX_ROWS || frame->cols * f->w > (int)width ||
        frame->rows * f->h > (int)height)
        return false;
    size_t fb_stride = pitch / 4;
    const uint32_t margin_bg = 0x111111u;
    if (!ensure_bg_line(f, fb_stride, width, margin_bg))
        return false;
    bool fresh = cache->rows != frame->rows || cache->cols != frame->cols || !cache->cells;
    if (!mc_cache(cache, frame))
        return false;
#ifdef MADV_HUGEPAGE
    if (fresh && size >= 2u * 1024 * 1024) {
        uintptr_t p = (uintptr_t)pixels;
        uintptr_t aligned = (p + 4095u) & ~(uintptr_t)4095u;
        uintptr_t end = (p + (uintptr_t)size) & ~(uintptr_t)4095u;
        if (end > aligned)
            (void)madvise((void *)aligned, (size_t)(end - aligned), MADV_HUGEPAGE);
    }
#endif

    size_t grid_w = (size_t)frame->cols * (size_t)f->w;
    size_t grid_h = (size_t)frame->rows * (size_t)f->h;

    if (!render_rows_hot(f, frame, cache, pixels, width, fb_stride, grid_w, fresh))
        return false;
    if (fresh && grid_h < height) {
        for (size_t y = grid_h; y < height; y++)
            memcpy(pixels + y * fb_stride, f->bg_line, pitch);
    }
    cache->cursor = frame->cursor;
    cache->cursor_row = frame->cursor_row;
    cache->cursor_col = frame->cursor_col;
    return true;
}
