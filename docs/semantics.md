# Nexora 服务生命周期契约（基础版）

本文是 Nexora Service Manager 当前实现的**事实契约**。它描述“代码现在保证什么”，
不是 systemd 兼容清单；与 systemd 同名并不代表行为等价。设计沿革见 Issue #1，
实现与缺陷见 Issue #2。

## 1. 三层模型

- **主状态（Current State）**：`STOPPED / STARTING / RUNNING / STOPPING / FAILED`，
  由状态机唯一持有，任何时刻只有一个值。
- **期望状态（Desired State）**：`STOPPED / RUNNING`，表达调度意图，不等于事实。
- **操作（Operation）与相位（Phase）**：控制面请求是 `START / STOP / RESTART / RELOAD`，
  内部实际执行的 operation kind 只有 `START / STOP / RELOAD`（`RESTART` 拆成 STOP 子操作后
  再执行 START 子操作，`NX_OP_KIND_RESTART` 不会被 `nx_operation_begin` 接受）；START/STOP
  相位从 `VALIDATE … STOP_COMPLETE`，RELOAD 使用独立的 `VALIDATE → RELOAD_EXEC →
  RELOAD_COMPLETE`，不复用启动相位。相位只描述当前操作进度，不参与主状态判定。

对外展示的 `active= / sub= / result=` 是派生视图，不是第二套状态。派生规则见第 6 节。

## 2. 主状态转换表（唯一合法集合）

| 当前 | 事件 | 结果 | 守卫 |
|---|---|---|---|
| STOPPED | START_REQUESTED | STARTING | — |
| STOPPED | STOP_REQUESTED | STOPPED（清 `desired`，取消自动重启） | — |
| STARTING | START_REQUESTED | STARTING（幂等） | — |
| STARTING | READY_CONFIRMED | RUNNING | — |
| STARTING | START_FAILED / START_TIMEOUT / DEPENDENCY_FAILED | FAILED | — |
| STARTING | STOP_REQUESTED | STOPPING | — |
| RUNNING | START_REQUESTED | RUNNING（幂等） | — |
| RUNNING | STOP_REQUESTED | STOPPING | — |
| RUNNING | RUNTIME_EXIT | FAILED | — |
| RUNNING | CLEAN_EXIT（exit 0 或命中 `SuccessExitStatus`） | STOPPED；`Restart=always` 保持 `desired=RUNNING`，其它策略随即用 STOP_REQUESTED 清 Run 意图 | — |
| STOPPING | START_REQUESTED | STOPPING，置 `restart_after_stop` | — |
| STOPPING | STOP_REQUESTED | STOPPING（幂等） | — |
| STOPPING | STOP_COMPLETED | STOPPED | — |
| STOPPING | CLEANUP_FAILED | FAILED | — |
| FAILED | CLEANUP_COMPLETED | FAILED（只清 `cleanup_pending`） | — |
| FAILED | START_REQUESTED | FAILED（置 `start_after_cleanup`） | `cleanup_pending` |
| FAILED | STOP_REQUESTED | FAILED（取消排队 START） | — |
| FAILED | RETRY_REQUESTED | STARTING | 无清理待办 |
| FAILED | RESET_REQUESTED | STOPPED | 无清理待办 |

表外组合一律 `NX_ERR_ILLEGAL_TRANSITION`，不静默兜底、不“看起来成功”。表本身由
`static_assert` 锁定为 21 条事件规则；只读判定入口 `nx_service_transition_check` 与
`nx_service_apply` 共用同一套守卫选择逻辑，只返回结果、不改服务状态。

每条规则同时声明自己的 `action`，副作用由动作执行，不再由事件名在表外推断。例如
`STOPPING + START_REQUESTED` 显式使用 `START_QUEUE_RESTART`，`FAILED + START_REQUESTED`
显式使用 `START_QUEUE_CLEANUP`。新增规则必须同时给出目标状态、守卫和动作；动作与失败事件
不匹配时表选择直接返回 `NX_ERR_INVALID_ARGUMENT`，避免“表改了、副作用没改”的半更新。
`nx_service_transition_table_valid` 进一步对整张表做结构自校验：枚举范围、禁止重复
`from+event`、动作/守卫与目标状态一致、失败动作必须对应失败事件。测试直接调用该入口，
不复制私有规则表。Manager 在开始 serving 前调用 `nx_manager_self_check()`；自检失败时
拒绝启动并以退出码 **5** 结束，避免带着与语义不一致的状态机对外服务。

副作用：START 置 `desired=RUNNING`；STOP 置 `desired=STOPPED`；从 STOPPING 收到的 START
只记录重启意图；从 FAILED 收到、且清理尚未完成的 START 只记录 `start_after_cleanup` 排队意图；
STOP_COMPLETED 清失败信息与 `cleanup_pending`；失败事件写
`failure_stage`/`failure_code` 并置 `cleanup_pending`，同时**取消** `restart_after_stop` 与
`start_after_cleanup`——停止清理失败后，之前排队的重启不再自动发生，必须显式 `reset-failed`
或新的 START 重新建立意图。

