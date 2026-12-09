#!/bin/sh
# Compile-only check of every source with a second compiler (clang, through zig).
# It targets Windows (x86_64-windows-gnu) and builds nothing you can run: it asks
# whether the code is C11 or only what MSVC accepts. Run it from any host that has
# zig on the PATH. MSVC remains the compiler berth is built and tested with.
#
#   tools/zigcheck.sh            errors only; exit status 1 if any file has one
#   tools/zigcheck.sh -v         also show the compiler's warnings
set -u
cd "$(dirname "$0")/.."
tmp=$(mktemp -d) || exit 2
trap 'rm -rf "$tmp"' EXIT
# the shader headers build.bat makes with fxc: only their names matter to the compiler
printf 'static const unsigned char cell_vs[] = {0};\n' > "$tmp/cell_vs.h"
printf 'static const unsigned char cell_ps[] = {0};\n' > "$tmp/cell_ps.h"
show_warnings=0; [ "${1:-}" = "-v" ] && show_warnings=1
bad=0; n=0
for f in src/*.c tests/test_link.c; do
  n=$((n + 1))
  out=$(zig cc -target x86_64-windows-gnu -std=c11 -Wall -Wextra -Wno-macro-redefined -c \
        -o "$tmp/$(basename "$f" .c).obj" -DUNICODE -D_UNICODE -D_CRT_SECURE_NO_WARNINGS \
        -DBERTH_TESTING -Ivendor/ghostty-vt/include -I"$tmp" "$f" 2>&1 | grep -v "argument unused")
  if echo "$out" | grep -q "error"; then bad=$((bad + 1)); echo "ERROR in $f"; echo "$out" | grep -A3 "error" | head -8
  elif [ $show_warnings = 1 ] && [ -n "$out" ]; then echo "$out"; fi
done
echo "$n files, $bad with errors"
[ "$bad" = 0 ]
