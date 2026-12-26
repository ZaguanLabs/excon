#include "pattern.h"

/* Bound the two scanout allocations even when the kernel pads each line. */
bool mc_surface_valid(uint32_t width, uint32_t height, uint32_t pitch, uint64_t bytes)
{
    return width >= 64 && height >= 64 && width <= 8192 && height <= 8192 &&
           pitch % sizeof(uint32_t) == 0 && pitch >= width * sizeof(uint32_t) &&
           (uint64_t)pitch * height <= bytes && bytes <= 128u * 1024 * 1024;
}

bool mc_pattern(uint32_t *pixels, uint32_t width, uint32_t height, uint32_t pitch, uint64_t bytes,
                bool flipped)
{
    if (!pixels || !mc_surface_valid(width, height, pitch, bytes))
        return false;
    static const uint32_t bars[] = {0xffffff, 0xffff00, 0x00ffff, 0x00ff00,
                                    0xff00ff, 0xff0000, 0x0000ff, 0x000000};
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t *line = pixels + y * (pitch / sizeof(*pixels));
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t color;
            if (x == 0 || y == 0 || x == width - 1 || y == height - 1)
                color = 0xffffff;
            else if (y < height / 2)
                color = bars[x * 8 / width];
            else if (y < height * 3 / 4)
                color = (x * 255 / (width - 1)) * 0x010101;
            else if (x < width / 4 || x >= 3 * width / 4)
                color = ((x ^ y) & 1) ? 0x000000 : 0xffffff;
            else
                color = flipped ? 0x00e4a4 : 0xff9800;
            line[x] = color;
        }
    }
    return true;
}