`nx_service_apply` 是原子的：先把转换与副作用算到候选副本，校验
`nx_service_invariant_holds` 通过后才整体发布；失败返回错误码，原状态一个字段都不改。不变量
额外要求“无失败阶段则 `failure_code==0`”“`start_after_cleanup` 与 `restart_after_stop`
不可同时为真”，以及 `STOPPING + desired=RUNNING` 必须同时置有 `restart_after_stop`：
停止中的运行期望只能来自一次排队的 START/RESTART，不能是一个无来源的半状态。反过来，
`start_after_cleanup` 只允许出现在 `FAILED + desired=RUNNING`，`restart_after_stop` 只允许
出现在 `STOPPING + desired=RUNNING`；这两个排队标记不能漂到别的状态。

## 3. 操作仲裁

- 同一 Unit 同一时刻只有一个操作在跑（`operation` 非终态），由 Manager 串行推进，不存在并发交错。
  这一条由 `nx_operation_begin` 本身强制：若已有非终态 operation，除 `STOP` 可以接替正在进行的
  `START`（取消启动并接管其 hook/进程）外，其它任何开始都会返回 `NX_ERR_ILLEGAL_TRANSITION`，
  不会覆盖旧 operation、旧 hook 或旧进程句柄。`START` 还要求主状态为 `STOPPED`，且没有未回收的
  钩子、主进程句柄、存活进程组或未终态作业；资源债务未清时返回 `NX_ERR_CLEANUP_PENDING`，不会
  覆盖旧句柄或复用旧进程组。
- START/STOP 每次开启新操作时 `generation+1`；RELOAD 复用当前代次（它不改变主进程身份）。
  钩子结果带代次校验。启动进程或钩子句柄若属于其它代次，不会被当作
  当前 START/RELOAD 的完成证据，而是以 `NX_ERR_STALE_GENERATION` 失败并交给清理回收。计数值到达
  `UINT64_MAX` 时拒绝开启新 START/STOP 操作（不会回绕到 0 让旧代次重新匹配）。
- 每个 job 边同时记录自己的 `job_generation` 与单调 `job_id`。`job_generation` 是代次栅栏，
  `job_id` 是可观测的作业标识；RELOAD 故意复用代次时，`job_id` 仍能区分前后两次作业。
  `job_counter` 到 `UINT64_MAX` 时不再递增或复用旧 ID；新的 START/STOP/RELOAD 在产生副作用前
  拒绝，已启动操作内的后续绑定失败也不得发布重复 ID。START/STOP/RELOAD 的每一步在发布任何事件前都先核对
  它是否等于当前 operation 代次；不相等说明这是旧操作遗留的异步完成，直接丢弃该 job 边（不改变
  service、不推进新 operation），因此迟到的退出/钩子/job 完成不会把新代次误推成 `RUNNING` 或
  `STOPPED`。
  丢弃后该 operation 已经没有活 job 边可发布完成事件，下一次步进会收束而不是永久挂起：
  START 以 `FAILED(START)`（`failure_code=NX_ERR_STALE_GENERATION`）进入清理；STOP 以
  `FAILED(STOP_CLEANUP)` 保留剩余资源债；RELOAD 把 operation 置为失败、`reload=failed`，Unit
  仍是 `RUNNING`，未回收的 reload 钩子交给清理。新 job 绑定时会清空上一次的 stale 标记，
  不会把标记带进后续操作。
- 复合请求按完整预算预检：`RUNNING/STARTING` 的 `restart` 需要 STOP 和 START 两个代次，
  `STOPPING` 的排队 restart 需要后续 START 一个代次，`STOPPED/FAILED` 的 start 需要一个代次。
  预算不足时在任何 intent、`desired`、依赖者状态或重连标记变更之前返回
  `NX_ERR_ILLEGAL_TRANSITION`。
- 成功终态（`START_COMPLETE/STOP_COMPLETE`）之后的迟到失败只返回 `NX_ERR_ILLEGAL_PHASE`，
  不把已完成的操作改写成 `FAILED`。因此 `ExecStartPost` 仍在 `WAIT_READY` 内执行：
  `START_COMPLETE` 只在主进程与全部 post 钩子成功后才推进，post 钩子失败仍能合法地把操作
  标为 `FAILED`，不会出现“服务 FAILED、操作却已完成”的配对。取消一次尚未完成的 START
  （例如 STOPPED 上残留的 START job）时，主进程和钩子都只做一次 `SIGKILL` + 非阻塞 `reap`
  尝试；未确认回收的子进程继续由实例持有，交给 cleanup 分步完成，取消路径本身不阻塞 Manager
  事件循环。停止路径会为旧钩子保留一个很短的同步回收窗口，避免在 `ExecStop` 启动时与旧钩子
  争抢同一个句柄。
- 重复 START/RUNNING、重复 STOP/STOPPING 是幂等；冲突请求（STARTING 收到 STOP、
  STOPPING 收到 START/RESTART）按第 2 节表处理，不新开第二个操作。
