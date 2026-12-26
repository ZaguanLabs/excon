#ifndef MC_TERM_KEYBOARD_H
#define MC_TERM_KEYBOARD_H

#include "term/terminal.h"

enum {
    MC_STACK_DEPTH = 16,
    MC_DISAMBIGUATE = 1,
    MC_EVENTS = 2,
    MC_ALTERNATES = 4,
    MC_ALL_KEYS = 8,
    MC_SUPPORTED_FLAGS = 15
};

struct mc_modes {
    unsigned current, depth;
    unsigned saved[MC_STACK_DEPTH];
};

void mc_modes_change(struct mc_modes *modes, char op, unsigned value, unsigned how);
bool mc_encode_key(const struct mc_key *key, unsigned flags, bool application_cursor, mc_sink sink,
                   void *context);

#endif
