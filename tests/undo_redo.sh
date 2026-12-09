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

# One idle session keeps the tmux server up: starting a server costs seconds on
# a loaded machine, and every fixture would pay that again.
$Q new-session -d -s keep 'sleep 100000' 2>/dev/null

# Kill first: qi saves a modified buffer when its pane goes, and that write
# would land on the file written next.  The session disappears before that save
# has finished, so wait for the editor's own process too: a save that renames a
# finished file into place leaves a window where the session is gone and the
# write is not.
stop() {
    _pid=$($Q list-panes -t t -F '#{pane_pid}' 2>/dev/null)
    $Q kill-session -t t 2>/dev/null
    i=0
    while $Q has-session -t t 2>/dev/null && [ "$i" -lt 40 ]; do
        sleep 0.025; i=$((i + 1))
    done
    # The pane's own process, not every editor on the machine: a leftover
    # editor from another run has the same name and would never go away.
    i=0
    if [ -n "${_pid:-}" ]; then
        while kill -0 "$_pid" 2>/dev/null && [ "$i" -lt 80 ]; do
            sleep 0.025; i=$((i + 1))
        done
    fi
}

# Row 3 is the first buffer line, "<gutter><text><padding><right border>", and
# test content never contains a run of two spaces, so the first such run ends
# the text.  launch() below reads it too.
text_line() { $Q capture-pane -p -t t | sed -n '3p' | sed 's/^[^a-zA-Z]*//; s/  .*$//'; }

# Wait up to $2 seconds (default 5) for the screen to show $1.
shows() {
    i=0
    while [ "$i" -lt $(( ${2:-5} * 40 )) ]; do
        $Q capture-pane -p -t t | grep -qF -- "$1" && return 0
        sleep 0.025
        i=$((i + 1))
    done
    return 1
}

# Launch on buf.txt and wait until its first line, $1, is drawn: that happens
# once the file is loaded, so it says the editor is ready for keys.  A fixed
# delay is a guess that a 34 MB fixture loses under load and that an idle
# machine pays for nothing; $2 is the limit in seconds (default 60).
launch() {
    $Q new-session -d -s t -x 100 -y 29 \
        "cd $TMP && TERM=xterm-256color $QI buf.txt" \
        || guard "could not start a session named t (one is still running)"
    i=0
    while [ "$i" -lt $(( ${2:-60} * 10 )) ]; do
        $Q has-session -t t 2>/dev/null || guard "could not start $QI"
        [ "$(text_line)" = "$1" ] && return 0
        sleep 0.1
        i=$((i + 1))
    done
    guard "the editor was still not showing '$1' after ${2:-60}s"
}

# Start on a fresh buffer holding one line, $1.
start() { stop; printf '%s\n' "$1" > "$TMP/buf.txt"; launch "$1"; }

# Start on a large file of $1 lines.  A snapshot costs the whole buffer, so a
# handful of undo steps reaches the budget.
start_big() {
    stop
    awk -v n="$1" 'BEGIN { print "MARKER"; for (i = 1; i < n; i++) printf "%0999d\n", i }' > "$TMP/buf.txt"
    launch MARKER
}

# Keys are spaced well past the paste-batch window, so each one is its own undo
# record; text() does the same, one character at a time.
key()  { $Q send-keys -t t -H "$1"; sleep 0.3; }
text() { for c in $(printf '%s' "$1" | sed 's/./& /g'); do $Q send-keys -t t -l "$c"; sleep 0.3; done; }
CTRL_E=05 CTRL_U=15 CTRL_Y=19

status_line() { $Q capture-pane -p -t t | grep -oE 'Nothing to (redo|undo)!' | head -1; }

# The whole status row, for messages that say more than "Nothing to redo!".
status_says() { # name, needle
    if $Q capture-pane -p -t t | tail -1 | grep -qF -- "$2"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       wanted: %s\n       status: %s\n' "$1" "$2" \
            "$($Q capture-pane -p -t t | tail -1)"
        fails=$((fails + 1))
    fi
}

file_lines() { $Q capture-pane -p -t t | sed -n '1p' | sed 's/[^0-9]//g'; }

# Wait for the header's line count to be $2 ("=") or to be something else
# ("!"), for up to $3 seconds (default 10).  Deleting 6000 lines of a 34 MB
# buffer and undoing it again are cheap, but the redraw behind them is not
# instant on a loaded machine, and a fixed sleep reads the old count.
wait_count() { # $1 = "=" or "!", $2 = count, $3 = limit in seconds
    i=0
    while [ "$i" -lt $(( ${3:-10} * 20 )) ]; do
        if [ "$1" = "=" ]; then
            [ "$(file_lines)" = "$2" ] && return 0
        else
            n=$(file_lines)   # a blank capture is a redraw, not a new count
            [ -n "$n" ] && [ "$n" != "$2" ] && return 0
        fi
        sleep 0.05
        i=$((i + 1))
    done
    return 1
}
leading_a() { text_line | grep -o '^a*' | tr -d '\n' | wc -c | tr -d ' '; }

# Wait until the visible line reads $1, for up to $2 seconds (default 10): the
# redraw behind a key is not instant on a loaded machine, and a fixed read
# catches the line from before it.
text_is() {
    i=0
    while [ "$i" -lt $(( ${2:-10} * 40 )) ]; do
        [ "$(text_line)" = "$1" ] && return 0
        sleep 0.025
        i=$((i + 1))
    done
    return 1
}

