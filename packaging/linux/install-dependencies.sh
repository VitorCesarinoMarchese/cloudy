#!/bin/sh
# Installs what build.sh needs in a debian:bookworm container.
set -eu
sed -i 's/^Types: deb$/Types: deb deb-src/' /etc/apt/sources.list.d/debian.sources
apt-get update
apt-get install -y --no-install-recommends \
  ca-certificates cmake curl dpkg-dev file g++ git libdrm-dev libegl-dev libgles-dev \
  libglib2.0-dev libopus-dev libpipewire-0.3-dev libsodium-dev libva-dev libx264-dev make nasm \
  ninja-build patch pipewire-bin pkg-config python3 wireplumber xz-utils
