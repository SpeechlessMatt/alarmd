#include "alarmd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ALARMD_MAX_CATCHUP 8

static void set_err(char *err, size_t errlen, const char *msg)
{
    if (err != NULL && errlen > 0)
        snprintf(err, errlen, "%s", msg);
}

job_t *schedule_create(job_kind kind, int64_t deadline_ms, int64_t interval_ms,
                       int hour, int minute, const char *action_text,
                       int is_control, uid_t owner_uid, job_source source,
                       char *err, size_t errlen)
{
    job_t *job;

    if (jobs_count() >= g_cfg.max_jobs) {
        set_err(err, errlen, "job limit reached");
        return NULL;
    }

    job = jobs_alloc(source, NULL);
    if (job == NULL) {
        set_err(err, errlen, "no free job slot");
        return NULL;
    }

    job->kind = kind;
    job->deadline_ms = deadline_ms;
    job->interval_ms = interval_ms;
    job->hour = hour;
    job->minute = minute;
    job->owner_uid = owner_uid;
    job->source = source;
    job->persistent = 0;
    job->last_run_ms = 0;

    if (action_parse(action_text, job, is_control, err, errlen) != 0) {
        jobs_remove(job);
        return NULL;
    }

    if (source == JOB_SOURCE_CONFIG && job->action == ACTION_NOTIFY) {
        set_err(err, errlen, "notify is not allowed in the config file");
        jobs_remove(job);
        return NULL;
    }

    /* Only root-registered, non-notify one-shot jobs survive a restart. */
    if (source == JOB_SOURCE_RUNTIME && kind == JOB_AT &&
        (job->action == ACTION_EXEC || job->action == ACTION_WAKE) &&
        owner_uid == 0)
        job->persistent = 1;

    log_msg(ALOG_INFO, "added job %s kind=%d action=%d owner=%lu next=%lld",
            job->id, (int)job->kind, (int)job->action,
            (unsigned long)job->owner_uid, (long long)job->deadline_ms);
    return job;
}

int schedule_add_config(const char *kind, const char *time_spec,
                        const char *action_text, char *err, size_t errlen)
{
    int64_t deadline = 0;
    int64_t interval = 0;
    int hour = 0;
    int minute = 0;
    job_t *job;

    if (strcmp(kind, "at") == 0) {
        if (parse_wall_time(time_spec, &deadline) != 0) {
            set_err(err, errlen, "invalid at time");
            return -1;
        }
        job = schedule_create(JOB_AT, deadline, 0, 0, 0, action_text, 1, 0,
                              JOB_SOURCE_CONFIG, err, errlen);
    } else if (strcmp(kind, "every") == 0) {
        if (parse_duration_ms(time_spec, &interval) != 0 || interval <= 0) {
            set_err(err, errlen, "invalid every duration");
            return -1;
        }
        job = schedule_create(JOB_EVERY, now_wall_ms() + interval, interval,
                              0, 0, action_text, 1, 0, JOB_SOURCE_CONFIG,
                              err, errlen);
    } else if (strcmp(kind, "daily") == 0) {
        if (parse_hhmm(time_spec, &hour, &minute) != 0) {
            set_err(err, errlen, "invalid daily time (HH:MM)");
            return -1;
        }
        if (next_daily_ms(hour, minute, now_wall_ms(), &deadline) != 0) {
            set_err(err, errlen, "cannot compute next daily time");
            return -1;
        }
        job = schedule_create(JOB_DAILY, deadline, 0, hour, minute,
                              action_text, 1, 0, JOB_SOURCE_CONFIG,
                              err, errlen);
    } else {
        set_err(err, errlen, "unknown job kind");
        return -1;
    }

    if (job == NULL)
        return -1;
    return 0;
}

int schedule_advance(job_t *job, int64_t now_ms)
{
    if (job == NULL)
        return -1;

    switch (job->kind) {
    case JOB_AT:
        job->enabled = 0;
        return 0;

    case JOB_EVERY:
        if (job->interval_ms <= 0) {
            job->enabled = 0;
            return -1;
        }
        job->deadline_ms = job->deadline_ms + job->interval_ms;
        while (job->deadline_ms <= now_ms)
            job->deadline_ms += job->interval_ms;
        return 0;

    case JOB_DAILY: {
        int64_t next;
        if (next_daily_ms(job->hour, job->minute, now_ms, &next) != 0) {
            job->enabled = 0;
            return -1;
        }
        job->deadline_ms = next;
        return 0;
    }
    }
    return -1;
}

static int compare_jobs(const void *a, const void *b)
{
    const job_t *ja = *(const job_t *const *)a;
    const job_t *jb = *(const job_t *const *)b;

    if (ja->deadline_ms < jb->deadline_ms)
        return -1;
    if (ja->deadline_ms > jb->deadline_ms)
        return 1;
    return 0;
}

static int catchup_runs(const job_t *job, int64_t now_ms)
{
    int64_t missed;

    if (g_cfg.catchup == CATCHUP_NONE)
        return 0;
    if (g_cfg.catchup == CATCHUP_ONCE)
        return 1;
    if (job->kind == JOB_AT)
        return 1;

    if (job->interval_ms > 0)
        missed = 1 + (now_ms - job->deadline_ms) / job->interval_ms;
    else
        missed = 1;

    if (missed < 1)
        missed = 1;
    if (missed > ALARMD_MAX_CATCHUP)
        missed = ALARMD_MAX_CATCHUP;
    return (int)missed;
}

void schedule_process(int64_t now_ms)
{
    job_t *due[ALARMD_MAX_JOBS];
    int ndue = 0;
    int state_dirty = 0;

    for (job_t *job = jobs_next(NULL); job != NULL; job = jobs_next(job)) {
        if (job->enabled && job->deadline_ms <= now_ms)
            due[ndue++] = job;
    }
    if (ndue == 0)
        return;

    qsort(due, (size_t)ndue, sizeof(due[0]), compare_jobs);

    for (int i = 0; i < ndue; i++) {
        job_t *job = due[i];
        int runs;

        if (now_ms - job->deadline_ms > g_cfg.grace_ms) {
            if (job->kind == JOB_AT) {
                log_msg(ALOG_WARN, "job %s expired beyond grace; dropping",
                        job->id);
                if (job->persistent)
                    state_dirty = 1;
                jobs_remove(job);
                continue;
            }
            log_msg(ALOG_INFO, "job %s missed beyond grace; skipping ahead",
                    job->id);
            if (schedule_advance(job, now_ms) != 0)
                jobs_remove(job);
            continue;
        }

        runs = catchup_runs(job, now_ms);
        for (int r = 0; r < runs; r++) {
            if (!job->enabled)
                break;
            (void)action_execute(job);
        }

        job->last_run_ms = now_ms;

        if (job->kind == JOB_AT) {
            if (job->persistent)
                state_dirty = 1;
            jobs_remove(job);
            continue;
        }

        if (schedule_advance(job, now_ms) != 0) {
            log_msg(ALOG_WARN, "job %s has no next deadline; removing", job->id);
            jobs_remove(job);
        }
    }

    if (state_dirty)
        (void)state_save(&g_cfg);
}

void schedule_rearm(void)
{
    int64_t next = jobs_next_deadline();

    if (next < 0) {
        timer_disarm_boot();
        return;
    }
    if (timer_set_boot_deadline(next) != 0)
        log_msg(ALOG_WARN, "cannot arm boot timer for %lld",
                (long long)next);
}
