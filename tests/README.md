# Nexora Test Suite

The test suite is a first-class part of the project. It is integrated into the repository's
top-level Meson build. There is one build graph, one test registry, and one supported command
path; this directory is not a separate Meson project and has no parallel Makefile wrapper.

## Test layers

### Independent component executables

| Executable | Contract under test |
|---|---|
| `test-state-machine` | Complete documented state/event legality matrix, transition atomicity, cleanup guards, invalid enum/state/desired/failure values, queued-restart ownership while STOPPING, and explicit side-effect contract cases |
| `test-state-machine-properties` | 524,288 deterministic generated event applications; compares pure preflight with apply/replay, checks invariant preservation, transition-count accounting, and byte-for-byte rejection atomicity |
| `test-operation` | Operation phase sequences, terminal-state immutability, rejection atomicity, stale-generation checks, generation exhaustion, and cross-operation generation accounting |
| `test-graph` | Multi-level and shared Requires/Wants closure and requiredness promotion, exact/over-capacity dependency closure, maximum-depth chains and cycles, deterministic ready-queue ordering, Before/After ordering, registration-order-independent tie-breaking, API null/zero diagnostic-buffer boundaries, output atomicity, and truncated diagnostic termination |
| `test-graph-adversarial` | Maximum ready-queue occupancy, dense maximum-size DAG edge insertion, registry capacity rejection, and invalid dependency-count bounds with output atomicity |
| `test-graph-contracts` | Zero-capacity validation diagnostics, malformed external Root dependency counts, cycle-failure output atomicity, and deduplication of equivalent Requires/Wants/Before/After ordering edges |
| `test-public-abi` | C++ inclusion and linking against the public C API headers; explicit `NX_ABI_VERSION`, append-only field offsets, and ABI version string |
| `test-unit-parser` | Service-file parsing, CRLF/blank lines, service types, `PartOf`, EnvironmentFile precedence, `TimeoutStartSec`/`TimeoutStopSec`/`TimeoutReloadSec`, command bounds, malformed/empty files, and atomic directory loading |
| `test-registry` | Definition validation, owned-pointer rebinding, duplicate rejection, dependency/PartOf validation, and atomic merge |
| `test-registry-contracts` | Duplicate definitions inside a merge source must be rejected before destination mutation; exact-capacity merge must preserve every Unit |
| `test-registry-shape-contracts` | Reject oversized command argument counts, unterminated fixed-size dependency names, malformed dependency counts before traversal, and malformed merge destinations without mutation |
| `test-ipc-protocol` | Request/response framing, optional request-ID roundtrip and echo, embedded-NUL rejection, numeric overflow, token validation, length bounds, unit-required operation validation (including reload), malformed frames, request-parser failure atomicity, response payload/message truncation rejection, and single-frame tail validation |
| `test-ipc-server` | Real Unix stream socket, peer credentials, multiple clients per poll, slow-client isolation, live-socket preservation, stale-socket inode recovery, malformed and concatenated frames, partial disconnects, and listener plus accepted-client O_NONBLOCK/FD_CLOEXEC postconditions, plus injected fcntl/chmod setup failures |
| `test-ipc-lifecycle` | Unix socket path length boundaries, cleanup after open, client connection errors, and response framing boundaries |
| `test-runtime-process` | Real spawn/exec failure, process identity, adopt, signal/reap lifecycle, stale/invalid handle rejection without consuming another child, process groups, PID files, and both pidfd plus forced `starttime` + `kill(pid)` fallback signal paths |
| `test-cgroup` | cgroup create/attach/empty/kill behavior, attach failures, strict pre-existing-directory ownership, path-traversal rejection, and complete fallback signaling of 70 listed members (beyond the former 64-PID cap) |
| `test-notify` | Real Unix datagram socket, sender identity, exact READY field boundaries, multiline readiness, permissions, and cleanup |
| `test-service-driver` | Real-process start/stop, TERM-to-KILL process-group escalation, hooks, oneshot, reload, and cancellation |
| `test-service-driver-deterministic` | Driver state progression using a controllable fake Runtime, immediate child exit, duplicate start rejection, cancellation, start-post success/failure commit ordering, notify timeout failure plus cleanup, stop-post hook failure isolation, hook-timeout reap ownership, stale START/STOP/RELOAD job-generation fencing, and monotonic job-ID assignment across START/RELOAD/STOP |
| `test-service-stale-recovery` | Second-edge settlement after a stale START/STOP/RELOAD job is fenced; verifies operation terminality, failure classification, pre/post hook and process/process-group ownership retention, cleanup/reap, and stale-result reset on a fresh generation |
| `test-transition-actions` | Public state-machine action contracts plus `nx_service_transition_table_valid()` structural validation for duplicate rules, enum ranges, and action/guard/target consistency |
| `test-service-driver-contracts` | Reload argument rejection and atomicity; a null Service pointer must be rejected without dereference, operation mutation, or process creation; a forking-start readiness timeout must retain process ownership through termination and reap |
| `test-manager-arbitration` | Manager request arbitration, reconnect-generation gates, multi-dependent coordination, dependency-failure convergence, and startup contract self-check; intentionally white-box and complemented by the real-Manager black-box arbitration scenario |
| `test-ctl-clock` | Fault-injected `clock_gettime()` failure proves `nx_ctl_now_ms()` reports failure, leaves the output untouched, and still computes milliseconds on success. |
| `test-ctl-request-id` | PID-high/sequence-low request IDs, 32-bit sequence exhaustion refusal without mutating outputs, and null-argument rejection. |
| `test-job-identity` | Start/RELOAD/STOP job IDs are strictly increasing; `UINT64_MAX` exhaustion refuses a new bind and never publishes a duplicate ID. |
| `test-operation-queue` | Bounded operation admission, latest-wins per Unit, stable FIFO position after coalescing, capacity rejection, token monotonicity/exhaustion, invalid request boundaries, and drain-on-pump integration. |
| `test-activation` | Four activation sources, unit/trigger coalescing, bounded queue admission, token monotonicity/exhaustion, timer deadline gating and repeat metadata, priority ordering, and invalid request/scheduler boundaries. |
| `test-phase-policy` | Phase-timeout policy table defaults, configured overrides, clamping, fixed reap grace, unknown-phase handling, and structural table validation. |
| `test-manager-clock` | Fault-injected `clock_gettime()` failure proves `nx_orch_now_ms()` returns a defined fallback instead of reading an uninitialized `timespec`. |
| `test-manager-wants-receipt` | A failed `Wants` dependency is reported once in `wants_failed` without blocking the consumer; a healthy optional dependency leaves the receipt empty |
| `test-manager-generation-budget` | Atomic rejection when the root or a required dependent lacks the STOP/START generation budget; optional Wants exhaustion remains best-effort, and FAILED required dependencies converge through dependency-failure handling |
| `test-manager-resource-ownership` | `reset-failed` and directory `daemon-reload` must preserve a Unit's Hook/process-group ownership; deterministic fake Runtime at the Manager boundary |