- 仲裁细则（P38 固化，集成测试锁定）：
  - `STARTING` + `STOP`：受控取消，已创建的资源走停止与清理，完成前不报 `STOPPED`。
  - `STOPPING` + `START`：只登记期望状态，等本次停止真正完成后再启动。
  - `STOPPING` + `RESTART`：合并为一次"停完再起"，不报错、也不打断清理。
  - `RUNNING` + `START`：幂等，不重置代次、不重启进程。
  - `FAILED` + `START`/`RESTART`：视为显式重试。清理未完成时不再立即返回
  `NX_ERR_CLEANUP_PENDING`，而是把 `desired` 置为 `RUNNING` 并记录 `start_after_cleanup`，
  由监督循环在清理屏障满足后直接启动；该请求不消耗自动重启配额，也不受 `Restart=` 策略阻挡。
  同一期间收到 STOP 会清除排队意图并把 `desired` 写回 `STOPPED`，失败态与清理债务保留。
  无清理待办时仍走 `RESET → START`，且仍受时间窗约束（见 §8）。
- 请求落入状态机：START/RESTART 在 Unit 已处于 `RUNNING/STARTING/STOPPING` 时，先把
  `desired=RUNNING`（`STOPPING` 还需置 `restart_after_stop`）写进状态机，再登记调度意图；
  `STOPPING` 上收到 STOP 则写回 `desired=STOPPED` 并取消排队中的 restart；`RUNNING`/`STARTING`
  上收到 STOP 同样在请求时刻写回 `desired=STOPPED`，调度器随后从 `STOPPING` 启动停止操作。
  `nx_service_instance_stop_begin` 因此接受 `STOPPING` 起始状态，并识别“请求已记录”而不再重复发
  `STOP_REQUESTED`。`inspect` 看到的 `current/desired` 是请求发生时刻的契约，而不是等操作真正开始后
  才补写。
- `STOPPING` 上收到 RESTART：只把该 Unit 自己的 START 排到本次停止之后；先前显式 STOP
  已经停下的依赖者不会被“复活”，也不会被改写为 restart 重连事务。需要它们回来时必须显式启动。
- `STOPPED` 上的 STOP：对 `Restart=always` 的干净退出（`STOPPED` + `desired=RUNNING`）是有效请求，
  状态保持 `STOPPED` 但把 `desired` 写回 `STOPPED`，从而取消后续自动重启；对本来已 `desired=STOPPED`
  的 Unit 是幂等。
- 请求失败、客户端断连、响应超时只影响该次 IPC 交互；Unit 状态只由状态机事件推进。
- `restart` 不是第三套启停实现：先完成 STOP 子操作，再执行 START 子操作。

## 4. 启动/停止相位

Start：`VALIDATE → WAIT_DEPS → PREPARE → EXEC_START → WAIT_READY → START_COMPLETE`。
Stop：`QUIESCE → EXEC_STOP → SEND_TERM → WAIT_EXIT → SEND_KILL → REAP → RELEASE → STOP_COMPLETE`。

`ExecStopPost` 在目标进程组消失后、`RELEASE/STOP_COMPLETE` 之前执行；其退出码、超出
`TimeoutStopSec` 或被信号杀死都只记录，不改变停止结果。Manager 收到 `SIGTERM/SIGINT`
时先对所有活动 Unit 走同一停止流程，再释放 notify 与 cgroup。

若上一条钩子（例如启动期的 `ExecStartPost`）尚未确认回收，停止不会启动新的 `ExecStop`，
而是先回收仍由该 Unit 持有的句柄；因此这次停止可能跳过 `ExecStop`，但不会覆盖或泄漏
未回收的子进程。任一钩子启动都必须先确认没有仍活跃的旧句柄。

相位等待由编译期策略表统一解析：`WAIT_READY`、`EXEC_STOP`、`WAIT_EXIT` 默认 60s，
`RELOAD_EXEC` 默认 30s，均可由 Unit 配置覆盖并受 60s 上限约束；`REAP` 固定 500ms，
不接受配置。配置为 0 表示采用表内默认值，超过上限会被钳制到上限。新增
`TimeoutReloadSec` 专门约束 `ExecReload`，不再借用启动或停止超时。该表由 Manager
启动自检和 `test-phase-policy` 同时校验。

不适用阶段按 Type 跳过，但进入/退出条件固定：

- `simple/exec`：进程创建成功即候选就绪；只做最多 100ms（且不超过 `TimeoutStartSec`）的
  立即退出探测，超窗仍存活视为成功，不再把整个 `TimeoutStartSec` 当成必须等待的窗口。
  deadline 到达时先做最后一次 `poll/reap`，跨越探测边界的退出仍按 `START_FAILED` 处理；
  之后再退出才进入 RUNTIME 路径。`TimeoutStartSec` 仍限制前置/后置钩子和 `notify/forking`
  的就绪等待。
- `oneshot`：退出码 0 且 `RemainAfterExit=yes` → RUNNING（无进程）；否则走完整停止相位回 STOPPED。
- `forking`：父进程退出 0 后等 `PIDFile` 出现并收养目标进程，目标进程不是 Manager 子进程。
  等待预算取 `TimeoutStartSec`（未设置时为 60s），耗尽按 `START_TIMEOUT` 失败；PIDFile 必须是
  普通文件、非符号链接且非 world-writable，读取时用 `O_NOFOLLOW` 打开，避免路径被替换成指向
  任意存活进程的 PID。
- `notify`：只接受主进程 pid 的 `READY=1`；等不到确认时按 `START_TIMEOUT` 进入
  `FAILED(START)` 并清理主进程，不允许出现 STARTING 但无 pending job 的悬空状态。

