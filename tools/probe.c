#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <term.h>
#include <unistd.h>

static const char *capability(const char *name)
{
    const char *value = tigetstr(name);
    return value && value != (char *)-1 ? "yes" : "-";
}

/* Print only a small allow-list of non-sensitive facts. Never emit a query
 * to the terminal or read its input, even when running over SSH. */
static void describe(const char *name)
{
    if (!name || !*name || strlen(name) > 64 ||
        strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+._-") !=
            strlen(name)) {
        puts("Missing or invalid terminal name");
        return;
    }
    int status;
    if (setupterm(name, STDOUT_FILENO, &status) != 0) {
        printf("%-18s no terminfo\n", name);
        return;
    }
    printf("%-18s %6d %9s %9s %9s\n", name, tigetnum("colors"), capability("smcup"),
           capability("kLFT"), capability("kRIT"));
    del_curterm(cur_term);
}

int main(void)
{
    struct utsname sys;
    if (uname(&sys) == 0)
        printf("Kernel %s %s\n", sys.release, sys.machine);
    printf("SSH session variable %s\n", getenv("SSH_TTY") ? "present" : "absent");
    struct winsize size;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0)
        printf("Grid %u x %u\n", size.ws_col, size.ws_row);
    puts("Terminfo           colours  alt grid  Shift+L   Shift+R");
    const char *name = getenv("TERM");
    describe(name);
    if (!name || strcmp(name, "linux"))
        describe("linux");
    if (!name || strcmp(name, "xterm-kitty"))
        describe("xterm-kitty");
    puts("These are terminfo declarations. No physical keys were tested.");
    return 0;
}
