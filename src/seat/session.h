#ifndef MC_SESSION_H
#define MC_SESSION_H

#include <stdbool.h>
#include <libseat.h>
#include <libudev.h>

struct mc_device {
    int id, fd;
};

struct mc_session {
    char *id;
    unsigned vt;
    int keyboard_mode;
    bool text;
};

bool mc_session_check(struct mc_session *session);
bool mc_foreground(const struct mc_session *session, bool graphics);
bool mc_open_device(struct libseat *seat, const char *path, struct mc_device *device);
bool mc_close_device(struct libseat *seat, struct mc_device *device);
bool mc_on_seat0(struct udev_device *device);
int mc_drm_outputs(void);
bool mc_open_card(struct libseat *seat, struct udev *udev, struct mc_device *card);

#endif