# check(), for a line that has to arrive rather than already be there.
text_check() { # name, expected
    if text_is "$2"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       expected: %s\n       actual:   %s\n' "$1" "$2" "$(text_line)"
        fails=$((fails + 1))
    fi
}
pane_rss() { ps -o rss= -p "$($Q list-panes -t t -F '#{pane_pid}')" | tr -d ' '; }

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
text_check "undo after redo restores the replaced state" "oneab"
text X                 # oneabX, a new edit
key $CTRL_Y            # must be refused, not replay a pre-edit snapshot
check "redo refused after a new edit" "Nothing to redo!" "$(status_line)"
text_check "new edit kept its text" "oneabX"

# ---- 2. multi-step history still walks both ways ------------------------
start one
key $CTRL_E
text abc               # oneabc
key $CTRL_U; key $CTRL_U; key $CTRL_U
text_check "repeated undo walks back" "one"
key $CTRL_Y; key $CTRL_Y; key $CTRL_Y
text_check "repeated redo walks forward" "oneabc"

# ---- 3. the byte budget drops far history on a large buffer ------------
# Five character edits are cheap, so all five must still undo; it is the far
# redo states (whole-buffer snapshots) that go, so redo cannot reach all five.
start_big 8000                         # ~8 MB, so ~4 snapshots fill 32 MB
text aaaaa                             # aaaaaMARKER
key $CTRL_U; key $CTRL_U; key $CTRL_U; key $CTRL_U; key $CTRL_U
text_check "large buffer: every edit still undoes" "MARKER"
key $CTRL_Y; key $CTRL_Y; key $CTRL_Y; key $CTRL_Y; key $CTRL_Y; key $CTRL_Y
n=0; i=0
while [ "$i" -lt 400 ]; do
    n=$(leading_a)
    [ "$n" -ge 1 ] && [ "$n" -le 4 ] && break
    sleep 0.025; i=$((i + 1))
done
if [ "$n" -ge 1 ] && [ "$n" -le 4 ]; then
    printf 'ok   large buffer: redo stops at the byte budget (%s of 5 restored)\n' "$n"
else
    printf 'FAIL large buffer: redo stops at the byte budget (%s of 5 restored)\n' "$n"
    fails=$((fails + 1))
fi

# ---- 4. a buffer larger than the whole budget ---------------------------
# No snapshot can be kept, so none is built: undo still applies (deltas are
# cheap) and redo says so, rather than paying for a copy it would throw away.
start_big 36000                        # ~36 MB, past the 32 MB budget
before=$(pane_rss)
text aa                                # aaMARKER
key $CTRL_U
text_check "over budget: the undo still applies" "aMARKER"
key $CTRL_Y
status_says "over budget: redo names the budget it cannot keep" \
    "Nothing to redo: this buffer is over the 32 MB budget."
text_check "over budget: redo leaves the line alone" "aMARKER"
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
start_big 34000                        # ~34 MB
full=$(file_lines)
key 04                                 # Ctrl+D asks for a range
$Q send-keys -t t -l "2-6000"
shows "2-6000" || guard "the range prompt never showed the range"
key 0d                                 # Enter
wait_count "!" "$full"                 # the new count is drawn
shrunk=$(file_lines)
if [ "$shrunk" -lt "$full" ]; then
    printf 'ok   over budget: a bulk delete shrinks the buffer (%s -> %s lines)\n' "$full" "$shrunk"
else
    printf 'FAIL over budget: a bulk delete shrinks the buffer (%s -> %s lines)\n' "$full" "$shrunk"
    fails=$((fails + 1))
fi
key $CTRL_U
wait_count "=" "$full"
check "over budget: the bulk undo restores the buffer" "$full" "$(file_lines)"
key $CTRL_Y
status_says "over budget: no redo state survived the bulk undo" \
    "Nothing to redo: this buffer is over the 32 MB budget."
key $CTRL_U
check "over budget: the history is spent" "Nothing to undo!" "$(status_line)"

# ---- 6. the budget says so when it drops history ------------------------
# ~6 MB holds about five snapshots under the 32 MB budget, so the sixth undo
# has to drop the oldest one.  The note is drawn on the frame that undo
# produces and is gone again with the next key, so the check waits for that
# frame instead of sleeping and hoping it was quick enough.  More undos are
# asked for than the drop needs: a keystroke lost on a loaded machine costs
# history, not the check.
start_big 6000                         # ~6 MB
text aaaaaaaa                          # eight edits to undo
seen=0
i=0
while [ "$i" -lt 12 ]; do
    before=$($Q capture-pane -p -t t)
    $Q send-keys -t t -H "$CTRL_U"
    j=0; now=$before
    while [ "$j" -lt 150 ]; do          # up to 3 s for the undo to draw
        now=$($Q capture-pane -p -t t)
        [ "$now" != "$before" ] && break
        sleep 0.02
        j=$((j + 1))
    done
    case "$now" in
        *"32 MB budget"*) seen=$((seen + 1)) ;;
    esac
    i=$((i + 1))
done
check "the trim is said once, when the budget drops history" 1 "$seen"

if [ "$fails" -ne 0 ]; then
    echo "check: $fails failure(s)" >&2
    exit 1
fi
echo "check: all undo/redo checks passed"
