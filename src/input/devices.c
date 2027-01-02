#include "devices.h"
#include <linux/input-event-codes.h>
#include <linux/input.h>
#include <math.h>
#include <sys/ioctl.h>
#include <xkbcommon/xkbcommon-keysyms.h>

_Static_assert((int)MC_PANEL_DEVICES == (int)MC_INPUT_SLOTS, "input slot counts must match");

static bool is_fn_key(unsigned code)
{
    return (code >= KEY_F1 && code <= KEY_F10) || code == KEY_F11 || code == KEY_F12;
}

/* Query live physical modifier state across open keyboards so Ctrl+Alt+Fx
 * works immediately after a VT switch even when libinput never saw the
 * original Ctrl/Alt press (without injecting synthetic keys into xkb_state). */
static unsigned live_evdev_mods(const struct mc_devices *d)
{
    static const struct {
        uint8_t l, r, mod;
    } map[] = {
        {KEY_LEFTCTRL, KEY_RIGHTCTRL, MC_CTRL},
        {KEY_LEFTALT, KEY_RIGHTALT, MC_ALT},
        {KEY_LEFTSHIFT, KEY_RIGHTSHIFT, MC_SHIFT},
        {KEY_LEFTMETA, KEY_RIGHTMETA, MC_SUPER},
    };
    unsigned mods = 0;
    for (unsigned slot = 0; slot < MC_PANEL_DEVICES; slot++) {
        int fd = d->panel.devices[slot].fd;
        if (fd < 0 || !d->panel.is_keyboard[slot])
            continue;
        uint8_t bits[(KEY_CNT + 7) / 8] = {0};
        if (ioctl(fd, EVIOCGKEY(sizeof bits), bits) < 0)
            continue;
        for (size_t i = 0; i < sizeof map / sizeof *map; i++)
            if ((bits[map[i].l / 8] & (1u << (map[i].l % 8))) ||
                (bits[map[i].r / 8] & (1u << (map[i].r % 8))))
                mods |= map[i].mod;
    }
    return mods;
}

static bool key(struct mc_devices *d, struct libinput_event *e, const struct mc_config *cfg,
                int64_t now)
{
    struct libinput_event_keyboard *k = libinput_event_get_keyboard_event(e);
    struct mc_device *device = libinput_device_get_user_data(libinput_event_get_device(e));
    if (!device || device < d->panel.devices || device >= d->panel.devices + MC_PANEL_DEVICES)
        return false;
    unsigned slot = (unsigned)(device - d->panel.devices);
    unsigned code = libinput_event_keyboard_get_key(k);
    bool down = libinput_event_keyboard_get_key_state(k) == LIBINPUT_KEY_STATE_PRESSED;
    d->pointer = false;
    d->activity = true;
    unsigned mods = down ? live_evdev_mods(d) : 0;
    if (down && is_fn_key(code) && mods == (MC_CTRL | MC_ALT)) {
        d->repeat = 0;
        if (d->locked)
            return mc_input_absorb(d->input, slot, code, MC_PRESS);
        return mc_input_vt_switch(d->input, slot, code);
    }
    if (down && !d->locked && cfg->lock_mods &&
        mc_input_match_key(d->input, code, mods, cfg->lock_mods, cfg->lock_sym)) {
        d->repeat = 0;
        d->lock_req = true;
        return mc_input_absorb(d->input, slot, code, MC_PRESS);
    }
    if (d->screensaver && !d->locked) {
        d->repeat = 0;
        if (down)
            d->woke = true;
        return mc_input_absorb(d->input, slot, code, down ? MC_PRESS : MC_RELEASE);
    }
    if (!d->locked && d->close_confirm) {
        d->repeat = 0;
        if (down && d->on_tab) {
            if (code == KEY_ENTER || code == KEY_KPENTER)
                d->on_tab(d->tab_ctx, MC_TAB_CLOSE_CONFIRM, 0);
            else if (code == KEY_ESC)
                d->on_tab(d->tab_ctx, MC_TAB_CLOSE_CANCEL, 0);
        }
        return mc_input_absorb(d->input, slot, code, down ? MC_PRESS : MC_RELEASE);
    }
    if (down && !d->locked && d->tabs_enabled && d->on_tab && mods == (MC_CTRL | MC_SHIFT)) {
        if (mc_input_match_key(d->input, code, mods, MC_CTRL | MC_SHIFT, XKB_KEY_Left)) {
            d->repeat = 0;
            d->on_tab(d->tab_ctx, MC_TAB_PREV, 0);
            return mc_input_absorb(d->input, slot, code, MC_PRESS);
        }
        if (mc_input_match_key(d->input, code, mods, MC_CTRL | MC_SHIFT, XKB_KEY_Right)) {
            d->repeat = 0;
            d->on_tab(d->tab_ctx, MC_TAB_NEXT, 0);
            return mc_input_absorb(d->input, slot, code, MC_PRESS);
        }
        if (cfg->copy != 't' && cfg->paste != 't' &&
            mc_input_match_key(d->input, code, mods, MC_CTRL | MC_SHIFT, 't')) {
            d->repeat = 0;
            d->on_tab(d->tab_ctx, MC_TAB_NEW, 0);
            return mc_input_absorb(d->input, slot, code, MC_PRESS);
        }
        if (cfg->copy != 'w' && cfg->paste != 'w' &&
            mc_input_match_key(d->input, code, mods, MC_CTRL | MC_SHIFT, 'w')) {
            d->repeat = 0;
            d->on_tab(d->tab_ctx, MC_TAB_CLOSE_REQ, 0);
            return mc_input_absorb(d->input, slot, code, MC_PRESS);
        }
        for (int i = 0; i < 9; i++) {
            if (mc_input_match_key(d->input, code, mods, MC_CTRL | MC_SHIFT, (uint32_t)('1' + i))) {
                d->repeat = 0;
                d->on_tab(d->tab_ctx, MC_TAB_GOTO, i);
                return mc_input_absorb(d->input, slot, code, MC_PRESS);
            }
        }
    }
    if (down && mc_input_repeats(d->input, code)) {
        d->slot = slot;
        d->code = code;
        d->repeat = now + cfg->delay;
    }
    if (!down && slot == d->slot && code == d->code)
        d->repeat = 0;
    return mc_input_event(d->input, slot, code, down ? MC_PRESS : MC_RELEASE);
}

