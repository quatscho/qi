/*
 * qi - A Lightweight Terminal Text Editor
 * Author: Christopher Camacho
 * Version: 1.1.119 (2026)
 * License: GPL version 3
 *
 * A minimalist, ncurses-based text editor featuring dynamic line counting,
 * interactive search and replace, multi-line deletion tools, visual state
 * change tracking, and multi-language syntax highlighting.
 */

#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <strings.h>
#include <ncurses.h>
#include <termios.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <signal.h>
#include <sys/stat.h>
#include <dirent.h>
#include <locale.h>
#include <wchar.h>
#include <errno.h>
#include "tracker.h"
#include "syntax.h"
#include "color.h"

#define MAX_LINE_LEN 512
/* A whole path: current_filename, the Open/Save As prompts, and the .swp and
 * .bak names built from them. Long enough for PATH_MAX everywhere, so a path
 * is never cut into a different file's name. */
#define QI_PATH_MAX 4096
/* A status message can name two paths at once ("Saved to 'A' (backup created:
 * 'A.bak')"), so its buffer holds both whole paths and the words around them.
 * The status row cuts what it draws; the message itself is never cut. */
#define QI_STATUS_MAX (2 * QI_PATH_MAX + 64)
#define CTRL_KEY(k) ((k) & 0x1f)
#define UNDO_CAP 500     /* undo/redo ring-buffer capacity */
#define UNDO_BUDGET_BYTES ((size_t)(32 * 1024 * 1024)) /* history cap, both rings */
#define PASTE_GAP_MS 4.0 /* keys closer together than this are one paste */
#define STATUS_MSG_TTL_MS 4000 /* how long a status message holds the row */
#define STATUS_TICK_MS 500     /* wake interval while one is up, so it expires */
#define VERSION "1.1.119"
#define TAB_STOP 8             /* a tab runs to the next multiple of this */

/* Modified arrows that some terminals report as codes ncurses exposes
 * without a KEY_ macro; the _2 pair is kLFT3/kRIT3 (Alt+arrows). */
#define KEY_WORD_LEFT_1  543
#define KEY_WORD_LEFT_2  545
#define KEY_WORD_RIGHT_1 544
#define KEY_WORD_RIGHT_2 560

/* Define keycodes for ALT/OPT key combos */
#ifndef KEY_ALT_S
#define KEY_ALT_S 0x1fe
#endif
#ifndef KEY_ALT_G
#define KEY_ALT_G 0x1fd
#endif
#ifndef KEY_ALT_V
#define KEY_ALT_V 0x1fc
#endif
#ifndef KEY_ALT_C
#define KEY_ALT_C 0x1fb
#endif
#ifndef KEY_ALT_F
#define KEY_ALT_F 0x1fa
#endif
#ifndef KEY_ALT_N
#define KEY_ALT_N 0x1f9
#endif
#ifndef KEY_ALT_W
#define KEY_ALT_W 0x1f8
#endif

/* BUTTON5_PRESSED is absent from macOS system ncurses 5.7; fall back to
 * BUTTON2_PRESSED so the symbol is always defined. The real registration
 * is handled by ALL_MOUSE_EVENTS in mousemask(). */
#ifndef BUTTON5_PRESSED
#define BUTTON5_PRESSED BUTTON2_PRESSED
#endif

/* Both macOS (Homebrew ncurses) and Linux follow the xterm standard:
 * BUTTON4 = scroll up, BUTTON5 = scroll down. */
#define SCROLL_UP_BTN   BUTTON4_PRESSED
#define SCROLL_DOWN_BTN BUTTON5_PRESSED

/* ---------- Undo/Redo Data Structures ---------- */
typedef enum {
    OP_CHAR_INS,
    OP_CHAR_DEL,
    OP_LINE_SPLIT,
    OP_LINE_JOIN,
    OP_BULK,
} OpType;

typedef struct {
    OpType type;
    int    line;        /* line index at time of operation        */
    int    col;         /* column index (char ops and split/join) */
    char   ch;          /* character (OP_CHAR_INS / OP_CHAR_DEL) */
    char **bulk_lines;  /* heap-allocated array of heap strings   */
    int    bulk_start;
    int    bulk_count;
    int    saved_line;  /* cursor state before operation          */
    int    saved_col;
} UndoOp;

/* ---------- Dynamic Line Storage ---------- */
static char **lines = NULL;   /* heap array of heap strings          */
static int line_cap = 0;      /* allocated slots in lines[]          */
int line_count = 0;           /* active lines                        */

/* ---------- Global State ---------- */
int current_line = 0;
int cursor_x = 0;
int scroll_y = 0;
/* Display row of scroll_y shown at the top of the text area, so a line taller
 * than the window can be scrolled within itself. */
static int scroll_row = 0;
/* 0 = each line takes one row and the view scrolls sideways by scroll_x
 * display columns instead of wrapping (F6). */
static int wrap_long_lines = 1;
static int scroll_x = 0;
char current_filename[QI_PATH_MAX] = "untitled.txt";
char status_msg[QI_STATUS_MAX] = "";
/* What the status row showed last and when that text first appeared: a message
 * holds the row for STATUS_MSG_TTL_MS and then hands it back (draw_screen()). */
static char status_msg_shown[QI_STATUS_MAX] = "";
static double status_msg_at = 0.0;
int is_modified = 0;
int mod_count = 0;
int overwrite_mode = 0;
static int is_pasting = 0;
static int read_only_mode = 0;
int create_backup = 0;
int trim_trailing = 0;   /* -t: strip trailing blanks when saving */

static time_t file_mtime = 0;
/* The file on disk ended its lines with CRLF when it was read, so a save writes
 * them back: opening a Windows file and saving it must not turn every line into
 * a Unix one. A new file, and any file read with bare LF, keeps LF. */
static int file_crlf = 0;
/* The recovery file could not be written and that has been said once. */
static int swap_write_told = 0;
static volatile sig_atomic_t got_fatal_signal = 0;

int match_line = -1;
int match_col  = -1;

static char *clipboard_line = NULL;
static int syntax_highlight_enabled = 1;
static int gutter_visible = 1;

/* ---------- Selection State ---------- */
/* A byte range from sel_start_col on sel_line to sel_end_col on sel_end_line:
 * the first is inclusive, the last exclusive. A mouse selection is always
 * inside one line; a keyboard one starts at the cursor and may run down the
 * buffer. sel_anchor_* is the end that stays still while the cursor moves. */
static int sel_active    = 0;
static int sel_line      = -1;
static int sel_end_line  = -1;
static int sel_start_col = 0;
static int sel_end_col   = 0;
static int sel_anchor_line = -1;
static int sel_anchor_col  = -1;
/* A handled key that did not extend the selection drops it, just before the
 * next frame, so no keystroke ever leaves a stale highlight behind. */
static int sel_drop = 0;
/* Alt+V opens a selection the plain motions extend, for the terminals where
 * the shifted keys never arrive (see the Selection notes in AGENTS.md). */
static int sel_mark = 0;

/* Search highlighting: the hits from the last Ctrl+F or Ctrl+R, so the buffer
 * shows them while stepping through. Every hit is find_hit_len bytes long (the
 * query's length); find_hit_current is the one drawn strongest. */
#define MAX_FIND_HITS 500
static struct { int line, col; } find_hits[MAX_FIND_HITS];
static int find_hit_len = 0;
static int find_hit_count = 0;
static int find_hit_current = -1;
/* Set when a scan could not cover the file: the hit list filled. */
static int find_hits_capped = 0;

static void clear_find_hits(void) {
    find_hit_len = 0;
    find_hit_count = 0;
    find_hit_current = -1;
    find_hits_capped = 0;
}

static UndoOp *undo_buf = NULL;
static int undo_head = 0;
static int undo_count = 0;

static UndoOp *redo_buf = NULL;
static int redo_top = -1;

/* Bytes each ring currently holds.  An undo or redo step stores a copy of the
 * whole buffer, so an entry count alone does not bound memory. */
static size_t undo_bytes = 0;
static size_t redo_bytes = 0;

/* The budget has dropped history that has not been reported yet, and it has
 * been reported for this buffer: the status row says so once, at the drop,
 * rather than on every edit that keeps the ring full. */
static int history_trim_pending = 0;
static int history_trim_told = 0;

/* Function Declarations */
void save_undo_state_single(int line_idx);
void save_undo_state_batch(int start_line, int count);
void undo(void);
void redo_op(void);
void draw_screen(void);
void show_about_window(void);
void show_command_window(const char *prefill);
void save_file(void);
void save_as_file(void);

/* ---------- Signal Handler ---------- */
static void fatal_signal_handler(int sig) {
    (void)sig;
    got_fatal_signal = 1;
}

/* Leave the terminal as the editor found it: bracketed paste off, curses down. */
static void restore_terminal(void) {
    printf("\033[?2004l");
    fflush(stdout);
    endwin();
}

/* One blocking key from a prompt or a popup. The main loop checks
 * got_fatal_signal itself, but it is not running here, so this is where a
 * SIGTERM or SIGHUP would otherwise go unread: the read is interrupted, and
 * the key that comes back is the last thing the editor does. */
static int wait_key(WINDOW *w) {
    /* Set while the editor is leaving, so a prompt that the save itself opens
     * closes at once instead of blocking on a terminal that has gone. */
    static int leaving = 0;
    if (leaving) return 27;
    int ch = wgetch(w);
    if (!got_fatal_signal) return ch;
    leaving = 1;
    if (is_modified && !read_only_mode) save_file();
    restore_terminal();
    exit(0);
}

/* ---------- Viewport / Layout Helpers ---------- */
/* Digits needed to print the highest line number in the gutter. */
static int line_digits(void) {
    int digits = 1, n = line_count;
    while (n >= 10) { n /= 10; digits++; }
    return digits;
}

/* Gutter width in columns: line-number digits plus " | ", or 0 if hidden. */
static int gutter_cols(void) {
    return gutter_visible ? (line_digits() + 3) : 0;
}

/* Usable text columns between the gutter and the last screen column. */
static int text_cols(void) {
    return COLS - 1 - gutter_cols();
}

/* Rows available for the text area (header, separator, status bar and
 * last row occupy the other four). */
static int visible_rows(void) {
    return LINES - 4;
}

static void clamp_cursor_x(void) {
    int len = (int)strlen(lines[current_line]);
    if (cursor_x > len) cursor_x = len;
}

/* MAX_LINE_LEN caps how far an edit may grow a line. A line already at or past
 * it - loaded that way, or built by replace_text() - still takes edits, so the
 * cap only refuses a growth that starts below it. */
static int growth_capped(int len, int grow) {
    return len < MAX_LINE_LEN && len + grow >= MAX_LINE_LEN;
}

static int line_display_rows(int idx);   /* wrapped-line geometry, defined below */
static void scroll_view_rows(int n);

/* Display rows from the top of the view to the end of the file. */
static int rows_to_end(void) {
    int rows = line_display_rows(scroll_y) - scroll_row;
    for (int i = scroll_y + 1; i < line_count; i++) rows += line_display_rows(i);
    return rows;
}

/* Keep the top of the view inside the file, on a row scroll_y has, and never
 * so far down that the rest of the file could not fill the text area.  The
 * fill test has to count rows: a line taller than the area below the top of
 * the view is enough on its own, where a line-count bound would pull the view
 * back and stop the last line scrolling. */
static void clamp_scroll(void) {
    int rows;
    if (scroll_y >= line_count) scroll_y = line_count - 1;
    if (scroll_y < 0) scroll_y = 0;
    rows = line_display_rows(scroll_y);
    if (scroll_row > rows - 1) scroll_row = rows - 1;
    if (scroll_row < 0) scroll_row = 0;

    /* With one row per line the count of lines below already settles this, so
     * the walk only runs near the end of a file, where few lines are left. */
    if (scroll_y > line_count - visible_rows()) {
        while (rows_to_end() < visible_rows() && (scroll_y > 0 || scroll_row > 0))
            scroll_view_rows(-1);
    }
}

/* Scroll so the cursor line sits in the middle of the text area. */
static void center_viewport(void) {
    scroll_y = current_line - (visible_rows() / 2);
    if (scroll_y < 0) scroll_y = 0;
    if (scroll_y > line_count - visible_rows()) scroll_y = line_count - visible_rows();
    if (scroll_y < 0) scroll_y = 0;
    scroll_row = 0;
}

/* ---------- Line Swapping Feature ---------- */
static void swap_line_up(void) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
        return;
    }
    if (current_line <= 0) return;

    save_undo_state_batch(current_line - 1, 2);

    char *tmp = lines[current_line];
    lines[current_line] = lines[current_line - 1];
    lines[current_line - 1] = tmp;

    current_line--;
    is_modified = 1;

    clamp_cursor_x();

    if (current_line < scroll_y) { scroll_y = current_line; scroll_row = 0; }
}

static void swap_line_down(void) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
        return;
    }
    if (current_line >= line_count - 1) return;

    save_undo_state_batch(current_line, 2);

    char *tmp = lines[current_line];
    lines[current_line] = lines[current_line + 1];
    lines[current_line + 1] = tmp;

    current_line++;
    is_modified = 1;

    clamp_cursor_x();

    int max_displayable_lines = LINES - 4;
    if (current_line >= scroll_y + max_displayable_lines) {
        scroll_y = current_line - max_displayable_lines + 1;
        scroll_row = 0;
    }
}

/* ---------- UTF-8 Helpers ---------- */
static int utf8_display_width(const char *s) {
    if (!s) return 0;
    int cols = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        wchar_t wc;
        int bytes;
        if (*p < 0x80) {
            wc = *p; bytes = 1;
        } else if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
            wc = ((*p & 0x1F) << 6) | (p[1] & 0x3F); bytes = 2;
        } else if ((*p & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            wc = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); bytes = 3;
        } else if ((*p & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
            wc = ((*p & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); bytes = 4;
        } else {
            cols++; p++; continue;
        }
        int w = wcwidth(wc);
        cols += (w >= 0) ? w : 1;
        p += bytes;
    }
    return cols;
}

/* Bytes in the UTF-8 sequence whose lead byte this is; 1 for anything else. */
static int utf8_seq_len(unsigned char lead) {
    if ((lead & 0xF8) == 0xF0) return 4;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xE0) == 0xC0) return 2;
    return 1;
}

