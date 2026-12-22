#!/bin/bash
# DiskWranglerCore - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
# lint.sh [<source dir>] [<build dir>]: the code checks, for this repository or a program that has it as core/.
#   1. everything compiles with the stricter compiler warnings, and none is given;
#   2. clazy (level 1) has nothing to say. A hint that doesn't fit is silenced on its line, with the reason;
#   3. functions over 100 lines in the program's code are listed (clang-tidy). Only a warning for now: it becomes a
#      failure when none is left. One that is still a single thing says why in its comment, and is marked NOLINT.
# A program's own files only: core/ is checked in its own repository, tests/ here only (the programs' CMake builds
# leave theirs out). Needs cmake, g++, clazy, clang-tidy and Qt 6's development files. Exits 1 if 1 or 2 fails.
set -u
src=$(cd "${1:-.}" && pwd); build=${2:-$src/build/lint}
mkdir -p "$build"
jobs=$(nproc)
strict="-Wall -Wextra -Wpedantic -Wshadow=local -Wnon-virtual-dtor -Woverloaded-virtual -Wextra-semi -Wimplicit-fallthrough=5
        -Wduplicated-cond -Wlogical-op -Wredundant-decls -Wcast-qual"
fail=0

echo "== compiler warnings"
cmake -S "$src" -B "$build" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DCMAKE_CXX_FLAGS="$(echo $strict) -Werror" > "$build.cmake.log" 2>&1 || { cat "$build.cmake.log"; exit 1; }
cmake --build "$build" -j"$jobs" -- -k > "$build.make.log" 2>&1 || { grep -E 'error|warning' "$build.make.log"; fail=1; }

# the repository's own source files that the build compiles
files=$(python3 - "$src" "$build" <<'PY'
import json, os, sys
src, build = (os.path.realpath(p) for p in sys.argv[1:])
own = {os.path.realpath(e['file']) for e in json.load(open(build + '/compile_commands.json'))}
print('\n'.join(sorted(f for f in own if f.startswith(tuple(src + d for d in ('/src/', '/diskwrangler/', '/tests/'))))))
PY
)
[ -n "$files" ] || { echo "no source files found"; exit 1; }
headers="$src/(src|diskwrangler|tests)/.*"
# (the compiler's own flags are g++'s: clang doesn't know them all)
clang=(--extra-arg=-Wno-unknown-warning-option --extra-arg=-Wno-error)

echo "== clazy, $(echo "$files" | wc -l) files"
hints=$(echo "$files" | xargs -P "$jobs" -I{} clazy-standalone -checks=level1 -header-filter="$headers" "${clang[@]}" -p "$build" {} 2>&1 |
        grep -E '(warning|error): ' | sort -u)
[ -z "$hints" ] || { echo "$hints"; fail=1; }

echo "== functions over 100 lines"
size='{CheckOptions: {readability-function-size.LineThreshold: 100, readability-function-size.StatementThreshold: none}}'
long=$(echo "$files" | grep -v "^$src/tests/" |
       xargs -P "$jobs" -I{} clang-tidy --quiet -checks='-*,readability-function-size' -config="$size" "${clang[@]}" -p "$build" {} 2>/dev/null |
       grep 'readability-function-size' | sed -E "s|^$src/||; s|^([^:]+):([0-9]+):[0-9]+: warning: function '([^']+)'.*|\1:\2: \3|" | sort -u)
if [ -n "$long" ]; then
    echo "$long"
    [ -z "${GITHUB_ACTIONS:-}" ] || echo "::warning::$(echo "$long" | wc -l) functions over 100 lines (listed in the log)"
fi

[ $fail = 0 ] && echo "lint: no warnings" || echo "lint: FAILED"
exit $fail
