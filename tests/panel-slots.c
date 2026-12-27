#include "check.h"
#include "input/panel_keys.h"
#include <errno.h>
#include <linux/input-event-codes.h>

/* Mock libseat/libudev/libinput to verify >8 device slots, stable slot
 * addresses across out-of-order closes, and clean teardown. */
enum { MOCK_DEVS = 20 };

struct libseat {
    int dummy;
};
struct udev {
    int dummy;
};
struct udev_enumerate {
    int dummy;
};
struct udev_list_entry {
    unsigned index;
};
struct udev_device {
    unsigned index;
    char node[32];
};
struct libinput_device {
    int fd;
    void *user_data;
    bool has_esc;
};
struct libinput {
    const struct libinput_interface *iface;
    void *user_data;
    struct libinput_device devs[MOCK_DEVS];
    unsigned count;
};

static struct udev_list_entry entries[MOCK_DEVS];
static int open_fds[MC_PANEL_DEVICES + 4];
static unsigned open_count;
static int next_fd = 100;

bool mc_open_device(struct libseat *seat, const char *path, struct mc_device *device)
{
    CHECK(seat && path && device);
    int fd = next_fd++;
    *device = (struct mc_device){.id = fd, .fd = fd};
    open_fds[open_count++] = fd;
    return true;
}

bool mc_close_device(struct libseat *seat, struct mc_device *device)
{
    CHECK(seat && device && device->fd >= 100);
    bool found = false;
    for (unsigned i = 0; i < open_count; ++i) {
        if (open_fds[i] == device->fd) {
            open_fds[i] = open_fds[--open_count];
            found = true;
            break;
        }
    }
    CHECK(found);
    *device = (struct mc_device){.id = -1, .fd = -1};
    return true;
}

bool mc_on_seat0(struct udev_device *device)
{
    return device != NULL;
}

int libseat_switch_session(struct libseat *seat, int session)
{
    (void)seat;
    (void)session;
    return 0;
}

struct udev_enumerate *udev_enumerate_new(struct udev *udev)
{
    (void)udev;
    return calloc(1, sizeof(struct udev_enumerate));
}
int udev_enumerate_add_match_subsystem(struct udev_enumerate *e, const char *s)
{
    (void)e;
    (void)s;
    return 0;
}
int udev_enumerate_add_match_sysname(struct udev_enumerate *e, const char *s)
{
    (void)e;
    (void)s;
    return 0;
}
int udev_enumerate_add_match_property(struct udev_enumerate *e, const char *p, const char *v)
{
    (void)e;
    (void)p;
    (void)v;
    return 0;
}
int udev_enumerate_scan_devices(struct udev_enumerate *e)
{
    (void)e;
    for (unsigned i = 0; i < MOCK_DEVS; ++i)
        entries[i].index = i;
    return 0;
}
struct udev_list_entry *udev_enumerate_get_list_entry(struct udev_enumerate *e)
{
    (void)e;
    return &entries[0];
}
struct udev_list_entry *udev_list_entry_get_next(struct udev_list_entry *e)
{
    return e->index + 1 < MOCK_DEVS ? &entries[e->index + 1] : NULL;
}
const char *udev_list_entry_get_name(struct udev_list_entry *e)
{
    static char name[32];
    snprintf(name, sizeof name, "/sys/event%u", e->index);
    return name;
}
struct udev_enumerate *udev_enumerate_unref(struct udev_enumerate *e)
{
    free(e);
    return NULL;
}
struct udev_device *udev_device_new_from_syspath(struct udev *u, const char *path)
{
    (void)u;
    struct udev_device *d = calloc(1, sizeof *d);
    CHECK(d);
    unsigned idx = 0;
    CHECK(sscanf(path, "/sys/event%u", &idx) == 1);
    d->index = idx;
    snprintf(d->node, sizeof d->node, "/dev/input/event%u", idx);
    return d;
}
const char *udev_device_get_devnode(struct udev_device *d)
{
    return d->node;
}
const char *udev_device_get_property_value(struct udev_device *d, const char *key)
{
    if (!strcmp(key, "ID_INPUT_KEYBOARD"))
        return d->index < 16 ? "1" : NULL;
    if (!strcmp(key, "ID_INPUT_MOUSE"))
        return d->index >= 16 ? "1" : NULL;
    return NULL;
}
struct udev_device *udev_device_unref(struct udev_device *d)
{
    free(d);
    return NULL;
}