/* Byte index where the character before `pos` starts. */
static int utf8_prev_start(const char *s, int pos) {
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

/* ---------- Wrapped-line Geometry ---------- */
/* A line wider than the text area continues on the rows below it, so motion
 * has to count display rows, not file lines. A glyph only stays on a row when
 * its whole width fits in the rest of it: one that does not starts the next
 * row, exactly as the renderer draws it. That keeps the column outside the
 * text area free for the wrap marker, and keeps the geometry and the screen
 * in agreement about which row a wide glyph is on. */

/* Width in columns and byte length of the glyph at s[j]. */
static int glyph_at(const char *s, int len, int j, int *clen) {
    int n = utf8_seq_len((unsigned char)s[j]);
    char seq[8];
    int w;
    if (j + n > len) n = len - j;
    memcpy(seq, s + j, n);
    seq[n] = '\0';
    w = utf8_display_width(seq);
    *clen = n;
    return (w < 1) ? 1 : w;   /* a control byte still takes a cell */
}

/* Columns a tab covers when it starts at `cell`. The geometry and the renderer
 * both measure it here, so the two cannot disagree about where it ends. */
static int tab_cells(int cell) {
    return TAB_STOP - (cell % TAB_STOP);
}

/* Advance past the glyph at s[j]: its width in columns, moving to the next row
 * when it does not fit the rest of this one, and its byte length in `clen`. A
 * tab runs to the next tab stop, so its width depends on the column it starts
 * at; one pushed onto the next row starts at column 0 and is a full stop wide. */
static int take_glyph(const char *s, int len, int j, int *row, int *cell, int w, int *clen) {
    int cw = glyph_at(s, len, j, clen);
    if (s[j] == '\t') cw = tab_cells(*cell);
    if (*cell + cw > w) {
        (*row)++;
        *cell = 0;
        if (s[j] == '\t') cw = tab_cells(0);
    }
    return cw;
}

/* Display column of byte `col` with the wrap off: tabs are measured from the
 * left edge of the line, and nothing moves to a second row. */
static int line_display_col(int idx, int col) {
    const char *s = lines[idx];
    int len = (int)strlen(s), j = 0, cell = 0;
    for (; j < col && j < len; ) {
        int clen, cw = glyph_at(s, len, j, &clen);
        if (s[j] == '\t') cw = tab_cells(cell);
        cell += cw;
        j += clen;
    }
    return cell;
}

/* Byte nearest display column `dcol` with the wrap off, or the line's end when
 * that column lies past the text. */
static int line_byte_at_col(int idx, int dcol) {
    const char *s = lines[idx];
    int len = (int)strlen(s), j = 0, cell = 0;
    while (j < len) {
        int clen, cw = glyph_at(s, len, j, &clen);
        if (s[j] == '\t') cw = tab_cells(cell);
        if (cell + cw > dcol) return j;
        cell += cw;
        j += clen;
    }
    return j;
}

static int line_display_rows(int idx) {
    if (!wrap_long_lines) return 1;
    const char *s = lines[idx];
    int len = (int)strlen(s), w = text_cols();
    int j = 0, row = 0, cell = 0;
    if (w < 1) w = 1;
    while (j < len) {
        int clen;
        cell += take_glyph(s, len, j, &row, &cell, w, &clen);
        j += clen;
    }
    return row + 1;
}

/* Display row and column of byte `col` within line `idx`. */
static void display_pos(int idx, int col, int *row, int *dcol) {
    if (!wrap_long_lines) {
        if (row)  *row  = 0;
        if (dcol) *dcol = line_display_col(idx, col);
        return;
    }
    const char *s = lines[idx];
    int len = (int)strlen(s), w = text_cols();
    int j = 0, r = 0, cell = 0;
    if (w < 1) w = 1;
    for (; j < col && j < len; ) {
        int clen, cw = take_glyph(s, len, j, &r, &cell, w, &clen);
        cell += cw;
        if (cell == w) { r++; cell = 0; }   /* a full row ends here */
        j += clen;
    }
    /* The glyph at `col` starts where it fits, not where it would begin. */
    if (j < len) {
        int clen;
        take_glyph(s, len, j, &r, &cell, w, &clen);
    }
    if (row)  *row  = r;
    if (dcol) *dcol = cell;
}

/* Byte index of the character nearest display (row, dcol) in line `idx`, or
 * the end of the line when that position lies past the text. */
static int byte_at_display(int idx, int row, int dcol) {
    if (!wrap_long_lines) return line_byte_at_col(idx, dcol);
    const char *s = lines[idx];
    int len = (int)strlen(s), w = text_cols();
    int j = 0, r = 0, cell = 0;
    if (w < 1) w = 1;
    while (j < len) {
        int clen, cw = take_glyph(s, len, j, &r, &cell, w, &clen);
        if (r > row) break;
        if (r == row && cell + cw > dcol) return j;
        cell += cw;   /* a full row is caught by take_glyph() on the next one */
        j += clen;
    }
    return j;
}

/* Move the cursor `n` display rows (negative = up), holding the screen column
 * so the rows of a wrapped line can be walked. Stops at the file's ends. */
static void move_display_rows(int n) {
    int step = (n < 0) ? -1 : 1;
    for (int k = 0; k < (n < 0 ? -n : n); k++) {
        int row, dcol, target, trow, tdcol;
        display_pos(current_line, cursor_x, &row, &dcol);
        /* Ask for the neighbouring row's byte and believe it only if it really
         * landed there: past a line's last row the answer is the end of the
         * line, which is not a row move at all. */
        target = byte_at_display(current_line, row + step, dcol);
        display_pos(current_line, target, &trow, &tdcol);
        if (trow == row + step) {
            cursor_x = target;
        } else if (step > 0 && current_line < line_count - 1) {
            current_line++;
            cursor_x = byte_at_display(current_line, 0, dcol);
        } else if (step < 0 && current_line > 0) {
            current_line--;
            cursor_x = byte_at_display(current_line, line_display_rows(current_line) - 1, dcol);
        } else {
            break;
        }
    }
}

/* Screen row of the cursor, counted from the first row of the text area.  The
 * view can start part-way down a very tall line, which scroll_row holds. */
static int cursor_screen_row(void) {
    int row = 0, row_in_line;
    for (int i = scroll_y; i < current_line && i < line_count; i++)
        row += line_display_rows(i);
    display_pos(current_line, cursor_x, &row_in_line, NULL);
    return row + row_in_line - scroll_row;
}

/* Move the view by n display rows, negative towards the top of the file: this
 * is what scrolls inside a line taller than the text area. */
static void scroll_view_rows(int n) {
    while (n > 0) {
        if (scroll_row + 1 < line_display_rows(scroll_y)) { scroll_row++; n--; }
        else if (scroll_y < line_count - 1) { scroll_y++; scroll_row = 0; n--; }
        else break;
    }
    while (n < 0) {
        if (scroll_row > 0) { scroll_row--; n++; }
        else if (scroll_y > 0) {
            scroll_y--;
            scroll_row = line_display_rows(scroll_y) - 1;
            n++;
        } else break;
    }
}

/* Bring the cursor back onto a visible row after the view moved on its own,
 * as the scroll wheel does. */
static void pull_cursor_into_view(void) {
    int row = cursor_screen_row();
    if (row < 0) move_display_rows(-row);
    else if (row >= visible_rows()) move_display_rows(visible_rows() - 1 - row);
}

/* Scroll the view until the cursor is inside it, `margin` rows clear of the
 * edges when there is room for them.  A line taller than the area scrolls
 * within itself, so the cursor is never held at the last row the window can
 * show. */
static void keep_cursor_in_view(int margin) {
    int row;
    if (visible_rows() <= 6) margin = 0;
    if (current_line < scroll_y) {
        scroll_y = current_line;
        scroll_row = 0;
    }
    row = cursor_screen_row();
    if (row < margin) scroll_view_rows(row - margin);
    else if (row >= visible_rows() - margin)
        scroll_view_rows(row - (visible_rows() - margin - 1));
    clamp_scroll();
}

/* Cursor motion keeps three rows of context around the cursor. */
static void scroll_into_view(void) { keep_cursor_in_view(3); }

/* The window changed size.  ncurses has already moved LINES and COLS with it
 * and the read came back with KEY_RESIZE, so paint the whole screen again
 * rather than leave rows from the old size, and pull the view back to the
 * cursor: a shorter window can leave it rows below the last one. */
static void redraw_after_resize(void) {
    clear();
    keep_cursor_in_view(0);
    draw_screen();
}

/* The size changed under a popup.  Its window was built from the old LINES and
 * COLS, so drop it and paint the frame at the new size; the caller builds the
 * box again. */
static void popup_after_resize(WINDOW *w) {
    delwin(w);
    redraw_after_resize();
}

/* With the wrap off the view scrolls sideways instead of down: keep the cursor
 * inside the text area, three columns clear of the edges when there is room,
 * without scrolling past the end of its line. Every frame calls this, so no
 * key or jump can leave the cursor off the right edge. */
static void clamp_scroll_x(void) {
    if (wrap_long_lines || text_cols() < 2) { scroll_x = 0; return; }
    int margin = (text_cols() > 12) ? 3 : 0;
    int dcol, width;
    display_pos(current_line, cursor_x, NULL, &dcol);
    width = line_display_col(current_line, (int)strlen(lines[current_line]));

    if (dcol - scroll_x < margin) scroll_x = dcol - margin;
    else if (dcol - scroll_x > text_cols() - margin - 1)
        scroll_x = dcol - (text_cols() - margin - 1);

    if (scroll_x > width - text_cols() + 1) scroll_x = width - text_cols() + 1;
    if (scroll_x < 0) scroll_x = 0;
}

/* Page by display rows, holding the cursor's screen row so a page moves the
 * view rather than dragging the cursor to an edge. */
static void page_display_rows(int rows) {
    int before = cursor_screen_row();
    int after;
    move_display_rows(rows);
    after = cursor_screen_row();
    scroll_view_rows(after - before);
    clamp_scroll();
    after = cursor_screen_row();
    if (after < 0 || after >= visible_rows()) scroll_into_view();
}

/* ---------- Memory & Line Management ---------- */
static int ensure_capacity(int need) {
    if (need <= line_cap) return 1;
    int new_cap = line_cap ? line_cap * 2 : 256;
    while (new_cap < need) new_cap *= 2;
    char **tmp = realloc(lines, new_cap * sizeof(char *));
    if (!tmp) return 0;
    lines = tmp;
    for (int i = line_cap; i < new_cap; i++) lines[i] = NULL;
    line_cap = new_cap;
    return 1;
}

static char *xstrdup(const char *s) {
    char *p = strdup(s);
    return p ? p : strdup("");
}

/* Guarantee at least one (blank) line so rendering never dereferences NULL. */
static void ensure_one_line(void) {
    if (line_count > 0) return;
    ensure_capacity(1);
    lines[0] = xstrdup("");
    line_count = 1;
}

static void set_line(int i, const char *s) {
    free(lines[i]);
    lines[i] = xstrdup(s);
}

static int insert_line_at(int i, const char *s) {
    if (!ensure_capacity(line_count + 1)) return 0;
    memmove(&lines[i + 1], &lines[i], (line_count - i) * sizeof(char *));
    lines[i] = NULL;
    set_line(i, s);
    line_count++;
    return 1;
}

static void remove_line_at(int i) {
    free(lines[i]);
    memmove(&lines[i], &lines[i + 1], (line_count - i - 1) * sizeof(char *));
    lines[line_count - 1] = NULL;
    line_count--;
}

/* ---------- Interactive Input Helper ---------- */
/* ---------- Path completion (Ctrl+O and Save As) ---------- */

#define PATH_CAND_MAX 128
#define PATH_NAME_MAX 256
/* A candidate is a name, the '/' that marks a directory and the NUL. */
#define PATH_CAND_LEN (PATH_NAME_MAX + 1)

static char path_cands[PATH_CAND_MAX][PATH_CAND_LEN];
static int path_cands_visible = 0;

/* Candidates live on the row above the prompt, whose normal contents (the
 * status bar) the next draw_screen() restores. */
static void hide_path_cands(void) {
    if (!path_cands_visible) return;
    path_cands_visible = 0;
    move(LINES - 2, 0);
    clrtoeol();
    refresh();
}

/* Split buf where the name being completed starts: dir keeps its trailing
 * slash (or is empty), name points into buf. */
static void split_path(const char *buf, char *dir, size_t dir_size,
                       const char **name) {
    const char *slash = strrchr(buf, '/');
    if (slash) {
        size_t n = (size_t)(slash - buf) + 1;
        if (n >= dir_size) n = dir_size - 1;
        memcpy(dir, buf, n);
        dir[n] = '\0';
        *name = slash + 1;
    } else {
        dir[0] = '\0';
        *name = buf;
    }
}

/* A leading ~ (alone or before a slash) is $HOME; ~user is left alone. The
 * prompt keeps the short form, everything that touches the filesystem uses
 * this. Returns 0, with `out` empty, when the result would not fit: a path is
 * refused rather than cut short into one that names something else. */
static int expand_home(const char *path, char *out, size_t out_size) {
    const char *home = NULL;
    if (path[0] == '~' && (path[1] == '\0' || path[1] == '/')) {
        home = getenv("HOME");
        if (home && !home[0]) home = NULL;
    }
    int n = home ? snprintf(out, out_size, "%s%s", home, path + 1)
                 : snprintf(out, out_size, "%s", path);
    if (n < 0 || (size_t)n >= out_size) {
        out[0] = '\0';
        return 0;
    }
    return 1;
}

static int path_cand_cmp(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}

/* Entries of dir (the working directory when dir is empty) that start with
 * name, sorted; directories keep a trailing '/'. Hidden entries only show when
 * the name starts with '.', as in a shell. */
static int collect_path_cands(const char *dir, const char *name) {
    char real[QI_PATH_MAX];
    if (!expand_home(dir, real, sizeof(real))) return 0;
    DIR *d = opendir(real[0] ? real : ".");
    if (!d) return 0;

    int found = 0;
    size_t nlen = strlen(name);
    struct dirent *ent;
    while (found < PATH_CAND_MAX && (ent = readdir(d)) != NULL) {
        const char *nm = ent->d_name;
        if (nm[0] == '.' && name[0] != '.') continue;
        if (strncmp(nm, name, nlen) != 0) continue;

        size_t nmlen = strlen(nm);
        if (nmlen >= PATH_NAME_MAX) continue; /* longer than a name can be on disk */

        /* Joined by hand rather than with a format string: d_name is 256
         * bytes on Linux and 1024 on macOS, so no %s argument can be proved
         * to fit.  This is the expanded directory plus a name and its NUL, so
         * nothing is cut short before stat() sees it. */
        char full[sizeof(real) + PATH_NAME_MAX];
        struct stat st;
        size_t rlen = strlen(real);
        memcpy(full, real, rlen);
        memcpy(full + rlen, nm, nmlen + 1);
        int is_dir = (stat(full, &st) == 0 && S_ISDIR(st.st_mode));

        char *cand = path_cands[found];
        memcpy(cand, nm, nmlen);
        if (is_dir) cand[nmlen++] = '/';
        cand[nmlen] = '\0';
        found++;
    }
    closedir(d);
    qsort(path_cands, (size_t)found, sizeof(path_cands[0]), path_cand_cmp);
    return found;
}

/* Complete the name under the cursor in buf; returns the new length. Inserts
 * the whole name when it is unique, otherwise the longest common prefix of the
 * candidates and lists them above the prompt. */
static int complete_path(char *buf, size_t buf_size, int idx) {
    if (idx == 1 && buf[0] == '~' && idx + 1 < (int)buf_size - 1) {
        /* Tab on a bare ~ descends into the home directory. */
        buf[1] = '/';
        buf[2] = '\0';
        idx = 2;
    }

    char dir[QI_PATH_MAX];
    const char *name;
    split_path(buf, dir, sizeof(dir), &name);

    int before = idx - (int)strlen(name);
    int found = collect_path_cands(dir, name);
    if (found == 0) {
        beep();
        return idx;
    }

    char ins[PATH_CAND_LEN];
    snprintf(ins, sizeof(ins), "%s", path_cands[0]);
    if (found > 1) {
        for (int c = 1; c < found; c++) {
            size_t k = 0;
            while (ins[k] && path_cands[c][k] && ins[k] == path_cands[c][k]) k++;
            ins[k] = '\0';
        }
        /* Names are compared byte by byte, so the shared prefix can stop in
         * the middle of a character; end it at the last whole one. */
        int p = 0, len = (int)strlen(ins);
        while (p < len) {
            int n = utf8_seq_len((unsigned char)ins[p]);
            if (p + n > len) { ins[p] = '\0'; break; }
            p += n;
        }
    }

    if (before + (int)strlen(ins) < (int)buf_size - 1) {
        memcpy(buf + before, ins, strlen(ins) + 1);
        idx = before + (int)strlen(ins);
    }

    if (found == 1) {
        hide_path_cands();
        return idx;
    }

    char line[2048];
    int n = snprintf(line, sizeof(line), "Tab:");
    for (int c = 0; c < found; c++) {
        if (n + (int)strlen(path_cands[c]) + 1 > COLS - 1) {
            snprintf(line + n, sizeof(line) - (size_t)n, " ...");
            break;
        }
        n += snprintf(line + n, sizeof(line) - (size_t)n, " %s", path_cands[c]);
    }
    move(LINES - 2, 0);
    clrtoeol();
    mvaddnstr(LINES - 2, 0, line, COLS - 1);
    path_cands_visible = 1;
    refresh();
    return idx;
}

/* The prompt and what has been typed, redrawn as one row: a completed name may
 * hold UTF-8, whose byte length is not its width. */
static void draw_prompt_line(const char *prompt, const char *buf) {
    move(LINES - 1, 0);
    clrtoeol();
    mvprintw(LINES - 1, 0, "%s%s", prompt, buf);
    refresh();
}

/* Read the rest of a character whose lead byte is `lead`, keeping the bytes in
 * `out` until the whole sequence is in hand.  Returns its length, or 0 when a
 * continuation byte was missing (nothing is stored then), so no prompt can end
 * up holding half a character.  Both prompt readers use this. */
static int prompt_read_seq(WINDOW *w, int lead, char *out) {
    int n = utf8_seq_len((unsigned char)lead);
    if (n < 2) return 0;

    out[0] = (char)lead;
    nodelay(w, TRUE);
    for (int i = 1; i < n; i++) {
        int c = wgetch(w);
        if (c == ERR || (c & 0xC0) != 0x80) { nodelay(w, FALSE); return 0; }
        out[i] = (char)c;
    }
    nodelay(w, FALSE);
    return n;
}

/* complete enables Tab path completion, for prompts that take a filename. */
static int prompt_input(const char *prompt, char *buf, size_t buf_size,
                        int digits_only, int complete) {
    int idx = 0;
    buf[0] = '\0';

    noecho();
    draw_prompt_line(prompt, "");

    while (idx < (int)buf_size - 1) {
        int ch = wait_key(stdscr);
        /* The window changed size under the prompt.  The candidate list went
         * with the old screen, so the next Tab fills it again. */
        if (ch == KEY_RESIZE) {
            path_cands_visible = 0;
            redraw_after_resize();
            draw_prompt_line(prompt, buf);
            continue;
        }
        if (ch == 27) {
            /* Intercept bracketed paste mode sequences */
            nodelay(stdscr, TRUE);
            int next1 = getch();
            if (next1 == '[') {
                int next2 = getch();
                if (next2 == '2') {
                    int seq_char;
                    while ((seq_char = getch()) != ERR && seq_char != '~');
                    nodelay(stdscr, FALSE);
                    continue;
                }
                if (next2 != ERR) ungetch(next2);
            }
            if (next1 != ERR) ungetch(next1);
            nodelay(stdscr, FALSE);

            if (path_cands_visible) {
                /* The first ESC puts the candidates away; the prompt stays. */
                hide_path_cands();
                draw_prompt_line(prompt, buf);
                continue;
            }
            status_msg[0] = '\0';
            return 0; /* ESC pressed */
        } else if (ch == 10 || ch == 13) {
            hide_path_cands();
            break;
        } else if (ch == '\t' && complete) {
            int completed = complete_path(buf, buf_size, idx);
            if (completed != idx) {
                idx = completed;
                draw_prompt_line(prompt, buf);
            }
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (idx > 0) {
                /* One character, not one byte. */
                idx = utf8_prev_start(buf, idx);
                buf[idx] = '\0';
            }
            hide_path_cands();
            draw_prompt_line(prompt, buf);
        } else if (!digits_only && ch >= 0xC0 && ch <= 0xFF) {
            /* A non-ASCII character reaches getch() one byte at a time, so it
             * is read whole before it can enter a search or a path. */
            char seq[4];
            int seq_len = prompt_read_seq(stdscr, ch, seq);
            if (seq_len > 0 && idx + seq_len < (int)buf_size - 1) {
                memcpy(buf + idx, seq, (size_t)seq_len);
                idx += seq_len;
                buf[idx] = '\0';
                hide_path_cands();
                draw_prompt_line(prompt, buf);
            }
        } else if (digits_only ? isdigit((unsigned char)ch) : (ch >= 32 && ch <= 126)) {
            buf[idx++] = (char)ch;
            buf[idx] = '\0';
            hide_path_cands();
            draw_prompt_line(prompt, buf);
        }
    }
    hide_path_cands();
    return (strlen(buf) > 0);
}

/* ---------- Undo / Redo System ---------- */
static void free_op(UndoOp *op) {
    if (op->bulk_lines) {
        for (int i = 0; i < op->bulk_count; i++) free(op->bulk_lines[i]);
        free(op->bulk_lines);
        op->bulk_lines = NULL;
    }
}

/* What it costs to hold count lines: the record, their pointers and the text. */
static size_t lines_bytes(char **l, int count) {
    size_t n = sizeof(UndoOp) + (size_t)count * sizeof(char *);
    for (int i = 0; i < count; i++) n += strlen(l[i]) + 1;
    return n;
}

/* What an operation holds. */
static size_t op_bytes(const UndoOp *op) {
    return op->bulk_lines ? lines_bytes(op->bulk_lines, op->bulk_count)
                          : sizeof(UndoOp);
}

/* Free an operation and take it off its ring's byte count. */
static void drop_op(UndoOp *op, size_t *held) {
    *held -= op_bytes(op);
    free_op(op);
}

/* Oldest entries are at undo_head and redo_buf[0]; both rings advance forward
 * from there, so dropping from the front loses the furthest-away state. */
static void undo_drop_oldest(void) {
    drop_op(&undo_buf[undo_head], &undo_bytes);
    undo_head = (undo_head + 1) % UNDO_CAP;
    undo_count--;
}

static void redo_drop_oldest(void) {
    drop_op(&redo_buf[0], &redo_bytes);
    memmove(&redo_buf[0], &redo_buf[1], redo_top * sizeof(UndoOp));
    redo_top--;
}

/* Drop history until both rings fit the budget.  Entries come from whichever
 * ring holds more bytes: a character edit costs 40 bytes and a snapshot the
 * whole buffer, so trimming the small ring first would throw away hundreds of
 * undo steps and free nothing.  The one entry left is never dropped, so a
 * snapshot larger than the whole budget still undoes. */
static void trim_history(void) {
    int dropped = 0;
    while (undo_bytes + redo_bytes > UNDO_BUDGET_BYTES &&
           undo_count + redo_top + 1 > 1) {
        if (redo_top >= 0 && (undo_count <= 1 || redo_bytes > undo_bytes))
            redo_drop_oldest();
        else
            undo_drop_oldest();
        dropped = 1;
    }
    if (dropped && !history_trim_told) history_trim_pending = 1;
}

/* A new edit makes any pending redo history unreachable. */
static void redo_clear(void) {
    for (int i = 0; i <= redo_top; i++) drop_op(&redo_buf[i], &redo_bytes);
    redo_top = -1;
}

/* Add an operation to the undo ring, leaving the redo history alone. */
static void push_undo_raw(UndoOp *op) {
    if (undo_count == UNDO_CAP) undo_drop_oldest();
    int slot = (undo_head + undo_count) % UNDO_CAP;
    undo_buf[slot] = *op;
    undo_count++;
    undo_bytes += op_bytes(&undo_buf[slot]);
    trim_history();
}

/* A new edit makes any pending redo history unreachable. */
static void push_undo(UndoOp *op) {
    clear_find_hits();
    redo_clear();
    push_undo_raw(op);
}

static void record_char_ins(int line, int col, char ch) {
    UndoOp op = {0};
    op.type = OP_CHAR_INS;
    op.line = line; op.col = col; op.ch = ch;
    op.saved_line = current_line; op.saved_col = cursor_x;
    push_undo(&op);
}

static void record_char_del(int line, int col, char ch) {
    UndoOp op = {0};
    op.type = OP_CHAR_DEL;
    op.line = line; op.col = col; op.ch = ch;
    op.saved_line = current_line; op.saved_col = cursor_x;
    push_undo(&op);
}

static void record_line_split(int line, int col) {
    UndoOp op = {0};
    op.type = OP_LINE_SPLIT;
    op.line = line; op.col = col;
    op.saved_line = current_line; op.saved_col = cursor_x;
    push_undo(&op);
}

static void record_line_join(int line, int col, const char *tail) {
    UndoOp op = {0};
    op.type = OP_LINE_JOIN;
    op.line = line; op.col = col;
    op.bulk_lines = malloc(sizeof(char *));
    if (op.bulk_lines) { op.bulk_lines[0] = xstrdup(tail); op.bulk_count = 1; }
    op.saved_line = current_line; op.saved_col = cursor_x;
    push_undo(&op);
}

static void record_bulk(int start, int count) {
    if (count <= 0) return;
    UndoOp op = {0};
    op.type = OP_BULK;
    op.bulk_start = start;
    op.bulk_count = count;
    op.bulk_lines = malloc(count * sizeof(char *));
    if (!op.bulk_lines) return;
    for (int i = 0; i < count; i++)
        op.bulk_lines[i] = xstrdup(lines[start + i]);
    op.saved_line = current_line; op.saved_col = cursor_x;
    push_undo(&op);
}

/* Record the deletion of `nbytes` at col. A single byte keeps its cheap
 * per-character record; a longer sequence needs a line snapshot, because
 * per-byte OP_CHAR_DEL records do not compose over a multi-byte range. */
static void record_delete(int line, int col, int nbytes) {
    if (nbytes == 1) record_char_del(line, col, lines[line][col]);
    else record_bulk(line, 1);
}

void save_undo_state_single(int line_idx) { record_bulk(line_idx, 1); }
void save_undo_state_batch(int start_line, int count) { record_bulk(start_line, count); }

/* Fill op with a copy of the whole buffer; the caller owns the strings. */
static void op_from_buffer(UndoOp *op, int saved_ln, int saved_cx) {
    memset(op, 0, sizeof(UndoOp));
    op->type       = OP_BULK;
    op->bulk_start = 0;
    op->bulk_count = line_count;
    op->saved_line = saved_ln;
    op->saved_col  = saved_cx;
    op->bulk_lines = malloc(line_count * sizeof(char *));
    if (op->bulk_lines)
        for (int i = 0; i < line_count; i++)
            op->bulk_lines[i] = xstrdup(lines[i]);
}

/* What a snapshot of the whole buffer would cost, without building it. */
static size_t snapshot_bytes(void) { return lines_bytes(lines, line_count); }

static void push_redo_snapshot(int saved_ln, int saved_cx) {
    /* A snapshot larger than the whole budget can never be kept: it would be
     * dropped as soon as trim_history() saw it, so copying the buffer is
     * wasted work and, on a large file, a wasted copy of it in memory. */
    if (snapshot_bytes() > UNDO_BUDGET_BYTES) return;
    if (redo_top >= UNDO_CAP - 1) redo_drop_oldest();
    redo_top++;
    op_from_buffer(&redo_buf[redo_top], saved_ln, saved_cx);
    redo_bytes += op_bytes(&redo_buf[redo_top]);
    trim_history();
}

void undo(void) {
    if (read_only_mode) { snprintf(status_msg, sizeof(status_msg), "Cannot undo in Read-Only mode!"); return; }
    if (undo_count == 0) { snprintf(status_msg, sizeof(status_msg), "Nothing to undo!"); return; }

    int slot = (undo_head + undo_count - 1) % UNDO_CAP;
    UndoOp *op = &undo_buf[slot];

    push_redo_snapshot(current_line, cursor_x);

    switch (op->type) {
    case OP_CHAR_INS:
        if (op->line < line_count) {
            int len = (int)strlen(lines[op->line]);
            if (op->col < len)
                memmove(lines[op->line] + op->col,
                        lines[op->line] + op->col + 1,
                        len - op->col);
        }
        break;
    case OP_CHAR_DEL:
        if (op->line < line_count) {
            int len = (int)strlen(lines[op->line]);
            char *nl = malloc(len + 2);
            if (nl) {
                memcpy(nl, lines[op->line], op->col);
                nl[op->col] = op->ch;
                memcpy(nl + op->col + 1, lines[op->line] + op->col, len - op->col + 1);
                free(lines[op->line]); lines[op->line] = nl;
            }
        }
        break;
    case OP_LINE_SPLIT:
        if (op->line + 1 < line_count) {
            int a_len = (int)strlen(lines[op->line]);
            int b_len = (int)strlen(lines[op->line + 1]);
            char *merged = malloc(a_len + b_len + 1);
            if (merged) {
                memcpy(merged, lines[op->line], a_len);
                memcpy(merged + a_len, lines[op->line + 1], b_len + 1);
                free(lines[op->line]); lines[op->line] = merged;
                remove_line_at(op->line + 1);
            }
        }
        break;
    case OP_LINE_JOIN:
        if (op->line < line_count && op->bulk_lines) {
            char *head = xstrdup(lines[op->line]);
            head[op->col] = '\0';
            free(lines[op->line]); lines[op->line] = head;
            insert_line_at(op->line + 1, op->bulk_lines[0]);
        }
        break;
    case OP_BULK: {
        int bs = op->bulk_start, bc = op->bulk_count;
        while (line_count > bs) remove_line_at(line_count - 1);
        for (int i = 0; i < bc; i++) {
            ensure_capacity(line_count + 1);
            lines[line_count] = xstrdup(op->bulk_lines[i]);
            line_count++;
        }
        ensure_one_line();
        break;
    }
    }

    current_line = op->saved_line;
    cursor_x    = op->saved_col;
    if (current_line >= line_count) current_line = line_count - 1;
    if (current_line < 0) current_line = 0;
    clamp_cursor_x();

    drop_op(op, &undo_bytes);
    undo_count--;

    is_modified = 1;
    clear_find_hits();
    snprintf(status_msg, sizeof(status_msg), "Undo performed.");
}

void redo_op(void) {
    if (read_only_mode) { snprintf(status_msg, sizeof(status_msg), "Cannot redo in Read-Only mode!"); return; }
    if (redo_top < 0) {
        /* A buffer larger than the whole budget can never keep a snapshot
         * (push_redo_snapshot() skips it), so redo is gone for good: say why. */
        if (snapshot_bytes() > UNDO_BUDGET_BYTES)
            snprintf(status_msg, sizeof(status_msg),
                     "Nothing to redo: this buffer is over the 32 MB budget.");
        else
            snprintf(status_msg, sizeof(status_msg), "Nothing to redo!");
        return;
    }
    UndoOp *op = &redo_buf[redo_top];

    /* Record the state redo is about to replace, so undo can come back to it.
     * Unlike a redo snapshot this one is not necessarily dropped: it can end up
     * the only entry left.  push_undo_raw() keeps the rest of the redo history
     * intact and runs after the redo is applied: trim_history() can evict from
     * the redo ring, which would move the entry `op` points at. */
    UndoOp back;
    op_from_buffer(&back, current_line, cursor_x);

    int bs = op->bulk_start, bc = op->bulk_count;
    while (line_count > bs) remove_line_at(line_count - 1);
    if (op->bulk_lines) {
        for (int i = 0; i < bc; i++) {
            ensure_capacity(line_count + 1);
            lines[line_count] = xstrdup(op->bulk_lines[i]);
            line_count++;
        }
    }
    ensure_one_line();

    current_line = op->saved_line;
    cursor_x    = op->saved_col;
    if (current_line >= line_count) current_line = line_count - 1;
    if (current_line < 0) current_line = 0;
    clamp_cursor_x();

    drop_op(op, &redo_bytes);
    redo_top--;
    if (back.bulk_lines) push_undo_raw(&back);
    is_modified = 1;
    clear_find_hits();
    snprintf(status_msg, sizeof(status_msg), "Redo performed.");
}

/* ---------- File I/O ---------- */
/* The recovery file belongs to its file: ".<name>.swp" in the file's own
 * directory, so a crash leaves it where the next open of that file looks for
 * it. Built from the whole path it named a directory that does not exist. */
static int swap_name(const char *file, char *out, size_t outsz) {
    const char *slash = strrchr(file, '/');
    int n;
    if (slash)
        n = snprintf(out, outsz, "%.*s.%s.swp", (int)(slash - file) + 1, file, slash + 1);
    else
        n = snprintf(out, outsz, ".%s.swp", file);
    return n > 0 && (size_t)n < outsz;
}

/* Remove the recovery file that belongs to 'file', when its name fits. */
static void swap_remove(const char *file) {
    char swp[QI_PATH_MAX + 8];
    if (swap_name(file, swp, sizeof(swp)))
        unlink(swp);
}

/* One session per file. A file has one recovery file, so two sessions on that
 * file wrote the same name: the second put its text over the first one's, and a
 * crash then left whichever wrote last. A lock file beside the recovery file
 * says which session owns the file: the first one to open it takes the lock,
 * and a session that finds it taken writes no recovery file and says so. The
 * lock has a file of its own because the recovery file is renamed over on every
 * write, and a lock belongs to the file it sits on, not to the name. */
static int session_lock_fd = -1;
static char session_lock_path[QI_PATH_MAX + 16];
static int session_owner = 1;   /* 1 = this session may write the recovery file */
static int session_told = 0;    /* the warning about another session was said */

/* Drop this session's lock. The name goes while the lock is still held: a
 * session that started between the two steps would otherwise lock a file about
 * to be removed, and the next one would take a new file of that name. */
static void session_unlock(void) {
    if (session_lock_fd < 0) return;
    unlink(session_lock_path);
    close(session_lock_fd);
    session_lock_fd = -1;
    session_lock_path[0] = '\0';
}

/* Take the lock for 'file'. Returns 1 when this session holds it, 0 when
 * another one does. A lock that cannot be made at all also answers 1: there is
 * nothing to compare then, and recovery carries on as it did before. */
static int session_lock(const char *file) {
    char name[QI_PATH_MAX + 16];
    /* Room for ".lock" after the recovery file's own name. */
    if (!swap_name(file, name, sizeof(name) - 5)) return 1;
    strcat(name, ".lock");
    if (session_lock_fd >= 0 && strcmp(name, session_lock_path) == 0) return 1;
    session_unlock();
    int fd = open(name, O_RDWR | O_CREAT, 0600);
    if (fd < 0) return 1;
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    if (fcntl(fd, F_SETLK, &fl) != 0) {
        close(fd);
        return 0;
    }
    session_lock_fd = fd;
    snprintf(session_lock_path, sizeof(session_lock_path), "%s", name);
    return 1;
}

/* Settle who owns the file, and say once when it is another session: the
 * warning comes before this one writes anything to the shared recovery file,
 * and a message at every 50th keystroke would bury everything else. */
static void claim_file(const char *file) {
    session_owner = session_lock(file);
    if (session_owner || session_told) return;
    snprintf(status_msg, sizeof(status_msg),
             "This file is open in another qi session: no recovery file for this one.");
    session_told = 1;
}

/* Is the recovery file newer than the file it belongs to? Only then does it
 * hold work the file has not got: a swap left by an old crash, after the file
 * was saved again, would take the newer text away from the save that follows
 * it. With no file on disk the swap is the only copy there is.  Both times are
 * whole seconds, and a tie offers the swap: a crash straight after a save
 * lands in the same second as that save. */
static int swap_is_newer(const char *file, const char *swp) {
    struct stat fs, ss;
    if (stat(swp, &ss) != 0) return 0;
    if (stat(file, &fs) != 0) return 1;
    return ss.st_mtime >= fs.st_mtime;
}

/* The path a save should replace: the file a symlink points at, when there is
 * one, so writing through a link updates its target instead of replacing the
 * link with a plain file. */
static const char *save_target(const char *path, char *resolved, size_t n) {
    struct stat st;
    /* realpath() writes up to PATH_MAX bytes; QI_PATH_MAX is that size. */
    if (n < QI_PATH_MAX) return path;
    if (stat(path, &st) == 0 && realpath(path, resolved))
        return resolved;
    return path;
}

/* Write every line to a temporary file beside the target, then rename it over
 * the target. The old file is left whole until the new one is complete, so a
 * full disk or a killed write cannot cut it short. 'trim' is the -t rule and
 * changes the buffer as it writes; a save of a file asks for trim_trailing and
 * the recovery file asks for 0, because it must hold the text as it stands.
 * Returns 0, or -1 with the reason in err. A recovery file's name is longer
 * than a path, which is why the temporary name has room for both. */
static int write_lines_atomic(const char *path, int trim, char *err, size_t errsz) {
    char tmp[QI_PATH_MAX + 16];
    if (strlen(path) + 7 >= sizeof(tmp)) {
        snprintf(err, errsz, "the path is too long");
        return -1;
    }
    snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);

    int fd = mkstemp(tmp);
    if (fd < 0) {
        snprintf(err, errsz, "%s", strerror(errno));
        return -1;
    }

    /* Keep the mode of the file being replaced; a new file gets what the umask
     * allows, as fopen() would have given it. */
    struct stat st;
    if (stat(path, &st) == 0) {
        fchmod(fd, st.st_mode & 07777);
    } else {
        mode_t m = umask(0);
        umask(m);
        fchmod(fd, 0666 & ~m);
    }

    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        int why = errno;
        close(fd);
        unlink(tmp);
        snprintf(err, errsz, "%s", strerror(why));
        return -1;
    }

    const char *eol = file_crlf ? "\r\n" : "\n";
    int failed = 0, why = 0;
    for (int i = 0; i < line_count; i++) {
        if (trim) {
            int len = strlen(lines[i]);
            while (len > 0 && (lines[i][len-1] == ' ' || lines[i][len-1] == '\t'))
                lines[i][--len] = '\0';
        }
        if (fputs(lines[i], fp) == EOF || fputs(eol, fp) == EOF) {
            failed = 1; why = errno; break;
        }
    }
    if (!failed && fflush(fp) != 0) { failed = 1; why = errno; }
    if (!failed && fsync(fileno(fp)) != 0) { failed = 1; why = errno; }
    if (fclose(fp) != 0 && !failed) { failed = 1; why = errno; }
    if (failed) {
        unlink(tmp);
        snprintf(err, errsz, "%s", why ? strerror(why) : "the write failed");
        return -1;
    }
    if (rename(tmp, path) != 0) {
        why = errno;
        unlink(tmp);
        snprintf(err, errsz, "%s", strerror(why));
        return -1;
    }
    return 0;
}

