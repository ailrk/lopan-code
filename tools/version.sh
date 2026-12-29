#!/bin/sh
# version.sh: what this lopan-code calls itself (--version, and to who asks it).
#
# The number in VERSION stands for what people can download. At its tag, and
# in an archive without git, it is said alone; between releases the commit
# stands with it, 0.9.0+a1b2c3d, so that two builds are not taken for one.
# Where that tag isn't known, a release is told by the changelog, by nothing
# standing under "Unreleased": before it is tagged, and in a repository of one
# commit without tags, as lopan's build fetches it. There a commit after a
# release that adds no line to the changelog still says the number alone.
# LOPAN_VERSION, if set, is said instead: a nix build has no git, and
# flake.nix goes by the changelog, too.
set -eu
# from a git hook GIT_DIR is set, and git -C would go to that repository all the same: its commit would be said
# shellcheck disable=SC2046 # a list of names
unset $(git rev-parse --local-env-vars 2> /dev/null) || :
root=$(cd "$(dirname "$0")/.." && pwd)

if [ -n "${LOPAN_VERSION:-}" ]; then
    echo "$LOPAN_VERSION"
    exit
fi

version=$(cat "$root/VERSION")

# a repository of its own: not one that an unpacked archive happens to lie in
commit=
if [ -e "$root/.git" ]; then
    commit=$(git -C "$root" rev-parse --short=7 HEAD 2> /dev/null) || commit=
fi

# is HEAD the release?
released() {
    if [ -n "$(git -C "$root" tag -l "v$version")" ]; then
        git -C "$root" tag --points-at HEAD | grep -qx "v$version"
    else
        awk -v v="## $version" '
            /^## Unreleased$/ { on = 1; next }
            on && NF { found = $0 == v; exit }
            END { exit !found }' "$root/CHANGELOG.md"
    fi
}

if [ -z "$commit" ] || released; then
    echo "$version"
else
    echo "$version+$commit"
fi
