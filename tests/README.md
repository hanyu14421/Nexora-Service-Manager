# Nexora Test Suite

The test suite is a first-class part of the project. It is integrated into the repository's
top-level Meson build. There is one build graph, one test registry, and one supported command
path; this directory is not a separate Meson project and has no parallel Makefile wrapper.

## Test layers

### Independent component executables

| Executable | Contract under test |
|---|---|
| `test-state-machine` | Complete documented state/event legality matrix, transition atomicity, cleanup guards, invalid enum/state/desired/failure values, and explicit side-effect contract cases |
| `test-operation` | Operation phase sequences, terminal states, rejection atomicity, stale-generation checks, and cross-operation generation accounting |
| `test-graph` | Multi-level and shared Requires/Wants closure and requiredness promotion, exact/over-capacity dependency closure, maximum-depth chains and cycles, deterministic ready-queue ordering, Before/After ordering, registration-order-independent tie-breaking, API null/zero diagnostic-buffer boundaries, output atomicity, and truncated diagnostic termination |
| `test-graph-adversarial` | Maximum ready-queue occupancy, dense maximum-size DAG edge insertion, registry capacity rejection, and invalid dependency-count bounds with output atomicity |
| `test-graph-contracts` | Zero-capacity validation diagnostics, malformed external Root dependency counts, cycle-failure output atomicity, and deduplication of equivalent Requires/Wants/Before/After ordering edges |
| `test-public-abi` | C++ inclusion and linking against the public C API headers |
| `test-unit-parser` | Service-file parsing, CRLF/blank lines, service types, EnvironmentFile precedence, command bounds, malformed/empty files, and atomic directory loading |
| `test-registry` | Definition validation, owned-pointer rebinding, duplicate rejection, dependency validation, and atomic merge |
| `test-registry-contracts` | Duplicate definitions inside a merge source must be rejected before destination mutation; exact-capacity merge must preserve every Unit |
| `test-registry-shape-contracts` | Reject oversized command argument counts, unterminated fixed-size dependency names, malformed dependency counts before traversal, and malformed merge destinations without mutation |
| `test-ipc-protocol` | Request/response framing, embedded-NUL rejection, numeric overflow, token validation, length bounds, and malformed frames |
| `test-ipc-server` | Real Unix stream socket, peer credentials, multiple clients per poll, slow-client isolation, socket collisions, malformed frames, and partial disconnects |
| `test-runtime-process` | Real spawn/exec failure, process identity, adopt, signal/reap lifecycle, stale/invalid handle rejection without consuming another child, process groups, and PID files |
| `test-cgroup` | cgroup create/attach/empty/kill behavior, attach failures, and strict pre-existing-directory ownership preservation and path-traversal rejection |
| `test-notify` | Real Unix datagram socket, sender identity, exact READY field boundaries, multiline readiness, permissions, and cleanup |
| `test-service-driver` | Real-process start/stop, TERM-to-KILL process-group escalation, hooks, oneshot, reload, and cancellation |
| `test-service-driver-deterministic` | Driver state progression using a controllable fake Runtime, immediate child exit, duplicate start rejection, cancellation, stop-post hook failure isolation, and hook-timeout reap ownership |
| `test-service-driver-contracts` | Reload argument rejection and atomicity; a null Service pointer must be rejected without dereference, operation mutation, or process creation; a forking-start readiness timeout must retain process ownership through termination and reap |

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
| `start-wait-contract` | A start request still in STARTING at its synchronous wait deadline must report timeout, not success; the Unit can then finish starting and be stopped normally |

The original `integration.sh` remains as a broad end-to-end regression test while the scenario
suite grows. New scenarios must not depend on state left by another scenario.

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
- Keep each source file below the project limit of 650 lines. Graph adversarial capacity tests live in a separate executable so boundary coverage does not inflate the main graph test file.
- Fuzzing is intentionally deferred until the planned product features are implemented.

## Known contract failures awaiting production fixes

The following strict assertions are intentional and must not be weakened to make the current
implementation pass:

1. An `ExecStartPre` spawn or exit failure must leave the Service in `FAILED` with
   `NX_FAILURE_START`.
2. Notify readiness must recognize the exact `READY=1` field; substring matching must not accept
   `NOT_READY=1`.
3. The documented `ExecStopPost` hook must execute after stop completion, while its failure must
   not change the completed stop result.
4. PID-file parsing must reject values outside the representable `int` PID range.
5. Public C headers must declare their functions with C linkage when included from C++.
6. Manager shutdown must stop active Units before releasing Manager-owned resources.
7. `nx_unit_registry_add()` must reject command argument counts above `NX_UNIT_ARGV_MAX`
   before storing a malformed command in the Registry.
8. Registry definition validation must reject dependency names without a NUL terminator inside
   their fixed-size `NX_UNIT_NAME_MAX` field.
9. `nx_unit_registry_validate_deps()` must validate Registry and dependency counts before
   traversing any fixed-size dependency arrays.
10. `nx_unit_registry_merge()` must validate the destination Registry shape before searching it
    or adding entries, and must leave it unchanged when the destination is malformed.
11. Registry definition validation must validate the contents of `Before` names just as it
    validates `Requires`, `Wants`, and `After` names.
12. `nx_runtime_reap()` must reject non-positive PIDs and stale process identities before calling
    `waitpid()`, so an invalid handle cannot reap an unrelated child or consume the real handle's
    exit status.
13. A forking service whose launcher does not exit before the readiness deadline must not drop
    the launcher process handle before termination and reaping; timeout cleanup must not orphan
    a live child or leave an unreaped child behind.
14. A hook timeout must not clear `hook_active` or finish the asynchronous job merely because
    SIGKILL was sent; the hook process handle remains owned until a reap result confirms exit.

These are production-contract items, not allowances for weakening tests. The implementation owner
should record the corresponding fixes in Issue #2; the test suite retains the strict regression
assertions.

The expanded deterministic suite also adds strict checks for IPC input containing embedded NUL
bytes or overflowing numeric fields, and for preserving pre-existing cgroup directories. These
checks must be reconciled with the implementation and documented ownership contract; they are not
grounds for silently skipping or weakening the tests.

## Verification status

The current `main` baseline `a862ed8` includes the Registry public-structure hardening and IPC
socket/frame fixes. A complete set of five repository workflows completed successfully on this
baseline (CI, static analysis, sanitizers, Arch Linux Rolling, and musl distro).

This branch adds `test-service-driver-contracts`. On the unfixed tree the new suite fails as
intended: the isolated null-Service reload child dies from `SIGSEGV` (signal 11), because
`nx_service_instance_reload_begin()` read `instance->service->current` before checking that the
Service pointer is bound. `start_begin`, `stop_begin`, `cancel`, and `poll_exit` already guard
that pointer, so the reload path was the only entry point with the gap.

The production fix in this branch adds the same `instance->service == nullptr` guard to the
existing argument-validation block, so a rejected reload leaves `operation`, `generation`,
`job_stage`, and the Service state untouched and creates no process. With the fix, a GCC 13.3
Debug build runs all 21 suites green, and an `address,undefined` build also runs 21/21 with no
sanitizer report; `-fanalyzer` reports nothing on the changed unit. The repository CI matrix on
the pull request head remains the authority for the full libc/toolchain coverage.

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
