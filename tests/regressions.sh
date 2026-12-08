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

# Kill first: qi saves a modified buffer when the terminal goes away, and that
# write would land on the fixture written next.
stop() { $Q kill-server 2>/dev/null; sleep 0.3; }

# (fixtures below use 19 lines, so the gutter stays 2 digits wide)
launch() { # $1 = seconds to let the editor draw, $2 = extra environment
    $Q new-session -d -s t -x 120 -y 29 \
        "cd $TMP && ${2:-} TERM=xterm-256color $QI buf.txt"
    sleep "$1"
    $Q has-session -t t 2>/dev/null || guard "could not start $QI"
}

# Fresh buffer from the shell command in $1.
start() { stop; sh -c "$1" > "$TMP/buf.txt"; launch "${2:-1.3}" "${3:-}"; }

# The message row (the editor is 29 rows tall) and the saved first line.
status() { $Q capture-pane -p -t t | tail -1; }
saved_line() { head -1 "$TMP/buf.txt" | tr -d '\012'; }
char()  { $Q send-keys -t t -H "$1"; sleep 0.4; }     # a control key by code
find_in() { char 06; $Q send-keys -t t -l "$1"; sleep 0.3; char 0d; sleep "${2:-1.2}"; }

# The editor's PID inside the pane: tmux may leave its shell in place, so fall
# back to the pane's own PID when the command was exec'd away.
editor_pid() {
    pp=$($Q list-panes -t t -F '#{pane_pid}')
    child=$(pgrep -P "$pp" 2>/dev/null | head -1)
    printf '%s\n' "${child:-$pp}"
}
# 1 while the editor is still up, 0 once it has exited.
alive() { if $Q has-session -t t 2>/dev/null; then echo 1; else echo 0; fi; }

check() { # name, expected, actual
    if [ "$2" = "$3" ]; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       expected: %s\n       actual:   %s\n' "$1" "$2" "$3"
        fails=$((fails + 1))
    fi
}

# Status row contains $2.
says() { # name, needle
    case "$(status)" in
        *"$2"*) printf 'ok   %s\n' "$1" ;;
        *) printf 'FAIL %s\n       wanted: %s\n       status: %s\n' "$1" "$2" "$(status)"
           fails=$((fails + 1)) ;;
    esac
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
$Q send-keys -t t -l "needle"; sleep 0.3; char 0d; sleep 0.4
$Q send-keys -t t -l "Z"; sleep 0.3; char 0d; sleep 0.5
$Q send-keys -t t -l "a"; sleep 1.0        # replace all
says "replace reports the match" "Replaced 1 occurrence(s)."
char 13                                    # Ctrl+S
check "and leaves the rest of the 600-byte line" 602 \
    "$(awk 'NR==1 { print length($0) }' "$TMP/buf.txt")"

# ---- 4. Down walks the rows of a wrapped line before leaving it --------
start "awk '$rows250'"
$Q send-keys -t t Down; sleep 0.4
says "Down walks one row of the wrapped line" "Ln: 1"
$Q send-keys -t t Down; sleep 0.3
$Q send-keys -t t Down; sleep 0.4
says "the third Down reaches the next line" "Ln: 2"

# ---- 5. Backspace takes a whole character, not one of its bytes -------
# "漢字かな": two Rights and one Backspace must leave "漢かな".
start "printf '漢字かな\nnext\n'" 1.6 "$UTF8"
$Q send-keys -t t -N 2 Right; sleep 0.5
$Q send-keys -t t BSpace; sleep 0.5
char 13                                    # Ctrl+S
check "backspace removes the whole character" "漢かな" "$(saved_line)"
stays_utf8 "the line after backspace is still valid UTF-8" "$TMP/buf.txt"

# ---- 6. Delete takes the character under the cursor ------------------
start "printf '漢字かな\nnext\n'" 1.6 "$UTF8"
$Q send-keys -t t DC; sleep 0.5
char 13
check "Delete removes the whole character" "字かな" "$(saved_line)"

# ---- 7. Undo restores a multi-byte delete ----------------------------
start "printf '漢字かな\nnext\n'" 1.6 "$UTF8"
$Q send-keys -t t -N 2 Right; sleep 0.4
$Q send-keys -t t BSpace; sleep 0.4
char 15                                    # Ctrl+U
char 13
check "undo restores the deleted character" "漢字かな" "$(saved_line)"

