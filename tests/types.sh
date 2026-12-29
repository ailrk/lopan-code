#!/bin/sh
# types.sh INCLUDE...: cbelt's checker (https://github.com/ailrk/cbelt) over the files that have their types in a .cbelt
# file. It is cbelt from the PATH, or CBELT_LINT, or fetched with nix; where there is none (it runs on Linux) nothing is
# checked, and that is said.
set -eu
cd "$(dirname "$0")/.."
files="src/lopan_edit.c src/main.c src/in_here.c src/code_layer.c src/lopan_project.c"

lint=${CBELT_LINT:-cbelt}
if ! command -v "$lint" >/dev/null 2>&1; then
    if [ "$(uname -s)" != Linux ] || ! command -v nix >/dev/null 2>&1; then
        echo "types: not checked, there is no cbelt here"
        exit 0
    fi
    lint=$(nix build --no-link --print-out-paths github:ailrk/cbelt/v0.2.0)/bin/cbelt
fi
said=$(mktemp)
trap 'rm -f "$said"' EXIT
code=0
# shellcheck disable=SC2086 # a list of files
"$lint" lint $files -- -std=c11 -D_GNU_SOURCE '-DLOPAN_VERSION="x"' "$@" >"$said" 2>&1 || code=$?
# what is found in the copy of lopan's files is lopan's to mend, and doesn't count here
if [ $code -gt 1 ] || grep -q '^src/' "$said"; then
    cat "$said"
    exit 1
fi
grep '^cbelt:' "$said" | sed 's/.*unsafe:/types: nothing found; unsafe:/'
