#include "alarmd.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_config_path[ALARMD_MAX_PATH];

static int parse_bool(const char *value)
{
    return strcmp(value, "1") == 0 || strcmp(value, "true") == 0 ||
           strcmp(value, "yes") == 0 || strcmp(value, "on") == 0;
}

void config_defaults(config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->control_socket, sizeof(cfg->control_socket), "%s",
             ALARMD_DEFAULT_SOCKET);
    snprintf(cfg->client_socket, sizeof(cfg->client_socket), "%s",
             ALARMD_DEFAULT_CLIENT_SOCKET);
    cfg->client_gid = 0;

    cfg->hold_ms = 60000;
    cfg->max_hold_ms = 600000;
    cfg->client_max_hold_ms = 60000;
    cfg->catchup = CATCHUP_ONCE;
    cfg->grace_ms = 3600000;
    snprintf(cfg->tz, sizeof(cfg->tz), "Asia/Shanghai");

    cfg->max_jobs = ALARMD_MAX_JOBS;
    cfg->max_children = 4;
    cfg->job_timeout_ms = 600000;

    snprintf(cfg->state_path, sizeof(cfg->state_path), "%s",
             ALARMD_DEFAULT_STATE);
    snprintf(cfg->log_path, sizeof(cfg->log_path), "%s",
             ALARMD_DEFAULT_LOG);
    snprintf(cfg->jobs_log_path, sizeof(cfg->jobs_log_path), "%s",
             ALARMD_DEFAULT_JOBS_LOG);
    snprintf(cfg->pid_file, sizeof(cfg->pid_file), "%s",
             ALARMD_DEFAULT_PID);

    cfg->no_wakelock = 0;
    cfg->verbose = 0;
}

void config_set_timezone(const config_t *cfg)
{
    if (cfg->tz[0] != '\0') {
        setenv("TZ", cfg->tz, 1);
        tzset();
    }
}

static int parse_global(config_t *cfg, const char *key, const char *value,
                        char *err, size_t errlen)
{
    int64_t number;

    if (strcmp(key, "socket") == 0) {
        snprintf(cfg->control_socket, sizeof(cfg->control_socket), "%s", value);
    } else if (strcmp(key, "client_socket") == 0) {
        snprintf(cfg->client_socket, sizeof(cfg->client_socket), "%s", value);
    } else if (strcmp(key, "client_gid") == 0) {
        if (parse_i64(value, &number) != 0 || number < 0) {
            snprintf(err, errlen, "invalid client_gid");
            return -1;
        }
        cfg->client_gid = (gid_t)number;
    } else if (strcmp(key, "hold_ms") == 0) {
        if (parse_duration_ms(value, &cfg->hold_ms) != 0) {
            snprintf(err, errlen, "invalid hold_ms");
            return -1;
        }
    } else if (strcmp(key, "max_hold_ms") == 0) {
        if (parse_duration_ms(value, &cfg->max_hold_ms) != 0) {
            snprintf(err, errlen, "invalid max_hold_ms");
            return -1;
        }
    } else if (strcmp(key, "client_max_hold_ms") == 0) {
        if (parse_duration_ms(value, &cfg->client_max_hold_ms) != 0) {
            snprintf(err, errlen, "invalid client_max_hold_ms");
            return -1;
        }
    } else if (strcmp(key, "catchup") == 0) {
        if (strcmp(value, "once") == 0) {
            cfg->catchup = CATCHUP_ONCE;
        } else if (strcmp(value, "all") == 0) {
            cfg->catchup = CATCHUP_ALL;
        } else if (strcmp(value, "none") == 0) {
            cfg->catchup = CATCHUP_NONE;
        } else {
            snprintf(err, errlen, "catchup must be once|all|none");
            return -1;
        }
    } else if (strcmp(key, "grace_ms") == 0) {
        if (parse_duration_ms(value, &cfg->grace_ms) != 0) {
            snprintf(err, errlen, "invalid grace_ms");
            return -1;
        }
    } else if (strcmp(key, "tz") == 0) {
        snprintf(cfg->tz, sizeof(cfg->tz), "%s", value);
    } else if (strcmp(key, "max_jobs") == 0) {
        if (parse_i64(value, &number) != 0 || number < 1 ||
            number > ALARMD_MAX_JOBS) {
            snprintf(err, errlen, "max_jobs must be 1..%d", ALARMD_MAX_JOBS);
            return -1;
        }
        cfg->max_jobs = (int)number;
    } else if (strcmp(key, "max_children") == 0) {
        if (parse_i64(value, &number) != 0 || number < 1 ||
            number > ALARMD_MAX_CHILDREN) {
            snprintf(err, errlen, "max_children must be 1..%d",
                     ALARMD_MAX_CHILDREN);
            return -1;
        }
        cfg->max_children = (int)number;
    } else if (strcmp(key, "job_timeout_ms") == 0) {
        if (parse_duration_ms(value, &cfg->job_timeout_ms) != 0) {
            snprintf(err, errlen, "invalid job_timeout_ms");
            return -1;
        }
    } else if (strcmp(key, "state") == 0) {
        snprintf(cfg->state_path, sizeof(cfg->state_path), "%s", value);
    } else if (strcmp(key, "log") == 0) {
        snprintf(cfg->log_path, sizeof(cfg->log_path), "%s", value);
    } else if (strcmp(key, "jobs_log") == 0) {
        snprintf(cfg->jobs_log_path, sizeof(cfg->jobs_log_path), "%s", value);
    } else if (strcmp(key, "pid_file") == 0) {
        snprintf(cfg->pid_file, sizeof(cfg->pid_file), "%s", value);
    } else if (strcmp(key, "no_wakelock") == 0) {
        cfg->no_wakelock = parse_bool(value);
    } else {
        snprintf(err, errlen, "unknown key '%s'", key);
        return -1;
    }
    return 0;
}

