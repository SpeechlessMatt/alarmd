#include "alarmd.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *err, size_t errlen, const char *msg)
{
    if (err != NULL && errlen > 0)
        snprintf(err, errlen, "%s", msg);
}

static int64_t clamp_hold(int64_t hold, int is_control)
{
    int64_t max_hold = is_control ? g_cfg.max_hold_ms : g_cfg.client_max_hold_ms;

    if (hold < 0)
        hold = 0;
    if (max_hold > 0 && hold > max_hold)
        hold = max_hold;
    return hold;
}

int action_parse(const char *text, job_t *job, int is_control,
                 char *err, size_t errlen)
{
    char buf[ALARMD_MAX_LINE];
    char *rest;
    char *verb;

    if (text == NULL || *text == '\0') {
        set_err(err, errlen, "missing action");
        return -1;
    }

    snprintf(buf, sizeof(buf), "%s", text);
    trim_ws(buf);
    if (buf[0] == '\0') {
        set_err(err, errlen, "missing action");
        return -1;
    }

    verb = buf;
    rest = strchr(buf, ' ');
    if (rest != NULL) {
        *rest = '\0';
        rest++;
        while (*rest == ' ')
            rest++;
    }

    if (strcmp(verb, "exec") == 0) {
        if (!is_control) {
            set_err(err, errlen, "exec is only allowed on the control socket");
            return -1;
        }
        if (rest == NULL || *rest == '\0') {
            set_err(err, errlen, "exec needs a command");
            return -1;
        }
        if (strlen(rest) >= ALARMD_MAX_COMMAND) {
            set_err(err, errlen, "command too long");
            return -1;
        }
        if (strchr(rest, '\n') != NULL || strchr(rest, '\t') != NULL) {
            set_err(err, errlen, "command must be a single line without tabs");
            return -1;
        }
        job->action = ACTION_EXEC;
        job->command = xstrdup(rest);
        if (job->command == NULL) {
            set_err(err, errlen, "out of memory");
            return -1;
        }
        job->hold_ms = 0;
        return 0;
    }

    if (strcmp(verb, "signal") == 0) {
        char *pid_text;
        char *sig_text;
        int64_t pid_value;
        int signo;
        uint64_t starttime;

        if (!is_control) {
            set_err(err, errlen, "signal is only allowed on the control socket");
            return -1;
        }
        if (rest == NULL) {
            set_err(err, errlen, "signal needs <pid> <signo>");
            return -1;
        }
        pid_text = rest;
        sig_text = strchr(rest, ' ');
        if (sig_text == NULL) {
            set_err(err, errlen, "signal needs <pid> <signo>");
            return -1;
        }
        *sig_text++ = '\0';
        while (*sig_text == ' ')
            sig_text++;
        trim_ws(pid_text);
        trim_ws(sig_text);

        if (parse_i64(pid_text, &pid_value) != 0 || pid_value <= 1 ||
            pid_value > 0x7fffffff) {
            set_err(err, errlen, "invalid pid");
            return -1;
        }
        if (signo_from_name(sig_text, &signo) != 0) {
            set_err(err, errlen, "invalid signal");
            return -1;
        }
        starttime = pid_starttime((pid_t)pid_value);
        if (starttime == 0) {
            set_err(err, errlen, "pid does not exist");
            return -1;
        }

        job->action = ACTION_SIGNAL;
        job->target_pid = (pid_t)pid_value;
        job->target_starttime = starttime;
        job->signo = signo;
        job->hold_ms = clamp_hold(g_cfg.hold_ms, is_control);
        return 0;
    }

    if (strcmp(verb, "notify") == 0) {
        if (rest != NULL && *rest != '\0') {
            set_err(err, errlen, "notify takes no arguments");
            return -1;
        }
        job->action = ACTION_NOTIFY;
        job->hold_ms = clamp_hold(g_cfg.hold_ms, is_control);
        return 0;
    }

    if (strcmp(verb, "wake") == 0) {
        int64_t hold = g_cfg.hold_ms;

        if (rest != NULL && *rest != '\0') {
            if (strncmp(rest, "hold=", 5) != 0 ||
                parse_duration_ms(rest + 5, &hold) != 0) {
                set_err(err, errlen, "wake syntax: wake [hold=<duration>]");
                return -1;
            }
        }
        job->action = ACTION_WAKE;
        job->hold_ms = clamp_hold(hold, is_control);
        return 0;
    }

    set_err(err, errlen, "unknown action (expected exec/signal/notify/wake)");
    return -1;
}

int action_execute(job_t *job)
{
    if (job == NULL)
        return -1;

    switch (job->action) {
    case ACTION_EXEC:
        return exec_spawn(job);

    case ACTION_SIGNAL: {
        char name[64];

        if (pid_starttime(job->target_pid) != job->target_starttime) {
            snprintf(name, sizeof(name), "%s", signo_name(job->signo));
            log_msg(ALOG_WARN,
                    "job %s: pid %ld is gone or reused; skip %s",
                    job->id, (long)job->target_pid, name);
            return -1;
        }
        if (kill(job->target_pid, job->signo) != 0) {
            log_msg(ALOG_WARN, "job %s: kill(%ld, %s): %s", job->id,
                    (long)job->target_pid, signo_name(job->signo),
                    strerror(errno));
            return -1;
        }
        log_msg(ALOG_INFO, "job %s: sent %s to pid %ld", job->id,
                signo_name(job->signo), (long)job->target_pid);
        loop_hold_add(job->hold_ms);
        return 0;
    }

    case ACTION_NOTIFY: {
        char line[ALARMD_MAX_LINE];
        int len;

        if (job->notify_fd < 0) {
            log_msg(ALOG_WARN, "job %s: no notify connection", job->id);
            return -1;
        }
        len = snprintf(line, sizeof(line), "DUE id=%s at=%lld\n",
                       job->id, (long long)job->deadline_ms);
        if (len < 0 || (size_t)len >= sizeof(line))
            return -1;
        if (write_full(job->notify_fd, line, (size_t)len) != 0) {
            log_msg(ALOG_WARN, "job %s: notify write failed: %s",
                    job->id, strerror(errno));
            return -1;
        }
        log_msg(ALOG_INFO, "job %s: notified fd %d", job->id, job->notify_fd);
        loop_hold_add(job->hold_ms);
        return 0;
    }

    case ACTION_WAKE:
        log_msg(ALOG_INFO, "job %s: wake hold %lldms", job->id,
                (long long)job->hold_ms);
        loop_hold_add(job->hold_ms);
        return 0;
    }

    return -1;
}
