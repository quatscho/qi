#!/bin/sh
# Regression checks for the search limits, wrapped-line motion and UTF-8
# editing added in 1.1.76-1.1.80.
#
# Usage: tests/regressions.sh [path-to-qi]     (default: ./qi)
#
# Each check drives the editor through a real terminal and asserts on what it
# printed (the status row) or on the file it saved, because these behaviours
# fail silently: the editor keeps working, it just gives the wrong answer.
# Cursor keys are sent as tmux key names, and the UTF-8 fixtures are compared
# byte for byte, so nothing here depends on the terminal or the locale.

set -u

QI=${1:-./qi}
TMP=$(mktemp -d) || exit 1
Q="tmux -L qi-regress-$$"

# The editor runs from inside $TMP, so the binary needs an absolute path.
QI=$(cd "$(dirname "$QI")" 2>/dev/null && pwd)/$(basename "$QI")

cleanup() { $Q kill-server 2>/dev/null; rm -rf "$TMP"; }
trap cleanup EXIT INT TERM
guard() { echo "check: $1" >&2; exit 1; }

command -v tmux >/dev/null 2>&1 || guard "tmux is required for these tests"
[ -x "$QI" ] || guard "no executable at '$QI' (run make first)"

fails=0
UTF8="LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8"

# One idle session keeps the tmux server up: starting a server costs seconds
# on a loaded machine, and killing it between checks would pay that again for
# every fixture. The editor's own session still ends, pane and all.
$Q new-session -d -s keep 'sleep 100000' 2>/dev/null

# ---- Waiting for the editor instead of guessing how long it takes --------
# Fixed sleeps made the suite slow when idle and wrong when loaded, so each
# step waits for what it is about to read: the screen to go quiet after a key,
# a row or the status line to say something, the file to be written. Every wait
# has a deadline, so a stuck editor fails its check instead of hanging.

# The screen as it stands. The cursor is not read separately: qi draws Ln: and
# Col: on the status row of every frame that moves it, so a cursor move always
# shows up here.
screen() { $Q capture-pane -p -t t 2>/dev/null; }
# The message row (the editor is 29 rows tall) and any other row, 1-based.
status() { screen | tail -1; }
row() { screen | sed -n "$1p"; }
cursor_row() { $Q display -p -t t '#{cursor_y}'; }
cursor_col() { $Q display -p -t t '#{cursor_x}'; }

# Wait up to $1 seconds (default 5) for a command to succeed.
await() {
    _limit=$(( ${1:-5} * 40 )); shift
    _i=0
    while [ "$_i" -lt "$_limit" ]; do
        "$@" && return 0
        sleep 0.025
        _i=$((_i + 1))
    done
    return 1
}

# Wait until the screen has held still for a few samples: the editor has
# finished drawing and is back at its read. Sampling is the delay, so a screen
# that is already at rest costs a few tens of milliseconds; the loop is bounded
# so a stuck editor fails the next check instead of hanging the suite.
settle() { # $1 = samples in a row that must match, $2 = limit in samples
    _need=${1:-3}; _limit=${2:-600}; _same=0; _i=0
    _prev=$(screen)
    while [ "$_i" -lt "$_limit" ]; do
        _now=$(screen)
        if [ "$_now" = "$_prev" ]; then
            _same=$((_same + 1))
            [ "$_same" -ge "$_need" ] && return 0
        else
            _same=0; _prev=$_now
        fi
        _i=$((_i + 1))
    done
    return 1
}

# Send keys, then wait for the editor to be quiet again. A key that changes the
# screen gets a short grace to do it, so a slow wake cannot pass for a key with
# nothing to show; a key that changes nothing is given the same grace and then
# taken at its word.
keys() {
    _before=$(screen)
    $Q send-keys -t t "$@"
    _i=0
    while [ "$_i" -lt 8 ] && [ "$(screen)" = "$_before" ]; do _i=$((_i + 1)); done
    settle 3 400
}
char() { keys -H "$1"; }                       # a control key by code
find_in() { char 06; keys -l "$1"; char 0d; }

# The editor has drawn: a fresh pane stays blank until qi's first frame.
drawn() { [ -n "$(status | tr -d ' ')" ]; }

# (fixtures below use 19 lines, so the gutter stays 2 digits wide)
launch() { # $1 = extra environment, $2 = flags for qi, $3 = TERM for the editor
    $Q new-session -d -s t -x 120 -y 29 \
        "cd $TMP && ${1:-} TERM=${3:-xterm-256color} $QI ${2:+$2 }buf.txt" \
        || guard "could not start a session named t (one is still running)"
    await 15 drawn || guard "could not start $QI"
    settle
}

# Fresh buffer from the shell command in $1, with $2 as extra environment.
start() { stop; sh -c "$1" > "$TMP/buf.txt"; launch "${2:-}" "" "${3:-}"; }

# Kill first: qi saves a modified buffer when its pane goes, and that write
# would land on the fixture written next. Wait for the session to go, then for
# the editor's own process: the pane disappears before its save has finished.
stop() {
    _pid=$($Q list-panes -t t -F '#{pane_pid}' 2>/dev/null)
    $Q kill-session -t t 2>/dev/null
    _i=0
    while $Q has-session -t t 2>/dev/null && [ "$_i" -lt 40 ]; do
        sleep 0.025; _i=$((_i + 1))
    done
    # The pane's own process, not every editor on the machine: a leftover
    # editor from another run has the same name and would never go away.
    _i=0
    if [ -n "${_pid:-}" ]; then
        while kill -0 "$_pid" 2>/dev/null && [ "$_i" -lt 80 ]; do
            sleep 0.025; _i=$((_i + 1))
        done
    fi
}

# The file's line $1, and the first line's length in bytes.
saved_n() { sed -n "$1p" "$TMP/buf.txt" 2>/dev/null | tr -d '\012'; }
saved_bytes() { sed -n "$1p" "$TMP/buf.txt" | tr -d '\012' | wc -c | tr -d ' '; }
saved_is() { [ "$(saved_n "$1")" = "$2" ]; }
saved_bytes_is() { [ "$(saved_bytes "$1")" = "$2" ]; }

# The editor's PID inside the pane: tmux may leave its shell in place, so fall
# back to the pane's own PID when the command was exec'd away.
editor_pid() {
    pp=$($Q list-panes -t t -F '#{pane_pid}')
    child=$(pgrep -P "$pp" 2>/dev/null | head -1)
    printf '%s\n' "${child:-$pp}"
}
# The editor leaves on its own, with no key to wake it.
gone() { ! $Q has-session -t t 2>/dev/null; }
exits() { # name
    if await 6 gone; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s (the editor is still running)\n' "$1"
        fails=$((fails + 1))
    fi
}

check() { # name, expected, actual
    if [ "$2" = "$3" ]; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       expected: %s\n       actual:   %s\n' "$1" "$2" "$3"
        fails=$((fails + 1))
    fi
}

