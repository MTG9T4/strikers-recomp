#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build dependencies of strikers-recomp for macOS and Linux, from pinned, SHA-256-checked sources. No Homebrew and no
# administrator rights are needed on macOS; on Linux the distribution's packages are used where they are new enough.
#
#     tools/posix/build_deps.sh            # into deps/macos (macOS) or deps/linux (Linux)
#     STRIKERS_DEPS=/some/folder tools/posix/build_deps.sh
#     STRIKERS_DEPS_FROM_SOURCE=1 tools/posix/build_deps.sh   # Linux: build everything below, ignore the distro's
#
# Layout of the output folder (tools/posix/build.py reads it):
#     venv/      cmake and ninja (pip), when the system has none
#     src/       unpacked sources; src/imgui (compiled into the game), src/MoltenVK (macOS only, prebuilt release)
#     prefix/    include/ and lib/ of what was built here
#
# macOS: SDL3, Vulkan-Headers, Vulkan-Loader, glslang (static), libopus (shared) are built; MoltenVK is Khronos' release
#        build. Needs only the Xcode Command Line Tools (xcode-select --install) and python3.
# Linux: Vulkan-Headers and imgui always come from here (header/source only). SDL3, glslang and libopus are taken from
#        pkg-config when present, built here otherwise. The Vulkan loader and driver are always the system's
#        (libvulkan.so.1 from mesa / NVIDIA / AMD). libcurl (online services) and OpenSSL (loaded at run time) are
#        the system's on both macOS and Linux. Packages:
#          Debian/Ubuntu: sudo apt install build-essential clang cmake ninja-build pkg-config python3-venv \
#                           libvulkan-dev mesa-vulkan-drivers glslang-dev libopus-dev \
#                           libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev \
#                           libwayland-dev libxkbcommon-dev libegl-dev libdrm-dev libgbm-dev \
#                           libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libcurl4-openssl-dev libssl-dev \
#                           libpng-dev libavformat-dev libavcodec-dev libswscale-dev libswresample-dev libavutil-dev
#                         (plus libsdl3-dev on Ubuntu 25.04+ / Debian 13+, else SDL3 is built here)
#          Fedora:        sudo dnf install clang cmake ninja-build pkgconf python3 vulkan-loader-devel \
#                           mesa-vulkan-drivers glslang-devel opus-devel SDL3-devel libcurl-devel openssl-devel libpng-devel ffmpeg-free-devel
#
# The SHA-256 values were taken from the first download of each pinned archive (2026-12-03); opus' equals xiph's
# SHA256SUMS.txt and the one scripts/fetch_deps.py pins. A different download stops the script.
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
OS=$(uname -s)
case $OS in
  Darwin) DEFAULT=$ROOT/deps/macos ;;
  Linux)  DEFAULT=$ROOT/deps/linux ;;
  *) echo "build_deps.sh: macOS or Linux only (Windows: python -I scripts/fetch_deps.py)" >&2; exit 1 ;;
esac
D=${STRIKERS_DEPS:-$DEFAULT}
P=$D/prefix
mkdir -p "$D/src" "$D/build" "$P"
cd "$D"
JOBS=${STRIKERS_BUILD_JOBS:-$( (sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4) | head -1)}
FROM_SOURCE=${STRIKERS_DEPS_FROM_SOURCE:-0}
[ "$OS" = Darwin ] && FROM_SOURCE=1          # macOS: everything comes from here

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }

# get <url> <sha256> <name> [tar flags]: download into src/<name>.<ext>, check, unpack into src/<name>
get() {
  local url=$1 want=$2 name=$3 strip=${4:-1} file
  file=src/$name.archive
  [ -f "src/$name/.unpacked" ] && return 0
  if [ ! -f "$file" ] || [ "$(sha256 "$file")" != "$want" ]; then
    echo "download $name: $url"
    curl -fsSL --retry 3 "$url" -o "$file.part"
    mv "$file.part" "$file"
  fi
  local have; have=$(sha256 "$file")
  if [ "$have" != "$want" ]; then
    echo "SHA-256 of $name is $have, expected $want: not using it" >&2
    rm -f "$file"; exit 1
  fi
  rm -rf "src/$name"; mkdir -p "src/$name"
  tar -xf "$file" -C "src/$name" --strip-components "$strip"
  touch "src/$name/.unpacked"
}

