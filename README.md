# Nexora Service Manager

一个从零实现的 C23 系统级服务管理器（init / service manager）：单一常驻 `nx-manager`
持有全部服务状态，`nx-ctl` 通过本机 IPC 提交管理请求。

设计基线见 [Issue #1](https://github.com/hanyu14421/Nexora-Service-Manager/issues/1)：
Service 语义对齐 systemd，五态生命周期取自 Dinit-inspired 方案，控制面为 `nx-ctl`。
实现与缺陷记录见 [Issue #2](https://github.com/hanyu14421/Nexora-Service-Manager/issues/2)。
当前实现的完整生命周期契约见 [`docs/semantics.md`](docs/semantics.md)，Unit 语法设计见 [`docs/unit-language.md`](docs/unit-language.md)，公共结构 ABI 策略见 [`docs/abi.md`](docs/abi.md)。

> 当前是可运行的实现，不是生产级 PID 1。已实现能力与未实现清单都写在下面。
> 仓库带有确定性单元测试与 IPC 集成测试，PR CI 覆盖 Ubuntu 24.04 双架构，以及 Ubuntu / Alpine / Chimera / Arch 多发行版矩阵；合并到 `main` 不重复触发。

## 已实现

- **五态生命周期**：`STOPPED / STARTING / RUNNING / STOPPING / FAILED`，21 条显式转换规则，
  非法转换一律拒绝并保留现场（不做"看起来成功"的兜底）。`FAILED` 清理未完成时 START
  会记录为 `start_after_cleanup` 排队意图，清理屏障满足后立即启动；STOP 可撤销该意图。
- **Service 类型**：`Type=simple / exec / oneshot / forking / notify`。
- **Exec 钩子**：`ExecStartPre`（最多 4 条，按文件顺序串行，全部成功才启动主进程）、
  `ExecStartPost`、`ExecStop`、`ExecStopPost`、`ExecReload`
  （各自独立超时；ExecStopPost 在停止完成后执行，失败只记录不改变停止结果；
  ExecReload 是独立异步作业，不改变生命周期代次，失败停在 RUNNING）。
- **进程身份**：`pid + /proc/<pid>/stat starttime`，防 PID 复用；forking 的目标进程用
  `PIDFile` 收养，不建立错误父子关系。
- **依赖**：`Requires` / `Wants` / `BindsTo` / `PartOf` / `After`。`PartOf` 只传播停止/重启；
  `BindsTo` 是运行期硬绑定；依赖闭包用 C++17 图模块做拓扑排序（After 边），
  启动按该顺序递归；停止按反向 Requires 传播（先停依赖方）。`Requires` 成环在加载期整批拒绝，
  `After` 环在启动期拒绝，不会靠递归深度"兜底"。
- **运行期退出检测**：事件循环按具体 pid 回收主进程、钩子与 forking 收养者，不用全局
  `waitpid(-1)`，避免抢走异步钩子的退出状态；forking 的 PIDFile 目标用 starttime 存活校验。
  干净退出回 `STOPPED`，非零退出/信号进 `FAILED`。
- **进程树清理**：`Type` 非 forking 的服务以 `setpgid` 建立独立进程组，停止时对整组
  按 `KillSignal`（默认 TERM）→KILL，并等组内全部进程消失才算 `STOP_COMPLETE`；forking 收养进程只对单 PID 发信号
  （不会误杀同组无关进程），按实际存活状态等待退出。运行期主进程退出后，残留组员先被清理，
  再进入重启/失败判定。
- **cgroup 归属（可选，带降级）**：cgroup v2 根（默认 `/sys/fs/cgroup`，可用 `NX_CGROUP_ROOT`
  覆盖）可写时为每个服务建 `nexora/<unit>` 并写入 `cgroup.procs`；停止/清理优先 `cgroup.kill`，
  没有该文件则读 `cgroup.procs` 后逐 PID `SIGKILL`。Manager 崩溃留下的空同名 cgroup 会被复用，
  非空同名 cgroup 则拒绝接管。cgroup 不可用或 attach 失败就销毁该 cgroup、退回进程组语义。
  Manager 退出时销毁自己创建的 cgroup。
- **重启限流**：`StartLimitIntervalSec`（默认 10s）× `StartLimitBurst`（默认 5 次）。窗口内
  达到 burst 即放弃重启、置 `FAILED` 且 `desired=STOPPED`；窗口滑过后计数归零。
  `StartLimitIntervalSec=0` 表示不做限流（会无限重启，慎用）。
- **退出码分类**：`SuccessExitStatus=0 42 143`（最多 8 个，0 隐含成功），用于把约定的非零退出码视为干净退出，
  影响 `Restart=on-failure` 与状态转移。
- **自动重启门禁**：自动重启仍按 `Requires` 检查依赖；依赖未运行时只等待，不消耗
  `RestartSec`/启动配额；依赖被显式停止时取消该 Unit 的 Run 意图，不复活依赖者。
- **依赖与并发**：同一波次中互不依赖的单元并行启动；`start`/`restart` 等待期间持续驱动整个管理器，
  不再阻塞其他单元推进。
- **restart 连接语义**：对运行中的被依赖单元发起重启时，依赖它的单元按反向依赖一起停止，并等到该单元进入新一代后才重新启动。
  若该单元已经在一次独立 STOP 中处于 `STOPPING`，迟到的 RESTART 只排该单元自己，先前 STOP 已经停下的依赖者不会自动复活。
- **环境**：`Environment=KEY=VALUE ...`（最多 32 条）与 `EnvironmentFile=`（最多 4 个，按出现顺序加载、后者覆盖同名键），仅对服务主进程生效。
- **时长语义**：`TimeoutStartSec` / `TimeoutStopSec` / `TimeoutReloadSec` / `RestartSec` / `StartLimitIntervalSec`
  接受小数与 `s` 后缀（`0.5`、`2.25s`），`0` 表示"不额外等待/用默认"，内部按毫秒保存。
- **身份**：`User=` / `Group=` 支持用户名与数字 UID/GID。
- **原子加载**：目录内任一 `*.service` 非法则整批拒绝，不留下半加载注册表。
- **测试**：状态机全转换矩阵、IPC 编码/解码与非法帧、Unit 解析与整目录原子拒绝、
  Manager + `nx-ctl` 的启停/依赖/失败重置/daemon-reload/enable 集成测试。
- **IPC 控制面**：Unix domain `SOCK_STREAM`，单连接单请求，`SO_PEERCRED` 校验 uid，
  请求受理即返回；START/STOP 由 Manager 事件循环推进，`nx-ctl` 轮询 `pending` 到稳定态，
  socket 权限 `0600`，未知操作/半帧/断连都不会改变 Manager 状态；`capabilities` 查询内核能力与
  降级状态。

## 内核能力与降级

`nx-ctl capabilities` 给出启动时探测到的能力级别：`cgroup=full|partial|none`、
`cgroup_attach`、`cgroup_kill`、`notify` 路径或 `abstract`、`proc=starttime|pid-only`、
`pidfd=yes|no`、`peercred=yes|no`。Unit 状态行另有 `degraded=none|cgroup-off|cgroup-create|cgroup-attach`
（notify 走抽象 socket 时看 `notify=@...`）。

- **cgroup v2 不存在或不可写**：`cgroup=none`，所有服务走 `setpgid` 进程组；`KillMode` 照常生效。
- **没有 `cgroup.kill`**：按 `cgroup.procs` 逐 PID `SIGKILL`，接受读/杀之间的竞态。
- **notify 目录不可写**：改用抽象 Unix socket `@nx-notify-<pid>-<unit>`，`NOTIFY_SOCKET` 仍可用。
- **没有 `SCM_CREDENTIALS`**：notify 接受无凭据的 `READY=1`，用 0660（同组可写，便于 `User=` 服务回报）与每 Unit 独立 socket 补偿。
- **没有 procfs `starttime`**：降级为仅 PID 校验，`proc=pid-only`，失去 PID 复用防护。
- **没有 pidfd**：信号路径回退为 `starttime` 校验后 `kill(pid)`，校验与投递之间仍有一个理论上的
  PID 复用窗口；`pidfd=yes` 时先 open pidfd、再校验身份、最后 `pidfd_send_signal`，该窗口消失。
- **没有 `SO_PEERCRED`**：IPC 不降级，直接拒绝连接；无法确认对端身份时不允许提交管理请求。

降级路径可以用环境变量强制复现，便于验证：`NX_NOTIFY_TRANSPORT=abstract` 强制抽象
notify socket，`NX_NOTIFY_DIR` 指定 notify 目录（不可写则回落），`NX_PROC_IDENTITY=pid`
强制只用 PID 校验，`NX_PIDFD=off` 强制走 `starttime` + `kill(pid)` 的降级信号路径。
它们只改变对应能力的探测结果，不改变状态机。

## 未实现（不要当成可用）

- 完整 PID 1 职责：作为 PID 1 运行时的会话/控制台初始化、全系统 reaper 接管与重启协调；
  当前 Manager 收到 `SIGTERM` 会按反向 `Requires` 分波停掉已加载的活动 Unit，但不做全系统
  进程广播；关闭预算内未收尾时以退出码 `4` 报告不完整关闭。
- cgroup 资源记账与限制（`MemoryMax`、CPU 权重、`AllowedCPUs`）；当前只做归属与整组终止，
  且 attach 与进程退出存在竞态（见下方已知限制）。
- Socket / Timer / Path 等其它 Unit 类型；`Type=notify-reload`。
- 二进制 Journal 格式、审计回放、转换历史、operation ID。
- 真实的 Socket/Timer Unit；当前只有 `.service` 与 `.target` 两类 Unit。
- `daemon-reload` 的增量 diff 输出、Unit 改名/依赖重排后的运行中实例迁移。
- Fuzz、musl / 多架构 / sanitizer 验证。

## 构建

依赖：Meson >= 1.3、Ninja、支持 C23 的 C 编译器与支持 C++17 的 C++ 编译器
（Release 还需 Full LTO 支持）。C 与 C++ 只在稳定 C ABI 边界交互，异常不跨越边界。

```sh
# Debug
meson setup bdir/debug --buildtype=debug -Dc_std=c2x
ninja -C bdir/debug

# Release（-O2 + Full LTO，未开 LTO 会在 configure 阶段报错）
meson setup bdir/release --buildtype=release -Dc_std=c2x -Db_lto=true
ninja -C bdir/release
```

正式基线是 Ubuntu 24.04 及以后的发行版（GCC 13.3 / Clang 18）。GCC 13 与 Clang 18 也尚未把 `c23` 暴露为 `c_std` 取值，默认选项使用 `c2x`（同一 C23 标准）。CI 在 Ubuntu 24.04 上同时跑 GCC 与 Clang，并额外跑一次 GCC Full LTO 构建。

产物：

- `bdir/debug/src/manager/nx-manager`
- `bdir/debug/src/ctl/nx-ctl`

工程约束：任何受版本控制的文本文件 ≤ 700 行，由 `tools/check_line_limit.py` 在 CI 中强制检查，项目自身代码 `-Werror`，`b_ndebug=false`（Release 也不靠
`NDEBUG` 删除安全检查）。

## 测试

测试目标与生产模块统一由仓库根目录的 Meson 工程管理；`tests/meson.build` 是顶层构建的一部分，
不是独立工程。Debug 构建后运行完整测试：

```sh
meson test -C bdir/debug --print-errorlogs
```

Release、GCC 和 Clang 使用各自独立的 Meson build directory，配置后同样运行
`meson test -C <build-dir> --print-errorlogs`。测试目标、集成场景、严格契约和当前验证状态见
[`tests/README.md`](tests/README.md)。不要使用独立 Makefile 或单独配置 `tests/` 目录。


## 运行

开机启动清单：`NX_BOOT_DIR`（默认 `/etc/nexora/boot`）中的文件名即 Unit 名，Manager 启动时逐个拉起；
`nx-ctl enable/disable` 增删该文件，不改变当前运行状态。把 `default.target` 放进开机清单后，
所有 `[Join] Want=default` 的 Unit 会变成它的 `Wants` 成员；不再需要 `[Install]` 或 `.wants` 符号链接。

```sh
# 单元目录（目录、单个 .service 或旧式 name=/abs/path 行文件均接受）
export NX_UNIT_FILE=/etc/nexora/units
export NX_SOCKET_PATH=/run/nexora/control.sock   # 默认值即此路径

./nx-manager --serve
```

`socket` 目录需可写；作为 PID 1 或 root 运行时使用默认路径，非特权环境请显式改
`NX_SOCKET_PATH`，并把 `NX_UNIT_FILE` 指向可读目录。

## Unit 文件

`*.service` / `*.target`。`.service` 使用 `[Unit]` / `[Service]`；`.target` 使用 `[Unit]` / `[Target]`。
未知键直接拒绝（大小写敏感，不支持行尾注释）。

```ini
[Unit]
Description=example worker
Requires=base
Wants=metrics
After=base

[Service]
Type=simple
ExecStart=/usr/bin/example --serve
ExecStartPre=/usr/bin/example --check
ExecStartPost=/usr/bin/true
ExecStop=/usr/bin/example --shutdown
ExecReload=/usr/bin/example --reload
WorkingDirectory=/var/lib/example
Environment=MODE=prod LOG_LEVEL=info
TimeoutStartSec=5s
TimeoutStopSec=3s
Restart=on-failure
RestartSec=1s
```

`.target` 是无进程的分组 Unit，`[Target]` 只描述 target 自身：

```ini
[Target]
Description=production group
```

成员在服务侧用 `[Join]` 声明，加载后自动反转为 target 的成员关系：

```ini
[Join]
Want=production
```

支持键：

| 段 | 键 | 说明 |
|---|---|---|
| `[Unit]` | `Description` | 最长 95 字符 |
| | `Requires` / `Wants` / `BindsTo` / `PartOf` / `After` / `Before` | 空格分隔，各最多 4 个；被引用 Unit 必须存在；`BindsTo` 同时是硬启动依赖和运行期失败绑定；`PartOf` 仅传播停止/重启，`Before` 参与启动排序 |
| `[Target]` | `Description` / `Requires` / `Wants` / `BindsTo` / `PartOf` / `After` / `Before` | 仅 `.target`；无进程。`Requires/Wants` 是 target 自身的直接依赖；成员加入用 `[Join]` |
| `[Join]` | `Want` / `Require` | `.service` 或 `.target` 声明加入目标；加载后反转为 target 的 `Wants` / `Requires`；目标必须已存在且为 `.target` |
| `[Service]` | `Type` | `simple`（默认）/ `exec` / `oneshot` / `forking` / `notify` |
| | `ExecStart` | 必填，首个 token 必须绝对路径，最多 8 个参数 |
| | `ExecStartPre` | 可选，最多 4 条；按文件顺序串行，全部成功后才执行 `ExecStart` |
| | `ExecStartPost` / `ExecStop` / `ExecStopPost` / `ExecReload` | 可选，各一条 |
| | `RemainAfterExit` | 仅 `oneshot`：成功退出后保持 RUNNING（无进程） |
| | `PIDFile` | 仅 `forking`：绝对路径，读单个 PID |
| | `WorkingDirectory` | 绝对路径 |
| | `Environment` | `KEY=VALUE`，空格分隔，最多 8 条 |
| | `EnvironmentFile` | 绝对路径；文件内 `KEY=VALUE` 覆盖同名 `Environment` |
| | `User` / `Group` | 名称；加载期解析，未知账号拒绝；root 下 `initgroups`+`setgid`+`setuid`，非 root 只能切到自身身份 |
| | `TimeoutStartSec` | `0..60s`；`0` 表示 simple/exec 不等待就绪，非 0 时等待该窗口确认没有立即退出（超窗仍存活即启动成功） |
| | `TimeoutStopSec` | `1..60s`，默认 `2s` |
| | `TimeoutReloadSec` | `0..60s`，默认 `30s`；`0` 采用相位策略表默认值 |
| | `KillMode` | `control-group`（默认，整组 TERM→KILL）/ `mixed`（主进程 TERM，主进程退出即整组 KILL，组消失才算停止）/ `process`（只处理主进程）/ `none`（不发信号，等进程自行退出） |
| | `KillSignal` | `TERM`（默认）/ `INT` / `QUIT` / `HUP` / `KILL` / `USR1` / `USR2`，可带 `SIG` 前缀 |
| | `Restart` | `none` / `on-failure` / `always` |
| | `RestartSec` | `0..3600s`，默认 `1s`；`0` 表示不等待 |
| | `StartLimitBurst` | `1..50`，默认 `5` |
| | `StartLimitIntervalSec` | `0..3600s`，默认 `10s`；`0` 关闭限流 |

`Type=notify` 时 Manager 会建 `NOTIFY_SOCKET`（默认 `/run/nx-notify`，不可写时回落
`/tmp/nexora-notify`，目录 0700），并把该路径注入服务主进程环境；只接受来自服务主进程
pid 的 `READY=1`。

限制：命令支持双引号分组和 `\"` / `\\` 转义，但不做变量展开、`$MAINPID` 展开、`%` 说明符或 shell 操作符；不支持行尾注释。

已知限制：cgroup 在非 root 运行时通常不可写，此时全部走进程组语义；`cgroup.procs` attach
发生在 spawn 之后，服务若在 attach 前就 fork 出子孙，这些进程不会被纳入 cgroup（进程组语义
仍覆盖它们）。

## nx-ctl

```sh
nx-ctl [--socket PATH] [--timeout MS] COMMAND [UNIT]
```

| 命令 | 说明 |
|---|---|
| `ping` | 探活 |
| `version` | 查询 Manager 版本与构建类型 |
| `status [UNIT]` | 无参数返回 `units=N`；带 Unit 返回状态行 |
| `show UNIT` | 单个 Unit 完整状态行 |
| `list-units`（别名 `list`） | 列出全部 Unit 及状态 |
| `is-active UNIT` | 打印状态词；仅 RUNNING 返回 0 |
| `start UNIT` | 启动（先满足 Requires） |
| `stop UNIT` | 停止（先停依赖方） |
| `restart UNIT` | STOP→START，代次各推进一次 |
| `reload UNIT` | 提交异步 `ExecReload` 作业，状态不变，轮询 `pending=reload` 到结束 |
| `reset-failed UNIT` | 清理完成后清除 `FAILED` 与限流计数，回到 `STOPPED` |
| `daemon-reload` | 重新读取单元来源并原子替换定义（不重启任何服务） |
| `try-restart UNIT` | 仅 RUNNING 时重启，否则幂等空操作 |
| `inspect UNIT` | 生命周期、操作/相位、资源与重启预算的结构化一行 |
| `failures` | 列出全部 FAILED Unit 及阶段/错误码/代次 |
| `list-dependencies UNIT` | 输出 requires/wants/after/before |
| `enable UNIT` / `disable UNIT` | 维护开机启动清单（`NX_BOOT_DIR`，默认 `/etc/nexora/boot`） |
| `is-enabled UNIT` | 打印 enabled/disabled，仅 enabled 返回 0 |

状态行示例：

```
name=demo state=RUNNING desired=RUNNING gen=3 type=simple policy=on-failure restarts=0 active=active sub=running result=success
```

`active= / sub= / result=` 是派生展示视图（映射规则见 `docs/semantics.md`），不参与状态机判定。

失败时额外带 `stage=`（`START` / `RUNTIME` / `STOP` / `CLEANUP`）。

退出码：`0` 成功、`1` 失败、`2` 用法错误、`3` 超时或 is-active 非运行、`4` 权限拒绝、
`5` 不支持。`nx-manager` 自身的退出码另有一套：`0` 干净退出、`1` 未实现、`2` 用法错误、
`4` 关闭预算耗尽仍有 Unit 未收尾。

## IPC 协议

- 传输：Unix domain `SOCK_STREAM`，单连接单请求，服务端处理完即关闭连接。
- 请求帧：`NXIP/1 <op> <unit|-> <timeout_ms>\n`，行上限 1024 字节。
- 响应帧：成功 `NXIP/1 OK <payload>\n`，失败 `NXIP/1 ERR <code> <message>\n`，单行，
  缓冲上限 1024 字节；解析器拒绝超容量内容、无行结束符以及首帧之后的任何尾随字节。
- 操作：`ping / version / status / start / stop / restart / reload / reset / daemon-reload / list`。
- 错误码：`OK / BAD_REQUEST / UNSUPPORTED / TIMEOUT / PERMISSION / MANAGER / CONNECT /
  PROTOCOL / IO / BUSY`。
- 权限：`SO_PEERCRED` 取 uid，仅允许与 Manager 同 uid 或 uid 0；socket 文件 `0600`。
- 启动恢复：若 socket 路径上已有残留 inode，只有它是当前 uid 的 Unix socket 且连接被拒绝时
  才回收；仍能接受连接的 socket 视为另一个存活 Manager，启动失败而不 unlink。
- 状态一致性：请求只经 `nx_manager_handle_request` → 编排层 → 状态机/驱动，任何路径都
  不能直接写 `nx_service`；请求失败、半帧断连不会触发状态转换。

## 目录结构

```
include/nx/   公开头文件（version/service/operation/runtime/instance/ipc/control/unit）
src/common/   版本信息
src/service/  状态机、转换规则、操作相位、分步驱动器（driver.c）
src/runtime/  进程派生/身份校验/信号/回收（process.c），钩子执行与 notify 收包（exec.c）
src/units/    .service 解析、注册表、目录原子加载、依赖图排序（graph.cpp，C++17）
src/manager/  IPC 请求处理（control.c）、依赖编排/监督/退出检测（orchestrate.c）、入口
src/ctl/      命令行客户端
docs/build.md 构建细节
```

## 配置重载与失败清除

`daemon-reload` 的语义：

- 先把单元来源完整解析到临时注册表并做全量依赖校验（含 Requires/After 环），任何一处非法就整批拒绝，
  现有注册表一个字节都不改。
- 合并规则：同名 Unit 只替换定义（不碰运行态、期望态、代次与重启计数）；新增文件追加；
  目录来源下删除文件会移除对应 Unit。
- 下列情况整批拒绝：Unit 正在操作中（operation 非终态）、要删除的 Unit 不是 `STOPPED`
  或仍有进程/清理待办/notify 资源、运行中的 Unit 改变 `Type`、合并后超过 16 个 Unit。
- 替换定义对 RUNNING 的服务只影响“下一次启动”的 ExecStart 与后续停止用的
  `TimeoutStopSec`/`ExecStop`，不会打断当前进程；不自动重启、不重新执行 ExecStartPre。
- 来源是单个 `.service` 文件时只更新该文件对应的 Unit，不删除其它已加载 Unit（与目录来源的全量语义不同）。

`reset-failed` 的语义：

- 先做一次 `cleanup_if_idle`；若进程/进程组/cgroup 仍未清空，返回 `CLEANUP_PENDING`，
  绝不以“清状态”绕过资源回收。
- 清理完成后清 `FAILED`、`failure_stage`/`failure_code`、自动重启计数与限流窗口、重启意图，
  回到 `STOPPED`（`desired=STOPPED`）。
- 对非 `FAILED` 状态是幂等空操作，退出码 0。

## 生命周期

| 状态 | 含义 |
|---|---|
| `STOPPED` | 未运行，可接受 START |
| `STARTING` | 启动操作进行中 |
| `RUNNING` | 就绪并持有进程（oneshot+Remain 可无进程） |
| `STOPPING` | 停止操作进行中 |
| `FAILED` | 启动/运行/清理失败，保留失败阶段与错误码，需清理后重试 |

关键规则：`STARTING + STOP` → `STOPPING` 并在停止后执行重启意图；`STOPPING + START` →
继续停止并置 `restart_after_stop`；失败置 `cleanup_pending`，未清理完成时 START 只置
`start_after_cleanup` 排队，不进入 `STARTING`，清理完成后由监督循环直接启动，STOP 可撤销；
`FAILED` 不会被普通事件覆盖，只能经 `CLEANUP_COMPLETED` → `RESET` 清除。

## License

尚未添加许可证文件；在补齐前请按仓库所有者的默认版权处理。