The fake Runtime is linked into deterministic driver and Manager-contract executables. The real-process
suite remains separate and verifies operating-system behavior that a fake cannot prove.

### Isolated integration scenarios

`tests/integration/runner.sh` starts a fresh Manager for each scenario. Every scenario receives
its own temporary Unit directory, control socket, boot directory, notify directory, and cgroup
root. Scenario fixtures and assertions live together:

| Scenario | Coverage |
|---|---|
| `dependency-order` | Requires ordering, multiple dependent stop closure, and a failed Wants dependency that must not block the consumer and must be reported in `wants_failed` |
| `failure-recovery` | Runtime startup failure, FAILED reporting, and reset-failed |
| `reload-atomicity` | Invalid-batch rejection, preservation of the old registry, and refusal to remove a running Unit |
| `enable-disable` | Boot enablement marker creation and removal |
| `restart-limit` | On-failure restart budget after startup failures |
| `restart-always` | Restart=always behavior after clean process exits |
| `service-control` | Reload, restart, try-restart, stop, and operation generation behavior |
| `stop-post-hook` | ExecStopPost execution after stop and failure isolation from stop result |
| `restart-while-stopping` | A RESTART that arrives after an independent STOP has already begun queues only the root; the dependent stopped by that earlier STOP stays STOPPED until explicitly started |
| `manager-shutdown` | SIGTERM shutdown must stop active Units and run their stop hooks; a Requires dependent's stop hook must complete before its dependency's stop hook |
| `start-wait-contract` | A start request still in STARTING at its synchronous wait deadline must report timeout, not success; the Unit can then finish starting and be stopped normally |
| `blackbox-arbitration` | Real Manager + nx-ctl + OS processes: STARTING cancellation, STOPPING last-request-wins, queued restart, shared-dependency reconnect, explicit cancellation of one parked dependent without disturbing its sibling, a later failed Requires entry not masked by an earlier STARTING dependency, and a failed Wants dependency that must not block its consumer |
| `start-post-commit` | Real `ExecStartPost` barrier: the Unit remains STARTING until the hook succeeds; a failing post hook must never be reported as a successful start and must eventually leave the Unit FAILED |
| `manager-exit-responsiveness` | A real service leaves a TERM-handling process-group descendant after its main process exits; an independent ping must remain serviceable during group cleanup |
| `lifecycle-adversarial` | Real ExecStartPre/ExecStartPost barriers exercise timed-out START cancellation, Hook ownership across operation boundaries, generation settlement before a fresh START, and concurrent IPC progress while a Hook is blocked |
| `start-post-cancel` | A real blocked ExecStartPost is cancelled by STOP; ExecStopPost then holds STOPPING while a new START is queued. The test checks old-Hook reap, retained stop-hook ownership, IPC responsiveness, last-request-wins settlement, and a strictly newer START generation |

