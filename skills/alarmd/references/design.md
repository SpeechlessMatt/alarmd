# alarmd 设计文档

| 项 | 值 |
|---|---|
| 版本 | 0.1 (Draft) |
| 日期 | 2026-12-05 |
| 目标 | Android 容器（droidspaces，root + `CAP_WAKE_ALARM`）内的墙钟闹钟守护进程 |
| 语言 | C11 |
| 构建 | CMake >= 3.16 |
| 状态 | 设计评审；V1 已实现 |

> 实现状态：V1（`at`/`every`/`daily` + `exec`/`signal`/`notify`/`wake` + UDS + state + systemd）已落地；V2（5 段 cron、DSH 插件、日志轮转）待做。

---

## 1. 背景与问题

容器里的 `crond`、Go `time.Timer`、Node/libuv 的 `setTimeout` 在设备锁屏一段时间后都会被推迟。根因不是 Doze：

- 实测设备 `dumpsys deviceidle` 为 `mLightEnabled=false / mDeepEnabled=false / mState=ACTIVE`，Doze 并未启用；
- 同时 `dumpsys power` 为 `mWakefulness=Asleep`，即设备真正进入 **suspend**；
- `CLOCK_MONOTONIC` 在 suspend 期间不走，而 Go timer、`nanosleep`、libuv 的 timeout 都基于它。设备睡了 2 小时，醒来后一个 1 小时的 timer 仍然还差 1 小时（按已醒时间算）。

所以“把系统叫醒一次”并不能把被推迟的计时器清零。要真正解决，需要两件事：

1. **在墙钟时刻唤醒系统**：内核 alarm timer（`CLOCK_BOOTTIME_ALARM`），而不是 `CLOCK_MONOTONIC` 定时器；
2. **醒来后保持系统醒着**：`/sys/power/wake_lock`，否则 Android 的 suspend-service 几秒内又会睡回去；
3. **任务侧按墙钟对账**：被 alarmd 执行的一次性命令天然满足；长驻进程（dsh、Go 服务）需要自己“醒来后检查墙钟”，或由 alarmd 通知后触发一次 re-check。

现成方案不足，见 §1.1。

### 1.1 现成方案调研

| 方案 | 能做什么 | 缺口 |
|---|---|---|
| systemd timer | `OnCalendar=` + `Persistent=true` + `WakeSystem=true` 接近完整方案 | 需要 systemd 作为 PID 1；容器内 `WakeSystem` 有已知限制（可能被忽略或报 `Operation not supported`），不能依赖 |
| fcron | 补跑关机/休眠期间错过的任务，支持小于 1 天的周期 | 只补跑，不负责把系统从 suspend 唤醒 |
| anacron | 开机后补跑每日任务 | 天粒度，不唤醒，不处理 suspend |
| rtcwake + cron | 用 RTC 设定一次性唤醒 | 一次性；直接写 RTC，与 Android 的 alarmtimer 抢同一个 RTC；cron 本身仍是相对 sleep |
| timerfd | `CLOCK_BOOTTIME_ALARM` 是正确的内核原语 | 只有 syscall，没有现成 daemon / CLI / 协议 |

结论：没有“日历调度 + suspend 唤醒 + 错过补跑 + 容器内可用”的现成组合，`alarmd` 值得自研，核心很小。

### 1.2 容器实测（server13c，2026-12-05 21:51 CST）

| 项 | 实测 |
|---|---|
| OS / init | Ubuntu 24.04.5，systemd 255.4 作为 PID 1，`is-system-running=running` |
| 虚拟化检测 | `systemd-detect-virt` = `container-other`；`/run/systemd/container` = `droidspaces` |
| 内核 | 5.15.123-android13；`CONFIG_PM_WAKELOCKS=y`、`CONFIG_SUSPEND=y`、`CONFIG_RTC_CLASS=y` |
| CapBnd | `000001fffffeffff`，含 `CAP_WAKE_ALARM`（bit 35）；仅缺 `CAP_SYS_MODULE` |
| `/sys` | rw；`/sys/power/wake_lock`、`wake_unlock` 存在，mode `0660`，owner `1001:3010` |
| `/sys/power/state` | `freeze mem disk`；`/sys/class/rtc/rtc0/alarmtimer.0.auto` 存在 |
| seccomp | mode 2，1 个 filter；`timerfd_create(CLOCK_MONOTONIC)` + `settime` 正常 |
| time namespace | 无（self 为 init time ns `4026531834`） |
| dsh | `dsh.service` 由 `user@1000.service`（systemd user manager）管理，uid 1000，Node v24.23.0，端口 3080 |
| 关键证据 | `CLOCK_BOOTTIME - CLOCK_MONOTONIC ≈ 3611s`（约 1 小时），即设备自启动以来已 suspend 约 1 小时 |

