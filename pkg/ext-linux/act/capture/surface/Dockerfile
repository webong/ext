# The build and test environment of system.surface.linux: the oldest distribution that ext's own Linux
# binaries run on, with an X server, a window manager and a compositor. scripts/linux-surface.sh runs it.
FROM ubuntu:22.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    build-essential cmake libpng-dev libxcomposite-dev libxtst-dev ninja-build openbox python3 x11-xkb-utils xcompmgr xvfb \
  && rm -rf /var/lib/apt/lists/*
RUN useradd --create-home desktop
USER desktop