The original `integration.sh` remains as a broad end-to-end regression test while the scenario
suite grows. The scenario runner continues after an individual scenario fails and reports the
aggregate result, so one regression cannot hide later scenario outcomes. New scenarios must not
depend on state left by another scenario.
The blackbox arbitration scenario additionally verifies best-effort Wants behavior with a real
failing optional child and a consumer that remains RUNNING.

## Test design rules

- Assert public behavior and documented contracts; do not copy production decision tables as the
  test oracle.
- Keep deterministic fake-event tests separate from real-process integration tests.
- Use bounded polling only at actual asynchronous boundaries. Avoid arbitrary sleeps as the
  correctness oracle.
- A failed assertion is a production defect or a test defect to investigate, not a reason to
  weaken the contract.
- A slow IPC peer must not delay an independent ready peer; graph closure overflow must fail
  atomically rather than return a truncated dependency set; registry operations must validate
  public fixed-size structures before traversing or mutating them; and start must not report
  success while it remains STARTING at the end of its wait deadline.
- Keep every tracked text file, including production sources and tests, at or below 700 lines; `tools/check_line_limit.py` enforces this in CI. Graph adversarial capacity tests live in a separate executable so boundary coverage does not inflate the main graph test file.
- Fuzzing is intentionally deferred until the planned product features are implemented.

## Known validation gaps

The current test suite deliberately separates white-box component tests from black-box Manager
scenarios. The latter invoke the real `nx-manager` and `nx-ctl`, use real child processes and
Unix sockets, and assert only externally observable state and effects. Internal-field assertions
remain useful for precise state-machine invariants, but they are not counted as black-box coverage.

Known limits that must not be overstated:

1. `test-cgroup` uses a temporary filesystem tree to test path validation, ownership, and error
   handling. It does **not** prove operation inside a genuinely delegated cgroup v2 subtree.
2. The current real-Manager scenario set is still smaller than the component suite. In particular,
   delayed old-generation events racing a newly accepted generation need continued adversarial
   coverage. The driver now rejects start-process and hook handles whose generation no longer
   matches the active operation (white-box `service-driver-deterministic` covers both), but that
   handle-level fence does not by itself prove every Manager/OS interleaving; the internal
   Operation tests alone do not prove the full Manager/OS interaction.
   Stop-plan depth-overflow atomicity is intentionally white-box: the required 10-Unit RUNNING
   state cannot be reached through the real Manager because start closure rejects it first.