结论：

- 容器满足 alarmd 的核心前提：`CAP_WAKE_ALARM` 在 bounding set、`/sys` 可写、RTC alarmtimer 存在、无 time namespace、seccomp 未拦 `timerfd`。
- 非 root 运行 `timerfd_create(CLOCK_BOOTTIME_ALARM)` 得到 `EPERM` 是预期的（缺 cap），不是 seccomp；最终唤醒验证需要 root。
- `systemd-detect-virt=container-other` 说明 systemd 会忽略 `WakeSystem=`，进一步确认“systemd 只当 supervisor、alarmd 自己用 timerfd”的路线。
- dsh 是 **uid 1000 的 user service**；alarmd 必须是 **root 的 system service**。两者通过 `client.sock` + `notify` 通信，非 root 不开放 `exec`/`signal`。

---

## 2. 目标与非目标

### 2.1 目标

- 按**墙钟时间**调度一次性任务（`at`）和周期任务（`every` / `daily`，V2 支持 5 段 cron）。
- 到点用内核 alarm timer **把系统从 suspend 唤醒**。
- 用 `/sys/power/wake_lock` 保持系统醒着，直到任务完成或达到上限。
- 动作支持：`exec`（shell 命令）、`signal`（向已有 PID 发信号）、`notify`（向保持连接的客户端写事件）、`wake`（只唤醒/保持）。
- 提供本地 UDS 接口和 `alarmctl` CLI，供容器内其他 native 进程注册/取消。
- 单实例、开机自启、崩溃可恢复，`at` 任务持久化。
- 纯 C11，无第三方运行时依赖，CMake 构建。

### 2.2 非目标

- 不替代 init / systemd / s6；不管理容器生命周期。
- 不支持非 root 用户；UDS 仅 root 可访问。
- 不强制修改其他进程的 timer。长驻进程必须配合（短周期墙钟轮询，或响应 `notify`/`signal` 后 re-check）。
- 不处理多用户、网络、分布式调度。
- 不写 `/sys/class/rtc/rtc0/wakealarm`（避免和 Android alarmtimer 抢 RTC）。

---

## 3. 术语

| 术语 | 含义 |
|---|---|
| wall clock | `CLOCK_REALTIME`，Unix epoch，用户看到的墙钟时间 |
| boottime | `CLOCK_BOOTTIME`，包含 suspend 时间的单调时钟 |
| alarm timer | `CLOCK_BOOTTIME_ALARM` 定时器，可把系统从 suspend 唤醒；需要 `CAP_WAKE_ALARM` |
| wake lock | `/sys/power/wake_lock` 内核接口，持有期间阻止系统 suspend |
| job | 一个“deadline + 动作 + 调度规则”的注册项 |
| action | job 到点后做什么：`exec` / `signal` / `notify` / `wake` |
| catch-up | 系统醒来后发现 deadline 已过，是否补跑、补跑几次 |

---

## 4. 总体架构

```
                    ┌─────────────────────────────────────┐
                    │              alarmd                 │
 timerfd ──────────▶│  epoll event loop                   │
 (BOOTTIME_ALARM)   │   ├─ job table (min-heap by wall)   │
                    │   ├─ exec runner (posix_spawn)      │
 timerfd ──────────▶│   ├─ signal action (kill)           │
 (REALTIME,         │   ├─ notify action (UDS clients)    │
  CANCEL_ON_SET)    │   └─ wake_lock refcount             │
                    └───────┬──────────────────┬──────────┘
                            │                  │
                  /run/alarmd.sock      /sys/power/wake_lock
                            │
              alarmctl / libalarmclient / dsh plugin
```

### 4.1 进程模型

```
alarmd (PID 100, 常驻)
 ├─ posix_spawn: /bin/sh -c "命令" (PID 101, 短命) → waitpid 回收
 ├─ kill(pid_dsh, SIGUSR1)        (dsh 进程不变)
 └─ write(client_fd, "DUE ...")   (notify 通道)
```

- `alarmd` 自身**永远不 exec**；它只 fork/posix_spawn 出新的子进程，或用 `kill()`/socket 通知已有进程。
- `exec` 是一次性任务模型（和 cron 一致）：子进程执行命令后退出，父进程继续。
- 对长驻服务（dsh、Go 服务）使用 `signal` 或 `notify`，不要用 `exec`。

### 4.2 模块划分

