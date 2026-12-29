# The root filesystem and kernel of a Linux desktop's VM. scripts/linux-desktop-vm.sh runs it.
FROM ubuntu:26.04 AS kernel
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    linux-image-virtual kmod python3 zstd e2fsprogs busybox-static cpio qemu-utils && rm -rf /var/lib/apt/lists/*
COPY kernel.py /
RUN mkdir -p /out /modules && python3 /kernel.py "$(ls /boot/vmlinuz-*)" /out/kernel \
  && version=$(ls /lib/modules) && target=/modules/lib/modules/$version && mkdir -p "$target" \
  && for module in vsock vmw_vsock_virtio_transport hv_sock; do \
       modprobe --set-version "$version" --show-depends "$module" 2>/dev/null || true; \
     done | awk '$1 == "insmod" { print $2 }' | sort -u | xargs -I{} cp --parents {} /modules \
  && cp /lib/modules/"$version"/modules.builtin* /lib/modules/"$version"/modules.order "$target" \
  && depmod --basedir /modules "$version"
# Hyper-V's disk needs modules before the root filesystem is there, and other hypervisors skip this.
COPY initrd /initrd/init
RUN mkdir -p /initrd/bin /initrd/modules && cp /bin/busybox /initrd/bin/ && chmod 755 /initrd/init && version=$(ls /lib/modules) \
  && for module in hv_vmbus hv_storvsc sd_mod ext4; do \
       modprobe --set-version "$version" --show-depends "$module" 2>/dev/null || true; \
     done | awk '$1 == "insmod" && !seen[$2]++ { print $2 }' | while read -r file; do \
       count=$((${count:-100} + 1)); zstd -qdc "$file" >"/initrd/modules/$count-$(basename "$file" .zst)"; \
     done \
  && (cd /initrd && find . | cpio --quiet -o -H newc | gzip) >/out/initrd

FROM ubuntu:26.04 AS root
ARG PACKAGES
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    kmod util-linux iproute2 libwayland-server0 libxkbcommon0 xkb-data libpixman-1-0 libdrm2 libxcb-composite0 libxcb-ewmh2 \
    libxcb-icccm4 libxcb-render-util0 libxcb-res0 libxcb-xfixes0 xwayland libegl1 fonts-dejavu-core $PACKAGES \
  && rm -rf /var/lib/apt/lists/* && useradd --create-home desktop
COPY --from=kernel /modules/lib/modules/ /usr/lib/modules/
COPY desktop-linux /usr/bin/desktop-linux
COPY init /sbin/ext-init
RUN chmod 755 /usr/bin/desktop-linux /sbin/ext-init

FROM kernel
COPY --from=root / /root-of-vm/
RUN mkdir -p /root-of-vm/proc /root-of-vm/sys /root-of-vm/dev /root-of-vm/run /root-of-vm/tmp \
  && size=$(du -sm /root-of-vm | cut -f1) && truncate -s "$((size + size / 4 + 1024))M" /out/disk.img \
  && mkfs.ext4 -q -d /root-of-vm -L desktop /out/disk.img && rm -rf /root-of-vm
CMD ["sh", "-c", "cp /out/kernel /out/initrd /output/ && if [ -n \"$VHDX\" ]; then \
  qemu-img convert -O vhdx -o subformat=dynamic /out/disk.img /output/disk.vhdx; else cp --sparse=always /out/disk.img /output/disk.img; fi"]
