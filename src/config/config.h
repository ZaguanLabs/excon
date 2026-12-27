#ifndef MC_CONFIG_H
#define MC_CONFIG_H
#include <stdbool.h>
struct mc_config {
    enum { MC_AUTO, MC_TEXT, MC_DRM } backend;
    char font[128], layout[32], variant[32], screensaver[256];
    int pixels, lines, mib, delay, rate, screensaver_timeout;
    char copy, paste;
    bool from_file, max_refresh;
};
bool mc_config_read(struct mc_config *cfg, bool defaults);
bool mc_config_parse(struct mc_config *cfg, const char *path);
bool mc_terminfo_ok(const char *name);
#endif
