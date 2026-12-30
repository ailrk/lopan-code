#!/bin/sh
# shared.sh take LOPAN [COMMIT]: third_party/lopan/ made again from lopan's repository in the folder LOPAN, at COMMIT (HEAD)
# shared.sh check LOPAN: is third_party/lopan/ what lopan has at the commit it names? Says what differs; exit code 1
#
# What lopan and lopan-code have in common is lopan's: the format of a map, how a question and an answer are written, the
# layer beneath them, and what both are tested with. It stands here as a copy that nobody changes.
set -eu
# from a git hook GIT_DIR is set, and git -C would go to that repository all the same: it would be the wrong one
# shellcheck disable=SC2046 # a list of names
unset $(git rev-parse --local-env-vars)
root=$(cd "$(dirname "$0")/.." && pwd)
copy=$root/third_party/lopan
what="LICENSE
src/base_cbelt.c src/base_hash.c src/base_hash.h src/base_intern.c src/base_intern.h src/base_sort.c src/base_sort.h
src/base_string.c src/base_string.h src/base_types.h
src/base_hash.cbelt src/base_intern.cbelt src/base_sort.cbelt src/base_string.cbelt src/base_types.cbelt
src/os.h src/os_posix.c src/os_shared.c src/os_windows.c src/os.cbelt src/os_posix.cbelt src/os_shared.cbelt
src/lopan_index.c src/lopan_index.h src/lopan_settings.c src/lopan_table.c src/lopan_table.h src/lopan_wire.c src/lopan_wire.h
src/lopan_index.cbelt src/lopan_settings.cbelt src/lopan_table.cbelt src/lopan_wire.cbelt
third_party/cbelt
tests/made.h tests/prop.h tests/refuse.c tests/mac/CoreServices.framework tests/mac/disk.sh tests/mac/like.c"
[ $# -ge 2 ] || { sed -n 's/^# //p' "$0" | head -2; exit 2; }
lopan=$2

# lopan's files at the commit $1, in the folder $2
at() {
    mkdir -p "$2"
    # shellcheck disable=SC2086 # a list of words
    git -C "$lopan" archive "$1" $what | tar -x -C "$2"
}
case $1 in
take)
    commit=$(git -C "$lopan" rev-parse "${3:-HEAD}")
    rm -rf "$copy"
    at "$commit" "$copy"
    echo "$commit" > "$copy/COMMIT"
    cat > "$copy/README.md" <<'R'
# What lopan-code shares with lopan

A copy of files of [lopan](https://github.com/ailrk/lopan/), at the commit that `COMMIT` names. **Not changed here:** what is
wrong is mended in lopan, and copied again with `tools/shared.sh take LOPAN`. CI compares the two (`tools/shared.sh check LOPAN`).
R
    ;;
check)
    t=$(mktemp -d)
    trap 'rm -rf "$t"' EXIT
    commit=$(cat "$copy/COMMIT")
    at "$commit" "$t/lopan"
    diff -r -x COMMIT -x README.md "$t/lopan" "$copy" || { echo "third_party/lopan is not what lopan has at $commit"; exit 1; }
    echo "third_party/lopan is as in lopan at $commit"
    ;;
*) sed -n 's/^# //p' "$0" | head -2; exit 2 ;;
esac
