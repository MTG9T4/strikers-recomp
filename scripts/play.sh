#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
root=$(CDPATH='' cd "$(dirname "$0")/.." && pwd)
build="${STRIKERS_BUILD_DIR:-$root/build}"
case "$(uname -s)" in
    Darwin) native="$build/bin/Strikers.app/Contents/MacOS/strikers_native" ;;
    Linux) native="$build/bin/strikers" ;;
    *) printf '%s\n' 'Use scripts/play.bat on Windows.' >&2; exit 1 ;;
esac
image="$build/dump/update/elf/main.elf"
if [ ! -x "$native" ] || [ ! -f "$image" ]; then
    printf '%s\n' 'Run scripts/setup.py with your extracted game folders first.' >&2
    exit 1
fi
export STRIKERS_ROMFS="${STRIKERS_ROMFS:-$build/dump/update/romfs}"
export STRIKERS_USERDATA="${STRIKERS_USERDATA:-$build/play-userdata}"
mkdir -p "$STRIKERS_USERDATA"
cd "$build/bin"
log="$STRIKERS_USERDATA/last-game.log"
restart="$STRIKERS_USERDATA/restart-requested"
printf 'Log: %s\n' "$log"
rm -f "$restart"
while :; do
    if [ -f "$log" ]; then mv -f "$log" "$STRIKERS_USERDATA/previous-game.log"; fi
    "$native" "$image" "$@" >"$log" 2>&1 || exit "$?"
    if [ ! -f "$restart" ]; then break; fi
    rm -f "$restart"
done