void load_file(const char *filename) {
    if (strlen(filename) >= sizeof(current_filename)) {
        snprintf(status_msg, sizeof(status_msg), "Path is too long to open.");
        return;
    }
    /* The reload path hands back current_filename itself. */
    if (filename != current_filename)
        snprintf(current_filename, sizeof(current_filename), "%s", filename);
    for (int i = 0; i < undo_count; i++) free_op(&undo_buf[(undo_head + i) % UNDO_CAP]);
    undo_head = 0; undo_count = 0; undo_bytes = 0;
    history_trim_pending = 0; history_trim_told = 0;
    redo_clear();
    clear_find_hits();

    char swp_filename[QI_PATH_MAX + 8];
    int recovered = 0;
    swap_write_told = 0;
    session_told = 0;
    if (!read_only_mode && swap_name(filename, swp_filename, sizeof(swp_filename))
        && swap_is_newer(filename, swp_filename)
        && access(swp_filename, R_OK) == 0) {
        mvprintw(LINES - 1, 0, "Swap file detected for '%s'. Recover? (y/n): ", filename);
        clrtoeol();
        refresh();
        int ch = wait_key(stdscr);
        if (ch == 'y' || ch == 'Y') {
            recovered = 1;
            snprintf(status_msg, sizeof(status_msg), "Recovered from swap file.");
        }
    }

    /* The recovery file belongs to one session. Read-only writes none, so it
     * takes no lock and leaves the file to the session that can write. */
    if (!read_only_mode) claim_file(filename);

    for (int i = 0; i < line_count; i++) { free(lines[i]); lines[i] = NULL; }
    line_count = 0;

    tracker_clear();

    FILE *fp = fopen(recovered ? swp_filename : filename, "r");
    if (fp) {
        char *buf = NULL;
        size_t buf_sz = 0;
        ssize_t n;
        int first = 1;
        file_crlf = 0;   /* an empty file, or one with no newline, has none */
        while ((n = getline(&buf, &buf_sz, fp)) != -1) {
            if (first) {
                file_crlf = (n >= 2 && buf[n-1] == '\n' && buf[n-2] == '\r');
                first = 0;
            }
            while (n > 0 && (buf[n-1] == '\n' || buf[n-1] == '\r'))
                buf[--n] = '\0';
            if (!ensure_capacity(line_count + 1)) break;
            lines[line_count] = xstrdup(buf);
            line_count++;
        }
        free(buf);
        fclose(fp);
        ensure_one_line();
        scroll_y = 0; scroll_row = 0; scroll_x = 0;
        current_line = 0; cursor_x = 0;
        /* Recovered work exists only in the buffer, so it must not look saved. */
        is_modified = recovered;
    } else {
        ensure_one_line();
        is_modified = 0;
        file_crlf = 0;
    }

    struct stat st;
    file_mtime = (stat(current_filename, &st) == 0) ? st.st_mtime : 0;

    syntax_set_file(current_filename);
    syntax_scan(lines, line_count);
}

void interactive_open(void) {
    char filename[QI_PATH_MAX];
    if (prompt_input("Enter filename to open (ESC to cancel): ", filename, sizeof(filename), 0, 1)) {
        char path[QI_PATH_MAX];
        if (!expand_home(filename, path, sizeof(path))) {
            snprintf(status_msg, sizeof(status_msg), "Path is too long.");
            return;
        }
        FILE *fp = fopen(path, "r");
        if (fp) {
            fclose(fp);
            load_file(path);
        } else {
            mvprintw(LINES - 1, 0, "File not found! Press any key...");
            clrtoeol(); refresh(); wait_key(stdscr);
        }
    }
}

/* Write the buffer to 'name'. Returns 1 when the write landed, so a caller
 * about to change the buffer's name knows the new file exists first. */
static int save_to(const char *name) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot save.");
        return 0;
    }

    /* ---------- Backup Logic (-b / --backup) ---------- */
    if (create_backup) {
        struct stat st;
        /* Only create a backup if the original file already exists on disk */
        if (stat(name, &st) == 0) {
            char bak_filename[QI_PATH_MAX + 8];
            snprintf(bak_filename, sizeof(bak_filename), "%s.bak", name);

            struct stat bak_st;

            /* Check if .bak file already exists */
            if (stat(bak_filename, &bak_st) == 0) {
                move(LINES - 1, 0);
                clrtoeol();
                attron(COLOR_PAIR(PAIR_RED) | A_BOLD);
                printw("Backup file '%s.bak' already exists. Overwrite backup? (y/n): ", name);
                attroff(COLOR_PAIR(PAIR_RED) | A_BOLD);
                refresh();

                int confirm = wait_key(stdscr);
                if (confirm != 'y' && confirm != 'Y') {
                    snprintf(status_msg, sizeof(status_msg), "Save cancelled (backup overwrite declined).");
                    return 0;
                }
            }

            FILE *src = fopen(name, "rb");
            if (src) {
                FILE *dst = fopen(bak_filename, "wb");
                if (dst) {
                    char buf[4096];
                    size_t bytes;
                    while ((bytes = fread(buf, 1, sizeof(buf), src)) > 0) {
                        fwrite(buf, 1, bytes, dst);
                    }
                    fclose(dst);
                }
                fclose(src);
            }
        }
    }

    /* ---------- Main File Saving ---------- */
    char err[128];
    char resolved[QI_PATH_MAX];
    const char *target = save_target(name, resolved, sizeof(resolved));
    if (write_lines_atomic(target, trim_trailing, err, sizeof(err)) != 0) {
        snprintf(status_msg, sizeof(status_msg),
                 "Save failed: %s. Nothing was written to '%s'.", err, name);
        return 0;
    }

    swap_remove(name);
    is_modified = 0;
    tracker_clear();

    struct stat st;
    file_mtime = (stat(name, &st) == 0) ? st.st_mtime : 0;

    if (create_backup) {
        snprintf(status_msg, sizeof(status_msg), "Saved to '%s' (backup created: '%s.bak')", name, name);
    } else {
        snprintf(status_msg, sizeof(status_msg), "Saved successfully to '%s'!", name);
    }
    return 1;
}

