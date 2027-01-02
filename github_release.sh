#!/usr/bin/env bash
# github_release.sh -- makes a release: builds the disk image, tags the current
# commit with the version and drafts the GitHub release "Maczee <version>" with
# the image in it. (Winzee's github_release.ps1, for the Mac.)
#
#   ./github_release.sh [--version X.Y.Z] [--clean] [--allow-dirty] [--sign ID [--notarize PROFILE]]
#
# 1. Asks for the version; Enter takes Manifest.json's. The build takes its
#    version from Manifest.json, so for another version it offers to set it
#    and commit that -- and README.md's download link with it, which names
#    the version twice.
# 2. ./build.sh --arch universal --dmg -> out/Maczee-<version>.dmg. With
#    --sign ID (and --notarize PROFILE) the app and the image are a Developer
#    ID's; without, the app is signed by this Mac's local identity (sign.sh)
#    -- keep that keychain: the Accessibility permission of whoever installs
#    the build follows its certificate.
# 3. After a confirmation: tags the commit <version>, pushes the tag to origin
#    (the tag only, not the branch), and drafts the release from it. The
#    description is the list of commits since the previous version's tag,
#    kept in out/Maczee-<version>-notes.md.
#
# It refuses to start when the version already has a tag (here or on origin)
# or a GitHub release or draft. Nothing is tagged or pushed before the build
# has succeeded. If it stops after tagging, delete the tag before running it
# again:
#     git tag -d <version>
#     git push origin --delete <version>      (if it was pushed)
# The release stays a draft until it is published on GitHub.
#
# Needs git, the GitHub CLI (gh, logged in), and what build.sh needs.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$here"
version="" clean=() dirty=0 sign=()
while [ $# -gt 0 ]; do
    case "$1" in
        --version) version="$2"; shift 2 ;;
        --clean) clean=(--clean); shift ;;
        --allow-dirty) dirty=1; shift ;;
        --sign) sign+=(--sign "$2"); shift 2 ;;
        --notarize) sign+=(--notarize "$2"); shift 2 ;;
        *) echo "github_release.sh: unknown option $1" >&2; exit 1 ;;
    esac
done
die() { echo "ERROR: $*" >&2; exit 1; }
confirm() { local a; read -r -p "$1 [y/N] " a; case "$a" in y | Y | yes | Yes) return 0 ;; *) return 1 ;; esac; }
manifest_version() { sed -n 's/.*"version"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' Manifest.json | head -n 1; }
# README.md's download link (.../releases/download/<version>/Maczee-<version>.dmg):
# the version it names ("" when the link is not there; "a/b" when its two
# versions differ, which is no version). It stayed at the version before
# until someone remembered it.
readme_link='releases/download/\([0-9][0-9.]*\)/Maczee-\([0-9][0-9.]*[0-9]\)\.dmg'
readme_version() {
    sed -n "s|.*$readme_link.*|\1/\2|p" README.md | head -n 1 | awk -F/ '{ print ($1 == $2) ? $1 : $0 }'
}
# Changes to tracked files stop the release; untracked files are shown and asked about.
asked_untracked=0
clean_tree() {
    [ "$dirty" = 1 ] && return 0
    local changes untracked
    changes="$(git status --porcelain | grep -v '^??' || true)"
    untracked="$(git status --porcelain | grep '^??' || true)"
    if [ -n "$changes" ]; then
        echo "Uncommitted changes:"; echo "$changes"
        die "uncommitted changes: the build would contain them, the tag would not. Commit or stash them (or pass --allow-dirty)."
    fi
    if [ -n "$untracked" ] && [ "$asked_untracked" = 0 ]; then
        echo "WARNING: untracked files, which the tag will not contain (the build may use them):"; echo "$untracked"
        confirm "Proceed with these untracked files?" || die "stopped: untracked files"
        asked_untracked=1
    fi
}

for tool in git gh; do command -v "$tool" >/dev/null || die "$tool is not on the path"; done

