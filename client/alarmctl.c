#include "alarmd.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static void usage(FILE *out, const char *argv0)
{
    fprintf(out,
            "Usage: %s [-s SOCKET] <command> [args...]\n"
            "\n"
            "Commands:\n"
            "  ping\n"
            "  at    <time> <action...>     e.g. at +5m exec /usr/bin/foo\n"
            "  every <interval> <action...> e.g. every 15m exec /usr/bin/poll\n"
            "  daily <HH:MM> <action...>    e.g. daily 03:30 exec /usr/bin/clean\n"
            "  list\n"
            "  cancel <id>\n"
            "\n"
            "Actions: exec <cmd> | signal <pid> <signo> | notify | wake\n"
            "Options:\n"
            "  -s, --socket PATH   control socket (default: %s)\n"
            "  -V, --version       print version\n"
            "  -h, --help          show this help\n",
            argv0, ALARMD_DEFAULT_SOCKET);
}

static int write_all(int fd, const char *buf, size_t len)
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

static int connect_unix(const char *path)
{
    int fd;
    struct sockaddr_un addr;

    if (strlen(path) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "alarmctl: socket path too long\n");
        return -1;
    }

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        fprintf(stderr, "alarmctl: connect %s: %s\n", path, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int join_args(char *out, size_t out_len, int argc, char **argv, int start)
{
    size_t used = 0;

    for (int i = start; i < argc; i++) {
        int n;

        if (i > start) {
            if (used + 1 >= out_len)
                return -1;
            out[used++] = ' ';
        }
        n = snprintf(out + used, out_len - used, "%s", argv[i]);
        if (n < 0 || (size_t)n >= out_len - used)
            return -1;
        used += (size_t)n;
    }
    out[used] = '\0';
    return 0;
}

int main(int argc, char **argv)
{
    const char *socket_path = ALARMD_DEFAULT_SOCKET;
    int argi = 1;
    int fd;
    char line[ALARMD_MAX_LINE];
    char response[8192];
    size_t response_len = 0;
    int list_mode = 0;
    int rc = 0;

    while (argi < argc && argv[argi][0] == '-') {
        if (strcmp(argv[argi], "-h") == 0 || strcmp(argv[argi], "--help") == 0) {
            usage(stdout, argv[0]);
            return 0;
        }
        if (strcmp(argv[argi], "-V") == 0 ||
            strcmp(argv[argi], "--version") == 0) {
            printf("alarmctl %s\n", ALARMD_VERSION);
            return 0;
        }
        if (strcmp(argv[argi], "-s") == 0 ||
            strcmp(argv[argi], "--socket") == 0) {
            if (++argi >= argc) {
                fprintf(stderr, "alarmctl: %s needs a path\n", argv[argi - 1]);
                return 2;
            }
            socket_path = argv[argi];
            argi++;
            continue;
        }
        fprintf(stderr, "alarmctl: unknown option %s\n", argv[argi]);
        usage(stderr, argv[0]);
        return 2;
    }

    if (argi >= argc) {
        usage(stderr, argv[0]);
        return 2;
    }

    if (strcmp(argv[argi], "ping") == 0) {
        snprintf(line, sizeof(line), "PING\n");
    } else if (strcmp(argv[argi], "list") == 0) {
        snprintf(line, sizeof(line), "LIST\n");
        list_mode = 1;
    } else if (strcmp(argv[argi], "cancel") == 0) {
        if (argi + 1 >= argc) {
            fprintf(stderr, "alarmctl: cancel needs an id\n");
            return 2;
        }
        snprintf(line, sizeof(line), "CANCEL %s\n", argv[argi + 1]);
    } else if (strcmp(argv[argi], "at") == 0 ||
               strcmp(argv[argi], "every") == 0 ||
               strcmp(argv[argi], "daily") == 0) {
        char joined[ALARMD_MAX_LINE];

        if (argi + 2 >= argc) {
            fprintf(stderr, "alarmctl: %s needs <time> <action...>\n",
                    argv[argi]);
            return 2;
        }
        if (join_args(joined, sizeof(joined), argc, argv, argi + 2) != 0) {
            fprintf(stderr, "alarmctl: command too long\n");
            return 2;
        }
        {
            const char *verb = strcmp(argv[argi], "at") == 0 ? "AT" :
                               strcmp(argv[argi], "every") == 0 ? "EVERY" :
                                                                  "DAILY";
            size_t verb_len = strlen(verb);
            size_t time_len = strlen(argv[argi + 1]);
            size_t joined_len = strlen(joined);
            size_t pos = 0;

            if (verb_len + 1 + time_len + 1 + joined_len + 2 > sizeof(line)) {
                fprintf(stderr, "alarmctl: command too long\n");
                return 2;
            }
            memcpy(line + pos, verb, verb_len);
            pos += verb_len;
            line[pos++] = ' ';
            memcpy(line + pos, argv[argi + 1], time_len);
            pos += time_len;
            line[pos++] = ' ';
            memcpy(line + pos, joined, joined_len);
            pos += joined_len;
            line[pos++] = '\n';
            line[pos] = '\0';
        }
    } else {
        fprintf(stderr, "alarmctl: unknown command %s\n", argv[argi]);
        usage(stderr, argv[0]);
        return 2;
    }

    fd = connect_unix(socket_path);
    if (fd < 0)
        return 1;

    if (write_all(fd, line, strlen(line)) != 0) {
        fprintf(stderr, "alarmctl: write: %s\n", strerror(errno));
        close(fd);
        return 1;
    }

    for (;;) {
        ssize_t n = read(fd, response + response_len,
                         sizeof(response) - 1 - response_len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "alarmctl: read: %s\n", strerror(errno));
            rc = 1;
            break;
        }
        if (n == 0)
            break;

        response_len += (size_t)n;
        response[response_len] = '\0';

        for (;;) {
            char *newline = strchr(response, '\n');
            if (newline == NULL)
                break;

            *newline = '\0';
            fputs(response, stdout);
            fputc('\n', stdout);

            if (strncmp(response, "ERR", 3) == 0)
                rc = 1;
            if (list_mode && strcmp(response, "END") == 0)
                list_mode = 0;

            {
                size_t consumed = (size_t)(newline - response) + 1;
                response_len -= consumed;
                memmove(response, response + consumed, response_len);
                response[response_len] = '\0';
            }

            if (!list_mode) {
                close(fd);
                return rc;
            }
        }
    }

    close(fd);
    return rc;
}
