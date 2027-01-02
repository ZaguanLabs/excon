#ifndef MC_INPUT_H
#define MC_INPUT_H

#include "term/terminal.h"

struct mc_input;
typedef void (*mc_switch_vt)(void *ctx, unsigned number);

/* device is a small seat-local slot, code is a Linux evdev key code.
 * The input object borrows the terminal. It never opens a device. */
enum { MC_INPUT_SLOTS = 32 };
struct mc_input *mc_input_new(struct mc_term *term, const char *layout, mc_switch_vt request,
                              void *ctx);
struct mc_input *mc_input_new_variant(struct mc_term *term, const char *layout, const char *variant,
                                      mc_switch_vt request, void *ctx);
void mc_input_free(struct mc_input *input);
void mc_input_set_term(struct mc_input *input, struct mc_term *term);
struct mc_term *mc_input_term(const struct mc_input *input);
void mc_input_set_locked(struct mc_input *input, bool locked);
bool mc_input_match_key(const struct mc_input *input, unsigned code, unsigned live_mods,
                        unsigned want_mods, uint32_t want_sym);
bool mc_input_event(struct mc_input *input, unsigned device, unsigned code, enum mc_action action);
bool mc_input_absorb(struct mc_input *input, unsigned device, unsigned code, enum mc_action action);
bool mc_input_vt_switch(struct mc_input *input, unsigned device, unsigned code);
void mc_input_sync_locks(struct mc_input *input, bool caps, bool num);
unsigned mc_input_mods(struct mc_input *input);
bool mc_input_repeats(struct mc_input *input, unsigned code);
bool mc_input_reset(struct mc_input *input);

#endif