void save_file(void) {
    if (strcmp(current_filename, "untitled.txt") == 0) {
        save_as_file();
        return;
    }
    save_to(current_filename);
}

void save_as_file(void) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot save.");
        return;
    }

    char new_filename[QI_PATH_MAX];
    if (!prompt_input("Save As: ", new_filename, sizeof(new_filename), 0, 1)) {
        snprintf(status_msg, sizeof(status_msg), "Save As cancelled.");
        return;
    }
    char path[QI_PATH_MAX];
    if (!expand_home(new_filename, path, sizeof(path))) {
        snprintf(status_msg, sizeof(status_msg), "Path is too long.");
        return;
    }

    /* Nothing here changes until the new file is written: an old recovery
     * file that went first, and a name switched to a file that does not
     * exist, left a failed Save As with neither. */
    char old_name[QI_PATH_MAX];
    snprintf(old_name, sizeof(old_name), "%s", current_filename);

    if (!save_to(path)) return;

    snprintf(current_filename, sizeof(current_filename), "%s", path);

    syntax_set_file(current_filename);
    syntax_scan(lines, line_count);

    /* The text now belongs to the new name, so the old file's recovery file
     * would offer this text back as if it were that file's own work. */
    if (strcmp(old_name, "untitled.txt") != 0)
        swap_remove(old_name);

    /* A new name is a new file to own: when another session has it, this one
     * writes no recovery file for it, and that is worth saying here. */
    session_told = 0;
    claim_file(current_filename);
}

/* The recovery file is written the way a save is, so a write that fails leaves
 * the last complete one whole instead of a cut-short piece of the work. */
void auto_save(void) {
    if (read_only_mode) return;
    /* A file opened with -r takes no lock, because read-only writes no recovery
     * file, and F3 can turn that session into an editing one. Take the lock
     * here rather than write a shared file that nobody owns, and take it again
     * while it is missing, so a session can have the file once the other one
     * has gone. No recovery file for a session that does not own the file. */
    if (session_lock_fd < 0) claim_file(current_filename);
    if (!session_owner) return;
    char swp_filename[QI_PATH_MAX + 8], err[128];
    if (!swap_name(current_filename, swp_filename, sizeof(swp_filename))) return;
    /* 0: the recovery file never trims, whatever -t says. */
    if (write_lines_atomic(swp_filename, 0, err, sizeof(err)) == 0) return;
    /* Recovery is off for this file. Say it once: a message every 50
     * keystrokes would bury everything else on the row. */
    if (!swap_write_told) {
        snprintf(status_msg, sizeof(status_msg),
                 "Could not write the recovery file: %s", err);
        swap_write_told = 1;
    }
}

/* ---------- Bracket Matching ---------- */
static int find_matching_bracket(int start_line, int start_col) {
    const char *open  = "([{";
    const char *close = ")]}";
    char ch = lines[start_line][start_col];
    int dir = 0;
    char target = 0;

    for (int i = 0; i < 3; i++) {
        if (ch == open[i])  { dir =  1; target = close[i]; break; }
        if (ch == close[i]) { dir = -1; target = open[i];  break; }
    }
    if (dir == 0) return 0;

    int depth = 1;
    int l = start_line, c = start_col + dir;

    while (l >= 0 && l < line_count) {
        int len = (int)strlen(lines[l]);
        while (c >= 0 && c < len) {
            char cur = lines[l][c];
            if (cur == ch)     depth++;
            else if (cur == target) {
                depth--;
                if (depth == 0) { match_line = l; match_col = c; return 1; }
            }
            c += dir;
        }
        l += dir;
        if (l >= 0 && l < line_count)
            c = (dir == 1) ? 0 : (int)strlen(lines[l]) - 1;
    }
    return 0;
}

static void update_bracket_match(void) {
    match_line = -1; match_col = -1;
    if (current_line < 0 || current_line >= line_count) return;
    int len = (int)strlen(lines[current_line]);
    if (cursor_x < 0 || cursor_x >= len) return;
    char ch = lines[current_line][cursor_x];
    if (ch == '(' || ch == ')' || ch == '[' ||
        ch == ']' || ch == '{' || ch == '}')
        find_matching_bracket(current_line, cursor_x);
}

/* ---------- Screen Rendering ---------- */
/* Single source of truth for the mode colour ladder: read-only (red),
 * overwrite (yellow), insert (green). Shared by the gutter and the
 * status-bar badge so the two indicators can never disagree. */
static int mode_pair(void) {
    if (read_only_mode) return PAIR_RED;
    if (overwrite_mode)  return PAIR_YELLOW;
    return PAIR_GREEN;
}

/* Milliseconds on the monotonic clock: a wall-clock adjustment must not make
 * an old message young again. */
static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

/* Draw the glyph at s[j]; a tab becomes the spaces it stands for, so the
 * screen advances by what the geometry counted, not by terminal tab stops. */
static void draw_glyph(const char *s, int j, int clen, int cw) {
    if (s[j] == '\t') {
        for (int k = 0; k < cw; k++) printw(" ");
    } else {
        for (int b = 0; b < clen; b++) printw("%c", s[j + b]);
    }
}

void draw_screen(void) {
    update_bracket_match();
    clamp_scroll_x();

    move(0, 0); clrtoeol();
    attron(COLOR_PAIR(PAIR_YELLOW));
    if (read_only_mode)
        printw(" File: %s [Read-Only] (%d lines)", current_filename, line_count);
    else if (is_modified)
        printw(" File: %s * (unsaved) (%d lines)", current_filename, line_count);
    else
        printw(" File: %s (%d lines)", current_filename, line_count);
    attroff(COLOR_PAIR(PAIR_YELLOW));

    move(1, 0); clrtoeol();
    for (int x = 0; x < COLS; x++) mvaddch(1, x, ACS_HLINE);

    int max_displayable_lines = LINES - 4;
    int physical_row = 2;
    int wrap_col = COLS - 1;
    int file_line_index = scroll_y;

    int gutter_digits = line_digits();
    int gutter_width = gutter_cols();

    while (physical_row < 2 + max_displayable_lines && file_line_index < line_count) {
        move(physical_row, 0); clrtoeol();

        if (gutter_visible) {
            if (file_line_index == current_line) {
                int mode_col = mode_pair();
                attron(COLOR_PAIR(mode_col));
                mvprintw(physical_row, 0, "%*d ", gutter_digits, file_line_index + 1);
                attroff(COLOR_PAIR(mode_col));
                attron(COLOR_PAIR(mode_col) | A_BOLD);
                mvaddch(physical_row, gutter_digits + 1, ACS_DIAMOND);
                attroff(COLOR_PAIR(mode_col) | A_BOLD);
            } else {
                mvprintw(physical_row, 0, "%*d ", gutter_digits, file_line_index + 1);
                mvaddch(physical_row, gutter_digits + 1, ACS_VLINE);
            }
        }

        char *line = lines[file_line_index];
        int len = strlen(line);
        /* The first line can be scrolled into, so start at the byte its top
         * visible row begins with; with the wrap off every line starts at the
         * column the view is scrolled to. */
        int start_byte, overhang = 0;
        if (wrap_long_lines) {
            start_byte = (file_line_index == scroll_y)
                             ? byte_at_display(file_line_index, scroll_row, 0)
                             : 0;
        } else {
            start_byte = line_byte_at_col(file_line_index, scroll_x);
            overhang = scroll_x - line_display_col(file_line_index, start_byte);
        }
        int current_phys_row = physical_row;
        int current_phys_col = gutter_width;

        move(current_phys_row, current_phys_col);

        Span spans[MAX_SPANS];
        int nspans = syntax_highlight_enabled ? syntax_spans(file_line_index, line, spans) : 0;
        /* TokenType -> colour pair: NORMAL, KEYWORD, STRING, COMMENT, PREPROC. */
        static const int tok_pair[] = { PAIR_DEFAULT, PAIR_RED, PAIR_MAGENTA,
                                        PAIR_GREEN, PAIR_CYAN };

        int span_idx = 0;
        int fh = 0;   /* advances through the search hits on this line */
        while (fh < find_hit_count && find_hits[fh].line < file_line_index) fh++;
        int j = start_byte;
        if (overhang > 0 && j < len) {
            /* The glyph at the left edge is cut in half: draw the cells that
             * remain, blank, so every glyph after it keeps its column. */
            int clen, cw = glyph_at(line, len, j, &clen);
            if (line[j] == '\t') cw = tab_cells(scroll_x - overhang);
            for (int k = overhang; k < cw; k++) printw(" ");
            current_phys_col += cw - overhang;
            j += clen;
        }
        while (j < len) {
            int clen, cw = glyph_at(line, len, j, &clen);
            /* Measure a tab from the column it starts at, as take_glyph() does. */
            if (line[j] == '\t') cw = tab_cells(current_phys_col - gutter_width);

            /* Wrap before a glyph that would not fit the rest of the row, so
             * the marker column stays empty for the '>' and no glyph is split.
             * With the wrap off the rest of the line is simply to the right. */
            if (current_phys_col + cw > wrap_col) {
                attron(A_DIM);
                mvaddch(current_phys_row, wrap_col, '>');
                attroff(A_DIM);
                if (!wrap_long_lines) break;
                current_phys_row++; current_phys_col = gutter_width;
                if (current_phys_row < 2 + max_displayable_lines) {
                    /* The whole row: a continuation row must not keep the
                     * gutter number of the line that used to be drawn here. */
                    move(current_phys_row, 0);
                    clrtoeol();
                    move(current_phys_row, current_phys_col);
                } else break;
                if (line[j] == '\t') cw = tab_cells(0);   /* a full stop, new row */
            }

            int is_bracket_cursor = (file_line_index == current_line && j == cursor_x && match_line >= 0);
            int is_bracket_match  = (file_line_index == match_line && j == match_col);

            if (is_bracket_cursor || is_bracket_match) {
                attron(COLOR_PAIR(PAIR_MATCH) | A_BOLD);
                draw_glyph(line, j, clen, cw);
                attroff(COLOR_PAIR(PAIR_MATCH) | A_BOLD);
                current_phys_col += cw;
                j += clen;
                continue;
            }

            /* Selection highlight: the whole of a line the range runs
             * through, and the covered part of the two it starts and ends on. */
            int in_sel = 0;
            if (sel_active) {
                if (file_line_index == sel_line && file_line_index == sel_end_line)
                    in_sel = j >= sel_start_col && j < sel_end_col;
                else if (file_line_index == sel_line)
                    in_sel = j >= sel_start_col;
                else if (file_line_index == sel_end_line)
                    in_sel = j < sel_end_col;
                else
                    in_sel = file_line_index > sel_line && file_line_index < sel_end_line;
            }
            if (in_sel) {
                attron(COLOR_PAIR(PAIR_SELECT));
                draw_glyph(line, j, clen, cw);
                attroff(COLOR_PAIR(PAIR_SELECT));
                current_phys_col += cw;
                j += clen;
                continue;
            }

            /* Search matches; the current one is drawn strongest. Hits come in
             * order, so one comparison per character is enough. */
            while (fh < find_hit_count && find_hits[fh].line == file_line_index &&
                   j >= find_hits[fh].col + find_hit_len) fh++;
            if (fh < find_hit_count && find_hits[fh].line == file_line_index &&
                j >= find_hits[fh].col) {
                int cur = (fh == find_hit_current);
                int fpair = cur ? PAIR_FIND_CUR : PAIR_FIND;
                attron(COLOR_PAIR(fpair));
                if (cur) attron(A_BOLD);
                draw_glyph(line, j, clen, cw);
                if (cur) attroff(A_BOLD);
                attroff(COLOR_PAIR(fpair));
                current_phys_col += cw;
                j += clen;
                continue;
            }

            while (span_idx < nspans && spans[span_idx].end <= j) span_idx++;

            int pair = PAIR_DEFAULT;
            if (span_idx < nspans && j >= spans[span_idx].start && j < spans[span_idx].end)
                pair = tok_pair[spans[span_idx].type];

            int is_current = (file_line_index == current_line);

            if (is_current) attron(A_BOLD);
            if (pair) attron(COLOR_PAIR(pair));

            draw_glyph(line, j, clen, cw);

            if (pair) attroff(COLOR_PAIR(pair));
            if (is_current) attroff(A_BOLD);

            current_phys_col += cw;
            j += clen;
        }
        physical_row = current_phys_row + 1;
        file_line_index++;
    }

    while (physical_row < 2 + max_displayable_lines) {
        move(physical_row, 0); clrtoeol();
        physical_row++;
    }

    if (gutter_visible && COLS > 81) {
        for (int r = 2; r < LINES - 2; r++) {
            chtype ch_at = mvinch(r, 81);
            if ((ch_at & A_CHARTEXT) == ' ') {
                attron(A_DIM);
                mvaddch(r, 81, ACS_VLINE);
                attroff(A_DIM);
            }
        }
    }

    /* A message keeps the row for a few seconds, then the row goes back to the
     * cursor readout. Any change re-arms the clock, so a message that replaces
     * another gets a full life of its own. */
    if (strcmp(status_msg, status_msg_shown) != 0) {
        snprintf(status_msg_shown, sizeof(status_msg_shown), "%s", status_msg);
        status_msg_at = mono_ms();
    } else if (status_msg[0] && mono_ms() - status_msg_at > STATUS_MSG_TTL_MS) {
        status_msg[0] = '\0';
        status_msg_shown[0] = '\0';
    }

    move(LINES - 2, 0); clrtoeol();
    for (int x = 0; x < COLS; x++) mvaddch(LINES - 2, x, ACS_HLINE);
    /* Losing history outranks the command's own message, but only once. */
    const char *msg = status_msg;
    if (history_trim_pending) {
        history_trim_pending = 0;
        history_trim_told = 1;
        msg = "Undo history trimmed to the 32 MB budget.";
    }

    move(LINES - 1, 0); clrtoeol();

    /* The column the cursor is drawn in, not its byte offset: a tab and a wide
     * glyph each take more than one cell. The status row and the cursor itself
     * both read it from this one call, so the two cannot disagree. */
    int cursor_dcol;
    display_pos(current_line, cursor_x, NULL, &cursor_dcol);

    if (*msg) {
        attron(COLOR_PAIR(PAIR_YELLOW));
        mvprintw(LINES - 1, 0, "%.*s", COLS - 1, msg);
        attroff(COLOR_PAIR(PAIR_YELLOW));
    } else {
        move(LINES -1, 0);
        clrtoeol();

        /* Badge text mirrors the ladder in mode_pair(). */
        int mode_col = mode_pair();
        const char *badge = "[RW Mode]  ";
        if (mode_col == PAIR_RED)         badge = "[RO Mode]  ";
        else if (mode_col == PAIR_YELLOW) badge = "[OW Mode]  ";
        attron(COLOR_PAIR(mode_col) | A_BOLD);
        printw("%s", badge);
        attroff(COLOR_PAIR(mode_col) | A_BOLD);

        if (!is_modified) {
            printw("Ln: %d Col: %d | (Ctrl+? for Help)", current_line + 1, cursor_dcol + 1);
        } else {
            int total_chars = 0, modified_lines = 0;
            for (int i = 0; i < line_count; i++) {
                total_chars += (int)strlen(lines[i]);
                if (tracker_is_modified(i, 0)) modified_lines++;
            }
            printw("Lines Mod: %d | Total Chars: %d | Ln: %d Col: %d | (Ctrl+? for Help)",
                modified_lines, total_chars, current_line + 1, cursor_dcol + 1);
        }
    }

    int cursor_physical_row = 2 + cursor_screen_row();
    int cursor_physical_col = gutter_cols() + cursor_dcol - scroll_x;

    if (cursor_physical_row < LINES - 2) move(cursor_physical_row, cursor_physical_col);
    else move(LINES - 3, COLS - 1);

    refresh();
}

/* ---------- Text Search & Replace ---------- */
/* Find options, toggled with Alt+C and Alt+W and kept for the session, and the
 * last query with the direction it ran in, so Alt+N can repeat it. */
static int find_case_sensitive = 0;
static int find_whole_word = 0;
static char find_query[128] = "";
static int find_backward = 0;

static int is_word_byte(int c) {
    return isalnum(c) || c == '_';
}

/* Whether the n-byte needle (n > 0) matches at line+at under the options.
 * strncmp()/strncasecmp() stop at a NUL, so a needle longer than what is left
 * cannot run off the end of the line; a whole-word match also needs a non-word
 * byte, or the line's edge, on both sides. */
static int find_at(const char *line, int at, const char *needle, int n) {
    const char *hay = line + at;
    if (find_case_sensitive ? strncmp(hay, needle, (size_t)n)
                            : strncasecmp(hay, needle, (size_t)n))
        return 0;
    return !find_whole_word ||
           (!(at > 0 && is_word_byte((unsigned char)line[at - 1])) &&
            !is_word_byte((unsigned char)hay[n]));
}

/* First place from line+from on where the needle matches. */
static const char *find_from(const char *line, int from, const char *needle, int n) {
    for (int at = from; line[at]; at++)
        if (find_at(line, at, needle, n)) return line + at;
    return NULL;
}

/* Collect the hits for query into find_hits, in line then column order - the
 * order the highlighter walks them. */
static void collect_find_hits(const char *query) {
    clear_find_hits();
    int qlen = (int)strlen(query);
    if (qlen == 0) return;
    find_hit_len = qlen;

    int i = 0;
    for (; i < line_count && find_hit_count < MAX_FIND_HITS; i++) {
        int at = 0;
        const char *ptr;
        while ((ptr = find_from(lines[i], at, query, qlen)) != NULL) {
            if (find_hit_count == MAX_FIND_HITS) {
                find_hits_capped = 1;
                break;
            }
            find_hits[find_hit_count].line = i;
            find_hits[find_hit_count].col = (int)(ptr - lines[i]);
            find_hit_count++;
            at = (int)(ptr - lines[i]) + 1;
        }
    }

    /* A full list with lines unread means the scan stopped short. */
    if (find_hit_count == MAX_FIND_HITS && i < line_count) find_hits_capped = 1;
}

/* The Find prompt, saying which options are on. */
static const char *find_prompt(int backward) {
    static char label[32];
    snprintf(label, sizeof(label), "Find%s%s%s: ", backward ? " backward" : "",
             find_case_sensitive ? " [Aa]" : "", find_whole_word ? " [W]" : "");
    return label;
}

/* Walk the matches for query. A fresh search starts at the match under the
 * cursor, or the first after it, and a backward one takes the last match before
 * it; a repeat steps past the match under the cursor. Either way it wraps. */
