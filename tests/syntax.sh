#!/bin/sh
# Checks for syntax highlighting: which languages are detected, and which
# parts of a line are coloured.
#
# Usage: tests/syntax.sh
#
# The engine is compiled on its own with tests/syntax_check.c, so these checks
# need no terminal and no editor: each one names a file, a line and the span it
# expects, and the compiler proves the spans the editor would draw.

set -u

cd "$(dirname "$0")/.." || exit 1

CC=${CC:-cc}
TMP=$(mktemp -d) || exit 1

cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT INT TERM

"$CC" -Wall -Wextra -I. -o "$TMP/syntax_check" tests/syntax_check.c syntax.c || exit 1
"$TMP/syntax_check" || exit 1

echo "check: all syntax checks passed"
