#!/usr/bin/env bash
# runtime/linux/terminal: the guest that runs programs in terminals, through the cases every system shares.
. "$(dirname "$0")/../../lib.sh"

export EXT_TERMINAL_CONFINE=require
scripts/linux-terminal.sh
