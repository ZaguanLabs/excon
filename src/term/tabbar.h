#ifndef MC_TABBAR_H
#define MC_TABBAR_H

#include "term/terminal.h"

enum {
    MC_MAX_TABS = 16,
    MC_TAB_HIT_NONE = -1,
    MC_TAB_HIT_NEW = -2,
};

struct mc_tab_info {
    const char *title;
    bool active;
    bool activity;
};

struct mc_tab_layout {
    int count;
    int start[MC_MAX_TABS];
    int end[MC_MAX_TABS];
    int plus_start;
    int plus_end;
};

void mc_tabbar_render(const struct mc_tab_info *tabs, int count, int cols, bool can_add,
                      struct mc_cell *cells, struct mc_tab_layout *layout);
int mc_tabbar_hit(const struct mc_tab_layout *layout, int col);
void mc_banner_render(const char *msg, int cols, struct mc_cell *cells);

#endif
