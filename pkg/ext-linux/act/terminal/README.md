# Linux terminal

`ext_linux_terminal` is a C library: a program in a pseudo-terminal, started by Ext's engine, which confines it
when it is given a grant and ends everything that was started in the terminal.
[`ext_terminal.h`](include/ext_terminal.h) is all of it. [`guest`](guest/README.md) serves it as
`ext.system.terminal/v1`.

`scripts/linux-terminal.sh` builds both in a container and runs the
[shared cases](../../../../tests/fixtures/system/terminal/v1/README.md) with sanitizers.