| 文件 | 职责 |
|---|---|
| `src/main.c` | 参数解析、daemonize、信号设置、启动/停止 |
| `src/loop.c` | epoll 主循环、各 fd 分发、状态机 |
| `src/timer.c` | 两个 timerfd、wall/boot 换算、clock change 处理 |
| `src/schedule.c` | 任务表、next-run 计算、catch-up 策略 |
| `src/job.c` | job 数据结构、解析/序列化、生命周期 |
| `src/exec.c` | posix_spawn、子进程回收、超时、日志重定向 |
| `src/wakelock.c` | `/sys/power/wake_lock` 引用计数与失败处理 |
| `src/ipc.c` | UDS 监听、行协议、peer credentials、限流 |
| `src/config.c` | 配置文件解析与 reload |
| `src/state.c` | `at` 任务持久化、原子写、恢复 |
| `src/log.c` | 日志、时间戳、任务日志 |
| `src/util.c` | 时间/字符串/错误码等工具 |

---

## 5. 时间模型

### 5.1 时钟选择

- deadline 一律以 **wall clock（epoch ms, `int64_t`）** 存储；这样对用户、cron、DST 都直观。
- 唤醒定时器使用 **`CLOCK_BOOTTIME_ALARM`**，绝对时间模式：
  ```c
  boot_deadline_ms = boot_now_ms() + (wall_deadline_ms - wall_now_ms());
  struct itimerspec its = {
      .it_value = { .tv_sec = boot_deadline_ms / 1000,
                    .tv_nsec = (boot_deadline_ms % 1000) * 1000000 },
  };
  timerfd_settime(fd, TFD_TIMER_ABSTIME, &its, NULL);
  ```
- 若 `boot_deadline_ms <= boot_now_ms()`，按“立即到期”处理（`it_value` 设为 1ns），处理完后重新 arm 下一个。
- **不要**用 `CLOCK_MONOTONIC` 存 deadline；它不包含 suspend 时间。

### 5.2 时钟变更检测

用户手动改时间、NTP 步进都会让 wall deadline 与已 arm 的 boot deadline 失配。用第二个 timerfd：

```c
int cfd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
struct itimerspec far = { .it_value = { .tv_sec = now + 10 * 365 * 86400 } };
timerfd_settime(cfd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &far, NULL);
```

`clock_settime()` 发生时，`read(cfd)` 返回 `ECANCELED`。此时：
1. 重新 arm 一个远期时间；
2. 重读 wall/boot；
3. 按新的 wall 时间重新计算所有 job 的下一次 deadline；
4. 重新 arm 主 timer。

注意 `TFD_TIMER_CANCEL_ON_SET` 只对 `CLOCK_REALTIME`（及 `CLOCK_REALTIME_ALARM`）有效，不能用在 `CLOCK_BOOTTIME_ALARM` 上。

### 5.3 suspend / resume 行为

- 系统 suspend 期间，`CLOCK_BOOTTIME_ALARM` 仍在走；到点由 RTC 中断唤醒 SoC，内核 resume，timerfd 变为可读。
- alarmd 被调度后：读 timerfd（消费 expiration count）→ 重读 wall/boot → 处理所有 `deadline <= wall_now` 的 job。
- 若系统实际唤醒晚于 deadline（例如 RTC 抖动、唤醒失败），仍按“已过期”处理。
- 唤醒精度受 RTC 限制，通常 ±1s；对分钟级 cron 足够。任务执行时刻还会受调度延迟影响，通常几 ms～几十 ms。

### 5.4 时区与 DST

- `daily` / cron 使用配置的时区（`tz = Asia/Shanghai`，默认继承 `TZ`），`tzset()` + `localtime_r()` + `mktime()`（`tm_isdst = -1`）。
- DST 跳变时，按 `mktime` 规范化后的本地时间计算下一次；重复/跳过的小时按系统时区语义处理。
- `at` 的 CLI 支持 epoch ms 和 `+duration`，避免时区歧义；字符串日期按配置时区解析。

### 5.5 时间命名空间

若容器使用 `CLONE_NEWTIME`，`CLOCK_BOOTTIME` 可能有偏移，alarm timer 的绝对时间语义需要重新验证。设计假设容器**不使用时间命名空间**（droidspaces 默认如此）；V0 会对比 `/proc/self/ns/time` 与 `/proc/1/ns/time`。

---

## 6. 调度模型

### 6.1 Job 类型

| 类型 | 语义 | 下次时间 |
|---|---|---|
| `at` | 一次性，绝对墙钟时间 | 无 |
| `every` | 固定间隔（`30s` / `5m` / `1h`） | `max(now, last_run) + interval` |
| `daily` | 每天固定本地时间 `HH:MM` | 下一个匹配的本地时间 |
| `cron` (V2) | 5 段 cron：`*`、`*/n`、列表、范围 | 从 `now + 60s` 起逐分钟搜索，最多 366 天 |

### 6.2 Catch-up 策略

全局配置 `catchup = once | all | none`，默认 `once`；另有 `grace_ms`（默认 1 小时）限制补跑窗口。