# A click is an SGR mouse report: button 0 pressed at column;row, then
# released. Both are 1-based, and the text area starts at row 3 of the screen.
click() { # $1 = 1-based screen row, $2 = 1-based column
    $Q send-keys -t t -l "$(printf '\033[<0;%d;%dM' "$2" "$1")"; sleep 0.25
    $Q send-keys -t t -l "$(printf '\033[<0;%d;%dm' "$2" "$1")"; sleep 0.5
}
cursor_row() { $Q display -p -t t '#{cursor_y}'; }
cursor_col() { $Q display -p -t t '#{cursor_x}'; }
screen_has() { $Q capture-pane -p -t t | grep -c "$1" | tr -d ' '; }
row() { $Q capture-pane -p -t t | sed -n "$1p"; }
row_has() { # name, screen row, needle
    if $Q capture-pane -p -t t | sed -n "$2p" | grep -q -- "$3"; then
        printf 'ok   %s\n' "$1"
    else
        printf 'FAIL %s\n       wanted on row %s: %s\n       row: %s\n' "$1" "$2" "$3" \
            "$($Q capture-pane -p -t t | sed -n "$2p")"
        fails=$((fails + 1))
    fi
}
row_lacks() { # name, screen row, needle
    if $Q capture-pane -p -t t | sed -n "$2p" | grep -q -- "$3"; then
        printf 'FAIL %s (row %s still shows %s)\n' "$1" "$2" "$3"
        fails=$((fails + 1))
    else
        printf 'ok   %s\n' "$1"
    fi
}

# Alt+S is the escape sequence \033s, bound with define_key() at startup.
alt_s() { $Q send-keys -t t -l "$(printf '\033s')"; sleep 0.7; }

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
sleep 0.8
check "help window lists Tab completion" 1 "$(screen_has 'Complete paths in prompts')"
check "help window still shows the FILE section" 1 "$(screen_has 'Open file')"

# ---- 10. Tab completes paths in the Open prompt ---------------------
# capture-pane drops the empty last row, so the prompt is row 28 and the
# candidate list row 27; row 1 is the title bar, which names the file opened.
stop
: > "$TMP/alpha.txt"; : > "$TMP/alphabet.txt"; : > "$TMP/beta.txt"
printf 'buffer\n' > "$TMP/buf.txt"
launch 1.4
char 0f                                     # Ctrl+O
$Q send-keys -t t -l "al"; sleep 0.4
char 09                                     # Tab
sleep 0.6
check "the candidate row lists both matches" "Tab: alpha.txt alphabet.txt" "$(row 27)"
says "Tab completes to the shared prefix" "cancel): alpha"
$Q send-keys -t t -l "b"; sleep 0.3
char 09
says "Tab completes a unique name in full" "cancel): alphabet.txt"
char 0d
sleep 1.0
row_has "the completed name opens that file" 1 "File: alphabet.txt"

# One ESC puts the candidate list away and leaves the prompt standing.
char 0f
$Q send-keys -t t -l "al"; sleep 0.4
char 09
sleep 0.5
char 1b                                     # ESC
sleep 0.4
row_lacks "the first ESC clears the candidate row" 27 "alpha.txt"
says "the first ESC keeps the prompt" "cancel): alpha"

# ---- 11. Tab completion and ~ in the Save As prompt ------------------
# HOME is pointed at the fixture directory, so "~/home.txt" must land there.
start "printf 'saved body\n'; : > \"$TMP/savename.txt\"" 1.4 "HOME=$TMP"
alt_s
says "Alt+S opens the Save As prompt" "Save As:"
$Q send-keys -t t -l "save"; sleep 0.3
char 09
says "Tab completes the Save As name" "Save As: savename.txt"
char 0d
sleep 1.0
check "the buffer is written under the completed name" "saved body" "$(head -1 "$TMP/savename.txt")"
alt_s
$Q send-keys -t t -l "~/home.txt"; sleep 0.3
char 0d
sleep 1.0
check "~ in Save As expands to HOME" "saved body" "$(head -1 "$TMP/home.txt" 2>/dev/null)"

