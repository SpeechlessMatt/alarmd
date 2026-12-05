#include "alarmd.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef struct {
    pid_t pid;
    char job_id[32];
    int64_t started_mono;
    int64_t timeout_at; /* 0 = no timeout */
} child_t;

static child_t g_children[ALARMD_MAX_CHILDREN];
static int g_child_count;
static char g_jobs_log[ALARMD_MAX_PATH];

int exec_init(const char *jobs_log_path)
{
    snprintf(g_jobs_log, sizeof(g_jobs_log), "%s",
             jobs_log_path != NULL ? jobs_log_path : ALARMD_DEFAULT_JOBS_LOG);
    if (ensure_parent_dir(g_jobs_log) != 0)
        log_msg(ALOG_WARN, "cannot create directory for %s", g_jobs_log);
    return 0;
}

static child_t *find_child(pid_t pid)
{
    for (int i = 0; i < ALARMD_MAX_CHILDREN; i++) {
        if (g_children[i].pid == pid)
            return &g_children[i];
    }
    return NULL;
}

static void remove_child(child_t *child)
{
    if (child == NULL)
        return;
    child->pid = 0;
    child->job_id[0] = '\0';
    child->timeout_at = 0;
    g_child_count--;
}

int exec_spawn(const job_t *job)
{
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    sigset_t empty_mask;
    pid_t pid = 0;
    int rc;
    child_t *child = NULL;

    if (job == NULL || job->command == NULL)
        return -1;
    if (g_child_count >= g_cfg.max_children) {
        log_msg(ALOG_WARN, "job %s: max children (%d) reached; skipping",
                job->id, g_cfg.max_children);
        return -1;
    }

    for (int i = 0; i < ALARMD_MAX_CHILDREN; i++) {
        if (g_children[i].pid == 0) {
            child = &g_children[i];
            break;
        }
    }
    if (child == NULL) {
        log_msg(ALOG_WARN, "job %s: no free child slot", job->id);
        return -1;
    }

    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&attr);

    if (posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, g_jobs_log,
                                         O_WRONLY | O_CREAT | O_APPEND, 0644) != 0 ||
        posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, g_jobs_log,
                                         O_WRONLY | O_CREAT | O_APPEND, 0644) != 0) {
        log_msg(ALOG_WARN, "job %s: cannot redirect output", job->id);
        posix_spawn_file_actions_destroy(&fa);
        posix_spawnattr_destroy(&attr);
        return -1;
    }

    sigemptyset(&empty_mask);
    posix_spawnattr_setsigmask(&attr, &empty_mask);
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK);

    {
        char *argv[4];
        argv[0] = (char *)"/bin/sh";
        argv[1] = (char *)"-c";
        argv[2] = (char *)job->command;
        argv[3] = NULL;

        log_msg(ALOG_INFO, "job %s: spawn: %s", job->id, job->command);
        rc = posix_spawn(&pid, "/bin/sh", &fa, &attr, argv, environ);
    }

    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);

    if (rc != 0) {
        log_msg(ALOG_WARN, "job %s: posix_spawn failed: %s", job->id,
                strerror(rc));
        return -1;
    }

    child->pid = pid;
    snprintf(child->job_id, sizeof(child->job_id), "%s", job->id);
    child->started_mono = now_mono_ms();
    child->timeout_at = 0;
    if (g_cfg.job_timeout_ms > 0)
        child->timeout_at = child->started_mono + g_cfg.job_timeout_ms;
    g_child_count++;

    wakelock_acquire();
    log_msg(ALOG_INFO, "job %s: pid %ld started", job->id, (long)pid);
    return 0;
}

void exec_reap(void)
{
    for (;;) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        child_t *child;

        if (pid <= 0)
            return;

        child = find_child(pid);
        if (child == NULL) {
            log_msg(ALOG_DEBUG, "reaped unknown pid %ld", (long)pid);
            continue;
        }

        if (WIFEXITED(status)) {
            log_msg(ALOG_INFO, "job %s: pid %ld exit=%d", child->job_id,
                    (long)pid, WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            log_msg(ALOG_WARN, "job %s: pid %ld killed by %s", child->job_id,
                    (long)pid, signo_name(WTERMSIG(status)));
        } else {
            log_msg(ALOG_INFO, "job %s: pid %ld status=0x%x", child->job_id,
                    (long)pid, status);
        }

        remove_child(child);
        wakelock_release();
    }
}

void exec_process_timeouts(int64_t now_mono)
{
    for (int i = 0; i < ALARMD_MAX_CHILDREN; i++) {
        child_t *child = &g_children[i];

        if (child->pid == 0 || child->timeout_at == 0 ||
            child->timeout_at > now_mono)
            continue;

        log_msg(ALOG_WARN, "job %s: pid %ld timed out; killing",
                child->job_id, (long)child->pid);
        if (kill(-child->pid, SIGKILL) != 0)
            (void)kill(child->pid, SIGKILL);
        child->timeout_at = 0;
    }
}

int64_t exec_earliest_timeout(void)
{
    int64_t earliest = -1;

    for (int i = 0; i < ALARMD_MAX_CHILDREN; i++) {
        if (g_children[i].pid == 0 || g_children[i].timeout_at == 0)
            continue;
        if (earliest < 0 || g_children[i].timeout_at < earliest)
            earliest = g_children[i].timeout_at;
    }
    return earliest;
}

int exec_running(void)
{
    return g_child_count;
}

void exec_shutdown(void)
{
    for (int i = 0; i < ALARMD_MAX_CHILDREN; i++) {
        if (g_children[i].pid != 0)
            (void)kill(-g_children[i].pid, SIGTERM);
    }

    if (g_child_count > 0)
        usleep(300 * 1000);

    for (int i = 0; i < ALARMD_MAX_CHILDREN; i++) {
        if (g_children[i].pid != 0)
            (void)kill(-g_children[i].pid, SIGKILL);
    }

    for (;;) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        child_t *child;
        if (pid <= 0)
            break;
        child = find_child(pid);
        if (child != NULL) {
            remove_child(child);
            wakelock_release();
        }
    }
}

void exec_close(void)
{
    g_jobs_log[0] = '\0';
}
