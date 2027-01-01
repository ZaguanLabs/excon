#ifndef MC_DEVICES_H
#define MC_DEVICES_H
#include "keyboard.h"
#include "panel_keys.h"
#include "config/config.h"

struct mc_devices {
    struct mc_input *input;
    struct mc_panel_keys panel;
    double x, y, scroll, wake_motion;
    unsigned slot, code;
    int64_t repeat;
    int cell_w, cell_h;
    bool pointer, screensaver, locked, lock_req, activity, woke;
};
bool mc_devices_read(struct mc_devices *d, struct mc_term *t, const struct mc_config *cfg, int rows,
                     int cols, int64_t now);
void mc_devices_sync(struct mc_devices *d);
bool mc_devices_stop(struct mc_devices *d);
#endif
