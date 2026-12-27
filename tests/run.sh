#!/bin/sh
# Headless tests. Each one includes ../src/main.cpp directly so it exercises
# the real engine code rather than a copy, and renames main to avoid a clash
# with its own entry point.
#
# These need X11 and Vulkan at link time but never open a window.

# Deliberately NOT `set -e`. The runner records failures in $status and reports
# them all at the end, so a failing suite must not abort the run. `set -e` only
# worked while the first suite happened to pass, which is exactly the kind of
# assumption that hides a failure rather than reporting it.
set -u

cd "$(dirname "$0")"
SRC=../src
OUT=${TMPDIR:-/tmp}/engine-tests
mkdir -p "$OUT"

status=0

# Modules the engine now shares with its tests. main.cpp is included directly
# by each test, so these are the separately compiled files it calls into.
MODULES="$SRC/objects.c $SRC/place_build.c $SRC/panel.c $SRC/texture.c"

# Tests that only need the loader, the library and the panel, with no X11 or
# Vulkan at all. They link in a fraction of a second instead of a couple.
for t in texture_io objects panel; do
    if g++ -Wall -O1 -I"$SRC" -o "$OUT/$t" "$t.c" \
        "$SRC/texture.c" "$SRC/objects.c" "$SRC/panel.c" -lm 2>"$OUT/$t.build"; then
        printf '\n=== %s ===\n' "$t"
        if "$OUT/$t"; then :; else status=1; fi
    else
        printf '\n=== %s: BUILD FAILED ===\n' "$t"
        cat "$OUT/$t.build"
        status=1
    fi
done

# Tests that include main.cpp and therefore need the full link.
for t in controls marker mouse_look audio equal_space culling run_speed key_release panel_wiring renderer_match; do
    if g++ -Wall -O1 -I"$SRC" -o "$OUT/$t" "$t.c" $MODULES \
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