#include "alarmd.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

config_t g_cfg;
int g_shutdown;

static void usage(FILE *out, const char *argv0)
{
    fprintf(out,
            "Usage: %s [options]\n"
            "\n"
            "  -f, --foreground        run in foreground (default)\n"
            "  -d, --daemon            detach and run in background\n"
            "  -c, --config PATH       configuration file (default: %s)\n"
            "  -s, --socket PATH       control socket (default: %s)\n"
            "      --client-socket PATH client socket (default: %s)\n"
            "      --state PATH        state file (default: %s)\n"
            "      --log PATH          log file (default: %s)\n"
            "      --jobs-log PATH     job output log (default: %s)\n"
            "      --pidfile PATH      pid/lock file (default: %s)\n"
            "      --tz ZONE           timezone (default: config / Asia/Shanghai)\n"
            "      --no-wakelock       do not touch /sys/power/wake_lock\n"
            "  -v, --verbose           debug logging\n"
            "  -V, --version           print version\n"
            "  -h, --help              show this help\n",
            argv0, ALARMD_DEFAULT_CONFIG, ALARMD_DEFAULT_SOCKET,
            ALARMD_DEFAULT_CLIENT_SOCKET, ALARMD_DEFAULT_STATE,
            ALARMD_DEFAULT_LOG, ALARMD_DEFAULT_JOBS_LOG,
            ALARMD_DEFAULT_PID);
}

static void daemonize(void)
{
    pid_t pid;
    int fd;

    pid = fork();
    if (pid < 0) {
        perror("fork");
        exit(1);
    }
    if (pid > 0)
        _exit(0);

    if (setsid() < 0)
        _exit(1);

    pid = fork();
    if (pid < 0)
        _exit(1);
    if (pid > 0)
        _exit(0);

    if (chdir("/") != 0)
        _exit(1);

    fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        (void)dup2(fd, STDIN_FILENO);
        (void)dup2(fd, STDOUT_FILENO);
        (void)dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO)
            close(fd);
    }
}

static int apply_string(char *dst, size_t dst_len, const char *value,
                        const char *name)
{
    if (value == NULL)
        return 0;
    if (strlen(value) >= dst_len) {
        fprintf(stderr, "alarmd: %s too long\n", name);
        return -1;
    }
    snprintf(dst, dst_len, "%s", value);
    return 0;
}

static int g_pid_fd = -1;

static int pidfile_acquire(const char *path)
{
    int fd;
    char buf[32];

    if (path == NULL || path[0] == '\0')
        return 0;
    if (ensure_parent_dir(path) != 0)
        return -1;

    fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }

    if (ftruncate(fd, 0) != 0) {
        close(fd);
        return -1;
    }
    snprintf(buf, sizeof(buf), "%ld\n", (long)getpid());
    (void)write_full(fd, buf, strlen(buf));
    g_pid_fd = fd;
    return 0;
}

static void pidfile_release(void)
{
    if (g_pid_fd >= 0) {
        close(g_pid_fd);
        g_pid_fd = -1;
    }
}