# ---- 12. Find and replace take non-ASCII queries ---------------------
start "printf '漢字かな\nsecond 字 line\nthird 字 line\n'" 1.8 "$UTF8"
char 06                                     # Ctrl+F
$Q send-keys -t t -l "字"; sleep 0.7
says "the Find prompt takes a multi-byte query" "Find: 字"
$Q send-keys -t t BSpace; sleep 0.4
check "prompt Backspace removes the whole character" "Find:" "$(row 28)"
$Q send-keys -t t -l "字"; sleep 0.5
char 0d; sleep 1.0
says "the query matches the non-ASCII text" "Match 1 of 3"
char 0d; sleep 0.5                          # Enter: done with this find

char 12                                     # Ctrl+R
$Q send-keys -t t -l "字"; sleep 0.5
char 0d; sleep 0.7
$Q send-keys -t t -l "X"; sleep 0.5
char 0d; sleep 0.8
$Q send-keys -t t -l "a"; sleep 1.2        # All
says "replace reports the non-ASCII matches" "Replaced 3 occurrence(s)"
char 13
check "the first line holds the replacement" "漢Xかな" "$(saved_line)"
stays_utf8 "the replaced file is still valid UTF-8" "$TMP/buf.txt"

# 日本語.txt and 日曜.txt agree on 日 and on the lead byte of the next
# character, so a byte-wise shared prefix stops mid-character.
stop
: > "$TMP/日本語.txt"; : > "$TMP/日曜.txt"; printf 'x\n' > "$TMP/buf.txt"
launch 1.5 "$UTF8"
char 0f                                     # Ctrl+O
$Q send-keys -t t -l "日"; sleep 0.5
char 09; sleep 0.8
check "completion stops on a character boundary" \
    "Enter filename to open (ESC to cancel): 日" "$(row 28)"
row_has "the candidates are still listed" 27 "日本語.txt"

# ---- 13. The command window takes non-ASCII input too ----------------
start "printf 'x\n'" 1.5 "$UTF8"
char 1c                                     # Ctrl+\ opens the command window
sleep 1.0
$Q send-keys -t t -l "字"; sleep 0.7
row_has "the command prompt takes a multi-byte character" 22 "> 字"
$Q send-keys -t t BSpace; sleep 0.6
row_lacks "its Backspace removes the whole character" 22 "字"
# A lead byte, one good continuation and then ASCII: the old reader stored the
# first two bytes before noticing, leaving half a character in the buffer.  The
# row looks the same either way (the stray byte draws nothing), but the cursor
# sits one cell further along when a byte was kept, so both are compared.
clear="$($Q display -p -t t '#{cursor_x}') $(row 22)"
$Q send-keys -t t -H e6 97 41; sleep 0.6
check "a broken sequence leaves the command prompt alone" "$clear" \
    "$($Q display -p -t t '#{cursor_x}') $(row 22)"

# ---- 14. A line taller than the window scrolls within itself --------
# 900 five-byte tokens on one line: about 39 rows of 114 columns against a
# 25-row text area, so the line cannot be seen at once.
tall='BEGIN { s=""; for (i=0;i<900;i++) s = s sprintf("R%03d ", i); print s; print "end" }'
start "awk '$tall'" 1.8
row_has "the tall line starts at its first row" 3 "R000 R001"
check "a row the line runs past carries the wrap marker" 1 \
    "$(row 3 | sed 's/ *$//' | grep -c '>$')"
$Q send-keys -t t NPage; sleep 1.0
row_lacks "PgDn scrolls inside the line" 3 "R000"
check "and the row the view starts at is marked too" 1 \
    "$(row 3 | sed 's/ *$//' | grep -c '>$')"
says "the cursor stays on that line" "Ln: 1 Col:"
check "and on a row the window shows" 1 \
    "$($Q display -p -t t '#{cursor_y}' | awk '{ print ($1 >= 2 && $1 <= 26) }')"
$Q send-keys -t t -H 14; sleep 0.8           # Ctrl+T
row_has "Ctrl+T returns to the first row of the line" 3 "R000 R001"
$Q send-keys -t t -N 40 Down; sleep 1.4
row_lacks "Down keeps scrolling past the last visible row" 3 "R000"
says "40 rows down reaches the second line" "Ln: 2 Col:"

