#ifndef MC_KMS_H
#define MC_KMS_H

#include <stdbool.h>
#include <stdint.h>
#include <xf86drmMode.h>

struct mc_buffer {
    uint32_t handle, fb, pitch;
    uint64_t bytes;
    uint32_t *pixels;
};

struct mc_kms {
    int fd;
    drmModeCrtc saved;
    drmModeModeInfo mode;
    uint32_t connector;
    struct mc_buffer buffers[2];
    bool shown, pending;
    unsigned next;
};

/* The seat owns the FD. Call stop even after a partial start, then release the FD. */
bool mc_kms_probe_mode(struct mc_kms *kms, int fd, bool max_refresh);
bool mc_kms_alloc_buffer(struct mc_kms *kms, unsigned index);
bool mc_kms_prepare(struct mc_kms *kms, int fd);
bool mc_kms_prepare_mode(struct mc_kms *kms, int fd, bool max_refresh);
bool mc_kms_present(struct mc_kms *kms);
bool mc_kms_start(struct mc_kms *kms, int fd);
bool mc_kms_dispatch(struct mc_kms *kms);
bool mc_kms_stop(struct mc_kms *kms, bool active);

#endif
