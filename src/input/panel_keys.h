#ifndef MC_PANEL_KEYS_H
#define MC_PANEL_KEYS_H

#include "seat/session.h"
#include <libinput.h>

enum { MC_PANEL_DEVICES = 32 };

struct mc_panel_keys {
    struct libinput *input;
    struct libseat *seat;
    struct mc_device devices[MC_PANEL_DEVICES];
    bool is_keyboard[MC_PANEL_DEVICES];
    unsigned count;
    int last_slot;
    bool ctrl[2], alt[2], error;
};

bool mc_panel_open(struct mc_panel_keys *keys, struct libseat *seat, struct udev *udev,
                   bool pointer);
bool mc_panel_start(struct mc_panel_keys *keys, struct libseat *seat, struct udev *udev);
bool mc_panel_stop(struct mc_panel_keys *keys);
bool mc_panel_dispatch(struct mc_panel_keys *keys, bool *quit);

#endif
