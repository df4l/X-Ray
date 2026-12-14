#!/usr/bin/env bash
# Builds xrdb for Linux and, if MinGW-w64 is installed, for Windows.
#   Tools/xrdb/build.sh            -> Output/Tools/xrdb (and xrdb.exe)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$HERE/../../Output/Tools"
mkdir -p "$OUT"
${CXX:-g++} -O2 -std=c++17 -Wall -Wextra -s -o "$OUT/xrdb" "$HERE/xrdb.cpp"
echo "built $OUT/xrdb"
if command -v i686-w64-mingw32-g++ >/dev/null; then
	i686-w64-mingw32-g++ -O2 -std=c++17 -Wall -Wextra -s -static -o "$OUT/xrdb.exe" "$HERE/xrdb.cpp"
	echo "built $OUT/xrdb.exe"
fi