## 5. 依赖模型（Nexora 自己的选择）

当前采用**强包含模型**，而不是 Dinit 式激活引用计数：

- 启动：先按 `Requires ∪ Wants` 闭包 + `After` 拓扑顺序启动依赖；`Requires` 失败即整体失败，
  `Wants` 失败只记录不阻断。被启动 Unit 在闭包内观测到 `FAILED` 的可选依赖后，会在
  `status`/`inspect` 的 `wants_failed=` 字段按名称列出（逗号分隔）；该回执属于本次启动闭包，
  新的 START/RESTART 会清空，可选依赖随后被 reset 也不会自动抹掉已记录的历史。`Requires` 环在加载期整批拒绝，`After` 环在启动期拒绝。
- 停止：按反向 `Requires` 先停依赖者，再停被依赖者。也就是说“依赖者不能比依赖活得久”。
  只被标记 `stop_intent/restart_intent`、但仍处于 `RUNNING/STARTING/STOPPING` 的依赖者仍会
  阻止被依赖者开始停止；调度按波次推进，直到依赖者真正离开活动状态。`Wants` 不做这个约束。
- 停止信号按 `KillMode`：
  - `control-group`（默认）：整组 TERM→KILL，等组消失才算停止完成。
  - `mixed`：TERM 只发主进程；主进程退出后立即 KILL 整组，整组消失才算停止完成。组 ID 在确认消失前
    一直保留，管理器仍按"持有资源"收尾。
  - 主进程自行退出但进程组仍有后代时，Manager 只发一次 TERM 并记录 200ms 宽限；到期的 KILL
    与组回收在清理步进中完成，不在 IPC/事件循环线程里 `sleep`。因此独立客户端在组清理期间仍可被服务。
    cgroup 清理同样走单次 `cgroup.kill` 或一轮逐 PID `SIGKILL`，本轮不收敛就留给下一个 tick，
    不在事件循环里自旋等待。只有 Manager 关停阶段的最终回收会重试到关停预算耗尽。
  - `process`：TERM/KILL 都只针对主进程，刻意保留的子进程不属于本 Unit 的清理责任。
  - `none`：不发任何信号；只有进程在 `TimeoutStopSec` 内自行退出才算 `STOPPED`，否则停止超时进入
    `FAILED(STOP_CLEANUP)`，Manager 不会替它决定生死。后续清理步进同样遵守这条边界：不补发
    `SIGKILL`，保留主进程句柄等待自行退出；资源一直未回收时 Manager 关停以未清债务退出，而不是
    静默杀掉进程。
- `User`/`Group` 在加载期解析为数字身份并拒绝未知账号；root 下先 `initgroups` 再 `setgid`、`setuid`，
  非 root 仅允许切换到当前身份，否则子进程 exec 前失败并回报 `START_FAILED`。
- 显式启动依赖不会因为启动者停止而自动停止；但停止被依赖者会先停所有未停止的依赖者。
- `PartOf=parent` 只传播停止/重启，不传播启动：停止 parent 会把 PartOf 依赖者加入停止计划；
  重启 parent 时，仍处于活动状态的 PartOf 依赖者会重连。它不能替代 `Requires`，也不改变
  依赖者的 `desired` 之外的生命周期。`PartOf` 参与停止计划深度与环去重，但不参与启动拓扑。
- 启动前的 `Requires` 判定会检查完整集合：前面的依赖仍在 `STARTING` 不得掩盖后面依赖的 `FAILED`，
  否则依赖者会一直停在“等待”而不是按依赖失败处理。
- 等待依赖重启的依赖者（`reconnect_after` 非空）如果等到的是 `FAILED`，不会永久挂起：清除重连标记并按
  `DEPENDENCY_FAILED` 进入 `FAILED(START)`；显式停止被依赖者时，已停着等待重连的依赖者也会被取消排队
  （清 `start/restart` 意图与重连标记，`desired` 置回 `STOPPED`）。
- `After`/`Before` 只表达启动顺序，不隐含启动需求；`Before` 与 `After` 共同参与依赖闭包内的拓扑排序。
- `BindsTo=target` 是 `Requires` 的强化版：解析时同时镜像到 `requires_names`，因此图校验、
  启动闭包、停止顺序和 generation 预算都由同一套 Required 逻辑处理。额外语义在运行期：
  被绑定 Unit 进入 `FAILED` 时，所有仍为 RUNNING/STARTING 且 `binds_to` 指向它的依赖者会
  被强制停止，不等待其 `Restart=` 策略。显式停止被绑定 Unit 仍由反向 Requires 停止依赖者。
- `.target` 文件使用 `[Target]` 段，不允许 `[Service]` 或任何命令；它是无进程 Unit，
  启动时消费 START 相位并直接 `READY_CONFIRMED` 进入 RUNNING。
- 成员关系由成员的 `[Join]` 声明，加载完成后由 registry 翻转为 target 的 `Wants`/`Requires`：
  `[Join] Want=production` → `production.target` 的 `Wants`；`Require=critical` → `Requires`。
  目标必须存在且是 `.target`，未知/非 target 目标整批拒绝，容量仍受 4 条限制。
- 停止 target 时在反向 Required 停止计划之外，额外把 target 的 `Requires`/`Wants` 成员加入
  停止计划；重启 target 时仍活动的成员按 reconnect 语义重连。
