#include "alarmd.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

const char *alarmd_version(void)
{
    return ALARMD_VERSION;
}

int64_t clock_ms(clockid_t id)
{
    struct timespec ts;

    if (clock_gettime(id, &ts) != 0)
        return -1;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)ts.tv_nsec / 1000000;
}

int64_t now_wall_ms(void)
{
    return clock_ms(CLOCK_REALTIME);
}

int64_t now_boot_ms(void)
{
    return clock_ms(CLOCK_BOOTTIME);
}

int64_t now_mono_ms(void)
{
    return clock_ms(CLOCK_MONOTONIC);
}

void format_wall_ms(int64_t ms, char *buf, size_t n)
{
    time_t secs;
    struct tm tm;
    char date[64];

    if (n == 0)
        return;
    if (ms < 0) {
        snprintf(buf, n, "?");
        return;
    }

    secs = (time_t)(ms / 1000);
    if (localtime_r(&secs, &tm) == NULL) {
        snprintf(buf, n, "?");
        return;
    }
    if (strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &tm) == 0) {
        snprintf(buf, n, "?");
        return;
    }
    snprintf(buf, n, "%s.%03d", date, (int)(ms % 1000));
}

int parse_i64(const char *s, int64_t *out)
{
    char *end = NULL;
    long long value;

    if (s == NULL || *s == '\0')
        return -1;
    errno = 0;
    value = strtoll(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0')
        return -1;
    *out = (int64_t)value;
    return 0;
}

int parse_duration_ms(const char *s, int64_t *out)
{
    char *end = NULL;
    long long value;
    int64_t mult = 1;

    if (s == NULL || *s == '\0')
        return -1;

    errno = 0;
    value = strtoll(s, &end, 10);
    if (errno != 0 || end == s || value < 0)
        return -1;

    if (*end == '\0') {
        mult = 1; /* bare number = milliseconds */
    } else if (strcmp(end, "ms") == 0) {
        mult = 1;
    } else if (strcmp(end, "s") == 0) {
        mult = 1000;
    } else if (strcmp(end, "m") == 0) {
        mult = 60 * 1000;
    } else if (strcmp(end, "h") == 0) {
        mult = 60 * 60 * 1000;
    } else if (strcmp(end, "d") == 0) {
        mult = 24 * 60 * 60 * 1000;
    } else {
        return -1;
    }

    if (value > (LLONG_MAX / mult))
        return -1;
    *out = (int64_t)value * mult;
    return 0;
}

int parse_hhmm(const char *s, int *hour, int *minute)
{
    int h = 0;
    int m = 0;

    if (s == NULL || sscanf(s, "%d:%d", &h, &m) != 2)
        return -1;
    if (h < 0 || h > 23 || m < 0 || m > 59)
        return -1;
    *hour = h;
    *minute = m;
    return 0;
}

int next_daily_ms(int hour, int minute, int64_t after_ms, int64_t *out)
{
    time_t now_secs = (time_t)(after_ms / 1000);
    struct tm base;

    if (localtime_r(&now_secs, &base) == NULL)
        return -1;

    for (int day = 0; day < 8; day++) {
        struct tm cand = base;
        time_t when;

        cand.tm_mday = base.tm_mday + day;
        cand.tm_hour = hour;
        cand.tm_min = minute;
        cand.tm_sec = 0;
        cand.tm_isdst = -1;

        when = mktime(&cand);
        if (when == (time_t)-1)
            continue;

        int64_t ms = (int64_t)when * 1000;
        if (ms > after_ms) {
            *out = ms;
            return 0;
        }
    }
    return -1;
}

int parse_wall_time(const char *s, int64_t *out)
{
    int64_t value;

    if (s == NULL || *s == '\0')
        return -1;

    if (s[0] == '+') {
        int64_t delta;
        if (parse_duration_ms(s + 1, &delta) != 0)
            return -1;
        *out = now_wall_ms() + delta;
        return 0;
    }

    /* 13+ digit integers are treated as epoch milliseconds. */
    if (isdigit((unsigned char)s[0]) && strlen(s) >= 13) {
        if (parse_i64(s, &value) == 0 && value > 1000000000000LL) {
            *out = value;
            return 0;
        }
    }

    {
        struct tm tm;
        time_t when;
        size_t len = strlen(s);

        memset(&tm, 0, sizeof(tm));
        tm.tm_isdst = -1;

        if (len == 10 && s[4] == '-' && s[7] == '-') {
            if (sscanf(s, "%4d-%2d-%2d", &tm.tm_year, &tm.tm_mon,
                       &tm.tm_mday) != 3)
                return -1;
            tm.tm_year -= 1900;
            tm.tm_mon -= 1;
        } else if (len == 16 && s[4] == '-' && s[7] == '-' &&
                   (s[10] == ' ' || s[10] == 'T') && s[13] == ':') {
            if (sscanf(s, "%4d-%2d-%2d%*c%2d:%2d",
                       &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                       &tm.tm_hour, &tm.tm_min) != 5)
                return -1;
            tm.tm_year -= 1900;
            tm.tm_mon -= 1;
        } else if (len == 19 && s[4] == '-' && s[7] == '-' &&
                   (s[10] == ' ' || s[10] == 'T') && s[13] == ':') {
            if (sscanf(s, "%4d-%2d-%2d%*c%2d:%2d:%2d",
                       &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                       &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6)
                return -1;
            tm.tm_year -= 1900;
            tm.tm_mon -= 1;
        } else if (len == 5 && s[2] == ':') {
            int hour;
            int minute;
            if (parse_hhmm(s, &hour, &minute) != 0)
                return -1;
            return next_daily_ms(hour, minute, now_wall_ms(), out);
        } else {
            return -1;
        }

        when = mktime(&tm);
        if (when == (time_t)-1)
            return -1;
        *out = (int64_t)when * 1000;
        return 0;
    }
}

struct sig_name {
    const char *name;
    int number;
};

static const struct sig_name g_sig_names[] = {
    {"SIGHUP", SIGHUP},   {"SIGINT", SIGINT},   {"SIGQUIT", SIGQUIT},
    {"SIGILL", SIGILL},   {"SIGTRAP", SIGTRAP}, {"SIGABRT", SIGABRT},
    {"SIGBUS", SIGBUS},   {"SIGFPE", SIGFPE},   {"SIGKILL", SIGKILL},
    {"SIGUSR1", SIGUSR1}, {"SIGSEGV", SIGSEGV}, {"SIGUSR2", SIGUSR2},
    {"SIGPIPE", SIGPIPE}, {"SIGALRM", SIGALRM}, {"SIGTERM", SIGTERM},
    {"SIGCHLD", SIGCHLD}, {"SIGCONT", SIGCONT}, {"SIGSTOP", SIGSTOP},
    {"SIGTSTP", SIGTSTP}, {"SIGTTIN", SIGTTIN}, {"SIGTTOU", SIGTTOU},
    {"SIGURG", SIGURG},   {"SIGXCPU", SIGXCPU}, {"SIGXFSZ", SIGXFSZ},
    {"SIGVTALRM", SIGVTALRM}, {"SIGPROF", SIGPROF}, {"SIGWINCH", SIGWINCH},
    {"SIGIO", SIGIO},     {"SIGPWR", SIGPWR},   {"SIGSYS", SIGSYS},
};

int signo_from_name(const char *s, int *out)
{
    int64_t value;

    if (s == NULL || *s == '\0')
        return -1;

    if (parse_i64(s, &value) == 0) {
        if (value <= 0 || value >= NSIG)
            return -1;
        *out = (int)value;
        return 0;
    }

    if (strncasecmp(s, "SIG", 3) != 0) {
        char alt[32];
        snprintf(alt, sizeof(alt), "SIG%s", s);
        return signo_from_name(alt, out);
    }

    for (size_t i = 0; i < sizeof(g_sig_names) / sizeof(g_sig_names[0]); i++) {
        if (strcasecmp(s, g_sig_names[i].name) == 0) {
            *out = g_sig_names[i].number;
            return 0;
        }
    }
    return -1;
}

const char *signo_name(int sig)
{
    for (size_t i = 0; i < sizeof(g_sig_names) / sizeof(g_sig_names[0]); i++) {
        if (g_sig_names[i].number == sig)
            return g_sig_names[i].name;
    }
    return "SIG?";
}

uint64_t pid_starttime(pid_t pid)
{
    char path[64];
    char buf[1024];
    FILE *fp;
    char *close_paren;
    char *p;
    unsigned long long value = 0;
    int field;

    if (pid <= 0)
        return 0;

    snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);
    fp = fopen(path, "r");
    if (fp == NULL)
        return 0;
    if (fgets(buf, sizeof(buf), fp) == NULL) {
        fclose(fp);
        return 0;
    }
    fclose(fp);

    close_paren = strrchr(buf, ')');
    if (close_paren == NULL)
        return 0;

    p = close_paren + 1;
    while (*p == ' ')
        p++;
    if (*p == '\0')
        return 0;
    p++; /* skip the one-character state field */

    /* Fields 4 (ppid) .. 22 (starttime): 19 numeric tokens. */
    for (field = 0; field < 19; field++) {
        while (*p == ' ')
            p++;
        if (*p == '\0')
            return 0;
        errno = 0;
        value = strtoull(p, &p, 10);
        if (errno != 0)
            return 0;
    }
    return (uint64_t)value;
}

int ensure_parent_dir(const char *path)
{
    char tmp[ALARMD_MAX_PATH];
    char *slash;
    size_t len;

    if (path == NULL)
        return -1;

    len = strlen(path);
    if (len == 0 || len >= sizeof(tmp))
        return -1;

    memcpy(tmp, path, len + 1);
    slash = strrchr(tmp, '/');
    if (slash == NULL || slash == tmp)
        return 0;
    *slash = '\0';

    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

int write_full(int fd, const char *buf, size_t len)
{
    size_t off = 0;

    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        off += (size_t)n;
    }
    return 0;
}

char *xstrdup(const char *s)
{
    char *copy;

    if (s == NULL)
        return NULL;
    copy = strdup(s);
    if (copy == NULL)
        log_msg(ALOG_ERROR, "out of memory in strdup");
    return copy;
}

char *next_word(char **cursor, char *out, size_t out_len)
{
    char *p = *cursor;
    size_t n = 0;

    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '\0') {
        *cursor = p;
        return NULL;
    }
    while (*p != '\0' && *p != ' ' && *p != '\t') {
        if (n + 1 < out_len)
            out[n++] = *p;
        p++;
    }
    out[n] = '\0';
    while (*p == ' ' || *p == '\t')
        p++;
    *cursor = p;
    return out;
}

void trim_ws(char *s)
{
    char *start;
    char *end;

    if (s == NULL)
        return;
    start = s;
    while (*start != '\0' && isspace((unsigned char)*start))
        start++;
    if (start != s)
        memmove(s, start, strlen(start) + 1);
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        end--;
    *end = '\0';
}