static void find_step(const char *query, int backward, int repeat) {
    collect_find_hits(query);
    if (find_hit_count == 0) {
        snprintf(status_msg, sizeof(status_msg), "No matches found for '%s'.", query);
        return;
    }

    int idx = -1;
    if (backward) {
        for (int k = 0; k < find_hit_count; k++)
            if (find_hits[k].line < current_line ||
               (find_hits[k].line == current_line && find_hits[k].col < cursor_x))
                idx = k;
        if (idx < 0) idx = find_hit_count - 1;
    } else {
        int from = cursor_x + (repeat ? (int)strlen(query) : 0);
        for (int k = 0; k < find_hit_count; k++) {
            if (find_hits[k].line > current_line ||
               (find_hits[k].line == current_line && find_hits[k].col >= from)) {
                idx = k;
                break;
            }
        }
        if (idx < 0) idx = 0;
    }

    while (1) {
        find_hit_current = idx;
        current_line = find_hits[idx].line;
        cursor_x = find_hits[idx].col;
        center_viewport();

        /* What the scan missed comes before the key hints, which may clip. */
        snprintf(status_msg, sizeof(status_msg),
                 "Match %d of %d%s [Next: Right/Down | Prev: Left/Up | Enter: Done]",
                 idx + 1, find_hit_count, find_hits_capped ? "+" : "");
        draw_screen();

        int ch = wait_key(stdscr);
        if (ch == 10 || ch == 13) {
            /* Keep the accepted match marked and drop the others. */
            find_hits[0] = find_hits[idx];
            find_hit_count = 1;
            find_hit_current = 0;
            snprintf(status_msg, sizeof(status_msg), "Found match at line %d.", current_line + 1);
            break;
        } else if (ch == 27) {
            clear_find_hits();
            status_msg[0] = '\0';
            break;
        } else if (ch == KEY_RIGHT || ch == KEY_DOWN || ch == KEY_ALT_N) {
            /* Alt+N is the repeat key, so it steps on here too. */
            idx = (idx + 1) % find_hit_count;
        } else if (ch == KEY_LEFT || ch == KEY_UP) {
            idx = (idx - 1 + find_hit_count) % find_hit_count;
        }
    }
}

void find_text(int backward) {
    char search_str[128];
    if (!prompt_input(find_prompt(backward), search_str, sizeof(search_str), 0, 0)) return;
    snprintf(find_query, sizeof(find_query), "%s", search_str);
    find_backward = backward;
    find_step(find_query, backward, 0);
}

/* Alt+N: the last search again, from where the cursor is. */
void repeat_find(void) {
    if (find_query[0] == '\0') {
        snprintf(status_msg, sizeof(status_msg), "Nothing to repeat: no earlier find.");
        return;
    }
    find_step(find_query, find_backward, 1);
}

void toggle_find_case(void) {
    find_case_sensitive = !find_case_sensitive;
    snprintf(status_msg, sizeof(status_msg), "Match case %s.",
             find_case_sensitive ? "on" : "off");
}

void toggle_find_word(void) {
    find_whole_word = !find_whole_word;
    snprintf(status_msg, sizeof(status_msg), "Whole word %s.",
             find_whole_word ? "on" : "off");
}

void replace_text(void) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
        return;
    }
    char search_str[128], replace_str[128];
    if (!prompt_input(find_prompt(0), search_str, sizeof(search_str), 0, 0)) return;
    if (!prompt_input("Replace with: ", replace_str, sizeof(replace_str), 0, 0)) return;

    int replacements = 0;
    int search_len = strlen(search_str);
    int replace_len = strlen(replace_str);
    int replace_all = 0;

    if (search_len == 0) return;   /* an empty match would never advance */

    save_undo_state_batch(0, line_count);

    /* The highlighting Ctrl+F uses: every remaining match is painted, and the
     * one being asked about is the current (stronger) one. */
    collect_find_hits(search_str);

    for (int i = 0; i < line_count; i++) {
        if (!lines[i]) continue;

        int line_changed = 0;
        int ll = (int)strlen(lines[i]);

        /* Count the matches first: each can grow the line, so the result is
         * sized for the longest it can be. */
        int hits = 0;
        const char *p = lines[i];
        while ((p = find_from(lines[i], (int)(p - lines[i]), search_str, search_len)) != NULL) {
            hits++;
            p++;
        }
        if (hits == 0) continue;

        int growth = replace_len > search_len ? replace_len - search_len : 0;
        char *buffer = malloc((size_t)ll + (size_t)hits * (size_t)growth + 1);
        if (!buffer) continue;
        int b_idx = 0;
        int orig_idx = 0;

        while (orig_idx < ll) {
            if (orig_idx + search_len <= ll &&
                find_at(lines[i], orig_idx, search_str, search_len)) {

                int do_replace = 0;

                if (replace_all) {
                    do_replace = 1;
                } else {
                    current_line = i;
                    cursor_x = orig_idx;
                    center_viewport();

                    find_hit_current = -1;
                    for (int h = 0; h < find_hit_count; h++)
                        if (find_hits[h].line == i && find_hits[h].col == orig_idx) {
                            find_hit_current = h;
                            break;
                        }
                    /* Past the hit list: still replaced, just not painted. */
                    snprintf(status_msg, sizeof(status_msg),
                             "Replace match at Ln %d, Col %d?%s [y]es / [n]o / [a]ll / [q]uit",
                             current_line + 1, cursor_x + 1,
                             find_hit_current < 0
                                 ? " (not highlighted: past the first 500)"
                                 : "");
                    draw_screen();

                    int confirm = wait_key(stdscr);
                    if (confirm == 'y' || confirm == 'Y') {
                        do_replace = 1;
                    } else if (confirm == 'a' || confirm == 'A') {
                        do_replace = 1;
                        replace_all = 1;
                    } else if (confirm == 'q' || confirm == 'Q' || confirm == 27) {
                        clear_find_hits();
                        snprintf(status_msg, sizeof(status_msg),
                                 "Replacement cancelled. Replaced %d occurrence(s).",
                                 replacements);
                        free(buffer);
                        return;
                    } else {
                        do_replace = 0;
                    }
                }

                if (do_replace) {
                    memcpy(buffer + b_idx, replace_str, (size_t)replace_len);
                    b_idx += replace_len;
                    orig_idx += search_len;
                    replacements++;
                    line_changed = 1;
                } else {
                    buffer[b_idx++] = lines[i][orig_idx++];
                }
            } else {
                buffer[b_idx++] = lines[i][orig_idx++];
            }
        }
        buffer[b_idx] = '\0';

        if (line_changed && strcmp(lines[i], buffer) != 0) {
            free(lines[i]);
            lines[i] = strdup(buffer);
            is_modified = 1;
        }
        free(buffer);

        /* The line is settled: its hits no longer describe the text. Every line
         * is visited, so this empties the list by the time the loop ends. */
        int keep = 0;
        for (int h = 0; h < find_hit_count; h++)
            if (find_hits[h].line != i) find_hits[keep++] = find_hits[h];
        find_hit_count = keep;
        find_hit_current = -1;
    }

    snprintf(status_msg, sizeof(status_msg), "Replaced %d occurrence(s).", replacements);
}

/* ---------- Line Jump and Processing ---------- */
void goto_line(void) {
    char line_input[32];
    if (!prompt_input("Go to line: ", line_input, sizeof(line_input), 1, 0)) return;

    int target = atoi(line_input);
    if (target < 1 || target > line_count) {
        snprintf(status_msg, sizeof(status_msg), "Line %d out of bounds! (Total lines: %d)", target, line_count);
        return;
    }
    current_line = target - 1; cursor_x = 0;
    center_viewport();
}

static void process_line_ranges_interactive(int is_cut_mode) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
        return;
    }
    char input[256];
    const char *prompt = is_cut_mode
        ? "Cut lines (e.g., 3, 5, 10-25 or !20-25): "
        : "Delete lines (e.g., 3, 5, 10-25 or !20-25): ";

    if (!prompt_input(prompt, input, sizeof(input), 0, 0)) return;

    char saved_input_copy[256];
    strncpy(saved_input_copy, input, sizeof(saved_input_copy) - 1);
    saved_input_copy[sizeof(saved_input_copy) - 1] = '\0';

    char *to_process = calloc(line_count, sizeof(char));
    if (!to_process) return;

    save_undo_state_batch(0, line_count);

    char *p = input;
    while (*p == ' ' || *p == '\t') p++;

    int invert = 0;
    if (*p == '!') {
        invert = 1;
        p++;
    }

    char *token = strtok(p, ",");
    while (token != NULL) {
        while (*token == ' ' || *token == '\t') token++;
        int start = 0, end = 0;
        if (sscanf(token, "%d-%d", &start, &end) == 2) {
            if (start > 0 && end >= start)
                for (int i = start; i <= end && i <= line_count; i++) to_process[i - 1] = 1;
        } else if (sscanf(token, "%d", &start) == 1) {
            if (start > 0 && start <= line_count) to_process[start - 1] = 1;
        }
        token = strtok(NULL, ",");
    }

    if (invert) {
        for (int i = 0; i < line_count; i++) {
            to_process[i] = !to_process[i];
        }
    }

    if (is_cut_mode) {
        free(clipboard_line);
        clipboard_line = NULL;

        size_t total_bytes = 0;
        for (int i = 0; i < line_count; i++) {
            if (to_process[i]) {
                total_bytes += strlen(lines[i]) + 1;
            }
        }

        if (total_bytes > 0) {
            clipboard_line = malloc(total_bytes + 1);
            if (clipboard_line) {
                clipboard_line[0] = '\0';
                char *dst = clipboard_line;
                for (int i = 0; i < line_count; i++) {
                    if (to_process[i]) {
                        size_t len = strlen(lines[i]);
                        memcpy(dst, lines[i], len);
                        dst += len;
                        *dst++ = '\n';
                    }
                }
            }
        } else {
            clipboard_line = xstrdup("");
        }
    }

    int processed_count = 0;
    for (int i = line_count - 1; i >= 0; i--) {
        if (to_process[i]) {
            remove_line_at(i);
            processed_count++;
            if (i <= current_line && current_line > 0) current_line--;
        }
    }
    free(to_process);

    if (line_count == 0) {
        ensure_one_line();
        current_line = 0; cursor_x = 0;
    }
    clamp_cursor_x();
    clamp_scroll();

    if (processed_count > 0) {
        is_modified = 1;
        snprintf(status_msg, sizeof(status_msg), "%s lines %s",
                 is_cut_mode ? "Cut" : "Deleted", saved_input_copy);
    } else {
        snprintf(status_msg, sizeof(status_msg), "No lines %s.",
                 is_cut_mode ? "cut" : "deleted");
    }
}

/* ---------- Selection-based Copy / Cut / Paste ---------- */

/* Drop the selection, anchor and mark: a range that is copied, cut or
 * abandoned is not a mark the next arrow should still be extending. */
static void clear_selection(void) {
    sel_active      = 0;
    sel_mark        = 0;
    sel_anchor_line = -1;
    sel_anchor_col  = -1;
}

/* Bytes the selection covers, not counting the line breaks between lines. */
static int selection_chars(void) {
    int n = 0;
    for (int i = sel_line; i <= sel_end_line; i++) {
        int from = (i == sel_line) ? sel_start_col : 0;
        int to   = (i == sel_end_line) ? sel_end_col : (int)strlen(lines[i]);
        if (to > from) n += to - from;
    }
    return n;
}

/* The motions a shift key extends a selection with, shared with the plain
 * keys so a selected cursor moves exactly like an unselected one. */
static void move_cursor(int key) {
    if (key == KEY_UP)        move_display_rows(-1);
    else if (key == KEY_DOWN) move_display_rows(1);
    else if (key == KEY_LEFT) cursor_x = utf8_prev_start(lines[current_line], cursor_x);
    else if (key == KEY_RIGHT) {
        int len = (int)strlen(lines[current_line]);
        if (cursor_x < len) {
            cursor_x += utf8_seq_len((unsigned char)lines[current_line][cursor_x]);
            if (cursor_x > len) cursor_x = len;
        }
    }
    else if (key == KEY_HOME) cursor_x = 0;
    else if (key == KEY_END)  cursor_x = (int)strlen(lines[current_line]);
}

/* Move the cursor and carry the selection with it. The first shift key of a
 * run fixes the anchor at the cursor; from then on the earlier end is kept in
 * sel_line/sel_start_col whichever way the cursor goes, so the range is always
 * the one that would be dragged out with the mouse. */
static void selection_move(int key) {
    if (sel_anchor_line < 0) {
        sel_anchor_line = current_line;
        sel_anchor_col  = cursor_x;
    }
    move_cursor(key);
    int a_line = sel_anchor_line, a_col = sel_anchor_col;
    int c_line = current_line,    c_col = cursor_x;
    if (c_line < a_line || (c_line == a_line && c_col < a_col)) {
        int tl = a_line, tc = a_col;
        a_line = c_line; a_col = c_col;
        c_line = tl;     c_col = tc;
    }
    sel_line = a_line;     sel_start_col = a_col;
    sel_end_line = c_line; sel_end_col   = c_col;
    sel_active = (a_line != c_line || a_col != c_col);
    scroll_into_view();
    sel_drop = 0;
}

/* Alt+V: mark the cursor as the anchor of a selection the plain motions
 * extend, so a keyboard selection needs no shifted key. */
static void toggle_selection_mark(void) {
    if (sel_mark) {
        clear_selection();
        snprintf(status_msg, sizeof(status_msg), "Selection closed.");
        return;
    }
    sel_mark         = 1;
    sel_active       = 0;
    sel_anchor_line  = current_line;
    sel_anchor_col   = cursor_x;
    sel_drop         = 0;
    snprintf(status_msg, sizeof(status_msg),
             "Select with the arrows; Alt+V or Esc ends it.");
}

/* Copy the selection into clipboard_line: one line for a selection inside one
 * line, otherwise every line it covers joined by newlines, each with a
 * trailing one so the line-based paste can put them back. Returns 1 on
 * success, 0 if nothing is selected. */
static int copy_selection(void) {
    if (!sel_active) return 0;
    if (sel_line == sel_end_line && sel_start_col >= sel_end_col) return 0;

    size_t total = 1;                          /* the trailing line break */
    for (int i = sel_line; i <= sel_end_line; i++) {
        int from = (i == sel_line) ? sel_start_col : 0;
        int to   = (i == sel_end_line) ? sel_end_col : (int)strlen(lines[i]);
        if (to < from) to = from;
        total += (size_t)(to - from);
        if (i < sel_end_line) total++;         /* the break it runs over */
    }
    char *buf = malloc(total + 1);
    if (!buf) return 0;
    char *dst = buf;
    for (int i = sel_line; i <= sel_end_line; i++) {
        int from = (i == sel_line) ? sel_start_col : 0;
        int to   = (i == sel_end_line) ? sel_end_col : (int)strlen(lines[i]);
        if (to < from) to = from;
        memcpy(dst, lines[i] + from, (size_t)(to - from));
        dst += to - from;
        if (i < sel_end_line) *dst++ = '\n';
    }
    /* A range that ends at the start of a line already carries that break, so
     * the clipboard only gains one when it does not have one. */
    if (dst == buf || dst[-1] != '\n') *dst++ = '\n';
    *dst = '\0';
    free(clipboard_line);
    clipboard_line = buf;
    return 1;
}

/* Cut the selection: copy it, then delete it from the buffer. A range inside
 * one line is a memmove; one across lines joins what is left of the first line
 * to what follows the last and removes the lines between. Returns 1 on
 * success, 0 if nothing is selected. */
static int cut_selection(void) {
    if (!copy_selection()) return 0;
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot cut.");
        return 0;
    }
    int cut_chars = selection_chars();
    if (sel_line == sel_end_line) {
        int len = (int)strlen(lines[sel_line]);
        save_undo_state_single(sel_line);
        memmove(lines[sel_line] + sel_start_col,
                lines[sel_line] + sel_end_col,
                len - sel_end_col + 1);
    } else {
        int tail = (int)strlen(lines[sel_end_line]) - sel_end_col;
        char *joined = malloc((size_t)sel_start_col + tail + 1);
        if (!joined) return 0;
        memcpy(joined, lines[sel_line], sel_start_col);
        memcpy(joined + sel_start_col, lines[sel_end_line] + sel_end_col,
               (size_t)tail + 1);
        save_undo_state_batch(sel_line, sel_end_line - sel_line + 1);
        free(lines[sel_line]);
        lines[sel_line] = joined;
        for (int i = sel_end_line; i > sel_line; i--) remove_line_at(i);
        clamp_scroll();
    }
    /* Move cursor to start of the cut region */
    current_line = sel_line;
    cursor_x     = sel_start_col;
    clear_selection();
    is_modified  = 1;
    snprintf(status_msg, sizeof(status_msg), "Cut %d character(s).", cut_chars);
    return 1;
}

/* Paste clipboard_line inline at the current cursor position when the
 * clipboard holds a single-line selection (no embedded newlines beyond the
 * trailing one).  Falls back to the normal line-based paste otherwise. */
static int paste_inline(void) {
    if (!clipboard_line || clipboard_line[0] == '\0') return 0;
    /* Count newlines — inline paste only if there is exactly one trailing \n */
    int nl_count = 0;
    for (const char *p = clipboard_line; *p; p++) if (*p == '\n') nl_count++;
    if (nl_count != 1) return 0; /* multi-line: fall through to normal paste */
    int ins_len = (int)strlen(clipboard_line) - 1; /* exclude trailing \n */
    if (ins_len <= 0) return 0;
    int cur_len = (int)strlen(lines[current_line]);
    if (growth_capped(cur_len, ins_len)) {
        snprintf(status_msg, sizeof(status_msg), "Paste would exceed line length limit.");
        return 1; /* handled — don't fall through */
    }
    save_undo_state_single(current_line);
    /* Make room */
    memmove(lines[current_line] + cursor_x + ins_len,
            lines[current_line] + cursor_x,
            cur_len - cursor_x + 1);
    memcpy(lines[current_line] + cursor_x, clipboard_line, ins_len);
    cursor_x    += ins_len;
    is_modified  = 1;
    snprintf(status_msg, sizeof(status_msg), "Pasted %d character(s).", ins_len);
    return 1;
}

void copy_lines_interactive(void) {
    char input[256];
    if (!prompt_input("Copy lines (e.g., 3, 5, 10-25 or !20-25): ", input, sizeof(input), 0, 0)) return;

    char saved_input_copy[256];
    strncpy(saved_input_copy, input, sizeof(saved_input_copy) - 1);
    saved_input_copy[sizeof(saved_input_copy) - 1] = '\0';

    char *to_process = calloc(line_count, sizeof(char));
    if (!to_process) return;

    char *p = input;
    while (*p == ' ' || *p == '\t') p++;

    int invert = 0;
    if (*p == '!') {
        invert = 1;
        p++;
    }

    char *token = strtok(p, ",");
    while (token != NULL) {
        while (*token == ' ' || *token == '\t') token++;
        int start = 0, end = 0;
        if (sscanf(token, "%d-%d", &start, &end) == 2) {
            if (start > 0 && end >= start)
                for (int i = start; i <= end && i <= line_count; i++) to_process[i - 1] = 1;
        } else if (sscanf(token, "%d", &start) == 1) {
            if (start > 0 && start <= line_count) to_process[start - 1] = 1;
        }
        token = strtok(NULL, ",");
    }

    if (invert) {
        for (int i = 0; i < line_count; i++) {
            to_process[i] = !to_process[i];
        }
    }

    free(clipboard_line);
    clipboard_line = NULL;

    size_t total_bytes = 0;
    int copied_count = 0;
    for (int i = 0; i < line_count; i++) {
        if (to_process[i]) {
            total_bytes += strlen(lines[i]) + 1;
            copied_count++;
        }
    }

    if (total_bytes > 0) {
        clipboard_line = malloc(total_bytes + 1);
        if (clipboard_line) {
            clipboard_line[0] = '\0';
            char *dst = clipboard_line;
            for (int i = 0; i < line_count; i++) {
                if (to_process[i]) {
                    size_t len = strlen(lines[i]);
                    memcpy(dst, lines[i], len);
                    dst += len;
                    *dst++ = '\n';
                }
            }
            *dst = '\0';
        }
    } else {
        clipboard_line = xstrdup("");
    }
    free(to_process);

    if (copied_count > 0) {
        snprintf(status_msg, sizeof(status_msg), "Copied lines %s (%d line%s)",
                 saved_input_copy, copied_count, copied_count > 1 ? "s" : "");
    } else {
        snprintf(status_msg, sizeof(status_msg), "No lines copied.");
    }
}

