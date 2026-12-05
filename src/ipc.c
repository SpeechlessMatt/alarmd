#include "alarmd.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

typedef struct {
    int fd;
    uid_t uid;
    gid_t gid;
    pid_t pid;
    int is_control;
    int dead;
    char buf[ALARMD_MAX_LINE * 2];
    size_t len;
} client_t;

static client_t *g_clients[ALARMD_MAX_CLIENTS];
static int g_control_fd = -1;
static int g_client_fd = -1;
static char g_control_path[ALARMD_MAX_PATH];
static char g_client_path[ALARMD_MAX_PATH];

static const char *job_kind_name(job_kind kind)
{
    switch (kind) {
    case JOB_AT:
        return "at";
    case JOB_EVERY:
        return "every";
    case JOB_DAILY:
        return "daily";
    }
    return "?";
}

static const char *job_action_name(action_kind action)
{
    switch (action) {
    case ACTION_EXEC:
        return "exec";
    case ACTION_SIGNAL:
        return "signal";
    case ACTION_NOTIFY:
        return "notify";
    case ACTION_WAKE:
        return "wake";
    }
    return "?";
}

static void client_close(client_t *client);

static int client_send(client_t *client, const char *fmt, ...)
{
    char line[ALARMD_MAX_LINE];
    va_list ap;
    int n;

    if (client == NULL || client->dead)
        return -1;

    va_start(ap, fmt);
    n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    if (n < 0 || (size_t)n >= sizeof(line)) {
        client->dead = 1;
        return -1;
    }
    if (write_full(client->fd, line, (size_t)n) != 0) {
        log_msg(ALOG_WARN, "client fd %d write failed: %s", client->fd,
                strerror(errno));
        client->dead = 1;
        return -1;
    }
    return 0;
}

