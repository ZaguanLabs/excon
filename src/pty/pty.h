#ifndef MC_PTY_H
#define MC_PTY_H
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

enum { MC_QUEUE = 256 * 1024 };
struct mc_pty {
    int fd;
    pid_t pid;
    size_t start, length;
    unsigned char queue[MC_QUEUE];
};
enum mc_flush { MC_FLUSH_OK, MC_FLUSH_EOF, MC_FLUSH_ERR };
bool mc_pty_open(struct mc_pty *p, const char *path, int rows, int cols, bool rgb);
bool mc_pty_open_argv(struct mc_pty *p, const char *path, char *const argv[], int rows, int cols,
                      bool rgb);
bool mc_pty_queue(void *data, const char *bytes, size_t n);
enum mc_flush mc_pty_flush_status(struct mc_pty *p);
bool mc_pty_flush(struct mc_pty *p);
void mc_pty_cancel(struct mc_pty *p);
bool mc_pty_resize(struct mc_pty *p, int rows, int cols);
bool mc_pty_close_status(struct mc_pty *p, int *status);
void mc_pty_close(struct mc_pty *p);
#endif
