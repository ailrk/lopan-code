#!/bin/sh
# mac-build.sh OUT: lopan-code compiled and linked for macOS on Linux, by zig's C compiler, with every warning an error.
# `nix build .#mac-check` runs it. Nothing of Apple's is needed: zig brings the C library's headers and names, and
# third_party/lopan/tests/mac/CoreServices.framework is written by hand, with the few names os_posix.c uses.
#   TREE_SITTER_SRC      tree-sitter's sources
#   LOPAN_VERSION        as for the build
# It sees what does not compile there, or names nothing that is there. It runs nothing, so of how a Mac behaves it sees nothing.
set -eu
out=$1
mkdir -p "$out"
shared=$(just --evaluate shared)
common=$(just --evaluate common)
code=$(just --evaluate code)
own_ts=$(just --evaluate ts)
ts=$TREE_SITTER_SRC/lib
warn="-std=c11 -Wall -Wextra -Wshadow -Wno-unused-function -Werror -Isrc -I$shared/src -I$shared/tests -O2"
mac() { # OUT FILES...
    program=$1
    shift
    # shellcheck disable=SC2086 # lists of words
    zig cc -target aarch64-macos.15.0 $warn -DLOPAN_VERSION="\"$LOPAN_VERSION\"" -F "$shared/tests/mac" "$@" \
        -framework CoreServices -o "$out/$program"
    echo "macOS: $program compiles and links"
}
# shellcheck disable=SC2086
{
    mac lopan-code $common $code src/main.c
    # (tree-sitter's own file first, without our warnings: it is not ours)
    zig cc -target aarch64-macos.15.0 -O2 -w -I"$ts/include" -I"$ts/src" -c "$ts/src/lib.c" -o "$out/tree-sitter.o"
    mac lopan-ts $own_ts -isystem "$ts/include" "$out/tree-sitter.o"
    # the tests' own programs: their warnings are for who builds them, a mistake is one here, too
    mac unit $common $code tests/unit.c -w
    mac props $common $code tests/props.c -w
}
