#ifndef ALARMD_H
#define ALARMD_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALARMD_VERSION "0.1.2"

#define ALARMD_MAX_JOBS       256
#define ALARMD_MAX_CLIENTS    32
#define ALARMD_MAX_CHILDREN   16
#define ALARMD_MAX_HOLDS      64
#define ALARMD_MAX_LINE       4096
#define ALARMD_MAX_COMMAND    3072
#define ALARMD_MAX_PATH       512

#define ALARMD_DEFAULT_CONFIG        "/etc/alarmd.conf"
#define ALARMD_DEFAULT_SOCKET        "/run/alarmd.sock"
#define ALARMD_DEFAULT_CLIENT_SOCKET "/run/alarmd/client.sock"
#define ALARMD_DEFAULT_STATE         "/var/lib/alarmd/state"
#define ALARMD_DEFAULT_LOG           "/var/log/alarmd/alarmd.log"
#define ALARMD_DEFAULT_JOBS_LOG      "/var/log/alarmd/jobs.log"
#define ALARMD_DEFAULT_PID           "/run/alarmd.pid"

typedef enum {
    JOB_AT = 0,
    JOB_EVERY,
    JOB_DAILY
} job_kind;

typedef enum {
    ACTION_EXEC = 0,
    ACTION_SIGNAL,
    ACTION_NOTIFY,
    ACTION_WAKE
} action_kind;

typedef enum {
    CATCHUP_ONCE = 0,
    CATCHUP_ALL,
    CATCHUP_NONE
} catchup_policy;

typedef enum {
    JOB_SOURCE_CONFIG = 0,
    JOB_SOURCE_RUNTIME
} job_source;

typedef enum {
    ALOG_ERROR = 0,
    ALOG_WARN,
    ALOG_INFO,
    ALOG_DEBUG
} log_level;

typedef struct {
    char id[32];
    job_kind kind;
    action_kind action;
    job_source source;

    int64_t deadline_ms;      /* next wall-clock deadline */
    int64_t interval_ms;      /* JOB_EVERY */
    int hour;                 /* JOB_DAILY */
    int minute;               /* JOB_DAILY */

    char *command;            /* ACTION_EXEC */

    pid_t target_pid;         /* ACTION_SIGNAL */
    uint64_t target_starttime;
    int signo;                /* ACTION_SIGNAL */

    int notify_fd;            /* ACTION_NOTIFY: client connection, -1 if none */
    uid_t owner_uid;
    int64_t hold_ms;          /* ACTION_WAKE / post-action keep-awake */
    int64_t last_run_ms;
    int enabled;
    int persistent;           /* save JOB_AT to state file */
} job_t;

typedef struct {
    char control_socket[ALARMD_MAX_PATH];
    char client_socket[ALARMD_MAX_PATH];
    gid_t client_gid;

    int64_t hold_ms;
    int64_t max_hold_ms;
    int64_t client_max_hold_ms;
    catchup_policy catchup;
    int64_t grace_ms;
    char tz[64];

    int max_jobs;
    int max_children;
    int64_t job_timeout_ms;

    char state_path[ALARMD_MAX_PATH];
    char log_path[ALARMD_MAX_PATH];
    char pid_file[ALARMD_MAX_PATH];
    char jobs_log_path[ALARMD_MAX_PATH];

    int no_wakelock;
    int verbose;
} config_t;

/* Global configuration (defined in main.c). */
extern config_t g_cfg;
extern int g_shutdown;

/* ---------- util.c ---------- */

const char *alarmd_version(void);

int64_t clock_ms(clockid_t id);
int64_t now_wall_ms(void);
int64_t now_boot_ms(void);
int64_t now_mono_ms(void);

