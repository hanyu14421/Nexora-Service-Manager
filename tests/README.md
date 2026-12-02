# Nexora Test Suite

The test suite is a first-class part of the project. It is organized around independent
executables, deterministic component tests, real-process tests, and isolated integration
scenarios. It deliberately does not depend on the developer's chroot or container setup.

## Test layers

### Independent component executables

| Executable | Contract under test |
|---|---|
| `test-state-machine` | Five-state lifecycle, event legality, invariants, side effects, and the complete state/event matrix |
| `test-operation` | Operation phase sequences, terminal states, generation accounting, and stale-generation rejection |
| `test-graph` | Requires/Wants closure, Before/After ordering, deterministic order, and dependency cycles |
| `test-public-abi` | C++ inclusion and linking against the public C API headers |
| `test-unit-parser` | Service-file parsing, service types, EnvironmentFile precedence, command bounds, and atomic directory loading |
| `test-registry` | Definition validation, owned-pointer rebinding, duplicate rejection, dependency validation, and atomic merge |
| `test-ipc-protocol` | Request/response framing, token validation, bounds, and malformed frames |
| `test-ipc-server` | Real Unix stream socket, peer credentials, handler dispatch, malformed frames, and partial disconnects |
| `test-runtime-process` | Real spawn/exec failure, process identity, adopt, signal, reap, process groups, and PID files |
| `test-cgroup` | cgroup directory ownership helpers, attach/empty checks, kill-file and empty-group fallback |
| `test-notify` | Real Unix datagram socket, sender identity, readiness fields, permissions, and cleanup |
| `test-service-driver` | Real-process start/stop, hooks, oneshot, reload, and cancellation |
| `test-service-driver-deterministic` | Driver state progression using a controllable fake Runtime instead of wall-clock process behavior |

The fake Runtime is linked only into the deterministic driver test executable. The real-process
suite remains separate and verifies the operating-system boundary that a fake cannot prove.

### Isolated integration scenarios

`tests/integration/runner.sh` starts a fresh Manager for each scenario. Every scenario receives
its own temporary Unit directory, control socket, boot directory, notify directory, and cgroup
root. Scenario fixtures and assertions live together:

| Scenario | Coverage |
|---|---|
| `dependency-order` | Requires ordering, multiple dependent stop closure, and a failed Wants dependency that must not block the consumer |
| `failure-recovery` | Runtime startup failure, FAILED reporting, and reset-failed |
| `reload-atomicity` | Invalid-batch rejection, preservation of the old registry, and refusal to remove a running Unit |
| `enable-disable` | Boot enablement marker creation and removal |
| `restart-limit` | On-failure restart budget after startup failures |
| `restart-always` | Restart=always behavior after clean process exits |
| `service-control` | Reload, restart, try-restart, stop, and operation generation behavior |
| `stop-post-hook` | ExecStopPost execution after stop and failure isolation from stop result |
| `manager-shutdown` | SIGTERM shutdown must stop active Units and run their stop hooks |

The original `integration.sh` remains as a broad end-to-end regression test while the scenario
suite grows. New scenarios should not depend on state left by another scenario.

## Test design rules

- Assert public behavior and documented contracts; do not copy production decision tables as the
  test oracle.
- Keep deterministic fake-event tests separate from real-process integration tests.
- Use bounded polling only at actual asynchronous boundaries. Avoid arbitrary sleeps as the
  correctness oracle.
- A failed assertion is a production defect or a test defect to investigate, not a reason to
  weaken the contract.
- Keep each source file below the project limit of 650 lines.
- Fuzzing is intentionally deferred until the planned product features are implemented.

## Known contract failures awaiting production fixes

The following strict assertions are included intentionally:

1. An `ExecStartPre` spawn or exit failure must leave the Service in `FAILED` with
   `NX_FAILURE_START`. The current driver can submit `NX_EVENT_START_FAILED` while the Service
   is still `STOPPED`, where the state machine rejects it.
2. Notify readiness must recognize the exact `READY=1` field. Substring matching can incorrectly
   accept `NOT_READY=1`.
3. Registry validation must bound `before_count` just as it bounds `requires_count`, `wants_count`,
   and `after_count`. The current validation omission can admit an out-of-range count that later
   causes dependency traversal to read beyond the fixed array.
4. The documented `ExecStopPost` hook must execute after stop completion, while its failure must not
   change the completed stop result. The current Manager path parses this field but does not pass it
   into the Service Driver.
5. PID-file parsing must reject values outside the representable `int` PID range. The current code
   validates `strtol` but narrows the result to `int` without a range check.
6. Public C headers must declare their functions with C linkage when included from C++. The current
   public headers omit `extern \"C\"` guards, so C++ callers resolve mangled names instead of the
   exported C ABI symbols.
7. Manager shutdown must stop active Units before releasing Manager-owned resources. The current
   `nx_manager_shutdown` only closes Notify sockets and releases cgroups; it does not drive active
   Services through their stop operations.

Do not weaken these assertions to make the current implementation pass. Fix the production
semantics, then run the complete suite.

## Verification status

The expanded sources have been authored and registered with Meson, but this branch has not yet
completed a full GCC/Clang build and test run. Treat it as unverified until the project owner
dispatches the manual workflow and the known contract failures are fixed. A source review or a
successful build alone is not a passing test suite.

## Execution

Use the independent Test Suite entrypoint:

```sh
make -C tests test
```

Or configure and run through Meson directly:

```sh
meson setup bdir/debug --buildtype=debug -Dc_std=c2x
ninja -C bdir/debug
meson test -C bdir/debug --print-errorlogs
```

The repository workflow is manually dispatched. Do not start CI or long-running validation
without the project owner's decision.