# --- The version ---
if [ -z "$version" ]; then
    default="$(manifest_version)"
    read -r -p "Version to release [$default]: " version
    [ -n "$version" ] || version="$default"
fi
echo "$version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' || die "'$version' is not a version like 0.9.4"

# --- Checks, all before the build ---
git fetch --tags origin
if git rev-parse -q --verify "refs/tags/$version^{commit}" >/dev/null; then
    die "$version already has a tag: not started. Pick another version, or delete it first."
fi
if gh release list --limit 1000 --json tagName --jq '.[].tagName' | grep -Fxq "$version"; then
    die "$version already has a GitHub release or draft: not started."
fi
clean_tree
# Manifest.json, and README.md's download link (no link there: nothing to set).
to_set=()
[ "$(manifest_version)" = "$version" ] || to_set+=(Manifest.json)
readme_now="$(readme_version)"
[ -z "$readme_now" ] || [ "$readme_now" = "$version" ] || to_set+=(README.md)
if [ ${#to_set[@]} -gt 0 ]; then
    echo "Not $version yet: ${to_set[*]}"
    if ! confirm "Set the version to $version there and commit it?"; then
        [ "$(manifest_version)" = "$version" ] || die "stopped: the build takes its version from Manifest.json"
        die "stopped: README.md would still offer $readme_now"
    fi
    for file in "${to_set[@]}"; do
        # Only the version's text changes: the rest of the file stays as it is.
        if [ "$file" = Manifest.json ]; then
            sed -i '' -e "1,/\"version\"/ s/\(\"version\"[[:space:]]*:[[:space:]]*\"\)[^\"]*\"/\1$version\"/" Manifest.json
            [ "$(manifest_version)" = "$version" ] || die "Manifest.json's version could not be set"
        else
            sed -i '' -e "s|releases/download/[0-9][0-9.]*/Maczee-[0-9][0-9.]*[0-9]\.dmg|releases/download/$version/Maczee-$version.dmg|" README.md
            [ "$(readme_version)" = "$version" ] || die "README.md's download link could not be set"
        fi
    done
    git commit -m "chore: version $version" -- "${to_set[@]}"
fi
commit="$(git rev-parse HEAD)"

# --- Build and pack ---
./build.sh --arch universal --dmg ${clean[@]+"${clean[@]}"} ${sign[@]+"${sign[@]}"}
dmg="$here/out/Maczee-$version.dmg"
[ -f "$dmg" ] || die "the build left no $dmg (the app says another version?): nothing was tagged"
[ "$(git rev-parse HEAD)" = "$commit" ] || die "HEAD moved during the build: nothing was tagged. Run this again."
clean_tree

# --- The description: the commits since the previous version's tag ---
previous="$(git tag --merged "$commit" | grep -E '^[0-9]+\.[0-9]+\.[0-9]+$' | sort -t. -k1,1n -k2,2n -k3,3n | tail -n 1 || true)"
if [ -n "$previous" ]; then range="$previous..$commit"; else range="$commit"; fi
notes="$here/out/Maczee-$version-notes.md"
git log --no-decorate --format='- %s (%h)' "$range" > "$notes"

# --- Tag, push, draft ---
echo
echo "=== Maczee $version ==="
echo "commit      $commit"
echo "image       $dmg"
if [ -n "$previous" ]; then echo "commits     since $previous"; else echo "commits     all: no earlier version tag"; fi
sed 's/^/  /' "$notes"
echo
confirm "Tag this commit $version, push the tag to origin and draft the release?" || { echo "Stopped: nothing was tagged or pushed. The image is built."; exit 1; }
git tag "$version" "$commit"
git push origin "refs/tags/$version"
gh release create "$version" "$dmg" --draft --verify-tag --title "Maczee $version" --notes-file "$notes"
echo
echo "Maczee $version is drafted: review it on GitHub and publish it there."
[ -n "$(git branch -r --contains "$commit")" ] || echo "Only the tag was pushed: the branch still has commits to push."