struct libinput *libinput_path_create_context(const struct libinput_interface *iface, void *data)
{
    struct libinput *li = calloc(1, sizeof *li);
    CHECK(li);
    li->iface = iface;
    li->user_data = data;
    return li;
}

struct libinput_device *libinput_path_add_device(struct libinput *li, const char *path)
{
    int fd = li->iface->open_restricted(path, 0, li->user_data);
    if (fd < 0)
        return NULL;
    /* Simulate device #3 being rejected by libinput after open (triggering mid-scan close). */
    if (!strcmp(path, "/dev/input/event3")) {
        li->iface->close_restricted(fd, li->user_data);
        return NULL;
    }
    struct libinput_device *d = &li->devs[li->count++];
    d->fd = fd;
    d->has_esc = !strcmp(path, "/dev/input/event15");
    return d;
}

void libinput_device_set_user_data(struct libinput_device *d, void *data)
{
    d->user_data = data;
}
int libinput_device_keyboard_has_key(struct libinput_device *d, uint32_t code)
{
    return code == KEY_ESC && d->has_esc ? 1 : 0;
}
struct libinput *libinput_unref(struct libinput *li)
{
    /* Close devices in middle-first order to verify stable user_data slot addresses. */
    for (unsigned i = 0; i < li->count; ++i) {
        unsigned idx = (i * 7) % li->count;
        if (li->devs[idx].fd >= 0) {
            struct mc_device *slot = li->devs[idx].user_data;
            CHECK(slot && slot->fd == li->devs[idx].fd);
            li->iface->close_restricted(li->devs[idx].fd, li->user_data);
            li->devs[idx].fd = -1;
        }
    }
    for (unsigned i = 0; i < li->count; ++i) {
        if (li->devs[i].fd >= 0) {
            struct mc_device *slot = li->devs[i].user_data;
            CHECK(slot && slot->fd == li->devs[i].fd);
            li->iface->close_restricted(li->devs[i].fd, li->user_data);
            li->devs[i].fd = -1;
        }
    }
    free(li);
    return NULL;
}
int libinput_dispatch(struct libinput *li)
{
    (void)li;
    return 0;
}
struct libinput_event *libinput_get_event(struct libinput *li)
{
    (void)li;
    return NULL;
}
enum libinput_event_type libinput_event_get_type(struct libinput_event *e)
{
    (void)e;
    return LIBINPUT_EVENT_NONE;
}
struct libinput_event_keyboard *libinput_event_get_keyboard_event(struct libinput_event *e)
{
    (void)e;
    return NULL;
}
void libinput_event_destroy(struct libinput_event *e)
{
    (void)e;
}
uint32_t libinput_event_keyboard_get_key(struct libinput_event_keyboard *e)
{
    (void)e;
    return 0;
}
uint32_t libinput_event_keyboard_get_seat_key_count(struct libinput_event_keyboard *e)
{
    (void)e;
    return 0;
}
enum libinput_key_state libinput_event_keyboard_get_key_state(struct libinput_event_keyboard *e)
{
    (void)e;
    return LIBINPUT_KEY_STATE_RELEASED;
}

int main(void)
{
    struct libseat seat = {0};
    struct udev udev = {0};
    struct mc_panel_keys keys = {0};

    /* Zero-initialized keys must stop safely without touching seat or closing fd 0. */
    CHECK(mc_panel_stop(&keys));

    /* Opening 20 devices (> old 8-device cap), with event3 closing mid-scan,
     * must succeed, keep all slot pointers stable, and release every FD on stop. */
    CHECK(mc_panel_open(&keys, &seat, &udev, true));
    CHECK(keys.count == MOCK_DEVS - 1);
    CHECK(open_count == MOCK_DEVS - 1);
    CHECK(mc_panel_stop(&keys));
    CHECK(open_count == 0 && keys.count == 0);
    return 0;
}