- `default.target` 没有特殊魔法：把它 enable 到 `NX_BOOT_DIR` 后，Manager 只拉起这一个 target，
  其余成员由 `[Join] Want=default` 声明。这也是 Nexora 的安装图：没有 `[Install]`，没有
  `.wants/.requires` 符号链接。
- 不实现激活引用计数/多激活来源。`PartOf` 只做停止与重启传播；需要启动依赖时，
  各依赖者仍各自持有强包含关系，停止共享依赖会停掉全部依赖者，这是本模型的明确取舍。

## 6. 外部视图映射

`active`：`active`（RUNNING）、`activating`（STARTING）、`deactivating`（STOPPING）、
`failed`（FAILED）、`inactive`（STOPPED）。

`sub`：`dead`、`start-pre`、`start`、`start-post`、`running`、`exited`（oneshot+Remain）、
`stop`、`stop-sigterm`、`stop-sigkill`、`final-sigterm`、`failed`。由主状态 + 相位 + 是否有进程派生。

`result`：`success / start / exit / dependency / cleanup`，由 `failure_stage` 派生，附 `failure_code`。

视图只读，不参与任何转换判断；`state=` 始终是内部事实。

## 7. 进程、资源与清理

- 进程身份 = `pid + /proc/<pid>/stat starttime`，防 PID 复用。procfs 不可读时降级为
  仅 PID 校验（`capabilities` 显示 `proc=pid-only`），PID 复用窗口重新出现，只作为受限环境兜底。
- 发信号时若内核支持 `pidfd`（`capabilities` 显示 `pidfd=yes`），先 `pidfd_open` 固定进程，
  再校验 starttime，最后 `pidfd_send_signal`；校验与投递之间不再存在 PID 复用窗口。
  内核不支持时回退为校验后 `kill(pid)`。
- 回收时 starttime 不匹配说明 PID 已被复用，原实例再也无法通过该句柄回收。`nx_runtime_reap`
  仍返回 `NX_ERR_STALE_INSTANCE`（供需要区分身份的场景使用），但 Manager 的退出检测把
  stale 视为“原进程已消失”，释放句柄，不会让服务永远停在幽灵 `RUNNING`；信号路径仍以
  `NX_ERR_STALE_INSTANCE` 拒绝触碰复用后的陌生进程。
- 非 forking 服务默认使用独立进程组，停止按组 TERM（`KillSignal`，默认 TERM）→ KILL；
  `KillMode=process/none` 例外，见 §5。forking 收养进程只对单 PID 发信号，按 starttime 存活
  状态等待。
- 可选 cgroup v2 归属（`NX_CGROUP_ROOT` 可覆盖），不能创建/attach 时回退进程组语义。
- 清理屏障：`has_process=false`、进程组消失、cgroup 为空，三者同时成立才允许
  `CLEANUP_COMPLETED`；否则 `cleanup_pending` 阻止真正进入 `STARTING`。此时 START 仍可被
  记录为 `start_after_cleanup` 排队意图，但不会启动进程或推进代次。
- 停止成功或进入 `FAILED` 且没有在途作业后，监督循环关闭 notify fd 并 unlink socket 路径；
  下一次 start 会重新创建。超时之后才到达的 `READY=1` 不再把 Unit 拉回 `RUNNING`，旧 socket
  随清理关闭，避免下一次启动继承迟到的就绪消息。Manager 退出时销毁自建 cgroup。
- Manager 收到 `SIGTERM/SIGINT` 后进入关闭流程：先取消所有排队中的 start/restart 意图，
  再按反向 `Requires` 分波停止——只有没有任何 `RUNNING/STARTING/STOPPING` 依赖者时，
  被依赖 Unit 才会收到 STOP，因此依赖者不会比依赖活得更久。超过 65s 关闭预算后，
  仍处于活动状态或资源未收尾的 Unit 计入 `shutdown_unresolved`；最终资源收集成功但
  `cleanup_pending` 仍无法清除的 Unit 也计入，不把“资源消失但清理债未销账”报告成干净关闭。
  Manager 以退出码 **4** 退出。`Wants` 不参与关闭顺序。
- 运行期退出由事件循环对具体 pid 做 `waitpid`（主进程、钩子、forking 收养者分别回收），
  不使用全局 `waitpid(-1)`，避免抢走异步钩子的退出状态。

## 7.1 内核能力与降级

`nx-ctl capabilities` 输出当前探测结果，启动后不再改变：

