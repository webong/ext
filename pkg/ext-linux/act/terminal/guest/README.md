# Linux terminal guest

`system.terminal.linux` serves `ext.system.terminal/v1`
([what it does](../../../../../tests/fixtures/system/terminal/v1/README.md)) over the [library](../README.md).

```sh
scripts/linux-terminal.sh                 # build it in a container and run the shared cases
scripts/linux-terminal.sh PACKAGE amd64   # and seal the package a release ships
```

Confinement needs Landlock (Linux 5.13 or later), and a container whose seccomp filter allows it: Docker's
default one does not.
