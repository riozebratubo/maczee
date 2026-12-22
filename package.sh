#!/usr/bin/env bash
# package.sh -- the installer: out/Maczee-<version>.dmg, the Mac way.
#
# The disk image holds Maczee.app and a link to /Applications to drag it onto.
# There is nothing else to install: at its first start Maczee asks for the
# Accessibility permission, adds itself to the login items and puts the Dock
# out of sight (src/app.cpp); its menu's "Uninstall Maczee..." undoes all of
# it. Run by build.sh --dmg, or alone after a build.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app="$here/out/Maczee.app"
[ -d "$app" ] || { echo "package.sh: build first (./build.sh)" >&2; exit 1; }
version="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$app/Contents/Info.plist")"
dmg="$here/out/Maczee-$version.dmg"

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
ditto "$app" "$stage/Maczee.app"
ln -s /Applications "$stage/Applications"
rm -f "$dmg"
hdiutil create -volname "Maczee $version" -srcfolder "$stage" -fs HFS+ -format UDZO -ov "$dmg" >/dev/null
echo "-> $dmg"