# A click on the top visible row maps through the scrolled position: column 0
# there is a byte rows into the line, so typing lands just before the token the
# row starts with rather than at the start of the line.
$Q send-keys -t t -H 14; sleep 0.6
$Q send-keys -t t NPage; sleep 0.8
row_lacks "the click starts from a scrolled row" 3 "R000 R001"
top_token=$(row 3 | awk '{ print $3 }')
click 3 5
$Q send-keys -t t -l "X"; sleep 0.6
char 13
check "a click on a scrolled row maps to that row" 1 \
    "$(grep -c "X$top_token" "$TMP/buf.txt")"

# The wheel moves rows too, not file lines: three rows is 69 tokens of five.
$Q send-keys -t t -H 14; sleep 0.6
$Q send-keys -t t -l "$(printf '\033[<65;6;3M')"; sleep 0.7
row_has "the wheel scrolls rows of a tall line" 3 "R069 R070"

# A bracket jump from a scrolled row must leave the view alone: the top line
# does not change, so the view keeps its row instead of snapping back to the
# line's first row and stranding the cursor on the last visible row.
$Q send-keys -t t -N 44 Down; sleep 1.8
$Q send-keys -t t -l "("; sleep 0.4
$Q send-keys -t t -l ")"; sleep 0.4
$Q send-keys -t t -N 1 Left; sleep 0.4        # on the ")" just typed
row_before=$(row 3)
col_before=$($Q display -p -t t '#{cursor_x}')
$Q send-keys -t t -l "$(printf '\033b')"; sleep 1.0
check "a bracket jump on a scrolled row reaches the bracket" "$((col_before - 1))" \
    "$($Q display -p -t t '#{cursor_x}')"
check "and leaves the view where it was" "$row_before" "$(row 3)"

# The same at the end of a file: a huge last line must still scroll rather
# than pin the cursor, and the view must stop with its last row on screen.
tailtall='BEGIN { for (i=1;i<=29;i++) printf "line %d\n", i; s=""; for (i=0;i<900;i++) s = s sprintf("R%03d ", i); print s }'
start "awk '$tailtall'" 1.8
$Q send-keys -t t -H 02; sleep 0.8           # Ctrl+B
$Q send-keys -t t -N 40 Down; sleep 1.6
says "the last line keeps scrolling at the end of the file" "Ln: 30 Col:"
row_lacks "the view moved into the tall last line" 3 "line 7"
check "and the cursor stays on a visible row" 1 \
    "$($Q display -p -t t '#{cursor_y}' | awk '{ print ($1 >= 2 && $1 <= 26) }')"

# A bracket below the view is reached by rows, not by a line count: 1 + 30 +
# 20 rows sit above the target, so its line index (22) looks visible while it
# is far past the bottom edge.
brkjump='BEGIN { print "("; s=""; for (i=0;i<30*115;i++) s=s "a"; print s; for (i=0;i<20;i++) print "x"; print "Y)" }'
start "awk '$brkjump'"
$Q send-keys -t t -l "$(printf '\033b')"; sleep 1.2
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
$Q send-keys -t t -N 3 Right; sleep 0.4
$Q send-keys -t t BSpace; sleep 0.3
$Q send-keys -t t DC; sleep 0.3
char 13
check "ASCII: backspace and Delete still remove one byte" "abef" "$(saved_line)"

# ---- 16. A status message expires with nobody typing -----------------
# Ctrl+X reports the mode change, and no further key is sent: the row has to
# give the message back on its own, or the screen is left showing a stale one.
start "printf 'alpha\nbeta\n'"
char 18                                    # Ctrl+X: overwrite mode
says "a mode change reports itself" "Mode: OVERWRITE"
sleep 5.5                                  # longer than the message's life
row_lacks "the message expires without a keystroke" 29 "Mode: OVERWRITE"
says "and the row reports the cursor again" "Ln: 1"

# ---- 17. A row wrapped by a wide glyph is marked, and the glyph is whole --
# 113 cells then a double-width glyph: its second column would land in the
# marker column, so it belongs to the next row, and the first row is still
# marked. The row used to go unmarked, with the glyph's second half where the
# marker goes.
widewrap='BEGIN { s = ""; for (i = 0; i < 113; i++) s = s "a"; print s "漢tail"; for (i = 2; i <= 19; i++) print "line " i }'
start "awk '$widewrap'" 1.6 "$UTF8"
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
$Q send-keys -t t -l "X"; sleep 0.4
char 13                                    # Ctrl+S
check "save keeps trailing spaces by default" "Xkeep these   " "$(saved_line)"
check "and a trailing tab survives too" "$(printf 'a\t')" "$(sed -n 2p "$TMP/buf.txt")"

