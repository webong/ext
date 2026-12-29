#!/usr/bin/env bash
# runtime/linux/compositor: Ext's own headless compositor and the guest that serves it, driven by real
# Wayland clients.
. "$(dirname "$0")/../../lib.sh"

# Ubuntu lets no unprivileged program use the namespaces a desktop runs in unless this is off.
if [ -e /proc/sys/kernel/apparmor_restrict_unprivileged_userns ]; then
  sudo sysctl -w kernel.apparmor_restrict_unprivileged_userns=0
fi
scripts/linux-desktop.sh
