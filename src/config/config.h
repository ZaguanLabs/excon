#ifndef MC_CONFIG_H
#define MC_CONFIG_H
#include <stdbool.h>
#include <stdint.h>
struct mc_config {
    enum { MC_AUTO, MC_TEXT, MC_DRM } backend;
    enum { MC_TAB_BAR_AUTO, MC_TAB_BAR_ALWAYS, MC_TAB_BAR_NEVER } tab_bar;
    char font[128], layout[32], variant[32], screensaver[256], lock_key[32];
    int pixels, lines, mib, delay, rate, screensaver_timeout, screensaver_lock_delay;
    unsigned lock_mods;
    uint32_t lock_sym;
    char copy, paste;
    bool from_file, max_refresh, screensaver_lock;
};
bool mc_config_read(struct mc_config *cfg, bool defaults);
bool mc_config_parse(struct mc_config *cfg, const char *path);
bool mc_terminfo_ok(const char *name);
#endif
