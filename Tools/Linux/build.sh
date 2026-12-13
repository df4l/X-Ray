#!/usr/bin/env bash
# Cross-compiles X-Ray.sln for Windows (Win32/x86) from Linux, with clang and
# MinGW-w64 (see setup.sh).
#
# Usage: Tools/Linux/build.sh [Release|Mixed|Debug] [ninja args / targets...]
#   Tools/Linux/build.sh                    # Release, every project of the solution
#   Tools/Linux/build.sh Mixed xrCore       # one project (and what it depends on)
#   Tools/Linux/build.sh Release -k 0       # keep going past errors
#
# Environment:
#   XRAY_TOOLCHAIN   what setup.sh prepared (default: <repo>/.toolchain)
#   XRAY_GEN_ARGS    extra arguments for xrninja.py (e.g. "--warnings")
#
# Binaries land in Output/Binaries and libraries in Output/Libraries, as with
# Visual Studio; objects and build.ninja in Output/Linux/<config>.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
TC="${XRAY_TOOLCHAIN:-$REPO_ROOT/.toolchain}"

[[ -f "$TC/env.sh" ]] || "$REPO_ROOT/Tools/Linux/setup.sh"
# shellcheck source=/dev/null
. "$TC/env.sh"

CONFIG=Release
case "${1:-}" in
	Release|Mixed|Debug|Release_Dedicated|Mixed_Dedicated|Debug_Dedicated) CONFIG=$1; shift ;;
esac

OUT="$REPO_ROOT/Output/Linux/$CONFIG"
# Regenerated every time: it also refreshes the case-insensitive view of the
# sources and the UTF-8 copies of the files that need one.
# shellcheck disable=SC2086
python3 -I "$REPO_ROOT/Tools/Linux/xrninja.py" --config "$CONFIG" \
	--linker "$XRAY_LINKER" --out "$OUT" ${XRAY_GEN_ARGS:-}
exec ninja -C "$OUT" "$@"
