# alarmd

[English](README.md) | **简体中文**

> 英文版为权威版本；译本如与英文不一致，以英文为准。

Android 容器里的墙钟闹钟守护进程：让设备 suspend 之后，定时任务仍然能在
指定的墙钟时间触发。

## 为什么需要 alarmd

容器里的 `cron`、Go timer、Node `setTimeout`、`sleep` 大多基于
`CLOCK_MONOTONIC` 或相对时间。设备一旦 suspend：

- 这些时钟会暂停，任务要等到设备下次被唤醒才继续；
- 原本“20:00 执行”的任务，可能 21:30 才跑；
- 容器进程也拿不到 Android 的 `AlarmManager`；
- systemd timer 的 `WakeSystem=` 在容器里会被忽略。

alarmd 把“墙钟时间”和“唤醒设备”接起来：客户端注册一个 wall-clock 时间，
alarmd 负责在 suspend 中把设备唤醒，执行或通知任务，然后释放 wake lock，
让设备继续 suspend。

适用场景：

- 容器内的 cron-like 定时脚本；
- Go / Node / DSH 等长延时定时器；
- 需要在休眠时准点触发的轮询、watchdog、清理任务；
- 需要“到 A 时刻一定唤醒”，而不是“设备醒着时才发现已经过了 A”。

它不负责完整 cron 语义、进程监督或 Android 用户态调度；root 和
`CAP_WAKE_ALARM` 是运行前提。

## 它怎么工作

1. 客户端通过本地 socket 注册墙钟 deadline；
2. alarmd 把 wall deadline 换算成 boot 时间，arm
   `timerfd(CLOCK_BOOTTIME_ALARM)`；
3. suspend 期间这个 timer 是 wakeup source，到点唤醒设备；
4. 短暂持有 `/sys/power/wake_lock`，执行 `exec` / `signal` / `notify` /
   `wake`；
5. 释放 wake lock，设备可以再次 suspend；
6. 另一个 `CLOCK_REALTIME` timer 检测时钟跳变，重算并重新 arm。

详细设计、协议和边界在 [skills/alarmd/SKILL.md](skills/alarmd/SKILL.md)。

## 状态

**V1 已实现**：

- `at` / `every` / `daily` 调度；`exec` / `signal` / `notify` / `wake` 动作；
- `timerfd(CLOCK_BOOTTIME_ALARM)` + `TFD_TIMER_ABSTIME` 唤醒；
- `CLOCK_REALTIME + TFD_TIMER_CANCEL_ON_SET` 处理改时间；
- `/sys/power/wake_lock` 引用计数、启动清 stale、任务超时释放；
- 控制 socket `0600 root`、客户端 socket `0660 root:<gid>`；
- 非 root 客户端只允许 `notify` / `wake`，`exec` / `signal` 只允许 root；
- `at` 任务持久化、SIGHUP 重载配置、子进程超时 kill。

**V2 待做**：5 段 cron、日志轮转、静态构建。

## 文档

- [skills/alarmd/SKILL.md](skills/alarmd/SKILL.md) — 架构、协议、部署、调试入口
- [references/design.md](skills/alarmd/references/design.md) — 设计基线
- [references/verification.md](skills/alarmd/references/verification.md) — root/休眠/端到端验证
- [references/releasing.md](skills/alarmd/references/releasing.md) — 本地与 CI 发布
- [TODO.md](TODO.md) — 路线图与开源清单

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

安装：

```sh
sudo cmake --install build
# 默认 prefix 是 /usr/local：二进制 /usr/local/bin/alarmd，
# 配置 /usr/local/etc/alarmd.conf。
# 可选的 systemd 单元
cmake -S . -B build -DALARMD_INSTALL_SYSTEMD=ON
sudo cmake --install build
```

也可以直接使用 GitHub Releases 里的
`alarmd-<version>-linux-<arch>.tar.gz`；解压后就是 `bin/`、`etc/`、
`lib/systemd/`、`share/doc/` 的安装树，适合不想在目标机上装编译工具链的场景。

## 发布

推送 `v*` tag 会触发 [.github/workflows/release.yml](.github/workflows/release.yml)：
在 `ubuntu-latest` 和 `ubuntu-24.04-arm` 上分别原生构建 `x86_64` / `aarch64`，
测试后把 tarball 发布到 GitHub Release。本地执行：
`VERSION=0.1.2 ./tools/release.sh`。