void format_wall_ms(int64_t ms, char *buf, size_t n);
int parse_duration_ms(const char *s, int64_t *out);
int parse_wall_time(const char *s, int64_t *out);
int parse_hhmm(const char *s, int *hour, int *minute);
int next_daily_ms(int hour, int minute, int64_t after_ms, int64_t *out);
int signo_from_name(const char *s, int *out);
const char *signo_name(int sig);
uint64_t pid_starttime(pid_t pid);
int ensure_parent_dir(const char *path);
int write_full(int fd, const char *buf, size_t len);
char *xstrdup(const char *s);
void trim_ws(char *s);
int parse_i64(const char *s, int64_t *out);
char *next_word(char **cursor, char *out, size_t out_len);

/* ---------- log.c ---------- */

void log_init(const char *path, int foreground, int verbose);
void log_close(void);
void log_msg(log_level level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
const char *log_level_name(log_level level);

/* ---------- wakelock.c ---------- */

int wakelock_init(int enabled);
void wakelock_shutdown(void);
void wakelock_acquire(void);
void wakelock_release(void);
void wakelock_force_release(void);
int wakelock_is_held(void);

/* ---------- timer.c ---------- */

int timer_init(void);
void timer_close(void);
int timer_boot_fd(void);
int timer_realtime_fd(void);
int timer_watchdog_fd(void);
int timer_alarm_capable(void);

int timer_set_boot_deadline(int64_t wall_ms);
void timer_disarm_boot(void);
int timer_read_boot(void);
int timer_handle_realtime(void); /* returns 1 if clock changed */

int timer_set_watchdog(int64_t mono_ms);
void timer_disarm_watchdog(void);
int timer_read_watchdog(void);

/* ---------- jobs.c ---------- */

void jobs_init(void);
job_t *jobs_alloc(job_source source, const char *id_or_null);
job_t *jobs_find(const char *id);
void jobs_remove(job_t *job);
void jobs_remove_source(job_source source);
int jobs_count(void);
job_t *jobs_next(job_t *prev);
int64_t jobs_next_deadline(void);
int jobs_owner_count(uid_t uid);
void jobs_free_all(void);
void job_reset(job_t *job);

/* ---------- schedule.c ---------- */

int schedule_add_config(const char *kind, const char *time_spec,
                        const char *action_text, char *err, size_t errlen);
job_t *schedule_create(job_kind kind, int64_t deadline_ms, int64_t interval_ms,
                       int hour, int minute, const char *action_text,
                       int is_control, uid_t owner_uid, job_source source,
                       char *err, size_t errlen);
void schedule_process(int64_t now_ms);
void schedule_rearm(void);
int schedule_advance(job_t *job, int64_t now_ms);

/* ---------- action.c ---------- */

int action_parse(const char *text, job_t *job, int is_control,
                 char *err, size_t errlen);
int action_execute(job_t *job);

/* ---------- exec.c ---------- */

int exec_init(const char *jobs_log_path);
void exec_close(void);
int exec_spawn(const job_t *job);
void exec_reap(void);
void exec_process_timeouts(int64_t now_mono);
int64_t exec_earliest_timeout(void);
int exec_running(void);
void exec_shutdown(void);

/* ---------- ipc.c ---------- */

int ipc_init(const config_t *cfg);
void ipc_close(void);
int ipc_control_fd(void);
int ipc_client_fd(void);
int ipc_is_client(int fd);
void ipc_accept(int listen_fd);
void ipc_handle_client(int fd);
void ipc_cancel_notify_jobs(int fd);

/* ---------- config.c ---------- */

void config_defaults(config_t *cfg);
int config_load(config_t *cfg, const char *path, char *err, size_t errlen);
int config_reload(config_t *cfg, char *err, size_t errlen);
void config_set_timezone(const config_t *cfg);

/* ---------- state.c ---------- */

int state_load(const config_t *cfg);
int state_save(const config_t *cfg);

/* ---------- loop.c ---------- */

int loop_epoll_add(int fd, uint32_t events);
void loop_epoll_del(int fd);
void loop_hold_add(int64_t hold_ms);
void loop_holds_process(void);
int64_t loop_holds_earliest(void);
void loop_holds_clear(void);
void loop_request_shutdown(void);
int loop_run(config_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* ALARMD_H */
