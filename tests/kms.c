#include "check.h"
#include "display/kms.h"
#include <drm_fourcc.h>
#include <unistd.h>
#include <xf86drm.h>

/* Link the production KMS code to these fake DRM calls. Back real mmap
 * operations with a temporary file, including an invalid-offset failure. */
enum fault {
    OK,
    MASTER,
    CAP,
    RESOURCES,
    CONNECTOR,
    ENCODER,
    CRTC,
    DISCONNECTED,
    CLONE,
    CREATE,
    PITCH,
    MAP,
    OFFSET,
    ADD,
    CREATE2,
    PITCH2,
    MAP2,
    OFFSET2,
    ADD2,
    SET,
    FLIP,
    EVENT,
    RESTORE,
    REVOKE
};
static enum fault fault;
static int device;
static unsigned handles, fbs, restored;
static void *cookie;
static bool revoked;

int drmIsMaster(int fd)
{
    CHECK(!revoked && fd == device);
    return fault != MASTER;
}

int drmGetCap(int fd, uint64_t cap, uint64_t *value)
{
    CHECK(fd == device && cap == DRM_CAP_DUMB_BUFFER);
    *value = fault != CAP;
    return 0;
}

drmModeRes *drmModeGetResources(int fd)
{
    CHECK(fd == device);
    if (fault == RESOURCES)
        return NULL;
    static uint32_t ids[] = {7, 8};
    drmModeRes *res = calloc(1, sizeof *res);
    CHECK(res);
    res->count_connectors = fault == CLONE ? 2 : 1;
    res->connectors = ids;
    return res;
}

drmModeConnector *drmModeGetConnectorCurrent(int fd, uint32_t id)
{
    CHECK(fd == device && (id == 7 || id == 8));
    if (fault == CONNECTOR)
        return NULL;
    drmModeConnector *out = calloc(1, sizeof *out);
    CHECK(out);
    out->connection = fault == DISCONNECTED ? DRM_MODE_DISCONNECTED : DRM_MODE_CONNECTED;
    out->connector_id = id;
    out->encoder_id = 9;
    return out;
}

drmModeEncoder *drmModeGetEncoder(int fd, uint32_t id)
{
    CHECK(fd == device && id == 9);
    if (fault == ENCODER)
        return NULL;
    drmModeEncoder *enc = calloc(1, sizeof *enc);
    CHECK(enc);
    enc->crtc_id = 10;
    return enc;
}

drmModeCrtc *drmModeGetCrtc(int fd, uint32_t id)
{
    CHECK(fd == device && id == 10);
    if (fault == CRTC)
        return NULL;
    drmModeCrtc *crtc = calloc(1, sizeof *crtc);
    CHECK(crtc);
    *crtc = (drmModeCrtc){.crtc_id = id,
                          .buffer_id = 99,
                          .mode_valid = 1,
                          .x = 2,
                          .y = 4,
                          .mode = {.hdisplay = 64, .vdisplay = 64}};
    return crtc;
}

void drmModeFreeResources(drmModeRes *p)
{
    free(p);
}
void drmModeFreeConnector(drmModeConnector *p)
{
    free(p);
}
void drmModeFreeEncoder(drmModeEncoder *p)
{
    free(p);
}
void drmModeFreeCrtc(drmModeCrtc *p)
{
    free(p);
}

int drmModeCreateDumbBuffer(int fd, uint32_t w, uint32_t h, uint32_t bpp, uint32_t flags,
                            uint32_t *handle, uint32_t *pitch, uint64_t *size)
{
    CHECK(fd == device && w == 64 && h == 64 && bpp == 32 && !flags && handles < 2);
    if (fault == (handles ? CREATE2 : CREATE))
        return -1;
    *pitch = fault == (handles ? PITCH2 : PITCH) ? 128 : w * 4;
    *size = h * 256;
    *handle = ++handles;
    return 0;
}

int drmModeMapDumbBuffer(int fd, uint32_t handle, uint64_t *offset)
{
    CHECK(fd == device && handle == handles);
    *offset = (handle - 1) * 16384 + (fault == (handle == 2 ? OFFSET2 : OFFSET));
    return fault == (handle == 2 ? MAP2 : MAP) ? -1 : 0;
}

