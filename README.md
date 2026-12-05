# alarmd

容器内的墙钟闹钟守护进程：用 `timerfd(CLOCK_BOOTTIME_ALARM)` 把系统从
suspend 唤醒，用 `/sys/power/wake_lock` 保持系统醒着，然后执行 / 通知任务。

设计、协议、部署和验证记录在项目 skill：[skills/alarmd/SKILL.md](skills/alarmd/SKILL.md)；路线图见 [TODO.md](TODO.md)。

## 状态

**V1 已实现**：

- `at` / `every` / `daily` 调度；`exec` / `signal` / `notify` / `wake` 动作；
- `timerfd(CLOCK_BOOTTIME_ALARM)` + `TFD_TIMER_ABSTIME` 唤醒；
- `CLOCK_REALTIME + TFD_TIMER_CANCEL_ON_SET` 处理改时间；
- `/sys/power/wake_lock` 引用计数、启动清 stale、任务超时释放；
- 控制 socket `0600 root`、客户端 socket `0660 root:<gid>`；
- 非 root 客户端只允许 `notify` / `wake`，`exec` / `signal` 只允许 root；
- `at` 任务持久化、SIGHUP 重载配置、子进程超时 kill。

**V2**：DSH 集成已拆到独立项目 `dsh-alarmd`；5 段 cron、日志轮转、静态构建待做。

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

## 发布

推送 `v*` tag 会触发 [.github/workflows/release.yml](.github/workflows/release.yml)：
在 `ubuntu-latest` 和 `ubuntu-24.04-arm` 上分别原生构建 `x86_64` / `aarch64`，
测试后把 tarball 发布到 GitHub Release。本地执行：`VERSION=0.1.1 ./tools/release.sh`。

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

## DSH 集成

DSH 插件是独立项目 `dsh-alarmd`，不在本仓库内。alarmd 只提供通用的本地
socket、精确唤醒和 wake lock 接口；任何客户端（包括 DSH）都通过
`/run/alarmd/client.sock` 的 `notify` 契约接入。

## License

Apache License 2.0. See [LICENSE](LICENSE).

Copyright 2026 the alarmd contributors.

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

## 权限模型

- 控制 socket：`/run/alarmd.sock`，`0600 root`，允许 `exec`/`signal`。
- 客户端 socket：`/run/alarmd/client.sock`，`0660 root:<client_gid>`；
  只允许 `notify`/`wake`/`LIST`/`CANCEL`（仅自己的 job）。
- 非 root 客户端永远不能注册 `exec`/`signal`，避免借 root 的 alarmd 提权。

本容器 dsh 以 uid 1000 运行，配置里 `client_gid = 1000`。

## systemd

systemd 只作为 supervisor（`Type=simple` + `Restart=on-failure`），
**不要**用 systemd timer 的 `WakeSystem=` 做调度/唤醒——本容器
`systemd-detect-virt=container-other`，它会被忽略。

## 运行前提

- root，且 `CapEff` 含 `CAP_WAKE_ALARM`；
- `/sys/power/wake_lock` 可写（本容器 `0660`、owner `1001:3010`，root 需要 `CAP_DAC_OVERRIDE`）；
- `timerfd(CLOCK_BOOTTIME_ALARM)` 未被 seccomp 拦截；
- 无 time namespace 偏移。