| 能力 | 不可用时的行为 |
| --- | --- |
| cgroup v2（`cgroup.controllers` 可读） | `cgroup=none`，完全不建 cgroup，按进程组清理；`cgroup=partial` 表示可归属但没有 `cgroup.kill`，逐 PID `SIGKILL` |
| cgroup 根可写 | `cgroup_attach=no`，只保留进程组语义；attach 失败时销毁该 cgroup 并回退，不影响服务状态 |
| `cgroup.kill` | 读 `cgroup.procs` 后逐个 `SIGKILL`，并接受“读与杀之间新增进程”的竞态 |
| notify 目录 `/run/nx-notify`、`/tmp/nexora-notify` 都不可写 | 用 Linux 抽象 `AF_UNIX` 名字 `@nx-notify-<pid>-<unit>`，`NOTIFY_SOCKET` 仍可用，status 显示 `notify=@...` |
| `SO_PASSCRED`/`SCM_CREDENTIALS`（notify 发送者校验） | `peercred=no` 时接受不带凭据的 `READY=1`；socket 权限 0660（同组可写，供 `User=` 服务回报）、每个 Unit 独立路径作为补偿 |
| procfs `starttime` | 降级为仅 PID 存活/信号校验，`proc=pid-only`，不提供 PID 复用防护 |
| `pidfd_open` / `pidfd_send_signal` | 信号路径回退为“校验 starttime 后 `kill(pid)`”，保留极小的 PID 复用窗口；`pidfd=yes` 时先 open pidfd 再校验，最后经 pidfd 投递 |
| IPC `SO_PEERCRED` | **不降级**：拿不到对端 uid 就拒绝连接，socket 0600 不足以区分 root 与同 uid 进程 |

cgroup 只做归属与整组终止，不做 `MemoryMax`/CPU 权重；没有 cgroup 时全部回退到
`setpgid` 进程组，`KillMode` 仍按配置生效。降级只影响资源与收尾强度，不改变五态状态机。

释放 cgroup 时，只有 kill 与 `rmdir` 都成功才清空 `cgroup_path`；任一失败都保留路径，
记录 `cgroup-release` 降级，并让 reset/reload 继续返回 `NX_ERR_CLEANUP_PENDING`。
`nx_cgroup_destroy()` 对不存在的路径视为已释放，对非空目录返回 `NX_ERR_REAP_FAILED`。
Manager 崩溃留下的空同名 cgroup 会被复用；同名 cgroup 仍有进程时拒绝接管，避免把陌生
进程纳入本 Unit 的清理责任。
Unit 状态行的 `degraded=` 记录具体原因：`cgroup-off`（无 v2 或根不可写）、`cgroup-create`
（建目录失败）、`cgroup-attach`（写 `cgroup.procs` 失败后已销毁 cgroup）。cgroup 的 attach
发生在主进程真正出现之后，因此 `ExecStartPre` 阶段不会漏挂。

可用 `NX_NOTIFY_TRANSPORT=abstract`、`NX_NOTIFY_DIR`、`NX_PROC_IDENTITY=pid`、`NX_PIDFD=off` 强制走降级分支
做验证；这些覆盖只改能力探测结果，不改状态机。

## 8. 失败、重试与限流

- 失败阶段：`START / RUNTIME / DEPENDENCY / STOP_CLEANUP`；`FAILED` 保留阶段、错误码与代次。
- `FAILED` 不会被 START/STOP 静默覆盖；清理未完成时的 START 只排队、不改写失败信息，
  `reset-failed` 与 RESTART 的 RETRY 路径仍必须先满足“无进程、无清理待办”。
- 重启策略：`none / on-failure / always` + `RestartSec`。干净退出（exit 0 或命中
  `SuccessExitStatus`）在 `always` 下不记 `FAILED`，而是回 `STOPPED` 且保持 `desired=RUNNING`，
  由重启调度重新拉起；非 `always` 时干净退出按 inactive 处理并清空重启意图。非零退出或信号
  退出记 `FAILED/RUNTIME`。
- 自动重启同样受 `Requires` 约束：依赖未运行时不推进 `RestartSec`、不消耗启动配额；
  依赖被显式停止时通过 `STOP_REQUESTED` 取消本 Unit 的 `desired=RUNNING`，不会在依赖
  停掉后把依赖者重新拉起。依赖失败则保持等待，待其恢复后仍可自动重启。
- 限流：`StartLimitBurst`（默认 5）在 `StartLimitIntervalSec`（默认 10s）内用完即放弃，
  该 burst 计数只统计自动重启；显式 START/RESTART 不增加 `auto_restarts`，但仍受时间窗约束。
  两个键均定义在 `[Service]` 段。
  达到上限后不再自动拉起：经 `STOP_REQUESTED` 清 `desired` 并取消排队的 START/restart 意图，
  已有失败记录保持 `FAILED`（含 `STOP_CLEANUP` 债务），`Restart=always` 的干净退出则停在
  `STOPPED`；窗口滑过计数归零；`0` 表示不限流（会无限重启）。
- `reset-failed` 清失败、计数、窗口与重启意图，不改变代次（它不是一次生命周期操作）。

## 9. ExecReload 与配置重载

`reload` 是异步作业：为 RUNNING 的 Unit 启动 `ExecReload`，不新建代次、不改变
`STOPPED/STARTING/RUNNING/STOPPING/FAILED` 状态，失败也留在 `RUNNING`。它使用
`VALIDATE → RELOAD_EXEC → RELOAD_COMPLETE` 的独立 operation 相位，成功后以
`RELOAD_COMPLETE` 终结，避免把一次配置重载展示成 `START_COMPLETE`。状态行给出
`pending=reload`、`reload=running|ok|failed|none`，`nx-ctl reload` 轮询到作业结束并据此返回
0/1。作业期间拒绝同一 Unit 的 START/STOP/RESTART，避免和主进程变更交错。