int drmModeAddFB2(int fd, uint32_t w, uint32_t h, uint32_t format, const uint32_t ids[4],
                  const uint32_t pitches[4], const uint32_t offsets[4], uint32_t *fb,
                  uint32_t flags)
{
    CHECK(fd == device && w == 64 && h == 64 && format == DRM_FORMAT_XRGB8888);
    CHECK(ids[0] == handles && pitches[0] == 256 && !offsets[0] && !flags);
    if (fault == (fbs ? ADD2 : ADD))
        return -1;
    *fb = 20 + ++fbs;
    return 0;
}

int drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y, uint32_t *ids,
                   int count, drmModeModeInfo *mode)
{
    CHECK(!revoked && fd == device && crtc == 10 && *ids == 7 && count == 1);
    CHECK(mode->hdisplay == 64 && mode->vdisplay == 64);
    if (fb == 99) {
        CHECK(x == 2 && y == 4 && fbs >= 1 && fbs <= 2);
        restored++;
        return fault == RESTORE ? -1 : 0;
    }
    CHECK(fb == 21 && x == 0 && y == 0 && fbs >= 1 && fbs <= 2);
    return fault == SET ? -1 : 0;
}

int drmModePageFlip(int fd, uint32_t crtc, uint32_t fb, uint32_t flags, void *data)
{
    CHECK(fd == device && crtc == 10 && fb == 22 && flags == DRM_MODE_PAGE_FLIP_EVENT);
    cookie = data;
    return fault == FLIP ? -1 : 0;
}

int drmHandleEvent(int fd, drmEventContext *events)
{
    CHECK(!revoked && fd == device && cookie);
    if (fault == EVENT)
        return -1;
    events->page_flip_handler(fd, 1, 0, 0, cookie);
    return 0;
}

int drmModeRmFB(int fd, uint32_t fb)
{
    CHECK(!revoked && fd == device && fbs && fb == fbs + 20);
    fbs--;
    return 0;
}

int drmModeDestroyDumbBuffer(int fd, uint32_t handle)
{
    CHECK(!revoked && fd == device && handles && handle == handles && fbs < handles);
    handles--;
    return 0;
}

int main(void)
{
    FILE *file = tmpfile();
    CHECK(file);
    device = fileno(file);
    CHECK(ftruncate(device, 32768) == 0);
    for (fault = OK; fault <= REVOKE; ++fault) {
        struct mc_kms kms;
        restored = 0;
        bool started = mc_kms_start(&kms, device);
        CHECK(started == (fault == OK || fault >= EVENT));
        bool shown = kms.shown;
        if (started && fault != REVOKE) {
            CHECK(kms.pending);
            CHECK(mc_kms_dispatch(&kms) == (fault != EVENT));
            CHECK(kms.pending == (fault == EVENT));
        }
        revoked = fault == REVOKE;
        CHECK(mc_kms_stop(&kms, !revoked) == (fault != RESTORE));
        CHECK(restored == (unsigned)(shown && !revoked));
        if (!revoked)
            CHECK(!handles && !fbs);
        CHECK(kms.fd == -1 && !kms.pending && !kms.shown);
    }
    /* Verify split mode probe, single-buffer first present, guard on missing backbuffer,
     * and clean partial unwind when buffer 1 is never allocated. */
    fault = OK;
    revoked = false;
    handles = 0;
    fbs = 0;
    restored = 0;
    {
        struct mc_kms kms;
        CHECK(mc_kms_probe_mode(&kms, device, false));
        CHECK(!handles && !fbs && kms.mode.hdisplay == 64 && kms.mode.vdisplay == 64);
        CHECK(mc_kms_alloc_buffer(&kms, 0));
        CHECK(handles == 1 && fbs == 1);
        CHECK(mc_kms_present(&kms));
        CHECK(kms.shown && !kms.pending && kms.next == 1);
        CHECK(!mc_kms_present(&kms)); /* backbuffer not allocated yet */
        CHECK(mc_kms_stop(&kms, true));
        CHECK(restored == 1 && !handles && !fbs && kms.fd == -1 && !kms.shown);
    }

    CHECK(fclose(file) == 0);
    return 0;
}
