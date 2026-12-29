cc     := env_var_or_default("CC", "clang")
# the version, in one place: VERSION; between releases with the commit
version := `sh tools/version.sh`
# where the programs and lang/ go: lopan's build says its own folder here (just -f lopan-code/justfile out=/... build).
# The tests are of what is in dist/
out    := "dist"
# what is lopan's too, copied (third_party/lopan/README.md)
shared := "third_party/lopan"
warn   := "-std=c11 -Wall -Wextra -Wshadow -Wno-unused-function -I" + shared + "/src -DLOPAN_VERSION=\\\"" + version + "\\\" " + osdef

# what differs between systems: the OS layer, what a program's file ends in, and what is linked (macOS: FSEvents to watch
# files; Windows: none of libm or libdl, which are part of its C library)
os_src := if os() == "windows" { shared + "/src/os_windows.c" } else { shared + "/src/os_posix.c" }
exe    := if os() == "windows" { ".exe" } else { "" }
oslibs := if os() == "macos" { "-framework CoreServices" } else { "" }
libs   := if os() == "windows" { "" } else { "-lm " + oslibs }
dl     := if os() == "linux" { "-ldl" } else { "" }
# how tree-sitter is found
pkgconf := env_var_or_default("LOPAN_PKG_CONFIG", "pkg-config")
# MinGW's printf, which knows %zu and %lld whatever the C library underneath
osdef  := if os() == "windows" { "-D__USE_MINGW_ANSI_STDIO=1" } else { "" }

strings := shared + "/src/base_cbelt.c " + shared + "/src/base_string.c " + shared + "/src/base_sort.c " + os_src
common := strings + " " + shared + "/src/base_hash.c " + shared + "/src/base_intern.c " + shared + "/src/lopan_index.c " + shared + "/src/lopan_wire.c " + shared + "/src/lopan_table.c " + shared + "/src/lopan_settings.c"
code   := "src/lopan_project.c src/lopan_edit.c src/code_layer.c"
ts     := strings + " plugins/ts/lopan_ts.c"
san    := "-fsanitize=address,undefined -fno-omit-frame-pointer"

# on Windows the recipes run in sh too (MSYS2, or Git for Windows)
set windows-shell := ["sh", "-cu"]

# list recipes
default:
    @just --list

# optimized build -> dist/lopan-code, dist/lopan-ts, dist/lang
build: (plugins "-O2 -g") (code "-O2 -g")

# portable optimized build (what `nix build` uses)
dist: (plugins "-O2") (code "-O2")

# -O0 + AddressSanitizer/UBSan, for chasing bugs
debug: (plugins "-g -O0 -Wno-cpp " + san) (code "-g -O0 -Wno-cpp " + san)

# the program that reads a folder of code -> dist/lopan-code
code flags="-O2 -g":
    mkdir -p "{{out}}"
    {{cc}} {{warn}} {{flags}} {{common}} {{code}} src/main.c {{libs}} -o "{{out}}"/lopan-code{{exe}}

# the tree-sitter frontend -> dist/lopan-ts
plugins flags="-O2 -g": lang
    {{cc}} {{warn}} {{flags}} {{ts}} $({{pkgconf}} --cflags --libs tree-sitter) {{dl}} {{oslibs}} -o "{{out}}"/lopan-ts{{exe}}

# tree-sitter grammars -> dist/lang/*.so. In the dev shell they are in $LOPAN_GRAMMARS; outside it nix builds them, and
# without nix they are built from their sources (tools/grammars.sh: git and a C compiler)
grammars:
    #!/bin/sh
    set -eu
    mkdir -p "{{out}}"/lang
    g=${LOPAN_GRAMMARS:-}
    if [ -z "$g" ] && command -v nix >/dev/null 2>&1; then g=$(nix build .#grammars --no-link --print-out-paths); fi
    if [ -z "$g" ]; then CC={{cc}} OUT="{{out}}"/lang sh tools/grammars.sh; exit 0; fi
    for so in "$g"/*.so; do ln -sf "$so" "{{out}}"/lang/; done

# the language directory: queries, the frontends table and the layers next to the grammars
lang: grammars
    cp lang/*.scm lang/frontends lang/layers "{{out}}"/lang/

# the unit tests (tests/unit.c), with the sanitizers
unit:
    mkdir -p dist
    {{cc}} {{warn}} -Isrc -g -O1 {{san}} {{common}} {{code}} tests/unit.c {{libs}} -o dist/unit{{exe}}
    ./dist/unit

# the types in src/*.cbelt, checked against the code
types:
    sh tests/types.sh -I{{shared}}/src

# the types and the unit tests, then end to end and the properties on the sanitizer build (lopan-ts fuzzed with
# AddressSanitizer on), then end to end on the optimized one, on a disk like a Mac's where there can be one, then all it says
# against what it was (tests/golden.sh)
test: types unit debug
    sh tests/run.sh dist/lopan-code
    just props-run "-g -O1 {{san}}"
    just build
    sh {{shared}}/tests/mac/disk.sh sh tests/run.sh dist/lopan-code
    sh tests/golden.sh dist/lopan-code

# properties checked on many random inputs (tests/props.c); a failure says how to replay it.
# PROP_SCALE=20 just props: a deeper search, as CI does weekly
props: build (props-run "-O1 -g")

# the properties built with these flags, against the lopan-ts already in dist/
props-run flags:
    {{cc}} {{warn}} -Isrc -I{{shared}}/tests {{flags}} {{common}} {{code}} tests/props.c {{libs}} -o dist/props{{exe}}
    ./dist/props

# does it compile and link for macOS? On Linux, with nix; no Mac and nothing of Apple's (tests/mac-build.sh)
mac-check:
    nix build .#mac-check --no-link -L

# the C code formatted as .clang-format says (directories with DisableFormat are left alone)
fmt:
    git ls-files '*.c' '*.h' | xargs clang-format -i

# what CI checks: nothing that fmt would change
fmt-check:
    git ls-files '*.c' '*.h' | xargs clang-format --dry-run -Werror

# after a change meant to change what lopan-code says: the golden files written again (read the diff first)
golden: build
    sh tests/golden.sh dist/lopan-code update

clean:
    rm -rf dist compile_commands.json
