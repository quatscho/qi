# AGENTS.md — qi text editor

## Project Overview

**qi** (pronounced *key*) is a lightweight, ncurses-based terminal text editor written in C. It targets macOS and Linux and emphasises simplicity, low memory use, and support for files of any size.

- **Current version**: 1.1.119
- **License**: GPL v3 (as of v1.1.9; earlier versions are proprietary)
- **Author**: Christopher Camacho
- **Repository**: https://github.com/quatscho/qi

---

## Standing Rules

- **Always bump the version** (`VERSION` constant in `qi.c` and the comment at the top) for every substantive code change, unless the user explicitly says "don't bump this version" — that instruction applies **only to that specific instance**.
- **Always produce a versioned tarball** named `qi-X.Y.Z.tar.gz` that extracts to `qi/` after any change that warrants a new tarball.
- **UTF-8 rule**: The editor is byte-indexed internally. A `utf8_display_width()` helper exists for display-column calculations. When editing any feature that uses `strlen()` for visual-width purposes, convert that call to `utf8_display_width()` as part of the same change.
- **Prompts take UTF-8**: `prompt_input` and `prompt_input_win` read a non-ASCII key with the shared `prompt_read_seq()` before it enters the buffer, so no prompt can hold half a character; Backspace removes one character, and Tab completion ends its prefix on a character boundary. ASCII stays byte-identical.
- **Color pairs** are defined in `color.h` / `color.c` via named constants (e.g. `PAIR_YELLOW`, `PAIR_RED`). Do not use raw `COLOR_PAIR(n)` integers in `qi.c` — always use the named constants.
- **Do not add vertical lines** between the gutter and the text area; the separator is a single `│` character drawn as part of the gutter.

---

## Source File Structure

| File | Purpose |
|---|---|
| `qi.c` | Main editor: globals, rendering, input loop, all editing operations |
| `syntax.c` / `syntax.h` | Syntax highlighting engine; language detection and span generation |
| `tracker.c` / `tracker.h` | Per-line dirty-tracking (marks modified lines yellow) |
| `color.c` / `color.h` | ncurses color-pair initialisation and named constants |
| `Makefile` | Build system; auto-detects Homebrew on macOS |
| `tests/undo_redo.sh` | Regression checks for undo/redo; run with `make check` |
| `tests/regressions.sh` | Regression checks for search limits, wrapped-line motion, tall-line scrolling and UTF-8 editing; run with `make check` |
| `tests/syntax.sh`, `tests/syntax_check.c` | Syntax highlighting checks, engine only; run with `make check` |
| `CHANGELOG.md` | Version history |
| `CHECKLIST.md` | The follow-up list this work is running through, with the version for each finished item |
| `tag_releases.sh` | Helper: creates annotated git tags from version-shaped commit messages |
| `LICENSE` | GPL v3 |
| `README.md` | User-facing build and usage instructions |

**Build command**: `make`
**Check**: `make check` (runs `tests/syntax.sh`, `tests/undo_redo.sh` and `tests/regressions.sh`; the last two need `tmux`)
**Install**: `make install` (to `/usr/local/bin`) or `make install LOCAL=1` (to `~/bin`)
**Sources**: `qi.c tracker.c syntax.c color.c`

---

## Key Constants and Globals (qi.c)

| Symbol | Value / Type | Purpose |
|---|---|---|
| `VERSION` | `"1.1.119"` | Version string shown in title bar and `--version` |
| `TAB_STOP` | 8 | Columns between tab stops, counted from the left edge of the text area |
| `MAX_LINE_LEN` | 512 | Growth cap: `growth_capped()` stops a line still under it from crossing it, while a line already past it keeps taking edits |
| `MAX_UNDO` / `UNDO_CAP` | 500 | Undo/redo ring buffer capacity |
| `UNDO_BUDGET_BYTES` | 32 MB | Cap on the bytes held by both rings together |
| `read_only_mode` | `int` | 1 = read-only; toggled by F3 or `-r` flag |
| `overwrite_mode` | `int` | 1 = overwrite; toggled by Ctrl+X |
| `gutter_visible` | `int` | 1 = show line numbers; toggled by F4 or `-L` flag |
| `syntax_highlight_enabled` | `int` | 1 = syntax on; toggled by F5 |
| `create_backup` | `int` | 1 = create `.bak` before save; set by `-b` flag |
| `trim_trailing` | `int` | 1 = strip trailing spaces and tabs when saving; set by `-t` flag |
| `file_mtime` | `time_t` | mtime captured on load/save; used for external-change detection |
| `got_fatal_signal` | `volatile sig_atomic_t` | Set by SIGTERM/SIGHUP handler; triggers safe exit |
| `clipboard_line` | `char *` | Internal clipboard for cut/copy/paste line operations |

