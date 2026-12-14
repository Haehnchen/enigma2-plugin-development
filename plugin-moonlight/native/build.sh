#!/bin/sh
set -eu
# Compile the client, streaming library and receiver backends without mDNS.
case "$1" in
    armhf) triplet=arm-linux-gnueabihf ;;
    amd64) triplet=x86_64-linux-gnu ;;
    *) exit 2 ;;
esac
export PKG_CONFIG_LIBDIR=/usr/lib/$triplet/pkgconfig:/usr/share/pkgconfig
common=third_party/moonlight-common-c
# Keep OpenSSL 3 internal. The receiver's own libcurl uses OpenSSL 4.
"$triplet-gcc" -O2 -s -pthread -Wno-deprecated-declarations \
    -Ilibgamestream -I"$common/src" -I"$common/enet/include" -I"$common/reedsolomon" \
    /plugin/native/client.c /plugin/native/audio.c /plugin/native/gamepad.c /plugin/native/controls.c libgamestream/client.c libgamestream/http.c \
    libgamestream/mkcert.c libgamestream/xml.c "$common"/src/*.c \
    "$common"/enet/*.c "$common"/reedsolomon/rs.c \
    $(pkg-config --cflags --libs gstreamer-app-1.0 opus libusb-1.0 libcurl uuid expat) \
    -Wl,--exclude-libs,ALL /usr/lib/"$triplet"/libcrypto.a -ldl -lm \
    -o /plugin/bin/moonlight-"$1"
