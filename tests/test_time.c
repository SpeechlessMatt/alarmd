#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "alarmd.h"

static int failures;

static void check(int condition, const char *what)
{
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

int main(void)
{
    int64_t value = 0;
    int hour = 0;
    int minute = 0;
    int signo = 0;
    int64_t now = now_wall_ms();
    int64_t next = 0;

    check(parse_duration_ms("500", &value) == 0 && value == 500, "500 ms");
    check(parse_duration_ms("500ms", &value) == 0 && value == 500, "500ms");
    check(parse_duration_ms("5s", &value) == 0 && value == 5000, "5s");
    check(parse_duration_ms("5m", &value) == 0 && value == 300000, "5m");
    check(parse_duration_ms("2h", &value) == 0 && value == 7200000, "2h");
    check(parse_duration_ms("1d", &value) == 0 && value == 86400000, "1d");
    check(parse_duration_ms("bogus", &value) != 0, "reject bogus duration");

    check(parse_hhmm("03:30", &hour, &minute) == 0 && hour == 3 &&
              minute == 30,
          "HH:MM");
    check(parse_hhmm("24:00", &hour, &minute) != 0, "reject 24:00");

    check(parse_wall_time("+5m", &value) == 0 && value > now + 4 * 60 * 1000,
          "+5m");
    check(parse_wall_time("2026-12-06 03:00:00", &value) == 0 && value > 0,
          "absolute wall time");
    check(parse_wall_time("2026-12-06T03:00:00", &value) == 0 && value > 0,
          "absolute wall time with T");
    check(parse_wall_time("2026-12-06", &value) == 0 && value > 0,
          "date only");

    check(next_daily_ms(3, 30, now, &next) == 0 && next > now,
          "next daily in the future");

    check(signo_from_name("SIGUSR1", &signo) == 0 && signo == SIGUSR1,
          "SIGUSR1");
    check(signo_from_name("USR1", &signo) == 0 && signo == SIGUSR1,
          "USR1 shorthand");
    check(pid_starttime(getpid()) != 0, "pid_starttime self");

    if (failures == 0)
        printf("ok\n");
    return failures == 0 ? 0 : 1;
}