static int bind_unix(const char *path, mode_t mode, gid_t gid)
{
    int fd;
    struct sockaddr_un addr;

    if (path == NULL || strlen(path) >= sizeof(addr.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (ensure_parent_dir(path) != 0) {
        log_msg(ALOG_WARN, "cannot create socket directory for %s", path);
        return -1;
    }

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

    (void)unlink(path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    (void)chmod(path, mode);
    if (gid != (gid_t)-1) {
        if (chown(path, 0, gid) != 0)
            log_msg(ALOG_DEBUG, "chown %s: %s", path, strerror(errno));
    }
    if (listen(fd, 16) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int ipc_init(const config_t *cfg)
{
    snprintf(g_control_path, sizeof(g_control_path), "%s", cfg->control_socket);
    snprintf(g_client_path, sizeof(g_client_path), "%s", cfg->client_socket);

    g_control_fd = bind_unix(g_control_path, 0600, (gid_t)-1);
    if (g_control_fd < 0) {
        log_msg(ALOG_ERROR, "cannot bind %s: %s", g_control_path,
                strerror(errno));
        return -1;
    }

    g_client_fd = bind_unix(g_client_path, 0660, cfg->client_gid);
    if (g_client_fd < 0) {
        log_msg(ALOG_WARN, "cannot bind %s: %s", g_client_path,
                strerror(errno));
        g_client_fd = -1;
    }

    log_msg(ALOG_INFO, "control socket %s, client socket %s (gid=%lu)",
            g_control_path, g_client_path, (unsigned long)cfg->client_gid);
    return 0;
}

void ipc_close(void)
{
    for (int i = 0; i < ALARMD_MAX_CLIENTS; i++) {
        if (g_clients[i] != NULL)
            client_close(g_clients[i]);
    }
    if (g_control_fd >= 0) {
        close(g_control_fd);
        g_control_fd = -1;
    }
    if (g_client_fd >= 0) {
        close(g_client_fd);
        g_client_fd = -1;
    }
    if (g_control_path[0] != '\0')
        (void)unlink(g_control_path);
    if (g_client_path[0] != '\0')
        (void)unlink(g_client_path);
}

int ipc_control_fd(void)
{
    return g_control_fd;
}

int ipc_client_fd(void)
{
    return g_client_fd;
}

int ipc_is_client(int fd)
{
    for (int i = 0; i < ALARMD_MAX_CLIENTS; i++) {
        if (g_clients[i] != NULL && g_clients[i]->fd == fd)
            return 1;
    }
    return 0;
}

static client_t *find_client(int fd)
{
    for (int i = 0; i < ALARMD_MAX_CLIENTS; i++) {
        if (g_clients[i] != NULL && g_clients[i]->fd == fd)
            return g_clients[i];
    }
    return NULL;
}

void ipc_cancel_notify_jobs(int fd)
{
    job_t *job = jobs_next(NULL);

    while (job != NULL) {
        job_t *next = jobs_next(job);

        if (job->action == ACTION_NOTIFY && job->notify_fd == fd) {
            log_msg(ALOG_INFO, "job %s: notify client fd %d disconnected",
                    job->id, fd);
            jobs_remove(job);
        }
        job = next;
    }
    schedule_rearm();
}

static void client_close(client_t *client)
{
    if (client == NULL)
        return;

    ipc_cancel_notify_jobs(client->fd);
    loop_epoll_del(client->fd);
    close(client->fd);
    log_msg(ALOG_INFO, "client fd %d (uid=%lu is_control=%d) closed",
            client->fd, (unsigned long)client->uid, client->is_control);

    for (int i = 0; i < ALARMD_MAX_CLIENTS; i++) {
        if (g_clients[i] == client) {
            free(client);
            g_clients[i] = NULL;
            return;
        }
    }
}

void ipc_accept(int listen_fd)
{
    for (;;) {
        struct ucred cred;
        socklen_t cred_len = sizeof(cred);
        client_t *client = NULL;
        int fd;
        int slot = -1;

        fd = accept4(listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            if (errno == EINTR)
                continue;
            log_msg(ALOG_WARN, "accept4: %s", strerror(errno));
            return;
        }

        for (int i = 0; i < ALARMD_MAX_CLIENTS; i++) {
            if (g_clients[i] == NULL) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            {
                static const char busy[] = "ERR code=EBUSY msg=too many clients\n";
                (void)write_full(fd, busy, sizeof(busy) - 1);
            }
            close(fd);
            continue;
        }

        client = calloc(1, sizeof(*client));
        if (client == NULL) {
            close(fd);
            continue;
        }
        client->fd = fd;
        client->is_control = (listen_fd == g_control_fd);
        client->len = 0;

        memset(&cred, 0, sizeof(cred));
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0) {
            client->uid = cred.uid;
            client->gid = cred.gid;
            client->pid = cred.pid;
        }

        g_clients[slot] = client;
        if (loop_epoll_add(fd, EPOLLIN | EPOLLRDHUP) != 0) {
            log_msg(ALOG_WARN, "epoll add client fd %d failed", fd);
            client_close(client);
            continue;
        }

        log_msg(ALOG_INFO, "client fd %d uid=%lu gid=%lu pid=%ld control=%d",
                fd, (unsigned long)client->uid, (unsigned long)client->gid,
                (long)client->pid, client->is_control);
    }
}

static char *next_token(char **cursor, char *out, size_t out_len)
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

static int job_visible_to(const job_t *job, const client_t *client)
{
    return client->is_control || job->owner_uid == client->uid;
}

static void handle_line(client_t *client, char *line)
{
    char *p = line;
    char verb[32];
    char err[160];
    char *rest;

    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '\0')
        return;

    rest = p;
    while (*rest != '\0' && *rest != ' ' && *rest != '\t')
        rest++;
    if (*rest != '\0') {
        *rest = '\0';
        rest++;
        while (*rest == ' ' || *rest == '\t')
            rest++;
    }

    snprintf(verb, sizeof(verb), "%s", p);

    if (strcmp(verb, "PING") == 0) {
        client_send(client, "PONG now=%lld boot=%lld\n",
                    (long long)now_wall_ms(), (long long)now_boot_ms());
        return;
    }

    if (strcmp(verb, "AT") == 0 || strcmp(verb, "EVERY") == 0 ||
        strcmp(verb, "DAILY") == 0) {
        char spec[128];
        char *cursor = rest;
        int64_t deadline = 0;
        int64_t interval = 0;
        int hour = 0;
        int minute = 0;
        job_kind kind;
        job_t *job;

        if (next_token(&cursor, spec, sizeof(spec)) == NULL ||
            *cursor == '\0') {
            client_send(client, "ERR code=EINVAL msg=missing time or action\n");
            return;
        }

        if (strcmp(verb, "AT") == 0) {
            kind = JOB_AT;
            if (parse_wall_time(spec, &deadline) != 0) {
                client_send(client, "ERR code=EINVAL msg=invalid time\n");
                return;
            }
            if (deadline < now_wall_ms() - 1000) {
                client_send(client, "ERR code=EINVAL msg=time is in the past\n");
                return;
            }
        } else if (strcmp(verb, "EVERY") == 0) {
            kind = JOB_EVERY;
            if (parse_duration_ms(spec, &interval) != 0 || interval <= 0) {
                client_send(client, "ERR code=EINVAL msg=invalid interval\n");
                return;
            }
            deadline = now_wall_ms() + interval;
        } else {
            kind = JOB_DAILY;
            if (parse_hhmm(spec, &hour, &minute) != 0) {
                client_send(client, "ERR code=EINVAL msg=invalid HH:MM\n");
                return;
            }
            if (next_daily_ms(hour, minute, now_wall_ms(), &deadline) != 0) {
                client_send(client, "ERR code=EINVAL msg=cannot schedule\n");
                return;
            }
        }

        err[0] = '\0';
        job = schedule_create(kind, deadline, interval, hour, minute, cursor,
                              client->is_control, client->uid,
                              JOB_SOURCE_RUNTIME, err, sizeof(err));
        if (job == NULL) {
            client_send(client, "ERR code=EINVAL msg=%s\n",
                        err[0] != '\0' ? err : "cannot create job");
            return;
        }

        if (job->action == ACTION_NOTIFY) {
            job->notify_fd = client->fd;
            job->persistent = 0;
        }
        if (job->persistent)
            (void)state_save(&g_cfg);
        schedule_rearm();

        client_send(client, "OK id=%s next=%lld\n", job->id,
                    (long long)job->deadline_ms);
        return;
    }

    if (strcmp(verb, "CANCEL") == 0) {
        char id[32];
        char *cursor = rest;
        job_t *job;

        if (next_token(&cursor, id, sizeof(id)) == NULL) {
            client_send(client, "ERR code=EINVAL msg=missing id\n");
            return;
        }
        job = jobs_find(id);
        if (job == NULL) {
            client_send(client, "ERR code=ENOENT msg=no such job\n");
            return;
        }
        if (!client->is_control && job->owner_uid != client->uid) {
            client_send(client, "ERR code=EPERM msg=not your job\n");
            return;
        }
        {
            int persistent = job->persistent;
            jobs_remove(job);
            if (persistent)
                (void)state_save(&g_cfg);
        }
        schedule_rearm();
        client_send(client, "OK id=%s\n", id);
        return;
    }

    if (strcmp(verb, "LIST") == 0) {
        job_t *job = jobs_next(NULL);

        while (job != NULL) {
            if (job_visible_to(job, client)) {
                if (job->action == ACTION_EXEC) {
                    client_send(client,
                                "JOB id=%s kind=%s next=%lld action=exec cmd=%s\n",
                                job->id, job_kind_name(job->kind),
                                (long long)job->deadline_ms,
                                job->command != NULL ? job->command : "");
                } else {
                    client_send(client, "JOB id=%s kind=%s next=%lld action=%s\n",
                                job->id, job_kind_name(job->kind),
                                (long long)job->deadline_ms,
                                job_action_name(job->action));
                }
            }
            if (client->dead)
                return;
            job = jobs_next(job);
        }
        client_send(client, "END\n");
        return;
    }

    client_send(client, "ERR code=EINVAL msg=unknown command\n");
}

void ipc_handle_client(int fd)
{
    client_t *client = find_client(fd);

    if (client == NULL)
        return;

    for (;;) {
        ssize_t n;
        size_t available;

        if (client->len >= sizeof(client->buf) - 1) {
            client_send(client, "ERR code=ELIMIT msg=line too long\n");
            client->dead = 1;
            break;
        }

        available = sizeof(client->buf) - 1 - client->len;
        n = recv(fd, client->buf + client->len, available, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            if (errno == EINTR)
                continue;
            client->dead = 1;
            break;
        }
        if (n == 0) {
            client->dead = 1;
            break;
        }
        client->len += (size_t)n;
    }

    client->buf[client->len] = '\0';

    for (;;) {
        char *newline = memchr(client->buf, '\n', client->len);
        size_t consumed;

        if (newline == NULL)
            break;

        *newline = '\0';
        consumed = (size_t)(newline - client->buf) + 1;
        if (newline > client->buf && newline[-1] == '\r')
            newline[-1] = '\0';

        handle_line(client, client->buf);
        if (client->dead)
            break;

        client->len -= consumed;
        memmove(client->buf, client->buf + consumed, client->len);
        client->buf[client->len] = '\0';
    }

    if (client->dead)
        client_close(client);
}
