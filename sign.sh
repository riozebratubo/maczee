#!/usr/bin/env bash
# sign.sh APP -- signs a Maczee.app with a local, self-signed identity
# ("Maczee Local Signing"), the same on every build.
#
# Why: macOS keeps the Accessibility permission by the app's signature. An ad
# hoc signature (DIL's default) is another one at every build, so a rebuilt
# Maczee lost the permission while System Settings still showed it on -- and
# without it a button's click can only bring the app forward, never its
# window, nor minimize it. Signed by one certificate, the permission granted
# once holds for every build after.
#
# The identity lives in a keychain of its own, made at the first run:
# ~/Library/Keychains/maczee-dev.keychain-db (password "maczee": it holds a
# self-signed certificate that signs nothing but local builds). It is on the
# keychain search list only while codesign runs; the login keychain is never
# touched. Not for distribution: that is Developer ID (build.sh --sign ID,
# which skips this script).
#
# Keep a copy of that keychain if builds signed with it are given to anyone:
# their Accessibility permission is tied to its certificate, and a build
# signed by another (a new Mac, the keychain lost) loses it on every Mac that
# had granted it.
set -euo pipefail
app="$1"
kc="$HOME/Library/Keychains/maczee-dev.keychain-db"
pass="maczee"
name="Maczee Local Signing"

if [ ! -f "$kc" ]; then
    echo "sign.sh: making the local signing identity ($kc)"
    tmp="$(mktemp -d)"
    # A step that fails takes the half-made keychain with it: left behind (the
    # file there, no identity in it), every later run skipped this block and
    # failed at codesign until it was deleted by hand.
    trap 'rm -rf "$tmp"; security delete-keychain "$kc" 2>/dev/null || rm -f "$kc"' EXIT
    cat > "$tmp/cfg" <<CFG
[req]
distinguished_name=dn
x509_extensions=ext
prompt=no
[dn]
CN=$name
[ext]
basicConstraints=critical,CA:false
keyUsage=critical,digitalSignature
extendedKeyUsage=critical,codeSigning
CFG
    # macOS' own openssl (LibreSSL), by its path: another one first on PATH
    # (OpenSSL 3 from Homebrew, conda, MacPorts) writes a PKCS#12 that
    # `security import` refuses. Its errors shown: they were sent to /dev/null.
    /usr/bin/openssl req -x509 -newkey rsa:2048 -nodes -keyout "$tmp/key.pem" -out "$tmp/cert.pem" -days 7300 \
        -config "$tmp/cfg"
    /usr/bin/openssl pkcs12 -export -inkey "$tmp/key.pem" -in "$tmp/cert.pem" -out "$tmp/id.p12" -passout pass:mz
    security create-keychain -p "$pass" "$kc"
    security set-keychain-settings "$kc"   # no auto-lock
    security unlock-keychain -p "$pass" "$kc"
    security import "$tmp/id.p12" -k "$kc" -P mz -T /usr/bin/codesign >/dev/null
    security set-key-partition-list -S apple-tool:,apple: -s -k "$pass" "$kc" >/dev/null
    rm -rf "$tmp"   # the key is in the keychain now: no copy left in a file
    trap - EXIT
fi

security unlock-keychain -p "$pass" "$kc"
before=()
while IFS= read -r k; do
    k="${k//\"/}"; k="${k#"${k%%[![:space:]]*}"}"
    [ -n "$k" ] && before+=("$k")
done < <(security list-keychains -d user)
# ${before[@]+...}: macOS' bash 3.2 calls an empty array unbound under set -u.
restore() { security list-keychains -d user -s ${before[@]+"${before[@]}"}; }
trap restore EXIT
security list-keychains -d user -s ${before[@]+"${before[@]}"} "$kc"
codesign --force --deep --sign "$name" "$app"
echo "signed: $(codesign -dr - "$app" 2>&1 | sed -n 's/^designated => //p')"
