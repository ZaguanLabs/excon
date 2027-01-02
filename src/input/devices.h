#ifndef MC_DEVICES_H
#define MC_DEVICES_H
#include "keyboard.h"
#include "panel_keys.h"
#include "config/config.h"

enum mc_tab_action {
    MC_TAB_NEW = 1,
    MC_TAB_PREV,
    MC_TAB_NEXT,
    MC_TAB_GOTO,
    MC_TAB_CLOSE_REQ,
    MC_TAB_CLOSE_CONFIRM,
    MC_TAB_CLOSE_CANCEL,
    MC_TAB_BAR_CLICK,
};

typedef void (*mc_tab_fn)(void *ctx, enum mc_tab_action action, int arg);

struct mc_devices {
    struct mc_input *input;
    struct mc_panel_keys panel;
    mc_tab_fn on_tab;
    void *tab_ctx;
    double x, y, scroll, wake_motion;
    unsigned slot, code;
    int64_t repeat;
    int cell_w, cell_h, top_rows;
    bool pointer, screensaver, locked, lock_req, activity, woke, tabs_enabled, close_confirm;
};
bool mc_devices_read(struct mc_devices *d, struct mc_term *t, const struct mc_config *cfg, int rows,
                     int cols, int64_t now);
void mc_devices_sync(struct mc_devices *d);
bool mc_devices_stop(struct mc_devices *d);
#endif
