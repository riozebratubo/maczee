#!/usr/bin/env bash
# package.sh -- the installer: out/Maczee-<version>.dmg, the Mac way.
#
# The disk image holds Maczee.app and a link to /Applications to drag it onto.
# There is nothing else to install: at its first start Maczee asks for the
# Accessibility permission, adds itself to the login items and puts the Dock
# out of sight (src/app.cpp); its menu's "Uninstall Maczee..." undoes all of
# it. Run by build.sh --dmg, or alone after a build.
#
#   ./package.sh [--sign ID [--notarize PROFILE]]
#
# --sign ID: the image itself signed with that Developer ID, and with --notarize PROFILE (a
# notarytool keychain profile) notarized and stapled too. The app in it has its own signature
# and ticket (DIL's build); the image had neither, and it is the file that is downloaded.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
sign_id="" notary=""
while [ $# -gt 0 ]; do
    case "$1" in
        --sign) sign_id="$2"; shift 2 ;;
        --notarize) notary="$2"; shift 2 ;;
        *) echo "package.sh: unknown option $1" >&2; exit 1 ;;
    esac
done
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
if [ -n "$sign_id" ]; then
    codesign --force --timestamp --sign "$sign_id" "$dmg"
    if [ -n "$notary" ]; then
        xcrun notarytool submit "$dmg" --keychain-profile "$notary" --wait
        xcrun stapler staple "$dmg"
    fi
elif [ -n "$notary" ]; then
    echo "package.sh: --notarize needs --sign" >&2
    exit 1
fi
echo "-> $dmg"