static int parse_file(config_t *cfg, FILE *fp, int do_jobs,
                      char *err, size_t errlen)
{
    char line[ALARMD_MAX_LINE];

    while (fgets(line, sizeof(line), fp) != NULL) {
        char *eq;

        trim_ws(line);
        if (line[0] == '\0' || line[0] == '#')
            continue;

        if (!do_jobs) {
            eq = strchr(line, '=');
            if (eq == NULL)
                continue;
            *eq = '\0';
            char *key = line;
            char *value = eq + 1;
            trim_ws(key);
            trim_ws(value);
            if (parse_global(cfg, key, value, err, errlen) != 0)
                log_msg(ALOG_WARN, "config: %s", err);
            continue;
        }

        if (strncmp(line, "at ", 3) == 0 ||
            strncmp(line, "every ", 6) == 0 ||
            strncmp(line, "daily ", 6) == 0) {
            char kind[16];
            char spec[128];
            char *cursor = line;

            if (next_word(&cursor, kind, sizeof(kind)) == NULL ||
                next_word(&cursor, spec, sizeof(spec)) == NULL ||
                *cursor == '\0') {
                log_msg(ALOG_WARN, "config: malformed job line: %s", line);
                continue;
            }
            err[0] = '\0';
            if (schedule_add_config(kind, spec, cursor, err, errlen) != 0)
                log_msg(ALOG_WARN, "config: %s", err);
        } else {
            log_msg(ALOG_DEBUG, "config: ignoring line: %s", line);
        }
    }
    return 0;
}

int config_load(config_t *cfg, const char *path, char *err, size_t errlen)
{
    FILE *fp;

    if (err != NULL && errlen > 0)
        err[0] = '\0';

    if (path != g_config_path)
        snprintf(g_config_path, sizeof(g_config_path), "%s", path);
    jobs_remove_source(JOB_SOURCE_CONFIG);

    fp = fopen(path, "r");
    if (fp == NULL) {
        if (err != NULL && errlen > 0)
            snprintf(err, errlen, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }

    (void)parse_file(cfg, fp, 0, err, errlen);
    rewind(fp);
    (void)parse_file(cfg, fp, 1, err, errlen);
    fclose(fp);

    if (cfg->client_max_hold_ms > cfg->max_hold_ms)
        cfg->client_max_hold_ms = cfg->max_hold_ms;
    if (cfg->hold_ms > cfg->max_hold_ms)
        cfg->hold_ms = cfg->max_hold_ms;

    config_set_timezone(cfg);
    log_msg(ALOG_INFO, "config loaded from %s", path);
    return 0;
}

int config_reload(config_t *cfg, char *err, size_t errlen)
{
    int rc = config_load(cfg,
                         g_config_path[0] != '\0' ? g_config_path : ALARMD_DEFAULT_CONFIG,
                         err, errlen);

    schedule_rearm();
    return rc;
}
