#!/bin/sh
# Regression checks for qi's undo/redo history.
#
# Usage: tests/undo_redo.sh [path-to-qi]     (default: ./qi)
#
# Drives the editor through a real terminal (tmux) and asserts on the text it
# leaves behind, because the bugs these cases guard against are silent: the
# buffer changes, but to the wrong content.
#
#   1. A new edit must invalidate the redo history, else Ctrl+Y resurrects a
#      snapshot from before the edit and discards what was just typed.
#   2. Undo after a redo must step back to the state redo replaced, else it
#      pops an unrelated operation and removes the wrong character.
#   3. Repeated undo and repeated redo must still walk the history.
#
# Only single-byte keys are used (Ctrl+E for end of line rather than the End
# escape sequence), so the checks do not depend on how a terminal encodes
# cursor keys.

set -u

QI=${1:-./qi}
TMP=$(mktemp -d) || exit 1
Q="tmux -L qi-undo-$$"

# The editor runs from inside $TMP, so the binary needs an absolute path.
QI=$(cd "$(dirname "$QI")" 2>/dev/null && pwd)/$(basename "$QI")

if ! command -v tmux >/dev/null 2>&1; then
    echo "check: tmux is required for these tests" >&2
    rm -rf "$TMP"
    exit 1
fi
if [ ! -x "$QI" ]; then
    echo "check: no executable at '$QI' (run make first)" >&2
    rm -rf "$TMP"
    exit 1
fi

cleanup() { $Q kill-server 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT INT TERM

fails=0

# Start a fresh buffer holding one line, $1.
start() {
    # Kill first: qi saves a modified buffer when the terminal goes away, and
    # that write would land on the file written below.
    $Q kill-server 2>/dev/null
    sleep 0.3
    printf '%s\n' "$1" > "$TMP/buf.txt"
    $Q new-session -d -s t -x 100 -y 29 \
        "cd $TMP && TERM=xterm-256color $QI buf.txt" || exit 1
    sleep 1.2
    $Q has-session -t t 2>/dev/null || { echo "check: could not start $QI" >&2; exit 1; }
}

# Ctrl+E, Ctrl+U, Ctrl+Y.  Keys are spaced so each one is its own undo record
# rather than part of a paste batch.
key()  { $Q send-keys -t t -H "$1"; sleep 0.3; }
CTRL_E=05
CTRL_U=15
CTRL_Y=19

# One character at a time, same reason.
text() { for c in $(printf '%s' "$1" | sed 's/./& /g'); do $Q send-keys -t t -l "$c"; sleep 0.3; done; }

# The pane line is "<gutter><text><padding><right border>"; keep just the text.
# Test content never contains runs of spaces, so the first run ends it.
buffer_line() { $Q capture-pane -p -t t | grep -m1 'one' | sed 's/^[^a-zA-Z]*//; s/  .*$//'; }
status_line() { $Q capture-pane -p -t t | grep -o 'Nothing to redo!' | head -1; }

check() { # name, expected, actual
    if [ "$2" = "$3" ]; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       expected: %s\n       actual:   %s\n' "$1" "$2" "$3"
        fails=$((fails + 1))
    fi
}

# ---- 1. a new edit invalidates the redo history -------------------------
start one
key $CTRL_E            # end of line
text abc               # oneabc
key $CTRL_U            # undo  -> oneab
key $CTRL_Y            # redo  -> oneabc
key $CTRL_U            # undo  -> oneab
text X                 # oneabX, a new edit
key $CTRL_Y            # redo must now be refused
check "redo refused after a new edit" "Nothing to redo!" "$(status_line)"
check "new edit kept its text" "oneabX" "$(buffer_line)"

# ---- 2. undo after a redo steps back to the replaced state --------------
start one
key $CTRL_E
text abc               # oneabc
key $CTRL_U            # undo -> oneab
key $CTRL_Y            # redo -> oneabc
key $CTRL_U            # undo -> oneab, not a mangled line
check "undo after redo restores the replaced state" "oneab" "$(buffer_line)"

# ---- 3. redo still replays multiple steps -------------------------------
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
