#!/usr/bin/env bash
# Builds the kernel and disk of a Linux desktop's VM (pkg/ext-linux/act/desktop/vm), which a VM
# provider boots: Ubuntu, the desktop guest and the packages named. Requires Docker.
#
#   linux-desktop-vm.sh [--hyper-v] GUEST OUTPUT [PACKAGE...]
#
# GUEST is a released desktop-linux of this machine's architecture. Writes OUTPUT/kernel, OUTPUT/disk.img
# and OUTPUT/initrd, which only Hyper-V needs; --hyper-v writes the disk as OUTPUT/disk.vhdx instead.
set -euo pipefail
vhdx=
if [[ ${1:-} == --hyper-v ]]; then vhdx=1; shift; fi
[[ $# -ge 2 && -f $1 ]] || { echo 'usage: linux-desktop-vm.sh [--hyper-v] GUEST OUTPUT [PACKAGE...]' >&2; exit 2; }
guest=$1
mkdir -p "$2"
output=$(cd "$2" && pwd)
shift 2
context=$(mktemp -d)
trap 'rm -rf "$context"' EXIT
cp "$(dirname "$0")"/../pkg/ext-linux/act/desktop/vm/{Dockerfile,init,initrd,kernel.py} "$context/"
cp "$guest" "$context/desktop-linux"
docker build --quiet --tag ext-linux-desktop-vm --build-arg PACKAGES="$*" "$context" >/dev/null
docker run --rm -e "VHDX=$vhdx" -v "$output:/output" ext-linux-desktop-vm
