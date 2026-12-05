# Public ABI policy

Nexora exposes C headers under `include/nx/`. The ABI version is explicit in
`include/nx/version.h`:

- `NX_ABI_VERSION` increments whenever a public struct changes size or field
  layout.
- Existing fields never move. New fields are appended at the end of a struct so
  offsets of previously compiled code remain valid.
- A size or layout change still requires rebuilding both the Manager/CLI and any
  external consumer. There is no promise of mixing old and new binaries across
  different `NX_ABI_VERSION` values.
- IPC wire compatibility is separate from C ABI compatibility. The wire protocol
  keeps legacy four-field requests and zero-ID responses accepted; C structs are
  not a wire format.

Current version: `NX_ABI_VERSION = 6`. Version 2 appended
`nx_manager_control.activations` after `shutdown_unresolved`; version 3 appended the bounded
operation queue and its token-result table after the activation scheduler; version 4 appended
`nx_unit_definition.part_of` after `reload_timeout_ms`; version 5 appends `binds_to`,
`binds_to_count`, and `is_target`; version 6 appends the `[Join]` target-membership lists.
Both queues own fixed storage and perform no heap allocation.

`tests/test_public_abi.cpp` asserts the current ABI version, checks that appended
fields remain after their predecessor fields, and links through the public C
headers from C++.