3. Tests that require unavailable kernel facilities must report the capability boundary explicitly.
   They must not silently return success or convert an unavailable prerequisite into a passing
   assertion.

The black-box arbitration scenario uses marker-file barriers to establish exact asynchronous
boundaries. Polling is only used to observe a state or marker with a deadline; elapsed sleeps are
not used as the correctness oracle. Background client exit statuses are checked explicitly.


## Static-audit regression ledger

The following findings came from a source-level review of the current Manager/IPC paths.
A finding is not considered closed merely because its source was changed: its regression
must remain in the suite and the branch CI must execute it.

| Finding | Regression contract | Test layer | Status on this branch |
|---|---|---|---|
| Restart can consume the final generation during STOP and then fail START | A RUNNING origin at `UINT64_MAX - 1` with a RUNNING dependent must reject before changing either Unit's state, desired state, operation, generation, intents, or reconnect gate | Dedicated Manager generation-budget executable (white-box); real Manager cannot practically seed a private 64-bit counter | Fixed: production reserves the full restart budget before any state change; regression green |
| IPC response parser can silently truncate a payload or error message | Exact destination capacity is accepted; one byte beyond capacity is a protocol error, never a successful truncated response | Protocol component test | Fixed: parser rejects overflow before truncation; regression green |
| IPC response parser can ignore bytes after the first line | A response must contain exactly one complete frame; trailing garbage or a second frame is a protocol error | Protocol component test | Fixed: parser rejects trailing bytes and multiple frames; regression green |
| IPC request parser can mutate the caller's output before rejecting a malformed frame | Any rejected request leaves every byte of the caller's request object unchanged | Protocol component test | Fixed: parse into a zeroed temporary object and publish only after complete validation |
| IPC listener/client descriptor flag setup ignores fcntl failures | Listener setup must fail cleanly; accepted clients whose flags cannot be installed must be closed and never enter pending work | Real Unix-socket server test with linker-wrapped fcntl fault injection | Fixed and failure-injection regression added |
| IPC socket permission hardening ignores chmod failure | Failure to apply owner-only socket permissions must close the listener and unlink the partially created socket | Real Unix-socket server test with linker-wrapped chmod fault injection | Fixed and failure-injection regression added |
| IPC listener/client descriptor setup | Require O_NONBLOCK and FD_CLOEXEC; injected fcntl failures must close listeners and reject clients before queue admission | Real Unix-socket server test with fault injection | Fixed: success postconditions and both failure paths asserted |
| Manager orchestration translation unit exceeded the old 650-line modularity target | Split orchestration into lifecycle, scheduling, and supervision units; enforce the project-wide 700-line cap on every tracked text file | `tools/check_line_limit.py` in CI | Fixed: orchestration split into three units; file-length guard added |
| Process starttime check followed by kill(pid) | Identity validation and signaling must not target a reused PID; prefer pidfd where supported and explicitly test the fallback contract | Real process test + capability-gated kernel test | Signal path fixed when pidfd is available (open → validate → pidfd_send_signal); starttime+kill fallback remains the documented degraded path |
| Recursive stop-closure mutation can fail after partially marking dependents | A graph-valid 10-Unit Requires chain exceeds the Manager's depth-8 stop-closure limit; rejected STOP and RESTART must preserve complete service state, operation, generation, intents, and reconnect metadata | Deterministic white-box Manager test `test-manager-stop-plan`; a real-Manager scenario is unreachable because start rejects the chain before it can become RUNNING | Fixed in code; white-box regression added; current branch CI must validate |
| Dependency-closure generation preflight | START reserves only required STOPPED/STOPPING dependencies; FAILED required deps use failure convergence and Wants stay best-effort. STOP/RESTART reserve all closure operations, including queued dependent START | White-box generation-budget tests; UINT64 boundaries are not publicly reachable | Fixed; required, optional, FAILED, RUNNING and STOPPING cases covered |
| Manager resource ownership can be lost across reset/reload | `reset-failed` must not clear FAILED while an unreaped Hook is still owned; directory `daemon-reload` must not remove a STOPPED Unit that still owns a Hook handle | `test-manager-resource-ownership` with fake Runtime and real Manager control/reload code | Confirmed failing on current main: CI observed `reset-failed` clearing FAILED with an unreaped Hook and `daemon-reload` removing Units with owned Hooks/process groups |
| Process-group exit collection may block the IPC/event loop | While a main process exits but a descendant keeps its process group alive, an independent ping must complete within its bounded client deadline | Real Manager black-box `manager-exit-responsiveness` scenario | Static suspicion confirmed in source: synchronous bounded group waits exist; regression added, awaiting CI |
| START on a FAILED unit with cleanup still pending was rejected outright | START must be recorded as `start_after_cleanup` without advancing state or generation; STOP must cancel it while preserving failure and cleanup debt; supervisor starts immediately after the barrier, without consuming the automatic restart budget | State-machine white-box plus Manager tick test with an unreaped fake process | Fixed: deferred intent is state-machine-owned and exposed as `queued=start` |
| `STOP_COMPLETED` left `restart_after_stop` set after the Unit had already reached `STOPPED` | Transitional intents must only exist in the state that owns them; completing a stop clears the queued-start marker before the next request | State-machine invariant plus `test_stop_then_start` assertion | Fixed: `STOP_COMPLETED` clears `restart_after_stop`; invariant rejects the stale combination |
| Transition table can drift or wrap its audit counter | Table row count is compile-time locked; a pure check entry must return the same status as apply without mutation; `UINT64_MAX` transitions must refuse rather than wrap | Exhaustive state/event matrix compares `nx_service_transition_check` with `nx_service_apply`; dedicated overflow test | Fixed: `static_assert` count 21, shared rule selector, pure check, overflow guard |