---

## Command-Line Flags

| Flag | Effect |
|---|---|
| `-h` / `--help` | Print usage and exit |
| `-v` / `--version` | Print version and exit |
| `-r` / `--read-only` | Open in read-only mode |
| `-L` / `--no-line-numbers` | Start with gutter hidden |
| `-b` / `--backup` | Create `.bak` backup before each save |
| `-t` / `--trim` | Strip trailing spaces and tabs from every line when saving |
| `+N` or `:N` | Open at line N |

Invoking the binary as `view` or `roqi` also enables read-only mode automatically.

---

## Keybindings

### File Operations
| Key | Action |
|---|---|
| Ctrl+S | Save |
| Alt/Opt+S | Save As |
| Ctrl+O | Open file |
| Ctrl+Q | Quit (prompts if unsaved) |

### Selection
| Key | Action |
|---|---|
| Alt/Opt+V | Mark the cursor, then arrows select |
| Shift+arrows | Extend a selection from the cursor (not in tmux) |
| Shift+Home / Shift+End | Extend a selection to the line ends (not in tmux) |
| Ctrl+C | Copy the selection |
| Ctrl+K | Cut the selection |

### Navigation
| Key | Action |
|---|---|
| Arrow keys | Move cursor |
| Ctrl+T | Jump to top of file |
| Ctrl+B | Jump to bottom of file |
| Ctrl+A | Smart line start (first non-whitespace / column 0 toggle) |
| Ctrl+E / End | End of line |
| Home | Beginning of line |
| PgUp / PgDn | Page up / page down |
| Ctrl+Left / Word-left | Jump word left |
| Ctrl+Right / Word-right | Jump word right |
| Ctrl+G | Go to line number |
| Alt/Opt+B | Jump to matching bracket |

### Editing
| Key | Action |
|---|---|
| Ctrl+N | Duplicate current line |
| Ctrl+D | Delete line(s) interactive (supports `!` for force-delete) |
| Ctrl+K / Ctrl+Shift+K | Cut the selection, or line(s) |
| Ctrl+C | Copy the selection, or line(s) |
| Ctrl+P | Paste line(s) |
| Ctrl+W | Delete word left |
| Alt/Opt+J | Move line down |
| Alt/Opt+K | Move line up |
| Tab | Indent (4 spaces; 1 true tab in Makefiles) |
| Shift+Tab | Dedent |
| Ctrl+X | Toggle overwrite mode |

### Path Completion

In the **Ctrl+O** and **Save As** prompts:

| Key | Action |
|---|---|
| Tab | Complete the name under the cursor against the directory part of the input (the working directory when there is none) |
| ESC | Put the candidate list away (a second ESC cancels the prompt) |

### Search & Replace
| Key | Action |
|---|---|
| Ctrl+F | Find (continues from cursor) |
| Alt/Opt+F | Find backward from the cursor |
| Alt/Opt+N | Find the last query again, in its direction |
| Alt/Opt+C | Toggle case-sensitive matching |
| Alt/Opt+W | Toggle whole-word matching |
| Ctrl+R | Find & Replace (with confirmation prompts) |

### Undo / Redo
| Key | Action |
|---|---|
| Ctrl+U | Undo (up to 500 operations) |
| Ctrl+Y | Redo |

### View Toggles
| Key | Action |
|---|---|
| F3 | Toggle read-only mode |
| F4 | Toggle gutter (line numbers) + col-81 guide |
| F5 | Toggle syntax highlighting |
| F6 | Toggle line wrap (no-wrap scrolls sideways) |

