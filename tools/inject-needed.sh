#!/bin/sh
# Makes the game's native lib load libwipefx.so by itself (DT_NEEDED): no classes.dex / smali edit.
# Needs patchelf (Termux: pkg install patchelf | Linux: apt install patchelf).
# usage: sh tools/inject-needed.sh path/to/libnba2k20_clean_opt.so
set -e
[ -f "$1" ] || { echo "usage: $0 <game .so>"; exit 1; }
patchelf --add-needed libwipefx.so "$1"
echo "needed libs now:"; patchelf --print-needed "$1"
echo "Put libwipefx.so next to it (lib/arm64-v8a/), re-sign, install."