| 策略 | 行为 |
|---|---|
| `once` | 每个 job 每次唤醒最多补跑一次；周期任务跳到下一个未来点 |
| `none` | 不补跑，直接计算下一个未来点 |
| `all` | 补跑所有错过次数，最多 `max_catchup_per_job`（默认 8），防止风暴 |

去重：每个 job 记录 `last_run_wall_ms`。若 `deadline <= last_run_wall_ms` 则跳过，避免时钟回拨或重复唤醒导致重复执行。

### 6.3 到期处理顺序

1. 主 timerfd 可读 → 消费 expiration；
2. 取 `wall_now` / `boot_now`；
3. 收集所有 `deadline <= wall_now` 且 `enabled` 的 job，按 deadline 升序；
4. 对每个 job：按 catch-up 策略决定执行次数；
5. 执行动作；
6. 对周期任务计算下一次 deadline；
7. 重新 arm 最早 deadline；无 job 则 disarm（`it_value = 0`）。

### 6.4 并发与限流

- `max_children`（默认 4）：同时运行的 `exec` 子进程上限；超出时排队。
- `max_jobs`（默认 256）：注册任务总数上限。
- 同一时刻大量过期任务：按顺序执行，`all` 策略受 `max_catchup_per_job` 限制。
- 任务超时：`job_timeout_ms`（默认 0 = 不限制；建议 10 分钟）。超时后向进程组发 `SIGTERM`，5 秒后 `SIGKILL`，并释放 wake lock。

---

## 7. 动作模型

| 动作 | alarmd 做什么 | 适用 |
|---|---|---|
| `exec` | `posix_spawn("/bin/sh", "-c", cmd)`，stdout/stderr 重定向到任务日志，`waitpid` 回收 | 一次性脚本/命令（cron 替代） |
| `signal` | `kill(pid, signo)`；用 `/proc/<pid>/stat` 的 starttime 校验 PID 未被复用 | 长驻进程，需自己装 handler |
| `notify` | 向注册时保持的 UDS 连接写 `DUE id=... at=...` | 长驻进程，有 socket 客户端 |
| `wake` | 只 acquire wake lock，保持 `hold_ms` 后释放 | 目标自己有短周期墙钟轮询 |

### 7.1 exec

- 子进程通过 `posix_spawn`，`POSIX_SPAWN_SETPGROUP` 建独立进程组；超时用 `kill(-pid, ...)`。
- 所有 alarmd 的 fd 设置 `FD_CLOEXEC`，避免泄漏给子进程。
- 环境变量附加 `ALARMD_JOB_ID`、`ALARMD_SCHEDULED_AT`。
- 子进程 stdout/stderr 追加到 `/var/log/alarmd/jobs.log`，带 job id / 时间戳。
- 退出码、耗时记入主日志。

### 7.2 signal

- `pid` 必须 > 1；目标必须存在且属于当前 PID 命名空间。
- 通过 `/proc/<pid>/stat` 第 22 字段（starttime）校验，防止 PID 复用导致误发。
- 默认文档明确：`SIGUSR1` 等信号若无 handler 会终止进程，注册方需自行确认。

### 7.3 notify

- 客户端建立连接后可注册 `notify` job；job 绑定该连接的文件描述符。
- 到点写一行 `DUE id=<id> at=<wall_ms>`；写失败（EPIPE）则关闭连接。
- 连接断开时，绑定该连接的 `notify` job 默认取消（客户端重连后重新注册）。
- 该模式适合 dsh 插件：收到 `DUE` 后调用调度器的 re-check。

### 7.4 wake

- 仅 acquire wake lock，保持 `hold_ms`（默认取全局值），到点释放。
- 用于“目标自己有短周期轮询，只需要系统醒着”的场景。

---

## 8. 唤醒与保活

### 8.1 内核 alarm timer

- `timerfd(CLOCK_BOOTTIME_ALARM)` 创建的 alarm timer 与 Android `AlarmManagerService` 使用的是同一套内核 alarmtimer；多个 timer 由内核合并，总是编程最早的那个，不会互相覆盖。
- 因此**不要**直接写 `/sys/class/rtc/rtc0/wakealarm`，否则会绕过 alarmtimer 管理，可能覆盖 Android 的闹钟。
- `CAP_WAKE_ALARM` 是创建 alarm timer 的必要条件（在初始 user namespace 中检查）。

### 8.2 wake lock

- 接口：`/sys/power/wake_lock` / `/sys/power/wake_unlock`，写锁名。
- 锁名固定 `alarmd`；内部维护引用计数，只有 0→1 时写 `wake_lock`，1→0 时写 `wake_unlock`。
- **启动时先写一次 `wake_unlock` 清 stale**：上次 daemon 崩溃可能留下未释放的内核锁，导致设备永不 suspend。
- 任务执行期间持有；所有任务结束且 `hold_ms` 到期后释放。
- `max_hold_ms`（默认 10 分钟）：`wake` 动作的保持上限；`exec` 任务以 `job_timeout_ms` 为准。
- 失败处理：`ENOENT` / `EACCES` / `EROFS` → 记录一次警告，继续调度；此时可能被 Android 提前 suspend，任务可能不完整。

