# 构建（P0 骨架）

工具链：Meson >= 1.3、Ninja、支持 C23 与 C++17 的 GCC 或 Clang、支持 Full LTO 的链接器。
C++17 目前只用于依赖图排序（src/units/graph.cpp），与 C 代码通过 extern "C" 接口交互。

C 标准固定为 C23。正式构建基线是 Ubuntu 24.04 及以后的发行版（GCC 13.3 / Clang 18）；这两个基线编译器只接受 Meson 的 `c2x` 取值（C23 早期草案名），GCC 14 起才接受 `c23` 别名，因此默认选项使用 `c2x`，语义目标仍是 C23。代码直接使用 C23 的 `nullptr`、`static_assert` 与 `[[nodiscard]]`。`constexpr` 暂不进入共享头文件：Clang 18 的 C 模式尚未实现该关键字，而 GCC 13 已实现；共享头文件必须同时被 C 与 C++17 编译，不能为单个编译器开洞。

## Debug（-O0，保留断言）

```sh
meson setup bdir/debug-gcc --buildtype=debug
ninja -C bdir/debug-gcc
```

## Release（-O2 + Full LTO）

```sh
meson setup bdir/release-clang --buildtype=release -Db_lto=true -Db_lto_mode=full
ninja -C bdir/release-clang
```

Release 未启用 `-Db_lto=true` 会在 configure 阶段直接报错。

## 自检

```sh
./bdir/debug-gcc/src/manager/nx-manager --version
./bdir/debug-gcc/src/ctl/nx-ctl --version
```

## 约定

- 任何受版本控制的文本文件 <= 700 行，由 `tools/check_line_limit.py` 强制；项目自身代码 `-Werror`，第三方代码警告隔离。
- `b_ndebug=false`，Release 也不靠 `NDEBUG` 删除安全检查。
- C++17 仅用于必要时模块；跳 C/C++ 边界只走稳定 C ABI，异常不得穿越 ABI。
- 当前实现包含五态生命周期、Service 类型与 Exec 钩子、依赖编排、运行期退出检测与
  自动重启、IPC 控制面；未实现 PID 1 职责、cgroup、Socket/Timer Unit 等，详见 README。