The IPC parser's numeric timeout overflow suspicion was rechecked and withdrawn: the parser
returns as soon as the accumulated value exceeds the 60,000 ms bound, well before a long
decimal token can overflow the signed accumulator. Do not add a false-positive regression.

## New lifecycle regressions on `chatgpt/test-lifecycle-regressions`

This test-only branch adds focused checks against the `e74f43f` production baseline:

- The state-machine invariant rejects `STOPPING + desired=RUNNING` unless
  `restart_after_stop` explicitly owns the queued start.
- The deterministic driver test proves `START_COMPLETE` is published only after a
  successful `ExecStartPost`, and that a notify readiness timeout fails the operation
  and proceeds through process cleanup instead of leaving a pending-less STARTING Unit.
- The IPC parser requires a Unit name for `reload`; the real Unix-socket server test
  proves a stale socket inode is reclaimed while the existing live-socket preservation
  test continues to protect another running Manager.
- The black-box shutdown scenario records stop-hook markers and verifies reverse
  `Requires` ordering with the real Manager and child processes.

These tests have been added to the branch but are not claimed green until branch CI runs.

## Verification status

The reviewed `main` baseline for this audit is `e0519e32c8345520913fee627825cb69fe936e0b`.
This branch adds regression tests for root and dependent generation-budget boundaries, IPC response
truncation and trailing frames, request-parser failure atomicity, real-socket multi-frame rejection,
and injected listener/client fcntl plus socket chmod failures. Production now preflights generation
budgets across start, stop, and restart closures, and treats descriptor flags and restrictive socket
permissions as mandatory. Stop-plan depth-overflow atomicity is tested white-box because its
required pre-state is unreachable through the real Manager. The signal path now prefers
`pidfd_open` + identity validation + `pidfd_send_signal` and keeps the `starttime` + `kill(pid)`
fallback as an explicit degraded contract. Start-process and hook handles are now generation-fenced:
a handle from another operation cannot advance a newly accepted START or RELOAD. The remaining
Manager/OS interleavings still need adversarial coverage; this fence is not a blanket proof.
A RESTART received while the root is already STOPPING now has an explicit policy:
only the root is queued; dependents already stopped by the earlier explicit STOP stay stopped.
The white-box arbitration suite locks that contract. The branch's own CI is the authority for build and
runtime verification; no test is claimed green until its latest branch run confirms it.

