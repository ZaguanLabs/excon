#include "check.h"
#include "display/pattern.h"

int main(void)
{
    enum { W = 128, H = 80, STRIDE = W + 5, PITCH = STRIDE * 4 };
    uint32_t pixels[H * STRIDE + 2];
    const uint64_t bytes = H * PITCH;
    memset(pixels, 0x5a, sizeof pixels);
    uint32_t *p = pixels + 1;
    CHECK(!mc_pattern(NULL, W, H, PITCH, bytes, false));
    CHECK(!mc_pattern(p, W, H, PITCH, bytes - 1, false));
    CHECK(!mc_surface_valid(W, H, PITCH - 1, bytes));
    CHECK(!mc_surface_valid(W, H, W * 4 - 4, bytes));
    CHECK(!mc_surface_valid(0, H, PITCH, bytes));
    CHECK(!mc_surface_valid(W, 0, PITCH, bytes));
    CHECK(!mc_surface_valid(UINT32_MAX, H, PITCH, bytes));
    CHECK(!mc_surface_valid(W, H, UINT32_MAX - 3, UINT64_MAX));
    CHECK(!mc_surface_valid(8192, 8192, 32768, 268435456));
    CHECK(mc_surface_valid(3840, 2160, 15360, 33177600));
    CHECK(mc_pattern(p, W, H, PITCH, bytes, false));
    CHECK(p[STRIDE + W * 5 / 8] == 0xff0000);
    CHECK(p[STRIDE * (H / 2) + 1] == 0x020202);
    CHECK(p[STRIDE * (H - 2) + W / 2] == 0xff9800);
    CHECK(mc_pattern(p, W, H, PITCH, bytes, true));
    CHECK(p[STRIDE * (H - 2) + W / 2] == 0x00e4a4);
    CHECK(pixels[0] == 0x5a5a5a5a && p[H * STRIDE] == 0x5a5a5a5a);
    for (int y = 0; y < H; ++y) {
        CHECK(p[y * STRIDE] == 0xffffff && p[y * STRIDE + W - 1] == 0xffffff);
        for (int x = W; x < STRIDE; ++x)
            CHECK(p[y * STRIDE + x] == 0x5a5a5a5a);
    }
    return 0;
}
