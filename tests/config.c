#include "check.h"
#include "config/config.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void)
{
    struct mc_config config;
    CHECK(mc_config_read(&config, true));
    char name[] = "/tmp/mc-config.XXXXXX";
    int fd = mkstemp(name);
    CHECK(fd >= 0);
    const char *tests[] = {
        ("# user\nbackend=text\nlayout=no\nvariant=nodeadkeys\nfont_size=14\nhistory_mib=2\n"
         "screensaver=exconsaver --palette glacier --gap\nscreensaver_timeout=1m30s\n"),
        "backend=fbdev",
        "layout=../../data",
        "variant=../bad",
        "font_size=99999999999",
        "history_mib=0",
        "history_lines=10001",
        "copy_key=v",
        "repeat_hz=0",
        "bogus=1",
        "paste_key=foo",
        "screensaver_timeout=5m\n",
        "screensaver=exconsaver\nscreensaver_timeout=4s\n",
        "screensaver=exconsaver\nscreensaver_timeout=86401s\n",
        "screensaver=exconsaver\nscreensaver_timeout=5m5m\n",
        "screensaver=exconsaver\nscreensaver_timeout=1m30\n",
        "screensaver=   \nscreensaver_timeout=30s\n",
        "screensaver_lock=maybe\n",
        "lock_key=l\n",
        "lock_key=ctrl+ctrl+l\n",
        "lock_key=ctrl+alt+f1\n",
        "lock_key=ctrl+shift+c\n",
        "lock_key=ctrl+0\n",
        "lock_key=ctrl+bogus\n",
        "screensaver_lock_delay=86401s\n",
        "screensaver_lock_delay=1m30\n",
        "screensaver_lock_delay=bad\n",
        "tab_bar=top\n",
        "tab_bar=1\n"};
    for (size_t i = 0; i < sizeof tests / sizeof *tests; i++) {
        CHECK(mc_config_read(&config, true));
        CHECK(!config.from_file);
        CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0);
        size_t n = strlen(tests[i]);
        CHECK(write(fd, tests[i], n) == (ssize_t)n);
        CHECK(mc_config_parse(&config, name) == (i == 0));
        if (!i)
            CHECK(config.from_file && config.backend == MC_TEXT && config.pixels == 14 &&
                  !strcmp(config.layout, "no") && !strcmp(config.variant, "nodeadkeys") &&
                  !strcmp(config.screensaver, "exconsaver --palette glacier --gap") &&
                  config.screensaver_timeout == 90);
    }
    /* Verify additional timeout formats: off, 0, plain seconds, minutes, hours. */
    const struct {
        const char *line;
        int expected;
    } durations[] = {
        {"screensaver=exconsaver\nscreensaver_timeout=off\n", 0},
        {"screensaver=exconsaver\nscreensaver_timeout=0\n", 0},
        {"screensaver=exconsaver\nscreensaver_timeout=300\n", 300},
        {"screensaver=exconsaver\nscreensaver_timeout=45s\n", 45},
        {"screensaver=exconsaver\nscreensaver_timeout=5m\n", 300},
        {"screensaver=exconsaver\nscreensaver_timeout=1h\n", 3600},
        {"screensaver=exconsaver\nscreensaver_timeout=2h15m5s\n", 8105},
    };
    for (size_t i = 0; i < sizeof durations / sizeof *durations; i++) {
        CHECK(mc_config_read(&config, true));
        CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0);
        size_t n = strlen(durations[i].line);
        CHECK(write(fd, durations[i].line, n) == (ssize_t)n);
        CHECK(mc_config_parse(&config, name));
        CHECK(config.screensaver_timeout == durations[i].expected);
    }
    /* Verify lock_key, screensaver_lock, screensaver_lock_delay, and tab_bar defaults & parsing. */
    CHECK(mc_config_read(&config, true));
    CHECK(config.tab_bar == MC_TAB_BAR_AUTO);
    const struct {
        const char *line;
        int expected;
    } tab_bars[] = {
        {"tab_bar=auto\n", MC_TAB_BAR_AUTO},
        {"tab_bar=always\n", MC_TAB_BAR_ALWAYS},
        {"tab_bar=never\n", MC_TAB_BAR_NEVER},
    };
    for (size_t i = 0; i < sizeof tab_bars / sizeof *tab_bars; i++) {
        CHECK(mc_config_read(&config, true));
        CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0);
        size_t n = strlen(tab_bars[i].line);
        CHECK(write(fd, tab_bars[i].line, n) == (ssize_t)n);
        CHECK(mc_config_parse(&config, name));
        CHECK((int)config.tab_bar == tab_bars[i].expected);
    }
    CHECK(mc_config_read(&config, true));
    CHECK(config.screensaver_lock && config.screensaver_lock_delay == 0 &&
          config.lock_mods == (4u | 2u) && config.lock_sym == 'l' &&
          !strcmp(config.lock_key, "ctrl+alt+l"));
    const struct {
        const char *line;
        unsigned mods;
        uint32_t sym;
        const char *norm;
        bool slock;
        int ldelay;
    } locks[] = {
        {"lock_key=Ctrl-Alt-l\nscreensaver_lock=false\nscreensaver_lock_delay=30s\n", 4u | 2u, 'l',
         "ctrl+alt+l", false, 30},
        {"lock_key=super+l\nscreensaver_lock=yes\nscreensaver_lock_delay=1m30s\n", 8u, 'l',
         "super+l", true, 90},
        {"lock_key=ctrl+shift+k\nscreensaver_lock_delay=1s\n", 4u | 1u, 'k', "ctrl+shift+k", true,
         1},
        {"lock_key=alt+pause\nscreensaver_lock_delay=off\n", 2u, 0xff13u, "alt+pause", true, 0},
        {"lock_key=super+f12\nscreensaver_lock_delay=15\n", 8u, 0xffc9u, "super+f12", true, 15},
        {"lock_key=off\n", 0u, 0u, "off", true, 0},
    };
    for (size_t i = 0; i < sizeof locks / sizeof *locks; i++) {
        CHECK(mc_config_read(&config, true));
        CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0);
        size_t n = strlen(locks[i].line);
        CHECK(write(fd, locks[i].line, n) == (ssize_t)n);
        CHECK(mc_config_parse(&config, name));
        CHECK(config.lock_mods == locks[i].mods && config.lock_sym == locks[i].sym &&
              !strcmp(config.lock_key, locks[i].norm) && config.screensaver_lock == locks[i].slock &&
              config.screensaver_lock_delay == locks[i].ldelay);
    }
    /* World-writable configuration files and symlinks must be refused. */
    CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0);
    CHECK(write(fd, "backend=text\n", 13) == 13);
    CHECK(fchmod(fd, 0666) == 0);
    CHECK(!mc_config_parse(&config, name));
    CHECK(fchmod(fd, 0600) == 0);
    char link_path[64];
    snprintf(link_path, sizeof link_path, "%s.link", name);
    CHECK(symlink(name, link_path) == 0);
    CHECK(!mc_config_parse(&config, link_path));
    unlink(link_path);
    CHECK(mc_terminfo_ok("linux"));
    CHECK(!mc_terminfo_ok("excon-does-not-exist-xyz"));
    CHECK(!mc_terminfo_ok("../linux"));
    CHECK(!mc_terminfo_ok(""));

    /* Verify direct terminfo validation across legacy/extended magic, bad files, and TERMINFO. */
    char ti_dir[] = "/tmp/mc-ti-XXXXXX";
    CHECK(mkdtemp(ti_dir));
    char ti_sub[128], ti_file[160];
    snprintf(ti_sub, sizeof ti_sub, "%s/z", ti_dir);
    CHECK(mkdir(ti_sub, 0700) == 0);
    snprintf(ti_file, sizeof ti_file, "%s/ztest", ti_sub);
    unsigned char hdr[12] = {0x1a, 0x01};
    int tfd = open(ti_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(tfd >= 0 && write(tfd, hdr, sizeof hdr) == (ssize_t)sizeof hdr && close(tfd) == 0);
    CHECK(setenv("TERMINFO", ti_dir, 1) == 0);
    CHECK(mc_terminfo_ok("ztest"));
    CHECK(mc_terminfo_ok("linux")); /* falls through to system dirs when absent from TERMINFO */
    /* Extended 32-bit terminfo magic (0x021e). */
    hdr[0] = 0x1e;
    hdr[1] = 0x02;
    tfd = open(ti_file, O_WRONLY | O_TRUNC, 0600);
    CHECK(tfd >= 0 && write(tfd, hdr, sizeof hdr) == (ssize_t)sizeof hdr && close(tfd) == 0);
    CHECK(mc_terminfo_ok("ztest"));
    /* Corrupt magic must be rejected. */
    hdr[0] = 0xde;
    hdr[1] = 0xad;
    tfd = open(ti_file, O_WRONLY | O_TRUNC, 0600);
    CHECK(tfd >= 0 && write(tfd, hdr, sizeof hdr) == (ssize_t)sizeof hdr && close(tfd) == 0);
    CHECK(!mc_terminfo_ok("ztest"));
    unsetenv("TERMINFO");
    unlink(ti_file);
    rmdir(ti_sub);
    rmdir(ti_dir);

    close(fd);
    unlink(name);
    return 0;
}
