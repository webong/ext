# The build and test environment of system.terminal.linux: the oldest distribution that ext's own Linux
# binaries run on. scripts/linux-terminal.sh runs it.
FROM ubuntu:22.04
RUN apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    build-essential cmake ninja-build python3 \
  && rm -rf /var/lib/apt/lists/*
RUN useradd --create-home terminal
USER terminal