# Status row contains $2, waiting up to 6 s for it to appear.
status_has() { status | grep -qF -- "$1"; }
status_lacks() { ! status | grep -qF -- "$1"; }
says() { # name, needle
    if await 6 status_has "$2"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       wanted: %s\n       status: %s\n' "$1" "$2" "$(status)"
        fails=$((fails + 1))
    fi
}
# The row stops saying $2, waiting up to 8 s for the message to expire.
says_not() { # name, needle
    if await 8 status_lacks "$2"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s (the row still says %s)\n' "$1" "$2"
        fails=$((fails + 1))
    fi
}

# The file as a save left it, waiting for the write to land if it has not.
# A check on the saved bytes alone passes without any save at all, so these
# read the file and not the buffer.
saved() { # name, expected, [line number]
    if await 5 saved_is "${3:-1}" "$2"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       expected: %s\n       actual:   %s\n' \
            "$1" "$2" "$(saved_n "${3:-1}")"
        fails=$((fails + 1))
    fi
}
saved_len() { # name, line number, byte count
    if await 5 saved_bytes_is "$2" "$3"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       expected: %s bytes\n       actual:   %s\n' \
            "$1" "$3" "$(saved_bytes "$2")"
        fails=$((fails + 1))
    fi
}
# Any other file a save wrote, and a count of matching lines in buf.txt.
wrote_q() { [ "$(sed -n "$2p" "$1" 2>/dev/null | tr -d '\012')" = "$3" ]; }
wrote() { # name, path, line number, expected
    if await 5 wrote_q "$2" "$3" "$4"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       expected in %s: %s\n       actual: %s\n' \
            "$1" "$2" "$4" "$(sed -n "$3p" "$2" 2>/dev/null)"
        fails=$((fails + 1))
    fi
}

stays_utf8() { # name, file
    if iconv -f UTF-8 -t UTF-8 < "$2" > /dev/null 2>&1; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s (the saved bytes are not valid UTF-8)\n' "$1"
        fails=$((fails + 1))
    fi
}

rows250='BEGIN { s = ""; for (i = 0; i < 250; i++) s = s "a"; print s; for (i = 2; i <= 19; i++) print "line " i }'
many600='BEGIN { for (i = 1; i <= 600; i++) print "hit " i }'
tail600='BEGIN { s = ""; for (i = 0; i < 600; i++) s = s "a"; print s "needle" }'

# ---- 1. Find stops at 500 matches and says so ---------------------------
start "awk '$many600'"
find_in hit 1.6
says "find reports the 500-match cap" "500+"
char 1b                                    # leave the match walk

# ---- 2. A match past byte 511 of a long line is found -------------------
start "awk '$tail600'"
find_in needle 1.0
says "a match past byte 511 is found" "Match 1 of 1"
char 1b                                    # leave the match walk

# ---- 3. Replace edits a long line whole, not just its first 511 bytes ---
start "awk 'BEGIN { s = \"\"; for (i = 0; i < 600; i++) s = s \"a\"; print \"needle \" s }'"
char 12                                    # Ctrl+R
keys -l "needle"; char 0d
keys -l "Z"; char 0d
keys -l "a"                                # replace all
says "replace reports the match" "Replaced 1 occurrence(s)."
char 13                                    # Ctrl+S
saved_len "and leaves the rest of the 600-byte line" 1 602

# ---- 4. Down walks the rows of a wrapped line before leaving it --------
start "awk '$rows250'"
keys Down
says "Down walks one row of the wrapped line" "Ln: 1"
keys Down
keys Down
says "the third Down reaches the next line" "Ln: 2"

# ---- 5. Backspace takes a whole character, not one of its bytes -------
# "漢字かな": two Rights and one Backspace must leave "漢かな".
start "printf '漢字かな\nnext\n'" "$UTF8"
keys -N 2 Right
keys BSpace
char 13                                    # Ctrl+S
saved "backspace removes the whole character" "漢かな"
stays_utf8 "the line after backspace is still valid UTF-8" "$TMP/buf.txt"

# ---- 6. Delete takes the character under the cursor ------------------
start "printf '漢字かな\nnext\n'" "$UTF8"
keys DC
char 13
saved "Delete removes the whole character" "字かな"

# ---- 7. Undo restores a multi-byte delete ----------------------------
start "printf '漢字かな\nnext\n'" "$UTF8"
keys -N 2 Right
keys BSpace
char 15                                    # Ctrl+U
char 13
saved "undo restores the deleted character" "漢字かな"

# A click is an SGR mouse report: button 0 pressed at column;row, then
# released. Both are 1-based, and the text area starts at row 3 of the screen.
click() { # $1 = 1-based screen row, $2 = 1-based column
    keys -l "$(printf '\033[<0;%d;%dM' "$2" "$1")"
    # ncurses folds a press and a release closer together than its mouse
    # interval into one "clicked" event, which qi does not act on; leave a gap
    # as wide as a hand leaves between them.
    sleep 0.2
    keys -l "$(printf '\033[<0;%d;%dm' "$2" "$1")"
}
screen_has() { screen | grep -c "$1" | tr -d ' '; }
row_has_q() { row "$1" | grep -q -- "$2"; }
row_has() { # name, screen row, needle (waits for the row to say it)
    if await 5 row_has_q "$2" "$3"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       wanted on row %s: %s\n       row: %s\n' "$1" "$2" "$3" \
            "$(row "$2")"
        fails=$((fails + 1))
    fi
}
row_lacks() { # name, screen row, needle (the action before it has settled)
    if row "$2" | grep -q -- "$3"; then
        printf 'FAIL %s (row %s still shows %s)\n' "$1" "$2" "$3"
        fails=$((fails + 1))
    else
        printf 'ok   %s\n' "$1"
    fi
}

# Alt+S is the escape sequence \033s, bound with define_key() at startup; the
# other Alt keys are the same shape, so alt f sends \033f.
alt_s() { keys -l "$(printf '\033s')"; }
alt() { keys -l "$(printf '\033%s' "$1")"; }

# Row 4 of the screen (0-based 3) is the row drawn for the second line when the
# first line exactly fills the text width. Clicking there must select line 2:
# the row count used to claim a continuation row that is never drawn.
exact_width='BEGIN { s = ""; for (i = 0; i < 114; i++) s = s "a"; print s; print "second line"; for (i = 3; i <= 19; i++) print "filler " i }'
start "awk '$exact_width'"
click 4 6
says "click on a line that exactly fills the width selects it" "Ln: 2 Col: 1 |"
check "the cursor is drawn on the clicked row" 3 "$(cursor_row)"

# The same click on a wrapped line lands on its second row, still line 1.
start "awk '$rows250'"
click 4 6
says "click on a continuation row stays on its line" "Ln: 1 Col: 1 |"
check "the cursor follows the clicked row" 3 "$(cursor_row)"

# ---- 9. The help window lists Tab path completion -------------------
start "printf 'x\n'"
char 1f                                    # Ctrl+? opens the help window
check "help window lists Tab completion" 1 "$(screen_has 'Complete paths in prompts')"
check "help window still shows the FILE section" 1 "$(screen_has 'Open file')"
# Inside tmux the shifted keys never arrive, so the SELECTION rows that need
# them say so instead of reading like every terminal sends them. The SEARCH
# section grew, so it takes two pages to reach that section.
keys NPage; keys NPage
check "help offers Alt+V, which needs no shifted key" 1 \
    "$(screen_has 'Select with the arrows')"
