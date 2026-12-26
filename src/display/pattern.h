#ifndef MC_PATTERN_H
#define MC_PATTERN_H

#include <stdbool.h>
#include <stdint.h>

bool mc_surface_valid(uint32_t width, uint32_t height, uint32_t pitch, uint64_t bytes);
bool mc_pattern(uint32_t *pixels, uint32_t width, uint32_t height, uint32_t pitch, uint64_t bytes,
                bool flipped);

#endif
