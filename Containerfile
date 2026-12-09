# SPDX-License-Identifier: GPL-2.0-or-later
# Build environment: the cross build for 32-bit ARM (soft-float ABI) webOS userlands.
#   podman build -t webos-earc-passthrough-build .
FROM docker.io/library/ubuntu:24.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      build-essential pkg-config git ca-certificates curl \
      libgstreamer1.0-dev gcc-arm-linux-gnueabi binutils-arm-linux-gnueabi libc6-dev-armel-cross \
      libsoup2.4-dev libxml2-dev libssl-dev \
    && rm -rf /var/lib/apt/lists/*
