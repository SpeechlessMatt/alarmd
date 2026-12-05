/*
 * probe_timerfd: verify CLOCK_BOOTTIME_ALARM timerfd + optional suspend/resume.
 *
 * This binary must run as root (CAP_WAKE_ALARM).
 *
 *   probe_timerfd --seconds 3
 *       Arm an alarm timer 3 seconds out, wait for it, print clocks.
 *       Does NOT suspend the device.
 *
 *   probe_timerfd --suspend 10 [--state mem|freeze]
 *       Arm the alarm 10 seconds out, then write /sys/power/state.
 *       The device suspends; the alarm timer should wake it.
 *       WARNING: the whole device suspends. Run from tmux/screen or with
 *       nohup, because the SSH connection may drop.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/timerfd.h>

static int64_t clock_ms(clockid_t id)
{
    struct timespec ts;

    if (clock_gettime(id, &ts) != 0)
        return -1;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)ts.tv_nsec / 1000000;
}

static void print_clocks(const char *tag)
{
    printf("%s: wall=%lld boot=%lld mono=%lld\n",
           tag,
           (long long)clock_ms(CLOCK_REALTIME),
           (long long)clock_ms(CLOCK_BOOTTIME),
           (long long)clock_ms(CLOCK_MONOTONIC));
}

static int arm_absolute(int fd, int seconds, int64_t *deadline_out)
{
    struct itimerspec its;
    int64_t deadline = clock_ms(CLOCK_BOOTTIME) + (int64_t)seconds * 1000;

    if (deadline < 0)
        return -1;

    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = (time_t)(deadline / 1000);
    its.it_value.tv_nsec = (long)((deadline % 1000) * 1000000);

    if (timerfd_settime(fd, TFD_TIMER_ABSTIME, &its, NULL) != 0)
        return -1;

    if (deadline_out != NULL)
        *deadline_out = deadline;
    return 0;
}

int main(int argc, char **argv)
{
    int suspend = 0;
    int seconds = 3;
    const char *state = "mem";
    int fd;
    uint64_t expirations = 0;
    ssize_t n;
    int64_t deadline = 0;
    int64_t wall_before, boot_before, mono_before;
    int64_t wall_after, boot_after, mono_after;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--suspend") == 0) {
            suspend = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-')
                seconds = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--seconds") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--seconds needs a value\n");
                return 2;
            }
            seconds = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--state") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "--state needs a value\n");
                return 2;
            }
            state = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0) {
            printf("usage: %s [--seconds N] [--suspend [N]] [--state mem|freeze]\n",
                   argv[0]);
            return 0;
        } else {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    if (seconds <= 0 || seconds > 3600) {
        fprintf(stderr, "refusing seconds=%d (1..3600)\n", seconds);
        return 2;
    }

    print_clocks("before");
    wall_before = clock_ms(CLOCK_REALTIME);
    boot_before = clock_ms(CLOCK_BOOTTIME);
    mono_before = clock_ms(CLOCK_MONOTONIC);

    fd = timerfd_create(CLOCK_BOOTTIME_ALARM, TFD_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr,
                "timerfd_create(CLOCK_BOOTTIME_ALARM) failed: %s (errno=%d)\n",
                strerror(errno), errno);
        if (errno == EPERM)
            fprintf(stderr, "hint: need root with CAP_WAKE_ALARM\n");
        return 1;
    }
    printf("timerfd_create(CLOCK_BOOTTIME_ALARM): OK (fd=%d)\n", fd);

    if (arm_absolute(fd, seconds, &deadline) != 0) {
        fprintf(stderr, "timerfd_settime failed: %s (errno=%d)\n",
                strerror(errno), errno);
        close(fd);
        return 1;
    }
    printf("armed: +%ds (absolute boot_ms=%lld)\n", seconds,
           (long long)deadline);

    if (suspend) {
        int sfd = open("/sys/power/state", O_WRONLY);

        printf("suspending: /sys/power/state <- \"%s\"\n", state);
        fflush(stdout);

        if (sfd < 0) {
            fprintf(stderr, "open /sys/power/state failed: %s\n",
                    strerror(errno));
        } else {
            n = write(sfd, state, strlen(state));
            if (n < 0)
                fprintf(stderr, "write /sys/power/state failed: %s\n",
                        strerror(errno));
            else
                printf("resumed: write(/sys/power/state) returned %zd\n", n);
            close(sfd);
        }
        fflush(stdout);
    }

    do {
        n = read(fd, &expirations, sizeof(expirations));
    } while (n < 0 && errno == EINTR);

    if (n != (ssize_t)sizeof(expirations)) {
        fprintf(stderr, "read timerfd failed: %s (errno=%d, n=%zd)\n",
                strerror(errno), errno, n);
        close(fd);
        return 1;
    }

    wall_after = clock_ms(CLOCK_REALTIME);
    boot_after = clock_ms(CLOCK_BOOTTIME);
    mono_after = clock_ms(CLOCK_MONOTONIC);

    printf("timerfd fired: expirations=%llu\n",
           (unsigned long long)expirations);
    printf("after: wall=%lld boot=%lld mono=%lld\n",
           (long long)wall_after, (long long)boot_after, (long long)mono_after);
    printf("delta_ms: wall=%lld boot=%lld mono=%lld\n",
           (long long)(wall_after - wall_before),
           (long long)(boot_after - boot_before),
           (long long)(mono_after - mono_before));

    close(fd);
    return 0;
}