### 8.3 生命周期

| 事件 | 行为 |
|---|---|
| 启动 | 清 stale 锁；加载 state；arm 最早 job |
| 收到 SIGTERM | 停止接受新连接；子进程 SIGTERM，5s 后 SIGKILL；释放锁；退出 |
| 子进程退出 | signalfd → `waitpid`；记录退出码；若无运行中任务则释放锁 |
| daemon 崩溃 | 下次启动清 stale 锁；state 中 `at` 任务重新 arm |
| 系统 resume | timerfd 到期 → 处理过期 job |

---

## 9. 事件循环

### 9.1 文件描述符

| fd | 用途 |
|---|---|
| `epoll_fd` | 事件分发 |
| `timerfd_boot` | `CLOCK_BOOTTIME_ALARM`，最近 deadline |
| `timerfd_realtime` | `CLOCK_REALTIME` + `TFD_TIMER_CANCEL_ON_SET`，检测改时间 |
| `signalfd` | `SIGCHLD` / `SIGTERM` / `SIGINT` / `SIGHUP` |
| `listen_fd` | UDS 监听 |
| `client_fd[]` | notify 连接 |
| `pidfile_fd` | `flock` 单实例 |

所有 fd 设置 `CLOEXEC` + `NONBLOCK`。

### 9.2 状态机

```
IDLE ──arm──▶ ARMED ──timer──▶ FIRING
  ▲                              │
  │                              ├─ acquire wake lock
  │                              ├─ exec / signal / notify
  │                              └─ release when done
  └──────────── re-arm ──────────┘
```

### 9.3 主循环伪代码

```c
for (;;) {
    int n = epoll_wait(epfd, events, MAX_EVENTS, -1);
    if (n < 0 && errno == EINTR) continue;
    for (i = 0; i < n; i++) {
        if (fd == timerfd_boot)     handle_due_jobs();
        else if (fd == timerfd_realtime) handle_clock_change();
        else if (fd == signalfd)    handle_signal();
        else if (fd == listen_fd)   accept_client();
        else                        handle_client(fd);
    }
}
```

实现细节：每次主循环迭代先**非阻塞 drain `timerfd_realtime`**，处理 `clock_settime` 并按新墙钟重新 arm；再处理 `timerfd_boot`。否则时钟跳变后可能用旧的 wall↔boot 映射执行任务。


---

## 10. IPC 协议

### 10.1 为什么用 pathname UDS

容器通常有独立 network namespace；实测（`unshare -Urn`）表明 **abstract socket 不能跨 netns 连接，pathname socket 可以**。因此：

- 控制 socket：`/run/alarmd.sock`，`0600`，owner root；只有 root 可注册 `exec` / `signal`。
- 客户端 socket：`/run/alarmd/client.sock`，`0660 root:<client-gid>`（本容器 dsh 是 uid 1000，可配 `client_gid = 1000`）；非 root 客户端只能 `notify` / `wake` / `PING` / `LIST` / `CANCEL`（仅自己的 job），**不能 `exec` / `signal`**。
- 启动时 `bind` 后 `chmod` / `chown` 客户端 socket；用 `SO_PEERCRED` 取 uid/pid/gid，按 uid 做动作白名单。
- 若容器把 `/run` 隔离，可用 `--socket` / `--client-socket` 指定，并 bind mount 到容器内。

### 10.2 行协议

- ASCII，`\n` 结尾，单行最大 4096 字节。
- 命令大小写敏感；参数用空格分隔；`exec` 之后的内容整体作为命令。

```
PING
AT    <wall_ms> <action>
EVERY <duration> <action>
DAILY <HH:MM> <action>
CRON  "<expr>" <action>          # V2
CANCEL <id>
LIST

action := exec <command...>
        | signal <pid> <signo>
        | notify
        | wake [hold=<ms>]
```

响应：

```
OK id=<id> next=<wall_ms>
ERR code=<n> msg=<text>
PONG now=<wall_ms> boot=<boot_ms>
JOB id=... kind=... next=... action=...
END
DUE id=<id> at=<wall_ms>          # 异步，仅 notify 连接
```

### 10.3 示例

