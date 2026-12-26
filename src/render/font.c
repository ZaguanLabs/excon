#define _POSIX_C_SOURCE 200809L
#include "render.h"
#include "display/pattern.h"
#include <errno.h>
#include <fcntl.h>
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#include <hb-ft.h>
#include <hb-ot.h>
#include <hb.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utf8proc.h>
#include <zlib.h>

enum {
    GLYPHS = 4096,
    FACES = 28,
    PSF_MAX_FILE = 262144,
    PSF_MAX_RAW = 524288,
    PSF_MAX_GLYPHS = 4096,
    PSF_MAP_CAP = 16384,
    PSF_MAP_LIMIT = 8192
};

struct glyph {
    int face_id;
    uint32_t gid;
    unsigned synth;
    bool valid;
    int w, h, left, top;
    unsigned char *alpha;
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
    FcConfig *config;
    FcFontSet *set;
    FT_Face faces[FACES];
    hb_font_t *face_hb[FACES];
    int face_idx[FACES];
    int style_face[4];
    unsigned style_synth[4];
    hb_buffer_t *hb_buf;
    int loaded, pixels, ft_pixels, w, h, baseline, scale;
    bool has_psf, has_gsub;
    struct psf psf;
    struct glyph cache[GLYPHS];
    uint32_t *band;
    size_t band_cap;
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

static bool psf_parse(struct psf *p, const uint8_t *data, size_t len)
{
    *p = (struct psf){0};
    for (int i = 0; i < 256; i++)
        p->ascii[i] = -1;
    p->map = calloc(PSF_MAP_CAP, sizeof *p->map);
    if (!p->map)
        return false;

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
        size_t bytes = (size_t)glyphs * charsize;
        p->bitmaps = malloc(bytes);
        if (!p->bitmaps)
            goto fail;
        memcpy(p->bitmaps, data + 4, bytes);
        if (mode & 0x06) {
            size_t pos = 4 + bytes;
            uint32_t g = 0;
            bool in_seq = false;
            while (pos + 2 <= len && g < glyphs) {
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
            }
        } else {
            for (uint32_t g = 0; g < glyphs; g++)
                psf_map_insert(p, g, g);
        }
        return true;
    }

    if (len >= 32 && rd32le(data) == 0x864ab572u) {
        uint32_t ver = rd32le(data + 4);
        uint32_t hdr = rd32le(data + 8);
        uint32_t flags = rd32le(data + 12);
        uint32_t glyphs = rd32le(data + 16);
        uint32_t charsize = rd32le(data + 20);
        uint32_t h = rd32le(data + 24);
        uint32_t w = rd32le(data + 28);
        if (ver != 0 || hdr < 32 || hdr > len || !glyphs || glyphs > PSF_MAX_GLYPHS || w < 4 ||
            w > 32 || h < 6 || h > 64)
            goto fail;
        uint32_t row_bytes = (w + 7u) / 8u;
        if (charsize < row_bytes * h || charsize > 4096 ||
            (uint64_t)hdr + (uint64_t)glyphs * charsize > len)
            goto fail;
        p->glyphs = glyphs;
        p->w = w;
        p->h = h;
        p->row_bytes = row_bytes;
        p->charsize = charsize;
        size_t bytes = (size_t)glyphs * charsize;
        p->bitmaps = malloc(bytes);
        if (!p->bitmaps)
            goto fail;
        memcpy(p->bitmaps, data + hdr, bytes);
        if (flags & 0x01) {
            size_t pos = hdr + bytes;
            uint32_t g = 0;
            bool in_seq = false;
            while (pos < len && g < glyphs) {
                uint8_t b = data[pos];
                if (b == 0xff) {
                    pos++;
                    g++;
                    in_seq = false;
                } else if (b == 0xfe) {
                    pos++;
                    in_seq = true;
                } else {
                    utf8proc_int32_t cp = 0;
                    utf8proc_ssize_t n =
                        utf8proc_iterate(data + pos, (utf8proc_ssize_t)(len - pos), &cp);
                    if (n <= 0 || cp < 0)
                        goto fail;
                    if (!in_seq)
                        psf_map_insert(p, (uint32_t)cp, g);
                    pos += (size_t)n;
                }
            }
        } else {
            for (uint32_t g = 0; g < glyphs; g++)
                psf_map_insert(p, g, g);
        }
        return true;
    }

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
    bool ok;
    if (raw_len >= 2 && raw[0] == 0x1f && raw[1] == 0x8b) {
        uint8_t *unpacked = NULL;
        size_t unpacked_len = 0;
        ok = inflate_bounded(raw, raw_len, &unpacked, &unpacked_len) &&
             psf_parse(p, unpacked, unpacked_len);
        free(unpacked);
    } else {
        ok = psf_parse(p, raw, raw_len);
    }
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
    for (size_t d = 0; d < sizeof dirs / sizeof *dirs; d++) {
        if (has_psf_ext(spec)) {
            int n = snprintf(out, PATH_MAX, "%s/%s", dirs[d], spec);
            if (n > 0 && (size_t)n < PATH_MAX && access(out, R_OK) == 0)
                return true;
            continue;
        }
        for (size_t e = 0; e < sizeof exts / sizeof *exts; e++) {
            int n = snprintf(out, PATH_MAX, "%s/%s%s", dirs[d], spec, exts[e]);
            if (n > 0 && (size_t)n < PATH_MAX && access(out, R_OK) == 0)
                return true;
        }
    }
    return false;
}

