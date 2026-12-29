#!/bin/sh
# Regenerate the Win32 resources with Inkscape 0.92 and ImageMagick 6.
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for name in slate live browser; do
    if [ "$name" = live ]; then
        sed 's/#34343e/#d7393d/g;s/#0b0b0e/#9e0c23/g;s/#a5adff/#ffffff/g;s/#52525d/#f78888/g' slate.svg > "$work/mark.svg"
    elif [ "$name" = browser ]; then
        sed 's/#34343e/#ff9b24/g;s/#0b0b0e/#e75d06/g;s/#a5adff/#ffffff/g;s/#52525d/#ffc46b/g' slate.svg > "$work/mark.svg"
    else
        cp slate.svg "$work/mark.svg"
    fi
    set --
    for size in 16 18 20 24 28 32 40 48 64 128 256; do
        inkscape -z -w "$size" -e "$work/$size.png" "$work/mark.svg" >/dev/null
        set -- "$@" "$work/$size.png"
    done
    convert "$@" "$name.ico"
done
