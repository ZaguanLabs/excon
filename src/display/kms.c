#include "kms.h"
#include "pattern.h"
#include <drm_fourcc.h>
#include <string.h>
#include <sys/mman.h>
#include <xf86drm.h>

static bool current_output(struct mc_kms *kms, bool max_refresh)
{
    drmModeRes *res = drmModeGetResources(kms->fd);
    if (!res)
        return false;
    bool ok = true;
    for (int i = 0; ok && i < res->count_connectors; ++i) {
        drmModeConnector *out = drmModeGetConnectorCurrent(kms->fd, res->connectors[i]);
        if (!out) {
            ok = false;
            break;
        }
        if (out->encoder_id) {
            drmModeEncoder *enc = drmModeGetEncoder(kms->fd, out->encoder_id);
            if (!enc) {
                ok = false;
            } else if (enc->crtc_id) {
                /* Refuse clones and multi-head rather than detach an output. */
                drmModeCrtc *crtc = drmModeGetCrtc(kms->fd, enc->crtc_id);
                ok = !kms->connector && out->connection == DRM_MODE_CONNECTED && crtc &&
                     crtc->mode_valid && crtc->buffer_id;
                if (ok) {
                    kms->saved = *crtc;
                    kms->mode = crtc->mode;
                    kms->connector = out->connector_id;
                    if (max_refresh) {
                        for (int m = 0; m < out->count_modes; m++) {
                            const drmModeModeInfo *cand = &out->modes[m];
                            if (cand->hdisplay == crtc->mode.hdisplay &&
                                cand->vdisplay == crtc->mode.vdisplay &&
                                cand->vrefresh > kms->mode.vrefresh)
                                kms->mode = *cand;
                        }
                    }
                }
                drmModeFreeCrtc(crtc);
            }
            drmModeFreeEncoder(enc);
        }
        drmModeFreeConnector(out);
    }
    drmModeFreeResources(res);
    return ok && kms->connector;
}

static bool prepare(struct mc_kms *kms, unsigned i)
{
    struct mc_buffer *b = &kms->buffers[i];
    uint32_t w = kms->mode.hdisplay, h = kms->mode.vdisplay;
    int fd = kms->fd;
    uint64_t offset;
    if (!mc_surface_valid(w, h, w * 4, (uint64_t)w * h * 4) ||
        drmModeCreateDumbBuffer(fd, w, h, 32, 0, &b->handle, &b->pitch, &b->bytes) ||
        !mc_surface_valid(w, h, b->pitch, b->bytes) ||
        drmModeMapDumbBuffer(fd, b->handle, &offset) || offset > INT64_MAX)
        return false;

    void *map = mmap(NULL, b->bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)offset);
    if (map == MAP_FAILED)
        return false;
    b->pixels = map;
    uint32_t handles[4] = {b->handle}, pitches[4] = {b->pitch}, offsets[4] = {0};
    return !drmModeAddFB2(fd, w, h, DRM_FORMAT_XRGB8888, handles, pitches, offsets, &b->fb, 0);
}

bool mc_kms_probe_mode(struct mc_kms *kms, int fd, bool max_refresh)
{
    *kms = (struct mc_kms){.fd = fd};
    uint64_t dumb = 0;
    return drmIsMaster(fd) == 1 && !drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &dumb) && dumb &&
           current_output(kms, max_refresh);
}

bool mc_kms_alloc_buffer(struct mc_kms *kms, unsigned i)
{
    return i < 2 && kms->connector && !kms->buffers[i].handle && prepare(kms, i);
}

bool mc_kms_prepare_mode(struct mc_kms *kms, int fd, bool max_refresh)
{
    return mc_kms_probe_mode(kms, fd, max_refresh) && mc_kms_alloc_buffer(kms, 0) &&
           mc_kms_alloc_buffer(kms, 1);
}

bool mc_kms_prepare(struct mc_kms *kms, int fd)
{
    return mc_kms_prepare_mode(kms, fd, false);
}

bool mc_kms_present(struct mc_kms *kms)
{
    if (kms->pending || !kms->buffers[kms->next].fb)
        return false;
    uint32_t fb = kms->buffers[kms->next].fb;
    if (!kms->shown) {
        if (drmModeSetCrtc(kms->fd, kms->saved.crtc_id, fb, 0, 0, &kms->connector, 1, &kms->mode))
            return false;
        kms->shown = true;
    } else {
        if (drmModePageFlip(kms->fd, kms->saved.crtc_id, fb, DRM_MODE_PAGE_FLIP_EVENT, kms))
            return false;
        kms->pending = true;
    }
    kms->next ^= 1;
    return true;
}

bool mc_kms_start(struct mc_kms *kms, int fd)
{
    if (!mc_kms_prepare(kms, fd))
        return false;
    for (int i = 0; i < 2; i++) {
        struct mc_buffer *b = &kms->buffers[i];
        if (!mc_pattern(b->pixels, kms->saved.mode.hdisplay, kms->saved.mode.vdisplay, b->pitch,
                        b->bytes, i == 1))
            return false;
    }
    return mc_kms_present(kms) && mc_kms_present(kms);
}

static void flipped(int fd, unsigned int sequence, unsigned int sec, unsigned int usec, void *data)
{
    (void)sequence;
    (void)sec;
    (void)usec;
    struct mc_kms *kms = data;
    if (kms->fd == fd)
        kms->pending = false;
}

bool mc_kms_dispatch(struct mc_kms *kms)
{
    drmEventContext events = {.version = 2, .page_flip_handler = flipped};
    return drmHandleEvent(kms->fd, &events) == 0;
}

bool mc_kms_stop(struct mc_kms *kms, bool active)
{
    bool ok = true;
    int fd = kms->fd;
    drmModeCrtc *old = &kms->saved;
    /* On revocation, release mappings and let final DRM file close reap all
     * per-file objects. Never modeset a console that now belongs to another VT. */
    bool master = active && drmIsMaster(fd) == 1;
    if (kms->shown && active &&
        (!master || drmModeSetCrtc(fd, old->crtc_id, old->buffer_id, old->x, old->y,
                                   &kms->connector, 1, &old->mode)))
        ok = false;
    for (int i = 1; i >= 0; --i) {
        struct mc_buffer *b = &kms->buffers[i];
        if (master && b->pixels && b->bytes)
            explicit_bzero(b->pixels, b->bytes);
        if (master && b->fb && drmModeRmFB(fd, b->fb))
            ok = false;
        if (b->pixels && munmap(b->pixels, b->bytes))
            ok = false;
        if (master && b->handle && drmModeDestroyDumbBuffer(fd, b->handle))
            ok = false;
    }
    *kms = (struct mc_kms){.fd = -1};
    return ok;
}