check "help does not promise Shift+arrows inside tmux" 1 \
    "$(screen_has 'Select (not in tmux)')"
check "help qualifies the shifted line-end keys" 1 \
    "$(screen_has 'Line start (not in tmux)')"

# ---- 10. Tab completes paths in the Open prompt ---------------------
# capture-pane drops the empty last row, so the prompt is row 28 and the
# candidate list row 27; row 1 is the title bar, which names the file opened.
stop
: > "$TMP/alpha.txt"; : > "$TMP/alphabet.txt"; : > "$TMP/beta.txt"
printf 'buffer\n' > "$TMP/buf.txt"
launch
char 0f                                     # Ctrl+O
keys -l "al"
char 09                                     # Tab
check "the candidate row lists both matches" "Tab: alpha.txt alphabet.txt" "$(row 27)"
says "Tab completes to the shared prefix" "cancel): alpha"
keys -l "b"
char 09
says "Tab completes a unique name in full" "cancel): alphabet.txt"
char 0d
row_has "the completed name opens that file" 1 "File: alphabet.txt"

# One ESC puts the candidate list away and leaves the prompt standing.
char 0f
keys -l "al"
char 09
char 1b                                     # ESC
row_lacks "the first ESC clears the candidate row" 27 "alpha.txt"
says "the first ESC keeps the prompt" "cancel): alpha"

# ---- 11. Tab completion and ~ in the Save As prompt ------------------
# HOME is pointed at the fixture directory, so "~/home.txt" must land there.
start "printf 'saved body\n'; : > \"$TMP/savename.txt\"" "HOME=$TMP"
alt_s
says "Alt+S opens the Save As prompt" "Save As:"
keys -l "save"
char 09
says "Tab completes the Save As name" "Save As: savename.txt"
char 0d
wrote "the buffer is written under the completed name" "$TMP/savename.txt" 1 "saved body"
alt_s
keys -l "~/home.txt"
char 0d
wrote "~ in Save As expands to HOME" "$TMP/home.txt" 1 "saved body"

# ---- 12. Find and replace take non-ASCII queries ---------------------
start "printf '漢字かな\nsecond 字 line\nthird 字 line\n'" "$UTF8"
char 06                                     # Ctrl+F
keys -l "字"
says "the Find prompt takes a multi-byte query" "Find: 字"
keys BSpace
check "prompt Backspace removes the whole character" "Find:" "$(row 28)"
keys -l "字"
char 0d
says "the query matches the non-ASCII text" "Match 1 of 3"
char 0d                                    # Enter: done with this find

char 12                                     # Ctrl+R
keys -l "字"
char 0d
keys -l "X"
char 0d
keys -l "a"                                # All
says "replace reports the non-ASCII matches" "Replaced 3 occurrence(s)"
char 13
saved "the first line holds the replacement" "漢Xかな"
stays_utf8 "the replaced file is still valid UTF-8" "$TMP/buf.txt"

# 日本語.txt and 日曜.txt agree on 日 and on the lead byte of the next
# character, so a byte-wise shared prefix stops mid-character.
stop
: > "$TMP/日本語.txt"; : > "$TMP/日曜.txt"; printf 'x\n' > "$TMP/buf.txt"
launch "$UTF8"
char 0f                                     # Ctrl+O
keys -l "日"
char 09
check "completion stops on a character boundary" \
    "Enter filename to open (ESC to cancel): 日" "$(row 28)"
row_has "the candidates are still listed" 27 "日本語.txt"

# ---- 13. The command window takes non-ASCII input too ----------------
start "printf 'x\n'" "$UTF8"
char 1c                                     # Ctrl+\ opens the command window
keys -l "字"
row_has "the command prompt takes a multi-byte character" 22 "> 字"
keys BSpace
row_lacks "its Backspace removes the whole character" 22 "字"
# A lead byte, one good continuation and then ASCII: the old reader stored the
# first two bytes before noticing, leaving half a character in the buffer.  The
# row looks the same either way (the stray byte draws nothing), but the cursor
# sits one cell further along when a byte was kept, so both are compared.
clear="$($Q display -p -t t '#{cursor_x}') $(row 22)"
keys -H e6 97 41
check "a broken sequence leaves the command prompt alone" "$clear" \
    "$($Q display -p -t t '#{cursor_x}') $(row 22)"

# ---- 14. A line taller than the window scrolls within itself --------
# 900 five-byte tokens on one line: about 39 rows of 114 columns against a
# 25-row text area, so the line cannot be seen at once.
tall='BEGIN { s=""; for (i=0;i<900;i++) s = s sprintf("R%03d ", i); print s; print "end" }'
start "awk '$tall'"
row_has "the tall line starts at its first row" 3 "R000 R001"
check "a row the line runs past carries the wrap marker" 1 \
    "$(row 3 | sed 's/ *$//' | grep -c '>$')"
keys NPage
row_lacks "PgDn scrolls inside the line" 3 "R000"
check "and the row the view starts at is marked too" 1 \
    "$(row 3 | sed 's/ *$//' | grep -c '>$')"
says "the cursor stays on that line" "Ln: 1 Col:"
check "and on a row the window shows" 1 \
    "$($Q display -p -t t '#{cursor_y}' | awk '{ print ($1 >= 2 && $1 <= 26) }')"
keys -H 14                                 # Ctrl+T
row_has "Ctrl+T returns to the first row of the line" 3 "R000 R001"
keys -N 40 Down
row_lacks "Down keeps scrolling past the last visible row" 3 "R000"
says "40 rows down reaches the second line" "Ln: 2 Col:"

# A click on the top visible row maps through the scrolled position: column 0
# there is a byte rows into the line, so typing lands just before the token the
# row starts with rather than at the start of the line.
keys -H 14
keys NPage
row_lacks "the click starts from a scrolled row" 3 "R000 R001"
top_token=$(row 3 | awk '{ print $3 }')
click 3 5
keys -l "X"
char 13
check "a click on a scrolled row maps to that row" 1 \
    "$(await 5 grep -q "X$top_token" "$TMP/buf.txt" && echo 1 || echo 0)"

# The wheel moves rows too, not file lines: three rows is 69 tokens of five.
keys -H 14
keys -l "$(printf '\033[<65;6;3M')"
row_has "the wheel scrolls rows of a tall line" 3 "R069 R070"

# A bracket jump from a scrolled row must leave the view alone: the top line
# does not change, so the view keeps its row instead of snapping back to the
# line's first row and stranding the cursor on the last visible row.
keys -N 44 Down
keys -l "("
keys -l ")"
keys -N 1 Left                             # on the ")" just typed
row_before=$(row 3)
col_before=$($Q display -p -t t '#{cursor_x}')
keys -l "$(printf '\033b')"
check "a bracket jump on a scrolled row reaches the bracket" "$((col_before - 1))" \
    "$($Q display -p -t t '#{cursor_x}')"