```
$ alarmctl at +5m exec "/usr/local/bin/backup /data"
OK id=a1 next=1796476857702

$ alarmctl every 15m exec "/usr/local/bin/poll"
OK id=a2 next=1796477637702

$ alarmctl list
JOB a1 kind=at next=1796476857702 action=exec cmd="/usr/local/bin/backup /data"
JOB a2 kind=every next=1796477637702 interval=900000 action=exec cmd="/usr/local/bin/poll"
END

$ alarmctl cancel a1
OK id=a1
```

### 10.4 限制

- `max_jobs` 256；`max_line` 4 KiB；
- `wall_ms` 范围：`now - grace_ms` ～ `now + 10 年`；
- 单连接请求速率限制（V2）；
- 命令解析失败返回 `ERR code=EINVAL`，不关闭连接。

---

## 11. 配置

`/etc/alarmd.conf`（或 `--config` 指定）：

```ini
# 全局
socket           = /run/alarmd.sock
client_socket    = /run/alarmd/client.sock
client_gid       = 1000
hold_ms          = 60000
max_hold_ms      = 600000
client_max_hold_ms = 60000
catchup          = once
grace_ms         = 3600000
tz               = Asia/Shanghai
max_jobs         = 256
max_children     = 4
job_timeout_ms   = 600000

# 静态任务
at    2026-12-06 03:00:00  exec /usr/local/bin/backup
every 15m                  exec /usr/local/bin/poll
daily 03:30                exec /usr/local/bin/cleanup
daily 04:00                signal 1234 10
# cron "*/5 * * * *"       exec /usr/local/bin/tick     # V2
```

- `#` 开头为注释；空行忽略。
- `SIGHUP` 重新加载静态任务；运行时 `AT` 任务不受影响。
- 解析失败的行记录警告并跳过，不阻止 daemon 启动。

---

## 12. 持久化

### 12.1 state 文件

`/var/lib/alarmd/state`，仅保存通过 CLI 注册的 `at` 任务（`notify` 不持久化；静态任务由配置派生）：

```
# alarmd state v1
A <id> <wall_ms> exec <command>
A <id> <wall_ms> signal <pid> <signo>
```

- 写入方式：临时文件 + `fsync` + `rename`，保证原子性。
- 启动时读取；已过期且在 `grace_ms` 内的 `at` 任务按 `catchup` 决定是否补跑，否则丢弃并记录。
- 任务完成/取消后从 state 删除。

### 12.2 pid 文件

`/run/alarmd.pid`：`open` + `flock(LOCK_EX | LOCK_NB)`，失败则退出（已有实例）。写入 PID 后保持 fd 打开。

---

## 13. 日志

- 主日志：`/var/log/alarmd/alarmd.log`（`--log` 可覆盖；前台模式同时输出 stderr）。
- 任务日志：`/var/log/alarmd/jobs.log`，格式：
  ```
  2026-12-06T03:00:01.234+08:00 job=a1 start
  ... child stdout/stderr ...
  2026-12-06T03:00:02.001+08:00 job=a1 exit=0 duration=767ms
  ```
- 级别：`error` / `warn` / `info` / `debug`（`--verbose`）。
- 轮转：V2 做大小轮转；V1 在超过 10 MiB 时打印警告。

---

## 14. 安全

- 两个 UDS：控制 socket `0600 root`；客户端 socket `0660 root:<client-gid>`。
- **按 uid 做动作白名单**：
  - uid 0：全部动作；
  - 配置的非 root uid/gid（如 dsh 的 uid 1000）：只允许 `notify` / `wake` / `PING` / `LIST` / `CANCEL`（仅自己的 job）；`exec` / `signal` 一律拒绝。否则非 root 客户端可以借 alarmd 以 root 执行任意命令，构成提权。
- `SO_PEERCRED` 用于**执行**策略，不是只记日志；拒绝时返回 `ERR EPERM`。
- `exec` 使用 `/bin/sh -c`，只有 root 可注册；客户端 socket 永远不暴露 `exec`。
- `signal` 只允许 root；校验目标 PID 的 starttime，防止 PID 复用。
- 每个 uid 的 job 数、`hold_ms`、请求速率都要限流；非 root 的 `hold_ms` 上限更小（默认 60s）。
- 不监听 TCP；不访问网络。
- 可选（V2）：`--read-only` 模式、dedicated `alarmd` group、socket activation。

---

## 15. 与 DSH 集成

dsh 的 `schedule` 运行时（`dsh-schedule`）对下一个任务只设一个 `setTimeout`，上限 `MAX_TIMER_DELAY_MS = 2147483647`（约 24.8 天），到点后在 `drive()` 里用 `Date.now()` 判断 `scheduledAt <= now` 并投递。

suspend 后，`setTimeout` 的剩余 `CLOCK_MONOTONIC` 时间不变，因此：

- **只唤醒系统不够**：dsh 的 timer 不会在 resume 时立即到期；
- dsh 需要“被通知后重新检查墙钟”，或把 timer cap 降到 30–60s。