详见 [skills/alarmd/references/releasing.md](skills/alarmd/references/releasing.md)。

## 运行

```sh
alarmd -f                       # 前台，适合 systemd/s6/runit（生产用这个）
alarmd -f -c /etc/alarmd.conf
alarmd -f -s /run/alarmd.sock
alarmd -d                       # 手动后台运行（两次 fork），不要配 systemd Type=simple
```

首次 root 验证：

```sh
sudo ./tools/root-verify.sh              # 安全：cap、wake_lock、3s timerfd
sudo ./tools/root-verify.sh --suspend-test 10
sudo ./tools/root-smoke.sh               # 起 alarmd，跑一个 at 任务
```

## 客户端与生态

`alarmd` 本身不绑定任何具体应用。任何进程都可以通过
`/run/alarmd/client.sock` 的 `notify` 契约接入，或者由 root 通过控制
socket 使用 `exec` / `signal`。

- `alarmctl`：仓库自带的命令行客户端，适合脚本和人工操作；
- [`dsh-alarmd`](https://github.com/SpeechlessMatt/dsh-alarmd)：可选客户端，
  把 DSH 的 schedule 映射成 alarmd 的 `notify`，与 alarmd 分开版本、分开发布。

DSH 只是其中一个使用方，不是 alarmd 的核心依赖。

## 卸载

安装时会同时安装 `alarmd-uninstall`（默认 `/usr/local/sbin/alarmd-uninstall`）：

```sh
# 先看会删什么
sudo alarmd-uninstall --dry-run

# 停止/禁用服务，删除 unit、二进制、/run 下的 socket；
# 保留配置、state、日志
sudo alarmd-uninstall

# 连同配置、state、日志一起删除
sudo alarmd-uninstall --purge
```

如果只想删除 `cmake --install` 装的文件（不动服务、不删数据）：

```sh
cmake --build build --target uninstall
```

支持 `--prefix /usr/local` 指定安装前缀。`--purge` 会删除
`/usr/local/etc/alarmd.conf`、`/etc/alarmd.conf`、`/var/lib/alarmd`、
`/var/log/alarmd`。

## 客户端

```sh
# exec/signal 需要 root，控制 socket 是 0600
sudo alarmctl ping
sudo alarmctl at +5m exec "/usr/local/bin/job"
sudo alarmctl every 15m exec "/usr/local/bin/poll"
sudo alarmctl list
sudo alarmctl cancel <id>
```

`notify` 需要客户端保持连接（自定义客户端），`alarmctl` 不提供。

普通用户查看自己的 job：

```sh
alarmctl -s /run/alarmd/client.sock ping
alarmctl -s /run/alarmd/client.sock list
```

## 权限模型

- 控制 socket：`/run/alarmd.sock`，`0600 root`，允许 `exec`/`signal`。
- 客户端 socket：`/run/alarmd/client.sock`，`0660 root:<client_gid>`；
  只允许 `notify`/`wake`/`LIST`/`CANCEL`（仅自己的 job）。
- 非 root 客户端永远不能注册 `exec`/`signal`，避免借 root 的 alarmd 提权。

例如容器里的普通服务以 uid 1000 运行，就把 `client_gid` 配成 `1000`。

## systemd

systemd 只作为 supervisor（`Type=simple` + `Restart=on-failure`），
**不要**用 systemd timer 的 `WakeSystem=` 做调度/唤醒——容器环境里
`systemd-detect-virt=container-other`，它会被忽略。

## 适用范围与前提

alarmd 依赖宿主内核的 alarmtimer 和 Android wake lock，因此要求：

- 容器与 Android 宿主共享内核（不是跑在独立内核的 VM 里）；
- root，且 `CapEff` 含 `CAP_WAKE_ALARM`；
- `/sys/power/wake_lock` 可写（不同设备可能要求 `CAP_DAC_OVERRIDE`）；
- `timerfd(CLOCK_BOOTTIME_ALARM)` 未被 seccomp 拦截；
- 无 time namespace 偏移。

它不依赖具体容器方案；只要满足上面这些条件，droidspaces、chroot 或其他
共享内核的 Android 容器都可以接入。当前验证环境是 droidspaces（Redmi 13C，
aarch64，自定义内核）。

README 不维护“推荐容器列表”——这类列表容易过期，也不应该由 alarmd 替
用户做选型；按上面的条件匹配即可。

## License

Apache License 2.0. See [LICENSE](LICENSE).

Copyright 2026 the alarmd contributors.
