FROM debian:bookworm-slim
ARG TARGET=armhf
RUN set -eu; \
    case "$TARGET" in \
        armhf) dpkg --add-architecture armhf; compiler=gcc-arm-linux-gnueabihf ;; \
        amd64) compiler=gcc ;; \
        *) exit 1 ;; \
    esac; \
    apt-get update; \
    apt-get install -y --no-install-recommends "$compiler" pkg-config git ca-certificates \
        libcurl4-openssl-dev:$TARGET libexpat1-dev:$TARGET uuid-dev:$TARGET libssl-dev:$TARGET libopus-dev:$TARGET libusb-1.0-0-dev:$TARGET \
        libgstreamer-plugins-base1.0-dev:$TARGET; \
    rm -rf /var/lib/apt/lists/*
WORKDIR /src
RUN git init . \
 && git fetch --depth 1 https://github.com/moonlight-stream/moonlight-embedded.git 775444287305849ebdf4736c75298ad0713e2d5d \
 && git checkout --detach FETCH_HEAD \
 && git submodule update --init --depth 1 --recursive third_party/moonlight-common-c
