# The build and test environment of Ext's Linux compositor: a distribution whose Wayland libraries
# are new enough for the pinned wlroots, and the wlroots build. scripts/linux-desktop.sh runs it.
FROM ubuntu:26.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    build-essential ca-certificates cmake curl hwdata libdrm-dev libjpeg-dev libpixman-1-dev libpng-dev libwayland-dev \
    libxcb-composite0-dev libxcb-ewmh-dev libxcb-icccm4-dev libxcb-render-util0-dev libxcb-res0-dev \
    libxcb-xfixes0-dev libx11-dev libxkbcommon-dev meson ninja-build pkg-config python3 wayland-protocols \
    xwayland libegl1 foot fonts-dejavu-core x11-apps xterm libasan8 \
  && rm -rf /var/lib/apt/lists/*
COPY wlroots/build.sh /tmp/build.sh
RUN /tmp/build.sh /opt/wlroots
RUN useradd --create-home desktop
ENV PKG_CONFIG_PATH=/opt/wlroots/lib/pkgconfig
USER desktop
