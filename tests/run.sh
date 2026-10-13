#!/bin/sh
# Headless tests. Each one includes ../src/main.cpp directly so it exercises
# the real engine code rather than a copy, and renames main to avoid a clash
# with its own entry point.
#
# These need X11 and Vulkan at link time but never open a window.
set -e

cd "$(dirname "$0")"
SRC=../src
OUT=${TMPDIR:-/tmp}/engine-tests
mkdir -p "$OUT"

status=0
for t in controls marker mouse_look audio equal_space renderer_match; do
    if g++ -Wall -O1 -I"$SRC" -o "$OUT/$t" "$t.c" \
        -lX11 -lvulkan -lm -lasound 2>"$OUT/$t.build"; then
        printf '\n=== %s ===\n' "$t"
        if "$OUT/$t"; then :; else status=1; fi
    else
        printf '\n=== %s: BUILD FAILED ===\n' "$t"
        cat "$OUT/$t.build"
        status=1
    fi
done

printf '\n'
if [ "$status" -eq 0 ]; then
    printf 'ALL SUITES PASSED\n'
else
    printf 'FAILURES - see above\n'
fi
exit "$status"