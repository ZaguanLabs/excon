#ifndef MC_TERMINAL_H
#define MC_TERMINAL_H

#include "history/history.h"

/* A sink accepts complete byte spans in order. Failure stops this session. */
typedef bool (*mc_sink)(void *context, const char *data, size_t length);
struct mc_term;
enum {
    MC_SHIFT = 1,
    MC_ALT = 2,
    MC_CTRL = 4,
    MC_SUPER = 8,
    MC_KEY_MODS = 15,
    MC_CAPS_LOCK = 64,
    MC_NUM_LOCK = 128
};
enum mc_action { MC_PRESS = 1, MC_REPEAT, MC_RELEASE };

struct mc_key {
    uint32_t sym;                  /* XKB keysym */
    uint32_t plain, shifted, base; /* Unicode alternates, 0 when unavailable */
    unsigned mods;
    enum mc_action action;
    const char *text; /* translated UTF-8, may be NULL */
};

struct mc_cell {
    uint32_t chars[6];
    uint8_t fg[3], bg[3];
    uint8_t width : 2, bold : 1, italic : 1, reverse : 1, underline : 2, pad_bits : 1;
    uint8_t pad;
};
_Static_assert(sizeof(struct mc_cell) == 32, "mc_cell must be 32 bytes with no implicit padding");

struct mc_term *mc_term_new(int rows, int cols, mc_sink sink, void *context);
void mc_term_free(struct mc_term *term);
bool mc_term_feed(struct mc_term *term, const char *bytes, size_t len);
bool mc_term_resize(struct mc_term *term, int rows, int cols);
bool mc_term_key(struct mc_term *term, const struct mc_key *event);
unsigned mc_term_flags(const struct mc_term *term);
bool mc_term_ok(const struct mc_term *term);
bool mc_term_alternate(const struct mc_term *term);
bool mc_term_sync(const struct mc_term *term);
struct mc_history *mc_term_history(struct mc_term *term);
bool mc_term_cell(const struct mc_term *term, int row, int col, struct mc_cell *out);
bool mc_term_row(const struct mc_term *term, int row, char *out, size_t len, bool *continuation);

enum { MC_MAX_COLS = 512, MC_MAX_ROWS = 256, MC_CLIPBOARD = 65536, MC_MAX_TITLE = 128 };
struct mc_clipboard {
    char *data;
    size_t len, cap;
    bool multi;
};
struct mc_frame {
    int rows, cols, cursor_row, cursor_col;
    bool cursor;
    struct mc_cell *cells;
};
void mc_clipboard_free(struct mc_clipboard *clip);
void mc_term_set_clipboard(struct mc_term *t, struct mc_clipboard *clip);
bool mc_term_frame(struct mc_term *t, struct mc_frame *frame);
void mc_term_invalidate(struct mc_term *t);
void mc_frame_free(struct mc_frame *frame);
bool mc_term_focus(struct mc_term *t, bool active);
void mc_term_pointer(struct mc_term *t, int row, int col, int button, bool pressed, unsigned mods);
bool mc_term_dragging(const struct mc_term *t);
bool mc_term_local(const struct mc_term *t, unsigned mods, uint32_t sym);
void mc_term_shortcuts(struct mc_term *t, char copy, char paste);
int mc_term_zoom(struct mc_term *t);
bool mc_term_limits(struct mc_term *t, size_t lines, size_t bytes);
const char *mc_term_title(const struct mc_term *t);
bool mc_term_take_title_dirty(struct mc_term *t);
#endif
