#include "alarmd.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STATE_HEADER "# alarmd state v1"

int state_load(const config_t *cfg)
{
    FILE *fp;
    char line[ALARMD_MAX_LINE];
    int loaded = 0;

    fp = fopen(cfg->state_path, "r");
    if (fp == NULL) {
        if (errno != ENOENT)
            log_msg(ALOG_WARN, "cannot read state %s: %s", cfg->state_path,
                    strerror(errno));
        return 0;
    }

    while (fgets(line, sizeof(line), fp) != NULL) {
        char *cursor = line;
        char tag[8];
        char id[64];
        char deadline_text[32];
        char hold_text[32];
        char action[16];
        job_t *job;
        int64_t deadline;
        int64_t hold;

        trim_ws(line);
        if (line[0] == '\0' || line[0] == '#')
            continue;

        if (next_word(&cursor, tag, sizeof(tag)) == NULL ||
            strcmp(tag, "A") != 0)
            continue;
        if (next_word(&cursor, id, sizeof(id)) == NULL ||
            next_word(&cursor, deadline_text, sizeof(deadline_text)) == NULL ||
            next_word(&cursor, hold_text, sizeof(hold_text)) == NULL ||
            next_word(&cursor, action, sizeof(action)) == NULL)
            continue;

        if (strlen(id) >= sizeof(((job_t *)0)->id))
            continue;
        if (parse_i64(deadline_text, &deadline) != 0 ||
            parse_i64(hold_text, &hold) != 0)
            continue;

        job = jobs_alloc(JOB_SOURCE_RUNTIME, id);
        if (job == NULL)
            continue;

        job->kind = JOB_AT;
        job->deadline_ms = deadline;
        job->hold_ms = hold;
        job->owner_uid = 0;
        job->persistent = 1;
        job->enabled = 1;
        job->notify_fd = -1;

        if (strcmp(action, "exec") == 0) {
            if (*cursor == '\0' || strlen(cursor) >= ALARMD_MAX_COMMAND) {
                jobs_remove(job);
                continue;
            }
            job->action = ACTION_EXEC;
            job->command = xstrdup(cursor);
            if (job->command == NULL) {
                jobs_remove(job);
                continue;
            }
        } else if (strcmp(action, "signal") == 0) {
            char pid_text[32];
            char sig_text[32];
            int64_t pid_value;
            int signo;
            uint64_t starttime;

            if (next_word(&cursor, pid_text, sizeof(pid_text)) == NULL ||
                next_word(&cursor, sig_text, sizeof(sig_text)) == NULL)
                goto skip_job;
            if (parse_i64(pid_text, &pid_value) != 0 || pid_value <= 1 ||
                pid_value > 0x7fffffff)
                goto skip_job;
            if (signo_from_name(sig_text, &signo) != 0)
                goto skip_job;
            starttime = pid_starttime((pid_t)pid_value);
            if (starttime == 0) {
                log_msg(ALOG_WARN, "state: job %s target pid %ld gone; drop",
                        id, (long)pid_value);
                goto skip_job;
            }
            job->action = ACTION_SIGNAL;
            job->target_pid = (pid_t)pid_value;
            job->target_starttime = starttime;
            job->signo = signo;
        } else if (strcmp(action, "wake") == 0) {
            job->action = ACTION_WAKE;
        } else {
            goto skip_job;
        }

        loaded++;
        continue;

    skip_job:
        jobs_remove(job);
    }

    fclose(fp);
    if (loaded > 0)
        log_msg(ALOG_INFO, "state: loaded %d job(s) from %s", loaded,
                cfg->state_path);
    return 0;
}

int state_save(const config_t *cfg)
{
    char tmp[ALARMD_MAX_PATH + 8];
    FILE *fp;
    int rc = 0;

    if (cfg->state_path[0] == '\0')
        return -1;
    if (ensure_parent_dir(cfg->state_path) != 0)
        return -1;

    snprintf(tmp, sizeof(tmp), "%s.tmp", cfg->state_path);
    fp = fopen(tmp, "w");
    if (fp == NULL) {
        log_msg(ALOG_WARN, "cannot write state %s: %s", tmp, strerror(errno));
        return -1;
    }

    fprintf(fp, "%s\n", STATE_HEADER);

    for (job_t *job = jobs_next(NULL); job != NULL; job = jobs_next(job)) {
        if (!job->persistent || job->kind != JOB_AT)
            continue;

        switch (job->action) {
        case ACTION_EXEC:
            fprintf(fp, "A %s %lld %lld exec %s\n", job->id,
                    (long long)job->deadline_ms, (long long)job->hold_ms,
                    job->command != NULL ? job->command : "");
            break;
        case ACTION_SIGNAL:
            fprintf(fp, "A %s %lld %lld signal %ld %d\n", job->id,
                    (long long)job->deadline_ms, (long long)job->hold_ms,
                    (long)job->target_pid, job->signo);
            break;
        case ACTION_WAKE:
            fprintf(fp, "A %s %lld %lld wake\n", job->id,
                    (long long)job->deadline_ms, (long long)job->hold_ms);
            break;
        case ACTION_NOTIFY:
            break;
        }
    }

    if (fflush(fp) != 0 || fsync(fileno(fp)) != 0) {
        log_msg(ALOG_WARN, "cannot flush state %s: %s", tmp, strerror(errno));
        rc = -1;
    }
    if (fclose(fp) != 0)
        rc = -1;

    if (rc == 0) {
        if (rename(tmp, cfg->state_path) != 0) {
            log_msg(ALOG_WARN, "cannot rename state %s: %s", tmp,
                    strerror(errno));
            rc = -1;
        }
    }
    if (rc != 0)
        (void)unlink(tmp);
    return rc;
}