check "and leaves the view where it was" "$row_before" "$(row 3)"

# The same at the end of a file: a huge last line must still scroll rather
# than pin the cursor, and the view must stop with its last row on screen.
tailtall='BEGIN { for (i=1;i<=29;i++) printf "line %d\n", i; s=""; for (i=0;i<900;i++) s = s sprintf("R%03d ", i); print s }'
start "awk '$tailtall'"
keys -H 02                                 # Ctrl+B
keys -N 40 Down
says "the last line keeps scrolling at the end of the file" "Ln: 30 Col:"
row_lacks "the view moved into the tall last line" 3 "line 7"
check "and the cursor stays on a visible row" 1 \
    "$($Q display -p -t t '#{cursor_y}' | awk '{ print ($1 >= 2 && $1 <= 26) }')"

# A bracket below the view is reached by rows, not by a line count: 1 + 30 +
# 20 rows sit above the target, so its line index (22) looks visible while it
# is far past the bottom edge.
brkjump='BEGIN { print "("; s=""; for (i=0;i<30*115;i++) s=s "a"; print s; for (i=0;i<20;i++) print "x"; print "Y)" }'
start "awk '$brkjump'"
keys -l "$(printf '\033b')"
check "a bracket below the view is scrolled to" 1 "$(screen_has 'Y)')"
check "and its cursor row is on the window" 1 \
    "$($Q display -p -t t '#{cursor_y}' | awk '{ print ($1 >= 2 && $1 <= 26) }')"

# The bottom of the file is counted in rows too: a tall line above the last one
# makes a line count place the view too low, so the last line is never drawn.
tailmid='BEGIN { for (i=1;i<=19;i++) printf "line %d\n", i; s=""; for (i=0;i<10*115;i++) s=s "a"; print s; for (i=21;i<=30;i++) printf "line %d\n", i }'
start "awk '$tailmid'"
char 02                                     # Ctrl+B
says "Ctrl+B lands on the last line" "Ln: 30 Col:"
lastrow=$($Q capture-pane -p -t t | grep -n 'line 30' | cut -d: -f1)
check "and draws it under the cursor" "$(( ${lastrow:-0} - 1 ))" \
    "$($Q display -p -t t '#{cursor_y}')"

# ---- 15. ASCII editing is unchanged: one byte per key -----------------
start "printf 'abcdef\nsecond\n'"
keys -N 3 Right
keys BSpace
keys DC
char 13
saved "ASCII: backspace and Delete still remove one byte" "abef"

# ---- 16. A status message expires with nobody typing -----------------
# Ctrl+X reports the mode change, and no further key is sent: the row has to
# give the message back on its own, or the screen is left showing a stale one.
start "printf 'alpha\nbeta\n'"
char 18                                    # Ctrl+X: overwrite mode
says "a mode change reports itself" "Mode: OVERWRITE"
says_not "the message expires without a keystroke" "Mode: OVERWRITE"
says "and the row reports the cursor again" "Ln: 1"

# ---- 17. A row wrapped by a wide glyph is marked, and the glyph is whole --
# 113 cells then a double-width glyph: its second column would land in the
# marker column, so it belongs to the next row, and the first row is still
# marked. The row used to go unmarked, with the glyph's second half where the
# marker goes.
widewrap='BEGIN { s = ""; for (i = 0; i < 113; i++) s = s "a"; print s "漢tail"; for (i = 2; i <= 19; i++) print "line " i }'
start "awk '$widewrap'" "$UTF8"
check "a row wrapped by a wide glyph is marked" 1 \
    "$(row 3 | sed 's/ *$//' | grep -c '>$')"
row_lacks "and the glyph is not left on that row" 3 "漢"
row_has "the glyph starts the row below" 4 "漢"
click 4 6                                  # first text cell of the glyph's row
says "a click on that row selects the glyph" "Ln: 1 Col: 1 |"
check "and the cursor is drawn on that row, not the one above" 3 "$(cursor_row)"

# ---- 18. Save keeps trailing whitespace unless asked to trim it -------
# Markdown hard breaks, generated files and patches carry meaning there, so
# the trim every save used to perform is now the -t flag's job. A character is
# typed before saving, so the file on disk is only right if the save rewrote
# it; the fixture alone would satisfy these checks with no save at all.
wsfix='keep these   \na\t\nthird\n'
start "printf '$wsfix'"
keys -l "X"
char 13                                    # Ctrl+S
saved "save keeps trailing spaces by default" "Xkeep these   "
saved "and a trailing tab survives too" "$(printf 'a\t')" 2

stop
printf "$wsfix" > "$TMP/buf.txt"
launch "" -t
keys -l "X"
char 13                                    # Ctrl+S
saved "-t trims trailing spaces on request" "Xkeep these"
saved "and trims a trailing tab as well" "a" 2

# ---- 19. A tab is measured and drawn at the same width -----------------
# The terminal used to decide where a tab ended while the geometry counted it
# as one column, so the cursor, clicks and the wrap marker drifted by the tab's
# width. A tab now runs to the next stop counted from the left of the text
# area, and the renderer draws the spaces it counted instead of the tab byte.
tabfix='BEGIN { print "\tabc"; s = ""; for (i = 0; i < 112; i++) s = s "x"; print s "\tz"; for (i = 3; i <= 19; i++) print "line " i }'
start "awk '$tabfix'"
row_has "a tab is drawn as the spaces it stands for" 3 "        abc"
keys Right
check "and the cursor sits where the tab ends" 13 "$(cursor_col)"
click 3 16                                 # the 'c' of "\tabc"
check "a click on a tab-indented line lands on the glyph under it" 15 "$(cursor_col)"
check "a tab that would cross the wrap column starts the next row" 1 \
    "$(row 4 | sed 's/ *$//' | grep -c '>$')"
row_has "and is drawn at the full stop there" 5 "        z"

# ---- 20. Col: is the column the cursor is drawn in ---------------------
# It was the byte offset modulo the row width, so a tab or a wide character
# pointed it at a column the cursor was not on. It is display_pos() now, the
# same call that places the cursor, so the two cannot disagree.
colfix='BEGIN { print "\tabc"; print "漢字かな"; for (i = 3; i <= 19; i++) print "line " i }'
start "awk '$colfix'" "$UTF8"
keys -N 2 Right
says "Col: counts a tab as the columns it covers" "Ln: 1 Col: 10 |"
keys Down
char 01                                    # Ctrl+A, start of line
keys -N 2 Right
says "and counts a wide character as two columns" "Ln: 2 Col: 5 |"

# ---- 21. A line loaded past MAX_LINE_LEN still takes typing ------------
# The 512-byte cap refused every non-ASCII insertion on such a line, so it took
# "X" and not "é"; the cap now only stops a line growing past it from below.
capfix='BEGIN { for (i = 0; i < n; i++) s = s "a"; print s; for (i = 2; i <= 19; i++) print "line " i }'
start "awk -v n=600 '$capfix'" "$UTF8"
char 05                                    # Ctrl+E, end of line
keys -l "é"
char 13                                    # Ctrl+S
saved_len "a line past the cap takes a typed wide character" 1 602

