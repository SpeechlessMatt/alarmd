#include "alarmd.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/timerfd.h>
#include <unistd.h>

static int g_boot_fd = -1;
static int g_realtime_fd = -1;
static int g_watchdog_fd = -1;
static int g_alarm_capable;

static int make_timer(clockid_t id)
{
    return timerfd_create(id, TFD_CLOEXEC | TFD_NONBLOCK);
}

static int arm_ms(int fd, int64_t ms, int flags)
{
    struct itimerspec its;

    if (ms <= 0)
        ms = 1;

    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = (time_t)(ms / 1000);
    its.it_value.tv_nsec = (long)((ms % 1000) * 1000000);

    if (timerfd_settime(fd, flags, &its, NULL) != 0) {
        log_msg(ALOG_WARN, "timerfd_settime(fd=%d, ms=%lld): %s",
                fd, (long long)ms, strerror(errno));
        return -1;
    }
    return 0;
}

static void disarm(int fd)
{
    struct itimerspec its;

    memset(&its, 0, sizeof(its));
    (void)timerfd_settime(fd, 0, &its, NULL);
}

static int arm_realtime_far(void)
{
    int64_t far = now_wall_ms() + 10LL * 365 * 24 * 60 * 60 * 1000;

    return arm_ms(g_realtime_fd, far,
                  TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET);
}

int timer_init(void)
{
    g_boot_fd = make_timer(CLOCK_BOOTTIME_ALARM);
    if (g_boot_fd < 0 && errno == EPERM) {
        log_msg(ALOG_WARN,
                "CLOCK_BOOTTIME_ALARM unavailable (%s); falling back to "
                "CLOCK_BOOTTIME (will NOT wake the device)",
                strerror(errno));
        g_boot_fd = make_timer(CLOCK_BOOTTIME);
        g_alarm_capable = 0;
    } else if (g_boot_fd >= 0) {
        g_alarm_capable = 1;
    }

    if (g_boot_fd < 0) {
        log_msg(ALOG_ERROR, "timerfd_create(CLOCK_BOOTTIME*): %s",
                strerror(errno));
        return -1;
    }

    g_realtime_fd = make_timer(CLOCK_REALTIME);
    if (g_realtime_fd < 0) {
        log_msg(ALOG_ERROR, "timerfd_create(CLOCK_REALTIME): %s",
                strerror(errno));
        return -1;
    }

    g_watchdog_fd = make_timer(CLOCK_MONOTONIC);
    if (g_watchdog_fd < 0) {
        log_msg(ALOG_ERROR, "timerfd_create(CLOCK_MONOTONIC): %s",
                strerror(errno));
        return -1;
    }

    if (arm_realtime_far() != 0)
        return -1;

    log_msg(ALOG_INFO, "timers ready: alarm_capable=%d boot_fd=%d realtime_fd=%d",
            g_alarm_capable, g_boot_fd, g_realtime_fd);
    return 0;
}

void timer_close(void)
{
    if (g_boot_fd >= 0) {
        close(g_boot_fd);
        g_boot_fd = -1;
    }
    if (g_realtime_fd >= 0) {
        close(g_realtime_fd);
        g_realtime_fd = -1;
    }
    if (g_watchdog_fd >= 0) {
        close(g_watchdog_fd);
        g_watchdog_fd = -1;
    }
}

int timer_boot_fd(void)
{
    return g_boot_fd;
}

int timer_realtime_fd(void)
{
    return g_realtime_fd;
}

int timer_watchdog_fd(void)
{
    return g_watchdog_fd;
}

int timer_alarm_capable(void)
{
    return g_alarm_capable;
}

int timer_set_boot_deadline(int64_t wall_ms)
{
    int64_t boot_now = now_boot_ms();
    int64_t boot_deadline = boot_now + (wall_ms - now_wall_ms());

    if (boot_deadline <= boot_now)
        boot_deadline = boot_now + 1;

    return arm_ms(g_boot_fd, boot_deadline, TFD_TIMER_ABSTIME);
}

void timer_disarm_boot(void)
{
    disarm(g_boot_fd);
}

int timer_read_boot(void)
{
    uint64_t expirations;
    ssize_t n;

    n = read(g_boot_fd, &expirations, sizeof(expirations));
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        if (errno == EINTR)
            return 0;
        log_msg(ALOG_WARN, "read boot timer: %s", strerror(errno));
        return -1;
    }
    if (n != (ssize_t)sizeof(expirations))
        return -1;
    log_msg(ALOG_DEBUG, "boot timer fired (%llu)",
            (unsigned long long)expirations);
    return 1;
}

int timer_handle_realtime(void)
{
    uint64_t expirations;
    ssize_t n;

    n = read(g_realtime_fd, &expirations, sizeof(expirations));
    if (n == (ssize_t)sizeof(expirations)) {
        (void)arm_realtime_far();
        return 0;
    }
    if (n < 0 && errno == ECANCELED) {
        log_msg(ALOG_DEBUG, "wall clock changed; recomputing deadlines");
        (void)arm_realtime_far();
        return 1;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        return 0;

    if (n < 0)
        log_msg(ALOG_WARN, "read realtime timer: %s", strerror(errno));
    (void)arm_realtime_far();
    return 0;
}

int timer_set_watchdog(int64_t mono_ms)
{
    int64_t now = now_mono_ms();

    if (mono_ms <= now)
        mono_ms = now + 1;
    return arm_ms(g_watchdog_fd, mono_ms, TFD_TIMER_ABSTIME);
}

void timer_disarm_watchdog(void)
{
    disarm(g_watchdog_fd);
}

int timer_read_watchdog(void)
{
    uint64_t expirations;
    ssize_t n;

    n = read(g_watchdog_fd, &expirations, sizeof(expirations));
    if (n == (ssize_t)sizeof(expirations))
        return 1;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        return 0;
    if (n < 0)
        log_msg(ALOG_WARN, "read watchdog timer: %s", strerror(errno));
    return 0;
}
