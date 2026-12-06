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

# Kill first: qi saves a modified buffer when the terminal goes away, and that
# write would land on the file written next.
stop() { $Q kill-server 2>/dev/null; sleep 0.3; }

launch() { # $1 = seconds to let the editor draw
    $Q new-session -d -s t -x 100 -y 29 \
        "cd $TMP && TERM=xterm-256color $QI buf.txt"
    sleep "$1"
    $Q has-session -t t 2>/dev/null || guard "could not start $QI"
}

# Start on a fresh buffer holding one line, $1.
start() { stop; printf '%s\n' "$1" > "$TMP/buf.txt"; launch 1.2; }

# Start on a large file of $1 lines, settling for $2 seconds (default 2).  A
# snapshot costs the whole buffer, so a handful of undo steps reaches the budget.
start_big() {
    stop
    awk -v n="$1" 'BEGIN { print "MARKER"; for (i = 1; i < n; i++) printf "%0999d\n", i }' > "$TMP/buf.txt"
    launch "${2:-2}"
}

# Keys are spaced well past the paste-batch window, so each one is its own undo
# record; text() does the same, one character at a time.
key()  { $Q send-keys -t t -H "$1"; sleep 0.3; }
text() { for c in $(printf '%s' "$1" | sed 's/./& /g'); do $Q send-keys -t t -l "$c"; sleep 0.3; done; }
CTRL_E=05 CTRL_U=15 CTRL_Y=19

# Row 3 is the first buffer line, "<gutter><text><padding><right border>", and
# test content never contains a run of two spaces, so the first such run ends
# the text.
text_line() { $Q capture-pane -p -t t | sed -n '3p' | sed 's/^[^a-zA-Z]*//; s/  .*$//'; }
status_line() { $Q capture-pane -p -t t | grep -oE 'Nothing to (redo|undo)!' | head -1; }
file_lines() { $Q capture-pane -p -t t | sed -n '1p' | sed 's/[^0-9]//g'; }
leading_a() { text_line | grep -o '^a*' | tr -d '\n' | wc -c | tr -d ' '; }
pane_rss() { ps -o rss= -p "$($Q list-panes -F '#{pane_pid}')" | tr -d ' '; }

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
check "undo after redo restores the replaced state" "oneab" "$(text_line)"
text X                 # oneabX, a new edit
key $CTRL_Y            # must be refused, not replay a pre-edit snapshot
check "redo refused after a new edit" "Nothing to redo!" "$(status_line)"
check "new edit kept its text" "oneabX" "$(text_line)"

# ---- 2. multi-step history still walks both ways ------------------------
start one
key $CTRL_E
text abc               # oneabc
key $CTRL_U; key $CTRL_U; key $CTRL_U
check "repeated undo walks back" "one" "$(text_line)"
key $CTRL_Y; key $CTRL_Y; key $CTRL_Y
check "repeated redo walks forward" "oneabc" "$(text_line)"

# ---- 3. the byte budget drops far history on a large buffer ------------
# Five character edits are cheap, so all five must still undo; it is the far
# redo states (whole-buffer snapshots) that go, so redo cannot reach all five.
start_big 8000                         # ~8 MB, so ~4 snapshots fill 32 MB
text aaaaa                             # aaaaaMARKER
key $CTRL_U; key $CTRL_U; key $CTRL_U; key $CTRL_U; key $CTRL_U
check "large buffer: every edit still undoes" "MARKER" "$(text_line)"
key $CTRL_Y; key $CTRL_Y; key $CTRL_Y; key $CTRL_Y; key $CTRL_Y; key $CTRL_Y
n=$(leading_a)
if [ "$n" -ge 1 ] && [ "$n" -le 4 ]; then
    printf 'ok   large buffer: redo stops at the byte budget (%s of 5 restored)\n' "$n"
else
    printf 'FAIL large buffer: redo stops at the byte budget (%s of 5 restored)\n' "$n"
    fails=$((fails + 1))
fi

# ---- 4. a buffer larger than the whole budget ---------------------------
# No snapshot can be kept, so none is built: undo still applies (deltas are
# cheap) and redo says so, rather than paying for a copy it would throw away.
start_big 36000 3                      # ~36 MB, past the 32 MB budget
before=$(pane_rss)
text aa                                # aaMARKER
key $CTRL_U
check "over budget: the undo still applies" "aMARKER" "$(text_line)"
key $CTRL_Y
check "over budget: redo is unavailable" "Nothing to redo!" "$(status_line)"
check "over budget: redo leaves the line alone" "aMARKER" "$(text_line)"
grew=$(( $(pane_rss) - before ))
if [ "$grew" -lt 20000 ]; then
    printf 'ok   over budget: no snapshot is built (RSS +%s KB)\n' "$grew"
else
    printf 'FAIL over budget: no snapshot is built (RSS +%s KB, wanted well under 20000)\n' "$grew"
    fails=$((fails + 1))
fi

# ---- 5. a bulk undo on a buffer already past the budget --------------
# Ctrl+D records the whole buffer, which here is larger than the budget, so the
# redo state for undoing it cannot be kept: the undo works, redo does not, and
# the history is then spent.  This is why a buffer cannot grow past the budget
# with redo history still pending.
start_big 34000 3                      # ~34 MB
full=$(file_lines)
key 04                                 # Ctrl+D asks for a range
$Q send-keys -t t -l "2-6000"; sleep 0.6
key 0d                                 # Enter
shrunk=$(file_lines)
if [ "$shrunk" -lt "$full" ]; then
    printf 'ok   over budget: a bulk delete shrinks the buffer (%s -> %s lines)\n' "$full" "$shrunk"
else
    printf 'FAIL over budget: a bulk delete shrinks the buffer (%s -> %s lines)\n' "$full" "$shrunk"
    fails=$((fails + 1))
fi
key $CTRL_U
check "over budget: the bulk undo restores the buffer" "$full" "$(file_lines)"
key $CTRL_Y
check "over budget: no redo state survived the bulk undo" "Nothing to redo!" "$(status_line)"
key $CTRL_U
check "over budget: the history is spent" "Nothing to undo!" "$(status_line)"

if [ "$fails" -ne 0 ]; then
    echo "check: $fails failure(s)" >&2
    exit 1
fi
echo "check: all undo/redo checks passed"