# tools: cmake and ninja from the system, else from a venv
if ! command -v cmake >/dev/null || ! command -v ninja >/dev/null; then
  [ -x venv/bin/cmake ] && [ -x venv/bin/ninja ] || { python3 -m venv venv && ./venv/bin/pip -q install cmake ninja; }
  export PATH=$D/venv/bin:$PATH
fi

# cm <source> [cmake options]: configure, build and install one CMake project into the prefix
cm() {
  local name=$1; shift
  [ -f "build/$name/.installed" ] && return 0
  cmake -S "src/$name" -B "build/$name" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$P" \
        -DCMAKE_PREFIX_PATH="$P" -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 "$@"
  cmake --build "build/$name" -j "$JOBS"
  cmake --install "build/$name"
  touch "build/$name/.installed"
}
has_pc() { [ "$FROM_SOURCE" = 0 ] && command -v pkg-config >/dev/null && pkg-config --exists "$@"; }

# --- pinned sources
get https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.329.tar.gz \
    7ea67aabccdecc6ef616b4c243f563ac9bca945a63d4f4cca21f1bbcd828b18e Vulkan-Headers
get https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b.tar.gz \
    8e1bbc76c71d74fef2fb85db7e7ca8eba13d6a86623c54992b60162db554ffdb imgui
cm Vulkan-Headers

if [ "$OS" = Darwin ]; then
  get https://github.com/KhronosGroup/Vulkan-Loader/archive/refs/tags/v1.4.329.tar.gz \
      b02613a26035704a99bf0fd47f0718a52acdc000c3d2eeac0d9aee2fd8e1553b Vulkan-Loader
  cm Vulkan-Loader -DBUILD_TESTS=OFF
  # MoltenVK 1.4.2 (Khronos' release build: libMoltenVK.dylib + MoltenVK_icd.json), bundled into Strikers.app
  get https://github.com/KhronosGroup/MoltenVK/releases/download/v1.4.2/MoltenVK-macos.tar \
      f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e MoltenVK 0
fi

if has_pc sdl3; then echo "SDL3: system $(pkg-config --modversion sdl3)"; else
  get https://github.com/libsdl-org/SDL/archive/refs/tags/release-3.4.18.tar.gz \
      c4b08b950bd29d83caae0ab8d884298d27046a9d30700fb42841c50992665c90 SDL
  cm SDL -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_TEST_LIBRARY=OFF
fi

if has_pc glslang && [ -f "$(pkg-config --variable=includedir glslang 2>/dev/null)/glslang/Public/resource_limits_c.h" ]; then
  echo "glslang: system $(pkg-config --modversion glslang)"
else
  get https://github.com/KhronosGroup/glslang/archive/refs/tags/16.6.0.tar.gz \
      9c09b901149c729df745057dafa815278aaa101b84d2b6e14f16a42de52f97f2 glslang
  # static, position independent (linked into libstrikers_glslang); no SPIRV-Tools optimiser (the shim does not use it)
  cm glslang -DENABLE_OPT=OFF -DGLSLANG_TESTS=OFF -DBUILD_SHARED_LIBS=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
fi

if has_pc opus; then echo "libopus: system $(pkg-config --modversion opus)"; else
  get https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz \
      65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1 opus
  cm opus -DOPUS_BUILD_SHARED_LIBRARY=ON -DOPUS_BUILD_TESTING=OFF -DOPUS_BUILD_PROGRAMS=OFF
fi

if has_pc libpng; then echo "libpng: system $(pkg-config --modversion libpng)"; else
  get https://codeload.github.com/pnggroup/libpng/tar.gz/refs/tags/v1.6.55 \
      71a2c5b1218f60c4c6d2f1954c7eb20132156cae90bdb90b566c24db002782a6 libpng
  cm libpng -DPNG_SHARED=OFF -DPNG_TESTS=OFF -DPNG_TOOLS=OFF -DPNG_FRAMEWORK=OFF -DCMAKE_POSITION_INDEPENDENT_CODE=ON
fi

if has_pc libavformat libavcodec libswscale libswresample libavutil; then
  echo "FFmpeg: system libavcodec $(pkg-config --modversion libavcodec)"
elif [ ! -f "$P/include/libavcodec/avcodec.h" ]; then
  STRIKERS_DEPS="$D" bash "$ROOT/tools/posix/build_ffmpeg.sh"
fi

echo "DEPS-OK $D"