int main(int argc, char **argv)
{
    const char *config_path = ALARMD_DEFAULT_CONFIG;
    const char *opt_socket = NULL;
    const char *opt_client_socket = NULL;
    const char *opt_state = NULL;
    const char *opt_log = NULL;
    const char *opt_jobs_log = NULL;
    const char *opt_pid_file = NULL;
    const char *opt_tz = NULL;
    int opt_no_wakelock = 0;
    int opt_verbose = 0;
    int opt_daemon = 0;
    char err[256];
    int rc;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];

        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            usage(stdout, argv[0]);
            return 0;
        }
        if (strcmp(arg, "-V") == 0 || strcmp(arg, "--version") == 0) {
            printf("alarmd %s\n", ALARMD_VERSION);
            return 0;
        }
        if (strcmp(arg, "-d") == 0 || strcmp(arg, "--daemon") == 0) {
            opt_daemon = 1;
            continue;
        }
        if (strcmp(arg, "-f") == 0 || strcmp(arg, "--foreground") == 0) {
            opt_daemon = 0;
            continue;
        }
        if (strcmp(arg, "-v") == 0 || strcmp(arg, "--verbose") == 0) {
            opt_verbose = 1;
            continue;
        }
        if (strcmp(arg, "--no-wakelock") == 0) {
            opt_no_wakelock = 1;
            continue;
        }
        if (strcmp(arg, "-c") == 0 || strcmp(arg, "--config") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "alarmd: %s needs a path\n", arg);
                return 2;
            }
            config_path = argv[i];
            continue;
        }
        if (strcmp(arg, "-s") == 0 || strcmp(arg, "--socket") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "alarmd: %s needs a path\n", arg);
                return 2;
            }
            opt_socket = argv[i];
            continue;
        }
        if (strcmp(arg, "--client-socket") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "alarmd: %s needs a path\n", arg);
                return 2;
            }
            opt_client_socket = argv[i];
            continue;
        }
        if (strcmp(arg, "--state") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "alarmd: %s needs a path\n", arg);
                return 2;
            }
            opt_state = argv[i];
            continue;
        }
        if (strcmp(arg, "--log") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "alarmd: %s needs a path\n", arg);
                return 2;
            }
            opt_log = argv[i];
            continue;
        }
        if (strcmp(arg, "--jobs-log") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "alarmd: %s needs a path\n", arg);
                return 2;
            }
            opt_jobs_log = argv[i];
            continue;
        }
        if (strcmp(arg, "--pidfile") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "alarmd: %s needs a path\n", arg);
                return 2;
            }
            opt_pid_file = argv[i];
            continue;
        }
        if (strcmp(arg, "--tz") == 0) {
            if (++i >= argc) {
                fprintf(stderr, "alarmd: %s needs a value\n", arg);
                return 2;
            }
            opt_tz = argv[i];
            continue;
        }

        fprintf(stderr, "alarmd: unknown option: %s\n", arg);
        usage(stderr, argv[0]);
        return 2;
    }

    config_defaults(&g_cfg);
    jobs_init();

    err[0] = '\0';
    if (config_load(&g_cfg, config_path, err, sizeof(err)) != 0)
        fprintf(stderr, "alarmd: %s (continuing with defaults)\n", err);

    if (apply_string(g_cfg.control_socket, sizeof(g_cfg.control_socket),
                     opt_socket, "socket") != 0 ||
        apply_string(g_cfg.client_socket, sizeof(g_cfg.client_socket),
                     opt_client_socket, "client socket") != 0 ||
        apply_string(g_cfg.state_path, sizeof(g_cfg.state_path),
                     opt_state, "state path") != 0 ||
        apply_string(g_cfg.log_path, sizeof(g_cfg.log_path),
                     opt_log, "log path") != 0 ||
        apply_string(g_cfg.jobs_log_path, sizeof(g_cfg.jobs_log_path),
                     opt_jobs_log, "jobs log path") != 0 ||
        apply_string(g_cfg.pid_file, sizeof(g_cfg.pid_file),
                     opt_pid_file, "pid file") != 0) {
        return 2;
    }
    if (opt_tz != NULL)
        snprintf(g_cfg.tz, sizeof(g_cfg.tz), "%s", opt_tz);
    if (opt_no_wakelock)
        g_cfg.no_wakelock = 1;
    if (opt_verbose)
        g_cfg.verbose = 1;
    config_set_timezone(&g_cfg);

    if (opt_daemon)
        daemonize();

    log_init(g_cfg.log_path, opt_daemon ? 0 : 1, g_cfg.verbose);
    if (pidfile_acquire(g_cfg.pid_file) != 0) {
        log_msg(ALOG_ERROR, "another instance is running (pid file %s)",
                g_cfg.pid_file);
        log_close();
        return 1;
    }
    log_msg(ALOG_INFO, "alarmd %s starting", ALARMD_VERSION);

    signal(SIGPIPE, SIG_IGN);

    if (exec_init(g_cfg.jobs_log_path) != 0) {
        log_msg(ALOG_ERROR, "exec_init failed");
        return 1;
    }

    if (wakelock_init(!g_cfg.no_wakelock) != 0 && !g_cfg.no_wakelock)
        log_msg(ALOG_WARN, "continuing without wake lock");

    if (timer_init() != 0) {
        log_msg(ALOG_ERROR, "timer_init failed");
        return 1;
    }
    log_msg(ALOG_INFO, "alarm capable: %d", timer_alarm_capable());

    if (state_load(&g_cfg) != 0)
        log_msg(ALOG_WARN, "state_load failed");

    if (ipc_init(&g_cfg) != 0) {
        log_msg(ALOG_ERROR, "ipc_init failed");
        return 1;
    }

    rc = loop_run(&g_cfg);

    exec_shutdown();
    loop_holds_clear();
    wakelock_shutdown();
    (void)state_save(&g_cfg);
    ipc_close();
    timer_close();
    exec_close();
    jobs_free_all();

    log_msg(ALOG_INFO, "alarmd stopped (rc=%d)", rc);
    pidfile_release();
    log_close();
    return rc == 0 ? 0 : 1;
}