`ExecReload` 超时或回收无法确认时，作业立即以失败关闭，未回收的句柄仍由该 Unit 持有并交给
清理路径，Unit 继续 `RUNNING`；在该句柄被回收前拒绝新的 `reload`，也拒绝会覆盖该句柄的
START/STOP/RESTART 组合。主进程在 `reload` 进行中退出（干净退出或 runtime 失败）时，先取消
该 `reload`（hook 交清理路径，`reload=failed`），再进入清理，避免清理回收 hook 后把已失主的
句柄误判成一次成功的 `ExecReload`。新钩子不得覆盖仍活跃的旧句柄，否则会丢失 pid 与回收责任。
停止一个仍持有旧 START hook 的 Unit 时，`ExecStop` 会让位于旧句柄回收；旧 hook 在停止专用的
短宽限内仍无法确认回收，则停止以 `NX_ERR_TIMEOUT` 进入 `FAILED(STOP_CLEANUP)`，句柄继续由
清理路径持有，而不是无限等待或另起一个 hook 覆盖它。

`daemon-reload` 先把来源解析到临时注册表并整批校验依赖，再合并；失败整批拒绝。
同名只换定义，目录来源支持增删，运行中 Unit 不允许改 `Type`，操作中 Unit 不允许替换。
删除一个 Unit 前必须确认它没有未回收的钩子、主进程句柄、存活进程组、非空 cgroup 或打开的
notify socket，且处于 `STOPPED`；删除成功时同时销毁已经为空的 per-unit cgroup，避免路径随
Unit 记录一起丢失。替换定义要求没有在途操作；运行中的 Unit 仍持有主进程是允许的，但未回收的
钩子、`cleanup_pending` 或 STOPPED/FAILED 状态下的残留进程/进程组/非空 cgroup 都会拒绝替换，
避免新定义接管旧债务。`reset-failed` 要求没有未回收的钩子、主进程句柄、存活进程组、非空
cgroup 或 `cleanup_pending`，否则返回 `NX_ERR_CLEANUP_PENDING` 并保持失败记录不变；已打开的
notify socket 会在 reset 成功后关闭。`reset-failed` 同时清空排队中的 start/stop/restart
意图，不会在清除失败记录后把 Unit 偷偷拉起或停掉。
替换定义只影响后续操作（下一次 ExecStart、后续 ExecStop/TimeoutStopSec），不重启当前实例。

## 9.1 激活与调度契约

Activation 是 Manager 的**准入与排序层**，不新增服务状态，也不替代五态 FSM。所有外部
触发先形成 `nx_activation_request`，由固定容量 32 的有界队列接收；队列满返回
`EXHAUSTED/FULL`，不静默丢弃。`nx_activation_take()` 只取出已就绪项；真正的执行交给操作
队列的 START 命令，由既有 `nx_manager_start_unit()` 完成。

| 来源 | 合并键 | 优先级 | 触发语义 |
| --- | --- | --- | --- |
| DEPENDENCY | unit + 父代次 | 0 | 依赖闭包推进，同一父代次只保留一个请求 |
| SOCKET | unit + 描述符 | 1 | 同一 Unit 可有多个 socket，各自独立触发 |
| MANUAL | unit | 2 | 人工操作按 Unit 合并，重复点击不叠加启动 |
| TIMER | unit + timer id | 3 | 绝对单调 deadline 门控，deadline 前不可见 |

优先级数值越小越先取队：依赖 0 > socket 1 > 手动 2 > timer 3。依赖阻塞启动闭包，
因此优先推进；timer 只在没有更紧迫的激活时才执行。

- 每个请求有单调递增 token；token 到 `UINT64_MAX` 后拒绝新请求，不复用旧 token。
- TIMER 的 `repeat_ms != 0` 表示调用方在本次启动成功后按新 deadline 重新提交；调度器
  不自动重排，避免把执行结果混进准入层。
- `nx_manager_activation_offer()` 只提交，`nx_manager_activate()` 提交后立即 drain；
  `nx_manager_pump()` 也 drain，保证 socket/timer 这类异步来源能在事件循环中推进。
- 操作队列正在执行时，激活 drain 立即返回，已就绪触发保留在队列里，等操作 lane 退出后
  再取；Unit 已被另一 lane 启动到 RUNNING/STARTING 时，该触发直接丢弃，避免重复启动。
- 手动 IPC `start`、开机清单与依赖闭包均走激活入口。依赖闭包保留 `start_intent` 作为取消
  与失败判定标记，同时为 STOPPED 依赖提交 DEPENDENCY 请求；调度器负责“何时允许进入”，
  操作队列负责“按什么顺序执行”，状态机负责“如何启动、失败与清理”。

## 9.2 有界操作队列

控制面命令（start/stop/restart/reload/reset/try-restart）在进入 Manager 前先形成
`nx_operation_request`，由固定容量 32 的操作队列接收。它与激活队列分离：激活决定“何时
允许启动”，操作队列决定“哪些控制命令已被接受、以什么顺序执行”。

- **按 Unit 最新命令合并**：同一 Unit 已有待执行命令时，新命令替换它并保留原 token 与队列
  位置。突发 start/stop/restart 不会无限堆积，也不会因为反复合并而插队。
