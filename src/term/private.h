#ifndef MC_PRIVATE_H
#define MC_PRIVATE_H
#include "terminal.h"
#include "keyboard.h"
#include <vterm.h>
#include <setjmp.h>
enum { MAX_ROWS = 256, MAX_COLS = 512 };
_Static_assert(sizeof(((VTermScreenCell *)0)->chars) == sizeof(((struct mc_cell *)0)->chars),
               "review cell mapping when upgrading libvterm");

struct mc_point {
    uint64_t row;
    int col;
};

struct mc_term {
    jmp_buf allocation_failure;
    void *blocks[32];
    size_t block_sizes[32];
    bool poisoned, jmp_armed;
    VTerm *vt;
    VTermScreen *screen;
    VTermState *state;
    struct mc_history history;
    struct mc_modes modes[2];
    int rows, cols, resize_row;
    bool alternate, sync, application_cursor, failed;
    bool searching, search_miss, cursor, mouse, selecting, dragging, confirm, too_long;
    int zoom;
    char copy_key, paste_key;
    uint64_t search_origin;
    struct mc_point anchor, tip;
    struct mc_clipboard own_clip;
    struct mc_clipboard *clip;
    char query[MC_MAX_QUERY + 1];
    char title_raw[256];
    size_t title_raw_len;
    char title[MC_MAX_TITLE];
    bool title_dirty;
    unsigned osc_bytes;
    bool osc_query;
    uint64_t dirty_rows[4];
    uint16_t frame_row_len[MAX_ROWS];
    bool dirty_all, last_overlay, last_selecting;
    uint64_t last_base;
    struct mc_cell *last_frame_cells;
    mc_sink sink;
    void *context;
};

bool mc_capture_row(struct mc_term *t, int row);
bool mc_view_key(struct mc_term *t, const struct mc_key *key);
bool mc_safe_cp(uint32_t ch);
size_t mc_utf8_encode(uint32_t ch, uint8_t out[4]);
int mc_utf8_decode(const uint8_t *p, size_t len, uint32_t *out);
#endif
