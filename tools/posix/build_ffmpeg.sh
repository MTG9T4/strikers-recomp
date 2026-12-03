#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# FFmpeg for the macOS / Linux movie backend (runtime/services/mf_ffmpeg.c compiles plat_mf.inc against it): a pinned
# release tarball from ffmpeg.org, SHA-256 checked, configured down to what the game's movies need and nothing more:
#   libavformat: the Matroska/WebM demuxer only (the movies are WebM; no protocols: the reader feeds it from memory)
#   libavcodec:  the native VP9, VP8, H.264 (final smash movies, raw NAL units through the MFT path), Vorbis, Opus decoders
#                and their parsers (the VP9 decoder pulls in the vp9_superframe_split bitstream filter itself)
#   libswscale (video to NV12), libswresample (audio to 16-bit PCM), libavutil
# LGPL only: no --enable-gpl, no --enable-nonfree, no external libraries (--disable-autodetect also keeps VideoToolbox,
# AudioToolbox, zlib, iconv out, so the static libraries need no frameworks). No programs, no docs, no network.
# Static libraries by default (link: -lavformat -lavcodec -lswscale -lswresample -lavutil -lm, plus -pthread on Linux);
# SHARED=1 builds shared ones instead. arm64 needs no nasm/yasm (its assembly goes through clang); on x86-64 the x86
# SIMD is turned off when nasm is missing, which makes VP9 decoding slower but still correct.
#   tools/posix/build_ffmpeg.sh                 -> deps/macos/prefix (macOS) or deps/linux/prefix (Linux)
#   PREFIX=/some/where tools/posix/build_ffmpeg.sh
#   EXTRA="--enable-encoder=... ..." adds configure options (tests only; never ship a GPL or nonfree component)
set -eu
VER=8.1.4
SHA=ee4c6b542568921eb9bc2e9bdecb269df45223ed73e407bf8123dd0121aa5e9d
R=$(cd "$(dirname "$0")/../.." && pwd)
case $(uname -s) in Darwin) OS=macos; CC=${CC:-clang}; NJ=$(sysctl -n hw.ncpu); export MACOSX_DEPLOYMENT_TARGET=${MACOSX_DEPLOYMENT_TARGET:-13.0};; *) OS=linux; CC=${CC:-cc}; NJ=$(nproc 2>/dev/null || echo 4);; esac
DEPS=${STRIKERS_DEPS:-$R/deps/$OS}
PREFIX=${PREFIX:-$DEPS/prefix}
WORK=${WORK:-$DEPS/build/ffmpeg}
SRC=$DEPS/src
NJ=${STRIKERS_BUILD_JOBS:-$NJ}
mkdir -p "$PREFIX" "$WORK" "$SRC"
TGZ=$SRC/ffmpeg-$VER.tar.gz
if [ ! -f "$TGZ" ]; then
    curl -fL --retry 3 "https://ffmpeg.org/releases/ffmpeg-$VER.tar.gz" -o "$TGZ.part"
    mv "$TGZ.part" "$TGZ"
fi
if command -v sha256sum >/dev/null 2>&1; then GOT=$(sha256sum "$TGZ" | cut -d' ' -f1); else GOT=$(shasum -a 256 "$TGZ" | cut -d' ' -f1); fi
[ "$GOT" = "$SHA" ] || { echo "ffmpeg-$VER.tar.gz: SHA-256 $GOT, expected $SHA (deleted; run again)" >&2; rm -f "$TGZ"; exit 1; }
rm -rf "$SRC/ffmpeg-$VER" && tar -xzf "$TGZ" -C "$SRC"

LINK="--enable-static --disable-shared"
[ "${SHARED:-0}" = 1 ] && LINK="--disable-static --enable-shared"
ASM=""
case $(uname -m) in x86_64|amd64|i?86) command -v nasm >/dev/null 2>&1 || ASM="--disable-x86asm";; esac
# shellcheck disable=SC2086
cd "$WORK" && "$SRC/ffmpeg-$VER/configure" --prefix="$PREFIX" --cc="$CC" $LINK $ASM --enable-pic \
    --disable-gpl --disable-nonfree --disable-autodetect --disable-programs --disable-doc --disable-network \
    --disable-avdevice --disable-avfilter --disable-everything \
    --enable-avformat --enable-avcodec --enable-swscale --enable-swresample --enable-avutil \
    --enable-demuxer=matroska \
    --enable-decoder=vp9,vp8,h264,vorbis,opus \
    --enable-parser=vp9,vp8,h264,vorbis,opus \
    ${EXTRA:-}
make -j"$NJ"
make install
grep -q "^#define CONFIG_GPL 0" config.h && grep -q "^#define CONFIG_NONFREE 0" config.h || { echo "FFmpeg was configured with GPL or nonfree parts" >&2; exit 1; }
echo "FFMPEG-OK $VER -> $PREFIX ($(grep -c 'DECODER 1' config_components.h) decoders, $(grep -c 'DEMUXER 1' config_components.h) demuxer)"
