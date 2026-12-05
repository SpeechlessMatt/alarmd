#include "alarmd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static job_t g_jobs[ALARMD_MAX_JOBS];
static unsigned long g_next_id = 1;

void job_reset(job_t *job)
{
    if (job == NULL)
        return;
    free(job->command);
    job->command = NULL;
    memset(job, 0, sizeof(*job));
    job->notify_fd = -1;
}

void jobs_init(void)
{
    for (int i = 0; i < ALARMD_MAX_JOBS; i++) {
        memset(&g_jobs[i], 0, sizeof(g_jobs[i]));
        g_jobs[i].notify_fd = -1;
    }
    g_next_id = 1;
}

static int id_in_use(const char *id)
{
    return jobs_find(id) != NULL;
}

job_t *jobs_alloc(job_source source, const char *id_or_null)
{
    job_t *slot = NULL;
    char id[32];

    for (int i = 0; i < ALARMD_MAX_JOBS; i++) {
        if (g_jobs[i].id[0] == '\0') {
            slot = &g_jobs[i];
            break;
        }
    }
    if (slot == NULL)
        return NULL;

    if (id_or_null != NULL) {
        snprintf(id, sizeof(id), "%s", id_or_null);
        if (id[0] == '\0' || id_in_use(id))
            return NULL;
    } else {
        for (;;) {
            snprintf(id, sizeof(id), "%c%lu",
                     source == JOB_SOURCE_CONFIG ? 'c' : 'a', g_next_id++);
            if (!id_in_use(id))
                break;
        }
    }

    job_reset(slot);
    snprintf(slot->id, sizeof(slot->id), "%s", id);
    slot->source = source;
    slot->enabled = 1;
    slot->notify_fd = -1;
    return slot;
}

job_t *jobs_find(const char *id)
{
    if (id == NULL)
        return NULL;
    for (int i = 0; i < ALARMD_MAX_JOBS; i++) {
        if (g_jobs[i].id[0] != '\0' && strcmp(g_jobs[i].id, id) == 0)
            return &g_jobs[i];
    }
    return NULL;
}

void jobs_remove(job_t *job)
{
    if (job == NULL)
        return;
    if (job < g_jobs || job >= g_jobs + ALARMD_MAX_JOBS)
        return;
    job_reset(job);
}

void jobs_remove_source(job_source source)
{
    for (int i = 0; i < ALARMD_MAX_JOBS; i++) {
        if (g_jobs[i].id[0] != '\0' && g_jobs[i].source == source)
            job_reset(&g_jobs[i]);
    }
}

int jobs_count(void)
{
    int count = 0;

    for (int i = 0; i < ALARMD_MAX_JOBS; i++) {
        if (g_jobs[i].id[0] != '\0')
            count++;
    }
    return count;
}

job_t *jobs_next(job_t *prev)
{
    int start = 0;

    if (prev != NULL) {
        if (prev < g_jobs || prev >= g_jobs + ALARMD_MAX_JOBS)
            return NULL;
        start = (int)(prev - g_jobs) + 1;
    }

    for (int i = start; i < ALARMD_MAX_JOBS; i++) {
        if (g_jobs[i].id[0] != '\0')
            return &g_jobs[i];
    }
    return NULL;
}

int64_t jobs_next_deadline(void)
{
    int64_t next = -1;

    for (int i = 0; i < ALARMD_MAX_JOBS; i++) {
        if (g_jobs[i].id[0] == '\0' || !g_jobs[i].enabled)
            continue;
        if (next < 0 || g_jobs[i].deadline_ms < next)
            next = g_jobs[i].deadline_ms;
    }
    return next;
}

int jobs_owner_count(uid_t uid)
{
    int count = 0;

    for (int i = 0; i < ALARMD_MAX_JOBS; i++) {
        if (g_jobs[i].id[0] != '\0' && g_jobs[i].owner_uid == uid)
            count++;
    }
    return count;
}

void jobs_free_all(void)
{
    for (int i = 0; i < ALARMD_MAX_JOBS; i++)
        job_reset(&g_jobs[i]);
}
