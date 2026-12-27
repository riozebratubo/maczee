#!/usr/bin/env bash
# rebuild.sh -- build Maczee and reinstall it (winzee's rebuild.bat, the Mac way).
#
#   1. build.sh: Maczee.app into out/. The running Maczee keeps running: a
#      failed build leaves it as it is.
#   2. The running Maczee asked to end (SIGTERM: it ends as Exit does) and
#      waited for, 15 s at most.
#   3. out/Maczee.app copied over /Applications/Maczee.app and opened.
#
#   ./rebuild.sh [build.sh options: --arch ..., --clean]
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
dest="/Applications/Maczee.app"

echo "=== Building Maczee ==="
if ! "$here/build.sh" "$@"; then
    echo
    echo "Build failed. Not installing: the Maczee that runs (if any) is left as it is."
    exit 1
fi

echo
echo "=== Closing Maczee ==="
if pkill -TERM -x Maczee 2>/dev/null; then
    for _ in $(seq 1 15); do
        pgrep -x Maczee >/dev/null || break
        sleep 1
    done
    if pgrep -x Maczee >/dev/null; then
        echo "Maczee is still running after 15 s. Exit it from its menu and run this again."
        exit 1
    fi
fi
# LaunchServices lets go of an app a moment after its process ends: opened
# before then, `open` tries to reopen the old one, which is gone, and fails
# (_LSOpenURLsWithCompletionHandler error -600, procNotFound). Waited for
# too, 5 s at most.
for _ in $(seq 1 25); do
    [ -z "$(lsappinfo find bundleid=br.com.maczee 2>/dev/null)" ] && break
    sleep 0.2
done
echo "Maczee is not running."

echo
echo "=== Installing to $dest ==="
rm -rf "$dest"
ditto "$here/out/Maczee.app" "$dest"
# Opened; asked once more after a second if LaunchServices still refused.
if ! open "$dest"; then
    sleep 1
    open "$dest"
fi
echo
echo "Maczee rebuilt and reinstalled."