void delete_lines_interactive(void) { process_line_ranges_interactive(0); }
void cut_lines_interactive(void) { process_line_ranges_interactive(1); }

/* ---------- Command Execution Popup ---------- */

/* Run a shell command and return its stdout+stderr in a heap-allocated,
 * null-terminated buffer.  *out_len receives the byte count (excluding the
 * terminator).  Caller must free() the returned pointer.  Returns NULL on
 * allocation failure.  Output is capped at CMD_OUT_MAX bytes; a truncation
 * notice is appended when the cap is hit. */
#define CMD_OUT_MAX (256 * 1024)
static char *run_command(const char *cmd, size_t *out_len) {
    FILE *fp = popen(cmd, "r");
    if (!fp) {
        char *err = malloc(128);
        if (err) snprintf(err, 128, "popen failed: %s", strerror(errno));
        if (out_len) *out_len = err ? strlen(err) : 0;
        return err;
    }

    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    if (!buf) { pclose(fp); return NULL; }

    int truncated = 0;
    char tmp[512];
    while (fgets(tmp, sizeof(tmp), fp)) {
        size_t n = strlen(tmp);
        if (len + n + 1 > CMD_OUT_MAX) {
            truncated = 1;
            break;
        }
        if (len + n + 1 > cap) {
            cap = (cap * 2 > len + n + 1) ? cap * 2 : len + n + 1 + 512;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); pclose(fp); return NULL; }
            buf = nb;
        }
        memcpy(buf + len, tmp, n);
        len += n;
    }
    pclose(fp);

    if (truncated) {
        const char *notice = "\n[output truncated at 256 KB]";
        size_t nl = strlen(notice);
        if (len + nl + 1 <= cap || (buf = realloc(buf, len + nl + 1)) != NULL) {
            memcpy(buf + len, notice, nl);
            len += nl;
        }
    }

    buf[len] = '\0';
    if (out_len) *out_len = len;
    return buf;
}

/* A variant of prompt_input() that draws the prompt inside a WINDOW * on the
 * given row, rather than on the stdscr status bar.  Supports backspace, ESC,
 * Enter, and the same whole-sequence UTF-8 reader as prompt_input().  Text
 * already in buf is offered again.  Returns 1 if the user confirmed, 0 if they
 * pressed ESC, and -1 if the window was resized: the window belongs to the
 * caller, so only the caller can build it again at the new size. */
static int prompt_input_win(WINDOW *w, int row, int col, int max_w,
                            const char *prompt, char *buf, size_t buf_size) {
    int idx = (int)strlen(buf);   /* byte length of buf */
    int plen = (int)strlen(prompt);
    /* Visible field width — stays strictly inside the border.
     * col is the left margin (e.g. 2), so the field must end before
     * win_w - 1 (the right border column).  max_w is inner_w = win_w - 4,
     * so col + plen + field_w <= col + max_w - 1 is always safe. */
    int field_w = max_w - plen - 1;
    if (field_w < 4) field_w = 4;
    int view_off = 0;  /* scroll offset: first visible char index in buf */

    noecho();

    /* Helper lambda (inline) — redraw the prompt + scrolling field. */
#define PIWIN_REDRAW() do { \
        int blen = (int)strlen(buf); \
        /* Advance view_off so cursor stays in field */ \
        if (idx - view_off >= field_w) view_off = idx - field_w + 1; \
        if (view_off > idx) view_off = idx; \
        if (view_off < 0)  view_off = 0; \
        /* Draw prompt (bold) */ \
        wattron(w, A_BOLD); \
        mvwprintw(w, row, col, "%s", prompt); \
        wattroff(w, A_BOLD); \
        /* Draw visible slice of buf, padded to field_w with spaces */ \
        char _vis[512]; \
        int _vlen = blen - view_off; \
        if (_vlen < 0) _vlen = 0; \
        if (_vlen > field_w) _vlen = field_w; \
        memcpy(_vis, buf + view_off, (size_t)_vlen); \
        memset(_vis + _vlen, ' ', (size_t)(field_w - _vlen)); \
        _vis[field_w] = '\0'; \
        mvwaddnstr(w, row, col + plen, _vis, field_w); \
        /* Cursor position within the field */ \
        wmove(w, row, col + plen + (idx - view_off)); \
        wrefresh(w); \
    } while (0)

    PIWIN_REDRAW();

    while (idx < (int)buf_size - 1) {
        int ch = wait_key(w);
        if (ch == KEY_RESIZE) return -1;   /* buf keeps what was typed */
        if (ch == 27) {
            /* Drain any escape sequence */
            nodelay(w, TRUE);
            int n1 = wgetch(w);
            if (n1 == '[') {
                int n2 = wgetch(w);
                if (n2 == '2') {
                    int sc;
                    while ((sc = wgetch(w)) != ERR && sc != '~');
                }
            }
            nodelay(w, FALSE);
            buf[0] = '\0';
            return 0;
        } else if (ch == 10 || ch == 13) {
            break;
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (idx > 0) {
                idx = utf8_prev_start(buf, idx);
                buf[idx] = '\0';
                PIWIN_REDRAW();
            }
        } else if (ch >= 0xC0 && ch <= 0xFF) {
            char seq[4];
            int seq_len = prompt_read_seq(w, ch, seq);
            if (seq_len > 0 && idx + seq_len < (int)buf_size - 1) {
                memcpy(buf + idx, seq, (size_t)seq_len);
                idx += seq_len;
                buf[idx] = '\0';
                PIWIN_REDRAW();
            }
        } else if (ch >= 32 && ch <= 126) {
            buf[idx++] = (char)ch;
            buf[idx] = '\0';
            PIWIN_REDRAW();
        }
    }
#undef PIWIN_REDRAW
    return (strlen(buf) > 0);
}

/* Split a null-terminated string into an array of line pointers.
 * The source string is modified in-place (newlines replaced with '\0').
 * Returns the number of lines.  The returned array must be free()d but
 * the individual pointers point into src and must NOT be freed. */
static char **split_lines(char *src, int *count) {
    int cap = 64, n = 0;
    char **lines = malloc(cap * sizeof(char *));
    if (!lines) { *count = 0; return NULL; }
    lines[n++] = src;
    for (char *p = src; *p; p++) {
        if (*p == '\n') {
            *p = '\0';
            if (n >= cap) {
                cap *= 2;
                char **nl = realloc(lines, cap * sizeof(char *));
                if (!nl) break;
                lines = nl;
            }
            lines[n++] = p + 1;
        }
    }
    /* Drop a trailing empty line that results from a trailing newline */
    if (n > 0 && lines[n - 1][0] == '\0') n--;
    *count = n;
    return lines;
}

/* Draw the popup frame and its centred title.  flanked adds the ├ / ┤ caps
 * used by the main prompt; the git sub-prompts draw a bare title. */
static void draw_cmd_frame(WINDOW *w, int win_w, const char *title, int flanked) {
    werase(w);
    box(w, 0, 0);
    int tlen = (int)strlen(title);
    int tx   = (win_w - tlen) / 2;
    if (flanked) {
        mvwaddch(w, 0, tx - 1,    ACS_RTEE);
        mvwaddch(w, 0, tx + tlen, ACS_LTEE);
    }
    wattron(w, COLOR_PAIR(PAIR_YELLOW) | A_BOLD);
    mvwprintw(w, 0, tx, "%s", title);
    wattroff(w, COLOR_PAIR(PAIR_YELLOW) | A_BOLD);
}

/* Horizontal rule with ├ / ┤ caps across the popup width. */
static void draw_cmd_rule(WINDOW *w, int row, int win_w) {
    for (int x = 1; x < win_w - 1; x++)
        mvwaddch(w, row, x, ACS_HLINE);
    mvwaddch(w, row, 0,         ACS_LTEE);
    mvwaddch(w, row, win_w - 1, ACS_RTEE);
}

/* One dim line of text, starting at column 2. */
static void draw_dim_text(WINDOW *w, int row, const char *text) {
    wattron(w, A_DIM);
    mvwprintw(w, row, 2, "%s", text);
    wattroff(w, A_DIM);
}

void show_command_window(const char *prefill) {
    int git_mode = (strncmp(prefill, "git ", 4) == 0);

    char  *out_buf   = NULL;   /* heap buffer from run_command() */
    char **out_lines = NULL;   /* array of line pointers into out_buf */
    int    out_count = 0;      /* number of output lines */
    int    scroll    = 0;      /* first visible output line */
    int    ran       = 0;      /* 1 after a command has been run */
    char   typed[512] = "";    /* the command on screen when it was resized */

    int win_w, win_h, start_y, start_x, body_h, prompt_y, inner_w;
    WINDOW *cw;

cmd_build:                     /* also reached again when the size changes */
    /* Window dimensions: 80% wide, 70% tall, min 40x12 */
    win_w = (COLS  * 4) / 5;  if (win_w < 40) win_w = 40;
    win_h = (LINES * 7) / 10; if (win_h < 12) win_h = 12;
    if (win_w > COLS  - 2) win_w = COLS  - 2;
    if (win_h > LINES - 2) win_h = LINES - 2;
    start_y = (LINES - win_h) / 2;
    start_x = (COLS  - win_w) / 2;

    cw = newwin(win_h, win_w, start_y, start_x);
    if (!cw) goto cmd_done;
    keypad(cw, TRUE);

    /* Output area: rows 1..(win_h-4), prompt on row (win_h-2) */
    body_h   = win_h - 4;  /* rows available for output */
    prompt_y = win_h - 2;
    inner_w  = win_w - 4;  /* usable width inside the border */

    for (;;) {
        draw_cmd_frame(cw, win_w, git_mode ? " GIT " : " COMMAND ", 1);

        /* Output body */
        if (ran) {
            for (int i = 0; i < body_h; i++) {
                int li = scroll + i;
                if (li >= out_count) break;
                /* Truncate to inner_w display columns */
                char tmp[512];
                snprintf(tmp, sizeof(tmp), "%.*s", inner_w, out_lines[li]);
                mvwprintw(cw, 1 + i, 2, "%s", tmp);
            }
            /* Scroll indicators */
            if (scroll > 0)
                mvwprintw(cw, 1, win_w - 4, " ^ ");
            if (scroll + body_h < out_count)
                mvwprintw(cw, body_h, win_w - 4, " v ");
        } else if (!ran && git_mode) {
            /* Show git shortcut hints in the body before first run */
            int hint_y = body_h / 2 - 1;
            if (hint_y < 1) hint_y = 1;
            wattron(cw, A_DIM);
            mvwprintw(cw, hint_y,     2, "Quick shortcuts (press when prompt is empty):");
            mvwprintw(cw, hint_y + 1, 4, "s  status     l  log --oneline -20");
            mvwprintw(cw, hint_y + 2, 4, "d  diff       a  add <path>");
            mvwprintw(cw, hint_y + 3, 4, "c  commit     p  push");
            wattroff(cw, A_DIM);
        }

        draw_cmd_rule(cw, win_h - 3, win_w);
        draw_dim_text(cw, win_h - 2, git_mode
                      ? "s status  l log  d diff  a add  c commit  p push"
                      : "Enter to run  ESC to close");

        wrefresh(cw);

        /* Prompt — collect command */
        char new_cmd[512];
        const char *seed = typed[0] ? typed : (ran ? NULL : prefill);
        snprintf(new_cmd, sizeof(new_cmd), "%s", seed ? seed : "");

        int confirmed = prompt_input_win(cw, prompt_y, 2, inner_w,
                                         "> ", new_cmd, sizeof(new_cmd));
        if (confirmed < 0) {       /* the size changed under the prompt */
            snprintf(typed, sizeof(typed), "%s", new_cmd);
            popup_after_resize(cw);
            goto cmd_build;
        }
        typed[0] = '\0';           /* the text is used or dropped now */
        if (!confirmed && new_cmd[0] == '\0') {
            /* ESC with empty buffer — close */
            break;
        }

        /* Git mode single-key shortcuts (only when buffer is a single char) */
        if (git_mode && strlen(new_cmd) == 1) {
            char sc = new_cmd[0];
            if      (sc == 's') snprintf(new_cmd, sizeof(new_cmd), "git status");
            else if (sc == 'l') snprintf(new_cmd, sizeof(new_cmd), "git log --oneline -20");
            else if (sc == 'd') snprintf(new_cmd, sizeof(new_cmd), "git diff");
            else if (sc == 'a') {
                /* Prompt for path(s) to stage, e.g. "." or "qi.c" */
                char path[256] = "";
                draw_cmd_frame(cw, win_w, " GIT ", 0);
                draw_dim_text(cw, 2, "Path to stage (e.g. .  qi.c  subdir/file.c):");
                wrefresh(cw);
                int got = prompt_input_win(cw, 4, 2, inner_w, "add: ", path, sizeof(path));
                if (got < 0) {
                    popup_after_resize(cw);
                    goto cmd_build;
                }
                if (got && path[0]) {
                    snprintf(new_cmd, sizeof(new_cmd), "git add %s", path);
                } else {
                    prefill = "git ";
                    continue;
                }
            }
            else if (sc == 'p') snprintf(new_cmd, sizeof(new_cmd), "git push");
            else if (sc == 'c') {
                /* Inline commit: prompt for message then run git commit -m */
                char msg[256] = "";
                draw_cmd_frame(cw, win_w, " GIT ", 0);
                draw_dim_text(cw, 2, "Enter commit message (ESC to cancel):");
                wrefresh(cw);
                int got = prompt_input_win(cw, 4, 2, inner_w, "msg: ", msg, sizeof(msg));
                if (got < 0) {
                    popup_after_resize(cw);
                    goto cmd_build;
                }
                if (got && msg[0]) {
                    snprintf(new_cmd, sizeof(new_cmd), "git commit -m \"%s\"", msg);
                } else {
                    /* Cancelled */
                    prefill = "git ";
                    continue;
                }
            }
        }

        if (new_cmd[0] == '\0') continue;

        /* Build shell command with 2>&1 */
        char shell_cmd[600];
        snprintf(shell_cmd, sizeof(shell_cmd), "%s 2>&1", new_cmd);

        /* Run and capture */
        free(out_buf);
        free(out_lines);
        out_buf   = NULL;
        out_lines = NULL;
        out_count = 0;
        scroll    = 0;
        ran       = 1;

        out_buf = run_command(shell_cmd, NULL);
        if (out_buf) {
            out_lines = split_lines(out_buf, &out_count);
        }

        /* After running, stay in the loop to show output and allow
         * another command or ESC to close. */
        prefill = "";  /* clear prefill so next prompt starts empty */

        /* Show output; let user scroll or press any non-arrow key to
         * run another command or close. */
        for (;;) {
            draw_cmd_frame(cw, win_w, git_mode ? " GIT " : " COMMAND ", 1);

            /* Command echo */
            wattron(cw, A_DIM);
            mvwprintw(cw, 1, 2, "$ %.*s", inner_w - 2, new_cmd);
            wattroff(cw, A_DIM);

            /* Output lines */
            for (int i = 0; i < body_h - 1; i++) {
                int li = scroll + i;
                if (li >= out_count) break;
                char tmp[512];
                snprintf(tmp, sizeof(tmp), "%.*s", inner_w, out_lines[li]);
                mvwprintw(cw, 2 + i, 2, "%s", tmp);
            }
            if (scroll > 0)
                mvwprintw(cw, 2, win_w - 4, " ^ ");
            if (scroll + body_h - 1 < out_count)
                mvwprintw(cw, body_h, win_w - 4, " v ");

            draw_cmd_rule(cw, win_h - 3, win_w);
            draw_dim_text(cw, win_h - 2,
                          "Arrow keys to scroll  |  Enter for new command  |  ESC to close");

            wrefresh(cw);

            int k = wait_key(cw);
            if (k == KEY_RESIZE) {
                popup_after_resize(cw);
                goto cmd_build;
            }
            if (k == KEY_UP   || k == 'k') { if (scroll > 0) scroll--; }
            else if (k == KEY_DOWN || k == 'j') {
                if (scroll + body_h - 1 < out_count) scroll++;
            }
            else if (k == KEY_PPAGE) {
                scroll -= body_h - 1;
                if (scroll < 0) scroll = 0;
            }
            else if (k == KEY_NPAGE) {
                scroll += body_h - 1;
                if (scroll + body_h - 1 > out_count) scroll = out_count - body_h + 1;
                if (scroll < 0) scroll = 0;
            }
            else if (k == 27 || k == 'q') {
                /* ESC or q: close the popup entirely */
                goto cmd_done;
            }
            else if (k == 10 || k == 13) {
                /* Enter: break inner loop to show prompt again */
                break;
            }
            /* Any other key: treat as Enter (run another command) */
            else { break; }
        }
    }

cmd_done:
    free(out_buf);
    free(out_lines);
    if (cw) delwin(cw);
    touchwin(stdscr);
    refresh();
}

void show_about_window(void) {
    for (;;) {                     /* built again when the window is resized */
        int height = 15;
        int width = 60;
        if (height > LINES) height = LINES;
        if (width > COLS)   width  = COLS;
        int start_y = (LINES - height) / 2;
        int start_x = (COLS - width) / 2;

        WINDOW *about_win = newwin(height, width, start_y, start_x);
        if (!about_win) return;
        box(about_win, 0, 0);

        wattron(about_win, COLOR_PAIR(PAIR_YELLOW) | A_BOLD);
        mvwprintw(about_win, 0, (width - 10) / 2, " About qi ");
        wattroff(about_win, COLOR_PAIR(PAIR_YELLOW) | A_BOLD);

        mvwprintw(about_win, 2, 4, "qi - A Lightweight Text Editor");
        mvwprintw(about_win, 3, 4, "Version %s", VERSION);

        mvwprintw(about_win, 5, 4, "A lightweight, terminal-based text editor built for");
        mvwprintw(about_win, 6, 4, "speed, low footprint, and simple keyboard workflows.");

        mvwprintw(about_win, 8, 4, "License: GNU General Public License v3.0 (GPLv3)");
        mvwprintw(about_win, 9, 4, "Repository: https://github.com/quatscho/qi");

        wattron(about_win, A_DIM);
        mvwprintw(about_win, 11, 4, "(c) 2026, Christopher Camacho");
        wattroff(about_win, A_DIM);

        wattron(about_win, COLOR_PAIR(PAIR_YELLOW));
        mvwprintw(about_win, 13, (width - 29) / 2, "Press any key to close...");
        wattroff(about_win, COLOR_PAIR(PAIR_YELLOW));

        wrefresh(about_win);

        int ch = wait_key(about_win);
        if (ch != KEY_RESIZE) { delwin(about_win); break; }
        popup_after_resize(about_win);
    }

    touchwin(stdscr);
    refresh();
}