static double bounded(double x, int max)
{
    if (!isfinite(x) || x < 0)
        return 0;
    return x >= max ? max - 1 : x;
}

static void pointer(struct mc_devices *d, struct mc_term *t, struct libinput_event *e, int rows,
                    int cols)
{
    if (!t)
        return;
    struct libinput_event_pointer *p = libinput_event_get_pointer_event(e);
    unsigned mods = mc_input_mods(d->input);
    if (d->screensaver && !d->locked) {
        switch (libinput_event_get_type(e)) {
        case LIBINPUT_EVENT_POINTER_MOTION: {
            double dx = libinput_event_pointer_get_dx(p);
            double dy = libinput_event_pointer_get_dy(p);
            if (!isfinite(dx) || !isfinite(dy))
                break;
            d->wake_motion += (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
            if (d->wake_motion >= 16.0) {
                d->woke = true;
                d->activity = true;
            }
            break;
        }
        case LIBINPUT_EVENT_POINTER_BUTTON:
            if (libinput_event_pointer_get_button_state(p) == LIBINPUT_BUTTON_STATE_PRESSED) {
                d->woke = true;
                d->activity = true;
            }
            break;
        default:
            d->woke = true;
            d->activity = true;
            break;
        }
        return;
    }
    if (d->locked) {
        switch (libinput_event_get_type(e)) {
        case LIBINPUT_EVENT_POINTER_MOTION: {
            double dx = libinput_event_pointer_get_dx(p);
            double dy = libinput_event_pointer_get_dy(p);
            if (!isfinite(dx) || !isfinite(dy))
                break;
            d->wake_motion += (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
            if (d->wake_motion >= 16.0) {
                d->wake_motion = 0.0;
                mc_term_pointer(t, rows / 2, cols / 2, 1, true, 0);
                mc_term_pointer(t, rows / 2, cols / 2, 1, false, 0);
            }
            break;
        }
        case LIBINPUT_EVENT_POINTER_BUTTON:
            if (libinput_event_pointer_get_button_state(p) == LIBINPUT_BUTTON_STATE_PRESSED) {
                mc_term_pointer(t, rows / 2, cols / 2, 1, true, 0);
                mc_term_pointer(t, rows / 2, cols / 2, 1, false, 0);
            }
            break;
        default:
            break;
        }
        return;
    }
    d->activity = true;
    d->pointer = true;
    if (d->close_confirm)
        return;
    switch (libinput_event_get_type(e)) {
    case LIBINPUT_EVENT_POINTER_MOTION: {
        double cw = d->cell_w > 0 ? d->cell_w : 9.0;
        double ch = d->cell_h > 0 ? d->cell_h : 18.0;
        double dx = libinput_event_pointer_get_dx(p);
        double dy = libinput_event_pointer_get_dy(p);
        if (!isfinite(dx) || !isfinite(dy))
            break;
        d->x = bounded(d->x + dx / cw, cols);
        d->y = bounded(d->y + dy / ch, rows);
        int py = (int)d->y;
        if (d->top_rows > 0 && py < d->top_rows && !mc_term_dragging(t))
            break;
        int trow = py >= d->top_rows ? py - d->top_rows : 0;
        mc_term_pointer(t, trow, (int)d->x, 0, false, mods);
        break;
    }
    case LIBINPUT_EVENT_POINTER_BUTTON: {
        unsigned code = libinput_event_pointer_get_button(p);
        int button = code == BTN_LEFT ? 1 : code == BTN_MIDDLE ? 2 : code == BTN_RIGHT ? 3 : 0;
        bool pressed =
            libinput_event_pointer_get_button_state(p) == LIBINPUT_BUTTON_STATE_PRESSED;
        int py = (int)d->y;
        if (d->top_rows > 0 && py < d->top_rows && !mc_term_dragging(t)) {
            if (button == 1 && pressed && d->on_tab)
                d->on_tab(d->tab_ctx, MC_TAB_BAR_CLICK, (int)d->x);
            break;
        }
        if (button) {
            int trow = py >= d->top_rows ? py - d->top_rows : 0;
            mc_term_pointer(t, trow, (int)d->x, button, pressed, mods);
        }
        break;
    }
    default: {
        enum libinput_pointer_axis axis = LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL;
        if (!libinput_event_pointer_has_axis(p, axis))
            break;
        double delta = libinput_event_get_type(e) == LIBINPUT_EVENT_POINTER_SCROLL_WHEEL
                           ? libinput_event_pointer_get_scroll_value_v120(p, axis) / 120.0
                           : libinput_event_pointer_get_scroll_value(p, axis) / 12.0;
        if (!isfinite(delta))
            break;
        if (!isfinite(d->scroll))
            d->scroll = 0;
        d->scroll += delta;
        if (d->scroll > 16.0)
            d->scroll = 16.0;
        else if (d->scroll < -16.0)
            d->scroll = -16.0;
        int py = (int)d->y;
        for (int i = 0; i < 16 && (d->scroll >= 1 || d->scroll <= -1); i++) {
            int button = d->scroll > 0 ? 5 : 4;
            d->scroll += button == 4 ? 1 : -1;
            if (d->top_rows > 0 && py < d->top_rows && !mc_term_dragging(t)) {
                if (d->on_tab)
                    d->on_tab(d->tab_ctx, button == 4 ? MC_TAB_PREV : MC_TAB_NEXT, 0);
            } else {
                int trow = py >= d->top_rows ? py - d->top_rows : 0;
                mc_term_pointer(t, trow, (int)d->x, button, true, mods);
                mc_term_pointer(t, trow, (int)d->x, button, false, mods);
            }
        }
    }
    }
}

bool mc_devices_read(struct mc_devices *d, struct mc_term *t, const struct mc_config *cfg, int rows,
                     int cols, int64_t now)
{
    struct libinput *in = d->panel.input;
    if (libinput_dispatch(in) < 0)
        return false;
    struct libinput_event *e;
    while ((e = libinput_get_event(in))) {
        bool ok = true;
        if (mc_input_term(d->input)) {
            switch (libinput_event_get_type(e)) {
            case LIBINPUT_EVENT_KEYBOARD_KEY:
                ok = key(d, e, cfg, now);
                break;
            case LIBINPUT_EVENT_POINTER_MOTION:
            case LIBINPUT_EVENT_POINTER_BUTTON:
            case LIBINPUT_EVENT_POINTER_SCROLL_WHEEL:
            case LIBINPUT_EVENT_POINTER_SCROLL_FINGER:
            case LIBINPUT_EVENT_POINTER_SCROLL_CONTINUOUS: {
                struct mc_term *cur = mc_input_term(d->input);
                pointer(d, cur ? cur : t, e, rows, cols);
                break;
            }
            default:
                break;
            }
        }
        libinput_event_destroy(e);
        if (!ok)
            return false;
    }
    return !d->panel.error;
}

void mc_devices_sync(struct mc_devices *d)
{
    if (!d || !d->input)
        return;
    bool caps = false, num = false;
    for (unsigned slot = 0; slot < MC_PANEL_DEVICES; slot++) {
        int fd = d->panel.devices[slot].fd;
        if (fd < 0 || !d->panel.is_keyboard[slot])
            continue;
        uint8_t ledbits[(LED_CNT + 7) / 8] = {0};
        if (ioctl(fd, EVIOCGLED(sizeof ledbits), ledbits) >= 0) {
            if (ledbits[LED_CAPSL / 8] & (1u << (LED_CAPSL % 8)))
                caps = true;
            if (ledbits[LED_NUML / 8] & (1u << (LED_NUML % 8)))
                num = true;
        }
    }
    mc_input_sync_locks(d->input, caps, num);
}

bool mc_devices_stop(struct mc_devices *d)
{
    d->repeat = 0;
    d->scroll = 0;
    d->wake_motion = 0;
    d->pointer = false;
    d->screensaver = false;
    d->locked = false;
    d->lock_req = false;
    d->activity = false;
    d->woke = false;
    d->close_confirm = false;
    bool ok = mc_panel_stop(&d->panel);
    return (!d->input || mc_input_reset(d->input)) && ok;
}
