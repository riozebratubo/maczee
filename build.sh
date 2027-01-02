#!/usr/bin/env bash
# Builds Maczee.app with DIL, and the DMG. The DIL checkout: DIL_ROOT, else the dil-root.txt at or
# above maczee (keep it out of git: it says where DIL is on this machine), else a dil/ beside maczee
# or beside a folder above it, as DIL's own scripts look for it.
#
#   ./build.sh [--arch universal|arm64|x86_64] [--clean] [--run] [--dmg] [--sign ID [--notarize PROFILE]]
#
# --sign ID: a build to hand out, signed by DIL with that Developer ID (and notarized with
# --notarize) -- not by sign.sh's local identity, which is this Mac's alone: the Accessibility
# permission of whoever installs a build follows the certificate that signed it.
#
# Output: out/Maczee.app; with --dmg also out/Maczee-<version>.dmg (package.sh), signed and
# notarized as the app is when --sign and --notarize are given.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
find_dil() {
    if [ -n "${DIL_ROOT:-}" ] && [ "$DIL_ROOT" != "${DIL_ROOT_SET_BY_SCRIPT:-}" ]; then echo "$DIL_ROOT"; return; fi
    local d="$here" line
    while :; do
        if [ -f "$d/dil-root.txt" ]; then
            line="$(sed -e 's/\r$//' -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' "$d/dil-root.txt" | grep -v -e '^#' -e '^$' | head -n 1 || true)"
            [ -n "$line" ] || { echo "build.sh: $d/dil-root.txt names no folder" >&2; return 1; }
            case "$line" in /*) echo "$line" ;; *) echo "$d/$line" ;; esac
            return
        fi
        [ "$d" = / ] && break
        d="$(dirname "$d")"
    done
    # a checkout at or above this folder, or a dil/ beside one of those (as find-dil.cmake looks)
    d="$here"
    while :; do
        if [ -f "$d/dil-use.cmake" ]; then echo "$d"; return; fi
        if [ -f "$d/dil/dil-use.cmake" ]; then echo "$d/dil"; return; fi
        [ "$d" = / ] && break
        d="$(dirname "$d")"
    done
    echo "build.sh: no DIL checkout: set DIL_ROOT, or name it in maczee/dil-root.txt" >&2
    return 1
}
dil="$(find_dil)" || exit 1
dil="$(cd "$dil" 2>/dev/null && pwd)" && [ -f "$dil/build.sh" ] || { echo "build.sh: no DIL checkout at $dil" >&2; exit 1; }
arch="$(uname -m)" clean=() run=0 dmg=0 sign=() signed=0 pack=()
while [ $# -gt 0 ]; do
    case "$1" in
        --arch) arch="$2"; shift 2 ;;
        --clean) clean=(--clean); shift ;;
        --run) run=1; shift ;;
        --dmg) dmg=1; shift ;;
        --sign) sign+=(--sign "$2"); pack+=(--sign "$2"); signed=1; shift 2 ;;
        --notarize) sign+=(--notarize "$2"); pack+=(--notarize "$2"); shift 2 ;;
        *) echo "build.sh: unknown option $1" >&2; exit 1 ;;
    esac
done
# (this checkout builds it, where its out/ is read below)
DIL_ROOT="$dil" DIL_ROOT_SET_BY_SCRIPT= "$dil/build.sh" --platform macos --project "$here" --mac-arch "$arch" --no-zip ${clean[@]+"${clean[@]}"} ${sign[@]+"${sign[@]}"}
# --run: the Maczee running closed first, and waited for -- before its bundle (out/Maczee.app, when
# it runs from there) is taken away under it, and before the new one is opened: opened while the
# old one was still ending, the new one found it running, asked it for its settings and left --
# and then the old one ended too (or `open` failed with -600: rebuild.sh).
if [ "$run" = 1 ] && pkill -TERM -x Maczee 2>/dev/null; then
    for _ in $(seq 1 15); do
        pgrep -x Maczee >/dev/null || break
        sleep 1
    done
    if pgrep -x Maczee >/dev/null; then
        echo "build.sh: Maczee is still running after 15 s. Exit it from its menu and run this again." >&2
        exit 1
    fi
    for _ in $(seq 1 25); do
        [ -z "$(lsappinfo find bundleid=br.com.maczee 2>/dev/null)" ] && break
        sleep 0.2
    done
fi
mkdir -p "$here/out"
rm -rf "$here/out/Maczee.app"
ditto "$dil/out/maczee-macos/Maczee.app" "$here/out/Maczee.app"
# One signature for every build: the Accessibility permission then holds (sign.sh). Not over a
# Developer ID's (--sign): that one is the build's.
[ "$signed" = 1 ] || "$here/sign.sh" "$here/out/Maczee.app"
echo "-> $here/out/Maczee.app"
[ "$dmg" = 0 ] || "$here/package.sh" ${pack[@]+"${pack[@]}"}
if [ "$run" = 1 ]; then
    open "$here/out/Maczee.app" || { sleep 2; open "$here/out/Maczee.app"; }
fi