start "awk -v n=511 '$capfix'" "$UTF8"
char 05
keys -l "é"
says "and one under the cap still refuses to grow past it" "Line too long."
char 13
saved_len "leaving that line as it was" 1 511

# ---- 22. A signal reaches an editor that is waiting for a key ----------
# The handler only sets a flag, which the loop checks right after the read,
# but signal() installed that handler with SA_RESTART, so the read resumed and
# the flag went unread until the next keypress: after a closing SIGHUP the
# editor was left running on a terminal nobody was reading.
start "printf 'one\ntwo\n'"
keys -l "X"
kill -TERM "$(editor_pid)"
exits "SIGTERM ends an idle editor"
saved "and the modified buffer is saved on the way out" "Xone"

start "printf 'one\ntwo\n'"
kill -TERM "$(editor_pid)"
exits "SIGTERM ends an editor with nothing to save"
saved "leaving an unmodified file as it was" "one"

# SIGHUP is the one a closing terminal sends.
start "printf 'one\ntwo\n'"
keys -l "X"
kill -HUP "$(editor_pid)"
exits "SIGHUP ends the editor too"
saved "and saves the buffer" "Xone"

# ---- 23. The keyboard selects text for the clipboard too ---------------
# Shift with an arrow, Home or End extends a selection from where the cursor
# was, and Ctrl+C and Ctrl+K take it, exactly as a double- or triple-click's
# range does: a range inside one line pastes inline, one spanning lines pastes
# as lines.
sh_right=$(printf '\033[1;2C'); sh_left=$(printf '\033[1;2D')
sh_down=$(printf '\033[1;2B')
start "printf 'hello world\nsecond\n'"
i=0; while [ "$i" -lt 5 ]; do keys -l "$sh_right"; i=$((i + 1)); done
char 03                                    # Ctrl+C copies the selection
says "Shift+Right selects and Ctrl+C copies it" "Copied 5 character(s)."
char 05                                    # Ctrl+E, end of line
char 10                                    # Ctrl+P, paste inline
char 13                                    # Ctrl+S
saved "the copied text pastes back inline" "hello worldhello"

start "printf 'one\ntwo\nthree\n'"
keys -l "$sh_down"; keys -l "$sh_down"
char 03
says "Shift+Down selects the lines it crosses" "Copied 6 character(s)."
char 02                                    # Ctrl+B, last line
char 05
char 10                                    # paste, two lines
char 13
saved "the lines paste back as lines" "one" 3
saved "and the second one follows" "two" 4

start "printf 'alpha\nbeta\ngamma\n'"
keys -l "$sh_down"
char 0b                                    # Ctrl+K cuts the selection
says "Ctrl+K cuts a keyboard selection" "Cut 5 character(s)."
char 13
saved "the cut joins the two lines it spanned" "beta"

start "printf 'hello world\nsecond\n'"
i=0; while [ "$i" -lt 5 ]; do keys -l "$sh_right"; i=$((i + 1)); done
keys -l "$sh_left"; keys -l "$sh_left"
char 03
says "Shift+Left shrinks the selection back to the anchor" "Copied 3 character(s)."

start "printf 'hello world\nsecond\n'"
keys -l "$sh_right"; keys -l "$sh_right"
keys Right                                 # a plain move is not an extension
char 03
says "a plain arrow drops the selection" "Copy lines ("
char 1b; char 1b

# tmux binds Shift+Left/Right to its own windows and hands the editor a TERM
# (screen-256color) that reports no shifted arrows at all, so the tmux way in
# is Alt+V: it marks the cursor and the plain motions select from there.
alt_v=$(printf '\033v')
start "printf 'one\ntwo\nthree\n'" "" screen-256color
keys -l "$alt_v"
says "Alt+V marks the cursor under tmux's own TERM" "Select with the arrows"
keys Down; keys Down                       # plain moves, not extensions
char 03
says "the marked range copies without a shifted key" "Copied 6 character(s)."
char 02; char 05; char 10; char 13          # last line, end of it, paste, save
saved "and the marked lines paste back as lines" "two" 4

start "printf 'hello world\nsecond\n'" "" screen-256color
keys -l "$alt_v"; keys Right; keys Right
char 0b                                    # Ctrl+K cuts what Right selected
says "Ctrl+K cuts a marked selection" "Cut 2 character(s)."
keys -l "$alt_v"; keys -l "$alt_v"          # a second Alt+V closes the mark
says "Alt+V closes the mark again" "Selection closed."
char 13
saved "the cut left the rest of the line" "llo world"

# Taking the range ends the mark too: the next arrow has to move, not select
# again from the anchor the copy left behind.
start "printf 'one\ntwo\nthree\n'" "" screen-256color
keys -l "$alt_v"; keys Down
char 03
says "the marked line copies" "Copied 3 character(s)."
keys Down
char 03
says "the mark ended with the copy" "Copy lines ("

# ---- 24. Find goes backward, matches case and whole words, and repeats ----
# Alt+F searches backward from the cursor, Alt+C and Alt+W switch matching to
# case and whole words, and Alt+N runs the last query again.
start "printf 'needle one\nskip\nneedle three\nskip\n'"
alt f
keys -l "needle"; char 0d
says "a backward find starts at the last match before the cursor" \
    "Match 2 of 2"
char 0d                                    # accept it
alt n                                     # the repeat keeps the direction
says "a repeat goes on backward" "Match 1 of 2"
char 1b

start "printf 'alpha\nALPHA\nalpha\n'"
find_in alpha
says "find ignores case by default" "Match 1 of 3"
char 1b
alt c
says "Alt+C turns case-sensitive matching on" "Match case on."
find_in alpha
says "a case-sensitive find skips the other case" "Match 1 of 2"
char 1b

start "printf 'cat\nconcatenate\ncat\n'"
find_in cat
says "find matches inside a word by default" "Match 1 of 3"
char 1b
alt w
says "Alt+W turns whole-word matching on" "Whole word on."
find_in cat
says "a whole-word find skips the word it sits in" "Match 1 of 2"
char 1b

# Repeat steps to the next match, and wraps after the last one.
start "printf 'cat\ncat\ncat\n'"
find_in cat
says "the first match is the one under the cursor" "Match 1 of 3"
alt n
says "Alt+N steps on while the match list is open" "Match 2 of 3"
alt n
says "and reaches the third match" "Match 3 of 3"
alt n
says "either way it wraps to the first match" "Match 1 of 3"
char 0d                                    # accept it
alt n
says "Alt+N after accepting goes to the next match" "Match 2 of 3"
char 1b

# Replace walks the same matches, so a whole word stays whole there too.
start "printf 'cat\nconcatenate\ncat\n'"
alt w
char 12                                    # Ctrl+R
keys -l "cat"; char 0d
keys -l "dog"; char 0d
keys -l "a"                                # replace all
says "whole-word replace asks about both matches" "Replaced 2 occurrence(s)."
char 13                                    # save
saved "the whole words were rewritten" "dog" 1
saved "the word containing a match was left alone" "concatenate" 2

