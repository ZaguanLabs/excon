#ifndef MC_TEXT_H
#define MC_TEXT_H
#include <stdbool.h>
#include <stddef.h>

bool mc_text_size(int *rows, int *cols);
bool mc_text_begin(void);
bool mc_text_write(const char *data, size_t length);
void mc_text_end(void);
bool mc_text_pattern(void);
#endif