### Help / About
| Key | Action |
|---|---|
| Ctrl+/ | Show help window |
| Alt/Opt+A | Show about window |

---

## Syntax Highlighting

Supported languages (detected by file extension):

| Language | Extensions |
|---|---|
| C / C++ | `.c`, `.h`, `.cpp`, `.hpp`, `.cc` |
| Python | `.py` |
| Shell / Bash / Zsh | `.sh`, `.bash`, `.zsh`, `.ksh`, dotfiles (`.zshrc`, `.bashrc`, etc.) |
| Makefile | `Makefile`, `makefile`, `*.mk` |
| Markdown | `.md`, `.markdown` |
| Lua | `.lua` |
| JavaScript / TypeScript | `.js`, `.ts`, `.jsx`, `.tsx`, `.mjs` |
| Rust | `.rs` |
| PHP | `.php`, `.php3`, `.php4`, `.php5`, `.phtml` |
| CSS | `.css`, `.scss`, `.less` |
| JSON | `.json`, `.jsonc`, `.jsonl` |
| YAML | `.yaml`, `.yml` |
| HTML / XML | `.html`, `.htm`, `.xhtml`, `.xml`, `.svg`, `.xsl`, `.xslt` |
| Go | `.go` |
| SQL | `.sql` |

Toggle with **F5**.

---

## Status Bar Indicators

The status bar (bottom two rows) shows:
- Filename, modified flag (`*`), line count
- `Ln:` / `Col:` cursor position — `Col:` is the display column the cursor is drawn in (`display_pos()`), counted from the left edge of its display row, so a tab counts as the columns it covers and a wide character as two, not as their bytes
- Mode badge: **RO** (read-only, red), **OW** (overwrite, yellow), **RW** (read-write, green)
- Auto-save countdown / last-save time
- Status messages (search results, errors, etc.), which hold the row for `STATUS_MSG_TTL_MS` (4 s) and then give it back to the cursor readout: `draw_screen()` stamps the text the first time it appears and drops it once that has passed, and the main loop wakes every `STATUS_TICK_MS` (500 ms) while a message is up, so a message expires with nobody typing rather than waiting for the next key.

The title bar (top row) shows the current directory path.

---

## Help Window

The help window is a scrollable ncurses popup. The top border uses `ACS_RTEE` (`┤`) and `ACS_LTEE` (`├`) flanking the version string; the bottom border uses the same flanking the copyright string. This is the approved appearance — do not change it to a tab/bump shape.

---

## Notable Implementation Details

