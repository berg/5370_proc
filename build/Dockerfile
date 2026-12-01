# Reproducible build environment for hp5370d: Debian 13 (the same release as the BeagleBoard.org
# images) with the armhf cross compiler, plus the tools to build the .deb and a flashable image.
# Used by build/build.sh; works with Docker or Podman.
FROM docker.io/library/debian:trixie

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential crossbuild-essential-armhf \
        device-tree-compiler perl dpkg-dev fakeroot \
        e2fsprogs fdisk xz-utils curl ca-certificates python3 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
