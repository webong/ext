#!/usr/bin/env bash
# runtime/android/peers-emulator: the two-app mobile peer example (examples/mobile-peers/android) on
# an Android emulator. Runs when a pull request labelled platform:android changes the mobile peer
# paths, and on a push to main that changes them. This step prepares the runner; the emulator step
# then runs scripts/ci/jobs/runtime/android/peers-emulator-device.sh.
. "$(dirname "$0")/../../lib.sh"

# Enable KVM
(
echo 'KERNEL=="kvm", GROUP="kvm", MODE="0666", OPTIONS+="static_node=kvm"' | sudo tee /etc/udev/rules.d/99-kvm4all.rules
sudo udevadm control --reload-rules
sudo udevadm trigger --name-match=kvm
)
ci_import_env