- **UTF-8**: `utf8_display_width(str)` uses `wcwidth()` for correct column counting, and `glyph_at()` gives the width and byte length of the single glyph at a byte offset; `take_glyph()` is the step the renderer and the wrapped-line geometry both share, handing back that width and moving to the next display row when the glyph does not fit. `setlocale(LC_ALL, "")` is called at startup. `_XOPEN_SOURCE 700` is defined at the top of `qi.c` to expose `wcwidth()`.
- **UTF-8 cursor motion**: Left and Right step over whole characters — `utf8_seq_len()` gives the length of the sequence under the cursor and Left skips back over continuation bytes — so the cursor never rests inside a multi-byte character, where the next insertion would split it. Word motion (`Ctrl+Left` / `Ctrl+Right`) ends on a boundary for the same reason, since no continuation byte is a space. Backspace removes the character before the cursor (`utf8_prev_start()`) and Delete the character under it; a single byte still goes through `record_char_del()` so ASCII undo records are unchanged, and a longer sequence uses `record_bulk()`, a line snapshot. `Ctrl+W` already deletes a whole run, because its walk only stops on ASCII spaces, which never appear inside a sequence. A click or a row move also lands on a character's first byte.
- **Wrapped-line motion**: a line wider than the text area continues on the rows below it, so motion counts **display rows**, not file lines. `line_display_rows()`, `display_pos()` (byte → row/column) and `byte_at_display()` (row/column → byte) are that geometry; `move_display_rows()` steps the cursor one row at a time holding its screen column, crossing into the previous or next line at the ends. Up/Down move one row, PgUp/PgDn a screenful (`page_display_rows()`, which holds the cursor's screen row so the view moves instead of dragging the cursor to an edge), and Left/Right scroll the view when they walk past its bottom. `cursor_screen_row()` places the cursor in `draw_screen()` and drives `scroll_into_view()`, which keeps three rows of context; the Enter key and the bracket jump call `keep_cursor_in_view(0)` instead, which scrolls by rows and asks for no context. `scroll_row` is the display row of `scroll_y` shown at the top of the text area, so a line taller than the area scrolls within itself: `scroll_view_rows()` moves the view by rows (the scroll wheel uses it too), `draw_screen()` starts that first line at `byte_at_display(scroll_y, scroll_row, 0)`, and the click mapping adds `scroll_row` when it lands on the first visible line. A write to `scroll_y` that moves the top line resets `scroll_row` to 0 (load, centre, line swap, Ctrl+B, which then counts a screen back in rows), so a new top line always starts at its own first row. Each row a line runs past is marked with a dim `>` in the column outside the text area, drawn as the row wraps, so a view scrolled into a tall line marks the row it starts at. A wide glyph whose second column would land in that column wraps before it is drawn, so every row a line runs past is marked and no glyph is split; `line_display_rows()`, `display_pos()` and `byte_at_display()` walk glyphs by that same rule, so a wide glyph at the edge is on the row the cursor is drawn on and the row a click maps to.
- **Undo system**: Ring buffer (`MAX_UNDO = 500`). Operations: `OP_CHAR_INS`, `OP_CHAR_DEL`, `OP_LINE_SPLIT`, `OP_LINE_JOIN`, `OP_BULK`. Character edits are stored as deltas; paste batching groups rapid insertions into one `OP_BULK` record. Every undo and every redo also stores a **whole-buffer snapshot** (`op_from_buffer()`), so a snapshot costs the buffer's size, not the size of the edit. History is bounded twice: 500 entries, and `UNDO_BUDGET_BYTES` (32 MB) of counted bytes across both rings. When the budget is exceeded, `trim_history()` drops the oldest entries of whichever ring holds more bytes — a character edit costs 40 bytes and a snapshot costs the whole buffer, so trimming the small ring first would throw away hundreds of undo steps and free nothing. Small files keep the full 500 steps; a 1 MB buffer keeps roughly 22 snapshots. A snapshot that could not fit the whole budget is never built (`snapshot_bytes()` checks first), so in a file larger than 32 MB **redo is unavailable** — Ctrl+Y says so and names the budget — while undo still works, because its records are per-edit deltas. When `trim_history()` drops records, the status row says so once — for that one frame, in place of the command's own message — rather than on every edit that keeps the ring full, and loading a file starts that over.
- **Path completion**: `prompt_input()` takes a `complete` flag that only Ctrl+O and Save As set. Tab completes the name after the last `/` against that directory: the whole name when it is unique, otherwise the longest common prefix, with up to `PATH_CAND_MAX` candidates listed on the row above the prompt. Directories keep a trailing `/` so the next Tab descends; hidden entries only match when the name starts with `.`; a Tab with no candidate just beeps. The first ESC dismisses a visible list and leaves the prompt standing, a second ESC cancels. A leading `~` (alone or before a slash) is `$HOME` (`expand_home()`): the prompt keeps the short form and only the filesystem sees the expanded path, both while completing and when the name is opened or saved. `~user` is not expanded. A whole path lives in `QI_PATH_MAX` (4096) bytes — `current_filename`, the Open and Save As prompts, and the `.swp`/`.bak` names built from them — and `expand_home()` returns 0 when the result will not fit rather than cutting it short, so a path is never silently shortened into one that names something else. `status_msg` is `QI_STATUS_MAX` (two whole paths plus 64 bytes), because a save message names the file twice when a backup is made; the status row cuts what it draws, not the message.
- **Search highlighting**: `collect_find_hits()` fills `find_hits[]` (up to `MAX_FIND_HITS`, in line/column order) and `draw_screen()` paints them: every hit with `PAIR_FIND`, the current one with `PAIR_FIND_CUR`. `find_step()` walks them for Ctrl+F, for Alt+F (from the last match before the cursor) and for Alt+N (`repeat_find()`, which steps past the one under the cursor and also steps the walk while it is open; either direction wraps, and the accepted hit stays marked); `replace_text()` uses the same list, marks the match it is asking about, and drops a line's hits once that line has been rewritten. Any edit, undo, redo or file load clears them (`clear_find_hits()`); ESC or a cancelled replace clears them without leaving a marker. `find_at()` is the only matcher, so the hit list and `replace_text()` cannot disagree: it honours `find_case_sensitive` and `find_whole_word` (Alt+C and Alt+W, kept for the session), where a whole word needs a non-word byte or the line's edge on both sides. A scan that could not cover everything says so rather than stopping silently: `find_hits_capped` is set when the list filled with lines still unread (or a further match in the last line read), which prints the count as `500+`. Line length is not one of those limits: `find_from()` compares as it scans, so a line loaded longer than `MAX_LINE_LEN` (which only caps growth by typing) is searched to its end, and `replace_text()` rebuilds such a line in a buffer sized for the whole result. `replace_text()` rescans each line itself instead of walking the hit list and, because replacement is **not** capped at 500, the hit list reaches it only as a missing highlight: a match beyond it gets `(not highlighted: past the first 500)` on its confirm line while every match is still replaced.
- **Terminal resize**: ncurses returns `KEY_RESIZE` from `getch()` when the window changes size, and it has already moved `LINES` and `COLS`, so a frame is drawn without a key. That frame kept the old view: a shorter window left the cursor rows below the last one, where it sat until a key moved it, and the status row was painted at the old last row. The main loop calls `redraw_after_resize()` for `KEY_RESIZE` — `clear()` so a taller window keeps no row from the old size, `keep_cursor_in_view(0)`, then `draw_screen()` — and never passes the key to the handlers, so a resize keeps the selection. `prompt_input()` does the same and draws its prompt line again, because the prompt sits on the last row and that row moved; a visible candidate list is dropped and the next Tab fills it again. The help, about and command windows are windows of their own, built once at a size taken from `LINES` and `COLS`, so each of them returns to its build code on `KEY_RESIZE` (`help_build` and `cmd_build` labels, and the outer loop of `show_about_window()`): `popup_after_resize()` deletes the window and paints the frame at the new size, and the box is built again there. The help window keeps its scroll position; the command window keeps its output and the command being typed, which is why `prompt_input_win()` leaves the typed text in `buf` and returns -1 — its caller owns the window, so only the caller can build it again.
- **External file change detection**: `stat()` is called each main loop iteration; if `st_mtime` differs from `file_mtime`, the user is prompted to reload.
- **SIGTERM / SIGHUP**: Handler sets `got_fatal_signal`; the main loop checks it right after `getch()` and saves if modified before exiting. Both are installed with `sigaction()` and no `SA_RESTART`, so the read waiting for a key returns straight away: with `signal()` the read resumed and the flag went unread until the next keypress, leaving an idle editor running after its terminal had gone. Nothing but the main loop read that flag, so an editor sitting in a prompt or a popup never left: every prompt, the match walk, the help and about windows and the command window now read their key through `wait_key()`, which checks the flag after `wgetch()` and then saves, restores the terminal (`restore_terminal()`, which `main()` also ends with) and exits. Its `leaving` flag stops that path from re-entering a prompt the save itself opens, so the save cannot block on a terminal that has gone.
- **Bracketed paste**: Enabled via `\033[?2004h`; `is_pasting` flag suppresses per-character undo records during paste.
- **Selection**: `sel_line`/`sel_start_col` and `sel_end_line`/`sel_end_col` are the two ends of a byte range, the first inclusive and the last exclusive. A mouse selection stays inside one line (double-click a word, triple-click the line); a keyboard one starts at the cursor and runs on with `Shift+arrows` or `Shift+Home/End`, or with `Alt+V`, a mark the plain motions drag along and `Ctrl+C`/`Ctrl+K`/`Esc` end (`sel_mark`) — the shifted arrows never reach an application inside tmux, which binds `Shift+Left`/`Shift+Right` to its windows and, under `screen-256color`, reports no shifted arrows at all. ncurses reports those as `KEY_SLEFT`/`KEY_SRIGHT`, `KEY_SR`/`KEY_SF` and `KEY_SHOME`/`KEY_SEND`, while word motion has its own codes, so `Ctrl+Left`/`Ctrl+Right` still step by words. The first shift key of a run fixes `sel_anchor_*` at the cursor, and later ones keep the earlier end in `sel_line`/`sel_start_col` whichever way the cursor moves, so `Shift+Left` unselects back to the anchor. A key that is not a shift motion drops the selection before its own frame is drawn (`sel_drop`), so a highlight never outlives its cursor. `Ctrl+C` copies the range into `clipboard_line` — the text itself for a range inside one line, every line it covers joined by newlines otherwise — and `Ctrl+K` cuts it, joining what is left of the first line to what follows the last; a one-line clipboard pastes inline, a multi-line one pastes as lines.
- **No-wrap mode**: F6 clears `wrap_long_lines`, and `line_display_rows()` then returns 1 for every line, so the vertical view is one row per line. `display_pos()` and `byte_at_display()` hand the work to `line_display_col()` and `line_byte_at_col()`, which measure a column with tabs counted from the left edge of the line and no row breaks. `scroll_x` is the display column drawn at the left edge of the text area: `draw_screen()` starts every line at `line_byte_at_col(line, scroll_x)`, draws the visible part of a glyph that the edge cuts as blank cells so every later glyph keeps its column, and marks a line that runs past the right edge with the same dim `>` the wrap marker uses. `clamp_scroll_x()` runs at the top of every frame: it keeps the cursor inside the text area, three columns clear of the edges when there is room, and never scrolls past the end of the cursor's line, so no key or jump can leave the cursor off-screen. Lines shorter than `scroll_x` show blank, as the whole area is scrolled together, and a click adds `scroll_x` to the column it maps. A frame clears each continuation row from column 0, so a row that stops being a continuation does not keep the gutter number of the line that was drawn there before.
- **Mouse**: `BUTTON1_PRESSED` for click-to-position; `BUTTON4_PRESSED` / `BUTTON5_PRESSED` for scroll wheel. Terminal native selection requires Shift+click (ncurses captures unmodified mouse events). A click maps through the same geometry as cursor motion (`line_display_rows()` and `byte_at_display()`), so it lands on a wrapped row where Down would and, inside a wide character, on that character's first byte.
- **Backup**: When `-b` is set, `save_to()` copies the existing file to `filename.bak` before writing. Checks for existing `.bak` before overwriting.
- **Tabs**: a tab runs from the left edge of the text area to the next `TAB_STOP`, so its width depends on the column it starts at, and `tab_cells()` is the only place that works it out. The renderer draws that many spaces instead of the tab byte, so the terminal's own tab stops cannot disagree with the geometry; a tab that would cross the wrap column moves whole to the next row as a full stop, which keeps the marker column free. This is what keeps cursor motion, clicks, the wrap marker and find highlighting lined up on tab-indented lines.
- **Trailing whitespace**: `save_file()` writes every line exactly as the buffer holds it. Only `-t` strips trailing spaces and tabs, and it strips them from the buffer as well so the two still agree; before 1.1.95 every save did this silently, which broke Markdown hard breaks and generated files.
- **Saving is atomic**: `write_lines_atomic()` writes the buffer to a temporary file beside the target (`mkstemp()` on `<name>.XXXXXX`), checks every write plus `fflush()`, `fsync()` and `fclose()`, then renames it over the target. Its `trim` flag is the -t rule: `save_to()` passes `trim_trailing` and `auto_save()` passes 0. In 1.1.116 it was two functions, `write_lines_atomic()` and a `write_file_atomic()` wrapper with one caller; 1.1.117 dropped the wrapper. The old file stays whole until the new one is complete, so a full disk or a killed write cannot cut it short; before 1.1.106 `save_to()` opened the target with `"w"`, which cut it to zero bytes first. A failure removes the temporary file, leaves the buffer modified and says `Save failed: <reason>. Nothing was written to '<name>'.` The target is `save_target()`, which follows a symlink so a save through a link updates its file and the link stays. The replaced file keeps its mode; a new file gets `0666 & ~umask`. A directory that refuses new files therefore refuses the save — there is no in-place fallback.
- **Line endings**: `load_file()` records whether the first line ended with CRLF (`file_crlf`), and `write_lines_atomic()` writes that ending back, for a save and for the recovery file alike. The buffer never holds a `\r`; before 1.1.106 every save wrote a bare `\n`, so opening a Windows file and saving it silently rewrote every line. A new file, and a file read with bare LF, keeps LF.
- **Save As changes the name last**: `save_to()` writes the buffer to a named path and returns 1 only when the write landed. `save_file()` calls it with `current_filename`, and `save_as_file()` calls it with the new path; the buffer takes the new name, and `swap_remove()` drops the old file's recovery file, only after that. A Save As that cannot write therefore leaves the old name and its recovery file in place, where before 1.1.114 both were gone and the name pointed at a file that did not exist.
- **Swap recovery**: `swap_name()` names the recovery file `.<name>.swp` **in the file's own directory** (the same name as before for a file in the working directory). Built from the whole path it looked for `.sub/note.txt.swp`, a directory that does not exist, so no recovery file was ever written for a file in a subdirectory and nothing said so. `auto_save()` writes it every 50 edits, writes it with the file's line ending, and says once when it cannot write it. It writes the swap the way a save writes a file (`write_lines_atomic()` with the -t rule off), so a crash or a full disk during the write leaves the recovery file that was already there whole; before 1.1.116 it opened the swap with `"w"`, which cut the old one short and left the next open offering that piece as the work. On open, qi offers recovery; a recovered buffer is marked modified, because its text exists only in the buffer, so a save writes it to the real file and removes the swap file. Only a recovery file **newer** than the file it belongs to is offered (`swap_is_newer()`, which compares the two whole-second modification times and counts a tie as newer): a swap left by an old crash, after the file was saved again, would otherwise put stale text over the newer file on the next save. A tie is the crash that comes straight after a save, in the same second as that save. With no file on disk the swap is the only copy there is, so it is offered.
- **One session per file**: a file has one recovery file, so two sessions on that file wrote the same name and the second put its text over the first one's. `session_lock()` takes an `F_SETLK()` write lock on `.<name>.swp.lock` beside the recovery file and holds the descriptor while qi runs; `claim_file()` sets `session_owner`, and a session that finds the lock taken says `This file is open in another qi session: no recovery file for this one.` and `auto_save()` then writes nothing. `claim_file()` runs when a file is opened, when a Save As gives the buffer a new name, for an untitled buffer at startup, and from `auto_save()` whenever the session holds no lock: a file opened with `-r` takes none, and F3 can turn that session into an editing one, which would otherwise write a shared file that nobody owns. That same retry lets a session have the file once the other one exits. The warning is said once per file load, because a message at every 50th keystroke would bury everything else. The lock has a file of its own because the recovery file is renamed over on every write, and a lock belongs to the file it sits on, not to the name. `session_unlock()` removes that file while the lock is still held, so the name cannot be taken by one session and removed by another, and a file left by a crash is free to take, because the operating system drops the lock with its process. Read-only mode takes no lock and writes no recovery file, so it never keeps a writable session out, and a lock that cannot be made at all leaves recovery working as before. A session that does not own the file writes no recovery file.
- **Gutter width**: Scales dynamically with line count (number of digits + 3 for ` │ ` separator). When `gutter_visible = 0`, all width calculations use full `COLS`.
- **Auto-save**: Periodic auto-save with configurable interval; status bar shows countdown.
- **Makefile tab handling**: Tab key inserts a true `\t` character (not spaces) when editing a file whose name contains `Makefile`.

---

## System-Level Changes (Cloud Computer)

The following packages were installed on this persistent VM during initial setup:

- `build-essential` (gcc, make, etc.) — installed for building qi
- `libncurses-dev` — ncurses development headers required by qi

Installed via: `sudo apt-get install -y build-essential libncurses-dev`

---

## Release Workflow

1. Make changes, bump `VERSION` in `qi.c`.
2. Build: `make`
3. Package: `tar -czf qi-X.Y.Z.tar.gz -C /path/to/parent qi/` (extracts to `qi/`)
4. Commit with message format: `X.Y.Z: description of change`
5. Run `tag_releases.sh` to create annotated git tags, then `git push origin --tags`.