## Execution

Run all builds and tests from the repository root. The top-level `meson.build` includes
`tests/meson.build`; do not configure this directory as a separate project.

```sh
# Debug build and complete test suite
meson setup bdir/debug --buildtype=debug -Dc_std=c2x
ninja -C bdir/debug
meson test -C bdir/debug --print-errorlogs

# Release build (Full LTO is mandatory)
meson setup bdir/release --buildtype=release -Dc_std=c2x -Db_lto=true -Db_lto_mode=full
ninja -C bdir/release
meson test -C bdir/release --print-errorlogs
```

Compiler selection is made when configuring the Meson build directory, for example with
`CC=clang CXX=clang++ meson setup bdir/clang-debug --buildtype=debug -Dc_std=c2x`.
Use separate build directories for GCC and Clang; do not reuse a configured build directory with
a different compiler.

The five repository workflows currently trigger on `push`, `pull_request`, and
`workflow_dispatch`. Pushing a branch or opening a pull request therefore starts automated CI;
manual dispatch remains available as an additional trigger.


### Adversarial lifecycle and input-boundary regressions

- Hook ownership tests keep an unconfirmed ExecStartPost or timed-out ExecReload handle exclusive; a later ExecStop/ExecReload must not replace the still-owned handle.
- Manager control initialization is exercised from nonzero-filled storage, including the no-unit-source daemon-reload path.
- Duration parsing receives a decimal integer far beyond the representable range; sanitizer builds should catch arithmetic overflow.
- Graph dependency ordering receives unterminated fixed-width unit/dependency names, with dependency-order output required to remain unchanged on rejection; registry insertion separately rejects an unterminated unit name.


## Current-main black-box hardening pass

This pass is based on main commit `3e4237f6a52b8868f03de6cbc156dd6a42385274`.
It adds a real-process `ExecStartPost` commit barrier, an IPC responsiveness probe during
process-group exit cleanup, and Manager-level resource-ownership checks around `reset-failed`
and directory `daemon-reload`. The latter use the deterministic fake Runtime only to hold
a reap open; the Manager control and reload paths themselves are the production translation
units. That earlier pass did not change production source or public headers.

The responsiveness scenario exposed a reproducible public failure on the first CI run: the
independent ping exceeded its 150 ms client deadline while the Manager synchronously collected
the exited process group. The resource-ownership executable also compiled and exposed six failed
contract assertions across reset-failed and daemon-reload. These are production defects to fix in
a separate production-code change; this PR intentionally remains test-only.


## Current-main lifecycle contract expansion (`769f3cac`)

The test-only branch adds two focused executables:

- `service-stale-recovery` verifies the **second step** after a stale job is fenced. It checks that START and STOP settle as failures without losing process ownership, that the cleanup path reaps the retained process, and that stale RELOAD fails while its Hook remains owned until explicit cleanup. A subsequent START also proves that binding a fresh generation clears the stale result.
- `transition-actions` asserts the externally visible state/intent/failure effects of every currently reachable action family. It deliberately tests public Service behavior rather than copying the private transition table.

The existing stale-generation tests remain in place as first-edge fencing tests. They are not substitutes for the new settlement tests.

### Static-audit findings

1. **Fixed:** `nx_orch_now_ms()` now initializes its `timespec` and returns an explicit zero fallback when `clock_gettime()` fails. `manager-clock` wraps `clock_gettime` to fail every call and asserts the fallback.
2. **Fixed:** `nx_cgroup_destroy()` now returns a status instead of discarding `rmdir()`; `nx_orch_cgroup_release()` only clears `cgroup_path` after a successful kill and destroy, and records `cgroup-release` degradation otherwise. `test-cgroup` covers retained-directory failure; `manager-resource-ownership` covers Manager path retention.
3. **Fixed:** fallback cgroup signaling now reads the complete `cgroup.procs` membership listing into a dynamically growing array before signaling. Allocation, read, and PID-range failures are reported; `nx_cgroup_kill_once()` no longer silently stops at 64 members. `test-cgroup` starts 70 real child processes and verifies every listed PID receives SIGKILL.