- **跨 Unit 按创建顺序 FIFO**：合并不会让 Unit 移到队尾，避免热点 Unit 饿死其它命令。
- **有界与耗尽**：32 个槽位、单调 token；队列满返回 `FULL`，token 到 `UINT64_MAX` 返回
  `EXHAUSTED`，均不静默丢弃。当前映射为 `NX_ERR_UNSUPPORTED`。
- **执行边界**：`nx_manager_operation_offer()` 只入队，`nx_manager_operation_submit()`
  入队后立即 drain；`nx_manager_pump()` 每轮也 drain。执行仍调用既有 start/stop/restart/
  reload/reset 函数，队列不直接改 FSM。
- **结果关联**：每个 token 的结果保存为 `(token, nx_status)`；submit 在 drain 后按自己的
  token 取结果，避免嵌套 drain 时把别的命令结果误报给调用方。
- IPC 控制命令统一走操作队列：START 先进入 MANUAL 激活，再由操作队列执行；其他命令直接
  进入操作队列。两条队列不互相回调：激活只准入，操作只执行，避免 start 路径重入。
  两者共享“有界、拒绝而不静默丢弃、执行交给既有状态机”的原则。

职责边界：

| 层 | 负责 | 不负责 |
| --- | --- | --- |
| 激活队列 | 来源策略、合并、deadline、触发优先级 | 启动/停止执行、FSM 迁移 |
| 操作队列 | 命令准入、顺序、容量、token 结果 | 直接改 `current/desired/phase` |
| Unit intent 标记 | 取消、失败判定、依赖重连等待 | FIFO 排序、token、队列容量 |
| 五态 FSM | 迁移、相位、失败分类、清理 | 决定哪个外部触发先到 |


## 10. 明确不做（当前版本）

- 不做 systemd 全量兼容：有 `BindsTo` 与 `.target`，但没有 Condition/Assert、socket activation、
  Timer/Path Unit。
- 有 `EnvironmentFile`、`KillMode=control-group|mixed|process|none`、`Before` 和开机启动清单；
  开机清单仍是“按名字拉起已加载 Unit”，`.target` 负责运行期分组，没有 enable 掩码/别名/
  `[Install]` 段。
- 不是 PID 1：不接管全系统 reaper、不做关机/重启协调与服务会话初始化。
- 无资源记账（`MemoryMax` 等）与资源账本持久化。
- **控制面以意图为单位**：START 在 IPC handler 内做最多 250ms 的同步探测，仍未稳定就返回
  `ERR timeout`（`nx-ctl` 退出码 3），客户端随后继续轮询；其余操作只登记意图。START/STOP
  的钩子、spawn、就绪等待、超时、信号与回收都在 Manager 事件循环里分步推进。IPC 服务器
  是单线程 poll，因此该 250ms 探测会短暂推迟其它客户端，但不改变状态机语义。
  状态行带 `pending=start|stop|restart|reload|none`；`nx-ctl` 轮询到 `pending=none` 且不在
  `STARTING/STOPPING` 才算稳定。操作期间再次请求由状态机仲裁：STARTING 时 STOP 会取消
  启动并转入 STOPPING，STOPPING 时 START 记录重启意图，突发请求不会绕过转换表。
- 客户端断开或请求超时只影响该次等待，不取消已在 Manager 内运行的转换；操作结果以最终
  状态为准。`nx-ctl` 读取单调时钟失败时以退出码 1 明确报错，不会把失败读成 0 然后伪造
  一个已到期的 deadline。
- IPC 请求可选携带 `id=<uint64>`；Manager 在响应中原样回显，设置 **精确值**
  `NX_IPC_TRACE=1` 时才记录 `id/op/unit/code`（`0`、`yes` 等不开启）。CLI 的 ID 由高
  32 位 PID 与低 32 位进程内序列组成；序列耗尽后拒绝生成新 ID，不会让序列侵入 PID 位。请求 ID 只用于关联一次交互，不进入状态机，也不改变任何转换；
  旧的四字段帧仍然接受。尚无转换历史与持久化操作审计。正式测试套件维护在仓库的 `tests/`
  目录；Fuzzing 在当前功能与确定性测试契约继续完善后再推进。
- 开机启动清单以 DEPENDENCY 来源逐个提交到激活调度器，事件循环随后推进。

## 11. 诊断命令

- `nx-ctl status/show`：一行事实（含派生视图、`reload=`、`degraded=`）；无 Unit 参数时
  额外报告 `queued_ops` 与激活队列 `activations` 的待处理数量。
- `nx-ctl inspect UNIT`：状态、期望态、代次、作业代次、单调 `job_id`、操作/相位、类型、
  策略、重启预算、pid/pgid、清理标志、`queued=start|-`、失败阶段/码、cgroup/notify 路径、
  派生视图。
- `nx-ctl capabilities`：cgroup 级别、attach/kill、notify 传输、proc 身份、peercred 探测。
- `nx-ctl failures`：列出全部 `FAILED` Unit 及阶段/码/代次。
- `nx-ctl try-restart UNIT`：仅 RUNNING 时重启，否则幂等空操作。
- `nx-ctl list-dependencies UNIT`：requires/wants/part-of/after/before。
- `nx-ctl show UNIT`：完整属性行（与 inspect 同一份事实）。
- `nx-ctl enable/disable/is-enabled`：开机启动清单的增删与查询。