推荐集成方式（本容器 dsh 是 `systemctl --user` 的 `dsh.service`，uid 1000；alarmd 是 root 的 system service）：

```
dsh 调度器 (uid 1000)             alarmd (root)
   │  每次 drive() 后              │
   │  AT <next_wall> notify        │
   │  (连接 client.sock，保持)      │
   ├──────────────────────────────▶│
   │                               │ 到点：唤醒系统 + wake_lock
   │                               │ 写 "DUE id=..." 
   │◀──────────────────────────────┤
   │  requestDrive()               │
   │  (重新按 Date.now() 检查)      │
   └───────────────────────────────┘
```

- dsh 侧需要一个插件：启动时连接 `/run/alarmd/client.sock`；每次调度后注册下一个 deadline（`AT ... notify`）；收到 `DUE` 后调用 `requestDrive()`。
- 客户端 socket 只允许 `notify` / `wake`，不开放 `exec` / `signal`，避免 uid 1000 借 root 提权。
- 当前 `requestDrive()` 不是公开 API；需要 dsh 暴露一个入口，或退而求其次把 `MAX_TIMER_DELAY_MS` 降到 30s，让 dsh 自己定期 re-check。
- 在 dsh 侧改好之前，alarmd 仍可用于 `exec` 类任务（cron 替代）。

---

## 16. 部署

### 16.1 前置条件（容器内）

- root；本容器 `CapBnd` 含 `CAP_WAKE_ALARM`（`grep CapBnd /proc/1/status`）。
- `/sys/power/wake_lock` 存在且可写；本容器是 `0660`、owner `1001:3010`，root 写它需要保留 `CAP_DAC_OVERRIDE`（默认 root 有），或在收紧 capability 时显式加入。
- `timerfd_create(CLOCK_BOOTTIME_ALARM)` 未被 seccomp 拦截；本容器 `timerfd_create/settime` 正常，但 `CLOCK_BOOTTIME_ALARM` 需要 root。
- 没有 time namespace 偏移；本容器已确认是 init time ns。

V0 必须用 root 验证：`timerfd_create(CLOCK_BOOTTIME_ALARM)`、写 `wake_lock`、以及锁屏后实际唤醒。

### 16.2 systemd（本容器已确认 PID 1，推荐）

`systemd` 运行在容器里（PID 1，`is-system-running=running`），**只负责守护进程**，不要用 systemd timer 做调度/唤醒。本容器 `systemd-detect-virt=container-other`，`WakeSystem=` 会被 systemd 忽略。

本容器同时有两个 systemd 实例，正好说明“PID 1 不是必须的”：

- **PID 1 system manager**：`alarmd.service` 装在这里（root，能拿 `CAP_WAKE_ALARM`）。
- **user manager** `user@1000.service`：`dsh.service` 装在这里（uid 1000）。它不是 PID 1，也拿不到 `CAP_WAKE_ALARM`，所以 alarmd **不能**装成 user service；dsh 继续用 `systemctl --user` 管理。

```ini
[Unit]
Description=alarmd wall-clock alarm scheduler
ConditionCapability=CAP_WAKE_ALARM

[Service]
Type=simple
ExecStart=/usr/local/bin/alarmd -f -c /usr/local/etc/alarmd.conf
Restart=on-failure
RestartSec=2
StateDirectory=alarmd
LogsDirectory=alarmd
RuntimeDirectory=alarmd
RuntimeDirectoryMode=0755
# 不要启用 ProtectSystem= / ProtectKernelTunables= / PrivateTmp=：
# alarmd 需要写 /sys/power/wake_lock，且 exec 任务在宿主机命名空间里运行。

[Install]
WantedBy=multi-user.target
```

```sh
systemctl enable --now alarmd
journalctl -u alarmd -f
systemctl is-system-running    # 不是 running 说明容器里没有可用的 systemd
```

注意：

- `Type=simple` + `-f`（前台）是推荐组合，systemd 负责重启。
- `ConditionCapability=CAP_WAKE_ALARM` 在本容器满足（`CapBnd` 含该位）。
- 不要设置 `CapabilityBoundingSet` 把 `CAP_WAKE_ALARM` 收掉。如果收紧，至少保留 `CAP_WAKE_ALARM` + `CAP_DAC_OVERRIDE`（`/sys/power/wake_lock` 是 `0660`、owner `1001:3010`，root 需要 DAC override 才能写），并确认 `exec` 任务需要的 cap 也保留。
- 本容器 `systemd-detect-virt=container-other`，`WakeSystem=true` 的 systemd timer 会被忽略；不要依赖它。alarmd 的 `timerfd` 不受此限制。

### 16.3 没有 systemd

