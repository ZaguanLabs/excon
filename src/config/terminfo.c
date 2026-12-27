#include "config.h"
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool valid_terminfo_file(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    unsigned char hdr[12];
    ssize_t n = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= (off_t)sizeof hdr
                    ? read(fd, hdr, sizeof hdr)
                    : -1;
    close(fd);
    if (n != (ssize_t)sizeof hdr)
        return false;
    unsigned magic = (unsigned)hdr[0] | ((unsigned)hdr[1] << 8);
    return magic == 0x011au || magic == 0x021eu;
}

static bool probe_dir(const char *dir, const char *name)
{
    if (!dir || *dir != '/')
        return false;
    size_t dlen = strlen(dir);
    while (dlen > 1 && dir[dlen - 1] == '/')
        dlen--;
    unsigned char c = (unsigned char)name[0];
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%.*s/%c/%s", (int)dlen, dir, c, name);
    if (n > 0 && (size_t)n < sizeof path && valid_terminfo_file(path))
        return true;
    n = snprintf(path, sizeof path, "%.*s/%02x/%s", (int)dlen, dir, c, name);
    return n > 0 && (size_t)n < sizeof path && valid_terminfo_file(path);
}

static bool probe_system_dirs(const char *name)
{
    static const char *const dirs[] = {"/etc/terminfo", "/lib/terminfo", "/usr/share/terminfo"};
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++)
        if (probe_dir(dirs[i], name))
            return true;
    return false;
}

bool mc_terminfo_ok(const char *name)
{
    if (!name || !*name || (unsigned char)name[0] < 33 || (unsigned char)name[0] >= 127 ||
        strlen(name) >= 128 || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    const char *env = getenv("TERMINFO");
    if (env && *env && probe_dir(env, name))
        return true;
    const char *home = getenv("HOME");
    if (home && *home == '/') {
        char path[PATH_MAX];
        int n = snprintf(path, sizeof path, "%s/.terminfo", home);
        if (n > 0 && (size_t)n < sizeof path && probe_dir(path, name))
            return true;
    }
    const char *dirs = getenv("TERMINFO_DIRS");
    if (dirs) {
        const char *p = dirs;
        for (;;) {
            const char *sep = strchr(p, ':');
            size_t len = sep ? (size_t)(sep - p) : strlen(p);
            if (!len) {
                if (probe_system_dirs(name))
                    return true;
            } else if (len < PATH_MAX) {
                char dir[PATH_MAX];
                memcpy(dir, p, len);
                dir[len] = '\0';
                if (probe_dir(dir, name))
                    return true;
            }
            if (!sep)
                break;
            p = sep + 1;
        }
        return false;
    }
    return probe_system_dirs(name);
}