/* ---------- Help Dialog ---------- */
void show_help_window(void) {
    struct HelpEntry { const char *key; const char *desc; int is_header; };
    static const struct HelpEntry entries[] = {
        { "FILE",          NULL,                         1 },
        { "Ctrl+S",        "Save file",                  0 },
        { "Alt/Opt+S",     "Save As",                    0 },
        { "Ctrl+O",        "Open file",                  0 },
        { "Tab",           "Complete paths in prompts",  0 },
        { "Ctrl+Q",        "Quit",                       0 },
        { "",              "",                            0 },
        { "SEARCH",        NULL,                         1 },
        { "Ctrl+F",        "Find text",                  0 },
        { "Alt/Opt+F",     "Find backward",              0 },
        { "Alt/Opt+N",     "Find again",                 0 },
        { "Alt/Opt+C",     "Match case on/off",          0 },
        { "Alt/Opt+W",     "Whole word on/off",          0 },
        { "Ctrl+R",        "Find & Replace",             0 },
        { "Ctrl+G",        "Go to line",                 0 },
        { "",              "",                            0 },
        { "UNDO / REDO",   NULL,                         1 },
        { "Ctrl+U",        "Undo",                       0 },
        { "Ctrl+Y",        "Redo",                       0 },
        { "",              "",                            0 },
        { "EDITING",       NULL,                         1 },
        { "Ctrl+D",        "Delete line(s)",             0 },
        { "Ctrl+C",        "Copy line(s) / selection",   0 },
        { "Ctrl+Shift+K",  "Cut line(s) / selection",    0 },
        { "Ctrl+P",        "Paste line",                 0 },
        { "Ctrl+W",        "Delete word left",           0 },
        { "Ctrl+N",        "Duplicate line",             0 },
        { "Alt/Opt+K",     "Swap line up",               0 },
        { "Alt/Opt+J",     "Swap line down",             0 },
        { "Tab",           "Indent",                     0 },
        { "Shift+Tab",     "Dedent",                     0 },
        { "",              "",                            0 },
        { "SELECTION",     NULL,                         1 },
        { "Alt/Opt+V",     "Select with the arrows",     0 },
        { "Shift+arrows",  "Select (not in tmux)",       0 },
        { "Shift+Home",    "Line start (not in tmux)",   0 },
        { "Shift+End",     "Line end (not in tmux)",     0 },
        { "",              "",                            0 },
        { "NAVIGATION",    NULL,                         1 },
        { "Ctrl+T",        "Top of file",                0 },
        { "Ctrl+B",        "Bottom of file",             0 },
        { "Ctrl+A",        "Line start (smart)",         0 },
        { "Ctrl+E",        "Line end",                   0 },
        { "Alt/Opt+B",     "Jump to matching bracket",   0 },
        { "",              "",                            0 },
        { "VIEW",          NULL,                         1 },
        { "F3",            "Toggle Read-Only Mode",      0 },
        { "F4",            "Toggle gutter / col-81",     0 },
        { "F5",            "Toggle syntax highlight",    0 },
        { "F6",            "Toggle line wrap",            0 },
        { "Ctrl+X",        "Toggle Overwrite Mode",      0 },
        { "Ctrl+?",        "This help screen",           0 },
        { "Alt/Opt+A",     "Show About dialog",          0 },
        { "",              "",                            0 },
        { "COMMAND",       NULL,                         1 },
        { "Ctrl+Shift+\\", "Command popup",              0 },
        { "Alt/Opt+G",     "Git popup",                  0 },
    };
    int total = (int)(sizeof(entries) / sizeof(entries[0]));

    int win_h, win_w, inner_h, start_y, start_x;
    int scroll = 0;            /* kept across a rebuild */
    WINDOW *hw;

help_build:                    /* also reached again when the size changes */
    win_h = 22; win_w = 46;
    if (win_h > LINES - 2) win_h = LINES - 2;
    if (win_w > COLS)      win_w = COLS;
    inner_h = win_h - 6;
    start_y = (LINES - win_h) / 2;
    start_x = (COLS  - win_w) / 2;
    hw = newwin(win_h, win_w, start_y, start_x);
    if (!hw) return;
    keypad(hw, TRUE);

    for (;;) {
        werase(hw);
        box(hw, 0, 0);

        {
            const char *title = " HELP ";
            int tlen = (int)strlen(title);
            int tx = (win_w - tlen) / 2;
            mvwaddch(hw, 0, tx - 1,    ACS_RTEE);
            mvwaddch(hw, 0, tx + tlen, ACS_LTEE);
            wattron(hw, COLOR_PAIR(PAIR_YELLOW) | A_BOLD);
            mvwprintw(hw, 0, tx, "%s", title);
            wattroff(hw, COLOR_PAIR(PAIR_YELLOW) | A_BOLD);
        }

        int row = 1;
        int rendered = 0;
        for (int i = 0; i < total && row < 1 + inner_h; i++) {
            if (rendered < scroll) { rendered++; continue; }
            if (entries[i].is_header) {
                wattron(hw, A_BOLD | A_UNDERLINE);
                mvwprintw(hw, row, 2, "%s", entries[i].key);
                wattroff(hw, A_BOLD | A_UNDERLINE);
            } else if (entries[i].key[0] == '\0') {
            } else {
                mvwprintw(hw, row, 2,  "%-14s", entries[i].key);
                mvwprintw(hw, row, 16, "%s", entries[i].desc);
            }
            row++;
            rendered++;
        }

        if (scroll > 0) mvwprintw(hw, 1, win_w - 4, " ^ ");
        if (scroll + inner_h < total) mvwprintw(hw, inner_h, win_w - 4, " v ");

        int footer_start = win_h - 4;
        for (int x = 1; x < win_w - 1; x++) mvwaddch(hw, footer_start, x, ACS_HLINE);
        wattron(hw, A_DIM);
        mvwprintw(hw, footer_start + 1, 2, "Arrow keys to scroll");
        wattroff(hw, A_DIM);
        wattron(hw, COLOR_PAIR(PAIR_YELLOW));
        mvwprintw(hw, footer_start + 2, 2, "Press any key to close...");
        wattroff(hw, COLOR_PAIR(PAIR_YELLOW));

        /*{
            char copy[48];
            snprintf(copy, sizeof(copy), " (c) 2026 Christopher Camacho ");
            int clen = (int)strlen(copy);
            int cx = (win_w - clen) / 2;
            mvwaddch(hw, win_h - 1, cx - 1,    ACS_RTEE);
            mvwaddch(hw, win_h - 1, cx + clen, ACS_LTEE);
            wattron(hw, A_DIM);
            mvwprintw(hw, win_h - 1, cx, "%s", copy);
            wattroff(hw, A_DIM);
        }*/

        wrefresh(hw);

        int ch = wait_key(hw);
        if (ch == KEY_RESIZE) {
            popup_after_resize(hw);
            goto help_build;
        }
        if (ch == KEY_UP   || ch == 'k') { if (scroll > 0) scroll--; }
        else if (ch == KEY_DOWN || ch == 'j') { if (scroll + inner_h < total) scroll++; }
        else if (ch == KEY_PPAGE) { scroll -= inner_h; if (scroll < 0) scroll = 0; }
        else if (ch == KEY_NPAGE) { scroll += inner_h; if (scroll + inner_h > total) scroll = total - inner_h; if (scroll < 0) scroll = 0; }
        else break;
    }
    delwin(hw);
    touchwin(stdscr);
    refresh();
}

/* ---------- Editor Actions & Helpers ---------- */
static void handle_mouse_event(void) {
    MEVENT me;
    if (getmouse(&me) == OK) {
        int scroll_speed = 3;
        if (me.bstate & SCROLL_UP_BTN) {
            scroll_view_rows(-scroll_speed);
            pull_cursor_into_view();
        } else if (me.bstate & SCROLL_DOWN_BTN) {
            scroll_view_rows(scroll_speed);
            pull_cursor_into_view();
        } else if (me.bstate & (BUTTON1_PRESSED | BUTTON1_DOUBLE_CLICKED | BUTTON1_TRIPLE_CLICKED)) {
            int click_row = (int)me.y;
            int click_col = (int)me.x;
            if (click_row >= 2 && click_row < LINES - 2) {
                int gw_m = gutter_cols();
                int phys = 2;
                int found = 0;
                /* Same rows and columns the cursor moves by, so a click on a
                 * wrapped row lands where Down/Right would put the cursor. */
                for (int i = scroll_y; i < line_count && phys < LINES - 2; i++) {
                    int first = (i == scroll_y) ? scroll_row : 0;
                    int vrows = line_display_rows(i) - first;
                    if (click_row < phys + vrows) {
                        int col_within = click_col - gw_m + scroll_x;
                        if (col_within < 0) col_within = 0;
                        int new_cx = byte_at_display(i, first + (click_row - phys),
                                                     col_within);
                        current_line = i;
                        cursor_x = new_cx;
                        found = 1;

                        if (me.bstate & BUTTON1_TRIPLE_CLICKED) {
                            /* Triple-click: select entire line */
                            sel_active      = 1;
                            sel_line        = i;
                            sel_end_line    = i;
                            sel_start_col   = 0;
                            sel_end_col     = (int)strlen(lines[i]);
                            sel_anchor_line = -1;
                            cursor_x        = sel_end_col;
                        } else if (me.bstate & BUTTON1_DOUBLE_CLICKED) {
                            /* Double-click: select word or single non-space char
                             * under the cursor.  cursor_x is a byte offset. */
                            char *ln = lines[i];
                            int blen = (int)strlen(ln);
                            int cx = new_cx;
                            if (cx > blen) cx = blen;
                            /* Clamp to a valid byte boundary */
                            if (cx == blen && blen > 0) cx = blen - 1;
                            int start = cx, end = cx;
                            if (blen > 0 && cx < blen) {
                                unsigned char c = (unsigned char)ln[cx];
                                int is_word = (c == '_' || (c < 0x80 ? isalnum(c) : 1));
                                if (is_word) {
                                    /* Expand left */
                                    while (start > 0) {
                                        unsigned char pc = (unsigned char)ln[start - 1];
                                        if (!(pc == '_' || (pc < 0x80 ? isalnum(pc) : 1))) break;
                                        start--;
                                    }
                                    /* Expand right */
                                    while (end < blen) {
                                        unsigned char nc = (unsigned char)ln[end];
                                        if (!(nc == '_' || (nc < 0x80 ? isalnum(nc) : 1))) break;
                                        end++;
                                    }
                                } else {
                                    /* Non-word character: select just that char */
                                    end = cx + 1;
                                }
                            }
                            sel_active      = 1;
                            sel_line        = i;
                            sel_end_line    = i;
                            sel_start_col   = start;
                            sel_end_col     = end;
                            sel_anchor_line = -1;
                            cursor_x        = end;
                        } else {
                            /* Single click: clear any active selection */
                            clear_selection();
                        }
                        break;
                    }
                    phys += vrows;
                }
                if (!found && line_count > 0) {
                    current_line = line_count - 1;
                    cursor_x = (int)strlen(lines[current_line]);
                    clear_selection();
                }
            }
        }
    }
}

static void handle_backspace(void) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
    } else if (cursor_x > 0) {
        int start = utf8_prev_start(lines[current_line], cursor_x);
        int len = strlen(lines[current_line]);
        record_delete(current_line, start, cursor_x - start);
        memmove(lines[current_line] + start,
                lines[current_line] + cursor_x,
                len - cursor_x + 1);
        cursor_x = start; is_modified = 1;
    } else if (current_line > 0) {
        int target = current_line - 1;
        int target_len = strlen(lines[target]);
        int cur_len = strlen(lines[current_line]);
        char *merged = malloc(target_len + cur_len + 1);
        if (merged) {
            record_line_join(target, target_len, lines[current_line]);
            memcpy(merged, lines[target], target_len);
            memcpy(merged + target_len, lines[current_line], cur_len + 1);
            free(lines[target]); lines[target] = merged;
            remove_line_at(current_line);
            current_line--; cursor_x = target_len;
            is_modified = 1;
            if (current_line < scroll_y) { scroll_y = current_line; scroll_row = 0; }
        }
    }
}

static void handle_delete_key(void) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
    } else {
        int len = strlen(lines[current_line]);
        if (cursor_x < len) {
            int nbytes = utf8_seq_len((unsigned char)lines[current_line][cursor_x]);
            if (cursor_x + nbytes > len) nbytes = len - cursor_x;
            record_delete(current_line, cursor_x, nbytes);
            memmove(lines[current_line] + cursor_x,
                    lines[current_line] + cursor_x + nbytes,
                    len - cursor_x - nbytes + 1);
            is_modified = 1;
        } else if (current_line < line_count - 1) {
            int next = current_line + 1;
            int next_len = strlen(lines[next]);
            char *merged = malloc(len + next_len + 1);
            if (merged) {
                record_line_join(current_line, len, lines[next]);
                memcpy(merged, lines[current_line], len);
                memcpy(merged + len, lines[next], next_len + 1);
                free(lines[current_line]); lines[current_line] = merged;
                remove_line_at(next);
                is_modified = 1;
            }
        }
    }
}

static void handle_enter_key(int paste_batch_active) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
        return;
    }
    if (!paste_batch_active) record_line_split(current_line, cursor_x);

    int indent_len = 0;
    if (!is_pasting) {
        while (lines[current_line][indent_len] == ' ' ||
               lines[current_line][indent_len] == '\t')
            indent_len++;
        if (cursor_x < indent_len) indent_len = 0;
    }

    char *tail_text = lines[current_line] + cursor_x;
    int tail_len = (int)strlen(tail_text);
    char *new_line = malloc(indent_len + tail_len + 1);
    if (new_line) {
        memcpy(new_line, lines[current_line], indent_len);
        memcpy(new_line + indent_len, tail_text, tail_len + 1);
    } else {
        new_line = xstrdup(tail_text);
        indent_len = 0;
    }
    lines[current_line][cursor_x] = '\0';
    insert_line_at(current_line + 1, new_line);
    free(new_line);
    current_line++; cursor_x = indent_len;
    is_modified = 1;

    /* The new line can start one row lower than the cursor was, and a line
     * count says nothing about where that row is. */
    keep_cursor_in_view(0);
}

/* Insert a multi-byte UTF-8 sequence (2–4 bytes) at the cursor.
 * lead_byte is the first byte already read from getch().
 * Uses a bulk-line undo snapshot (same as paste) rather than per-byte undo. */
static void handle_utf8_char(int lead_byte, int paste_batch_active) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
        return;
    }

    /* Determine expected sequence length from the lead byte */
    unsigned char ub = (unsigned char)lead_byte;
    int seq_len;
    if      ((ub & 0xF8) == 0xF0) seq_len = 4;
    else if ((ub & 0xF0) == 0xE0) seq_len = 3;
    else if ((ub & 0xE0) == 0xC0) seq_len = 2;
    else return; /* not a valid UTF-8 lead byte */

    char seq[5] = {0};
    seq[0] = (char)lead_byte;

    /* Read the continuation bytes with a short timeout */
    nodelay(stdscr, TRUE);
    for (int i = 1; i < seq_len; i++) {
        int c = getch();
        if (c == ERR || (c & 0xC0) != 0x80) {
            /* Incomplete or invalid sequence — discard */
            nodelay(stdscr, FALSE);
            return;
        }
        seq[i] = (char)c;
    }
    nodelay(stdscr, FALSE);

    int len = (int)strlen(lines[current_line]);
    if (growth_capped(len, seq_len)) {
        snprintf(status_msg, sizeof(status_msg), "Line too long.");
        return;
    }

    if (!paste_batch_active) {
        save_undo_state_single(current_line);
    }

    if (overwrite_mode && cursor_x < len) {
        /* In overwrite mode, replace the UTF-8 character at cursor_x.
         * Determine the byte length of the character being overwritten. */
        unsigned char ob = (unsigned char)lines[current_line][cursor_x];
        int old_len = 1;
        if      ((ob & 0xF8) == 0xF0) old_len = 4;
        else if ((ob & 0xF0) == 0xE0) old_len = 3;
        else if ((ob & 0xE0) == 0xC0) old_len = 2;
        int delta = seq_len - old_len;
        if (growth_capped(len, delta)) {
            snprintf(status_msg, sizeof(status_msg), "Line too long.");
            return;
        }
        char *nl = malloc(len + delta + 1);
        if (!nl) return;
        memcpy(nl, lines[current_line], cursor_x);
        memcpy(nl + cursor_x, seq, seq_len);
        memcpy(nl + cursor_x + seq_len,
               lines[current_line] + cursor_x + old_len,
               len - cursor_x - old_len + 1);
        free(lines[current_line]); lines[current_line] = nl;
    } else {
        char *nl = malloc(len + seq_len + 1);
        if (!nl) return;
        memcpy(nl, lines[current_line], cursor_x);
        memcpy(nl + cursor_x, seq, seq_len);
        memcpy(nl + cursor_x + seq_len,
               lines[current_line] + cursor_x,
               len - cursor_x + 1);
        free(lines[current_line]); lines[current_line] = nl;
    }

    tracker_set_modified(current_line, cursor_x, 1);
    cursor_x += seq_len;
    is_modified = 1;
    mod_count++;
    if (mod_count >= 50) { auto_save(); mod_count = 0; }
}

static void handle_printable_char(int ch, int paste_batch_active) {
    if (read_only_mode) {
        snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
        return;
    }
    int len = strlen(lines[current_line]);
    if (!paste_batch_active) {
        record_char_ins(current_line, cursor_x, (char)ch);
    }
    if (overwrite_mode && cursor_x < len) {
        lines[current_line][cursor_x] = (char)ch;
    } else {
        char *new_line = malloc(len + 2);
        if (new_line) {
            memcpy(new_line, lines[current_line], cursor_x);
            new_line[cursor_x] = (char)ch;
            memcpy(new_line + cursor_x + 1, lines[current_line] + cursor_x, len - cursor_x + 1);
            free(lines[current_line]); lines[current_line] = new_line;
        }
    }
    tracker_set_modified(current_line, cursor_x, 1);
    cursor_x++; is_modified = 1;
    mod_count++;
    if (mod_count >= 50) { auto_save(); mod_count = 0; }
}