- s6：`/etc/s6/alarmd/run` 中 `exec /usr/local/bin/alarmd -f`。
- runit：`/etc/sv/alarmd/run`。
- busybox init：`inittab` 中 `::respawn:/usr/local/bin/alarmd -f`。
- 临时测试：`nohup /usr/local/bin/alarmd -f >>/var/log/alarmd/alarmd.log 2>&1 &`（没有自动重启，不推荐长期）。

---

## 17. 构建（CMake）

```
alarmd/
├── CMakeLists.txt
├── README.md
├── TODO.md
├── skills/alarmd/SKILL.md
├── skills/alarmd/references/{design,verification}.md
├── include/alarmd.h
├── src/
│   ├── main.c  loop.c  timer.c  schedule.c  jobs.c  action.c
│   ├── exec.c  wakelock.c  ipc.c  config.c  state.c  log.c  util.c
├── client/alarmctl.c
├── tests/test_util.c  tests/test_time.c
├── etc/alarmd.conf
└── systemd/alarmd.service
```

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DALARMD_BUILD_TESTS=ON
cmake --build build -j
ctest --test-dir build --output-on-failure
sudo cmake --install build
```

CMake 选项：

| 选项 | 默认 | 说明 |
|---|---|---|
| `ALARMD_BUILD_TESTS` | `ON` | 构建 CTest 单元测试 |
| `ALARMD_STATIC` | `OFF` | 静态链接 `alarmd`/`alarmctl` |
| `ALARMD_INSTALL_SYSTEMD` | `OFF` | 安装 `alarmd.service` |

- C11，`_GNU_SOURCE`；无外部依赖。
- `alarmd_core` 静态库供 `alarmd`、`alarmctl`、测试复用。
- 安装路径：`bin/`、`etc/alarmd.conf`、`share/doc/alarmd/`。

---

## 18. 测试策略

### 18.1 单元测试

- wall/boot 换算、超时计算；
- `every` / `daily` / cron 的 next-run（含 DST、月末、闰年）；
- catch-up 策略、时钟回拨去重；
- 协议解析（合法/非法行、超长行）。

### 18.2 集成测试（容器内）

1. `alarmctl at +2m exec 'date +%s.%N >> /tmp/alarmd.test'`，锁屏，等待，检查文件时间；
2. 同时跑一个 `crond` 对照，确认 alarmd 不晚于 ±2s；
3. 任务执行期间 `cat /sys/power/wake_lock` 应包含 `alarmd`；
4. 改时间（`date -s`）后任务仍按新墙钟触发；
5. daemon `kill -9` 后重启，stale 锁被清理，`at` 任务恢复；
6. 双实例启动被 `flock` 拒绝；
7. 超长命令、非法时间、超过 `max_jobs` 均返回错误而不崩溃。

### 18.3 验收标准

- 设备锁屏 10 分钟后，`at` 任务在 deadline ±2s 内执行；
- 任务执行期间系统不 suspend；
- 无任务时设备正常 suspend，不额外耗电；
- 单实例、崩溃重启后状态一致。

---

## 19. 里程碑

| 阶段 | 内容 | 退出标准 |
|---|---|---|
| V0 | `timerfd(BOOTTIME_ALARM)` + `wake_lock` + 硬编码 +3 分钟 | 锁屏后按时唤醒并保持 |
| V1 | `at`/`every`/`daily`、`exec`/`signal`/`notify`、state、CLI、日志 | 集成测试通过，可替代 cron 的关键任务 |
| V2 | 5 段 cron、超时/轮转、DSH 插件、systemd 单元、静态构建 | dsh 定时任务准点，生产可用 |

---

## 20. 未决问题

1. V0 root 验证：`timerfd_create(CLOCK_BOOTTIME_ALARM)`、写 `/sys/power/wake_lock`、锁屏后实际唤醒（当前容器 `sudo` 需要密码，尚未跑 root 侧验证）。
2. V1 是否直接上 5 段 cron，还是 `at`/`every`/`daily` 够用？
3. `hold_ms` 默认 60s、`job_timeout_ms` 默认 10min 是否合适？
4. client socket 用 `client_gid=1000`（edbinmatt 的主组），还是建一个专用 `alarmd` 组？
5. dsh 能否暴露 `requestDrive()` 或接受 `MAX_TIMER_DELAY_MS` 补丁？

---

## 参考

- `timerfd_create(2)` / `timerfd_settime(2)`: <https://manpages.ubuntu.com/manpages/focal/en/man2/timerfd_settime.2.html>
- systemd timers（`Persistent` / `WakeSystem`）: <https://wiki.archlinux.org/title/Systemd/Timers>
- cron / fcron / anacron 对比: <https://wiki.archlinux.org/title/Cron>
- rtcwake + cron: <https://www.baeldung.com/linux/auto-suspend-wake>
