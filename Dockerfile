FROM docker.io/devkitpro/devkita64:20260219@sha256:1fc388c3a0d34bd2045a6dadcb1020e069d5f876a187fd705de14b4440c00282

SHELL ["/bin/bash", "-o", "pipefail", "-c"]

ARG OUNCE_GPG_URL="https://pkg.ouncebrew.org/ounce.gpg"
ARG OUNCE_GPG_FPR="DFEAE7FA965D1E6C0D41D4D75DB9FDBFA4A4DE29"
ARG LIBOUNCE_VER="20261127-1"
ARG LIBOUNCE_PKG="libounce-20261127-1-any.pkg.tar.zst"
ARG LIBOUNCE_SHA256="5801b39badad7aa0444af3249dc43f84679c4ac61e9da9dcc9abffaad5b35d81"
ARG LIBKAIHEN_VER="20261127.1-1"
ARG LIBKAIHEN_PKG="libkaihen-20261127.1-1-any.pkg.tar.zst"
ARG LIBKAIHEN_SHA256="8ebaed6cd88b207642907a61c31cb79268cd61a0742340f41eb3f24054c68e89"

COPY third_party/libzip-1.12.1.tar.xz /tmp/libzip-1.12.1.tar.xz

RUN set -euo pipefail \
    && echo "c40062022a1963c80573d48f6070792297cecd7c6bffe3aefcac0d8b9bee8913  /tmp/libzip-1.12.1.tar.xz" | sha256sum -c - \
    && rm /tmp/libzip-1.12.1.tar.xz \
    && apt-get update -qq \
    && apt-get install -y -qq --no-install-recommends curl ca-certificates gnupg make \
    && rm -rf /var/lib/apt/lists/* \
    && mkdir -p /tmp/ounce-install \
    && mkdir -p -m 700 /tmp/ounce-install/gnupg \
    && curl -fsSL "${OUNCE_GPG_URL}" -o /tmp/ounce-install/ounce.gpg \
    && gpg --batch --with-colons --show-keys /tmp/ounce-install/ounce.gpg \
        | grep -Fx "fpr:::::::::${OUNCE_GPG_FPR}:" \
    && dkp-pacman-key --add /tmp/ounce-install/ounce.gpg \
    && dkp-pacman-key --lsign-key "${OUNCE_GPG_FPR}" \
    && printf '\n[ounce]\nServer = https://pkg.ouncebrew.org\n' >> /opt/devkitpro/pacman/etc/pacman.conf \
    && curl -fsSL "https://pkg.ouncebrew.org/${LIBOUNCE_PKG}" -o "/tmp/ounce-install/${LIBOUNCE_PKG}" \
    && curl -fsSL "https://pkg.ouncebrew.org/${LIBOUNCE_PKG}.sig" -o "/tmp/ounce-install/${LIBOUNCE_PKG}.sig" \
    && curl -fsSL "https://pkg.ouncebrew.org/${LIBKAIHEN_PKG}" -o "/tmp/ounce-install/${LIBKAIHEN_PKG}" \
    && curl -fsSL "https://pkg.ouncebrew.org/${LIBKAIHEN_PKG}.sig" -o "/tmp/ounce-install/${LIBKAIHEN_PKG}.sig" \
    && echo "${LIBOUNCE_SHA256}  /tmp/ounce-install/${LIBOUNCE_PKG}" | sha256sum -c - \
    && echo "${LIBKAIHEN_SHA256}  /tmp/ounce-install/${LIBKAIHEN_PKG}" | sha256sum -c - \
    && gpg --homedir /tmp/ounce-install/gnupg --no-default-keyring --import /tmp/ounce-install/ounce.gpg \
    && gpg --homedir /tmp/ounce-install/gnupg --verify "/tmp/ounce-install/${LIBOUNCE_PKG}.sig" "/tmp/ounce-install/${LIBOUNCE_PKG}" \
    && gpg --homedir /tmp/ounce-install/gnupg --verify "/tmp/ounce-install/${LIBKAIHEN_PKG}.sig" "/tmp/ounce-install/${LIBKAIHEN_PKG}" \
    && dkp-pacman -U --noconfirm --overwrite '/opt/devkitpro/*' \
        "/tmp/ounce-install/${LIBOUNCE_PKG}" \
        "/tmp/ounce-install/${LIBKAIHEN_PKG}" \
    && test "$(dkp-pacman -Q libounce)" = "libounce ${LIBOUNCE_VER}" \
    && test "$(dkp-pacman -Q libkaihen)" = "libkaihen ${LIBKAIHEN_VER}" \
    && test "$(dkp-pacman -Q switch-curl)" = "switch-curl 7.69.1-5" \
    && test "$(dkp-pacman -Q switch-freetype)" = "switch-freetype 2.13.3-1" \
    && test "$(dkp-pacman -Q switch-harfbuzz)" = "switch-harfbuzz 10.0.1-1" \
    && test "$(dkp-pacman -Q switch-libpng)" = "switch-libpng 1.6.48-1" \
    && test "$(dkp-pacman -Q switch-zlib)" = "switch-zlib 1.3.1-1" \
    && test "$(dkp-pacman -Q switch-bzip2)" = "switch-bzip2 1.0.8-1" \
    && test "$(dkp-pacman -Q switch-libjpeg-turbo)" = "switch-libjpeg-turbo 2.1.2-2" \
    && ln -s /opt/devkitpro/portlibs/switch/bin/aarch64-none-elf-pkg-config \
        /opt/devkitpro/portlibs/switch2/bin/aarch64-none-elf-pkg-config \
    && rm -rf /tmp/ounce-install

WORKDIR /work
