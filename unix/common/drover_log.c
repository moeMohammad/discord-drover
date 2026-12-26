#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "drover_log.h"
#include "drover_config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static bool g_log_enabled = false;
static int g_log_fd = -1;

void drover_log_init(void) {
    const char *env_enable = drover_raw_getenv("DROVER_LOG");
    const char *env_file = drover_raw_getenv("DROVER_LOG_FILE");

    if (env_file && env_file[0] != '\0') {
        int fd = open(env_file, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        if (fd >= 0) {
            g_log_fd = fd;
            g_log_enabled = true;
            return;
        }
    }

    if (env_enable && (strcmp(env_enable, "1") == 0 ||
                       strcmp(env_enable, "true") == 0 ||
                       strcmp(env_enable, "TRUE") == 0)) {
        g_log_fd = STDERR_FILENO;
        g_log_enabled = true;
    }
}

bool drover_log_enabled(void) {
    return g_log_enabled;
}

void drover_logf(const char *fmt, ...) {
    if (!g_log_enabled || g_log_fd < 0) {
        return;
    }

    int saved_errno = errno;
    char buf[1024];

    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_now;
    localtime_r(&ts.tv_sec, &tm_now);

    int prefix = snprintf(
        buf, sizeof(buf), "[%02d:%02d:%02d.%03ld][drover][pid=%d] ",
        tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec, ts.tv_nsec / 1000000L,
        (int)getpid());
    if (prefix < 0) {
        errno = saved_errno;
        return;
    }

    size_t off = (size_t)prefix;
    if (off >= sizeof(buf) - 2) {
        off = sizeof(buf) - 2;
    }

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + off, sizeof(buf) - off - 1, fmt, ap);
    va_end(ap);

    if (n > 0) {
        size_t added = (size_t)n;
        if (off + added >= sizeof(buf) - 1) {
            off = sizeof(buf) - 2;
        } else {
            off += added;
        }
    }
    buf[off++] = '\n';

    /* Single write(2) is atomic on O_APPEND/stderr and fork-safe without a mutex. */
    ssize_t ignored = write(g_log_fd, buf, off);
    (void)ignored;

    errno = saved_errno;
}