void mc_font_free(struct mc_font *f)
{
    if (!f)
        return;
    for (int i = 0; i < GLYPHS; i++)
        free(f->cache[i].alpha);
    if (f->hb_buf)
        hb_buffer_destroy(f->hb_buf);
    for (int i = 0; i < f->loaded; i++) {
        if (f->face_hb[i])
            hb_font_destroy(f->face_hb[i]);
        FT_Done_Face(f->faces[i]);
    }
    if (f->set)
        FcFontSetDestroy(f->set);
    if (f->config)
        FcConfigDestroy(f->config);
    if (f->lib)
        FT_Done_FreeType(f->lib);
    psf_free(&f->psf);
    if (f->band)
        explicit_bzero(f->band, f->band_cap * sizeof *f->band);
    free(f->band);
    free(f);
}

static bool already_loaded(const struct mc_font *f, int pattern_index)
{
    for (int i = 0; i < f->loaded; i++)
        if (f->face_idx[i] == pattern_index)
            return true;
    return false;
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

static FT_Face open_pattern(struct mc_font *f, int pattern_index)
{
    FcPattern *font = f->set->fonts[pattern_index];
    FcChar8 *file;
    int idx = 0;
    if (FcPatternGetString(font, FC_FILE, 0, &file) != FcResultMatch)
        return NULL;
    FcPatternGetInteger(font, FC_INDEX, 0, &idx);
    return open_ft_file(f, (const char *)file, idx);
}

static bool load_primary(struct mc_font *f)
{
    for (int i = 0; i < f->set->nfont; i++) {
        FT_Face face = open_pattern(f, i);
        if (!face)
            continue;
        f->faces[0] = face;
        f->face_idx[0] = i;
        f->loaded = 1;
        return true;
    }
    return false;
}

static void load_style_faces(struct mc_font *f)
{
    for (int s = 0; s < 4; s++) {
        f->style_face[s] = 0;
        f->style_synth[s] = (unsigned)s;
    }
    FcPattern *base = f->set->fonts[f->face_idx[0]];
    FcChar8 *base_family = NULL, *base_file = NULL;
    int base_idx = 0;
    if (FcPatternGetString(base, FC_FAMILY, 0, &base_family) != FcResultMatch ||
        FcPatternGetString(base, FC_FILE, 0, &base_file) != FcResultMatch)
        return;
    FcPatternGetInteger(base, FC_INDEX, 0, &base_idx);

    for (int s = 1; s < 4 && f->loaded < FACES; s++) {
        FcPattern *pat = FcPatternCreate();
        if (!pat)
            continue;
        FcPatternAddString(pat, FC_FAMILY, base_family);
        FcPatternAddInteger(pat, FC_SPACING, FC_MONO);
        FcPatternAddInteger(pat, FC_WEIGHT, (s & 1) ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
        FcPatternAddInteger(pat, FC_SLANT, (s & 2) ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
        FcConfigSubstitute(f->config, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        FcResult res;
        FcPattern *match = FcFontMatch(f->config, pat, &res);
        FcPatternDestroy(pat);
        if (!match)
            continue;
        FcChar8 *mfam = NULL, *mfile = NULL;
        int midx = 0, mweight = FC_WEIGHT_REGULAR, mslant = FC_SLANT_ROMAN;
        bool same_fam = FcPatternGetString(match, FC_FAMILY, 0, &mfam) == FcResultMatch &&
                        !strcasecmp((const char *)mfam, (const char *)base_family);
        bool have_file = FcPatternGetString(match, FC_FILE, 0, &mfile) == FcResultMatch;
        FcPatternGetInteger(match, FC_INDEX, 0, &midx);
        FcPatternGetInteger(match, FC_WEIGHT, 0, &mweight);
        FcPatternGetInteger(match, FC_SLANT, 0, &mslant);
        if (same_fam && have_file &&
            (strcmp((const char *)mfile, (const char *)base_file) != 0 || midx != base_idx)) {
            FT_Face face = open_ft_file(f, (const char *)mfile, midx);
            if (face) {
                int fid = f->loaded++;
                f->faces[fid] = face;
                f->face_idx[fid] = -1;
                f->style_face[s] = fid;
                unsigned synth = 0;
                if ((s & 1) && mweight < FC_WEIGHT_SEMIBOLD)
                    synth |= 1u;
                if ((s & 2) && mslant == FC_SLANT_ROMAN)
                    synth |= 2u;
                f->style_synth[s] = synth;
            }
        }
        FcPatternDestroy(match);
    }
}

static void init_harfbuzz(struct mc_font *f)
{
    bool any_gsub = false;
    for (int s = 0; s < 4; s++) {
        int fid = f->style_face[s];
        if (fid < 0 || fid >= f->loaded || f->face_hb[fid])
            continue;
        hb_font_t *hf = hb_ft_font_create_referenced(f->faces[fid]);
        if (!hf)
            continue;
        if (hb_ot_layout_has_substitution(hb_font_get_face(hf))) {
            hb_ft_font_set_load_flags(hf, FT_LOAD_NO_BITMAP);
            f->face_hb[fid] = hf;
            any_gsub = true;
        } else {
            hb_font_destroy(hf);
        }
    }
    if (any_gsub) {
        f->hb_buf = hb_buffer_create();
        f->has_gsub = f->hb_buf != NULL;
    }
}

static bool init_freetype(struct mc_font *f, const char *family, int ft_pixels)
{
    f->ft_pixels = ft_pixels < 8 ? 8 : ft_pixels > 48 ? 48 : ft_pixels;
    if (FT_Init_FreeType(&f->lib) || !(f->config = FcInitLoadConfigAndFonts()))
        return false;
    FcPattern *pat = FcPatternCreate();
    if (!pat)
        return false;
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)family);
    FcPatternAddInteger(pat, FC_SPACING, FC_MONO);
    FcConfigSubstitute(f->config, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult result;
    f->set = FcFontSort(f->config, pat, FcTrue, NULL, &result);
    FcPatternDestroy(pat);
    return f->set && load_primary(f);
}

static int load_fallback(struct mc_font *f, uint32_t ch, FT_UInt *out_gid)
{
    if (!f->set || f->loaded >= FACES)
        return -1;
    for (int i = 0; i < f->set->nfont; i++) {
        if (already_loaded(f, i))
            continue;
        FcCharSet *cs = NULL;
        if (FcPatternGetCharSet(f->set->fonts[i], FC_CHARSET, 0, &cs) == FcResultMatch && cs &&
            !FcCharSetHasChar(cs, ch))
            continue;
        FT_Face face = open_pattern(f, i);
        if (!face)
            continue;
        FT_UInt index = FT_Get_Char_Index(face, ch);
        if (!index) {
            FT_Done_Face(face);
            continue;
        }
        int fid = f->loaded++;
        f->faces[fid] = face;
        f->face_idx[fid] = i;
        *out_gid = index;
        return fid;
    }
    return -1;
}

struct mc_font *mc_font_open(const char *family, int pixels)
{
    if (!family || !*family || pixels < 8 || pixels > 48)
        return NULL;
    static bool cleanup_registered;
    if (!cleanup_registered) {
        if (atexit(FcFini))
            return NULL;
        cleanup_registered = true;
    }
    struct mc_font *f = calloc(1, sizeof *f);
    if (!f)
        return NULL;
    f->pixels = pixels;
    for (int s = 0; s < 4; s++)
        f->style_synth[s] = (unsigned)s;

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
        /* Optional FreeType fallback for Unicode glyphs absent from the PSF table. */
        init_freetype(f, "monospace", (f->h * 4) / 5);
        return f;
    }
    if (explicit_psf)
        goto fail;

    if (!init_freetype(f, family, pixels))
        goto fail;
    load_style_faces(f);
    init_harfbuzz(f);
    FT_Face face = f->faces[0];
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

static struct glyph *render_glyph(struct mc_font *f, int face_id, FT_UInt gid, unsigned synth)
{
    if (face_id < 0 || face_id >= f->loaded)
        return NULL;
    size_t slot = (((size_t)gid * 2654435761u) ^ ((size_t)face_id * 2246822519u) ^
                   ((size_t)synth * 3266489917u)) &
                  (GLYPHS - 1);
    struct glyph *g = &f->cache[slot];
    if (g->valid && g->face_id == face_id && g->gid == gid && g->synth == synth)
        return g;
    FT_Face face = f->faces[face_id];
    if (FT_Load_Glyph(face, gid, FT_LOAD_NO_BITMAP)) {
        free(g->alpha);
        *g = (struct glyph){face_id, gid, synth, true, 0, 0, 0, 0, NULL};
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
    if (b->width > 256 || b->rows > 96 || b->pitch < (int)b->width ||
        b->pixel_mode != FT_PIXEL_MODE_GRAY || slot_ft->bitmap_left < -256 ||
        slot_ft->bitmap_left > 256 || slot_ft->bitmap_top < -256 || slot_ft->bitmap_top > 256)
        return NULL;
    size_t size = (size_t)b->width * b->rows;
    unsigned char *data = size ? malloc(size) : NULL;
    if (size && !data)
        return NULL;
    if (size)
        for (unsigned y = 0; y < b->rows; y++)
            memcpy(data + y * b->width, b->buffer + y * b->pitch, b->width);
    free(g->alpha);
    *g = (struct glyph){face_id,
                        gid,
                        synth,
                        true,
                        (int)b->width,
                        (int)b->rows,
                        slot_ft->bitmap_left,
                        slot_ft->bitmap_top,
                        data};
    return g;
}

static struct glyph *lookup(struct mc_font *f, uint32_t ch, unsigned style)
{
    if (!f->loaded)
        return NULL;
    unsigned s = style & 3u;
    int primary_fid = f->style_face[s];
    FT_UInt gid = FT_Get_Char_Index(f->faces[primary_fid], ch);
    if (gid)
        return render_glyph(f, primary_fid, gid, f->style_synth[s]);
    for (int i = 0; i < f->loaded; i++) {
        if (i == primary_fid)
            continue;
        gid = FT_Get_Char_Index(f->faces[i], ch);
        if (gid)
            return render_glyph(f, i, gid, s);
    }
    int fb = load_fallback(f, ch, &gid);
    if (fb >= 0)
        return render_glyph(f, fb, gid, s);
    gid = FT_Get_Char_Index(f->faces[primary_fid], 0xfffd);
    return render_glyph(f, primary_fid, gid, f->style_synth[s]);
}

static uint32_t rgb(const uint8_t *v)
{
    return ((uint32_t)v[0] << 16) | ((uint32_t)v[1] << 8) | v[2];
}

static uint32_t blend(uint32_t bg, uint32_t fg, unsigned a)
{
    const uint32_t mask = 0xff00ff;
    unsigned b = 255 - a;
    if (!a)
        return bg;
    if (!b)
        return fg;
    return ((((fg & mask) * a + (bg & mask) * b) >> 8) & mask) |
           ((((fg & 0xff00) * a + (bg & 0xff00) * b) >> 8) & 0xff00);
}

static void fill_box(uint32_t *dst, int stride, int width, int height, uint32_t bg, uint32_t fg,
                     bool underline)
{
    for (int y = 0; y < height; y++) {
        uint32_t fill = (underline && y == height - 2) ? fg : bg;
        uint32_t *line = dst + (size_t)y * (size_t)stride;
        for (int x = 0; x < width; x++)
            line[x] = fill;
    }
}

static void blit_glyph(const struct glyph *g, int origin_x, int origin_y, uint32_t fg,
                       uint32_t *dst, int stride, int width, int height)
{
    if (!g || !g->alpha || g->w <= 0 || g->h <= 0)
        return;
    int left = origin_x + g->left;
    int top = origin_y - g->top;
    for (int y = 0; y < g->h; y++) {
        int dy = top + y;
        if (dy < 0 || dy >= height)
            continue;
        uint32_t *line = dst + (size_t)dy * (size_t)stride;
        const unsigned char *alpha = g->alpha + (size_t)y * (size_t)g->w;
        for (int x = 0; x < g->w; x++) {
            unsigned a = alpha[x];
            if (!a)
                continue;
            int dx = left + x;
            if (dx < 0 || dx >= width)
                continue;
            line[dx] = a == 255 ? fg : blend(line[dx], fg, a);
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
    blit_glyph(g, ox, f->baseline, fg, dst, stride, width, f->h);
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

static bool cell_nonblank(const struct mc_cell *c)
{
    return c->width > 0 && c->chars[0] != 0 && !(c->chars[0] == ' ' && !c->chars[1]);
}

static bool same_run_style(const struct mc_cell *a, const struct mc_cell *b)
{
    return a->bold == b->bold && a->italic == b->italic && a->reverse == b->reverse &&
           a->underline == b->underline && !memcmp(a->fg, b->fg, 3) && !memcmp(a->bg, b->bg, 3);
}

static bool cell_shapeable(const struct mc_font *f, int fid, const struct mc_cell *c)
{
    if (!f->face_hb[fid] || c->width != 1 || !c->chars[0] || c->chars[0] == ' ')
        return false;
    FT_Face face = f->faces[fid];
    for (int i = 0; i < 6 && c->chars[i]; i++)
        if (!FT_Get_Char_Index(face, c->chars[i]))
            return false;
    return true;
}

static void paint_shaped_run(struct mc_font *f, const struct mc_cell *cells, int len, unsigned s,
                             int fid, uint32_t *dst, int stride)
{
    uint32_t fg = rgb(cells[0].reverse ? cells[0].bg : cells[0].fg);
    uint32_t bg = rgb(cells[0].reverse ? cells[0].fg : cells[0].bg);
    int run_w = len * f->w;
    fill_box(dst, stride, run_w, f->h, bg, fg, cells[0].underline != 0);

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
    hb_shape(f->face_hb[fid], f->hb_buf, features, (unsigned)(sizeof features / sizeof *features));

    unsigned nglyphs = 0;
    const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(f->hb_buf, &nglyphs);
    const hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(f->hb_buf, &nglyphs);
    unsigned synth = f->style_synth[s];
    int pen_x = 0;
    for (unsigned i = 0; i < nglyphs; i++) {
        if (info[i].cluster >= (unsigned)len)
            continue;
        if (i == 0 || info[i].cluster != info[i - 1].cluster)
            pen_x = (int)info[i].cluster * f->w;
        struct glyph *g = render_glyph(f, fid, info[i].codepoint, synth);
        int ox = pen_x + ((pos[i].x_offset + 32) >> 6);
        int oy = f->baseline - ((pos[i].y_offset + 32) >> 6);
        blit_glyph(g, ox, oy, fg, dst, stride, run_w, f->h);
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

bool mc_pixels(struct mc_font *f, const struct mc_frame *frame, struct mc_frame *cache,
               uint32_t *pixels, uint32_t width, uint32_t height, uint32_t pitch, uint64_t size)
{
    if (!f || !pixels || !frame->cells || !mc_surface_valid(width, height, pitch, size) ||
        frame->cols < 1 || frame->rows < 1 || frame->cols > MC_MAX_COLS ||
        frame->rows > MC_MAX_ROWS || frame->cols * f->w > (int)width ||
        frame->rows * f->h > (int)height)
        return false;
    size_t fb_stride = pitch / 4;
    size_t band_need = fb_stride * (size_t)f->h;
    if (!ensure_band(f, band_need))
        return false;
    bool fresh = cache->rows != frame->rows || cache->cols != frame->cols || !cache->cells;
    if (!mc_cache(cache, frame))
        return false;

    const uint32_t margin_bg = 0x111111u;
    size_t grid_w = (size_t)frame->cols * (size_t)f->w;
    size_t grid_h = (size_t)frame->rows * (size_t)f->h;
    size_t row_bytes = (size_t)frame->cols * sizeof(struct mc_cell);

    for (int row = 0; row < frame->rows; row++) {
        int base = row * frame->cols;
        if (!fresh && !(frame->cursor && row == frame->cursor_row) &&
            !(cache->cursor && row == cache->cursor_row) &&
            memcmp(frame->cells + base, cache->cells + base, row_bytes) == 0)
            continue;
        struct mc_cell row_cells[MC_MAX_COLS];
        bool dirty[MC_MAX_COLS];
        bool link[MC_MAX_COLS];
        bool any = false;
        for (int col = 0; col < frame->cols; col++) {
            struct mc_cell c = frame->cells[base + col];
            if (frame->cursor && row == frame->cursor_row && col == frame->cursor_col)
                c.reverse = !c.reverse;
            row_cells[col] = c;
            bool old_nb = !fresh && cell_nonblank(&cache->cells[base + col]);
            link[col] = old_nb || cell_nonblank(&c);
            if (fresh || memcmp(&c, cache->cells + base + col, sizeof c) != 0) {
                cache->cells[base + col] = c;
                dirty[col] = true;
                any = true;
            } else {
                dirty[col] = false;
            }
        }
        if (!any)
            continue;
        /* Expand dirty spans across contiguous non-blank tokens when GSUB
         * ligatures are active so partial edits/cursor motion cleanly break
         * and reform multi-cell ligatures without artifacts. */
        if (f->has_gsub && !fresh) {
            for (int col = 1; col < frame->cols; col++)
                if (dirty[col - 1] && link[col - 1] && link[col])
                    dirty[col] = true;
            for (int col = frame->cols - 2; col >= 0; col--)
                if (dirty[col + 1] && link[col + 1] && link[col])
                    dirty[col] = true;
        }
        /* Keep wide-character cell pairs intact across partial updates. */
        for (int col = 0; col < frame->cols; col++) {
            if (!dirty[col])
                continue;
            if (!row_cells[col].width && col > 0)
                dirty[col - 1] = true;
            if (row_cells[col].width == 2 && col + 1 < frame->cols)
                dirty[col + 1] = true;
        }
        /* Render each contiguous dirty span into cached RAM, then stream
         * write-only to the DRM framebuffer (zero uncached VRAM reads). */
        size_t row_y = (size_t)row * (size_t)f->h;
        int col = 0;
        while (col < frame->cols) {
            if (!dirty[col]) {
                col++;
                continue;
            }
            int c0 = col;
            while (col < frame->cols && dirty[col])
                col++;
            int c1 = col;
            bool full_row = (c0 == 0 && c1 == frame->cols);
            int stride = full_row ? (int)fb_stride : (c1 - c0) * f->w;
            for (int c = c0; c < c1;) {
                if (f->has_gsub) {
                    unsigned s = (unsigned)row_cells[c].bold | ((unsigned)row_cells[c].italic << 1);
                    int fid = f->style_face[s];
                    if (cell_shapeable(f, fid, &row_cells[c])) {
                        int r1 = c + 1;
                        while (r1 < c1 && same_run_style(&row_cells[c], &row_cells[r1]) &&
                               cell_shapeable(f, fid, &row_cells[r1]))
                            r1++;
                        if (r1 - c >= 2) {
                            paint_shaped_run(f, row_cells + c, r1 - c, s, fid,
                                             f->band + (size_t)(c - c0) * (size_t)f->w, stride);
                            c = r1;
                            continue;
                        }
                    }
                }
                if (!row_cells[c].width && c > c0 && row_cells[c - 1].width == 2) {
                    c++;
                    continue;
                }
                int span = row_cells[c].width == 2 && c + 1 < frame->cols ? 2 : 1;
                if (c + span > c1)
                    span = c1 - c;
                struct mc_cell cell = row_cells[c];
                if (!cell.width)
                    memset(cell.chars, 0, sizeof cell.chars);
                paint(f, &cell, f->band + (size_t)(c - c0) * (size_t)f->w, stride, span * f->w);
                c++;
            }
            if (full_row) {
                /* Fill right margin and zero pitch padding inside cached RAM so
                 * the entire row streams in one contiguous 64-byte-aligned memcpy. */
                if (grid_w < fb_stride) {
                    for (int y = 0; y < f->h; y++) {
                        uint32_t *line = f->band + (size_t)y * fb_stride;
                        for (size_t x = grid_w; x < width; x++)
                            line[x] = margin_bg;
                        for (size_t x = width; x < fb_stride; x++)
                            line[x] = 0;
                    }
                }
                memcpy(pixels + row_y * fb_stride, f->band, (size_t)f->h * pitch);
            } else {
                size_t x0 = (size_t)c0 * (size_t)f->w;
                size_t copy_bytes = (size_t)stride * sizeof(uint32_t);
                for (int y = 0; y < f->h; y++)
                    memcpy(pixels + (row_y + (size_t)y) * fb_stride + x0,
                           f->band + (size_t)y * (size_t)stride, copy_bytes);
            }
        }
    }
    if (fresh && grid_h < height) {
        /* Fill only the unused bottom margin instead of memset-ing the entire
         * 16 MiB framebuffer black (eliminates zoom flash and saves VRAM writes). */
        uint32_t *line = f->band;
        for (size_t x = 0; x < width; x++)
            line[x] = margin_bg;
        for (size_t x = width; x < fb_stride; x++)
            line[x] = 0;
        for (size_t y = grid_h; y < height; y++)
            memcpy(pixels + y * fb_stride, line, pitch);
    }
    cache->cursor = frame->cursor;
    cache->cursor_row = frame->cursor_row;
    cache->cursor_col = frame->cursor_col;
    return true;
}