start "printf 'x\n'"
alt n
says "a repeat with no earlier find says so" "Nothing to repeat"

# ---- 25. A path longer than 255 bytes is kept whole ---------------------
# current_filename held 256 bytes, so a deeper path was cut and the save went
# to a name that does not exist instead of the file that had been opened.
seg_a=$(awk 'BEGIN{s="";for(i=0;i<90;i++)s=s"a";print s}')
seg_b=$(awk 'BEGIN{s="";for(i=0;i<90;i++)s=s"b";print s}')
seg_c=$(awk 'BEGIN{s="";for(i=0;i<90;i++)s=s"c";print s}')
longdir="$TMP/$seg_a/$seg_b/$seg_c"
mkdir -p "$longdir"
longfile="$longdir/long.txt"
printf 'one\n' > "$longfile"
check "the fixture path is past 255 bytes" 1 \
    "$([ "${#longfile}" -gt 255 ] && echo 1 || echo 0)"

stop
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$longfile'"
await 15 drawn || guard "could not start $QI on a long path"
settle
keys -l X
char 13                                    # save
says "a path past 255 bytes still saves" "Saved successfully to"
wrote "the edit landed in the file the long path names" "$longfile" 1 "Xone"

# ---- 26. F6 puts each line on one row and scrolls sideways -------------
# 200 'a's and two short lines: with the wrap off the long line is cut at the
# right edge and the short lines follow it directly, and End scrolls the view
# sideways to show the cursor instead of wrapping the line down a row.
start "awk 'BEGIN { s = \"\"; for (i = 0; i < 200; i++) s = s \"a\"; print s; print \"second\"; print \"third\" }'"
row_has "with the wrap on the long line runs down the rows below it" 5 "second"
keys F6
says "F6 turns the line wrap off" "Line wrap off."
row_has "the next line is one row down, not below the wrapped text" 4 "second"
check "a line cut at the edge is marked" ">" "$(row 3 | cut -c120 | tr -d ' ')"
char 05                                    # Ctrl+E: end of the long line
says "the end of a long line is reachable without wrapping" "Col: 201"
check "the cursor stays in the text area when the view scrolls" 1 \
    "$([ "$(cursor_col)" -ge 4 ] && [ "$(cursor_col)" -le 118 ] && echo 1 || echo 0)"
char 01                                    # Ctrl+A: back to the first column
says "coming back scrolls the view home again" "Col: 1"
keys F6
says "F6 turns the line wrap back on" "Line wrap on."
row_has "the rows wrap again" 4 "aaaa"
check "a row that is no longer a continuation keeps no gutter number" 0 \
    "$(row 4 | cut -c1-2 | grep -c '[0-9]')"
char 13                                    # save
saved_len "the long line was never edited" 1 200

# ---- 27. A save that cannot write leaves the old file alone --------------
# The buffer goes to a temporary file in the same directory, which is renamed
# into place, so a save either replaces the file whole or not at all. A
# directory that refuses new files makes the write fail; the old code had
# already truncated the file by then.
mkdir -p "$TMP/locked"
printf 'keep me\n' > "$TMP/locked/note.txt"
chmod a-w "$TMP/locked"
stop
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/locked/note.txt'"
await 15 drawn || guard "could not start $QI on a directory it cannot write"
settle
keys -l X
char 13                                    # Ctrl+S
says "a save that cannot write says why" "Save failed"
check "the file on disk keeps its old bytes" "keep me" \
    "$(sed -n 1p "$TMP/locked/note.txt" | tr -d '\012')"
check "the buffer still counts as modified" 1 "$(row 1 | grep -c unsaved)"
check "no temporary file is left behind" 1 "$(ls -A "$TMP/locked" | wc -l | tr -d ' ')"

chmod u+w "$TMP/locked"
char 13                                    # Ctrl+S
says "the same save works once the directory allows it" "Saved successfully to"
check "the edit landed and the file was replaced whole" "Xkeep me" \
    "$(sed -n 1p "$TMP/locked/note.txt" | tr -d '\012')"
check "the successful save left no temporary file" 1 \
    "$(ls -A "$TMP/locked" | wc -l | tr -d ' ')"

# ---- 28. The recovery file sits next to the file it belongs to ----------
# The swap name was built from the whole path, so "sub/note.txt" looked for
# ".sub/note.txt.swp" in a directory that does not exist: no recovery file was
# ever written for a file in a subdirectory, and nothing said so.
mkdir -p "$TMP/sub"
printf 'fresh\n' > "$TMP/sub/note.txt"
stop
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/sub/note.txt'"
await 15 drawn || guard "could not start $QI on a file in a subdirectory"
settle
swp_written() { [ -f "$TMP/sub/.note.txt.swp" ]; }
# 50 edits is the auto-save mark, so type past it in one go.
keys -l "0123456789012345678901234567890123456789012345678901234"
if await 5 swp_written; then
    printf 'ok   %s\n' "the recovery file is written next to its file"
else
    printf 'FAIL the recovery file was not written next to its file\n'
    fails=$((fails + 1))
fi
check "no recovery file is written under a broken name" 0 \
    "$(ls -A "$TMP" | grep -c '^\.sub')"

# Kill the editor outright, so no save removes the swap file, then open the
# file again: the work in the swap file must come back, marked as unsaved.
# Ctrl+\ is not a signal here (qi runs raw), so the PID is what gets killed.
# It is the pane's own process, not pgrep's first match: an editor leaked by
# another check has the same name.
kill -9 "$($Q list-panes -t t -F '#{pane_pid}')" 2>/dev/null
await 5 gone || guard "the editor did not die after SIGKILL"
stop
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/sub/note.txt'"
await 15 drawn || guard "could not start $QI again"
says "the swap file is offered on the next open" "Recover?"
keys -l y
await 5 row_has_q 3 "0123456789"
row_has "the recovered text is back on screen" 3 "0123456789"
row_has "a recovered buffer counts as modified" 1 "unsaved"

# ---- 29. A Windows file keeps its line endings --------------------------
# The loader takes the \r off, and every save wrote a bare \n, so opening a
# CRLF file and saving it rewrote every line without a word.
cr_count() { tr -cd '\015' < "$TMP/buf.txt" | wc -c | tr -d ' '; }
crlf_line() { sed -n "$1p" "$TMP/buf.txt" | tr -d '\015'; }

start "printf 'one\r\ntwo\r\n'"
keys -l X
char 13                                    # Ctrl+S
says "the CRLF file saves" "Saved successfully to"
check "a CRLF file keeps its CRLF endings" 2 "$(cr_count)"
check "and the edit is in the file" "Xone" "$(crlf_line 1)"
check "no carriage return is left in the buffer text" 2 "$(sed -n '$=' "$TMP/buf.txt")"

start "printf 'one\ntwo\n'"
keys -l X
char 13
says "the LF file saves" "Saved successfully to"
check "an LF file keeps bare LF endings" 0 "$(cr_count)"
check "and the edit is in the file" "Xone" "$(crlf_line 1)"

# ---- 30. A prompt or a popup leaves with its terminal --------------------
# SIGTERM and SIGHUP were read by the main loop alone, so an editor sitting in
# a prompt, in the match walk or in the help window stayed for ever once its
# terminal went: every killed session of this suite left a process behind.
no_process() { ! kill -0 "$1" 2>/dev/null; }
leaves_with_it() { # name
    _pid=$($Q list-panes -t t -F '#{pane_pid}')
    $Q kill-session -t t 2>/dev/null
    if [ -n "$_pid" ] && await 5 no_process "$_pid"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s (the editor is still running)\n' "$1"
        fails=$((fails + 1))
    fi
}

start "printf 'one\ntwo\n'"
char 0f                                    # Ctrl+O
says "the Open prompt is up" "Enter filename to open"
leaves_with_it "the Open prompt leaves with the terminal"

start "printf 'one\ntwo\n'"
char 1f                                    # Ctrl+? opens the help window
check "the help window is open" 1 "$(screen_has 'Help')"
leaves_with_it "the help window leaves with the terminal"

start "printf 'one\ntwo\n'"
char 12                                    # Ctrl+R
keys -l "one"; char 0d
says "the replace prompt is up" "Replace with:"
leaves_with_it "the replace prompt leaves with the terminal"

start "printf 'one\ntwo\n'"
find_in one                               # a match walk left open
says "the match walk is up" "Match 1 of 1"
leaves_with_it "the match walk leaves with the terminal"

# ---- 31. A resized terminal redraws at once, with the cursor in view ------
# The resize itself wakes the read and a frame is drawn at the new size, but
# the view stayed where it was: a shorter window left the cursor rows below the
# last one, where it sat until a key moved it, and the prompt row stayed on the
# old last row, off the screen.  Each check names the row it must land on, so a
# frame drawn at the old size cannot pass it.
start "seq 1 60 | sed 's/^/line /'"
char 02                                    # Ctrl+B: the cursor to line 60
says "the cursor is on the last line" "Ln: 60"

# 120x29 -> 60x12: the last text row is row 9, and the status row is row 11.
$Q resize-window -t t -x 60 -y 12
await 5 row_has_q 9 "line 60"
row_has "a shorter window brings the cursor back into view" 9 "line 60"
row_has "and the status row is drawn on the new last row" 11 "Ln: 60"

# Back to 120x29: the status row is row 28 again.
$Q resize-window -t t -x 120 -y 29
await 5 row_has_q 28 "Ln: 60"
row_has "a taller window draws at the new size" 28 "Ln: 60"

# The prompt sits on the last row, and that row moves with the window: it is
# drawn again at the new one instead of staying where it was.
char 0f                                    # Ctrl+O
says "the Open prompt is up" "Enter filename to open"
$Q resize-window -t t -x 90 -y 18
sleep 0.5
$Q resize-window -t t -x 120 -y 29
await 5 row_has_q 28 "Enter filename to open"
row_has "a resize under the prompt puts it on the new last row" 28 \
    "Enter filename to open"
row_lacks "and takes it off the row it was on" 17 "Enter filename to open"
char 1b

# ---- 32. A resize rebuilds the popup windows too -------------------------
# The help, about and command boxes are windows of their own, built once at a
# size taken from LINES and COLS.  A resize left the box at the old size: too
# tall for the new screen, or sitting where the old corners were.  Each check
# names the row the new size puts the box on, so a box that was not rebuilt
# cannot pass it.  The editor starts at 120x29, which is a 120x28 pane.
start "printf 'one\ntwo\n'"

# The help box is 22 rows tall: rows 4..25 at 120x28, rows 2..14 at 70x15.
# row_has() waits for its row, so it covers every wait here.
char 1f                                    # Ctrl+? opens the help window
row_has "the help window is drawn at 120x28" 4 "HELP"

$Q resize-window -t t -x 70 -y 16          # a 70x15 pane
row_has "a resize rebuilds the help window at the new size" 2 "HELP"
row_has "and its footer moves with it" 13 "Press any key to close"
char 71                                    # any key closes it

# The about box is 15 rows tall: rows 7..21 at 120x28, rows 1..15 at 70x15.
$Q resize-window -t t -x 120 -y 29
row_has "the frame is back under the help window" 1 "File: buf.txt"
alt a                                      # Alt+A opens the about window
row_has "the about window is drawn at 120x28" 7 "About qi"

$Q resize-window -t t -x 70 -y 16          # a 70x15 pane
row_has "a resize rebuilds the about window at the new size" 1 "About qi"
row_has "and its last line moves with it" 14 "Press any key to close"
char 71

# The command box is 19 rows tall at 120x28 (prompt on row 22), 12 at 70x15
# (prompt on row 12).
$Q resize-window -t t -x 120 -y 29
char 1c                                    # Ctrl+\ opens the command window
keys -l "echo zz32"                        # a command half typed
row_has "the command window is drawn at 120x28" 22 "> echo zz32"

$Q resize-window -t t -x 70 -y 16          # a 70x15 pane
row_has "a resize rebuilds the command window at the new size" 12 "> echo zz32"
row_has "and the box fits the new screen" 2 "COMMAND"
char 0d                                    # Enter runs the kept command
row_has "and the kept command still runs" 3 '$ echo zz32'
char 1b
row_has "the frame is back after the command window" 1 "File: buf.txt"

# ---- 33. A recovery file older than its file is not offered --------------
# A swap left by an old crash was offered on every later open, and taking it
# put the stale text over the file that had been saved since.
mkdir -p "$TMP/old"
printf 'on disk\n' > "$TMP/old/note.txt"
printf 'stale work\n' > "$TMP/old/.note.txt.swp"
touch -t 202001010000 "$TMP/old/.note.txt.swp"    # older than the file
stop
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/old/note.txt'"
await 15 drawn || guard "could not start $QI on a file with an old swap"
settle
check "an older recovery file is not offered" 0 "$(screen_has 'Recover?')"
row_has "the file on disk is what opens" 3 "on disk"

# A swap newer than its file holds work the file has not got, so it is offered.
printf 'crashed work\n' > "$TMP/old/.note.txt.swp"
stop
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/old/note.txt'"
await 15 drawn || guard "could not start $QI on a file with a newer swap"
says "a newer recovery file is still offered" "Recover?"
keys -l y
row_has "the newer swap text comes back" 3 "crashed work"

# ---- 34. A Save As that cannot write keeps the old name and its swap -----
# The old recovery file was removed and the buffer renamed before the write
# was tried, so a failed Save As left the old file without its recovery file
# and the editor on a name that does not exist.
mkdir -p "$TMP/sa/locked"
printf 'fresh\n' > "$TMP/sa/note.txt"
chmod a-w "$TMP/sa/locked"
stop
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/sa/note.txt'"
await 15 drawn || guard "could not start $QI for a Save As"
settle
printf 'pending work\n' > "$TMP/sa/.note.txt.swp"
keys -l X
alt s                                      # Alt+S: Save As
says "the Save As prompt is up" "Save As:"
keys -l "$TMP/sa/locked/note.txt"
char 0d                                    # Enter: this write must fail
says "a Save As that cannot write says why" "Save failed"
check "the old recovery file is still there" 1 \
    "$([ -f "$TMP/sa/.note.txt.swp" ] && echo 1 || echo 0)"
check "the target file was not created" 0 \
    "$([ -e "$TMP/sa/locked/note.txt" ] && echo 1 || echo 0)"
char 13                                    # Ctrl+S, still on the old name
says "the buffer kept its old name" "Saved successfully to"
wrote "and the edit went to the file it came from" "$TMP/sa/note.txt" 1 "Xfresh"
check "the save removed the old recovery file" 0 \
    "$([ -f "$TMP/sa/.note.txt.swp" ] && echo 1 || echo 0)"
chmod u+w "$TMP/sa/locked"

# ---- 35. A recovery write that cannot start keeps the old swap whole ------
# auto_save() opened the swap with "w", which cut the old one short before it
# wrote anything, so a write that failed left a piece of the work that the
# next open offered as the whole of it. The swap goes to a temporary file
# beside it now, and over it only when that file is complete.
mkdir -p "$TMP/as"
printf 'disk line\n' > "$TMP/as/note.txt"
stop
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/as/note.txt'"
await 15 drawn || guard "could not start $QI for a recovery write"
settle
keys -l "$(printf 'x%.0s' $(seq 50))"      # the 50th edit writes the swap
check "the 50th edit writes the recovery file" 60 \
    "$(wc -c < "$TMP/as/.note.txt.swp" | tr -d ' ')"
chmod a-w "$TMP/as"                        # no new file in this directory
keys -l "$(printf 'y%.0s' $(seq 50))"      # so this write cannot start
says "a recovery write that cannot start says why" "Could not write the recovery file"
check "the old recovery file is still whole" 60 \
    "$(wc -c < "$TMP/as/.note.txt.swp" | tr -d ' ')"
check "and it holds none of the keys the failed write had" 0 \
    "$(grep -c y "$TMP/as/.note.txt.swp")"
chmod u+w "$TMP/as"

# ---- 36. A second session on the same file writes no recovery file --------
# One recovery file per file, so two sessions on that file wrote the same name:
# the second put its text over the first one's, and a crash then left whichever
# wrote last. The session that opens the file first owns it now, and the second
# one says so and writes no recovery file.
stop
mkdir -p "$TMP/two"
printf 'disk line\n' > "$TMP/two/note.txt"
$Q kill-session -t b 2>/dev/null
# A second editor needs its own readers: the helpers above speak to session t.
b_screen() { $Q capture-pane -p -t b 2>/dev/null; }
b_status() { b_screen | tail -1; }
b_drawn() { [ -n "$(b_status | tr -d ' ')" ]; }
b_has() { b_status | grep -qF -- "$1"; }
b_settle() { # wait for session b's screen to hold still for three samples
    _p=$(b_screen); _same=0; _i=0
    while [ "$_i" -lt 600 ]; do
        _n=$(b_screen)
        if [ "$_n" = "$_p" ]; then
            _same=$((_same + 1))
            [ "$_same" -ge 3 ] && return 0
        else
            _same=0; _p=$_n
        fi
        _i=$((_i + 1))
    done
    return 1
}
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/two/note.txt'"
await 15 drawn || guard "could not start $QI for the shared-file check"
settle
keys -l "$(printf 'a%.0s' $(seq 50))"      # the 50th edit writes the swap
check "the first session writes the recovery file" 60 \
    "$(wc -c < "$TMP/two/.note.txt.swp" | tr -d ' ')"
$Q new-session -d -s b -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/two/note.txt'"
await 15 b_drawn || guard "could not start the second $QI session"
b_settle
if await 6 b_has 'Swap file detected'; then
    printf 'ok   %s\n' "the second session is offered that recovery file"
else
    printf 'FAIL %s\n       status: %s\n' \
        "the second session is offered that recovery file" "$(b_status)"
    fails=$((fails + 1))
fi
$Q send-keys -t b n                       # it is the live session's text
b_settle
if await 6 b_has 'open in another qi session'; then
    printf 'ok   %s\n' "the second session says another session has the file"
else
    printf 'FAIL %s\n       status: %s\n' \
        "the second session says another session has the file" "$(b_status)"
    fails=$((fails + 1))
fi
$Q send-keys -t b -l "$(printf 'b%.0s' $(seq 50))"
b_settle
check "the second session writes no recovery file" 0 \
    "$(grep -c b "$TMP/two/.note.txt.swp")"
check "the first session's recovery file is untouched" 60 \
    "$(wc -c < "$TMP/two/.note.txt.swp" | tr -d ' ')"
$Q kill-session -t b 2>/dev/null
stop

# ---- 37. A read-only session that starts editing takes the lock too -------
# A file opened with -r takes no lock, because read-only writes no recovery
# file. F3 turns that session into an editing one, and its recovery write then
# had no lock behind it: it landed on the file of a session that owned it.
# auto_save() takes the lock when it holds none, and says so once.
stop
mkdir -p "$TMP/ro"
printf 'disk line\n' > "$TMP/ro/note.txt"
$Q kill-session -t b 2>/dev/null
# Session b's readers are the ones section 36 defines; this is the missing one.
b_lacks() { ! b_status | grep -qF -- "$1"; }
$Q new-session -d -s t -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI '$TMP/ro/note.txt'"
await 15 drawn || guard "could not start $QI for the read-only check"
settle
keys -l "$(printf 'a%.0s' $(seq 50))"      # the session that owns the file
check "the owning session writes the recovery file" 60 \
    "$(wc -c < "$TMP/ro/.note.txt.swp" | tr -d ' ')"
$Q new-session -d -s b -x 120 -y 29 \
    "cd $TMP && TERM=xterm-256color $QI -r '$TMP/ro/note.txt'"
await 15 b_drawn || guard "could not start the read-only $QI session"
b_settle
$Q send-keys -t b F3                      # read-only off: it can edit now
b_settle
$Q send-keys -t b -l "$(printf 'c%.0s' $(seq 50))"
b_settle
if await 6 b_has 'open in another qi session'; then
    printf 'ok   %s\n' "a session that leaves read-only warns before it writes"
else
    printf 'FAIL %s\n       status: %s\n' \
        "a session that leaves read-only warns before it writes" "$(b_status)"
    fails=$((fails + 1))
fi
check "it writes no recovery file" 0 "$(grep -c c "$TMP/ro/.note.txt.swp")"
check "and the owning session's recovery file is untouched" 60 \
    "$(wc -c < "$TMP/ro/.note.txt.swp" | tr -d ' ')"
await 9 b_lacks 'open in another qi session' || guard "the warning never expired"
$Q send-keys -t b -l "$(printf 'd%.0s' $(seq 50))"
b_settle
check "the warning is said once, not at every recovery write" 0 \
    "$(b_status | grep -c 'open in another qi session')"
$Q kill-session -t b 2>/dev/null
stop

if [ "$fails" -ne 0 ]; then
    echo "check: $fails failure(s)" >&2
    exit 1
fi
echo "check: all regression checks passed"
