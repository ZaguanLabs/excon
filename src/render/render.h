#ifndef MC_RENDER_H
#define MC_RENDER_H
#include "term/terminal.h"

struct mc_font;
struct mc_font *mc_font_open(const char *family, int pixels);
void mc_font_free(struct mc_font *f);
int mc_font_width(const struct mc_font *f);
int mc_font_height(const struct mc_font *f);
bool mc_font_bitmap(const struct mc_font *f);
int mc_font_base_height(const struct mc_font *f);
bool mc_pixels(struct mc_font *font, const struct mc_frame *frame, struct mc_frame *cache,
               uint32_t *pixels, uint32_t width, uint32_t height, uint32_t pitch, uint64_t size);
bool mc_console(const struct mc_frame *frame, struct mc_frame *cache, mc_sink output, void *ctx);
bool mc_cache(struct mc_frame *cache, const struct mc_frame *frame);
#endif
