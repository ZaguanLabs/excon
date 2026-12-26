#include "text.h"
#include <errno.h>
#include <linux/kd.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* Use the authenticated, already-open VT. Do not open the framebuffer or
 * change keyboard translation, the global keymap, termios or VT signalling. */
bool mc_text_size(int *rows, int *cols)
{
    struct winsize size;
    if (ioctl(0, TIOCGWINSZ, &size) || size.ws_row < 3 || size.ws_col < 12 || size.ws_row > 256 ||
        size.ws_col > 512)
        return false;
    *rows = size.ws_row;
    *cols = size.ws_col;
    return true;
}

bool mc_text_write(const char *data, size_t length)
{
    while (length) {
        ssize_t n = write(STDIN_FILENO, data, length);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        data += n;
        length -= (size_t)n;
    }
    return true;
}

bool mc_text_begin(void)
{
    /* TakeControl set KD_GRAPHICS and K_OFF. Only the display mode changes. */
    int kb;
    if (ioctl(0, KDSETMODE, KD_TEXT) || ioctl(0, KDGKBMODE, &kb) || kb != K_OFF)
        return false;
    static const char init[] = "\033[0m\033[H\033[2J";
    return mc_text_write(init, sizeof init - 1);
}

void mc_text_end(void)
{
    static const char done[] = "\033[0m\033[?25h\033[H\033[2J";
    mc_text_write(done, sizeof done - 1);
}

bool mc_text_pattern(void)
{
    int rows, cols;
    if (!mc_text_size(&rows, &cols))
        return false;
    for (int y = 0; y < rows; ++y) {
        char line[640], *p = line;
        int row = y + 1;
        *p++ = '\033';
        *p++ = '[';
        if (row >= 100)
            *p++ = (char)('0' + row / 100);
        if (row >= 10)
            *p++ = (char)('0' + (row / 10) % 10);
        *p++ = (char)('0' + row % 10);
        memcpy(p, ";1H\033[4", 6);
        p += 6;
        *p++ = (char)('1' + y * 6 / rows);
        *p++ = 'm';
        memset(p, ' ', (size_t)cols);
        if (!mc_text_write(line, (size_t)(p - line) + (size_t)cols))
            return false;
    }
    static const char msg[] = "\033[H\033[0m Excon   Esc to return   Ctrl+Alt+Fn to switch ";
    return mc_text_write(msg, sizeof msg - 1);
}
