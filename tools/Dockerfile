# SPDX-License-Identifier: GPL-2.0-or-later
# Everything that build.sh needs, for computers that do not have it. It is made on top of
# OunceVK's container with Mesa's compilers. build.sh makes and starts it.
FROM ouncevk:latest

# The Switch 2 devkit: https://github.com/ouncebrew/ounce-devkit
RUN curl -fsSL -o /tmp/install.sh \
        https://raw.githubusercontent.com/ouncebrew/ounce-devkit/5e957599bd498643d82e5470aec80da67a12685d/install.sh && \
    sh /tmp/install.sh && rm /tmp/install.sh && \
    dkp-pacman -S --needed --noconfirm switch-zlib switch-curl && \
    dkp-pacman -Scc --noconfirm

# A newer clang for the program and for Linux, and what else building Linux takes.
RUN apt-get update && \
    apt-get install -y --no-install-recommends \
        bc cpio ninja-build patch perl rsync xz-utils zstd && \
    apt-get install -y --no-install-recommends -t trixie clang-19 lld-19 llvm-19 && \
    rm -rf /var/lib/apt/lists/*

# Where the scripts find the parts of the project when they are in here already.
RUN git config --system --add safe.directory '*' && \
    ln -s /ouncarium/build/mesa /m && \
    ln -s /ouncarium/build/venus /v && \
    ln -s /ouncarium/runtime/venus/include /port && \
    ln -s /opt/devkitpro/libounce /ounce-nx

ENV IN_DOCKER=1 \
    HOME=/tmp \
    OUNCARIUM_CLANG=/usr/lib/llvm-19/bin/clang \
    OUNCARIUM_LLVM=/usr/lib/llvm-19/bin
WORKDIR /ouncarium
