#!/bin/sh
# Regression checks for qi's undo/redo history.
#
# Usage: tests/undo_redo.sh [path-to-qi]     (default: ./qi)
#
# The editor is driven through a real terminal and the checks assert on the
# text left in the buffer, because these bugs all fail silently: the buffer
# changes, just to the wrong content. Only single-byte keys are used (Ctrl+E
# rather than the End sequence), so the checks do not depend on how a terminal
# encodes cursor keys.

set -u

QI=${1:-./qi}
TMP=$(mktemp -d) || exit 1
Q="tmux -L qi-undo-$$"

# The editor runs from inside $TMP, so the binary needs an absolute path.
QI=$(cd "$(dirname "$QI")" 2>/dev/null && pwd)/$(basename "$QI")

cleanup() { $Q kill-server 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT INT TERM
guard() { echo "check: $1" >&2; exit 1; }

command -v tmux >/dev/null 2>&1 || guard "tmux is required for these tests"
[ -x "$QI" ] || guard "no executable at '$QI' (run make first)"

fails=0

# Start a fresh buffer holding one line, $1.
start() {
    # Kill first: qi saves a modified buffer when the terminal goes away, and
    # that write would land on the file written below.
    $Q kill-server 2>/dev/null
    sleep 0.3
    printf '%s\n' "$1" > "$TMP/buf.txt"
    $Q new-session -d -s t -x 100 -y 29 \
        "cd $TMP && TERM=xterm-256color $QI buf.txt"
    sleep 1.2
    $Q has-session -t t 2>/dev/null || guard "could not start $QI"
}

# Keys are spaced well past the paste-batch window, so each one is its own undo
# record; text() does the same, one character at a time.
key()  { $Q send-keys -t t -H "$1"; sleep 0.3; }
text() { for c in $(printf '%s' "$1" | sed 's/./& /g'); do $Q send-keys -t t -l "$c"; sleep 0.3; done; }
CTRL_E=05 CTRL_U=15 CTRL_Y=19

# A pane line is "<gutter><text><padding><right border>", and test content never
# contains a run of two spaces, so the first such run ends the text.
buffer_line() { $Q capture-pane -p -t t | grep -m1 'one' | sed 's/^[^a-zA-Z]*//; s/  .*$//'; }
status_line() { $Q capture-pane -p -t t | grep -om1 'Nothing to redo!'; }

check() { # name, expected, actual
    if [ "$2" = "$3" ]; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       expected: %s\n       actual:   %s\n' "$1" "$2" "$3"
        fails=$((fails + 1))
    fi
}

# ---- 1. undo after a redo, then a new edit must invalidate the redo ------
start one
key $CTRL_E            # end of line
text abc               # oneabc
key $CTRL_U            # undo -> oneab
key $CTRL_Y            # redo -> oneabc
key $CTRL_U            # undo -> oneab, not a mangled line
check "undo after redo restores the replaced state" "oneab" "$(buffer_line)"
text X                 # oneabX, a new edit
key $CTRL_Y            # must be refused, not replay a pre-edit snapshot
check "redo refused after a new edit" "Nothing to redo!" "$(status_line)"
check "new edit kept its text" "oneabX" "$(buffer_line)"

# ---- 2. multi-step history still walks both ways ------------------------
start one
key $CTRL_E
text abc               # oneabc
key $CTRL_U; key $CTRL_U; key $CTRL_U
check "repeated undo walks back" "one" "$(buffer_line)"
key $CTRL_Y; key $CTRL_Y; key $CTRL_Y
check "repeated redo walks forward" "oneabc" "$(buffer_line)"

if [ "$fails" -ne 0 ]; then
    echo "check: $fails failure(s)" >&2
    exit 1
fi
echo "check: all undo/redo checks passed"
