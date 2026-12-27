#include "panel_keys.h"
#include <errno.h>
#include <linux/input-event-codes.h>
#include <string.h>

/* Keep slot addresses stable while devices are open so libinput user_data
 * pointers remain valid even if earlier devices close or fail to initialize. */
static int open_key(const char *path, int flags, void *data)
{
    (void)flags;
    struct mc_panel_keys *keys = data;
    for (unsigned i = 0; i < MC_PANEL_DEVICES; ++i) {
        if (keys->devices[i].fd >= 0)
            continue;
        if (!mc_open_device(keys->seat, path, &keys->devices[i]))
            return -EACCES;
        keys->count++;
        keys->last_slot = (int)i;
        return keys->devices[i].fd;
    }
    return -EMFILE;
}

static void close_key(int fd, void *data)
{
    struct mc_panel_keys *keys = data;
    for (unsigned i = 0; i < MC_PANEL_DEVICES; ++i) {
        if (keys->devices[i].fd == fd) {
            if (!mc_close_device(keys->seat, &keys->devices[i]))
                keys->error = true;
            keys->is_keyboard[i] = false;
            if (keys->count)
                keys->count--;
            return;
        }
    }
    keys->error = true;
}

static void reset_slots(struct mc_panel_keys *keys)
{
    for (unsigned i = 0; i < MC_PANEL_DEVICES; ++i) {
        keys->devices[i] = (struct mc_device){.id = -1, .fd = -1};
        keys->is_keyboard[i] = false;
    }
    keys->count = 0;
    keys->last_slot = -1;
}

bool mc_panel_start(struct mc_panel_keys *keys, struct libseat *seat, struct udev *udev)
{
    return mc_panel_open(keys, seat, udev, false);
}

bool mc_panel_open(struct mc_panel_keys *keys, struct libseat *seat, struct udev *udev,
                   bool pointer)
{
    static const struct libinput_interface callbacks = {open_key, close_key};
    *keys = (struct mc_panel_keys){.seat = seat};
    reset_slots(keys);
    keys->input = libinput_path_create_context(&callbacks, keys);
    if (!keys->input)
        return false;
    struct udev_enumerate *list = udev_enumerate_new(udev);
    if (!list)
        return false;
    bool ok = udev_enumerate_add_match_subsystem(list, "input") >= 0 &&
              udev_enumerate_add_match_sysname(list, "event*") >= 0 &&
              udev_enumerate_add_match_property(list, "ID_INPUT_KEYBOARD", "1") >= 0 &&
              (!pointer ||
               (udev_enumerate_add_match_property(list, "ID_INPUT_MOUSE", "1") >= 0 &&
                udev_enumerate_add_match_property(list, "ID_INPUT_TOUCHPAD", "1") >= 0)) &&
              udev_enumerate_scan_devices(list) >= 0;
    struct udev_list_entry *entry;
    bool usable = false;
    udev_list_entry_foreach(entry, udev_enumerate_get_list_entry(list))
    {
        struct udev_device *dev =
            udev_device_new_from_syspath(udev, udev_list_entry_get_name(entry));
        if (!dev)
            continue;
        const char *path = udev_device_get_devnode(dev);
        bool keyboard = udev_device_get_property_value(dev, "ID_INPUT_KEYBOARD") != NULL;
        bool mouse = pointer && (udev_device_get_property_value(dev, "ID_INPUT_MOUSE") ||
                                 udev_device_get_property_value(dev, "ID_INPUT_TOUCHPAD"));
        if (path && mc_on_seat0(dev) && (keyboard || mouse)) {
            keys->last_slot = -1;
            struct libinput_device *kb = libinput_path_add_device(keys->input, path);
            if (kb && keys->last_slot >= 0) {
                keys->is_keyboard[keys->last_slot] = keyboard;
                libinput_device_set_user_data(kb, &keys->devices[keys->last_slot]);
                if (keyboard && libinput_device_keyboard_has_key(kb, KEY_ESC) == 1)
                    usable = true;
            }
        }
        udev_device_unref(dev);
    }
    udev_enumerate_unref(list);
    return ok && usable && !keys->error;
}

bool mc_panel_stop(struct mc_panel_keys *keys)
{
    if (keys->input)
        libinput_unref(keys->input);
    bool ok = !keys->error && !keys->count;
    if (keys->seat) {
        for (unsigned i = 0; i < MC_PANEL_DEVICES; ++i) {
            if (keys->devices[i].fd >= 0) {
                mc_close_device(keys->seat, &keys->devices[i]);
                ok = false;
            }
        }
    }
    *keys = (struct mc_panel_keys){0};
    reset_slots(keys);
    return ok;
}

static void key_event(struct mc_panel_keys *keys, struct libinput_event_keyboard *ev, bool *quit)
{
    unsigned code = libinput_event_keyboard_get_key(ev);
    bool down = libinput_event_keyboard_get_seat_key_count(ev) != 0;
    if (code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL)
        keys->ctrl[code == KEY_RIGHTCTRL] = down;
    if (code == KEY_LEFTALT || code == KEY_RIGHTALT)
        keys->alt[code == KEY_RIGHTALT] = down;
    if (libinput_event_keyboard_get_key_state(ev) != LIBINPUT_KEY_STATE_PRESSED)
        return;
    if (code == KEY_ESC) {
        *quit = true;
        return;
    }
    if ((keys->ctrl[0] || keys->ctrl[1]) && (keys->alt[0] || keys->alt[1])) {
        int vt = code >= KEY_F1 && code <= KEY_F10 ? (int)code - KEY_F1 + 1
                 : code == KEY_F11                 ? 11
                 : code == KEY_F12                 ? 12
                                                   : 0;
        /* If the recovery chord is denied, stop the test on this VT. */
        if (vt && libseat_switch_session(keys->seat, vt) < 0)
            keys->error = true;
    }
}

bool mc_panel_dispatch(struct mc_panel_keys *keys, bool *quit)
{
    if (libinput_dispatch(keys->input) < 0)
        return false;
    struct libinput_event *ev;
    while ((ev = libinput_get_event(keys->input))) {
        if (libinput_event_get_type(ev) == LIBINPUT_EVENT_KEYBOARD_KEY && !*quit && !keys->error)
            key_event(keys, libinput_event_get_keyboard_event(ev), quit);
        libinput_event_destroy(ev);
    }
    return !keys->error;
}