stop
printf "$wsfix" > "$TMP/buf.txt"
$Q new-session -d -s t -x 120 -y 29 "cd $TMP && TERM=xterm-256color $QI -t buf.txt"
sleep 1.4
$Q send-keys -t t -l "X"; sleep 0.4
char 13                                    # Ctrl+S
check "-t trims trailing spaces on request" "Xkeep these" "$(saved_line)"
check "and trims a trailing tab as well" "a" "$(sed -n 2p "$TMP/buf.txt")"

# ---- 19. A tab is measured and drawn at the same width -----------------
# The terminal used to decide where a tab ended while the geometry counted it
# as one column, so the cursor, clicks and the wrap marker drifted by the tab's
# width. A tab now runs to the next stop counted from the left of the text
# area, and the renderer draws the spaces it counted instead of the tab byte.
tabfix='BEGIN { print "\tabc"; s = ""; for (i = 0; i < 112; i++) s = s "x"; print s "\tz"; for (i = 3; i <= 19; i++) print "line " i }'
start "awk '$tabfix'"
row_has "a tab is drawn as the spaces it stands for" 3 "        abc"
$Q send-keys -t t Right; sleep 0.4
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
start "awk '$colfix'" 1.6 "$UTF8"
$Q send-keys -t t -N 2 Right; sleep 0.5
says "Col: counts a tab as the columns it covers" "Ln: 1 Col: 10 |"
$Q send-keys -t t Down; sleep 0.3
char 01                                    # Ctrl+A, start of line
$Q send-keys -t t -N 2 Right; sleep 0.5
says "and counts a wide character as two columns" "Ln: 2 Col: 5 |"

# ---- 21. A line loaded past MAX_LINE_LEN still takes typing ------------
# The 512-byte cap refused every non-ASCII insertion on such a line, so it took
# "X" and not "é"; the cap now only stops a line growing past it from below.
capfix='BEGIN { for (i = 0; i < n; i++) s = s "a"; print s; for (i = 2; i <= 19; i++) print "line " i }'
start "awk -v n=600 '$capfix'" 1.6 "$UTF8"
char 05                                    # Ctrl+E, end of line
$Q send-keys -t t -l "é"; sleep 0.5
char 13                                    # Ctrl+S
check "a line past the cap takes a typed wide character" 602 \
    "$(sed -n 1p "$TMP/buf.txt" | tr -d '\012' | wc -c | tr -d ' ')"

start "awk -v n=511 '$capfix'" 1.6 "$UTF8"
char 05
$Q send-keys -t t -l "é"; sleep 0.5
says "and one under the cap still refuses to grow past it" "Line too long."
char 13
check "leaving that line as it was" 511 \
    "$(sed -n 1p "$TMP/buf.txt" | tr -d '\012' | wc -c | tr -d ' ')"

# ---- 22. A signal reaches an editor that is waiting for a key ----------
# The handler only sets a flag, which the loop checks right after the read,
# but signal() installed that handler with SA_RESTART, so the read resumed and
# the flag went unread until the next keypress: after a closing SIGHUP the
# editor was left running on a terminal nobody was reading.
start "printf 'one\ntwo\n'"
$Q send-keys -t t -l "X"; sleep 0.4
kill -TERM "$(editor_pid)"
sleep 1.2
check "SIGTERM ends an idle editor" 0 "$(alive)"
check "and the modified buffer is saved on the way out" "Xone" "$(saved_line)"

start "printf 'one\ntwo\n'"
kill -TERM "$(editor_pid)"
sleep 1.2
check "SIGTERM ends an editor with nothing to save" 0 "$(alive)"
check "leaving an unmodified file as it was" "one" "$(saved_line)"

# SIGHUP is the one a closing terminal sends.
start "printf 'one\ntwo\n'"
$Q send-keys -t t -l "X"; sleep 0.4
kill -HUP "$(editor_pid)"
sleep 1.2
check "SIGHUP ends the editor too" 0 "$(alive)"
check "and saves the buffer" "Xone" "$(saved_line)"

if [ "$fails" -ne 0 ]; then
    echo "check: $fails failure(s)" >&2
    exit 1
fi
echo "check: all regression checks passed"