The original test-only branch did not change production source. Later clock and cgroup
ownership corrections did. At that earlier checkpoint, Debug and ASan/UBSan passed 32/32
locally; those results predate the complete-enumeration change in this PR and do not validate
this head. Current validation must come from this PR's own CI.


## Upstream testing patterns adopted

This suite borrows testing *techniques*, not implementation assumptions:

- **systemd:** keep module tests close to the module, run higher-level behavior in isolated
  integration environments, and add fuzz targets for parsers and externally supplied inputs.
  See [systemd architecture](https://github.com/systemd/systemd/blob/main/docs/ARCHITECTURE.md),
  [contribution/testing guidance](https://github.com/systemd/systemd/blob/main/docs/HACKING.md),
  and [integration-test runner](https://github.com/systemd/systemd/blob/main/test/integration-tests/README.md).
- **dinit:** combine focused component executables with a separate real-process integration
  runner. Its `src/igr-tests` harness captures child output, applies bounded waits, and gives
  each named scenario its own fixture/output directory; its `src/tests` executables cover
  process supervision, loading, environment handling, and I/O. See
  [dinit integration harness](https://github.com/davmac314/dinit/tree/master/src/igr-tests)
  and [dinit component tests](https://github.com/davmac314/dinit/tree/master/src/tests).
- **Nexora adaptation:** preserve the existing Meson test graph; use fake Runtime only for
  deterministic internal transitions; use isolated Manager + nx-ctl + real OS processes for
  externally observable lifecycle contracts; make each asynchronous race depend on explicit
  marker barriers and bounded polling, never a guessed sleep.

The `stale-pre-generation` scenario adds the matching pre-hook boundary: it keeps a real `ExecStartPre` child blocked, cancels it through STOP, queues a fresh START behind a real `ExecStopPost` barrier, and verifies that the old Hook is gone before the new generation executes its own pre-hook and main process. This is black-box evidence for the pre-hook ownership handoff; it does not inject an arbitrary completion after a newer generation has already begun.

The expanded `start-post-cancel` scenario exercises a real blocked `ExecStartPost`,
a STOP operation parked in a real `ExecStopPost`, and a new START accepted while STOPPING.
It verifies that the old START Hook is reaped, the stop Hook remains owned while blocked, IPC
remains responsive, the queued START runs only after cleanup, and its generation advances
beyond both prior operations. It narrows (but does not eliminate) the Manager/OS
generation-interleaving gap: it does not inject an arbitrary delayed completion after a newer
generation has already been accepted.

The cgroup fallback now reads a complete membership listing before signaling rather than
silently truncating at 64 PIDs. The 70-child regression exercises this fallback with no
`cgroup.kill` file.


## Property and lifecycle stress coverage

`test-state-machine-properties` runs 64 deterministic seeds with 8,192 events per seed.
For every generated event it compares the read-only transition preflight with both a real
apply and a replay, verifies rejected operations leave the complete Service object unchanged,
and checks the invariant and transition counter after every accepted event. The generator
includes out-of-range event values; the fixed seed schedule makes failures reproducible.

The real-Manager `start-post-cancel` scenario now composes three lifecycle generations:
a START blocked in ExecStartPost, a STOP blocked in ExecStopPost, and a START queued behind
that STOP. Marker files establish the exact barriers. The scenario also probes IPC while both
Hooks are held, checks Hook process ownership, verifies last-request-wins settlement, and
checks that the queued START receives a strictly newer generation.

The cgroup fallback no longer uses a fixed PID array. It allocates a complete membership
snapshot before signaling; inability to read or allocate the complete snapshot is an explicit
error rather than a successful partial sweep. The 70-child test uses real child processes and
a synthetic cgroup.procs file, so it validates the fallback enumerator and signal behavior,
not kernel cgroup-v2 delegation or kernel-maintained membership updates.
