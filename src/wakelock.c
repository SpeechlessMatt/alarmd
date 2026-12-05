#include "alarmd.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define WAKELOCK_PATH   "/sys/power/wake_lock"
#define WAKEUNLOCK_PATH "/sys/power/wake_unlock"
#define WAKELOCK_NAME   "alarmd"

static int g_enabled;
static int g_held;
static int g_warned;

static int write_file(const char *path, const char *text)
{
    int fd;
    int rc;

    fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    rc = write_full(fd, text, strlen(text));
    close(fd);
    return rc;
}

int wakelock_init(int enabled)
{
    if (!enabled) {
        log_msg(ALOG_WARN, "wake lock disabled by configuration");
        g_enabled = 0;
        return 0;
    }

    {
        int probe = open(WAKELOCK_PATH, O_WRONLY | O_CLOEXEC);
        if (probe < 0) {
            log_msg(ALOG_WARN, "cannot open %s: %s; wake lock disabled",
                    WAKELOCK_PATH, strerror(errno));
            g_enabled = 0;
            return -1;
        }
        close(probe);
    }

    /* Clear a lock left behind by a previous crash. */
    if (write_file(WAKEUNLOCK_PATH, WAKELOCK_NAME) != 0 && errno != ENOENT)
        log_msg(ALOG_DEBUG, "stale wake lock cleanup: %s", strerror(errno));

    g_enabled = 1;
    g_held = 0;
    log_msg(ALOG_INFO, "wake lock enabled (%s)", WAKELOCK_PATH);
    return 0;
}

void wakelock_shutdown(void)
{
    wakelock_force_release();
    g_enabled = 0;
}

void wakelock_acquire(void)
{
    if (!g_enabled)
        return;

    if (g_held == 0) {
        if (write_file(WAKELOCK_PATH, WAKELOCK_NAME) != 0) {
            if (!g_warned) {
                log_msg(ALOG_WARN, "acquire wake lock failed: %s",
                        strerror(errno));
                g_warned = 1;
            }
            g_enabled = 0;
            return;
        }
    }
    g_held++;
}

void wakelock_release(void)
{
    if (!g_enabled)
        return;
    if (g_held <= 0)
        return;
    g_held--;
    if (g_held == 0) {
        if (write_file(WAKEUNLOCK_PATH, WAKELOCK_NAME) != 0)
            log_msg(ALOG_WARN, "release wake lock failed: %s",
                    strerror(errno));
    }
}

void wakelock_force_release(void)
{
    if (!g_enabled)
        return;
    if (write_file(WAKEUNLOCK_PATH, WAKELOCK_NAME) != 0)
        log_msg(ALOG_DEBUG, "force release wake lock: %s", strerror(errno));
    g_held = 0;
}

int wakelock_is_held(void)
{
    return g_held > 0;
}
