#include "config.h"
#include <term.h>
#include <unistd.h>

bool mc_terminfo_ok(const char *name)
{
    int err = 0;
    if (!name || !*name || setupterm(name, STDOUT_FILENO, &err) != 0 || err != 1)
        return false;
    del_curterm(cur_term);
    return true;
}
