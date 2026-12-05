#include "alarmd.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <unistd.h>

#define MAX_EVENTS 32

typedef struct {
    int64_t at_mono;
} hold_t;

static int g_epfd = -1;
static int g_sigfd = -1;
static hold_t g_holds[ALARMD_MAX_HOLDS];
static int g_hold_count;

static void watchdog_rearm(void);

int loop_epoll_add(int fd, uint32_t events)
{
    struct epoll_event ev;

    if (g_epfd < 0 || fd < 0)
        return -1;

    memset(&ev, 0, sizeof(ev));
    ev.events = events;
    ev.data.fd = fd;
    if (epoll_ctl(g_epfd, EPOLL_CTL_ADD, fd, &ev) != 0) {
        log_msg(ALOG_WARN, "epoll_ctl ADD fd=%d: %s", fd, strerror(errno));
        return -1;
    }
    return 0;
}

void loop_epoll_del(int fd)
{
    if (g_epfd < 0 || fd < 0)
        return;
    (void)epoll_ctl(g_epfd, EPOLL_CTL_DEL, fd, NULL);
}

static void holds_compact(void)
{
    int out = 0;

    for (int i = 0; i < g_hold_count; i++) {
        if (g_holds[i].at_mono != 0)
            g_holds[out++] = g_holds[i];
    }
    g_hold_count = out;
}

void loop_hold_add(int64_t hold_ms)
{
    int64_t now;

    if (hold_ms <= 0)
        return;

    if (g_hold_count >= ALARMD_MAX_HOLDS) {
        log_msg(ALOG_WARN, "hold table full; cannot keep awake for %lldms",
                (long long)hold_ms);
        return;
    }

    now = now_mono_ms();
    if (hold_ms > 24LL * 60 * 60 * 1000)
        hold_ms = 24LL * 60 * 60 * 1000;

    g_holds[g_hold_count].at_mono = now + hold_ms;
    g_hold_count++;
    wakelock_acquire();
    watchdog_rearm();
    log_msg(ALOG_DEBUG, "hold added: %lldms (count=%d)", (long long)hold_ms,
            g_hold_count);
}

void loop_holds_process(void)
{
    int64_t now = now_mono_ms();

    for (int i = 0; i < g_hold_count; i++) {
        if (g_holds[i].at_mono != 0 && g_holds[i].at_mono <= now) {
            g_holds[i].at_mono = 0;
            wakelock_release();
            log_msg(ALOG_DEBUG, "hold expired");
        }
    }
    holds_compact();
}

int64_t loop_holds_earliest(void)
{
    int64_t earliest = -1;

    for (int i = 0; i < g_hold_count; i++) {
        if (g_holds[i].at_mono == 0)
            continue;
        if (earliest < 0 || g_holds[i].at_mono < earliest)
            earliest = g_holds[i].at_mono;
    }
    return earliest;
}

void loop_holds_clear(void)
{
    for (int i = 0; i < g_hold_count; i++) {
        if (g_holds[i].at_mono != 0) {
            g_holds[i].at_mono = 0;
            wakelock_release();
        }
    }
    g_hold_count = 0;
}

static void watchdog_rearm(void)
{
    int64_t next = loop_holds_earliest();
    int64_t timeout = exec_earliest_timeout();

    if (timeout > 0 && (next < 0 || timeout < next))
        next = timeout;

    if (next < 0) {
        timer_disarm_watchdog();
        return;
    }
    if (timer_set_watchdog(next) != 0)
        log_msg(ALOG_WARN, "cannot arm watchdog for %lld", (long long)next);
}

void loop_request_shutdown(void)
{
    g_shutdown = 1;
}

static void handle_signal(void)
{
    for (;;) {
        struct signalfd_siginfo si;
        ssize_t n = read(g_sigfd, &si, sizeof(si));

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                return;
            log_msg(ALOG_WARN, "read signalfd: %s", strerror(errno));
            return;
        }
        if (n != (ssize_t)sizeof(si))
            return;

        switch (si.ssi_signo) {
        case SIGCHLD:
            exec_reap();
            watchdog_rearm();
            break;
        case SIGTERM:
        case SIGINT:
            log_msg(ALOG_INFO, "signal %u: shutting down", si.ssi_signo);
            g_shutdown = 1;
            break;
        case SIGHUP: {
            char err[160];
            err[0] = '\0';
            log_msg(ALOG_INFO, "SIGHUP: reloading configuration");
            if (config_reload(&g_cfg, err, sizeof(err)) != 0)
                log_msg(ALOG_WARN, "reload failed: %s", err);
            schedule_rearm();
            watchdog_rearm();
            break;
        }
        default:
            log_msg(ALOG_DEBUG, "ignored signal %u", si.ssi_signo);
            break;
        }
    }
}

static void add_fd(int fd, uint32_t events)
{
    if (fd >= 0)
        (void)loop_epoll_add(fd, events);
}

int loop_run(config_t *cfg)
{
    struct epoll_event events[MAX_EVENTS];
    sigset_t mask;

    (void)cfg;

    g_epfd = epoll_create1(EPOLL_CLOEXEC);
    if (g_epfd < 0) {
        log_msg(ALOG_ERROR, "epoll_create1: %s", strerror(errno));
        return -1;
    }

    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGHUP);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0) {
        log_msg(ALOG_ERROR, "sigprocmask: %s", strerror(errno));
        return -1;
    }

    g_sigfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if (g_sigfd < 0) {
        log_msg(ALOG_ERROR, "signalfd: %s", strerror(errno));
        return -1;
    }

    add_fd(g_sigfd, EPOLLIN);
    add_fd(timer_boot_fd(), EPOLLIN);
    add_fd(timer_realtime_fd(), EPOLLIN);
    add_fd(timer_watchdog_fd(), EPOLLIN);
    add_fd(ipc_control_fd(), EPOLLIN);
    add_fd(ipc_client_fd(), EPOLLIN);

    schedule_rearm();
    watchdog_rearm();

    while (!g_shutdown) {
        int n = epoll_wait(g_epfd, events, MAX_EVENTS, -1);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            log_msg(ALOG_ERROR, "epoll_wait: %s", strerror(errno));
            break;
        }

        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;

            if (fd == g_sigfd) {
                handle_signal();
            } else if (fd == timer_boot_fd()) {
                /* Drain a pending clock change before acting on the old
                 * wall-clock mapping. */
                (void)timer_handle_realtime();
                if (timer_read_boot() > 0) {
                    schedule_process(now_wall_ms());
                    schedule_rearm();
                    watchdog_rearm();
                }
            } else if (fd == timer_realtime_fd()) {
                if (timer_handle_realtime()) {
                    schedule_process(now_wall_ms());
                    schedule_rearm();
                    watchdog_rearm();
                }
            } else if (fd == timer_watchdog_fd()) {
                (void)timer_read_watchdog();
                loop_holds_process();
                exec_process_timeouts(now_mono_ms());
                watchdog_rearm();
            } else if (fd == ipc_control_fd() || fd == ipc_client_fd()) {
                ipc_accept(fd);
            } else if (ipc_is_client(fd)) {
                ipc_handle_client(fd);
            } else {
                log_msg(ALOG_DEBUG, "unhandled epoll fd %d", fd);
            }
        }
    }

    log_msg(ALOG_INFO, "event loop stopped");
    return 0;
}
