# 构建（P0 骨架）

工具链：Meson >= 1.3、Ninja、GCC 或 Clang（C23 支持）、支持 Full LTO 的链接器。

## Debug（-O0，保留断言）

```sh
meson setup bdir/debug-gcc --buildtype=debug
ninja -C bdir/debug-gcc
```

## Release（-O2 + Full LTO，缺 LTO 配置会直接报错）

```sh
meson setup bdir/release-clang --buildtype=release -Db_lto=true -Db_lto_mode=full
ninja -C bdir/release-clang
```

## 自检

```sh
./bdir/debug-gcc/src/manager/nx-manager --version
./bdir/debug-gcc/src/ctl/nx-ctl --version
```

## 约定

- 单文件 <= 650 行；项目自身代码 `-Werror`，第三方代码警告隔离。
- `b_ndebug=false`，Release 也不靠 `NDEBUG` 删除安全检查。
- C++17 仅用于必要时模块；跨 C/C++ 边界只走稳定 C ABI，异常不得穿越 ABI。
