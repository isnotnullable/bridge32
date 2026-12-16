#!/usr/bin/env bash
# Fetches the release-candidate suite's sources at their fixed versions
# into DIR (default rc-src), as CI does. Nothing of them is committed.
#
#   tests/realworld/rc/fetch.sh [DIR]
#
# Then configure tests/realworld/rc with RC_SQLITE=DIR/sqlite and so on
# (see its CMakeLists.txt); OpenSSL is built on its own first (see
# TESTING.md). DIR/DejaVuSans.ttf is the FreeType DLL's font.
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 isnotnullable
set -euo pipefail
dir=${1:-rc-src}
mkdir -p "$dir"
cd "$dir"

clone() {   # clone NAME REPO TAG
    [ -d "$1" ] || git -c advice.detachedHead=false clone -q --depth 1 -b "$3" "https://github.com/$2.git" "$1"
}
clone zlib madler/zlib v1.3.1
clone png pnggroup/libpng v1.6.59
clone jpeg libjpeg-turbo/libjpeg-turbo 3.2.1
clone ogg xiph/ogg v1.3.6
clone vorbis xiph/vorbis v1.3.7
clone ode odedevs/ode 0.16.6
clone box2d erincatto/box2d v3.2.0
clone freetype freetype/freetype VER-2-14-3
clone openssl openssl/openssl openssl-3.5.10

# SQLite: the amalgamation, as SQLite ships it
if [ ! -f sqlite/sqlite3.c ]; then
    curl -fsSL -o sqlite.zip https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
    cmake -E tar xf sqlite.zip
    mv sqlite-amalgamation-3550000 sqlite
    rm sqlite.zip
fi

# LAME 3.100, from its SourceForge release
if [ ! -f lame/configMS.h ]; then
    curl -fsSL -o lame.tar.gz https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz
    echo "ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e  lame.tar.gz" | sha256sum -c -
    mkdir -p lame
    tar xzf lame.tar.gz -C lame --strip-components 1
    rm lame.tar.gz
fi

# DejaVu Sans 2.37 for FreeType
if [ ! -f DejaVuSans.ttf ]; then
    curl -fsSL -o dejavu.tar.bz2 https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/dejavu-fonts-ttf-2.37.tar.bz2
    tar xjf dejavu.tar.bz2 --strip-components 2 dejavu-fonts-ttf-2.37/ttf/DejaVuSans.ttf
    rm dejavu.tar.bz2
    echo "7da195a74c55bef988d0d48f9508bd5d849425c1770dba5d7bfc6ce9ed848954  DejaVuSans.ttf" | sha256sum -c -
fi
echo "sources in $dir"
