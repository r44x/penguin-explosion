#!/bin/bash
# The Linux code paths, checked on Windows without WSL: run from an MSYS2 shell with MSYS2's own
# POSIX GCC (pacman -S gcc), which doesn't define _WIN32. It
#   1. compiles every source and test with the Linux build's flags and defines (warnings are errors),
#   2. builds pen_core and the tests that need no window or TinyCC, and runs them.
# Not covered: SDL (the window, sound, input), the recompiler test (MSYS2 can't load Linux .so
# files) and running the whole program. Usage: bash program/scripts/posix_check.sh [build folder]
set -u
P=$(cd "$(dirname "$0")/.." && pwd)
R=$(cd "$P/.." && pwd)
B=${1:-$P/build/posix-check}
case "$(gcc -dumpmachine 2>/dev/null)" in
    *-msys|*-cygwin|*-linux-gnu) ;;
    *) echo "needs a POSIX gcc (MSYS2: pacman -S gcc, then run this from an MSYS2 shell)"; exit 2 ;;
esac
VERSION=$(sed -n 's/^project(PenguinExplosion VERSION \([0-9.]*\).*/\1/p' "$P/CMakeLists.txt")
FLAGS="-std=c11 -O2 -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wno-unused-parameter -Wno-format-truncation -ffp-contract=off -Werror"
DEFS="-D_FILE_OFFSET_BITS=64 -D_POSIX_C_SOURCE=200809L -DPEN_VERSION_STRING=\"$VERSION\""
INC="-I$P/src -I$R/libs -I$R/libs/SDL/include"
mkdir -p "$B/obj"
bad=0

echo "== compiling every source as POSIX code"
n=0
for f in $(cd "$P" && find src tests -name '*.c' | sort); do
    n=$((n + 1))
    if ! out=$(gcc $FLAGS $DEFS $INC -c "$P/$f" -o "$B/obj/check.o" 2>&1) || [ -n "$out" ]; then
        echo "$out"
        bad=$((bad + 1))
    fi
done
echo "$n files, $bad with problems"

echo "== pen_core and the tests without a window"
objs=""
for f in $(sed -n '/^add_library(pen_core STATIC/,/^)/p' "$P/CMakeLists.txt" | grep "src/" | tr -d ' \r'); do
    o="$B/obj/$(echo "$f" | tr '/' '_').o"
    gcc $FLAGS $DEFS $INC -c "$P/$f" -o "$o" || { echo "compile failed: $f"; exit 1; }
    objs="$objs $o"
done
ar rcs "$B/libpen_core.a" $objs
cd "$B"
for t in crypto formats cpu glsl zstd jpeg inflate versions; do
    if gcc $FLAGS $DEFS $INC "$P/tests/test_$t.c" -L"$B" -lpen_core -lm -lpthread -o "test_$t" && "./test_$t" > "$t.out" 2>&1; then
        echo "$t: ok"
    else
        echo "$t: FAILED"; tail -5 "$t.out" 2>/dev/null; bad=$((bad + 1))
    fi
done
# the overlay: pen_ui, penguin-ovtool (checks and embeds overlay.json, checks the manifest), then its test
ui=""
for f in $(sed -n '/^add_library(pen_ui STATIC/,/^)/p' "$P/CMakeLists.txt" | grep "src/" | tr -d ' '); do
    o="$B/obj/$(echo "$f" | tr '/' '_').o"
    gcc $FLAGS $DEFS $INC -c "$P/$f" -o "$o" || { echo "compile failed: $f"; exit 1; }
    ui="$ui $o"
done
if gcc $FLAGS $DEFS $INC "$P/src/tools/ovtool.c" $ui -L"$B" -lpen_core -lm -lpthread -o ovtool    && ./ovtool embed "$P/overlay.json" overlay_json.c pen_overlay_json > ovtool.out 2>&1    && ./ovtool manifest "$P/overlay.json" "$P/packaging/recomplauncher.json" --check >> ovtool.out 2>&1    && gcc $FLAGS $DEFS $INC "$P/tests/test_overlay.c" overlay_json.c "$P/src/launcher/settings.c" "$P/src/launcher/choice_page.c" $ui -L"$B" -lpen_core -lm -lpthread -o test_overlay    && ./test_overlay > overlay.out 2>&1; then
    echo "overlay: ok"
else
    echo "overlay: FAILED"; tail -5 ovtool.out overlay.out 2>/dev/null; bad=$((bad + 1))
fi
[ "$bad" -eq 0 ] && echo "POSIX check passed" || echo "POSIX check: $bad problem(s)"
exit $((bad > 0))