/* Keys the command dispatch does not claim: movement, editing, text entry. */
static void handle_input_key(int ch, int paste_batch_active) {
    /* With a mark open, every plain motion drags the selection along. */
    if (sel_mark && (ch == KEY_UP || ch == KEY_DOWN || ch == KEY_LEFT
                     || ch == KEY_RIGHT || ch == KEY_HOME || ch == KEY_END)) {
        selection_move(ch);
        return;
    }

    /* Shift with an arrow, Home or End extends the selection instead of
     * moving the cursor on its own. ncurses hands these over as the shifted
     * key codes: KEY_SLEFT/SRIGHT for the arrows, KEY_SR/SF for up and down,
     * KEY_SHOME/SEND for the line ends. */
    if (ch == KEY_SLEFT)  { selection_move(KEY_LEFT);  return; }
    if (ch == KEY_SRIGHT) { selection_move(KEY_RIGHT); return; }
    if (ch == KEY_SR)     { selection_move(KEY_UP);    return; }
    if (ch == KEY_SF)     { selection_move(KEY_DOWN);  return; }
    if (ch == KEY_SHOME)  { selection_move(KEY_HOME);  return; }
    if (ch == KEY_SEND)   { selection_move(KEY_END);   return; }

    if (ch == KEY_UP || ch == KEY_DOWN || ch == KEY_LEFT || ch == KEY_RIGHT) {
        move_cursor(ch);
        scroll_into_view();
    }
    else if (ch == KEY_WORD_LEFT_1 || ch == KEY_WORD_LEFT_2) {
        if (cursor_x > 0) {
            while (cursor_x > 0 && isspace((unsigned char)lines[current_line][cursor_x-1])) cursor_x--;
            while (cursor_x > 0 && !isspace((unsigned char)lines[current_line][cursor_x-1])) cursor_x--;
        }
        draw_screen(); return;
    }
    else if (ch == KEY_WORD_RIGHT_1 || ch == KEY_WORD_RIGHT_2) {
        int len = strlen(lines[current_line]);
        if (cursor_x < len) {
            while (cursor_x < len && !isspace((unsigned char)lines[current_line][cursor_x])) cursor_x++;
            while (cursor_x < len && isspace((unsigned char)lines[current_line][cursor_x])) cursor_x++;
        }
        draw_screen(); return;
    }
    else if (ch == KEY_PPAGE) {
        page_display_rows(-visible_rows());
    }
    else if (ch == KEY_NPAGE) {
        page_display_rows(visible_rows());
    }
    else if (ch == KEY_HOME) {
        cursor_x = 0;
    }
    else if (ch == KEY_END || ch == CTRL_KEY('e')) {
        cursor_x = (int)strlen(lines[current_line]);
    }
    else if (ch == CTRL_KEY('a')) {
        int first_nws = 0;
        while (first_nws < (int)strlen(lines[current_line]) &&
               isspace((unsigned char)lines[current_line][first_nws]))
            first_nws++;
        cursor_x = (cursor_x == first_nws) ? 0 : first_nws;
    }
    else if (ch == 9) {
        if (read_only_mode) {
            snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
        } else {
            int len = strlen(lines[current_line]);
            int is_makefile = (strstr(current_filename, "Makefile") != NULL);
            int tab_size = is_makefile ? 1 : 4;
            char *new_line = malloc(len + tab_size + 1);
            if (new_line) {
                record_bulk(current_line, 1);
                memcpy(new_line, lines[current_line], cursor_x);
                if (is_makefile) new_line[cursor_x] = '\t';
                else memset(new_line + cursor_x, ' ', tab_size);
                memcpy(new_line + cursor_x + tab_size, lines[current_line] + cursor_x, len - cursor_x + 1);
                free(lines[current_line]); lines[current_line] = new_line;
                for (int i = 0; i < tab_size; i++)
                    tracker_set_modified(current_line, cursor_x + i, 1);
                cursor_x += tab_size;
                is_modified = 1; mod_count++;
            }
        }
    }
    else if (ch == KEY_BTAB) {
        if (read_only_mode) {
            snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
        } else {
            int is_makefile = (strstr(current_filename, "Makefile") != NULL);
            int tab_size = is_makefile ? 1 : 4;
            int removed = 0;
            record_bulk(current_line, 1);
            while (removed < tab_size && lines[current_line][0] == ' ') {
                int ll = (int)strlen(lines[current_line]);
                memmove(lines[current_line], lines[current_line] + 1, ll);
                removed++;
            }
            if (removed == 0 && lines[current_line][0] == '\t') {
                int ll = (int)strlen(lines[current_line]);
                memmove(lines[current_line], lines[current_line] + 1, ll);
                removed = 1;
            }
            if (removed > 0) {
                if (cursor_x >= removed) cursor_x -= removed;
                else cursor_x = 0;
                is_modified = 1;
            }
        }
    }
    else if (ch == 10 || ch == 13) {
        handle_enter_key(paste_batch_active);
    }
    else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
        handle_backspace();
    }
    else if (ch == KEY_DC) {
        handle_delete_key();
    }
    else if (ch >= 32 && ch <= 126) {
        handle_printable_char(ch, paste_batch_active);
    }
    /* Multi-byte UTF-8: lead byte 0xC0–0xFF arrives as a positive int
     * from getch() when ncurses is in raw/noecho mode with setlocale set.
     * Collect the continuation bytes and insert the full sequence. */
    else if (ch >= 0xC0 && ch <= 0xFF) {
        handle_utf8_char(ch, paste_batch_active);
    }
}

/* ---------- Main Loop ---------- */
int main(int argc, char *argv[]) {
    setlocale(LC_ALL, "");

    char *prog_name = strrchr(argv[0], '/');
    prog_name = prog_name ? prog_name + 1 : argv[0];
    if (strcmp(prog_name, "view") == 0 || strcmp(prog_name, "roqi") == 0) {
        read_only_mode = 1;
    }

    char *target_filename = NULL;
    char *target_line_arg = NULL;

    /* ---------- Command Line Flags ---------- */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: qi [options] [filename] [+line|:line]\n\n");
            printf("Options:\n");
            printf("  -h, --help             Display this help message\n");
            printf("  -v, --version          Display version information\n");
            printf("  -r, --read-only        Open file in read-only mode\n");
            printf("  -L, --no-line-numbers  Disable line numbers on startup\n");
            printf("  -b, --backup           Create a backup copy before saving\n");
            printf("  -t, --trim             Strip trailing whitespace when saving\n");
            return 0;
        } else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("qi text editor v%s\n", VERSION);
            return 0;
        } else if (strcmp(argv[i], "-r") == 0 || strcmp(argv[i], "--read-only") == 0) {
            read_only_mode = 1;
        } else if (strcmp(argv[i], "-L") == 0 || strcmp(argv[i], "--no-line-numbers") == 0) {
            gutter_visible = 0;
        } else if (strcmp(argv[i], "-b") == 0 || strcmp(argv[i], "--backup") == 0) {
            create_backup = 1;
        } else if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--trim") == 0) {
            trim_trailing = 1;
        } else if (argv[i][0] == '+' || argv[i][0] == ':') {
            target_line_arg = argv[i];
        } else if (!target_filename) {
            target_filename = argv[i];
        }
    }

    struct termios tty;
    if (tcgetattr(STDIN_FILENO, &tty) == 0) {
        tty.c_iflag &= ~IXON;
        tcsetattr(STDIN_FILENO, TCSANOW, &tty);
    }
    printf("\e[?2004l"); fflush(stdout);

    initscr();
    colors_init();
    set_escdelay(25);
    raw();
    noecho();
    keypad(stdscr, TRUE);

    /* Bind terminal escape sequences for ALT/OPT combos */
    define_key("\033s", KEY_ALT_S);
    define_key("\033g", KEY_ALT_G);
    define_key("\033v", KEY_ALT_V);
    define_key("\033c", KEY_ALT_C);
    define_key("\033f", KEY_ALT_F);
    define_key("\033n", KEY_ALT_N);
    define_key("\033w", KEY_ALT_W);

    printf("\033[?2004h");
    fflush(stdout);

    curs_set(1);
    /* ALL_MOUSE_EVENTS ensures button 5 (scroll down) is registered even
     * on macOS system ncurses where BUTTON5_PRESSED may not be natively
     * defined and the terminal sends scroll-down as a separate button. */
    mousemask(ALL_MOUSE_EVENTS, NULL);

    /* Flags stay zero, so no SA_RESTART: the read waiting for a key must come
     * back, or the flag the handler sets goes unread until someone types. */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = fatal_signal_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP,  &sa, NULL);

    tracker_init(1024, 1);

    undo_buf = calloc(UNDO_CAP, sizeof(UndoOp));
    redo_buf = calloc(UNDO_CAP, sizeof(UndoOp));

    ensure_one_line();

    if (target_filename) {
        load_file(target_filename);
        if (target_line_arg) {
            int target_line = atoi(&target_line_arg[1]);
            if (target_line > 0 && target_line <= line_count) {
                current_line = target_line - 1; cursor_x = 0;
                center_viewport();
            }
        }
    } else {
        strcpy(current_filename, "untitled.txt");
        if (!read_only_mode) claim_file(current_filename);
    }

    struct timespec last_input_time = {0, 0};
    int paste_batch_active = 0;

    while (1) {
        /* A key that did not extend the selection drops it here, before the
         * frame it caused, so no keystroke leaves a stale highlight behind. */
        if (sel_drop) { clear_selection(); sel_drop = 0; }
        draw_screen();
        /* Only input redraws the screen, so wake now and then while a message
         * is up; without that an idle editor keeps it forever. The read goes
         * back to blocking at once for the handlers below. */
        wtimeout(stdscr, status_msg[0] ? STATUS_TICK_MS : -1);
        int ch = getch();
        wtimeout(stdscr, -1);

        /* A signal interrupts the read, so this comes before ERR is taken for
         * a tick of the clock. */
        if (got_fatal_signal) {
            if (is_modified && !read_only_mode) save_file();
            break;
        }
        if (ch == ERR) continue;
        /* A resize is not a key: it keeps the selection, redraws, and never
         * reaches the handlers. */
        if (ch == KEY_RESIZE) {
            redraw_after_resize();
            continue;
        }
        /* A mouse report brings its own selection; every other key has to ask
         * for one back by being a shift motion. */
        sel_drop = (ch == KEY_MOUSE) ? 0 : 1;

        if (ch == 27) {
            nodelay(stdscr, TRUE);
            int next1 = getch();

            if (next1 == ERR) {
                nodelay(stdscr, FALSE);
                continue;
            }

            /* Direct ESC + Up/Down key bindings (Mac Terminal / Meta Mode) */
            if (next1 == 'k') {
                nodelay(stdscr, FALSE);
                swap_line_up();
                continue;
            } else if (next1 == 'j') {
                nodelay(stdscr, FALSE);
                swap_line_down();
                continue;
            }

            if (next1 == 'a' || next1 == 'A') {
                nodelay(stdscr, FALSE);
                show_about_window();
                continue;
            }

            if (next1 == 's' || next1 == 'S') {
                nodelay(stdscr, FALSE);
                save_as_file();
                continue;
            }

            if (next1 == 'v' || next1 == 'V') {
                nodelay(stdscr, FALSE);
                toggle_selection_mark();
                continue;
            }

            if (next1 == 'f' || next1 == 'F') {
                nodelay(stdscr, FALSE);
                find_text(1);
                continue;
            }

            if (next1 == 'n' || next1 == 'N') {
                nodelay(stdscr, FALSE);
                repeat_find();
                continue;
            }

            if (next1 == 'c' || next1 == 'C') {
                nodelay(stdscr, FALSE);
                toggle_find_case();
                continue;
            }

            if (next1 == 'w' || next1 == 'W') {
                nodelay(stdscr, FALSE);
                toggle_find_word();
                continue;
            }

            if (next1 == 'b' || next1 == 'B') {
                nodelay(stdscr, FALSE);
                if (find_matching_bracket(current_line, cursor_x)) {
                    current_line = match_line;
                    cursor_x    = match_col;
                    /* A jump inside the view leaves it alone; one that lands
                     * outside it moves the view by rows, so tall lines above
                     * cannot put the target past the bottom edge. */
                    keep_cursor_in_view(0);
                } else {
                    snprintf(status_msg, sizeof(status_msg), "No matching bracket.");
                }
                continue;
            }

            /* Extended CSI Escape Sequences parsing */
            if (next1 == '[') {
                int next2 = getch();

                if (next2 == '1') {
                    int semicolon = getch();
                    int modifier  = getch();
                    int direction = getch();

                    if (semicolon == ';' && (modifier == '3' || modifier == '9' || modifier == '5')) {
                        if (direction == 'A') {
                            nodelay(stdscr, FALSE);
                            swap_line_up();
                            continue;
                        } else if (direction == 'B') {
                            nodelay(stdscr, FALSE);
                            swap_line_down();
                            continue;
                        }
                    }
                } else if (next2 == '2') {
                    char seq[16] = {0};
                    int idx = 0;
                    int c;
                    while ((c = getch()) != ERR && idx < 10) {
                        seq[idx++] = c;
                        if (c == '~') break;
                    }
                    if (strcmp(seq, "00~") == 0) {
                        is_pasting = 1;
                        nodelay(stdscr, FALSE);
                        continue;
                    } else if (strcmp(seq, "01~") == 0) {
                        is_pasting = 0;
                        nodelay(stdscr, FALSE);
                        continue;
                    }
                }
            }
            nodelay(stdscr, FALSE);
        }

        /* Wall-clock gap, not CPU time: the app sits blocked in getch()
         * between keys, so CPU time makes every keystroke look like a paste. */
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double ms_since_last = (double)(now.tv_sec - last_input_time.tv_sec) * 1000.0
                             + (double)(now.tv_nsec - last_input_time.tv_nsec) / 1000000.0;
        last_input_time = now;

        if (!read_only_mode && (is_pasting || ms_since_last < PASTE_GAP_MS)
            && ch != CTRL_KEY('u') && ch != CTRL_KEY('y')) {
            if (!paste_batch_active) {
                save_undo_state_batch(current_line, line_count - current_line);
                paste_batch_active = 1;
            }
        } else {
            paste_batch_active = 0;
        }

        status_msg[0] = '\0';

        if (file_mtime != 0 && strcmp(current_filename, "untitled.txt") != 0) {
            struct stat st;
            if (stat(current_filename, &st) == 0 && st.st_mtime != file_mtime) {
                file_mtime = st.st_mtime;
                move(LINES - 1, 0); clrtoeol();
                attron(COLOR_PAIR(PAIR_RED));
                printw("File changed on disk! Reload? (y/n): ");
                attroff(COLOR_PAIR(PAIR_RED));
                refresh();
                int ans = wait_key(stdscr);
                if (ans == 'y' || ans == 'Y') {
                    load_file(current_filename);
                    snprintf(status_msg, sizeof(status_msg), "Reloaded '%s' from disk.", current_filename);
                }
                continue;
            }
        }

        if (ch == CTRL_KEY('q')) {
            if (is_modified) {
                move(LINES-1,0); clrtoeol();
                attron(COLOR_PAIR(PAIR_RED));
                printw("Unsaved changes! Quit anyway? (y/n): ");
                attroff(COLOR_PAIR(PAIR_RED));
                refresh();
                int confirm = wait_key(stdscr);
                if (confirm == 'y' || confirm == 'Y') break;
                else continue;
            } else break;
        }
        else if (ch == CTRL_KEY('o')) interactive_open();
        else if (ch == CTRL_KEY('s')) save_file();
        else if (ch == KEY_ALT_S) save_as_file();
        else if (ch == KEY_ALT_V) toggle_selection_mark();
        else if (ch == CTRL_KEY('w')) {
            if (read_only_mode) {
                snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
            } else if (cursor_x > 0) {
                int orig = cursor_x;
                while (cursor_x > 0 && isspace((unsigned char)lines[current_line][cursor_x-1])) cursor_x--;
                while (cursor_x > 0 && !isspace((unsigned char)lines[current_line][cursor_x-1])) cursor_x--;
                record_bulk(current_line, 1);
                int line_len = (int)strlen(lines[current_line]);
                memmove(lines[current_line] + cursor_x,
                        lines[current_line] + orig,
                        line_len - orig + 1);
                is_modified = 1;
            }
        }
        else if (ch == KEY_F(3)) {
            read_only_mode = !read_only_mode;
            snprintf(status_msg, sizeof(status_msg), "Read-Only mode %s", read_only_mode ? "ON" : "OFF");
        }
        else if (ch == KEY_F(4)) {
            gutter_visible = !gutter_visible;
            snprintf(status_msg, sizeof(status_msg), "Gutter %s.", gutter_visible ? "on" : "off");
        }
        else if (ch == KEY_F(5)) {
            syntax_highlight_enabled = !syntax_highlight_enabled;
            snprintf(status_msg, sizeof(status_msg), "Syntax highlighting %s.", syntax_highlight_enabled ? "on" : "off");
        }
        else if (ch == KEY_F(6)) {
            wrap_long_lines = !wrap_long_lines;
            scroll_row = 0;   /* the old row count no longer means anything */
            scroll_into_view();
            snprintf(status_msg, sizeof(status_msg), "Line wrap %s.",
                     wrap_long_lines ? "on" : "off");
        }
        else if (ch == CTRL_KEY('n')) {
            if (read_only_mode) {
                snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot modify.");
            } else {
                record_bulk(current_line, 1);
                insert_line_at(current_line + 1, lines[current_line]);
                current_line++;
                is_modified = 1;
                snprintf(status_msg, sizeof(status_msg), "Line duplicated.");
            }
        }
        else if (ch == CTRL_KEY('f')) find_text(0);
        else if (ch == KEY_ALT_F) find_text(1);
        else if (ch == KEY_ALT_N) repeat_find();
        else if (ch == KEY_ALT_C) toggle_find_case();
        else if (ch == KEY_ALT_W) toggle_find_word();
        else if (ch == CTRL_KEY('?')) show_help_window();
        else if (ch == 28)                show_command_window("");   /* Ctrl+\ */
        else if (ch == KEY_ALT_G)         show_command_window("git ");
        else if (ch == CTRL_KEY('r')) replace_text();
        else if (ch == CTRL_KEY('g')) goto_line();
        else if (ch == CTRL_KEY('u')) undo();
        else if (ch == CTRL_KEY('y')) redo_op();
        else if (ch == CTRL_KEY('d')) delete_lines_interactive();
        else if (ch == CTRL_KEY('x')) {
            if (read_only_mode) {
                snprintf(status_msg, sizeof(status_msg), "File is Read-Only!");
            } else {
                overwrite_mode = !overwrite_mode;
                snprintf(status_msg, sizeof(status_msg), "Mode: %s", overwrite_mode ? "OVERWRITE" : "INSERT");
            }
        }
        else if (ch == CTRL_KEY('t')) {
            current_line = 0; cursor_x = 0; scroll_y = 0; scroll_row = 0;
        }
        else if (ch == CTRL_KEY('b')) {
            current_line = line_count - 1; cursor_x = 0;
            /* Back a screen in rows from the last line's first row, so it lands
             * on the bottom row: the lines above may be taller than one row. */
            scroll_y = current_line; scroll_row = 0;
            scroll_view_rows(-(visible_rows() - 1));
        }
        else if (ch == CTRL_KEY('k')) {
            /* If a mouse selection is active, cut just the selected text;
             * otherwise fall back to the interactive line-range cut. */
            if (sel_active) {
                cut_selection();
                sel_drop = 0;
            } else {
                cut_lines_interactive();
            }
        }
        else if (ch == CTRL_KEY('c')) {
            /* If a mouse selection is active, copy just the selected text;
             * otherwise fall back to the interactive line-range copy. */
            if (sel_active) {
                if (copy_selection()) {
                    int copied_len = selection_chars();
                    clear_selection();
                    sel_drop = 0;
                    snprintf(status_msg, sizeof(status_msg), "Copied %d character(s).", copied_len);
                }
            } else {
                copy_lines_interactive();
            }
        }
        else if (ch == CTRL_KEY('p')) {
            if (read_only_mode) {
                snprintf(status_msg, sizeof(status_msg), "File is Read-Only! Cannot paste.");
            } else if (clipboard_line && strlen(clipboard_line) > 0) {
                /* Try inline paste first (single-line selection clipboard);
                 * fall back to line-based paste for multi-line clipboard. */
                if (!paste_inline()) {
                    record_bulk(current_line, line_count - current_line);

                    const char *p = clipboard_line;
                    int inserted = 0;

                    while (*p != '\0') {
                        const char *next_nl = strchr(p, '\n');
                        size_t len = next_nl ? (size_t)(next_nl - p) : strlen(p);

                        char *line_buf = malloc(len + 1);
                        if (line_buf) {
                            memcpy(line_buf, p, len);
                            line_buf[len] = '\0';
                            insert_line_at(current_line + inserted, line_buf);
                            free(line_buf);
                            inserted++;
                        }

                        if (!next_nl) break;
                        p = next_nl + 1;
                    }

                    cursor_x = 0;
                    is_modified = 1;
                    snprintf(status_msg, sizeof(status_msg), "Pasted %d line(s).", inserted);
                }
            } else {
                snprintf(status_msg, sizeof(status_msg), "Clipboard is empty.");
            }
        }
        else if (ch == KEY_MOUSE) {
            handle_mouse_event();
        }
        else handle_input_key(ch, paste_batch_active);
    }

    for (int i = 0; i < undo_count; i++) free_op(&undo_buf[(undo_head + i) % UNDO_CAP]);
    free(undo_buf);
    for (int i = 0; i <= redo_top; i++) free_op(&redo_buf[i]);
    free(redo_buf);
    free(clipboard_line);
    tracker_free();
    for (int i = 0; i < line_count; i++) free(lines[i]);
    free(lines);

    session_unlock();
    restore_terminal();
    return 0;
}
