#include "alarmd.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static FILE *g_log;
static int g_foreground;
static int g_verbose;

const char *log_level_name(log_level level)
{
    switch (level) {
    case ALOG_ERROR:
        return "ERROR";
    case ALOG_WARN:
        return "WARN";
    case ALOG_INFO:
        return "INFO";
    case ALOG_DEBUG:
        return "DEBUG";
    }
    return "?";
}

void log_init(const char *path, int foreground, int verbose)
{
    g_foreground = foreground;
    g_verbose = verbose;

    if (path != NULL && *path != '\0') {
        if (ensure_parent_dir(path) != 0)
            fprintf(stderr, "alarmd: cannot create log directory for %s\n", path);
        g_log = fopen(path, "a");
        if (g_log == NULL)
            fprintf(stderr, "alarmd: cannot open log %s: %s\n", path, strerror(errno));
    }
    if (g_log == NULL)
        g_log = stderr;
}

void log_close(void)
{
    if (g_log != NULL && g_log != stderr)
        fclose(g_log);
    g_log = NULL;
}

static void emit(FILE *out, log_level level, const char *fmt, va_list ap)
{
    time_t now = time(NULL);
    struct tm tm;
    char stamp[32];

    if (out == NULL)
        return;

    localtime_r(&now, &tm);
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(out, "%s %-5s ", stamp, log_level_name(level));
    vfprintf(out, fmt, ap);
    fputc('\n', out);
    fflush(out);
}

void log_msg(log_level level, const char *fmt, ...)
{
    va_list ap;
    va_list copy;

    if (level == ALOG_DEBUG && !g_verbose)
        return;

    va_start(ap, fmt);
    if (g_log != NULL) {
        va_copy(copy, ap);
        emit(g_log, level, fmt, copy);
        va_end(copy);
    }
    if (g_foreground && g_log != NULL && g_log != stderr) {
        va_copy(copy, ap);
        emit(stderr, level, fmt, copy);
        va_end(copy);
    } else if (g_log == NULL) {
        va_copy(copy, ap);
        emit(stderr, level, fmt, copy);
        va_end(copy);
    }
    va_end(ap);
}
