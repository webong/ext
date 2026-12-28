# Executables

`bin/` holds the executables shipped by Ext, each in its own directory.

- [`bin/cmd`](cmd/README.md): the C++ implementation of the `ext` CLI, built with CMake
  against [`lib/pledge`](../lib/pledge/README.md) and [`lib/ledger`](../lib/ledger/README.md).
  It is the only implementation of `ext` and knows no product (`ctx`, `ctn`, `cto` are
  standalone programs under `src/`).
