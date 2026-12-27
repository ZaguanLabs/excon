#include "check.h"
#include "config/config.h"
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
         "screensaver=ssvr --palette glacier --gap\nscreensaver_timeout=1m30s\n"),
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
        "screensaver=ssvr\nscreensaver_timeout=4s\n",
        "screensaver=ssvr\nscreensaver_timeout=86401s\n",
        "screensaver=ssvr\nscreensaver_timeout=5m5m\n",
        "screensaver=ssvr\nscreensaver_timeout=1m30\n",
        "screensaver=   \nscreensaver_timeout=30s\n"};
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
                  !strcmp(config.screensaver, "ssvr --palette glacier --gap") &&
                  config.screensaver_timeout == 90);
    }
    /* Verify additional timeout formats: off, 0, plain seconds, minutes, hours. */
    const struct {
        const char *line;
        int expected;
    } durations[] = {
        {"screensaver=ssvr\nscreensaver_timeout=off\n", 0},
        {"screensaver=ssvr\nscreensaver_timeout=0\n", 0},
        {"screensaver=ssvr\nscreensaver_timeout=300\n", 300},
        {"screensaver=ssvr\nscreensaver_timeout=45s\n", 45},
        {"screensaver=ssvr\nscreensaver_timeout=5m\n", 300},
        {"screensaver=ssvr\nscreensaver_timeout=1h\n", 3600},
        {"screensaver=ssvr\nscreensaver_timeout=2h15m5s\n", 8105},
    };
    for (size_t i = 0; i < sizeof durations / sizeof *durations; i++) {
        CHECK(mc_config_read(&config, true));
        CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0);
        size_t n = strlen(durations[i].line);
        CHECK(write(fd, durations[i].line, n) == (ssize_t)n);
        CHECK(mc_config_parse(&config, name));
        CHECK(config.screensaver_timeout == durations[i].expected);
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
    close(fd);
    unlink(name);
    return 0;
}
