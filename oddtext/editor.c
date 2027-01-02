/* Interactive editor: terminal input, screen layout, editing, undo and dialogs. */
#include "oddtext.h"
#include "../common/suite.h"
#include <unistd.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <wchar.h>
#include <wctype.h>
#include <locale.h>
#include <ctype.h>
#include <strings.h>
#include "ui.h"
#include "filelist.h"
#include "spell.h"
#include "clipboard.h"
#include "tableclip.h"
#include "officeclip.h"
#include "imageedit.h"
#include "numbering.h"
#include "fields.h"
#include "columns.h"
#include <limits.h>
#include <sys/time.h>
#include <time.h>
/* Private format-cache hook: a loaded document may be moved into place. */
void style_cache_forget(Doc *doc);
/* A document position: block index and glyph offset within that block. */
typedef struct {
    size_t b, p;
} Pos;
/* A wrapped visual line: block, first/end glyphs and next glyph offset. */
typedef struct {
    size_t b, a, z, next;
    int width, blank;
    size_t object_node;
    int object_row, object_height; /* zero height for ordinary lines */
} Line;
/* One local rewrap replaces [start, old_end) by [start, new_end). */
typedef struct {
    size_t start, old_end, new_end;
    int valid;
} Rewrap;
/* An undo snapshot owns its block copies and references immutable revisions. */
typedef struct {
    Block *b;
    size_t n;
    Pos pos;
    unsigned long rev;
    size_t bytes, version, source, meta_version;
} Snapshot;
typedef struct {
    Snapshot a[32];
    size_t n, bytes;
} History;
typedef struct {
    const char *style;
    unsigned path, bits;
} PaintStyle;
typedef struct {
    PaintStyle paint_styles[64];
    unsigned paint_count;
    Doc *d;
    UiConfig cfg;
    int menu, menu_first, mx[M_COUNT], me[M_COUNT], mouse_down;
    Pos pos, mark;
    int selecting, typing, preferred, group, reveal, layout_dirty;
    unsigned path;
    unsigned long rev, saved, clock, recovery_rev, recovery_epoch, snapshot_epoch;
    History undo, redo;
    char *recovery_path;
    time_t recovery_due;
    int recovery_interval;
    Line *lines, *scratch;
    size_t nl, cl, top, scratch_cap, dirty_block;
    int rows, cols, margin, width, ascii, text_view;
    unsigned char *folds;
    size_t fold_count;
    int pane_requested, pane_width;
    size_t *pane_headings, pane_count, pane_top, pane_cap;
    Block *clip;
    size_t clipn, clipcount;
    char clip_id[64];
    char **screen;
    int screenrows;
    int fast_redraw, reuse_rows;
    char msg[512];
    SuiteStatus status;
    char *search;
    int search_nocase, search_whole;
} Editor;
typedef struct {
    int x, y, button, release, motion, wheel, shift;
} Mouse;
static Mouse mouse;
static int mouse_on;

/* Enable or disable terminal mouse reporting without redundant escape sequences. */
static void mouse_mode(int on)
{
    const char *s = appearance_mouse_sequence(on, 1);
    if (on != mouse_on) {
        write(1, s, strlen(s));
        mouse_on = on;
    }
}

/* Choose mouse reporting from preferences and the terminal type. */
static void configure_mouse(Editor *editor)
{
    mouse_mode(appearance_mouse_enabled(editor->cfg.mouse));
}

/* Decode a terminal mouse report into the shared event structure. */
static int mouse_key(int b, int x, int y, int release)
{
    if (x < 1 || y < 1)
        return K_ESC;
    mouse.x = x;
    mouse.y = y;
    mouse.button = b & 3;
    mouse.motion = !!(b & 32);
    mouse.release = release || (!(b & 64) && (b & 3) == 3);
    mouse.wheel = (b & 64) ? ((b & 1) ? 1 : -1) : 0;
    mouse.shift = !!(b & 4);
    return K_MOUSE;
}

static struct termios oldterm;
static int active;
static volatile sig_atomic_t resize_flag, stop_flag;

/* Restore the original terminal attributes and leave the alternate screen. */
static void restore(void)
{
    if (active) {
        const char s[] = "\017\033(B\033[0m\033[?25h\033[?1049l";
        mouse_mode(0);
        tcsetattr(0, TCSAFLUSH, &oldterm);
        write(1, s, sizeof s - 1);
        active = 0;
    }
}

/* Record asynchronous terminal resize or termination requests. */
static void sig(int n)
{
    if (n == SIGWINCH)
        resize_flag = 1;
    else
        stop_flag = 1;
}

/* Enter raw terminal mode and register cleanup and signal handlers. */
static int terminal(void)
{
    struct termios settings;
    struct sigaction action;
    const char escape[] = "\033[?1049h\017\033(B\033[2J\033[?25h";
    if (!isatty(0) || !isatty(1) || tcgetattr(0, &oldterm) < 0)
        return 0;
    settings = oldterm;
    settings.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON | IXOFF);
    settings.c_oflag &= ~OPOST;
    settings.c_cflag |= CS8;
    settings.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    settings.c_cc[VMIN] = 1;
    settings.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSAFLUSH, &settings) < 0)
        return 0;
    active = 1;
    atexit(restore);
    memset(&action, 0, sizeof action);
    action.sa_handler = sig;
    sigemptyset(&action.sa_mask);
    sigaction(SIGWINCH, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    write(1, escape, sizeof escape - 1);
    return 1;
}

/* Set the transient editor status message. */
static void message(Editor *editor, const char *f, ...)
{
    va_list a;
    va_start(a, f);
    vsnprintf(editor->msg, sizeof editor->msg, f, a);
    va_end(a);
}

/* Snapshot only dirty revisions, at most once per configured interval.
 * The ordinary save state and original package remain untouched. */
static Editor *recovery_editor;
static void recovery_clear(Editor *e);

/* Write a recovery snapshot when the dirty revision and timer warrant it. */
static void recovery_tick(Editor *editor, int force)
{
    time_t now = time(NULL);
    if (editor->rev == editor->saved || editor->d->tracked) {
        if (force)
            message(editor, "No unsaved changes to recover");
        if (editor->recovery_path)
            recovery_clear(editor);
        editor->recovery_due = 0;
        return;
    }
    if (!force && !editor->recovery_interval)
        return;
    if (!force && editor->recovery_rev == editor->rev && editor->snapshot_epoch == editor->recovery_epoch &&
        editor->recovery_path)
        return;
    if (!editor->recovery_due)
        editor->recovery_due = now + editor->recovery_interval;
    if (!force && now < editor->recovery_due)
        return;
    editor->recovery_due = now + editor->recovery_interval;
    if (!editor->recovery_path)
        editor->recovery_path = recovery_create(editor->d->file);
    if (editor->recovery_path && doc_snapshot(editor->d, editor->recovery_path)) {
        editor->recovery_rev = editor->rev;
        editor->snapshot_epoch = editor->recovery_epoch;
        if (force)
            message(editor, "Recovery copy saved: %s", editor->recovery_path);
    } else
        message(editor, "Recovery failed: %s", error_msg);
}

/* Remove the current recovery copy and reset recovery bookkeeping. */
static void recovery_clear(Editor *editor)
{
    recovery_remove(editor->recovery_path);
    editor->recovery_path = NULL;
    editor->recovery_due = 0;
    editor->recovery_rev = 0;
    editor->snapshot_epoch = 0;
    editor->recovery_epoch = 0;
}

/* Read one terminal byte, servicing recovery and signal flags while waiting. */
static int readbyte(int ms)
{
    unsigned char byte;
    ssize_t result;
    fd_set set;
    struct timeval timeout;
    for (; ;) {
        if (stop_flag)
            return -1;
        if (resize_flag)
            return -2;
        if (ms < 0 && recovery_editor)
            recovery_tick(recovery_editor, 0);
        FD_ZERO(&set);
        FD_SET(0, &set);
        timeout.tv_sec = ms < 0 ? 1 : ms / 1000;
        timeout.tv_usec = ms < 0 ? 0 : (ms % 1000)*1000;
        result = select(1, &set, NULL, NULL, &timeout);
        if (result < 0 && errno == EINTR)
            continue;
        if (result == 0 && ms < 0)
            continue;
        if (result <= 0)
            return resize_flag ? -2 : -1;
        result = read(0, &byte, 1);
        if (result == 1)
            return byte;
        if (result < 0 && errno == EINTR)
            continue;
        return resize_flag ? -2 : -1;
    }
}

/* A SIGWINCH during a multi-byte key must not turn an arrow or Shift-Tab
 * into Escape and accidentally dismiss a form. Finish the key, then report
 * the resize at the next input boundary. */
static int resize_deferred;

static int key_tail_byte(int timeout)
{
    int k;
    while ((k = readbyte(timeout)) == -2) {
        resize_flag = 0;
        resize_deferred = 1;
    }
    return k;
}

/* Decode terminal input, including escape sequences and modified keys. */
static int key(void)
{
    int byte;
    if (resize_deferred) {
        resize_deferred = 0;
        resize_flag = 0;
        return K_RESIZE;
    }
    byte = readbyte(-1);
    if (byte == -2) {
        resize_flag = 0;
        return K_RESIZE;
    }
    if (byte < 0)
        return K_EOF;
    if (byte == 27) {
        char seq[64];
        int length = 0, x = key_tail_byte(45);
        if (x < 0)
            return K_ESC;
        if (x != '[' && x != 'O') {
            if (x >= 33 && x <= 126)
                return ALT(tolower(x));
            return K_ESC;
        }
        while (length < 62) {
            x = key_tail_byte(45);
            if (x < 0)
                break;
            seq[length++] = (char) x;
            if (x >= 0x40 && x <= 0x7e && !(length == 1 && x == '['))
                break;
        }
        seq[length] = 0;
        if (!strcmp(seq, "M")) {
            int mb = key_tail_byte(45), mx = key_tail_byte(45), my = key_tail_byte(45);
            if (mb >= 32 && mx > 32 && my > 32)
                return mouse_key(mb - 32, mx - 32, my - 32, 0);
            return K_ESC;
        }
        if (seq[0] == '<') {
            int mb, mx, my;
            char end, extra;
            if (sscanf(seq + 1, "%d;%d;%d%c%c", &mb, &mx, &my, &end, &extra) == 4 && (end == 'M' || end == 'm'))
                return mouse_key(mb, mx, my, end == 'm');
            return K_ESC;
        }
        if (!strcmp(seq, "Z"))
            return K_BTAB;
        if (!strcmp(seq, "A"))
            return K_UP;
        if (!strcmp(seq, "B"))
            return K_DOWN;
        if (!strcmp(seq, "C"))
            return K_RIGHT;
        if (!strcmp(seq, "D"))
            return K_LEFT;
        if (!strcmp(seq, "H") || !strcmp(seq, "1~") || !strcmp(seq, "7~"))
            return K_HOME;
        if (!strcmp(seq, "F") || !strcmp(seq, "4~") || !strcmp(seq, "8~"))
            return K_END;
        if (!strcmp(seq, "5~"))
            return K_PGUP;
        if (!strcmp(seq, "6~"))
            return K_PGDN;
        if (!strcmp(seq, "3~"))
            return K_DEL;
        if (!strcmp(seq, "P") || !strcmp(seq, "11~") || !strcmp(seq, "[A"))
            return K_F1;
        if (!strcmp(seq, "Q") || !strcmp(seq, "12~") || !strcmp(seq, "[B"))
            return K_F2;
        if (!strcmp(seq, "R") || !strcmp(seq, "13~") || !strcmp(seq, "[C"))
            return K_F3;
        if (!strcmp(seq, "S") || !strcmp(seq, "14~") || !strcmp(seq, "[D"))
            return K_F4;
        if (!strcmp(seq, "15~") || !strcmp(seq, "[E"))
            return K_F5;
        if (!strcmp(seq, "17~"))
            return K_F6;
        if (!strcmp(seq, "18~"))
            return K_F7;
        if (!strcmp(seq, "19~"))
            return K_F8;
        if (!strcmp(seq, "20~"))
            return K_F9;
        if (!strcmp(seq, "21~"))
            return K_F10;
        if (!strcmp(seq, "23~"))
            return K_F11;
        if (!strcmp(seq, "24~"))
            return K_F12;
        if (!strcmp(seq, "1;5H") || !strcmp(seq, "7;5~"))
            return K_DOC_HOME;
        if (!strcmp(seq, "1;5F") || !strcmp(seq, "8;5~"))
            return K_DOC_END;
        if (!strcmp(seq, "1;2D") || !strcmp(seq, "2D") || !strcmp(seq, ";2D"))
            return K_SL;
        if (!strcmp(seq, "1;2C") || !strcmp(seq, "2C") || !strcmp(seq, ";2C"))
            return K_SR;
        if (!strcmp(seq, "1;2A") || !strcmp(seq, "2A") || !strcmp(seq, ";2A"))
            return K_SU;
        if (!strcmp(seq, "1;2B") || !strcmp(seq, "2B") || !strcmp(seq, ";2B"))
            return K_SD;
        if (!strcmp(seq, "1;5A") || !strcmp(seq, "5A"))
            return K_PARAPREV;
        if (!strcmp(seq, "1;5B") || !strcmp(seq, "5B"))
            return K_PARANEXT;
        if (!strcmp(seq, "1;5D") || !strcmp(seq, "5D"))
            return K_WORDL;
        if (!strcmp(seq, "1;5C") || !strcmp(seq, "5C"))
            return K_WORDR;
        return K_ESC;
    }
    if (byte < 128)
        return byte;
    {
        char s[4];
        size_t n = 1, i = 0, need = byte < 0xe0 ? 2 : byte < 0xf0 ? 3 : 4;
        s[0] = (char) byte;
        while (n < need) {
            int next_byte = key_tail_byte(100);
            if (next_byte < 0)
                break;
            s[n++] = (char) next_byte;
        }
        return (int) utfget(s, n, &i);
    }
}

/* =====================================================================
 * Terminal layout and screen rendering
 * ===================================================================== */

/* Compare two positions in document order. */
static int poscmp(Pos left, Pos right)
{
    return left.b < right.b ? -1 : left.b > right.b ? 1 : left.p < right.p ? -1 : left.p > right.p ? 1 : 0;
}

/* Return the terminal column width of a code point. */
static int widthch(Editor *editor, uint32_t codepoint, int col)
{
    int w;
    if (codepoint == '\t')
        return 8 - col % 8;
    if (codepoint == '\n')
        return 0;
    if (codepoint < 32 || codepoint == 127)
        return 1;
    if (editor->ascii || codepoint < 127)
        return 1;
    w = wcwidth((wchar_t) codepoint);
    return w < 0 ? 1 : w;
}

/* Discard the cached screen rows. */
static void screenfree(Editor *editor)
{
    int i;
    for (i = 0; i < editor->screenrows; i++)
        free(editor->screen[i]);
    free(editor->screen);
    editor->screen = NULL;
    editor->screenrows = 0;
    editor->reuse_rows = 0;
}

static int outline_heading(const Block *b);
static size_t outline_end(Doc *d, size_t at);
static void outline_jump(Editor *e, size_t at);

/* Stop the activity indicator before the editor writes another screen. */
static void activity_done(Editor *editor)
{
    busy_end();
    if (editor->screen && editor->screenrows > 0) {
        free(editor->screen[editor->screenrows - 1]);
        editor->screen[editor->screenrows - 1] = NULL;
    }
}

/* Folding belongs exclusively to the editor view, never to Block.hidden. */
static void unfold_all(Editor *editor)
{
    if (!editor->fold_count)
        return;
    free(editor->folds);
    editor->folds = NULL;
    editor->fold_count = 0;
    editor->layout_dirty = 1;
}

/* Reveal a target reached by a logical jump (find, heading, reference,
 * document end or horizontal motion). Selections always show all text. */
static void reveal_target(Editor *editor)
{
    size_t i;
    if (!editor->fold_count)
        return;
    if (editor->selecting) {
        unfold_all(editor);
        return;
    }
    for (i = 0; i < editor->pos.b; i++)
        if (editor->folds[i] && editor->pos.b < outline_end(editor->d, i)) {
            editor->folds[i] = 0;
            editor->fold_count--;
            editor->layout_dirty = 1;
        }
    if (!editor->fold_count) {
        free(editor->folds);
        editor->folds = NULL;
    }
}

/* Read terminal dimensions and update layout geometry. */
static void dimensions(Editor *editor)
{
    struct winsize w;
    int r = 25, c = 80;
    if (ioctl(1, TIOCGWINSZ, &w) == 0) {
        if (w.ws_row)
            r = w.ws_row;
        if (w.ws_col)
            c = w.ws_col;
    }
    if (r < 8)
        r = 8;
    if (c < 24)
        c = 24;
    if (r != editor->rows || c != editor->cols || !editor->screen) {
        screenfree(editor);
        editor->layout_dirty = 1;
        editor->rows = r;
        editor->cols = c;
        editor->screenrows = r;
        editor->screen = xmalloc(r * sizeof *editor->screen);
        memset(editor->screen, 0, r * sizeof *editor->screen);
        editor->pane_width = editor->pane_requested && c >= 76 ? (c >= 110 ? 30 : 24) : 0;
        c -= editor->pane_width;
        if (editor->text_view) {
            /* Leave the last column for the insertion cursor at the end
             * of a full line. No page margins or artificial width limit. */
            editor->margin = 0;
            editor->width = c - 1;
        } else {
            editor->margin = c > 86 ? (c - 78) / 2 : 2;
            editor->width = c - 2 * editor->margin;
            if (editor->width > 78)
                editor->width = 78;
        }
    }
}

/* Append a visual line to the layout cache. */
static void lineadd(Editor *editor, Line line)
{
    if (editor->nl == editor->cl) {
        editor->cl = editor->cl ? editor->cl * 2 : 128;
        editor->lines = xrealloc(editor->lines, editor->cl * sizeof *editor->lines);
    }
    editor->lines[editor->nl++] = line;
}

/* Measure the terminal width of a glyph range. */
static int linewid(Editor *editor, Block *block, size_t a, size_t z)
{
    int w = 0;
    for (; a < z; a++)
        w += widthch(editor, block->g[a].ch, w);
    return w;
}

/* Construct the visible prefix for a structural block. */
static int block_prefix(Block *block, char *out, size_t cap)
{
    size_t n = 0;
    int i, level;
    char tmp[32];
    *out = 0;
    if (cap < 2)
        return 0;
    if (block->table != NO_NODE) {
        snprintf(out, cap, "[%d,%d%s] ", block->table_row, block->table_col, (block->table_rrepeat > 1 ||
                block->table_crepeat > 1) ? "*" : (block->table_rspan > 1
                || block->table_cspan > 1) ? "+" : "");
        n = strlen(out);
    }
    if (block->outline_label && n < cap - 1) {
        strncat(out, block->outline_label, cap - n - 1);
        n = strlen(out);
        if (n < cap - 1) { out[n++] = ' '; out[n] = 0; }
    }
    if (block->list != NO_NODE && n < cap - 1) {
        level = block->list_level > 4 ? 4 : block->list_level;
        if (block->list_first) {
            if (block->list_ordered)
                snprintf(tmp, sizeof tmp, "%d. ", block->list_number);
            else
                strcpy(tmp, "* ");
        } else
            strcpy(tmp, "  ");
        for (i = 0; i < level * 2 && n < cap - 1; i++)
            out[n++] = ' ';
        out[n] = 0;
        strncat(out, tmp, cap - n - 1);
        n = strlen(out);
    }
    return (int) n;
}

/* Measure the prefix used for a block in the terminal. */
static int prefix_width(Editor *editor, Block *block)
{
    char p[64];
    size_t cap = (size_t) editor->width;
    if (block->outline_label && cap > 10)
        cap -= 8;
    if (cap > sizeof p)
        cap = sizeof p;
    return block_prefix(block, p, cap);
}

/* A standalone atomic frame occupies one navigable line plus decoration
 * rows. Mixed-content paragraphs retain the compact inline placeholder. */
static int layout_object(Editor *editor, size_t bi, int room)
{
    Doc *doc = editor->d;
    Block *b = &doc->b[bi];
    XmlTree *tree = doc->tree;
    size_t i, node;
    unsigned atom;
    double wpt, hpt, scale = 1;
    int w, h, row, maxh;
    if (!editor->cfg.expand_objects || editor->reveal || !tree || !b->n ||
        room < 16 || b->list != NO_NODE || b->table != NO_NODE ||
        !(atom = path_atom(doc, b->g[0].path)) ||
        doc->paths[atom].atom != ATOM_OBJECT)
        return 0;
    for (i = 1; i < b->n; i++)
        if (path_atom(doc, b->g[i].path) != atom)
            return 0;
    /* Only the seven-glyph [Image] or [Frame] atomic projection. */
    if (b->n != 7 || b->g[0].ch != '[' || b->g[6].ch != ']')
        return 0;
    node = doc_atom_node(doc, b, atom);
    if (!tree_is(tree, node, NS_DRAW "|frame") &&
        !tree_is(tree, node, NS_DRAW "|image"))
        return 0;
    wpt = picture_length(xml_attr(&tree->n[node], NS_SVG "|width"));
    hpt = picture_length(xml_attr(&tree->n[node], NS_SVG "|height"));
    /* Approximate 6pt by 12pt terminal cells with bounded aspect scaling.
     * Leave enough room for two label rows even for tiny objects. */
    if (b->ro && !editor->margin)
        room--;
    maxh = editor->rows - 4;
    if (maxh > 20)
        maxh = 20;
    if (maxh < 4)
        return 0;
    if (wpt && hpt) {
        if (wpt / 6 > room)
            scale = room * 6 / wpt;
        if (hpt / 12 * scale > maxh)
            scale = maxh * 12 / hpt;
        w = (int)(wpt / 6 * scale + .5);
        h = (int)(hpt / 12 * scale + .5);
    } else {
        w = 24;
        h = 4;
    }
    if (w < 16)
        w = 16;
    if (w > room)
        w = room;
    if (h < 4)
        h = 4;
    if (h > maxh)
        h = maxh;
    for (row = 0; row < h; row++)
        lineadd(editor, (Line){bi, 0, b->n, b->n, w, row ? 7 : 0, node, row, h});
    return 1;
}

/* Wrap one projected block. Structural gaps are owned by layout(). */
static void layout_one(Editor *editor, size_t bi)
{
    Block *block = &editor->d->b[bi];
    size_t p = 0;
    int room = editor->width - prefix_width(editor, block);
    Resolved resolved = style_resolve(editor->d, block, 0, P_BREAK);
    if (resolved.value && (!strcmp(resolved.value,"page") || !strcmp(resolved.value,"column")))
        lineadd(editor,(Line){bi,0,0,0,0,5,!strcmp(resolved.value,"column"),0,0});
    if (editor->reveal)
        lineadd(editor, (Line){bi, 0, 0, 0, 0, 2, 0, 0, 0});
    if (layout_object(editor, bi, room))
        return;
    if (block->ro && !(block->heading || !strcmp(block->label, "p")))
        lineadd(editor, (Line){bi, 0, 0, 0, 0, 0, 0, 0, 0});
    else {
        int pending = 1;
        while (pending) {
            size_t i = p, last = p, z, next;
            int w = 0, lastw = 0, hard = 0, transition = 0;
            pending = 0;
            if (editor->reveal && p < block->n && ((!p && block->g[p].path) || (p &&
                        block->g[p].path != block->g[p - 1].path)))
                lineadd(editor, (Line){bi, p, p, p, 0, 3, 0, 0, 0});
            for (; i < block->n; i++) {
                uint32_t c = block->g[i].ch;
                int cw = widthch(editor, c, w);
                if (editor->reveal && i > p && block->g[i].path != block->g[p].path) {
                    transition = 1;
                    break;
                }
                if (c == '\n') {
                    hard = 1;
                    break;
                }
                if (w + cw > room && i > p)
                    break;
                w += cw;
                if (c == ' ' || c == '\t') {
                    last = i + 1;
                    lastw = w;
                }
            }
            z = i;
            next = i;
            if (hard) {
                next = i + 1;
                pending = 1;
            } else if (i < block->n) {
                if (!transition && last > p) {
                    z = last;
                    next = last;
                    w = lastw;
                }
                pending = 1;
            }
            lineadd(editor, (Line){bi, p, z, next, w, 0, 0, 0, 0});
            p = next;
        }
    }
    if (editor->reveal)
        lineadd(editor, (Line){bi, block->n, block->n, block->n, 0, 4, 0, 0, 0});
}

/* Rebuild the terminal layout from the current document projection. */
static void layout(Editor *editor)
{
    size_t bi, prev = NO_NODE;
    editor->nl = 0;
    outline_refresh(editor->d);
    for (bi = 0; bi < editor->d->n; bi++) {
        Block *block = &editor->d->b[bi];
        if (block->hidden || block->invisible)
            continue;
        /* Explicit empty paragraphs already supply a line of spacing.
         * Lists are contiguous; only add a synthetic gap between nonempty
         * blocks outside the same list. Metadata never occupies a row. */
        if (!editor->reveal && !editor->d->plain && prev != NO_NODE) {
            Block *a = &editor->d->b[prev];
            if ((a->n || a->ro) && (block->n || block->ro) &&
                (a->list == NO_NODE || a->list != block->list))
                lineadd(editor, (Line){prev, a->n, a->n, a->n, 0, 1, 0, 0, 0});
        }
        prev = bi;
        layout_one(editor, bi);
        if (editor->fold_count && editor->folds[bi]) {
            size_t end = outline_end(editor->d, bi);
            lineadd(editor, (Line){bi, block->n, block->n, block->n, 0, 6, 0, 0, 0});
            bi = end - 1;
        }
    }
}

/* Visual lines, including synthetic entries, are ordered by block index. */
static size_t first_block_line(Editor *editor, size_t block)
{
    size_t lo = 0, hi = editor->nl;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (editor->lines[mid].b < block)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* Rewrap just the edited block if neither the structure nor its empty/
 * nonempty status changed. Use a reusable scratch line buffer and shift
 * the untouched tail once. A resize or structural edit uses full layout. */
static void layout_edit(Editor *editor, Rewrap *edit)
{
    size_t a = 0, z, n, cap = editor->cl, count = editor->nl, bi = editor->dirty_block;
    Line *old = editor->lines;
    if (editor->fast_redraw)
        a = first_block_line(editor, bi);
    else
        while (a < count && old[a].b < bi)
            a++;
    if (a == count || old[a].b != bi) {
        layout(editor);
        return;
    }
    z = a;
    while (z < count && old[z].b == bi && old[z].blank != 1)
        z++;
    if (z == a) {
        layout(editor);
        return;
    }
    editor->lines = editor->scratch;
    editor->cl = editor->scratch_cap;
    editor->nl = 0;
    layout_one(editor, bi);
    n = editor->nl;
    editor->scratch = editor->lines;
    editor->scratch_cap = editor->cl;
    editor->lines = old;
    editor->cl = cap;
    editor->nl = count - (z - a) + n;
    edit->start = a;
    edit->old_end = z;
    edit->new_end = a + n;
    edit->valid = 1;
    if (editor->nl > editor->cl) {
        editor->cl = editor->nl + 64;
        editor->lines = xrealloc(editor->lines, editor->cl * sizeof *editor->lines);
    }
    memmove(editor->lines + a + n, editor->lines + z, (count - z)*sizeof *editor->lines);
    memcpy(editor->lines + a, editor->scratch, n * sizeof *editor->lines);
    if (a + n < editor->nl && editor->lines[a + n].b == bi && editor->lines[a + n].blank == 1) {
        Line *gap = &editor->lines[a + n];
        gap->a = gap->z = gap->next = editor->d->b[bi].n;
    }
}

/* Locate the visual line containing the document cursor. */
static size_t cursorline(Editor *editor)
{
    size_t i = 0, last = 0;
    if (editor->fast_redraw) {
        /* Layout and incremental rewrapping keep lines in block order.
         * Find the first line of the cursor's block, including any
         * synthetic gap, page break or Reveal Codes entry. */
        i = first_block_line(editor, editor->pos.b);
    }
    for (; i < editor->nl; i++) {
        Line *line = &editor->lines[i];
        if (editor->fast_redraw && line->b > editor->pos.b)
            break;
        if (line->blank || line->b != editor->pos.b)
            continue;
        last = i;
        if (editor->pos.p < line->next || editor->pos.p == line->a)
            return i;
    }
    return last;
}

/* Calculate the visual indentation of a line. */
static int indent(Editor *editor, Line *line)
{
    Block *block = &editor->d->b[line->b];
    int a, p = prefix_width(editor, block);
    if (p)
        return p;
    a = block_align(editor->d, block);
    if (a == 1)
        return (editor->width - line->width) / 2;
    if (a == 2)
        return editor->width - line->width;
    return 0;
}

/* The protected-block marker normally fits in the page margin. In
 * full-width mode it occupies an extra column before the text. */
static int text_origin(Editor *editor, Line *line)
{
    return indent(editor, line) + (!editor->margin && editor->d->b[line->b].ro && !line->a);
}

/* Translate a document position into a terminal column. */
static int col_for(Editor *editor, Line *line, size_t p)
{
    if (p > line->z)
        p = line->z;
    if (line->object_height)
        return indent(editor, line) + (p >= line->z ? line->width - 1 : 0);
    return text_origin(editor, line) + linewid(editor, &editor->d->b[line->b], line->a, p);
}

/* Test whether a document position lies within the marked range. */
static int isselected(Editor *editor, size_t b, size_t p)
{
    Pos position = editor->mark, z = editor->pos, t = {b, p};
    if (!editor->selecting)
        return 0;
    if (poscmp(position, z) > 0) {
        Pos x = position;
        position = z;
        z = x;
    }
    return poscmp(t, position) >= 0 && poscmp(t, z) < 0;
}

/* Append padding to a terminal output buffer. */
static void pad(Buf *buffer, int n)
{
    while (n-- > 0)
        str(buffer, " ");
}

/* Append displayable text clipped to the available terminal columns. */
static void safe_text(Editor *editor, Buf *buffer, const char *s, int max)
{
    size_t i = 0, n = strlen(s);
    int w = 0;
    while (i < n) {
        uint32_t c = utfget(s, n, &i);
        int k = widthch(editor, c, w);
        if (w + k > max)
            break;
        if (c < 32 || c == 127)
            str(buffer, "?");
        else if (editor->ascii && c > 127)
            str(buffer, "?");
        else
            utfput(buffer, c);
        w += k;
    }
}

/* Select a colour role from the current terminal theme. */
static void color(Editor *editor, Buf *buffer, int role)
{
    str(buffer, themes[editor->cfg.theme].sgr[role]);
}

/* DEC Special Graphics uses G0, restored at the end of every run.
 * The alternate characters are terminal decoration, never document data. */
static int border_mode(Editor *editor)
{
    return appearance_mode(editor->cfg.borders, !editor->ascii);
}

/* Emit a border glyph in the selected drawing convention. */
static void line_art(Editor *editor, Buf *buffer, char ch, int n)
{
    appearance_art(buffer, border_mode(editor), ch, n);
}

/* Draw a horizontal dialog border. */
static void box_rule(Editor *editor, Buf *buffer, int x, int y, int w, char left, char right, const char *label)
{
    int n = label ? (int) strlen(label) : 0;
    if (n > w - 4)
        n = w - 4;
    fmt(buffer, "\033[%d;%dH", y, x);
    line_art(editor, buffer, left, 1);
    if (n > 0) {
        line_art(editor, buffer, 'q', 1);
        add(buffer, label, (size_t) n);
        line_art(editor, buffer, 'q', w - 3 - n);
    } else
        line_art(editor, buffer, 'q', w - 2);
    line_art(editor, buffer, right, 1);
}

/* Draw the title of a modal dialog. */
static void modal_title(Editor *editor, Buf *buffer, const char *title)
{
    color(editor, buffer, C_NORMAL);
    str(buffer, "\033[2J\033[H");
    color(editor, buffer, C_BAR);
    str(buffer, "\033[2K ");
    safe_text(editor, buffer, title, editor->cols - 2);
    color(editor, buffer, C_NORMAL);
    str(buffer, "\033[?25l");
}

/* Emit terminal attributes for character formatting. */
static void sgr(Editor *editor, Buf *buffer, unsigned bits, int selected, int ro)
{
    color(editor, buffer, selected ? C_SELECT : ro ? C_DIM : C_NORMAL);
    if (bits & BOLD)
        str(buffer, "\033[1m");
    if (bits & ITALIC)
        str(buffer, "\033[3m");
    if (bits & UNDER)
        str(buffer, "\033[4m");
    if (bits & STRIKE)
        str(buffer, "\033[9m");
}

/* Cache resolved formatting for this frame only. Document mutations can
 * change style names or inheritance, so never retain these pointers across
 * renders. A bounded cache is sufficient for typical visible text. */
static unsigned paint_bits(Editor *editor, Block *block, unsigned path)
{
    unsigned i, bits;
    for (i = 0; i < editor->paint_count; i++)
        if (editor->paint_styles[i].path == path && !strcmp(editor->paint_styles[i].style, block->style))
            return editor->paint_styles[i].bits;
    bits = glyph_bits(editor->d, block, path);
    if (editor->paint_count < 64) {
        i = editor->paint_count++;
        editor->paint_styles[i].style = block->style;
        editor->paint_styles[i].path = path;
        editor->paint_styles[i].bits = bits;
    }
    return bits;
}

/* Clip a label by terminal cells, preserving UTF-8 boundaries. */
static void object_label(Editor *editor, Buf *out, const char *label, int room)
{
    size_t i = 0, n = strlen(label);
    int w = 0, k;
    while (i < n) {
        uint32_t c = utfget(label, n, &i);
        k = widthch(editor, c, w);
        if (w + k > room)
            break;
        w += k;
    }
    pad(out, (room - w) / 2);
    safe_text(editor, out, label, room);
    pad(out, room - w - (room - w) / 2);
}

static void paint_object(Editor *editor, Buf *out, Line *line)
{
    XmlTree *tree = editor->d->tree;
    XmlNode *frame = &tree->n[line->object_node];
    const char *name = xml_attr(frame, NS_DRAW "|name"), *href = NULL;
    const char *kind = "Frame";
    size_t i;
    int row = line->object_row, h = line->object_height, w = line->width;
    int selected = 0;
    char size[64];
    double wp = picture_length(xml_attr(frame, NS_SVG "|width"));
    double hp = picture_length(xml_attr(frame, NS_SVG "|height"));
    if (tree_is(tree, line->object_node, NS_DRAW "|image")) {
        kind = "Image";
        href = xml_attr(frame, NS_XLINK "|href");
    }
    for (i = frame->first; i != NO_NODE; i = tree->n[i].next) {
        if (tree_is(tree, i, NS_DRAW "|image")) {
            kind = "Image";
            href = xml_attr(&tree->n[i], NS_XLINK "|href");
            break;
        }
        if (tree_is(tree, i, NS_DRAW "|text-box"))
            kind = "Text frame";
    }
    if (href && *href) {
        const char *base = strrchr(href, '/');
        name = base && base[1] ? base + 1 : href;
    }
    if (!name || !*name)
        name = kind;
    if (wp && hp)
        snprintf(size, sizeof size, "%.3g x %.3g in", wp / 72, hp / 72);
    else
        snprintf(size, sizeof size, "%s: size unknown", kind);
    for (i = 0; i < editor->d->b[line->b].n; i++)
        if (isselected(editor, line->b, i))
            selected = 1;
    pad(out, editor->margin + indent(editor, line));
    color(editor, out, selected ? C_SELECT : C_DIM);
    if (!row || row == h - 1) {
        line_art(editor, out, row ? 'm' : 'l', 1);
        line_art(editor, out, 'q', w - 2);
        line_art(editor, out, row ? 'j' : 'k', 1);
    } else {
        line_art(editor, out, 'x', 1);
        if (row == (h - 2) / 2)
            object_label(editor, out, name, w - 2);
        else if (row == (h - 2) / 2 + 1)
            object_label(editor, out, size, w - 2);
        else
            pad(out, w - 2);
        line_art(editor, out, 'x', 1);
    }
    color(editor, out, C_NORMAL);
}

/* Render one visual line, including selection and formatting indicators. */
static void paint_line(Editor *editor, Buf *buffer, Line *line)
{
    Block *blk = &editor->d->b[line->b];
    size_t j;
    unsigned bits = 999, prevpath = (unsigned) - 1, nb = 0;
    int select = -1, w = 0, ro = blk->ro, oldro = -1;
    if (line->object_height) {
        paint_object(editor, buffer, line);
        return;
    }
    if (line->blank) {
        if (line->blank == 6) {
            pad(buffer, editor->margin);
            color(editor, buffer, C_ACCENT);
            safe_text(editor, buffer, "[+] Section folded", editor->width);
            color(editor, buffer, C_NORMAL);
            return;
        }
        if (line->blank == 5) {
            pad(buffer, editor->margin);
            color(editor, buffer, C_ACCENT);
            safe_text(editor, buffer, line->object_node?"--- Column break ---":"--- Page break ---", editor->width);
            color(editor, buffer, C_NORMAL);
            return;
        }
        if (line->blank >= 2) {
            Buf code = {0};
            unsigned path = line->blank == 3 && line->a < blk->n ? blk->g[line->a].path : 0;
            if (line->blank == 4)
                fmt(&code, "[end %s]", blk->label);
            else {
                str(&code, "[");
                if (line->blank == 3 && !path)
                    str(&code, "end span / paragraph style");
                else if (ro && !(blk->heading || !strcmp(blk->label, "p")))
                    fmt(&code, "%s | preserved structure", blk->label);
                else {
                    if (line->blank == 2 && blk->list != NO_NODE)
                        fmt(&code, "list level %d item %d | ", blk->list_level, blk->list_number);
                    if (line->blank == 2 && blk->table != NO_NODE)
                        fmt(&code, "cell %d,%d%s%s | ", blk->table_row, blk->table_col, (blk->table_rspan > 1 ||
                                blk->table_cspan > 1) ? " merged" : "",
                            (blk->table_rrepeat > 1 || blk->table_crepeat > 1) ? " repeated" : "");
                    if(line->blank==2 && editor->d->tree && blk->node!=NO_NODE) {
                        size_t sec=tree_ancestor(editor->d->tree,blk->node,NS_TXT "|section");
                        if(sec!=NO_NODE) {
                            SectionColumns cols;
                            const char *name=xml_attr(&editor->d->tree->n[sec],NS_TXT "|name");
                            int state=columns_read(editor->d->tree,NULL,sec,&cols);
                            fmt(&code,"Section %s | ",name?name:"?");
                            if(state>0) fmt(&code,"%d columns, gap %s | ",cols.count,cols.gap);
                        }
                    }
                    if (line->blank==2 && blk->outline_label)
                        fmt(&code,"Outline %d: %s | ",blk->heading,blk->outline_label);
                    if (path) {
                        unsigned atom=path_atom(editor->d,path);
                        if(atom && (editor->d->paths[atom].atom==ATOM_BOOKMARK ||
                            editor->d->paths[atom].atom==ATOM_FIELD || editor->d->paths[atom].atom==ATOM_SEQUENCE)) {
                            size_t node=doc_atom_node(editor->d,blk,atom);
                            if(node!=NO_NODE) {
                                XmlNode *n=&editor->d->tree->n[node];
                                const char *name=xml_attr(n,NS_TXT "|name");
                                if(!name) name=xml_attr(n,NS_TXT "|ref-name");
                                fmt(&code,"%s%s%s | ",strrchr(n->name,'|')+1,name?": ":"",name?name:"");
                                if(editor->d->paths[atom].atom==ATOM_SEQUENCE) {
                                    const char *formula=xml_attr(n,NS_TXT "|formula");
                                    if(formula) fmt(&code,"%s | ",formula);
                                }
                            }
                        }
                    }
                    style_summary(editor->d, blk, path, &code, 1);
                }
                str(&code, "]");
            }
            pad(buffer, editor->margin);
            color(editor, buffer, C_ACCENT);
            safe_text(editor, buffer, code.s, editor->width);
            color(editor, buffer, C_NORMAL);
            free(code.s);
        }
        return;
    }
    if (ro && !(blk->heading || !strcmp(blk->label, "p"))) {
        pad(buffer, editor->margin);
        color(editor, buffer, C_DIM);
        if (blk->table != NO_NODE) {
            char pre[64];
            block_prefix(blk, pre, sizeof pre);
            safe_text(editor, buffer, pre, editor->width / 2);
        }
        str(buffer, "[");
        safe_text(editor, buffer, blk->label, editor->width - 20);
        str(buffer, " - preserved object]");
        color(editor, buffer, C_NORMAL);
        return;
    }
    if (ro && line->a == 0) {
        color(editor, buffer, C_DIM);
        str(buffer, "!");
        color(editor, buffer, C_NORMAL);
    }
    {
        char pre[64];
        size_t cap = (size_t) editor->width;
        int pw;
        if (blk->outline_label && cap > 10) cap -= 8;
        pw = block_prefix(blk, pre, cap < sizeof pre ? cap : sizeof pre);
        pad(buffer, editor->margin - (ro && line->a == 0));
        if (pw) {
            if (!line->a) {
                color(editor, buffer, C_ACCENT);
                str(buffer, pre);
                color(editor, buffer, C_NORMAL);
            } else
                pad(buffer, pw);
        } else
            pad(buffer, indent(editor, line));
    }
    for (j = line->a; j < line->z; j++) {
        Glyph glyph = blk->g[j];
        int ns = isselected(editor, line->b, j), cw = widthch(editor, glyph.ch, w);
        if (glyph.path != prevpath) {
            nb = paint_bits(editor, blk, glyph.path);
            prevpath = glyph.path;
        }
        {
            int dim = ro && (!blk->inline_edit || path_atom(editor->d, glyph.path));
            if (nb != bits || ns != select || dim != oldro) {
                sgr(editor, buffer, nb, ns, dim);
                bits = nb;
                select = ns;
                oldro = dim;
            }
        }
        if (glyph.ch == '\t') {
            if (editor->reveal) {
                str(buffer, ">");
                pad(buffer, cw - 1);
            } else
                pad(buffer, cw);
        } else if (glyph.ch < 32 || glyph.ch == 127 || (editor->ascii && glyph.ch > 127))
            str(buffer, "?");
        else
            utfput(buffer, glyph.ch);
        w += cw;
    }
    if (editor->reveal && line->next > line->z && w + 4 <= editor->width) {
        color(editor, buffer, C_ACCENT);
        str(buffer, "<BR>");
    }
    color(editor, buffer, C_NORMAL);
}

/* Return the inline formatting path at the cursor. */
static unsigned curpath(Editor *editor)
{
    Block *block = &editor->d->b[editor->pos.b];
    if (editor->typing)
        return editor->path;
    if (editor->pos.p)
        return block->g[editor->pos.p - 1].path;
    if (block->n)
        return block->g[0].path;
    return block->empty_path;
}

/* Write a complete terminal output buffer. */
static void outall(const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(1, s, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            break;
        s += w;
        n -= (size_t) w;
    }
}

/* Emit a screen row only when its cached contents differ. The contents
 * may come either from a freshly painted buffer or a different screen row. */
static void row_text(Editor *editor, Buf *out, int y, const char *s)
{
    if (!editor->screen[y] || strcmp(editor->screen[y], s)) {
        fmt(out, "\033[%d;1H", y + 1);
        color(editor, out, C_NORMAL);
        str(out, "\033[2K");
        str(out, s);
        color(editor, out, C_NORMAL);
        free(editor->screen[y]);
        editor->screen[y] = xs(s);
    }
}

static void row(Editor *editor, Buf *out, int y, Buf *buffer)
{
    row_text(editor, out, y, buffer->s ? buffer->s : "");
    free(buffer->s);
    memset(buffer, 0, sizeof *buffer);
}

/* Render a menu label with its mnemonic indicated. */
static void mnemonic(Editor *editor, Buf *buffer, const char *label, char hot, int role, int max)
{
    int i, done = 0;
    for (i = 0; label[i] && i < max; i++) {
        if (!done && tolower((unsigned char) label[i]) == hot) {
            str(buffer, "\033[4m");
            add(buffer, label + i, 1);
            color(editor, buffer, role);
            done = 1;
        } else
            add(buffer, label + i, 1);
    }
}

/* Draw the main menu bar and remember menu hit regions. */
static void menu_bar(Editor *editor, Buf *buffer)
{
    int m, x = 1, w;
    for (m = 0; m < M_COUNT; m++)
        editor->mx[m] = editor->me[m] = 0;
    if (editor->menu >= 0) {
        if (editor->menu < editor->menu_first)
            editor->menu_first = editor->menu;
        while (editor->menu_first < editor->menu) {
            int need = 0;
            for (m = editor->menu_first; m <= editor->menu; m++)
                need += (int) strlen(menu_names[m]) + 2;
            if (need <= editor->cols)
                break;
            editor->menu_first++;
        }
    } else
        editor->menu_first = 0;
    color(editor, buffer, C_BAR);
    str(buffer, "\033[2K");
    for (m = editor->menu_first; m < M_COUNT; m++) {
        int role = m == editor->menu ? C_MENU_SEL : C_BAR, hot = 0, j;
        for (j = 0; j < 12 && editor->cfg.key[A_MENU_FILE + m][j] >= 0; j++) {
            int k = editor->cfg.key[A_MENU_FILE + m][j];
            if (k >= ALT('a') && k <= ALT('z')) {
                const char *p = menu_names[m];
                while (*p && tolower((unsigned char)*p) != k - ALT(0))
                    p++;
                if (*p) {
                    hot = k - ALT(0);
                    break;
                }
            }
        }
        w = (int) strlen(menu_names[m]) + 2;
        if (x + w - 1 > editor->cols)
            break;
        editor->mx[m] = x;
        editor->me[m] = x + w - 1;
        color(editor, buffer, role);
        str(buffer, " ");
        mnemonic(editor, buffer, menu_names[m], hot, role, w - 2);
        str(buffer, " ");
        x += w;
    }
    color(editor, buffer, C_BAR);
}

/* Build only a lightweight heading index; the pane does not own document
 * content. Keep the heading nearest the caret within its viewport. */
static void pane_prepare(Editor *editor)
{
    size_t i, active = 0, visible = (size_t)(editor->rows - 5);
    editor->pane_count = 0;
    if (!editor->pane_width)
        return;
    for (i = 0; i < editor->d->n; i++)
        if (outline_heading(&editor->d->b[i])) {
            if (editor->pane_count == editor->pane_cap) {
                editor->pane_cap = editor->pane_cap ? editor->pane_cap * 2 : 32;
                editor->pane_headings = xrealloc(editor->pane_headings,
                    editor->pane_cap * sizeof *editor->pane_headings);
            }
            if (i <= editor->pos.b)
                active = editor->pane_count;
            editor->pane_headings[editor->pane_count++] = i;
            if (editor->fold_count && editor->folds[i])
                i = outline_end(editor->d, i) - 1;
        }
    if (active < editor->pane_top)
        editor->pane_top = active;
    if (active >= editor->pane_top + visible)
        editor->pane_top = active - visible + 1;
    if (editor->pane_top + visible > editor->pane_count)
        editor->pane_top = editor->pane_count > visible ? editor->pane_count - visible : 0;
}

/* Draw one outline-pane row. */
static void pane_line(Editor *editor, Buf *out, int y)
{
    int width = editor->pane_width - 1;
    if (!y) {
        color(editor, out, C_BAR);
        safe_text(editor, out, " Outline", width);
    } else if (editor->pane_top + (size_t) y - 1 < editor->pane_count) {
        size_t idx = editor->pane_top + (size_t) y - 1, at = editor->pane_headings[idx], j;
        Block *block = &editor->d->b[at];
        Buf title = {0};
        int indent = (block->heading - 1)*2;
        int active = at <= editor->pos.b && (idx + 1 == editor->pane_count ||
            editor->pane_headings[idx + 1] > editor->pos.b);
        if (indent > width / 3)
            indent = width / 3;
        color(editor, out, active ? C_SELECT : C_NORMAL);
        pad(out, indent);
        fmt(out, "%c H%d ", editor->fold_count && editor->folds[at] ? '+' : ' ', block->heading);
        if (block->outline_label)
            fmt(&title,"%s ",block->outline_label);
        for (j = 0; j < block->n && j < (size_t) width * 4; j++)
            utfput(&title, block->g[j].ch == '\n' || block->g[j].ch == '\t' ? ' ' : block->g[j].ch);
        safe_text(editor, out, title.s ? title.s : "", width - indent - 6);
        free(title.s);
    } else if (y == 1 && !editor->pane_count) {
        color(editor, out, C_DIM);
        safe_text(editor, out, " (No headings)", width);
    }
    color(editor, out, C_DIM);
    fmt(out, "\033[%d;%dH", y + 3, editor->pane_width);
    line_art(editor, out, 'x', 1);
    color(editor, out, C_NORMAL);
}

/* Map a current visual line to its former physical screen row. Only
 * untouched layout lines qualify. The old synthetic gap following a
 * rewrapped paragraph may have new glyph offsets, but it is still blank. */
static int previous_row(size_t k, size_t oldtop, int height, const Rewrap *edit)
{
    if (edit->valid) {
        if (k >= edit->start && k < edit->new_end)
            return -1;
        if (k >= edit->new_end)
            k = edit->old_end + (k - edit->new_end);
    }
    return k >= oldtop && k - oldtop < (size_t)height ? (int)(k - oldtop) : -1;
}

static void body_row(Editor *editor, Buf *out, Buf *buffer, int y)
{
    size_t k = editor->top + (size_t)y;
    if (editor->pane_width)
        pane_line(editor, buffer, y);
    if (k < editor->nl)
        paint_line(editor, buffer, &editor->lines[k]);
    row(editor, out, y + 2, buffer);
}

/* Compose the current editor screen and update changed terminal rows. */
static void render(Editor *editor)
{
    size_t cl, oldtop = editor->top;
    int height, y, col, reuse, src;
    Rewrap edit = {0};
    Buf out = {0}, buffer = {0};
    Block *blk;
    unsigned bits;
    dimensions(editor);
    reveal_target(editor);
    pane_prepare(editor);
    /* Direct unselected navigation or ordinary local edits qualify.
     * Full re-layout, resize, theme change, selection or a dialog repaint
     * normally. The outline pane contains position-dependent rows. */
    reuse = editor->reuse_rows && editor->layout_dirty != 1 && editor->nl &&
        !editor->selecting && !editor->pane_width && editor->menu < 0;
    editor->reuse_rows = 0;
    editor->paint_count = 0;
    if (editor->layout_dirty || !editor->nl) {
        if (editor->layout_dirty == 2 && editor->nl)
            layout_edit(editor, &edit);
        else
            layout(editor);
        if (!edit.valid)
            reuse = 0;
        editor->layout_dirty = 0;
    }
    cl = cursorline(editor);
    height = editor->rows - 4;
    if (cl < editor->top)
        editor->top = cl;
    else if (cl >= editor->top + (size_t) height)
        editor->top = cl - height + 1;
    if (editor->lines[cl].object_height &&
        cl + (size_t) editor->lines[cl].object_height > editor->top + (size_t) height)
        editor->top = cl + editor->lines[cl].object_height - height;
    str(&out, "\033[?25l");
    color(editor, &buffer, C_BAR);
    str(&buffer, "\033[2K ");
    color(editor, &buffer, C_APP_NAME);
    str(&buffer, "Oddtext 0.9.9pl9");
    color(editor, &buffer, C_BAR);
    str(&buffer, " ");
    str(&buffer, editor->d->plain ? (doc_text_loss(editor->d) ? "[TXT+fmt] " : "[TXT] ") : "[ODT] ");
    if (editor->d->file) {
        const char *s = strrchr(editor->d->file, '/');
        safe_text(editor, &buffer, s ? s + 1 : editor->d->file, editor->cols - 35);
    } else
        str(&buffer, "Untitled");
    if (editor->rev != editor->saved)
        str(&buffer, " *");
    row(editor, &out, 0, &buffer);
    menu_bar(editor, &buffer);
    row(editor, &out, 1, &buffer);
    if (reuse)
        for (y = 0; y < height; y++)
            if (!editor->screen[y + 2]) {
                reuse = 0;
                break;
            }
    if (!reuse) {
        for (y = 0; y < height; y++)
            body_row(editor, &out, &buffer, y);
    } else if (edit.valid || editor->top != oldtop) {
        /* The mapping of untouched rows is strictly increasing. Copy rows
         * moving up in forward order and rows moving down in reverse order
         * before painting any new rows. Thus even a rewrap and scroll in
         * opposite directions never overwrite a source before it is used. */
        for (y = 0; y < height; y++) {
            src = previous_row(editor->top + (size_t)y, oldtop, height, &edit);
            if (src > y)
                row_text(editor, &out, y + 2, editor->screen[src + 2]);
        }
        for (y = height - 1; y >= 0; y--) {
            src = previous_row(editor->top + (size_t)y, oldtop, height, &edit);
            if (src >= 0 && src < y)
                row_text(editor, &out, y + 2, editor->screen[src + 2]);
        }
        for (y = 0; y < height; y++)
            if (previous_row(editor->top + (size_t)y, oldtop, height, &edit) < 0)
                body_row(editor, &out, &buffer, y);
    }
    blk = &editor->d->b[editor->pos.b];
    bits = paint_bits(editor, blk, curpath(editor));
    {
        Buf flags = {0}, para = {0}, chars = {0};
        unsigned path = curpath(editor), q = path;
        const char *base = style_named_base(editor->d, blk->style, "paragraph"), *cbase = NULL, *raw = NULL;
        int room, fw, pw, cw;
        while (q) {
            const char *name = editor->d->paths[q].name;
            if (!raw && *name)
                raw = name;
            cbase = style_named_base(editor->d, name, "text");
            if (cbase)
                break;
            q = editor->d->paths[q].parent;
        }
        fmt(&para, "P:%s", style_display(editor->d, base ? base : blk->style, "paragraph"));
        if (base && strcmp(base, blk->style))
            str(&para, "*");
        if (cbase || raw) {
            fmt(&chars, "C:%s", style_display(editor->d, cbase ? cbase : raw, "text"));
            if (cbase && raw && strcmp(cbase, raw))
                str(&chars, "*");
        }
        fmt(&flags, "%lu:%lu ", (unsigned long) editor->pos.b + 1, (unsigned long) editor->pos.p + 1);
        if (bits & BOLD)
            str(&flags, "B ");
        if (bits & ITALIC)
            str(&flags, "I ");
        if (bits & UNDER)
            str(&flags, "U ");
        if (bits & STRIKE)
            str(&flags, "S ");
        if (bits&SUPER)
            str(&flags, "Sup ");
        if (bits&SUB)
            str(&flags, "Sub ");
        if (blk->inline_edit)
            str(&flags, "INLINE LOCK ");
        else if (blk->ro)
            str(&flags, "READ ONLY ");
        if (editor->selecting)
            str(&flags, "MARK ");
        if (blk->heading)
            fmt(&flags, "H%d ", blk->heading);
        if (blk->list != NO_NODE)
            fmt(&flags, "List %d ", blk->list_level);
        if (blk->table != NO_NODE) {
            fmt(&flags, "Cell %d,%d ", blk->table_row, blk->table_col);
            if (blk->table_rspan > 1 || blk->table_cspan > 1)
                fmt(&flags, "Span %dx%d ", blk->table_rspan, blk->table_cspan);
            if (blk->table_rrepeat > 1 || blk->table_crepeat > 1)
                fmt(&flags, "Repeat %dx%d ", blk->table_rrepeat, blk->table_crepeat);
            if (blk->table_header)
                str(&flags, "Header ");
        }
        color(editor, &buffer, C_BAR);
        str(&buffer, "\033[2K ");
        room = editor->cols - 2;
        fw = (int) flags.n;
        if (fw > room - 8)
            fw = room - 8;
        if (chars.n && fw > room - 16)
            fw = room - 16;
        safe_text(editor, &buffer, flags.s, fw);
        room -= fw;
        if (fw < (int) flags.n) {
            str(&buffer, " ");
            room--;
        }
        if (chars.n && room >= 8) {
            pw = room / 2;
            cw = room - pw - 1;
            safe_text(editor, &buffer, para.s, pw);
            str(&buffer, " ");
            safe_text(editor, &buffer, chars.s, cw);
        } else
            safe_text(editor, &buffer, para.s, room);
        free(flags.s);
        free(para.s);
        free(chars.s);
        row(editor, &out, editor->rows - 2, &buffer);
    }
    str(&buffer, " ");
    {
        const char *notice = suite_status_text(&editor->status, editor->msg);
        if (*notice)
            safe_text(editor, &buffer, notice, editor->cols - 2);
        else {
            char shortcut[32];
            ui_keys(&editor->cfg, A_MENU, shortcut, sizeof shortcut, 1);
            if (*shortcut)
                fmt(&buffer, "%s Menu  ", shortcut);
            ui_keys(&editor->cfg, A_MENU_HELP, shortcut, sizeof shortcut, 1);
            if (*shortcut)
                fmt(&buffer, "%s Help", shortcut);
        }
    }
    row(editor, &out, editor->rows - 1, &buffer);
    col = editor->pane_width + editor->margin + col_for(editor, &editor->lines[cl], editor->pos.p) + 1;
    if (col > editor->cols)
        col = editor->cols;
    if (col < 1)
        col = 1;
    fmt(&out, "\033[%lu;%dH\033[?25h", (unsigned long)(cl - editor->top + 3), col);
    outall(out.s, out.n);
    free(out.s);
}

/* =====================================================================
 * Revision history and structural transaction handling
 * ===================================================================== */

/* Release the snapshots owned by an undo or redo history. */
static void histfree(History *history)
{
    size_t i, j;
    for (i = 0; i < history->n; i++) {
        for (j = 0; j < history->a[i].n; j++)
            block_free(&history->a[i].b[j]);
        free(history->a[i].b);
    }
    memset(history, 0, sizeof *history);
}

/* Discard the oldest snapshot from a history. */
static void dropfirst(History *history)
{
    size_t j;
    Snapshot *snapshot = &history->a[0];
    for (j = 0; j < snapshot->n; j++)
        block_free(&snapshot->b[j]);
    free(snapshot->b);
    history->bytes -= snapshot->bytes;
    memmove(history->a, history->a + 1, (--history->n)*sizeof *history->a);
}

/* Capture the current document and cursor in a bounded history. */
static void push(Editor *editor, History *history)
{
    Snapshot snapshot;
    size_t i;
    snapshot.n = editor->d->n;
    snapshot.pos = editor->pos;
    snapshot.rev = editor->rev;
    snapshot.version = editor->d->version;
    snapshot.source = editor->d->source;
    snapshot.meta_version = editor->d->meta_version;
    snapshot.bytes = snapshot.n * sizeof (Block);
    for (i = 0; i < snapshot.n; i++) {
        Block *block = &editor->d->b[i];
        snapshot.bytes += block->n * sizeof (Glyph) + strlen(block->open) + strlen(block->close) + strlen(block->style) + strlen(block->label) + 4;
    } while (history->n && (history->n == 32 || history->bytes + snapshot.bytes > 4 * 1024 * 1024))
    dropfirst(history);
    if (snapshot.bytes > 4 * 1024 * 1024)
        return;
    snapshot.b = xmalloc(snapshot.n * sizeof *snapshot.b);
    for (i = 0; i < snapshot.n; i++)
        snapshot.b[i] = block_copy(&editor->d->b[i]);
    history->a[history->n++] = snapshot;
    history->bytes += snapshot.bytes;
}

/* Record the start of an undoable edit and update revision state. */
static void change(Editor *editor)
{
    editor->layout_dirty = 1;
    push(editor, &editor->undo);
    histfree(&editor->redo);
    editor->rev = ++editor->clock;
}

/* Restore a snapshot from one history and move the current state to the other. */
static void undo(Editor *editor, int redo)
{
    History *history = redo ? &editor->redo : &editor->undo, *o = redo ? &editor->undo : &editor->redo, tmp;
    Snapshot snapshot, saved;
    size_t j;
    memset(&tmp, 0, sizeof tmp);
    if (!history->n) {
        message(editor, "Nothing to %s", redo ? "redo" : "undo");
        return;
    }
    push(editor, &tmp);
    snapshot = history->a[history->n - 1];
    if (!doc_select_source(editor->d, snapshot.source)) {
        histfree(&tmp);
        message(editor, "Cannot restore source revision");
        return;
    }
    if (tmp.n) {
        saved = tmp.a[0];
        while (o->n && (o->n == 32 || o->bytes + saved.bytes > 4 * 1024 * 1024))
            dropfirst(o);
        o->a[o->n++] = saved;
        o->bytes += saved.bytes;
    }
    history->n--;
    history->bytes -= snapshot.bytes;
    for (j = 0; j < editor->d->n; j++)
        block_free(&editor->d->b[j]);
    free(editor->d->b);
    editor->d->b = snapshot.b;
    editor->d->n = editor->d->cap = snapshot.n;
    editor->pos = snapshot.pos;
    editor->rev = snapshot.rev;
    editor->d->version = snapshot.version;
    editor->d->meta_version = snapshot.meta_version;
    editor->layout_dirty = 1;
    editor->typing = editor->selecting = 0;
    editor->preferred = -1;
    message(editor, "%s", redo ? "Redo" : "Undo");
}

/* Validate and commit a structural XML replacement as an undoable edit.
 * Capture the old projection before committing a source/style/meta revision.
 * The revision routine consumes the XML buffer only on success. */
static int commit_structure(Editor *editor, Buf *xml, int part, size_t target)
{
    History history;
    Snapshot snap;
    int ok;
    memset(&history, 0, sizeof history);
    if (editor->d->tracked) {
        message(editor, "Tracked changes: document protected");
        return 0;
    }
    if(part==0 && xml->s && (strstr(xml->s,"bookmark") || strstr(xml->s,"sequence") ||
        strstr(xml->s,"reference-mark") || strstr(xml->s,"reference-ref"))) {
        XmlTree before={0},after={0};
        Buf old={0};
        int unsafe=0;
        doc_xml(editor->d,&old);
        if(tree_parse(&before,0,"content.xml",old.s,old.n) && !before.limited &&
            tree_parse(&after,0,"content.xml",xml->s,xml->n) && !after.limited)
            unsafe=fields_integrity(&after)>fields_integrity(&before);
        tree_free(&before);tree_free(&after);free(old.s);
        if(unsafe) {message(editor,"Edit would break reference integrity; original preserved");return 0;}
    }
    push(editor, &history);
    if (!history.n) {
        message(editor, "Document too large for a reversible structural edit");
        return 0;
    }
    if (part==0 && xml->s && (strstr(xml->s,"sequence") || strstr(xml->s,"bookmark-ref") || strstr(xml->s,"reference-ref"))) {
        Buf refreshed={0};
        if(fields_refresh(editor->d,xml,&refreshed,1) &&
            (xml->n!=refreshed.n || memcmp(xml->s,refreshed.s,xml->n))) {
            free(xml->s);
            *xml=refreshed;
            memset(&refreshed,0,sizeof refreshed);
        }
        free(refreshed.s);
    }
    ok = part == 0 ? doc_rebase(editor->d, xml) : part == 1 ? doc_style_revision(editor->d,
        xml) : part == 3 ? doc_meta_revision(editor->d,
        xml) : 0;
    if (!ok) {
        histfree(&history);
        message(editor, "%s", error_msg);
        return 0;
    }
    snap = history.a[0];
    while (editor->undo.n && (editor->undo.n == 32 || editor->undo.bytes + snap.bytes > 4 * 1024 * 1024))
        dropfirst(&editor->undo);
    editor->undo.a[editor->undo.n++] = snap;
    editor->undo.bytes += snap.bytes;
    histfree(&editor->redo);
    editor->rev = ++editor->clock;
    editor->layout_dirty = 1;
    editor->top = 0;
    editor->typing = editor->selecting = editor->group = 0;
    editor->preferred = -1;
    if (part == 0) {
        size_t i = target < editor->d->n ? target : editor->d->n - 1;
        while (i && editor->d->b[i].invisible)
            i--;
        while (i + 1 < editor->d->n && editor->d->b[i].invisible)
            i++;
        editor->pos = (Pos){i, 0};
    }
    message(editor, "Structure updated (Ctrl-Z to undo)");
    return 1;
}

/* Build an XML tree for the current document state. */
static int current_tree(Editor *editor, XmlTree *tree)
{
    if (!tree_build(editor->d, tree, 0)) {
        message(editor, "Cannot index current document");
        tree_free(tree);
        return 0;
    }
    return 1;
}

/* =====================================================================
 * Cursor movement, selection and basic editing
 * ===================================================================== */

/* Find the adjacent editable document block. */
static size_t adjacent(Editor *editor, size_t b, int dir)
{
    if (dir < 0) {
        while (b) {
            b--;
            if (!editor->d->b[b].hidden && !editor->d->b[b].invisible)
                return b;
        }
    } else {
        size_t i = b;
        while (++i < editor->d->n)
            if (!editor->d->b[i].hidden && !editor->d->b[i].invisible)
                return i;
    }
    return editor->pos.b;
}

/* Set or toggle the selection anchor. */
static void mark(Editor *editor)
{
    if (editor->selecting) {
        editor->selecting = 0;
        message(editor, "Mark cleared");
    } else {
        editor->mark = editor->pos;
        editor->selecting = 1;
        message(editor, "Mark set; move cursor to select");
    }
}

/* Handle cursor movement and update selection state. */
static void movement(Editor *editor, int k)
{
    Block *block = &editor->d->b[editor->pos.b];
    size_t cl = cursorline(editor), next;
    Line *line = &editor->lines[cl];
    int vertical = 0, shift = (k == K_SL || k == K_SR || k == K_SU || k == K_SD);
    if (shift && !editor->selecting) {
        editor->mark = editor->pos;
        editor->selecting = 2;
    } else if (!shift && editor->selecting == 2)
        editor->selecting = 0;
    if (k == K_DOC_HOME || k == K_DOC_END) {
        size_t i = k == K_DOC_HOME ? 0 : editor->d->n - 1;
        while (editor->d->b[i].hidden || editor->d->b[i].invisible) {
            if (k == K_DOC_HOME)
                i++;
            else
                i--;
        }
        editor->pos.b = i;
        editor->pos.p = k == K_DOC_HOME ? 0 : editor->d->b[i].n;
    } else if (k == K_LEFT || k == K_SL || k == K_WORDL) {
        if (editor->pos.p) {
            editor->pos.p--;
            if (k == K_WORDL) {
                while (editor->pos.p && block->g[editor->pos.p].ch == ' ')
                    editor->pos.p--;
                while (editor->pos.p && block->g[editor->pos.p - 1].ch != ' ')
                    editor->pos.p--;
            }
        } else if ((next = adjacent(editor, editor->pos.b, -1)) != editor->pos.b) {
            editor->pos.b = next;
            editor->pos.p = editor->d->b[next].n;
        }
    } else if (k == K_RIGHT || k == K_SR || k == K_WORDR) {
        if (editor->pos.p < block->n) {
            editor->pos.p++;
            if (k == K_WORDR) {
                while (editor->pos.p < block->n && block->g[editor->pos.p].ch != ' ')
                    editor->pos.p++;
                while (editor->pos.p < block->n && block->g[editor->pos.p].ch == ' ')
                    editor->pos.p++;
            }
        } else if ((next = adjacent(editor, editor->pos.b, 1)) != editor->pos.b) {
            editor->pos.b = next;
            editor->pos.p = 0;
        }
    } else if (k == K_PARAPREV || k == K_PARANEXT) {
        if (k == K_PARAPREV && editor->pos.p)
            editor->pos.p = 0;
        else {
            next = adjacent(editor, editor->pos.b, k == K_PARAPREV ? -1 : 1);
            if (next != editor->pos.b) {
                editor->pos.b = next;
                editor->pos.p = 0;
            }
        }
    } else if (k == K_HOME)
        editor->pos.p = line->a;
    else if (k == K_END)
        editor->pos.p = line->z;
    else {
        long t = (long) cl;
        int delta = (k == K_UP || k == K_SU) ? -1 : (k == K_DOWN ||
            k == K_SD) ? 1 : k == K_PGUP ? -(editor->rows - 5) : editor->rows - 5;
        int dir = delta < 0 ? -1 : 1, w = 0, want;
        if (editor->preferred < 0)
            editor->preferred = col_for(editor, line, editor->pos.p);
        t += delta;
        if (t < 0)
            t = 0;
        if (t >= (long) editor->nl)
            t = editor->nl - 1;
        while (editor->lines[t].blank && t + dir >= 0 && t + dir < (long) editor->nl)
            t += dir;
        if (!editor->lines[t].blank) {
            line = &editor->lines[t];
            block = &editor->d->b[line->b];
            editor->pos.b = line->b;
            editor->pos.p = line->a;
            want = editor->preferred - text_origin(editor, line);
            if (line->object_height && want >= line->width / 2)
                editor->pos.p = line->z;
            while (!line->object_height && editor->pos.p < line->z) {
                int cw = widthch(editor, block->g[editor->pos.p].ch, w);
                if (w + cw > want)
                    break;
                w += cw;
                editor->pos.p++;
            }
            if (editor->pos.p == line->z && line->z == line->next && t + 1 < (long) editor->nl &&
                !editor->lines[t + 1].blank
                && editor->lines[t + 1].b == line->b && editor->pos.p > line->a)
                editor->pos.p--;
        }
        vertical = 1;
    }
    if (line->object_height && editor->pos.b == line->b &&
        editor->pos.p > line->a && editor->pos.p < line->z)
        editor->pos.p = (k == K_LEFT || k == K_SL || k == K_WORDL) ? line->a : line->z;
    editor->typing = 0;
    if (!vertical)
        editor->preferred = -1;
}

/* Compute the ordered endpoints of the active selection. */
static int selection(Editor *editor, Pos *position, Pos *z)
{
    if (!editor->selecting || !poscmp(editor->pos, editor->mark))
        return 0;
    *position = editor->mark;
    *z = editor->pos;
    if (poscmp(*position, *z) > 0) {
        Pos t = *position;
        *position = *z;
        *z = t;
    }
    return 1;
}

/* Check whether the current block permits the requested edit. */
static int editable(Editor *editor)
{
    if (editor->d->b[editor->pos.b].ro) {
        message(editor, "Read-only block: original XML preserved");
        return 0;
    }
    return 1;
}

/* Check that a range can be edited without damaging protected content. */
static int range_safe(Editor *editor, Pos position, Pos z)
{
    size_t i, prev = NO_NODE;
    Doc *d = editor->d;
    for (i = position.b; i <= z.b; i++) {
        Block *block = &d->b[i];
        if (!block->hidden && (block->parent != d->b[position.b].parent || block->ro || block->invisible ||
                (position.b != z.b
                    && !block->style_safe))) {
            message(editor, "Selection includes protected XML structure");
            return 0;
        }
        if (block->original) {
            if (prev != NO_NODE) {
                size_t p;
                for (p = d->b[prev].end; p < block->start; p++)
                    if (!isspace((unsigned char) d->xml[p])) {
                        message(editor, "Selection crosses protected XML between paragraphs");
                        return 0;
                    }
            }
            prev = i;
        }
    }
    return 1;
}

/* Delete the marked range when its structure permits it. */
static int delete_selection(Editor *editor)
{
    Pos position, z;
    Block *block;
    size_t i;
    if (!selection(editor, &position, &z))
        return 0;
    if (!range_safe(editor, position, z))
        return -1;
    change(editor);
    block = &editor->d->b[position.b];
    if (position.b == z.b)
        glyph_delete(block, position.p, z.p - position.p);
    else {
        Block *end = &editor->d->b[z.b];
        glyph_delete(block, position.p, block->n - position.p);
        glyph_insert(block, block->n, end->g ? end->g + z.p : NULL, end->n - z.p);
        for (i = position.b + 1; i <= z.b; i++)
            editor->d->b[i].hidden = 1;
    }
    block->changed = 1;
    editor->pos = position;
    editor->selecting = editor->typing = 0;
    return 1;
}

/* Toggle character formatting for the selection or subsequent typing. */
static void format(Editor *editor, unsigned bit)
{
    Pos position, z;
    size_t i, j;
    int on;
    Block *b = &editor->d->b[editor->pos.b];
    if (selection(editor, &position, &z)) {
        for (i = position.b; i <= z.b; i++)
            if (!editor->d->b[i].hidden && !editor->d->b[i].invisible && editor->d->b[i].ro) {
                message(editor, "Selection includes read-only block");
                return;
            }
        on = !(glyph_bits(editor->d, &editor->d->b[position.b],
                position.p < editor->d->b[position.b].n ? editor->d->b[position.b].g[position.p].path : 0)&bit);
        change(editor);
        for (i = position.b; i <= z.b; i++) {
            b = &editor->d->b[i];
            if (b->hidden || b->invisible)
                continue;
            {
                unsigned prev = (unsigned) - 1, out = 0;
                for (j = i == position.b ? position.p : 0; j < (i == z.b ? z.p : b->n); j++) {
                    unsigned old = b->g[j].path;
                    if (old != prev) {
                        prev = old;
                        out = !!(glyph_bits(editor->d, b, old)&bit) != on ? style_overlay(editor->d, old, bit,
                            on) : old;
                    }
                    b->g[j].path = out;
                    b->changed = 1;
                }
            }
        }
        message(editor, "Selection formatted");
    } else if (editable(editor)) {
        unsigned old = curpath(editor);
        on = !(glyph_bits(editor->d, b, old)&bit);
        editor->path = style_overlay(editor->d, old, bit, on);
        editor->typing = 1;
        message(editor, "%s %s for typing",
            bit == BOLD ? "Bold" : bit == ITALIC ? "Italic" : bit == STRIKE ? "Strikethrough" : bit == SUPER ? "Superscript" : bit == SUB ? "Subscript" : "Underline", on ? "on" : "off");
    }
}

/* Release the editor's internal clipboard contents. */
static void clipfree(Editor *editor)
{
    size_t i;
    for (i = 0; i < editor->clipcount; i++)
        block_free(&editor->clip[i]);
    free(editor->clip);
    editor->clip = NULL;
    editor->clipcount = editor->clipn = 0;
    editor->clip_id[0] = 0;
}

/* Copy or cut the marked range into the internal clipboard. */
static void clipboard(Editor *editor, int cut)
{
    Pos position, z;
    size_t i, j;
    Buf text = {0}, rich = {0};
    char id[64];
    int approx, first = 1, portable;
    if (!selection(editor, &position, &z)) {
        message(editor, "Mark text first");
        return;
    }
    if (!range_safe(editor, position, z))
        return;
    for (i = position.b; i <= z.b; i++) {
        Block *b = &editor->d->b[i];
        if (b->hidden) continue;
        if (!first) str(&text, "\n");
        first = 0;
        for (j = i == position.b ? position.p : 0; j < (i == z.b ? z.p : b->n); j++) {
            unsigned atom=path_atom(editor->d,b->g[j].path);
            if(atom && (editor->d->paths[atom].atom==ATOM_BOOKMARK ||
                editor->d->paths[atom].atom==ATOM_SEQUENCE)) {
                free(text.s);
                message(editor,"Copy/cut excludes named targets; select text without markers");
                return;
            }
            utfput(&text, b->g[j].ch);
        }
    }
    portable = shared_clip_export(editor->d, position.b, position.p, z.b, z.p, &rich, &approx);
    if (!portable) { free(rich.s); memset(&rich, 0, sizeof rich); }
    if (!officeclip_put(portable ? OFFCLIP_ODT : OFFCLIP_TEXT, &text, &rich, id)) {
        free(text.s); free(rich.s);
        message(editor, "%s", error_msg);
        return;
    }
    free(text.s); free(rich.s);
    clipfree(editor);
    strcpy(editor->clip_id, id);
    editor->clip = xmalloc((z.b - position.b + 1)*sizeof *editor->clip);
    for (i = position.b; i <= z.b; i++) {
        Block *block = &editor->d->b[i], c;
        size_t start = i == position.b ? position.p : 0, end = i == z.b ? z.p : block->n;
        if (block->hidden)
            continue;
        c = block_copy(block);
        glyph_delete(&c, end, c.n - end);
        glyph_delete(&c, 0, start);
        editor->clipn += c.n;
        editor->clip[editor->clipcount++] = c;
    }
    if (cut)
        delete_selection(editor);
    else
        editor->selecting = 0;
    if (editor->clipcount == 1)
        message(editor, "%lu characters %s", (unsigned long) editor->clipn, cut ? "cut" : "copied");
    else
        message(editor, "%lu characters, %lu paragraphs %s", (unsigned long) editor->clipn,
            (unsigned long) editor->clipcount,
            cut ? "cut" : "copied");
}

/* Insert clipboard content subject to structural editing constraints. */
static int paste_contents(Editor *editor, const Block *clip, size_t count, size_t glyphs, int mode)
{
    Block *block;
    int r;
    size_t i, at;
    Glyph *tail = NULL;
    size_t nt = 0;
    char *deststyle = NULL;
    int destheading = 0;
    Pos first = editor->pos, last;
    if (!count) {
        message(editor, "Clipboard empty");
        return 0;
    }
    if (!editable(editor))
        return 0;
    selection(editor, &first, &last);
    if (count > 1 && (!editor->d->b[first.b].style_safe || editor->d->b[first.b].list != NO_NODE)) {
        message(editor, "Cannot insert paragraphs into protected structure");
        return 0;
    }
    r = delete_selection(editor);
    if (r < 0)
        return 0;
    if (!r)
        change(editor);
    block = &editor->d->b[editor->pos.b];
    at = editor->pos.p;
    if (count == 1) {
        /* A complete insertion into an empty ordinary paragraph can adopt
         * the portable paragraph style; an inline paste never restyles
         * the surrounding text. Plain paste keeps destination formatting. */
        if (mode == 1 && !block->n && block->style_safe &&
            block->list == NO_NODE && (*clip[0].style || clip[0].heading))
            doc_restyle(editor->d, editor->pos.b, clip[0].style, clip[0].heading);
        block = &editor->d->b[editor->pos.b];
        glyph_insert(block, at, clip[0].g, clip[0].n);
        block->changed = 1;
        editor->pos.p += clip[0].n;
    } else {
        deststyle = xs(block->style);
        destheading = block->heading;
        nt = block->n - at;
        tail = xmalloc(nt * sizeof *tail);
        if (nt)
            memcpy(tail, block->g + at, nt * sizeof *tail);
        glyph_delete(block, at, nt);
        glyph_insert(block, block->n, clip[0].g, clip[0].n);
        block->changed = 1;
        if (!at && block->style_safe && mode != 2 &&
            (mode == 0 || *clip[0].style || clip[0].heading))
            doc_restyle(editor->d, editor->pos.b, clip[0].style, clip[0].heading);
        for (i = 1; i < count; i++) {
            Block n = new_block(&editor->d->b[editor->pos.b]);
            int last = i + 1 == count;
            glyph_insert(&n, 0, clip[i].g, clip[i].n);
            if (last && nt)
                glyph_insert(&n, n.n, tail, nt);
            doc_insert(editor->d, editor->pos.b + 1, n);
            editor->pos.b++;
            if (last && nt)
                doc_restyle(editor->d, editor->pos.b, deststyle, destheading);
            else if (mode == 2 || (mode == 1 && !*clip[i].style && !clip[i].heading))
                doc_restyle(editor->d, editor->pos.b, deststyle, 0);
            else
                doc_restyle(editor->d, editor->pos.b, clip[i].style, clip[i].heading);
            editor->pos.p = clip[i].n;
        }
        free(tail);
        free(deststyle);
    }
    editor->selecting = editor->typing = 0;
    editor->preferred = -1;
    message(editor, "Pasted %lu characters (%lu paragraph%s)", (unsigned long) glyphs, (unsigned long) count,
        count == 1 ? "" : "s");
    return 1;
}

/* Exact local styles are used only while this copy is still current.
 * The portable representation is authoritative across documents/processes. */
static void paste(Editor *editor, int plain)
{
    OfficeClip data;
    Clip clip = {0};
    Pos first, last;
    int rich, ok;
    if (!editable(editor)) return;
    if (selection(editor, &first, &last) && !range_safe(editor, first, last)) return;
    if (!officeclip_get(&data)) {
        message(editor, "%s", error_msg);
        return;
    }
    if (!plain && editor->clipcount && *data.id && !strcmp(data.id, editor->clip_id)) {
        paste_contents(editor, editor->clip, editor->clipcount, editor->clipn, 0);
        officeclip_free(&data);
        return;
    }
    if (!plain && !editor->d->plain && data.kind == OFFCLIP_ODS && data.rich.n &&
        editor->d->b[editor->pos.b].table == NO_NODE && !selection(editor, &first, &last)) {
        XmlTree tree;
        Buf xml = {0};
        if (current_tree(editor, &tree)) {
            if (tableclip_insert(editor->d, &tree, editor->pos.b, &data, &xml))
                commit_structure(editor, &xml, 0, editor->pos.b + 1);
            else message(editor, "%s", error_msg);
            tree_free(&tree);
        }
        free(xml.s);
        officeclip_free(&data);
        return;
    }
    rich = !plain && !editor->d->plain && data.kind == OFFCLIP_ODT && data.rich.n;
    ok = rich ? shared_clip_import(editor->d, &clip, &data.rich) : shared_clip_text(&data.text, &clip);
    if (ok)
        paste_contents(editor, clip.b, clip.count, clip.glyphs, rich ? 1 : 2);
    else
        message(editor, "%s", error_msg);
    shared_clip_free(&clip);
    officeclip_free(&data);
}

/* Ordinary text next to an immutable inline object remains editable.
 * No operation may split, copy, delete or format the projected object.
 * Complex operations still use the normal read-only guard. */
static int atom_at(Doc *doc, Block *block, size_t at)
{
    return at < block->n && path_atom(doc, block->g[at].path);
}

/* Check or perform an edit around immutable inline objects. */
static int inline_text_edit(Editor *editor, int remove, int back, uint32_t c)
{
    Doc *doc = editor->d;
    Block *block = &doc->b[editor->pos.b];
    Pos position, z;
    size_t i, lo = editor->pos.p, hi = lo;
    Glyph glyph;
    int local = !editor->layout_dirty;
    if (!block->inline_edit)
        return 0;
    if (selection(editor, &position, &z)) {
        if (position.b != z.b || position.b != editor->pos.b)
            goto protected;
        lo = position.p;
        hi = z.p;
    } else if (remove) {
        if (back && lo)
            lo--;
        else if (!back && hi < block->n)
            hi++;
        else
            goto protected;
    }
    for (i = lo; i < hi; i++)
        if (atom_at(doc, block, i))
            goto protected;
    if (lo == hi && lo && atom_at(doc, block, lo) && atom_at(doc, block, lo - 1) && path_atom(doc,
            block->g[lo].path) == path_atom(doc,
            block->g[lo - 1].path))
        goto protected;
    glyph.ch = c;
    glyph.path = 0;
    if (lo && !atom_at(doc, block, lo - 1))
        glyph.path = block->g[lo - 1].path;
    else if (atom_at(doc, block, lo) == 0 && lo < block->n)
        glyph.path = block->g[lo].path;
    if (!editor->group || remove || lo != hi)
        change(editor);
    editor->group = !remove;
    editor->layout_dirty = local && block->n ? 2 : 1;
    editor->dirty_block = editor->pos.b;
    editor->recovery_epoch++;
    if (hi > lo)
        glyph_delete(block, lo, hi - lo);
    if (!remove)
        glyph_insert(block, lo, &glyph, 1);
    block->changed = 1;
    editor->pos.p = lo + (!remove);
    editor->selecting = editor->typing = 0;
    editor->preferred = -1;
    return 1;
protected:
    message(editor, "Protected inline object: edit using Insert or ODT structure");
    return 1;
}

/* Insert a character at the cursor and update the editing state. */
static void insert_char(Editor *editor, uint32_t c)
{
    Block *block;
    Glyph glyph;
    int r, local = !editor->layout_dirty;
    if (inline_text_edit(editor, 0, 0, c))
        return;
    if (!editable(editor))
        return;
    r = delete_selection(editor);
    if (r < 0)
        return;
    block = &editor->d->b[editor->pos.b];
    glyph.ch = c;
    glyph.path = curpath(editor);
    if (!r && !editor->group)
        change(editor);
    editor->group = 1;
    editor->layout_dirty = local && !r && block->n ? 2 : 1;
    editor->dirty_block = editor->pos.b;
    glyph_insert(block, editor->pos.p, &glyph, 1);
    editor->recovery_epoch++;
    block->changed = 1;
    editor->pos.p++;
    editor->selecting = 0;
    editor->preferred = -1;
}

/* Structural list commands preserve text and place the caret at its old
 * offset. Selection-based list moves are deliberately not implicit. */
static void list_level(Editor *editor, int dir)
{
    XmlTree tree;
    Buf xml = {0};
    Pos position, z, old = editor->pos;
    if (!editable(editor) || editor->d->b[old.b].list == NO_NODE) {
        message(editor, "Not an editable list item");
        return;
    }
    if (selection(editor, &position, &z)) {
        message(editor, "Clear selection before moving a list item");
        return;
    }
    if (!current_tree(editor, &tree))
        return;
    if (struct_list_level(editor->d, &tree, old.b, dir, &xml)) {
        if (commit_structure(editor, &xml, 0, old.b))
            editor->pos.p = old.p <= editor->d->b[editor->pos.b].n ? old.p : editor->d->b[editor->pos.b].n;
    } else
        message(editor, "%s", error_msg);
    free(xml.s);
    tree_free(&tree);
}

/* Join compatible adjacent list items. */
static void join_items(Editor *editor, size_t first, size_t second)
{
    XmlTree tree;
    Buf xml = {0};
    size_t pos = editor->d->b[first].n;
    if (!current_tree(editor, &tree))
        return;
    if (struct_list_join(editor->d, &tree, first, second, &xml)) {
        if (commit_structure(editor, &xml, 0, first))
            editor->pos.p = pos;
    } else
        message(editor, "%s", error_msg);
    free(xml.s);
    tree_free(&tree);
}

/* Explicit list-container join, also used for Backspace/Delete in an
 * empty ordinary paragraph between two compatible bulleted lists. */
static void join_list_groups(Editor *editor)
{
    XmlTree tree;
    Buf xml = {0};
    Pos position, z;
    size_t target = editor->pos.b;
    if (!editable(editor))
        return;
    if (selection(editor, &position, &z)) {
        message(editor, "Clear selection before joining lists");
        return;
    }
    if (!current_tree(editor, &tree))
        return;
    if (struct_list_groups_join(editor->d, &tree, target, &xml))
        commit_structure(editor, &xml, 0, target);
    else
        message(editor, "%s", error_msg);
    free(xml.s);
    tree_free(&tree);
}

/* Handle a paragraph break or list-item split/exit. */
static void enter(Editor *editor)
{
    int r;
    if (!editable(editor))
        return;
    if (editor->d->b[editor->pos.b].list != NO_NODE) {
        XmlTree tree;
        Buf xml = {0};
        Pos position, z;
        if (selection(editor, &position, &z)) {
            message(editor, "Clear selection before splitting a list item");
            return;
        }
        if (!editor->d->b[editor->pos.b].n) {
            list_level(editor, -1);
            return;
        }
        if (!current_tree(editor, &tree))
            return;
        if (struct_list_split(editor->d, &tree, editor->pos.b, editor->pos.p, &xml))
            commit_structure(editor, &xml, 0, editor->pos.b + 1);
        else
            message(editor, "%s", error_msg);
        free(xml.s);
        tree_free(&tree);
        return;
    }
    r = delete_selection(editor);
    if (r < 0)
        return;
    if (!r)
        change(editor);
    if (doc_split(editor->d, editor->pos.b, editor->pos.p)) {
        editor->pos.b++;
        editor->pos.p = 0;
        editor->preferred = -1;
        editor->selecting = 0;
    } else
        message(editor, "Cannot safely split paragraph");
}

/* Removing an empty list item is a structural edit, not a paragraph
 * join. The XML helper rejects complex items and preserves other items. */
static void remove_empty_item(Editor *editor)
{
    XmlTree tree;
    Buf xml = {0};
    size_t target = editor->pos.b;
    if (!current_tree(editor, &tree))
        return;
    if (struct_list_delete_empty(editor->d, &tree, target, &xml))
        commit_structure(editor, &xml, 0, target);
    else
        message(editor, "%s", error_msg);
    free(xml.s);
    tree_free(&tree);
}

/* Only explicit Delete/Backspace can request structural destruction.
 * Typing, paste and cut continue to use the ordinary guarded range path. */
static int delete_protected_selection(Editor *editor, Pos first, Pos last);

/* Handle forward or backward deletion at the cursor. */
static void remove_char(Editor *editor, int back)
{
    Block *block;
    size_t next, at;
    int r, local = !editor->layout_dirty;
    Pos first, last;
    if (selection(editor, &first, &last) &&
        !(first.b == last.b && editor->d->b[first.b].inline_edit &&
          (first.p || last.p != editor->d->b[first.b].n)) &&
        !range_safe(editor, first, last)) {
        delete_protected_selection(editor, first, last);
        return;
    }
    if (inline_text_edit(editor, 1, back, 0))
        return;
    if (!editable(editor))
        return;
    r = delete_selection(editor);
    if (r)
        return;
    block = &editor->d->b[editor->pos.b];
    if (!block->n && block->list != NO_NODE) {
        remove_empty_item(editor);
        return;
    }
    if (!block->n && block->list == NO_NODE && !block->heading) {
        size_t prev = adjacent(editor, editor->pos.b, -1), following = adjacent(editor, editor->pos.b, 1);
        if (prev < editor->pos.b && following > editor->pos.b && editor->d->b[prev].list != NO_NODE &&
            editor->d->b[following].list != NO_NODE &&
            editor->d->b[prev].list != editor->d->b[following].list &&
            !editor->d->b[prev].list_ordered && !editor->d->b[following].list_ordered) {
            join_list_groups(editor);
            return;
        }
    }
    if ((back && editor->pos.p) || (!back && editor->pos.p < block->n)) {
        change(editor);
        at = back ? --editor->pos.p : editor->pos.p;
        glyph_delete(block, at, 1);
        block->changed = 1;
        if (local && block->n) {
            editor->layout_dirty = 2;
            editor->dirty_block = editor->pos.b;
        }
    } else {
        size_t first, second;
        next = adjacent(editor, editor->pos.b, back ? -1 : 1);
        if (next == editor->pos.b)
            return;
        first = back ? next : editor->pos.b;
        second = back ? editor->pos.b : next;
        at = editor->d->b[first].n;
        if (editor->d->b[first].list != NO_NODE && editor->d->b[second].list != NO_NODE &&
            editor->d->b[first].item != editor->d->b[second].item) {
            join_items(editor, first, second);
            return;
        }
        /* preview eligibility by taking an undo snapshot first */
        push(editor, &editor->undo);
        if (doc_join(editor->d, first, second)) {
            histfree(&editor->redo);
            editor->rev = ++editor->clock;
            editor->layout_dirty = 1;
            editor->pos.b = first;
            editor->pos.p = at;
        } else {
            if (editor->undo.n && editor->undo.a[editor->undo.n - 1].rev == editor->rev) {
                Snapshot *s = &editor->undo.a[--editor->undo.n];
                size_t i;
                for (i = 0; i < s->n; i++)
                    block_free(&s->b[i]);
                free(s->b);
                editor->undo.bytes -= s->bytes;
            }
            message(editor, "Cannot join paragraphs with differing styles or protected structure");
        }
    }
    editor->selecting = editor->typing = 0;
    editor->preferred = -1;
}

/* Collect a line of input in a terminal dialog. */
static char *prompt_line(Editor *editor, const char *label, const char *initial)
{
    Buf input = {0};
    int k;
    dimensions(editor);
    str(&input, initial ? initial : "");
    for (; ;) {
        Buf buffer = {0}, out = {0};
        size_t start = 0;
        int avail = editor->cols - (int) strlen(label) - 2;
        if (avail < 4)
            avail = 4;
        while (input.n - start > (size_t) avail) {
            start++;
            while (start < input.n && ((unsigned char) input.s[start] & 0xc0) == 0x80)
                start++;
        }
        fmt(&out, "\033[%d;1H", editor->rows);
        color(editor, &out, C_NORMAL);
        str(&out, "\033[?25h\033[2K");
        str(&buffer, label);
        safe_text(editor, &buffer, input.s + start, avail);
        str(&out, buffer.s);
        outall(out.s, out.n);
        free(out.s);
        free(buffer.s);
        free(editor->screen[editor->rows - 1]);
        editor->screen[editor->rows - 1] = NULL;
        k = key();
        if (k == K_ESC || k == CTRL('G') || k == K_EOF) {
            free(input.s);
            return NULL;
        }
        if (k == K_RESIZE) {
            dimensions(editor);
            continue;
        }
        if (k == '\r' || k == '\n')
            return input.s;
        if (k == 127 || k == CTRL('H')) {
            if (input.n) {
                input.n--;
                while (input.n && ((unsigned char) input.s[input.n] & 0xc0) == 0x80)
                    input.n--;
                input.s[input.n] = 0;
            }
        } else if (k == CTRL('U')) {
            input.n = 0;
            input.s[0] = 0;
        } else if (k >= 32 && k < 0x110000 && input.n < 4096)
            utfput(&input, (uint32_t) k);
    }
}

/* Common modal line editor. Keep the active screen behind the dialog, and
 * invalidate its cache on dismissal. Long entries scroll with the cursor. */
static char *prompt_detail(Editor *editor, const char *label, const char *initial, const char *hint)
{
    Buf input = {0};
    size_t cursor, start;
    int k, fresh = 1, w, x, y, avail, col, inputrow;
    dimensions(editor);
    str(&input, initial ? initial : "");
    cursor = input.n;
    for (; ;) {
        Buf out = {0}, field = {0};
        w = editor->cols - 4;
        if (w > 92)
            w = 92;
        x = (editor->cols - w) / 2 + 1;
        y = (editor->rows - 7) / 2 + 1;
        avail = w - 4;
        inputrow = strlen(label) > (size_t) avail ? y + 3 : y + 2;
        if (fresh) {
            int row;
            str(&out, "\033[?25l");
            color(editor, &out, C_MENU);
            box_rule(editor, &out, x, y, w, 'l', 'k', " Input ");
            for (row = 1; row <= 5; row++) {
                fmt(&out, "\033[%d;%dH", y + row, x);
                line_art(editor, &out, 'x', 1);
                pad(&out, w - 2);
                line_art(editor, &out, 'x', 1);
            }
            fmt(&out, "\033[%d;%dH", y + 1, x + 2);
            if (inputrow == y + 3) {
                size_t n = avail;
                Buf part = {0};
                while (n && label[n] != ' ')
                    n--;
                if (!n)
                    n = avail;
                add(&part, label, n);
                safe_text(editor, &out, part.s, avail);
                free(part.s);
                fmt(&out, "\033[%d;%dH", y + 2, x + 2);
                safe_text(editor, &out, label + n + (label[n] == ' '), avail);
            } else
                safe_text(editor, &out, label, avail);
            fmt(&out, "\033[%d;%dH", inputrow + 1, x + 2);
            safe_text(editor, &out, hint ? hint : "", avail);
            fmt(&out, "\033[%d;%dH", y + 5, x + 2);
            safe_text(editor, &out, "Enter OK   Esc Cancel   Ctrl-U Clear", avail);
            box_rule(editor, &out, x, y + 6, w, 'm', 'j', NULL);
            fresh = 0;
        }
        start = 0;
        col = 0;
        {
            size_t i = 0;
            while (i < cursor)
                col += widthch(editor, utfget(input.s, cursor, &i), col);
        }
        while (start < cursor && col >= avail)
            col -= widthch(editor, utfget(input.s, cursor, &start), 0);
        fmt(&out, "\033[%d;%dH", inputrow, x + 2);
        color(editor, &out, C_MENU_SEL);
        safe_text(editor, &field, input.s + start, avail);
        str(&out, field.s ? field.s : "");
        {
            size_t i = 0;
            int cells = 0;
            while (i < field.n)
                cells += widthch(editor, utfget(field.s, field.n, &i), cells);
            pad(&out, avail - cells);
        }
        color(editor, &out, C_MENU);
        fmt(&out, "\033[%d;%dH\033[?25h", inputrow, x + 2 + col);
        outall(out.s, out.n);
        free(field.s);
        free(out.s);
        k = key();
        if (k == K_ESC || k == CTRL('G') || k == K_EOF) {
            free(input.s);
            input.s = NULL;
            break;
        }
        if (k == K_RESIZE) {
            dimensions(editor);
            outall("\033[2J", 4);
            fresh = 1;
            continue;
        }
        if (k == '\r' || k == '\n')
            break;
        if (k == K_HOME)
            cursor = 0;
        else if (k == K_END)
            cursor = input.n;
        else if (k == K_LEFT || k == 127 || k == CTRL('H')) {
            size_t old = cursor;
            if (cursor) {
                do {
                    cursor--;
                } while (cursor && ((unsigned char) input.s[cursor]&0xc0) == 0x80);
                if (k != K_LEFT) {
                    memmove(input.s + cursor, input.s + old, input.n - old + 1);
                    input.n -= old - cursor;
                }
            }
        } else if (k == K_RIGHT || k == K_DEL) {
            size_t old = cursor;
            if (cursor < input.n) {
                utfget(input.s, input.n, &cursor);
                if (k == K_DEL) {
                    memmove(input.s + old, input.s + cursor, input.n - cursor + 1);
                    input.n -= cursor - old;
                    cursor = old;
                }
            }
        } else if (k == CTRL('U')) {
            cursor = input.n = 0;
            input.s[0] = 0;
        } else if (k >= 32 && k < 0x110000 && input.n < 4096) {
            Buf glyph = {0};
            size_t old = input.n;
            utfput(&glyph, (uint32_t) k);
            add(&input, glyph.s, glyph.n);
            memmove(input.s + cursor + glyph.n, input.s + cursor, old - cursor);
            memcpy(input.s + cursor, glyph.s, glyph.n);
            cursor += glyph.n;
            free(glyph.s);
        }
    }
    screenfree(editor);
    return input.s;
}

static char *prompt(Editor *editor, const char *label, const char *initial)
{
    return prompt_detail(editor, label, initial, NULL);
}

/* Staged multi-field dialogs. The form owns its inputs, and the caller can
 * commit only after successful validation. Escape never changes a document.
 * Text is horizontally scrolled, and small terminals show a scrolling subset
 * of fields. Only the active row is repainted during ordinary text entry. */
typedef struct {
    const char *label, *hint;
    Buf value;
    size_t cursor, start;
    int locked;
    const char *const *choices;
    int choice, nchoices;
} FormField;

typedef int(*FormCheck)(FormField *, void *);
typedef int(*FormShortcut)(FormField *, int, void *);

static void form_set(FormField *field, const char *value)
{
    field->value.n = 0;
    str(&field->value, value ? value : "");
    field->cursor = field->value.n;
    field->start = 0;
}

static void form_init(FormField *field, const char *label, const char *initial, const char *hint)
{
    memset(field, 0, sizeof *field);
    field->label = label;
    field->hint = hint;
    form_set(field, initial);
}

static void form_free(FormField *fields, int n)
{
    int i;
    for (i = 0; i < n; i++)
        free(fields[i].value.s);
}

static void form_choices(FormField *field, const char *const *choices, int n, int selected)
{
    field->choices = choices;
    field->nchoices = n;
    field->choice = selected;
    form_set(field, choices[selected]);
}

static int form_move(FormField *fields, int n, int pos, int delta)
{
    int i;
    for (i = 0; i < n; i++) {
        pos = (pos + delta + n) % n;
        if (!fields[pos].locked)
            return pos;
    }
    return -1;
}

/* Keep the caret visible without walking backwards into a UTF-8 sequence. */
static int form_caret(Editor *editor, FormField *field, int width)
{
    size_t i;
    int cells = 0;
    if (field->start > field->cursor)
        field->start = field->cursor;
    i = field->start;
    while (i < field->cursor)
        cells += widthch(editor, utfget(field->value.s, field->cursor, &i), cells);
    while (cells >= width && field->start < field->cursor)
        cells -= widthch(editor, utfget(field->value.s, field->cursor, &field->start), 0);
    return cells;
}

/* Edit a field without touching any other staged value. */
static int form_key(FormField *field, int k)
{
    Buf *v = &field->value;
    size_t old = field->cursor;
    if (field->nchoices) {
        int i = field->choice;
        if (k == K_LEFT)
            i = (i + field->nchoices - 1) % field->nchoices;
        else if (k == K_RIGHT || k == ' ')
            i = (i + 1) % field->nchoices;
        else if (k == K_HOME)
            i = 0;
        else if (k == K_END)
            i = field->nchoices - 1;
        else
            return 0;
        field->choice = i;
        form_set(field, field->choices[i]);
        return 1;
    }
    if (k == K_HOME)
        field->cursor = 0;
    else if (k == K_END)
        field->cursor = v->n;
    else if (k == K_LEFT || k == 127 || k == CTRL('H')) {
        if (field->cursor) {
            do {
                field->cursor--;
            } while (field->cursor &&
                ((unsigned char) v->s[field->cursor] & 0xc0) == 0x80);
            if (k != K_LEFT) {
                memmove(v->s + field->cursor, v->s + old, v->n - old + 1);
                v->n -= old - field->cursor;
                field->start = 0;
            }
        }
    } else if (k == K_RIGHT || k == K_DEL) {
        if (field->cursor < v->n) {
            utfget(v->s, v->n, &field->cursor);
            if (k == K_DEL) {
                memmove(v->s + old, v->s + field->cursor, v->n - field->cursor + 1);
                v->n -= field->cursor - old;
                field->cursor = old;
                field->start = 0;
            }
        }
    } else if (k == CTRL('U')) {
        form_set(field, "");
    } else if (k >= 32 && k < 0x110000 && v->n < 4096) {
        Buf glyph = {0};
        size_t len = v->n;
        utfput(&glyph, (uint32_t) k);
        add(v, glyph.s, glyph.n);
        memmove(v->s + field->cursor + glyph.n, v->s + field->cursor, len - field->cursor);
        memcpy(v->s + field->cursor, glyph.s, glyph.n);
        field->cursor += glyph.n;
        free(glyph.s);
    } else
        return 0;
    return 1;
}

static void form_fill(Editor *editor, Buf *out, const char *s, int width)
{
    Buf visible = {0};
    size_t i = 0;
    int cells = 0;
    safe_text(editor, &visible, s, width);
    while (i < visible.n)
        cells += widthch(editor, utfget(visible.s, visible.n, &i), cells);
    str(out, visible.s ? visible.s : "");
    pad(out, width - cells);
    free(visible.s);
}

/* A choice with many options (such as a style parent) can open a scrolling
 * picker. Escape returns to the form without altering the staged choice. */
static void form_choice_list(Editor *editor, FormField *field)
{
    int selected = field->choice, top = 0, k, y, h, i;
    for (; ;) {
        Buf out = {0};
        h = editor->rows - 4;
        if (selected < top)
            top = selected;
        if (selected >= top + h)
            top = selected - h + 1;
        if (top > field->nchoices - h)
            top = field->nchoices > h ? field->nchoices - h : 0;
        modal_title(editor, &out, field->label);
        for (y = 0; y < h && top + y < field->nchoices; y++) {
            i = top + y;
            fmt(&out, "\033[%d;2H", y + 3);
            color(editor, &out, i == selected ? C_SELECT : C_NORMAL);
            form_fill(editor, &out, field->choices[i], editor->cols - 3);
        }
        color(editor, &out, C_BAR);
        fmt(&out, "\033[%d;1H\033[2K ", editor->rows);
        safe_text(editor, &out, "Arrows / PgUp / PgDn   Enter choose   Esc cancel", editor->cols - 2);
        outall(out.s, out.n);
        free(out.s);
        k = key();
        if (k == K_ESC || k == K_EOF || k == CTRL('G'))
            break;
        if (k == K_RESIZE) {
            dimensions(editor);
            continue;
        }
        if (k == K_MOUSE) {
            if (mouse.wheel)
                k = mouse.wheel < 0 ? K_UP : K_DOWN;
            else if (!mouse.release && !mouse.motion && mouse.button == 0 && mouse.y >= 3 && mouse.y < 3 + h &&
                top + mouse.y - 3 < field->nchoices) {
                selected = top + mouse.y - 3;
                continue;
            } else
                continue;
        }
        if (k == '\r' || k == '\n') {
            field->choice = selected;
            form_set(field, field->choices[selected]);
            break;
        }
        if (k == K_UP && selected > 0)
            selected--;
        else if (k == K_DOWN && selected + 1 < field->nchoices)
            selected++;
        else if (k == K_HOME)
            selected = 0;
        else if (k == K_END)
            selected = field->nchoices - 1;
        else if (k == K_PGUP)
            selected = selected > h ? selected - h : 0;
        else if (k == K_PGDN)
            selected = selected + h < field->nchoices ? selected + h : field->nchoices - 1;
    }
    /* Clear the picker before restoring the form, so no stale rows
     * remain around the centred dialog. */
    outall("\033[2J", 4);
    screenfree(editor);
}

/* FormCheck returns -1 on success or the index of the invalid field;
 * it supplies a diagnostic via err(). FormShortcut may update fields
 * for a dialog-specific action, e.g. selecting a paper-size preset. */
static int form_run(Editor *editor, const char *title, FormField *fields, int n,
    const char *intro, FormCheck check, FormShortcut shortcut, void *ctx)
{
    int sel = form_move(fields, n, n - 1, 1), top = 0, fresh = 1, accepted = 0;
    char problem[512] = "";
    if (sel < 0) {
        message(editor, "No simple editable fields; original preserved");
        return 0;
    }
    dimensions(editor);
    for (; ;) {
        Buf out = {0};
        int w = editor->cols - 2, x, y, labelw = 0, rowh, visible, h, r, i, row, vx, vw, caret, k;
        int help, buttons;
        if (w > 86)
            w = 86;
        rowh = w < 47 ? 2 : 1;
        visible = (editor->rows - 6) / rowh;
        if (visible < 1)
            visible = 1;
        if (visible > n)
            visible = n;
        h = visible*rowh + 5;
        x = (editor->cols - w) / 2 + 1;
        y = (editor->rows - h) / 2 + 1;
        if (sel < top)
            top = sel;
        if (sel >= top + visible)
            top = sel - visible + 1;
        if (top > n - visible)
            top = n - visible;
        for (i = 0; i < n; i++)
            if ((int) strlen(fields[i].label) > labelw)
                labelw = strlen(fields[i].label);
        if (labelw > w / 2)
            labelw = w / 2;
        vx = rowh == 2 ? x + 2 : x + 3 + labelw;
        vw = x + w - 2 - vx;
        help = y + 2 + visible*rowh;
        buttons = help + 1;
        str(&out, "\033[?25l");
        if (fresh) {
            color(editor, &out, C_MENU);
            box_rule(editor, &out, x, y, w, 'l', 'k', title);
            for (r = 1; r < h - 1; r++) {
                fmt(&out, "\033[%d;%dH", y + r, x);
                line_art(editor, &out, 'x', 1);
                pad(&out, w - 2);
                line_art(editor, &out, 'x', 1);
            }
            fmt(&out, "\033[%d;%dH", y + 1, x + 2);
            if (n > visible)
                fmt(&out, "%d-%d of %d  ", top + 1, top + visible, n);
            safe_text(editor, &out, intro ? intro : w < 47 ? "Tab: fields" : "Tab / Up / Down: fields  Ctrl-U: clear",
                w - 4 - (n > visible ? 14 : 0));
            fmt(&out, "\033[%d;%dH", buttons, x + 2);
            safe_text(editor, &out, "[ OK ] [ Cancel ]  Enter / Esc", w - 4);
            box_rule(editor, &out, x, y + h - 1, w, 'm', 'j', NULL);
        }
        for (i = top; i < top + visible; i++) {
            FormField *f = &fields[i];
            int editing = i == sel;
            if (!fresh && !editing)
                continue;
            row = y + 2 + (i - top)*rowh;
            if (fresh) {
                fmt(&out, "\033[%d;%dH", row, x + 2);
                color(editor, &out, f->locked ? C_DISABLED : C_MENU);
                form_fill(editor, &out, f->label, rowh == 2 ? w - 4 : labelw);
            }
            fmt(&out, "\033[%d;%dH", row + rowh - 1, vx);
            color(editor, &out, f->locked ? C_DISABLED : editing ? C_MENU_SEL : C_MENU);
            if (f->locked)
                form_fill(editor, &out, "(Protected - unchanged)", vw);
            else if (f->nchoices) {
                Buf choice = {0};
                fmt(&choice, "< %s >", f->value.s);
                form_fill(editor, &out, choice.s, vw);
                free(choice.s);
            } else {
                if (editing)
                    form_caret(editor, f, vw);
                form_fill(editor, &out, f->value.s + f->start, vw);
            }
        }
        color(editor, &out, C_MENU);
        fmt(&out, "\033[%d;%dH", help, x + 2);
        form_fill(editor, &out, *problem ? problem : fields[sel].hint ? fields[sel].hint : "", w - 4);
        caret = fields[sel].nchoices ? 0 : form_caret(editor, &fields[sel], vw);
        row = y + 2 + (sel - top)*rowh + rowh - 1;
        fmt(&out, "\033[%d;%dH\033[?25h", row, vx + caret);
        outall(out.s, out.n);
        free(out.s);
        fresh = 0;
        k = key();
        if (k == K_ESC || k == K_EOF || k == CTRL('G'))
            break;
        if (k == K_RESIZE) {
            dimensions(editor);
            outall("\033[2J", 4);
            fresh = 1;
            continue;
        }
        if (k == K_MOUSE) {
            if (mouse.wheel)
                k = mouse.wheel < 0 ? K_UP : K_DOWN;
            else if (mouse.release || mouse.motion || mouse.button != 0)
                continue;
            else if (mouse.x > x && mouse.x < x + w - 1 && mouse.y >= y + 2 && mouse.y < help) {
                i = top + (mouse.y - y - 2) / rowh;
                if (i < n && !fields[i].locked) {
                    if (i == sel && fields[i].nchoices)
                        k = K_RIGHT;
                    else {
                        sel = i;
                        fresh = 1;
                        problem[0] = 0;
                        continue;
                    }
                } else
                    continue;
            } else if (mouse.y == buttons && mouse.x >= x + 2 && mouse.x < x + 8)
                k = '\r';
            else if (mouse.y == buttons && mouse.x >= x + 9 && mouse.x < x + 19)
                break;
            else
                continue;
        }
        if (k == '\r' || k == '\n') {
            int bad = check ? check(fields, ctx) : -1;
            if (bad < 0) {
                accepted = 1;
                break;
            }
            if (bad < n && !fields[bad].locked)
                sel = bad;
            snprintf(problem, sizeof problem, "%s", error_msg);
            fresh = 1;
            continue;
        }
        if (k == '\t' || k == K_DOWN || k == K_UP || k == K_BTAB) {
            sel = form_move(fields, n, sel, k == K_UP || k == K_BTAB ? -1 : 1);
            fresh = 1;
            problem[0] = 0;
            continue;
        }
        if (k == K_F4 && fields[sel].nchoices) {
            form_choice_list(editor, &fields[sel]);
            fresh = 1;
            problem[0] = 0;
            continue;
        }
        if (shortcut && shortcut(fields, k, ctx)) {
            fresh = 1;
            problem[0] = 0;
            continue;
        }
        if (form_key(&fields[sel], k))
            problem[0] = 0;
    }
    screenfree(editor);
    return accepted;
}

/* A pair of separate integer fields replaces the old "rows columns"
 * syntax. Validation happens before leaving the form. */
typedef struct {
    int rows, cols, maxrows, maxcols, merging;
} GridInput;

static int grid_check(FormField *field, void *context)
{
    GridInput *g = context;
    int i, limit;
    long v;
    char *end;
    for (i = 0; i < 2; i++) {
        limit = i ? g->maxcols : g->maxrows;
        v = strtol(field[i].value.s, &end, 10);
        if (end == field[i].value.s || *end || v < 1 || v > limit) {
            err("Enter %s from 1 to %d", i ? "columns" : "rows", limit);
            return i;
        }
        if (i)
            g->cols = (int) v;
        else
            g->rows = (int) v;
    }
    if (g->merging && g->rows == 1 && g->cols == 1) {
        err("Choose at least two cells");
        return 1;
    }
    return -1;
}

static int grid_dialog(Editor *editor, const char *title, int maxrows, int maxcols,
    int merge, int *rows, int *cols)
{
    FormField fields[2];
    GridInput g = {0, 0, maxrows, maxcols, merge};
    char rowhint[64], colhint[64], initial[16];
    int ok;
    snprintf(rowhint, sizeof rowhint, "Rows: 1-%d", maxrows);
    snprintf(colhint, sizeof colhint, "Columns: 1-%d", maxcols);
    snprintf(initial, sizeof initial, "%d", merge || maxrows < 2 ? 1 : 2);
    form_init(&fields[0], "Rows", initial, rowhint);
    snprintf(initial, sizeof initial, "%d", maxcols < 2 ? 1 : merge || maxcols < 3 ? 2 : 3);
    form_init(&fields[1], "Columns", initial, colhint);
    ok = form_run(editor, title, fields, 2, NULL, grid_check, NULL, &g);
    if (ok) {
        *rows = g.rows;
        *cols = g.cols;
    }
    form_free(fields, 2);
    return ok;
}

static char *file_chooser(Editor *e, int saving);
/* Save and Save As preserve active identity only for a lossless write.
 * Formatted text exports never satisfy a pending save-before-close. */
static int save(Editor *editor, int as)
{
    char *name = NULL, *answer;
    const char *file = editor->d->file;
    int text, loss, ok, choose_odt = 0;
    if (!as && file && editor->d->plain && doc_text_loss(editor->d)) {
        answer = prompt(editor, "Formatting cannot be saved as text. Save as ODT? (y/N): ", "");
        if (!answer || (*answer != 'y' && *answer != 'Y')) {
            free(answer);
            message(editor, "Save cancelled; formatting retained");
            return 0;
        }
        free(answer);
        as = choose_odt = 1;
    }
    if (as || !file) {
        name = file_chooser(editor, choose_odt ? 2 : 1);
        if (!name || !*name) {
            free(name);
            message(editor, "Save cancelled");
            return 0;
        }
        file = name;
    }
    text = editor->d->file && !strcmp(file, editor->d->file) ? editor->d->plain : doc_text_target(editor->d,
        file);
    if (choose_odt && text) {
        message(editor, "Choose a new .odt filename to preserve formatting");
        free(name);
        return 0;
    }
    loss = text && doc_text_loss(editor->d);
    if (loss) {
        answer = prompt(editor, "Text copy loses formatting/objects. Export? (y/N): ", "");
        if (!answer || (*answer != 'y' && *answer != 'Y')) {
            free(answer);
            free(name);
            message(editor, "Export cancelled");
            return 0;
        }
        free(answer);
    }
    busy_begin("Saving document", 1);
    ok = text ? doc_save_text(editor->d, file, loss) : doc_save(editor->d, file);
    activity_done(editor);
    if (ok) {
        if (loss) {
            message(editor, "Exported text copy; active document unchanged");
            free(name);
            return 0;
        }
        editor->saved = editor->rev;
        editor->layout_dirty = 1;
        recovery_clear(editor);
        message(editor, "Saved %s", editor->d->file);
        free(name);
        return 1;
    }
    message(editor, "%s", error_msg);
    free(name);
    return 0;
}

/* Apply a list creation or manipulation command to the current range. */
static void list_command(Editor *editor)
{
    XmlTree tree;
    Buf xml = {0};
    Pos position, z;
    char *v;
    int ok = 0;
    size_t target = editor->pos.b;
    if (!editable(editor))
        return;
    if (editor->d->b[editor->pos.b].list != NO_NODE) {
        v = prompt(editor, "Unwrap simple list? (y/N): ", "");
        if (!v)
            return;
        if (*v != 'y' && *v != 'Y') {
            free(v);
            return;
        }
        free(v);
        if (!current_tree(editor, &tree))
            return;
        ok = struct_list_unwrap(&tree, tree_block_node(&tree, editor->pos.b), &xml);
    } else {
        if (!selection(editor, &position, &z))
            position = z = editor->pos;
        target = position.b;
        v = prompt(editor, "List type: B bullet (default) / N number: ", "");
        if (!v)
            return;
        if (*v && *v != 'b' && *v != 'B' && *v != 'n' && *v != 'N') {
            free(v);
            return;
        }
        if (!current_tree(editor, &tree)) {
            free(v);
            return;
        }
        ok = struct_list_wrap(editor->d, &tree, position.b, z.b, *v == 'n' || *v == 'N', &xml);
        free(v);
    }
    if (ok)
        commit_structure(editor, &xml, 0, target);
    else
        message(editor, "%s", error_msg);
    free(xml.s);
    tree_free(&tree);
}

/* First projected paragraph/opaque node in the cell, including list items.
 * A nested table is still accessible through its own document blocks. */
static size_t cell_block(Editor *editor, XmlTree *tree, size_t cell, int nonempty)
{
    size_t i, first = NO_NODE;
    unsigned depth = tree->n[cell].depth;
    for (i = cell; i < tree->count && (i == cell || tree->n[i].depth > depth); i++) {
        size_t b = tree->n[i].block;
        if (b >= editor->d->n || editor->d->b[b].hidden || editor->d->b[b].invisible)
            continue;
        if (first == NO_NODE)
            first = b;
        if (!nonempty || editor->d->b[b].n)
            return b;
    }
    return first;
}

/* Prepare text for display in the table navigator. */
static void grid_text(Editor *editor, Buf *out, const char *s, int width)
{
    size_t p = 0, n = strlen(s);
    int w = 0;
    while (p < n) {
        uint32_t ch = utfget(s, n, &p);
        int cw;
        if (ch < 32 || ch == 127 || (editor->ascii && ch > 127))
            ch = '?';
        cw = widthch(editor, ch, w);
        if (w + cw > width)
            break;
        utfput(out, ch);
        w += cw;
    }
    pad(out, width - w);
}

/* Collect visible text for a table cell. */
static void cell_text(Editor *editor, XmlTree *tree, const TableCell *cell, Buf *buffer, int width)
{
    size_t b, j;
    int w = 0;
    if (!cell) {
        str(buffer, "-");
        return;
    }
    if (cell->covered) {
        str(buffer, "<merged>");
        return;
    }
    b = cell_block(editor, tree, cell->node, 1);
    if (cell->ro || (b < editor->d->n && editor->d->b[b].ro)) {
        str(buffer, "!");
        w++;
    }
    if (cell->repeat > 1) {
        str(buffer, "*");
        w++;
    }
    if (b == NO_NODE) {
        str(buffer, "(empty)");
        return;
    }
    for (j = 0; j < editor->d->b[b].n && w < width; j++) {
        uint32_t ch = editor->d->b[b].g[j].ch;
        if (ch < 32 || ch == 127)
            ch = ' ';
        utfput(buffer, ch);
        w += widthch(editor, ch, w);
    }
}

/* Prompt for a rectangular merge, or split the anchor at the selected
 * logical coordinate. The navigator's covered slots can select an anchor. */
static void table_span_command(Editor *editor, XmlTree *tree, const TableMap *map,
    size_t table, int r, int c, int split)
{
    const TableCell *anchor = table_map_anchor(map, r, c, NULL);
    size_t target = editor->pos.b;
    Buf xml = {0};
    int nr = 1, nc = 1;
    if (anchor && !anchor->covered) {
        size_t b = cell_block(editor, tree, anchor->node, 0);
        if (b != NO_NODE)
            target = b;
    }
    if (!split) {
        int mr = map->rows - r + 1, mc = map->cols - c + 1;
        if (mr > 64)
            mr = 64;
        if (mc > 64)
            mc = 64;
        if (mr < 1 || mc < 1 || (mr == 1 && mc == 1)) {
            message(editor, "No rectangle of two cells fits from this cell");
            return;
        }
        if (!grid_dialog(editor, " Merge from selected cell ", mr, mc, 1, &nr, &nc))
            return;
    }
    if (struct_table_span(tree, table, r, c, nr, nc, split, &xml))
        commit_structure(editor, &xml, 0, target);
    else
        message(editor, "%s", error_msg);
    free(xml.s);
}

/* Resolve the displayed value without changing the shared style. */
static const char *table_style_value(Doc *doc, XmlNode *node, const char *family,
    const char *key)
{
    const char *name = xml_attr(node, NS_TABLE "|style-name");
    Style *st = name ? style_find(doc, name, family) : NULL;
    int depth = 0;
    size_t i;
    while (depth++ < 32) {
        if (!st)
            st = style_find(doc, "", family);
        if (!st)
            return NULL;
        for (i = 0; i < st->nprop; i++)
            if (!strcmp(st->prop[i].key, key))
                return st->prop[i].value;
        if (!*st->name)
            break;
        st = *st->parent ? style_find(doc, st->parent, family) : NULL;
    }
    return NULL;
}

static int table_length(const char *s, int zero)
{
    return style_value_valid(P_LEFT, s) && (zero ? strtod(s, NULL) >= 0 : strtod(s, NULL) > 0);
}

static int table_border_value(const char *s)
{
    char units[32], pattern[32], rgb[32], extra;
    return !strcmp(s, "none") || (sscanf(s, "%31s %31s %31s %c", units, pattern, rgb, &extra) == 3 &&
        table_length(units, 0) && !strcmp(pattern, "solid") && style_value_valid(P_COLOUR, rgb));
}

/* Present known ODF values as choices, keeping an imported custom value
 * available rather than silently replacing it. */
static char *property_choice(Editor *editor, const char *title, const char *label,
    const char *current, const char *const *values, int count)
{
    FormField field;
    const char *options[16];
    char *result = NULL;
    int i, selected = -1;
    for (i = 0; i < count; i++) {
        options[i] = values[i];
        if (!strcmp(current, values[i])) selected = i;
    }
    if (selected < 0) {
        selected = count;
        options[count++] = current;
    }
    form_init(&field, label, current, "Left / Right or F4: choose a value.");
    form_choices(&field, options, count, selected);
    if (form_run(editor, title, &field, 1, NULL, NULL, NULL, NULL))
        result = xs(field.value.s);
    form_free(&field, 1);
    return result;
}

/* Identify an entire body child, never a fragment of nested XML. */
static size_t body_child(XmlTree *tree, size_t node)
{
    while (node != NO_NODE && tree->n[node].part == 0) {
        if (tree_is(tree, tree->n[node].parent, NS_OFF "|text"))
            return node;
        node = tree->n[node].parent;
    }
    return NO_NODE;
}

/* Declarations, metadata and change tracking are not document chunks. */
static int deletable_body_child(XmlTree *tree, size_t node)
{
    return tree_is(tree, node, NS_TXT "|p") ||
        tree_is(tree, node, NS_TXT "|h") ||
        tree_is(tree, node, NS_TXT "|list") ||
        tree_is(tree, node, NS_TXT "|section") ||
        tree_is(tree, node, NS_TABLE "|table");
}

static int confirm_delete_structure(Editor *editor, const char *detail)
{
    static const char *const choices[] = {"Cancel", "Delete"};
    char *choice = property_choice(editor, " Are you sure? ", detail,
        choices[0], choices, 2);
    int yes = choice && !strcmp(choice, choices[1]);
    free(choice);
    if (!yes)
        message(editor, "Deletion cancelled");
    return yes;
}

/* Allow deleting complete body chunks, including protected objects, without
 * ever cutting a container in half. Endpoints at the neighbouring paragraph
 * boundary are excluded. Do not silently expand a partial selection. */
static int delete_protected_selection(Editor *editor, Pos first, Pos last)
{
    XmlTree tree;
    Buf xml = {0};
    size_t a, z, i, target, count = 0;
    int ok = 0;
    const char *warning = "Selection crosses protected XML structure; select complete blocks";
    if (editor->d->plain || editor->d->tracked) {
        message(editor, "Document protected");
        return 0;
    }
    if (first.b != last.b && first.p == editor->d->b[first.b].n && first.p) {
        first.b = adjacent(editor, first.b, 1);
        first.p = 0;
    }
    if (last.b != first.b && !last.p) {
        last.b = adjacent(editor, last.b, -1);
        last.p = editor->d->b[last.b].n;
    }
    if (first.p || last.p != editor->d->b[last.b].n || first.b > last.b) {
        message(editor, "%s", warning);
        return 0;
    }
    if (!current_tree(editor, &tree))
        return 0;
    a = body_child(&tree, tree_block_node(&tree, first.b));
    z = body_child(&tree, tree_block_node(&tree, last.b));
    if (tree.limited || a == NO_NODE || z == NO_NODE ||
        tree.n[a].parent != tree.n[z].parent || tree.n[a].start > tree.n[z].start)
        goto refused;
    /* Reject a partial table/list/section even when its endpoint is at
     * the edge of an individual paragraph. */
    for (i = 0; i < tree.count; i++) {
        XmlNode *n = &tree.n[i];
        if (n->part != 0 || n->block == NO_NODE || n->block >= editor->d->n ||
            n->start < tree.n[a].start || n->end > tree.n[z].end)
            continue;
        if (!editor->d->b[n->block].invisible &&
            (n->block < first.b || n->block > last.b))
            goto refused;
    }
    for (i = a; i != NO_NODE; i = tree.n[i].next) {
        if (tree.n[i].kind == XN_ELEMENT) {
            if (!deletable_body_child(&tree, i))
                goto refused;
            count++;
        } else if (!tree_whitespace(&tree, 0, tree.n[i].start, tree.n[i].end))
            goto refused;
        if (i == z)
            break;
    }
    if (i == NO_NODE)
        goto refused;
    target = first.b;
    {
        char detail[96];
        snprintf(detail, sizeof detail, "Delete %lu whole block(s), protected content too?",
            (unsigned long) count);
        if (!confirm_delete_structure(editor, detail))
            goto done;
    }
    if (tree_replace(&tree, 0, tree.n[a].start, tree.n[z].end, NULL, 0, &xml))
        ok = commit_structure(editor, &xml, 0, target);
    else
        message(editor, "%s", error_msg);
    goto done;
refused:
    message(editor, "%s", warning);
done:
    free(xml.s);
    tree_free(&tree);
    return ok;
}

/* Delete a whole table independent of its cell geometry or contents. */
static void delete_table(Editor *editor)
{
    XmlTree tree;
    Buf xml = {0};
    size_t table, i, target = editor->pos.b;
    if (editor->d->tracked || !current_tree(editor, &tree))
        return;
    table = tree_ancestor(&tree, tree_block_node(&tree, target), NS_TABLE "|table");
    if (table == NO_NODE || tree.limited ||
        !tree_is(&tree, tree.n[table].parent, NS_OFF "|text")) {
        message(editor, "Select a body table to delete");
        goto done;
    }
    for (i = 0; i < tree.count; i++)
        if (tree.n[i].part == 0 && tree.n[i].block != NO_NODE &&
            tree.n[i].start >= tree.n[table].start && tree.n[i].end <= tree.n[table].end &&
            tree.n[i].block < target)
            target = tree.n[i].block;
    if (!confirm_delete_structure(editor, "Delete entire table and all contents?"))
        goto done;
    if (tree_replace(&tree, 0, tree.n[table].start, tree.n[table].end, NULL, 0, &xml))
        commit_structure(editor, &xml, 0, target);
    else
        message(editor, "%s", error_msg);
done:
    free(xml.s);
    tree_free(&tree);
}

/* The common table layout properties edit a local automatic style. The
 * selected cell is the logical anchor, even when navigator focus is covered. */
static int list_mouse(int k, int first, int height, size_t top, size_t count, size_t *sel);

static void table_format_command(Editor *editor, XmlTree *tree, const TableMap *map,
    size_t table, int r, int c)
{
    static const char *labels[] = {
        "W  Table width",
        "A  Table alignment",
        "B  Cell border (all sides)",
        "G  Cell background",
        "P  Cell padding",
        "V  Cell vertical alignment",
        "H  Row minimum height",
        "C  Column width"
    };
    static const char letters[] = "wabgpvhc";
    const TableRow *ar = NULL;
    const TableCell *anchor = table_map_anchor(map, r, c, &ar);
    const char *family = NULL, *elem = NULL, *prop = NULL, *current = NULL, *label = NULL, *initial = NULL;
    size_t sel = 0, node = table, target = editor->pos.b, i;
    Buf xml = {0};
    char *v, *end;
    int k, valid = 0;
    if (!anchor || anchor->covered || anchor->ro || !ar) {
        message(editor, "Select an editable ordinary cell");
        return;
    }
    {
        size_t b = cell_block(editor, tree, anchor->node, 0);
        if (b != NO_NODE)
            target = b;
    }
    /* Show the resolved values together before choosing an edit. */
    {
        const char *values[8];
        int before, repeat, height;
        size_t column = table_column_node(tree, table, c, &before, &repeat), top = 0;
        values[0] = table_style_value(editor->d, &tree->n[table], "table", NS_STY "|rel-width");
        if (!values[0])
            values[0] = table_style_value(editor->d, &tree->n[table], "table", NS_STY "|width");
        values[1] = table_style_value(editor->d, &tree->n[table], "table", NS_TABLE "|align");
        values[2] = table_style_value(editor->d, &tree->n[anchor->node], "table-cell", NS_FO "|border");
        values[3] = table_style_value(editor->d, &tree->n[anchor->node], "table-cell", NS_FO "|background-color");
        values[4] = table_style_value(editor->d, &tree->n[anchor->node], "table-cell", NS_FO "|padding");
        values[5] = table_style_value(editor->d, &tree->n[anchor->node], "table-cell", NS_STY "|vertical-align");
        values[6] = table_style_value(editor->d, &tree->n[ar->node], "table-row", NS_STY "|min-row-height");
        values[7] = column == NO_NODE ? NULL : table_style_value(editor->d, &tree->n[column], "table-column", NS_STY "|column-width");
        for (; ;) {
            Buf out = {0};
            modal_title(editor, &out, "Table formatting");
            height = editor->rows - 4;
            if (height < 1) height = 1;
            if (sel < top) top = sel;
            if (sel >= top + (size_t)height) top = sel - height + 1;
            for (i = top; i < 8 && i < top + (size_t)height; i++) {
                Buf row = {0};
                fmt(&out, "\033[%lu;3H", (unsigned long)(i - top + 3));
                if (i == sel)
                    color(editor, &out, C_SELECT);
                fmt(&row, "%-30s %s", labels[i], values[i] ? values[i] : "(not specified)");
                safe_text(editor, &out, row.s, editor->cols - 4);
                free(row.s);
                color(editor, &out, C_NORMAL);
            }
            fmt(&out, "\033[%d;2H", editor->rows);
            safe_text(editor, &out, "Arrows / Enter or letter   Esc cancels", editor->cols - 3);
            outall(out.s, out.n);
            free(out.s);
            k = list_mouse(key(), 3, height, top, 8, &sel);
            if (k == K_ESC || k == K_EOF)
                return;
            if (k == K_RESIZE)
                dimensions(editor);
            else if (k == K_UP && sel)
                sel--;
            else if (k == K_DOWN && sel + 1 < sizeof labels / sizeof *labels)
                sel++;
            else if (k == K_HOME)
                sel = 0;
            else if (k == K_END)
                sel = 7;
            else if (k == '\r')
                break;
            else if (k > 0 && k < 128 && strchr(letters, tolower(k))) {
                sel = (size_t)(strchr(letters, tolower(k)) - letters);
                break;
            }
        }
    }
    if (sel == 7) {
        int before, repeat;
        node = table_column_node(tree, table, c, &before, &repeat);
        current = node == NO_NODE ? NULL : table_style_value(editor->d, &tree->n[node], "table-column",
            NS_STY "|column-width");
        v = prompt_detail(editor, "Column width (e.g. 2in or 5cm): ", current ? current : "2in",
            "Sets the selected logical column; remaining columns share available width.");
        if (!v)
            return;
        if (!table_length(v, 0))
            message(editor, "Enter a positive physical width");
        else if (table_column_width(editor->d, tree, table, c, map->cols, v, &xml))
            commit_structure(editor, &xml, 0, target);
        else
            message(editor, "%s", error_msg);
        free(v);
        free(xml.s);
        return;
    }
    if (sel < 2) {
        family = "table";
        elem = NS_STY "|table-properties";
        if (sel == 0) {
            prop = NS_STY "|rel-width";
            current = table_style_value(editor->d, &tree->n[node], family, prop);
            if (!current)
                prop = NS_STY "|width";
            label = "Table width (e.g. 14cm or 80%): ";
            initial = "100%";
        } else {
            prop = NS_TABLE "|align";
            label = "Alignment (left/center/right/auto): ";
            initial = "left";
        }
    } else if (sel == 6) {
        node = ar->node;
        family = "table-row";
        elem = NS_STY "|table-row-properties";
        prop = NS_STY "|min-row-height";
        label = "Minimum row height: ";
        initial = "18pt";
    } else {
        node = anchor->node;
        family = "table-cell";
        elem = NS_STY "|table-cell-properties";
        if (!xml_attr(&tree->n[node], NS_TABLE "|style-name")) {
            /* Row/column default-cell styles may be inherited in Writer.
               An explicit style must not silently replace that inheritance. */
            for (i = table + 1; i < tree->count && tree->n[i].part == 0 &&
                tree->n[i].start < tree->n[table].end; i++)
                if (xml_attr(&tree->n[i], NS_TABLE "|default-cell-style-name")) {
                    message(editor, "Inherited default cell style; explicit editing protected");
                    return;
                }
        }
        if (sel == 2) {
            prop = NS_FO "|border";
            label = "Border (none or 0.5pt solid #000000): ";
            initial = "0.5pt solid #000000";
        } else if (sel == 3) {
            prop = NS_FO "|background-color";
            label = "Background (#RRGGBB or transparent): ";
            initial = "transparent";
        } else if (sel == 4) {
            prop = NS_FO "|padding";
            label = "Cell padding (e.g. 4pt): ";
            initial = "4pt";
        } else {
            prop = NS_STY "|vertical-align";
            label = "Vertical alignment (top/middle/bottom): ";
            initial = "top";
        }
    }
    if (!current)
        current = table_style_value(editor->d, &tree->n[node], family, prop);
    if (sel == 1 || sel == 5) {
        static const char *const horizontal[] = {"left", "center", "right", "auto"};
        static const char *const vertical[] = {"top", "middle", "bottom"};
        v = property_choice(editor, " Table properties ", sel == 1 ? "Alignment" : "Vertical alignment",
            current ? current : initial, sel == 1 ? horizontal : vertical, sel == 1 ? 4 : 3);
    } else
        v = prompt(editor, label, current ? current : initial);
    if (!v)
        return;
    if (current && !strcmp(current, v)) {
        free(v);
        return;
    }
    if (sel == 0) {
        double pct = strtod(v, &end);
        if (end != v && !strcmp(end, "%") && pct > 0 && pct <= 100) {
            prop = NS_STY "|rel-width";
            valid = 1;
        } else {
            prop = NS_STY "|width";
            valid = table_length(v, 0);
        }
    } else if (sel == 1)
        valid = !strcmp(v, "left") || !strcmp(v, "center") || !strcmp(v, "right") || !strcmp(v, "auto");
    else if (sel == 2)
        valid = table_border_value(v);
    else if (sel == 3)
        valid = style_value_valid(P_BG, v);
    else if (sel == 4 || sel == 6)
        valid = table_length(v, 1);
    else
        valid = !strcmp(v, "top") || !strcmp(v, "middle") || !strcmp(v, "bottom");
    if (!valid)
        message(editor, "Invalid table property value");
    else if (tree_set_table_style(editor->d, tree, node, family, elem, prop, v, &xml))
        commit_structure(editor, &xml, 0, target);
    else
        message(editor, "%s", error_msg);
    free(v);
    free(xml.s);
}

/* Change numbering without joining distinct ODT list containers. */
static int numbering_check(FormField *f, void *unused)
{
    char *end;
    long n;
    (void) unused;
    if (f[0].choice != 0)
        return -1;
    n = strtol(f[1].value.s, &end, 10);
    if (*end || n < 1 || n >= 1000000) {
        err("Enter 1 to 999999");
        return 0;
    }
    return -1;
}

static void list_numbering(Editor *editor)
{
    static const char *const choices[] = {"Set item number", "Automatic item number", "Continue previous list",
        "Restart list at 1"};
    FormField f[2];
    Pos old = editor->pos;
    Block *b = &editor->d->b[old.b];
    char n[32];
    int mode;
    XmlTree tree = {0};
    Buf xml = {0};
    if (b->ro || !b->list_ordered || editor->d->tracked) {
        message(editor, "Select an editable numbered list item");
        return;
    }
    snprintf(n, sizeof n, "%d", b->list_number);
    form_init(f, "Numbering", "", "Choose item override, automatic, continue or restart.");
    form_choices(f, choices, 4, 0);
    form_init(f + 1, "Item number", n, "Used only for Set item number.");
    if (form_run(editor, " List numbering ", f, 2, NULL, numbering_check, NULL, NULL)) {
        mode = f[0].choice;
        if (current_tree(editor, &tree)) {
            if (struct_list_numbering(editor->d, &tree, old.b, mode, atoi(f[1].value.s), &xml)) {
                if (xml.n == tree.len[0] && !memcmp(xml.s, tree.raw[0], xml.n))
                    message(editor, "Numbering already current");
                else if (commit_structure(editor, &xml, 0, old.b)) {
                    if (old.p <= editor->d->b[editor->pos.b].n)
                        editor->pos.p = old.p;
                    message(editor, "List numbering updated (Ctrl-Z to undo)");
                }
            } else
                message(editor, "%s", error_msg);
        }
    }
    form_free(f, 2);
    tree_free(&tree);
    free(xml.s);
}

/* A newly created caption style and its paragraph are one undo transaction. */
static void caption_command(Editor *editor)
{
    Doc *doc = editor->d;
    XmlTree tree = {0};
    Buf initial = {0}, xml = {0};
    size_t pic, cap, old = doc->version, version = old, target = editor->pos.b, j;
    char *v = NULL;
    FormField f;
    if (doc->tracked || !current_tree(editor, &tree))
        goto done;
    if (!picture_caption_find(doc, &tree, target, &pic, &cap)) {
        message(editor, "Select a standalone image or its Figure Caption paragraph");
        goto done;
    }
    if (cap != NO_NODE && tree.n[cap].block != NO_NODE) {
        Block *b = &doc->b[tree.n[cap].block];
        for (j = 0; j < b->n; j++) {
            if (b->g[j].ch < 32) {
                message(editor, "Edit multiline caption directly");
                goto done;
            }
            utfput(&initial, b->g[j].ch);
        }
    }
    form_init(&f, "Caption", initial.s ? initial.s : "",
        "Blank removes an existing caption; style it like any paragraph.");
    if (form_run(editor, " Figure caption ", &f, 1, NULL, NULL, NULL, NULL))
        v = xs(f.value.s);
    form_free(&f, 1);
    if (!v)
        goto done;
    if (!strcmp(v, initial.s ? initial.s : "")) {
        message(editor, "Caption unchanged");
        goto done;
    }
    if (!picture_caption_change(&tree, pic, cap, v, &xml)) {
        message(editor, "%s", error_msg);
        goto done;
    }
    if (*v && cap == NO_NODE) {
        Style *st = style_find(doc, CAPTION_STYLE, "paragraph");
        if (st && (st->automatic || st->part != 1)) {
            message(editor, "Figure Caption style name already used by a local style");
            goto done;
        }
    }
    if (*v && !style_find(doc, CAPTION_STYLE, "paragraph")) {
        if (!style_create_named(doc, "Figure Caption", "paragraph", "") ||
            !style_edit_named(doc, CAPTION_STYLE, "paragraph", P_ITALIC, "italic") ||
            !style_edit_named(doc, CAPTION_STYLE, "paragraph", P_ALIGN, "center")) {
            doc->version = old;
            message(editor, "%s", error_msg);
            goto done;
        }
        version = doc->version;
        doc->version = old;
    }
    target = tree.n[pic].block;
    if (target == NO_NODE)
        target = editor->pos.b;
    if (*v)
        target++;
    if (commit_structure(editor, &xml, 0, target)) {
        doc->version = version;
        editor->layout_dirty = 1;
        message(editor, *v ? "Caption updated (Ctrl-Z to undo)" : "Caption removed (Ctrl-Z to undo)");
    }
done:
    free(initial.s);
    free(xml.s);
    free(v);
    tree_free(&tree);
}

/* The frame is atomic on screen, but its simple paragraph and geometry
 * are editable through this explicit dialog. */
static void text_frame_command(Editor *editor)
{
    XmlTree tree={0};
    Doc *doc=editor->d;
    Block *b=&doc->b[editor->pos.b];
    size_t p,frame,content,target=editor->pos.b;
    Buf old={0},xml={0};
    FormField f[3];
    char w[32],h[32];
    double width=216,height=72;
    if(doc->tracked || !current_tree(editor,&tree)) return;
    p=tree_block_node(&tree,target);
    if(p==NO_NODE || !tree_is(&tree,tree.n[p].parent,NS_OFF "|text")) goto unsafe;
    frame=text_frame_find(&tree,p,&content);
    if(frame!=NO_NODE) {
        if(!text_frame_plain(&tree,content,&old)) goto unsafe;
        width=picture_length(xml_attr(&tree.n[frame],NS_SVG "|width"));
        height=picture_length(xml_attr(&tree.n[frame],NS_SVG "|height"));
        if(!width || !height) goto unsafe;
    } else if(b->ro || b->table!=NO_NODE || b->list!=NO_NODE) goto unsafe;
    snprintf(w,sizeof w,"%.6gpt",width);snprintf(h,sizeof h,"%.6gpt",height);
    form_init(f,"Width",w,"Physical frame width, 24-720pt.");
    form_init(f+1,"Height",h,"Physical frame height, 24-720pt.");
    form_init(f+2,"Text",old.s?old.s:"","Plain text; rich or floating frames remain protected.");
    if(form_run(editor,frame==NO_NODE?" Insert text frame ":" Text frame properties ",f,3,NULL,NULL,NULL,NULL)) {
        width=picture_length(f[0].value.s);height=picture_length(f[1].value.s);
        if(width<24 || width>720 || height<24 || height>720 || !f[2].value.n || f[2].value.n>8192)
            message(editor,"Enter frame dimensions and nonempty text");
        else if(text_frame_change(&tree,p,frame,content,f[2].value.s,width,height,&xml) &&
            commit_structure(editor,&xml,0,target+(frame==NO_NODE?1:0)))
            message(editor,"Text frame updated (Ctrl-Z to undo)");
        else message(editor,"%s",error_msg);
    }
    form_free(f,3);
    goto done;
unsafe:
    message(editor,"Select an ordinary paragraph or simple standalone text frame");
done:
    free(old.s);free(xml.s);tree_free(&tree);
}

/* Insert a local PNG/JPEG or edit the standalone as-character image at
 * the cursor. All modifications go through the normal source revision and
 * undo path; the original package resource is never destroyed. */
static void picture_command(Editor *editor)
{
    Doc *doc = editor->d;
    Block *b = &doc->b[editor->pos.b];
    size_t frame = NO_NODE, im = psimage_candidate(doc, b, &frame), target = editor->pos.b;
    int op = 'i', ok = 0;
    char *v = NULL, *path = NULL, initial[64];
    const char *member = NULL;
    double width = 0;
    PsImage image = {0};
    Buf data = {0}, xml = {0};
    XmlTree tree = {0};
    if (doc->tracked) {
        message(editor, "Tracked changes: document protected");
        return;
    }
    if (im != NO_NODE) {
        static const char *const operations[] = {"Resize", "Replace", "Remove", "Caption"};
        v = property_choice(editor, " Picture properties ", "Action", operations[0], operations, 4);
        if (!v)
            return;
        op = !strcmp(v, "Resize") ? 'r' : !strcmp(v, "Replace") ? 'p' :
            !strcmp(v, "Remove") ? 'd' : 'c';
        free(v);
        v = NULL;
        if (op == 'c') {
            caption_command(editor);
            return;
        }
        if (op != 'r' && op != 'p' && op != 'd')
            return;
        if (frame == NO_NODE || !tree_is(doc->tree, frame, NS_DRAW "|frame")) {
            message(editor, "Only standalone framed images are editable");
            return;
        }
        width = picture_length(xml_attr(&doc->tree->n[frame], NS_SVG "|width"));
    } else if (b->ro || b->table != NO_NODE || b->list != NO_NODE) {
        message(editor, "Move to an ordinary body paragraph or standalone image");
        return;
    }
    if (op == 'd') {
        static const char *const choices[] = {"Cancel", "Remove image"};
        v = property_choice(editor, " Remove this image? ", "Confirm", choices[0], choices, 2);
        if (!v || strcmp(v, choices[1]))
            goto done;
        free(v);
        v = NULL;
    } else {
        if (op == 'r') {
            if (!psimage_load_node(doc, im, &image)) {
                message(editor, "Cannot inspect this PNG/JPEG for resizing");
                goto done;
            }
        } else {
            path = file_chooser(editor, op == 'p' ? -2 : -1);
            if (!path || !*path)
                goto done;
            if (!psimage_read_file(path, &data, &image)) {
                message(editor, "%s", error_msg);
                goto done;
            }
        }
        if (width <= 0) {
            width = image.width*.75;
            if (width > 432)
                width = 432;
            if (width*image.height / image.width > 648)
                width = 648.0*image.width / image.height;
            /* Tiny images must still meet the one-point minimum height. */
            if (width*image.height / image.width < 1 && image.width / (double) image.height < 2000)
                width = 1.01*image.width / image.height;
        }
        snprintf(initial, sizeof initial, "%.6gpt", width);
        v = prompt(editor, "Image width (aspect ratio retained): ", initial);
        if (!v)
            goto done;
        width = picture_length(v);
        if (width <= 0) {
            message(editor, "Enter a positive image width, e.g. 3in");
            goto done;
        }
    }
    if (!current_tree(editor, &tree))
        goto done;
    if (op == 'i' || op == 'p') {
        member = package_stage_picture(doc, path, &data, image.png);
        if (!member) {
            message(editor, "%s", error_msg);
            goto done;
        }
    }
    if (op == 'i')
        ok = picture_insert(doc, &tree, editor->pos.b, member, &image, width, &xml, &target);
    else
        ok = picture_change(&tree, editor->pos.b, op, member, &image, width, &xml);
    if (ok)
        ok = commit_structure(editor, &xml, 0, target);
    else
        message(editor, "%s", error_msg);
    if (!ok && member)
        package_drop_picture(doc);
done:
    free(v);
    free(path);
    free(data.s);
    free(image.data.s);
    free(xml.s);
    tree_free(&tree);
}

/* Copy the whole current native table to the suite clipboard. */
static void copy_table(Editor *editor)
{
    XmlTree tree;
    size_t node, table;
    int rows, cols;
    if (!current_tree(editor, &tree)) return;
    node = tree_block_node(&tree, editor->pos.b);
    table = tree_ancestor(&tree, node, NS_TABLE "|table");
    if (table != NO_NODE && tableclip_copy(editor->d, &tree, table, &rows, &cols)) {
        clipfree(editor);
        message(editor, "Copied %d x %d table", rows, cols);
    } else message(editor, "%s", table == NO_NODE ? "Move into a table first" : error_msg);
    tree_free(&tree);
}

/* Dispatch table navigation or structural editing commands. */
static void table_command(Editor *editor, int op)
{
    XmlTree tree;
    TableMap table_map;
    Buf xml = {0};
    size_t node, table;
    Block *block = &editor->d->b[editor->pos.b];
    int rows, cols, r, c, k, ok = 0, simple;
    if (block->table == NO_NODE) {
        if (op != 0 && op != 1) {
            message(editor, "Move into a table first");
            return;
        }
        if (!strcmp(block->label, "table")) {
            message(editor, "Table structure cannot be projected safely; use View > ODT structure");
            return;
        }
        if (!grid_dialog(editor, " Insert table ", 30, 20, 0, &rows, &cols))
            return;
        if (!current_tree(editor, &tree))
            return;
        if (struct_table_insert(editor->d, &tree, editor->pos.b, rows, cols, &xml))
            commit_structure(editor, &xml, 0, editor->pos.b + 1);
        else
            message(editor, "%s", error_msg);
        free(xml.s);
        tree_free(&tree);
        return;
    }
    if (op == 1) {
        message(editor, "Move outside the table before inserting another");
        return;
    }
    if (!current_tree(editor, &tree))
        return;
    node = tree_block_node(&tree, editor->pos.b);
    table = tree_ancestor(&tree, node, NS_TABLE "|table");
    if (!table_map_build(&tree, table, &table_map)) {
        message(editor, "Table structure cannot be projected safely");
        tree_free(&tree);
        return;
    }
    rows = table_map.rows;
    cols = table_map.cols;
    r = block->table_row;
    c = block->table_col;
    if (r < 1 || r > rows)
        r = 1;
    if (c < 1 || c > cols)
        c = 1;
    {
        int sr, sc;
        simple = struct_table_shape(&tree, table, &sr, &sc);
    }
    if (op > 1) {
        if (op == 'f') {
            table_format_command(editor, &tree, &table_map, table, r, c);
            screenfree(editor);
        }
        else if (op == 'm' || op == 's')
            table_span_command(editor, &tree, &table_map, table, r, c, op == 's');
        else if (!simple && (op == 'c' || op == 'x'))
            message(editor, "Complex table geometry preserved; columns not editable");
        else if (struct_table_change(&tree, node, op, r, c, &xml))
            commit_structure(editor, &xml, 0, editor->pos.b);
        else
            message(editor, "%s", error_msg);
        table_map_free(&table_map);
        free(xml.s);
        tree_free(&tree);
        return;
    }
    for (; ;) {
        Buf out = {0}, label = {0};
        int y, rr, cc, visible, cw, gutter, base, bc, framed = editor->rows >= 10, first = framed ? 5 : 4,
            h = editor->rows - (framed ? 8 : 6);
        const TableRow *tr = NULL, *ar = NULL;
        const TableCell *slot = table_map_slot(&table_map, r, c, &tr), *anchor = table_map_anchor(&table_map, r, c,
            &ar);
        char digits[24];
        snprintf(digits, sizeof digits, "%d", rows);
        gutter = (int) strlen(digits) + 2;
        visible = (editor->cols - gutter - 2) / 12;
        if (visible < 1)
            visible = 1;
        if (visible > cols)
            visible = cols;
        cw = (editor->cols - gutter - 2) / visible - 1;
        if (cw < 1)
            cw = 1;
        base = r > h ? r - h + 1 : 1;
        bc = c > visible ? c - visible + 1 : 1;
        modal_title(editor, &out, "Table navigator");
        fmt(&label, "%d rows x %d columns; cell %d,%d", rows, cols, r, c);
        if (slot && slot->covered) {
            if (anchor && !anchor->covered && ar)
                fmt(&label, " -> %d,%d", ar->row, anchor->col);
            else
                str(&label, " (covered)");
        }
        if (anchor && !anchor->covered) {
            if (anchor->rspan > 1 || anchor->cspan > 1)
                fmt(&label, " span %dx%d", anchor->rspan, anchor->cspan);
            if (ar && (ar->repeat > 1 || anchor->repeat > 1))
                fmt(&label, " repeat %dx%d", ar->repeat, anchor->repeat);
            if (anchor->ro)
                str(&label, " [read-only]");
        }
        fmt(&out, "\033[2;2H");
        safe_text(editor, &out, label.s, editor->cols - 3);
        free(label.s);
        fmt(&out, "\033[3;2H");
        pad(&out, gutter);
        for (cc = bc; cc <= cols && cc < bc + visible; cc++) {
            char s[32];
            snprintf(s, sizeof s, "C%d", cc);
            line_art(editor, &out, 'x', 1);
            grid_text(editor, &out, s, cw);
        }
        line_art(editor, &out, 'x', 1);
        if (framed) {
            fmt(&out, "\033[4;2H");
            pad(&out, gutter);
            for (cc = bc; cc <= cols && cc < bc + visible; cc++) {
                line_art(editor, &out, cc == bc ? 't' : 'n', 1);
                line_art(editor, &out, 'q', cw);
            }
            line_art(editor, &out, 'u', 1);
        }
        for (y = 0, rr = base; rr <= rows && y < h; rr++, y++) {
            const TableRow *rowptr = NULL;
            table_map_slot(&table_map, rr, 1, &rowptr);
            fmt(&out, "\033[%d;2H%*d%s ", y + first, gutter - 2, rr, rowptr && rowptr->header ? "H" : " ");
            for (cc = bc; cc <= cols && cc < bc + visible; cc++) {
                const TableCell *cell = table_map_slot(&table_map, rr, cc, NULL);
                Buf cellbuf = {0};
                cell_text(editor, &tree, cell, &cellbuf, cw);
                if (rr == r && cc == c)
                    color(editor, &out, C_SELECT);
                line_art(editor, &out, 'x', 1);
                grid_text(editor, &out, cellbuf.s ? cellbuf.s : "", cw);
                color(editor, &out, C_NORMAL);
                free(cellbuf.s);
            }
            line_art(editor, &out, 'x', 1);
        }
        if (framed) {
            fmt(&out, "\033[%d;2H", first + y);
            pad(&out, gutter);
            for (cc = bc; cc <= cols && cc < bc + visible; cc++) {
                line_art(editor, &out, cc == bc ? 'm' : 'v', 1);
                line_art(editor, &out, 'q', cw);
            }
            line_art(editor, &out, 'j', 1);
        }
        fmt(&out, "\033[%d;2H", editor->rows - 2);
        if (anchor && !anchor->covered) {
            Buf desc = {0};
            cell_text(editor, &tree, anchor, &desc, editor->cols - 3);
            safe_text(editor, &out, desc.s ? desc.s : "", editor->cols - 3);
            free(desc.s);
        }
        fmt(&out, "\033[%d;2H", editor->rows - 1);
        safe_text(editor, &out, simple ? "R/C add row/col  D/X delete empty  M merge  S split  F format" : "R/D regular row  M merge  S split  F format",
            editor->cols - 3);
        fmt(&out, "\033[%d;2H", editor->rows);
        safe_text(editor, &out, "Arrows / PgUp/PgDn  Enter jump  Esc  (! read-only, * repeat)",
            editor->cols - 3);
        outall(out.s, out.n);
        free(out.s);
        k = key();
        if (k == K_ESC || k == K_EOF || ui_action(&editor->cfg, k) == A_GRID)
            break;
        if (k == K_MOUSE) {
            if (mouse.wheel)
                k = mouse.wheel < 0 ? K_UP : K_DOWN;
            else if (!mouse.release && !mouse.motion && mouse.button == 0 && mouse.y >= first && mouse.y < first + h &&
                mouse.x >= gutter + 2) {
                int nr = base + mouse.y - first, nc = bc + (mouse.x - gutter - 2) / (cw + 1);
                if (nr <= rows && nc <= cols && nc < bc + visible) {
                    if (nr == r && nc == c)
                        k = '\r';
                    else {
                        r = nr;
                        c = nc;
                        continue;
                    }
                }
            } else
                continue;
        }
        if (k == K_UP && r > 1)
            r--;
        else if (k == K_DOWN && r < rows)
            r++;
        else if (k == K_LEFT && c > 1)
            c--;
        else if (k == K_RIGHT && c < cols)
            c++;
        else if (k == K_PGUP)
            r = r > h ? r - h : 1;
        else if (k == K_PGDN)
            r = r + h < rows ? r + h : rows;
        else if (k == K_RESIZE)
            dimensions(editor);
        else if (k == '\r') {
            if (anchor && !anchor->covered) {
                size_t n = cell_block(editor, &tree, anchor->node, 0);
                if (n != NO_NODE) {
                    editor->pos = (Pos){n, 0};
                    editor->typing = editor->selecting = 0;
                    editor->preferred = -1;
                }
            } else
                message(editor, "No independent cell at that coordinate");
            break;
        } else if (k == 'f') {
            table_format_command(editor, &tree, &table_map, table, r, c);
            break;
        } else if (k == 'm' || k == 's') {
            table_span_command(editor, &tree, &table_map, table, r, c, k == 's');
            break;
        } else if (k == 'r' || k == 'c' || k == 'd' || k == 'x') {
            size_t target = editor->pos.b;
            if (!simple && (k == 'c' || k == 'x')) {
                message(editor, "Complex table geometry preserved; columns not editable");
                break;
            }
            ok = struct_table_change(&tree, node, k, r, c, &xml);
            if (ok)
                commit_structure(editor, &xml, 0, target);
            else
                message(editor, "%s", error_msg);
            break;
        }
    }
    table_map_free(&table_map);
    free(xml.s);
    tree_free(&tree);
    screenfree(editor);
}

/* Translate a mouse event into a list selection. */
static int list_mouse(int k, int first, int height, size_t top, size_t count, size_t *sel)
{
    if (k != K_MOUSE)
        return k;
    if (mouse.wheel)
        return mouse.wheel < 0 ? K_UP : K_DOWN;
    if (!mouse.release && !mouse.motion && mouse.button == 0 && mouse.y >= first && mouse.y < first + height &&
        top + (size_t)(mouse.y - first) < count) {
        *sel = top + mouse.y - first;
    }
    return K_MOUSE;
}

/* =====================================================================
 * Document outline and section navigation
 * ===================================================================== */

/* The outline is a view of semantic headings, not of visual styles. */
static int outline_heading(const Block *block)
{
    return block->heading && !block->hidden && !block->invisible;
}

/* End (exclusive) of a heading and all its subordinate headings/content. */
static size_t outline_end(Doc *doc, size_t at)
{
    size_t i;
    for (i = at + 1; i < doc->n; i++)
        if (outline_heading(&doc->b[i]) && doc->b[i].heading <= doc->b[at].heading)
            break;
    return i;
}

/* Move the editor cursor to a selected heading. */
static void outline_jump(Editor *editor, size_t at)
{
    editor->pos = (Pos){at, 0};
    editor->typing = editor->selecting = editor->group = 0;
    editor->preferred = -1;
}

/* Navigate to the previous or next semantic heading. */
static void heading_jump(Editor *editor, int dir)
{
    size_t i = editor->pos.b;
    if (dir < 0) {
        if (editor->pos.p && outline_heading(&editor->d->b[i])) {
            outline_jump(editor, i);
            return;
        }
        while (i) {
            i--;
            if (outline_heading(&editor->d->b[i])) {
                outline_jump(editor, i);
                return;
            }
        }
    } else {
        while (++i < editor->d->n)
            if (outline_heading(&editor->d->b[i])) {
                outline_jump(editor, i);
                return;
            }
    }
    message(editor, dir < 0 ? "No previous heading" : "No next heading");
}

/* Toggle the current section's view-only fold. */
static void body_fold(Editor *editor)
{
    size_t at = editor->pos.b, end;
    while (at && !outline_heading(&editor->d->b[at]))
        at--;
    if (!outline_heading(&editor->d->b[at])) {
        message(editor, "No enclosing heading");
        return;
    }
    end = outline_end(editor->d, at);
    if (end == at + 1) {
        message(editor, "Section has no body to fold");
        return;
    }
    if (!editor->folds) {
        editor->folds = calloc(editor->d->n, 1);
        if (!editor->folds) {
            message(editor, "Cannot allocate fold map");
            return;
        }
    }
    if (editor->folds[at]) {
        editor->folds[at] = 0;
        editor->fold_count--;
        message(editor, "Section expanded");
    } else {
        editor->folds[at] = 1;
        editor->fold_count++;
        message(editor, "Section folded (view only)");
    }
    if (!editor->fold_count) {
        free(editor->folds);
        editor->folds = NULL;
    }
    outline_jump(editor, at);
    editor->layout_dirty = 1;
}

/* Direct inline objects already have a unique immutable path. Navigation
 * visits each reference once, regardless of its projected glyph count. */
static void reference_jump(Editor *editor, int dir)
{
    size_t bi = editor->pos.b, p = editor->pos.p;
    unsigned current = 0;
    Block *block = &editor->d->b[bi];
    if (p < block->n)
        current = path_atom(editor->d, block->g[p].path);
    for (; ;) {
        unsigned atom;
        int kind;
        block = &editor->d->b[bi];
        if (dir > 0) {
            if (p >= block->n) {
                if (++bi >= editor->d->n)
                    break;
                p = 0;
                continue;
            }
        } else {
            if (!p) {
                if (!bi)
                    break;
                bi--;
                p = editor->d->b[bi].n;
                continue;
            }
            p--;
        }
        atom = path_atom(editor->d, block->g[p].path);
        kind = atom ? editor->d->paths[atom].atom : 0;
        if (!block->hidden && !block->invisible && atom != current && kind >= ATOM_LINK) {
            while (p && path_atom(editor->d, block->g[p - 1].path) == atom)
                p--;
            outline_jump(editor, bi);
            editor->pos.p = p;
            message(editor, "%s reference",
                kind == ATOM_LINK ? "Hyperlink" : kind == ATOM_FOOTNOTE ? "Footnote" : "Endnote");
            return;
        }
        if (dir > 0)
            p++;
    }
    message(editor, dir > 0 ? "No next reference" : "No previous reference");
}

/* Shift a heading, or its entire outline subtree, without changing named
 * styles. Preflight every heading so failure cannot leave a partial edit. */
static void outline_level(Editor *editor, size_t at, int dir, int subtree)
{
    size_t i, end = subtree ? outline_end(editor->d, at) : at + 1;
    for (i = at; i < end; i++)
        if (outline_heading(&editor->d->b[i])) {
            Block *block = &editor->d->b[i];
            int level = block->heading + dir;
            if (level < 1 || level > 10 || block->ro || !block->style_safe) {
                message(editor, "Heading level or protected structure");
                return;
            }
        }
    /* Avoid an irreversible multi-heading change on very large documents. */
    if (subtree) {
        History history;
        Snapshot snap;
        memset(&history, 0, sizeof history);
        push(editor, &history);
        if (!history.n) {
            message(editor, "Document too large for reversible heading change");
            return;
        }
        snap = history.a[0];
        while (editor->undo.n && (editor->undo.n == 32 || editor->undo.bytes + snap.bytes > 4 * 1024 * 1024))
            dropfirst(&editor->undo);
        editor->undo.a[editor->undo.n++] = snap;
        editor->undo.bytes += snap.bytes;
        histfree(&editor->redo);
        editor->rev = ++editor->clock;
        editor->layout_dirty = 1;
    } else
        change(editor);
    for (i = at; i < end; i++)
        if (outline_heading(&editor->d->b[i])) {
            Block *b = &editor->d->b[i];
            doc_restyle(editor->d, i, b->style, b->heading + dir);
        }
    outline_jump(editor, at);
    message(editor, subtree ? "Section heading levels changed" : "Heading level changed");
}

/* Mark a whole logical section in the ordinary editor. The normal guarded
 * clipboard/edit operations still decide whether that range is editable. */
static void outline_mark(Editor *editor, size_t at)
{
    size_t end = outline_end(editor->d, at);
    outline_jump(editor, at);
    editor->mark = editor->pos;
    /* Do not include the paragraph boundary before the next heading:
     * ordinary cut/delete could otherwise absorb that heading. */
    end--;
    while (end > at && (editor->d->b[end].hidden || editor->d->b[end].invisible))
        end--;
    editor->pos = (Pos){end, editor->d->b[end].n};
    editor->selecting = 1;
    message(editor, "Section marked");
}

/* Return the lexical range of one section. Only whole, adjacent body
 * children may move. Unknown top-level objects, metadata and non-whitespace
 * interstitial markup are barriers; nested headings cannot define cuts. */
static int outline_range(XmlTree *tree, size_t first, size_t stop, size_t *a, size_t *z)
{
    size_t i, prev, parent;
    if (first == NO_NODE || !tree_is(tree, first, NS_TXT "|h"))
        return 0;
    parent = tree->n[first].parent;
    if (!tree_is(tree, parent, NS_OFF "|text"))
        return 0;
    if (stop != NO_NODE && tree->n[stop].parent != parent)
        return 0;
    *a = tree->n[first].start;
    prev = *a;
    for (i = first; i != stop; i = tree->n[i].next) {
        if (i == NO_NODE || !tree_whitespace(tree, 0, prev, tree->n[i].start))
            return 0;
        if (!tree_is(tree, i, NS_TXT "|p") && !tree_is(tree, i, NS_TXT "|h") &&
            !tree_is(tree, i, NS_TXT "|list") && !tree_is(tree, i, NS_TABLE "|table") &&
            !tree_is(tree, i, NS_TXT "|section"))
            return 0;
        prev = tree->n[i].end;
    }
    *z = prev;
    return 1;
}

/* Swap complete adjacent sibling sections by their XML byte ranges.
 * No paragraph is reserialized merely because its section was moved. */
static void outline_move(Editor *editor, size_t at, int dir)
{
    Doc *doc = editor->d;
    XmlTree tree;
    Buf replacement = {0}, xml = {0};
    size_t other, end, first, second, stop, i, a, b, c, z, target = 0;
    int level = doc->b[at].heading;
    if (doc->tracked) {
        message(editor, "Tracked changes: document protected");
        return;
    }
    if (dir < 0) {
        other = at;
        while (other) {
            other--;
            if (outline_heading(&doc->b[other]) && doc->b[other].heading <= level)
                break;
        }
        if (!outline_heading(&doc->b[other]) || doc->b[other].heading != level || other == at || outline_end(doc,
                other) != at)
            goto no_sibling;
        first = other;
        second = at;
    } else {
        other = outline_end(doc, at);
        if (other == doc->n || doc->b[other].heading != level)
            goto no_sibling;
        first = at;
        second = other;
    }
    end = outline_end(doc, second);
    if (!current_tree(editor, &tree))
        return;
    first = tree_block_node(&tree, first);
    second = tree_block_node(&tree, second);
    stop = end < doc->n ? tree_block_node(&tree, end) : NO_NODE;
    if ((end < doc->n && stop == NO_NODE) || !outline_range(&tree, first, second, &a, &b) ||
        !outline_range(&tree, second, stop, &c, &z) || !tree_whitespace(&tree, 0, b, c))
        goto unsafe;
    /* Count the projected blocks in their new order, ignoring deleted
     * blocks. This includes invisible metadata before the moved range. */
    for (i = 0; i < doc->n; i++)
        if (!doc->b[i].hidden) {
            size_t pos = doc->b[i].out_start;
            if (pos < a || (dir > 0 && pos >= c && pos < z))
                target++;
            if (pos >= a && pos < z && outline_heading(&doc->b[i])) {
                size_t node = tree_block_node(&tree, i);
                if (node == NO_NODE || tree.n[node].parent != tree.n[first].parent)
                    goto unsafe;
            }
        }
    add(&replacement, tree.raw[0] + c, z - c);
    add(&replacement, tree.raw[0] + b, c - b);
    add(&replacement, tree.raw[0] + a, b - a);
    if (tree_replace(&tree, 0, a, z, replacement.s, replacement.n, &xml) && commit_structure(editor, &xml, 0,
            target))
        message(editor, "Section moved (Ctrl-Z to undo); refresh contents if needed");
    free(replacement.s);
    free(xml.s);
    tree_free(&tree);
    return;
unsafe:
    message(editor, "Section move requires adjacent top-level sibling sections; protected markup");
    free(replacement.s);
    free(xml.s);
    tree_free(&tree);
    return;
no_sibling:
    message(editor, "No adjacent sibling section at this heading level");
}

/* Modal outline uses the regular row cache. Folding is local to this view,
 * so closing it cannot hide document text or affect save/undo state. */
static void outline(Editor *editor)
{
    Doc *doc = editor->d;
    size_t *list = xmalloc(doc->n * sizeof *list), n = 0, i, sel = 0, top = 0, at = 0;
    unsigned char *folded = calloc(doc->n, 1);
    int k, height, found = 0;
    if (!folded) {
        free(list);
        message(editor, "Cannot allocate outline");
        return;
    }
    for (i = 0; i < doc->n; i++)
        if (outline_heading(&doc->b[i])) {
            if (!found || i <= editor->pos.b)
                at = i;
            found = 1;
        }
    if (!found) {
        free(list);
        free(folded);
        message(editor, "No headings; use Format > Heading level");
        return;
    }
    screenfree(editor);
    dimensions(editor);
    for (; ;) {
        Buf out = {0}, rowbuf = {0};
        int y;
        n = 0;
        sel = 0;
        for (i = 0; i < doc->n;) {
            if (!outline_heading(&doc->b[i])) {
                i++;
                continue;
            }
            if (i <= at)
                sel = n;
            list[n++] = i;
            i = folded[i] ? outline_end(doc, i) : i + 1;
        }
        at = list[sel];
        height = editor->rows - 4;
        if (sel < top)
            top = sel;
        if (sel >= top + (size_t) height)
            top = sel - height + 1;
        if (top + (size_t) height > n)
            top = n > (size_t) height ? n - height : 0;
        str(&out, "\033[?25l");
        color(editor, &rowbuf, C_BAR);
        str(&rowbuf, " Document outline");
        row(editor, &out, 0, &rowbuf);
        fmt(&rowbuf, " %lu / %lu visible headings", (unsigned long) sel + 1, (unsigned long) n);
        row(editor, &out, 1, &rowbuf);
        for (y = 0; y < height; y++) {
            size_t index = top + y;
            if (index < n) {
                Block *block = &doc->b[list[index]];
                Buf title = {0};
                size_t q;
                int indent = (block->heading - 1)*2;
                if (indent > editor->cols / 3)
                    indent = editor->cols / 3;
                color(editor, &rowbuf, index == sel ? C_SELECT : C_NORMAL);
                str(&rowbuf, " ");
                pad(&rowbuf, indent);
                /* A fold marker is present only when there is a child heading. */
                q = list[index] + 1;
                while (q < doc->n && !outline_heading(&doc->b[q]))
                    q++;
                fmt(&rowbuf, "%c H%d ", q < doc->n &&
                    doc->b[q].heading > block->heading ? (folded[list[index]] ? '+' : '-') : ' ',
                    block->heading);
                if (block->outline_label)
                    fmt(&title,"%s ",block->outline_label);
                for (q = 0; q < block->n; q++)
                    utfput(&title, block->g[q].ch == '\n' || block->g[q].ch == '\t' ? ' ' : block->g[q].ch);
                safe_text(editor, &rowbuf, title.s ? title.s : "", editor->cols - indent - 9);
                free(title.s);
            }
            row(editor, &out, y + 2, &rowbuf);
        }
        color(editor, &rowbuf, C_BAR);
        safe_text(editor, &rowbuf, " Enter jump  Left/Right fold  Home/End PgUp/PgDn", editor->cols);
        row(editor, &out, editor->rows - 2, &rowbuf);
        color(editor, &rowbuf, C_BAR);
        safe_text(editor, &rowbuf, " +/- level  P/D subtree level  U/J move  M mark  Esc", editor->cols);
        row(editor, &out, editor->rows - 1, &rowbuf);
        outall(out.s, out.n);
        free(out.s);
        k = list_mouse(key(), 3, height, top, n, &sel);
        at = list[sel];
        if (k == K_ESC || k == K_EOF || ui_action(&editor->cfg, k) == A_OUTLINE)
            break;
        if (k == K_UP && sel)
            at = list[sel - 1];
        else if (k == K_DOWN && sel + 1 < n)
            at = list[sel + 1];
        else if (k == K_HOME)
            at = list[0];
        else if (k == K_END)
            at = list[n - 1];
        else if (k == K_PGUP)
            at = list[sel > (size_t) height ? sel - height : 0];
        else if (k == K_PGDN)
            at = list[sel + (size_t) height < n ? sel + height : n - 1];
        else if (k == K_LEFT) {
            size_t q = at + 1;
            while (q < doc->n && !outline_heading(&doc->b[q]))
                q++;
            if (!folded[at] && q < doc->n && doc->b[q].heading > doc->b[at].heading)
                folded[at] = 1;
            else {
                q = sel;
                while (q) {
                    q--;
                    if (doc->b[list[q]].heading < doc->b[at].heading) {
                        at = list[q];
                        break;
                    }
                }
            }
        } else if (k == K_RIGHT)
            folded[at] = 0;
        else if (k == K_RESIZE)
            dimensions(editor);
        else if (k == '\r') {
            outline_jump(editor, at);
            break;
        } else if (k == 'm' || k == 'M') {
            outline_mark(editor, at);
            break;
        } else if (k == '+' || k == '-') {
            outline_level(editor, at, k == '+' ? 1 : -1, 0);
            break;
        } else if (k == 'p' || k == 'P' || k == 'd' || k == 'D') {
            outline_level(editor, at, k == 'p' || k == 'P' ? -1 : 1, 1);
            break;
        } else if (k == 'u' || k == 'U' || k == 'j' || k == 'J') {
            outline_move(editor, at, k == 'u' || k == 'U' ? -1 : 1);
            break;
        }
    }
    free(folded);
    free(list);
    screenfree(editor);
}

/* =====================================================================
 * Search, replacement and formatting cleanup
 * ===================================================================== */

/* Decode search strings into the same Unicode code points as document glyphs. */
static uint32_t *search_chars(const char *text, size_t *count)
{
    size_t pos = 0, len = strlen(text);
    uint32_t *chars = xmalloc((len + 1)*sizeof *chars);
    *count = 0;
    while (pos < len)
        chars[(*count)++] = utfget(text, len, &pos);
    return chars;
}

/* Search one paragraph without assuming that spans coincide with words. */
static int match_at(Editor *editor, const Block *block, size_t at, const uint32_t *needle, size_t count)
{
    size_t i;
    if (at > block->n || count > block->n - at)
        return 0;
    if (editor->search_whole &&
        ((at && (iswalnum((wint_t) block->g[at - 1].ch) || block->g[at - 1].ch == '_')) ||
            (at + count < block->n && (iswalnum((wint_t) block->g[at + count].ch) ||
                    block->g[at + count].ch == '_'))))
        return 0;
    for (i = 0; i < count; i++)
        if (editor->search_nocase ?
            towlower((wint_t) block->g[at + i].ch) != towlower((wint_t) needle[i]) :
            block->g[at + i].ch != needle[i])
            return 0;
    return 1;
}

/* Visit the suffix, later blocks, then the prefix exactly once. */
static int find_match(Editor *editor, const uint32_t *needle, size_t count, Pos start, Pos *found, int *wrapped)
{
    size_t b = start.b, i, pass, stop;
    *wrapped = 0;
    for (pass = 0; pass <= editor->d->n; pass++) {
        Block *block = &editor->d->b[b];
        i = pass == 0 ? start.p : 0;
        stop = pass == editor->d->n ? start.p : block->n;
        if (!block->hidden && !block->invisible) {
            for (; i < stop && i < block->n; i++)
                if (match_at(editor, block, i, needle, count)) {
                    found->b = b;
                    found->p = i;
                    return 1;
                }
        }
        if (++b == editor->d->n) {
            b = 0;
            *wrapped = 1;
        }
    }
    return 0;
}

/* Search from just before the caret, wrapping once if necessary. */
static int find_previous(Editor *editor, const uint32_t *needle, size_t count, Pos start, Pos *found,
    int *wrapped)
{
    size_t pass, b = start.b, i, stop;
    *wrapped = 0;
    for (pass = 0; pass <= editor->d->n; pass++) {
        Block *block = &editor->d->b[b];
        i = pass == 0 ? start.p : block->n;
        stop = pass == editor->d->n ? start.p : 0;
        if (!block->hidden && !block->invisible)
            while (i > stop) {
                i--;
                if (match_at(editor, block, i, needle, count)) {
                    found->b = b;
                    found->p = i;
                    return 1;
                }
            }
        if (!b) {
            b = editor->d->n - 1;
            *wrapped = 1;
        } else
            b--;
    }
    return 0;
}

static const char *const search_cases[] = {"Match case", "Ignore case"};
static const char *const search_words[] = {"Any substring", "Whole words"};

static void search_options(Editor *editor, FormField *fields)
{
    form_init(fields, "Case", "", "Match or ignore capitalisation.");
    form_choices(fields, search_cases, 2, editor->search_nocase);
    form_init(fields + 1, "Match", "", "Whole words exclude adjacent letters, digits and underscores.");
    form_choices(fields + 1, search_words, 2, editor->search_whole);
}

static int replace_check(FormField *fields, void *unused);

/* Prompt for or repeat a document search. */
static void find(Editor *editor, int again)
{
    char *text;
    uint32_t *needle;
    size_t count;
    Pos start = editor->pos, found;
    int wrapped;
    if (!again || !editor->search) {
        FormField fields[3];
        form_init(fields, "Find:", editor->search ? editor->search : "", "Text to find.");
        search_options(editor, fields + 1);
        if (!form_run(editor, " Find ", fields, 3, NULL, replace_check, NULL, NULL)) {
            form_free(fields, 3);
            return;
        }
        text = xs(fields[0].value.s);
        editor->search_nocase = fields[1].choice;
        editor->search_whole = fields[2].choice;
        form_free(fields, 3);
        free(editor->search);
        editor->search = text;
    } else if (again > 0 && start.p < editor->d->b[start.b].n)
        start.p++;
    needle = search_chars(editor->search, &count);
    if (again < 0 ? find_previous(editor, needle, count, start, &found, &wrapped) :
        find_match(editor, needle, count, start, &found, &wrapped)) {
        editor->mark = found;
        editor->mark.p += count;
        editor->pos = found;
        editor->selecting = 1;
        editor->typing = 0;
        editor->preferred = -1;
        message(editor, "Found%s", wrapped ? " (wrapped)" : "");
    } else
        message(editor, "Not found");
    free(needle);
}

/* Replace only uniform runs, preserving their complete style path.  Mixed
 * styles and protected XML need an explicit manual editing decision. */
static int replacement_safe(const Block *block, size_t at, size_t count, size_t new_count)
{
    size_t i;
    if (block->ro || new_count > MAX_XML / sizeof (Glyph) ||
        block->n - count > MAX_XML / sizeof (Glyph) - new_count)
        return 0;
    for (i = 1; i < count; i++)
        if (block->g[at + i].path != block->g[at].path)
            return 0;
    return 1;
}

/* Replace a single safe match while retaining its formatting. */
static void replace_at(Block *block, size_t at, size_t count, Glyph *replacement, size_t new_count)
{
    size_t i;
    unsigned path = block->g[at].path;
    for (i = 0; i < new_count; i++)
        replacement[i].path = path;
    if (count == block->n && !new_count)
        block->empty_path = path;
    glyph_delete(block, at, count);
    glyph_insert(block, at, replacement, new_count);
    block->changed = 1;
}

static int replace_check(FormField *fields, void *unused)
{
    (void) unused;
    if (!*fields[0].value.s) {
        err("Enter the text to find");
        return 0;
    }
    return -1;
}

/* The entire replace operation is one history transaction.  Replace all
 * advances past the replacement, so it never searches inserted text. */
static void replace_text(Editor *editor)
{
    char *text, *value;
    uint32_t *needle, *chars;
    Glyph *replacement;
    size_t count, new_count, i, b, at, done = 0, skipped = 0;
    Pos found, last = editor->pos;
    int all, wrapped;
    {
        static const char *const modes[] = {"Next occurrence", "All occurrences"};
        FormField fields[5];
        int ok;
        form_init(&fields[0], "Replace text", editor->search ? editor->search : "",
            "Text to find (must not be empty).");
        form_init(&fields[1], "Replace with", "", "Leave blank to delete matching text.");
        form_init(&fields[2], "Scope", modes[0], "Left / Right, Space or F4: choose next / all.");
        form_choices(&fields[2], modes, 2, 0);
        search_options(editor, fields + 3);
        ok = form_run(editor, " Find and replace ", fields, 5, NULL, replace_check, NULL, NULL);
        if (!ok) {
            form_free(fields, 5);
            return;
        }
        text = xs(fields[0].value.s);
        value = xs(fields[1].value.s);
        all = fields[2].choice;
        editor->search_nocase = fields[3].choice;
        editor->search_whole = fields[4].choice;
        form_free(fields, 5);
    }
    needle = search_chars(text, &count);
    chars = search_chars(value, &new_count);
    replacement = xmalloc((new_count + 1)*sizeof *replacement);
    for (i = 0; i < new_count; i++)
        replacement[i].ch = chars[i];
    free(chars);
    free(value);
    free(editor->search);
    editor->search = text;
    if (all) {
        for (b = 0; b < editor->d->n; b++) {
            Block *block = &editor->d->b[b];
            if (block->hidden || block->invisible)
                continue;
            for (at = 0; at < block->n;) {
                if (!match_at(editor, block, at, needle, count)) {
                    at++;
                    continue;
                }
                if (!replacement_safe(block, at, count, new_count)) {
                    skipped++;
                    at += count;
                    continue;
                }
                if (!done)
                    change(editor);
                replace_at(block, at, count, replacement, new_count);
                done++;
                at += new_count;
                last.b = b;
                last.p = at;
            }
        }
    } else if (find_match(editor, needle, count, editor->pos, &found, &wrapped)) {
        Block *block = &editor->d->b[found.b];
        if (replacement_safe(block, found.p, count, new_count)) {
            change(editor);
            replace_at(block, found.p, count, replacement, new_count);
            last = found;
            last.p += new_count;
            done = 1;
        } else {
            skipped = 1;
            last = found;
        }
    }
    editor->pos = last;
    editor->selecting = editor->typing = editor->group = 0;
    editor->preferred = -1;
    message(editor, "Replaced %lu; skipped %lu (protected/mixed formatting)",
        (unsigned long) done, (unsigned long) skipped);
    free(needle);
    free(replacement);
}

/* ASCII code/identifier boundaries are not prose word boundaries. */
static int spell_identifier(uint32_t c)
{
    return (c >= '0' && c <= '9') || c == '_';
}

/* Preserve capitalisation in ASCII suggestions without changing dictionary
 * lookup semantics. Manual replacements always use exactly the typed value. */
static void spell_case(char *suggestion, const char *original)
{
    size_t i;
    int all = 1;
    if (original[0] < 'A' || original[0] > 'Z')
        return;
    for (i = 0; original[i]; i++)
        if (original[i] >= 'a' && original[i] <= 'z')
            all = 0;
    for (i = 0; suggestion[i] && (!i || all); i++)
        if (suggestion[i] >= 'a' && suggestion[i] <= 'z')
            suggestion[i] -= 'a' - 'A';
}

/* Two footer lines keep the selected word visible in its original paragraph,
 * while offering suggestions and explicit keyboard controls. */
static int spell_choice(Editor *editor, const char *word,
    char suggestions[SPELL_SUGGESTIONS][SPELL_WORD_MAX + 1], size_t count)
{
    int k;
    for (; ;) {
        Buf out = {0}, line = {0};
        size_t i;
        render(editor);
        fmt(&line, "Spell: %s", word);
        for (i = 0; i < count; i++) {
            if (line.n + strlen(suggestions[i]) + 4 > (size_t)(editor->cols - 2))
                break;
            fmt(&line, "  %lu:%s", (unsigned long) i + 1, suggestions[i]);
        }
        if (!count)
            str(&line, "  (no suggestion)");
        fmt(&out, "\033[%d;1H", editor->rows - 1);
        color(editor, &out, C_BAR);
        str(&out, "\033[2K ");
        safe_text(editor, &out, line.s, editor->cols - 2);
        fmt(&out, "\033[%d;1H", editor->rows);
        color(editor, &out, C_NORMAL);
        str(&out, "\033[2K ");
        safe_text(editor, &out, i ? "1-3 choose R replace Enter skip I ignore Esc" :
            "R replace Enter skip I ignore Esc stop", editor->cols - 2);
        outall(out.s, out.n);
        free(out.s);
        free(line.s);
        free(editor->screen[editor->rows - 2]);
        free(editor->screen[editor->rows - 1]);
        editor->screen[editor->rows - 2] = editor->screen[editor->rows - 1] = NULL;
        k = key();
        if (k == K_EOF || k == K_ESC || k == CTRL('G') || k == '\r' || k == '\n' ||
            k == 'r' || k == 'R' || k == 'i' || k == 'I' ||
            (k >= '1' && k < '1' + (int) i))
            return k;
    }
}

/* Spell-check the live document, never its saved ZIP. Use the normal undo
 * transaction and conservative replace primitive for each accepted change.
 * Ignore-all is session scoped; no personal data or dictionary is written. */
static void spell_check(Editor *editor)
{
    SpellDict dict;
    char *ignored[256];
    size_t ni = 0, b, a, z, i, corrected = 0, skipped = 0, flagged = 0;
    int cancelled = 0, visited = 0;
    Pos original = editor->pos;
    if (editor->d->tracked) {
        message(editor, "Tracked-change document is read-only");
        return;
    }
    if (!spell_load(&dict, editor->cfg.spell_dictionary)) {
        message(editor, "%s", error_msg);
        return;
    }
    message(editor, "Spell checking %lu dictionary words...", (unsigned long) dict.count);
    render(editor);
    for (b = 0; b < editor->d->n && !cancelled && !stop_flag; b++) {
        Block *block = &editor->d->b[b];
        if (block->hidden || block->invisible || block->ro)
            continue;
        for (a = 0; a < block->n && !stop_flag; a = z) {
            Buf word = {0};
            char *normalized, *replacement = NULL;
            char suggestions[SPELL_SUGGESTIONS][SPELL_WORD_MAX + 1];
            size_t count;
            int k, protected = 0;
            if (!spell_letter(block->g[a].ch)) {
                z = a + 1;
                continue;
            }
            z = a + 1;
            while (z < block->n && (spell_letter(block->g[z].ch) ||
                    (spell_apostrophe(block->g[z].ch) && z + 1 < block->n &&
                        spell_letter(block->g[z + 1].ch))))
                z++;
            if (z - a < 2 || z - a > SPELL_WORD_MAX ||
                (a && spell_identifier(block->g[a - 1].ch)) ||
                (z < block->n && spell_identifier(block->g[z].ch)))
                continue;
            for (i = a; i < z; i++) {
                if (path_atom(editor->d, block->g[i].path)) {
                    protected = 1;
                    break;
                }
                utfput(&word, block->g[i].ch);
            }
            if (protected) {
                free(word.s);
                continue;
            }
            normalized = spell_key(word.s);
            if (!normalized || spell_has(&dict, normalized))
                goto next_word;
            for (i = 0; i < ni; i++)
                if (!strcmp(normalized, ignored[i]))
                    break;
            if (i < ni)
                goto next_word;
            if (!replacement_safe(block, a, z - a, 0)) {
                skipped++;
                goto next_word;
            }
            flagged++;
            visited = 1;
            editor->pos.b = editor->mark.b = b;
            editor->pos.p = a;
            editor->mark.p = z;
            editor->selecting = 1;
            editor->typing = editor->group = 0;
            editor->preferred = -1;
            count = spell_suggest(&dict, normalized, suggestions);
            for (i = 0; i < count; i++)
                spell_case(suggestions[i], word.s);
            k = spell_choice(editor, word.s, suggestions, count);
            if (k == K_EOF || k == K_ESC || k == CTRL('G')) {
                cancelled = 1;
                goto next_word;
            }
            if (k == 'i' || k == 'I') {
                if (ni < sizeof ignored / sizeof ignored[0])
                    ignored[ni++] = xs(normalized);
                goto next_word;
            }
            if (k == 'r' || k == 'R')
                replacement = prompt(editor, "Replace word with: ", word.s);
            else if (k >= '1' && k < '1' + (int) count)
                replacement = xs(suggestions[k - '1']);
            if (replacement && *replacement && strcmp(replacement, word.s)) {
                uint32_t *chars;
                Glyph *glyph;
                size_t length;
                chars = search_chars(replacement, &length);
                if (length && replacement_safe(block, a, z - a, length)) {
                    glyph = xmalloc(length * sizeof *glyph);
                    for (i = 0; i < length; i++)
                        glyph[i].ch = chars[i];
                    change(editor);
                    replace_at(block, a, z - a, glyph, length);
                    free(glyph);
                    z = a + length;
                    editor->pos.p = z;
                    editor->selecting = 0;
                    corrected++;
                } else
                    skipped++;
                free(chars);
            }
            free(replacement);
next_word:
            free(normalized);
            free(word.s);
            if (cancelled)
                break;
        }
    }
    for (i = 0; i < ni; i++)
        free(ignored[i]);
    spell_free(&dict);
    if (!visited)
        editor->pos = original;
    editor->selecting = editor->typing = editor->group = 0;
    editor->preferred = -1;
    message(editor, "Spell %s: %lu flagged, %lu corrected, %lu mixed/protected skipped",
        cancelled || stop_flag ? "stopped" : "complete",
        (unsigned long) flagged, (unsigned long) corrected, (unsigned long) skipped);
}

/* Select visible document content; destructive edits still use range_safe. */
static void select_all(Editor *editor)
{
    size_t first = 0, last = editor->d->n - 1;
    while (first < last && (editor->d->b[first].hidden || editor->d->b[first].invisible))
        first++;
    while (last > first && (editor->d->b[last].hidden || editor->d->b[last].invisible))
        last--;
    editor->mark.b = first;
    editor->mark.p = 0;
    editor->pos.b = last;
    editor->pos.p = editor->d->b[last].n;
    editor->selecting = 1;
    editor->typing = editor->group = 0;
    editor->preferred = -1;
    message(editor, "Document selected (Delete confirms protected chunks)");
}

/* Canonicalize complete paragraphs intersecting the selection; if no mark,
 * operate on the current paragraph. Preserve the mark and caret on success. */
static void canonicalize(Editor *editor)
{
    XmlTree tree;
    Buf xml = {0};
    Pos position, z, old = editor->pos, mark = editor->mark;
    int selecting = editor->selecting;
    size_t merged;
    if (!selection(editor, &position, &z))
        position = z = editor->pos;
    else if (z.b > position.b && z.p == 0)
        z.b--;
    if (editor->d->tracked) {
        message(editor, "Tracked changes: document protected");
        return;
    }
    if (!current_tree(editor, &tree))
        return;
    merged = struct_canonicalize(editor->d, &tree, position.b, z.b, &xml);
    if (!merged)
        message(editor, "Canonicalize: no safely mergeable spans");
    else if (commit_structure(editor, &xml, 0, old.b)) {
        if (old.b < editor->d->n) {
            editor->pos = old;
            if (editor->pos.p > editor->d->b[old.b].n)
                editor->pos.p = editor->d->b[old.b].n;
        }
        if (selecting && mark.b < editor->d->n && mark.p <= editor->d->b[mark.b].n) {
            editor->selecting = selecting;
            editor->mark = mark;
        }
        message(editor, "Canonicalize: merged %lu redundant spans", (unsigned long) merged);
    }
    free(xml.s);
    tree_free(&tree);
}

/* Follow automatic-style parents to a named style or to the default.
 * Missing/cyclic references are not guessed at. */
static const char *clear_base(Doc *doc, const char *name, const char *family)
{
    int depth = 0;
    Style *style;
    while (*name) {
        style = style_find(doc, name, family);
        if (!style || depth++ >= 64)
            return NULL;
        if (!style->automatic)
            return style->name;
        name = style->parent;
    }
    return "";
}

/* Map each original path once; preserve named layers and their ordering. */
static unsigned clear_path(Doc *doc, unsigned path, unsigned *map, size_t count)
{
    unsigned parent;
    const char *name, *old;
    Buf buffer = {0};
    if (!path)
        return 0;
    if (path >= count)
        return (unsigned) - 1;
    if (map[path] != (unsigned) - 2)
        return map[path];
    parent = clear_path(doc, doc->paths[path].parent, map, count);
    old = doc->paths[path].name;
    name = clear_base(doc, old, "text");
    if (parent == (unsigned) - 1 || !name)
        return map[path] = (unsigned) - 1;
    if (!*name)
        return map[path] = parent;
    if (parent == doc->paths[path].parent && !strcmp(old, name))
        return map[path] = path;
    str(&buffer, "<text:span xmlns:text=\"" NS_TXT "\" text:style-name=\"");
    escxml(&buffer, name);
    str(&buffer, "\">");
    map[path] = pathadd(doc, parent, buffer.s, "</text:span>", name);
    free(buffer.s);
    return map[path];
}

/* Paragraph-level overrides are cleared for complete selected paragraphs;
 * partial selections clear only character formatting within the selection. */
static void clear_format(Editor *editor)
{
    Doc *doc = editor->d;
    Pos position, z;
    size_t i, j, lo, hi, count = doc->np, changed = 0;
    unsigned *map = xmalloc((count + 1)*sizeof *map);
    int marked = selection(editor, &position, &z), pass;
    History history;
    Snapshot snap;
    memset(&history, 0, sizeof history);
    if (!marked) {
        position.b = z.b = editor->pos.b;
        position.p = 0;
        z.p = doc->b[z.b].n;
    }
    for (i = 0; i < count; i++)
        map[i] = (unsigned) - 2;
    for (pass = 0; pass < 2; pass++) {
        for (i = position.b; i <= z.b; i++) {
            Block *block = &doc->b[i];
            const char *base = block->style;
            unsigned path;
            int whole;
            if (block->hidden || block->invisible)
                continue;
            lo = i == position.b ? position.p : 0;
            hi = i == z.b ? z.p : block->n;
            if (marked && i == z.b && i != position.b && hi == 0)
                continue;
            whole = lo == 0 && hi == block->n;
            if (block->ro || doc->tracked)
                goto protected;
            if (whole) {
                base = clear_base(doc, block->style, "paragraph");
                if (!base || (!block->style_safe && strcmp(base, block->style)))
                    goto protected;
            }
            if (!pass) {
                if (strcmp(base, block->style))
                    changed++;
                if (whole && !block->n) {
                    path = clear_path(doc, block->empty_path, map, count);
                    if (path == (unsigned) - 1)
                        goto protected;
                    if (path != block->empty_path)
                        changed++;
                }
                for (j = lo; j < hi; j++) {
                    path = clear_path(doc, block->g[j].path, map, count);
                    if (path == (unsigned) - 1)
                        goto protected;
                    if (path != block->g[j].path)
                        changed++;
                }
            } else {
                if (strcmp(base, block->style))
                    doc_restyle(doc, i, base, block->heading);
                if (whole && !block->n) {
                    path = clear_path(doc, block->empty_path, map, count);
                    if (path != block->empty_path) {
                        block->empty_path = path;
                        block->changed = 1;
                    }
                }
                for (j = lo; j < hi; j++) {
                    path = clear_path(doc, block->g[j].path, map, count);
                    if (path != block->g[j].path) {
                        block->g[j].path = path;
                        block->changed = 1;
                    }
                }
            }
        }
        if (!pass) {
            if (!changed) {
                message(editor, "No direct formatting to clear");
                goto done;
            }
            push(editor, &history);
            if (!history.n) {
                message(editor, "Document too large for reversible formatting edit");
                goto done;
            }
            snap = history.a[0];
            while (editor->undo.n && (editor->undo.n == 32 ||
                    editor->undo.bytes + snap.bytes > 4 * 1024 * 1024))
                dropfirst(&editor->undo);
            editor->undo.a[editor->undo.n++] = snap;
            editor->undo.bytes += snap.bytes;
            history.n = 0;
            histfree(&editor->redo);
            editor->rev = ++editor->clock;
            editor->layout_dirty = 1;
            editor->typing = editor->group = 0;
        }
    }
    message(editor, "Direct formatting cleared (Ctrl-Z to undo)");
    goto done;
protected:
    message(editor, "Clear formatting: protected content or unresolved style; no changes made");
done:
    free(map);
    histfree(&history);
}

/* Count whitespace-delimited words and Unicode code points in the visible
 * text projection, not in opaque objects or XML metadata. */
static void statistics(Editor *editor)
{
    size_t b, i, first, last, words = 0, characters = 0, paragraphs = 0;
    Pos position, z;
    int marked = selection(editor, &position, &z), in_word;
    if (!marked) {
        position.b = 0;
        position.p = 0;
        z.b = editor->d->n - 1;
        z.p = editor->d->b[z.b].n;
    }
    for (b = position.b; b <= z.b; b++) {
        Block *block = &editor->d->b[b];
        if (block->hidden || block->invisible || (!block->heading && strcmp(block->label, "p")))
            continue;
        first = b == position.b ? position.p : 0;
        last = b == z.b ? z.p : block->n;
        paragraphs++;
        in_word = 0;
        for (i = first; i < last; i++) {
            uint32_t ch = block->g[i].ch;
            int space = ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == 0xa0 ||
                iswspace((wint_t) ch);
            characters++;
            if (!space && !in_word)
                words++;
            in_word = !space;
        }
    }
    /* Use a modal rather than the transient status line. Redraw on resize
     * only; consume all input until dismissal, leaving the selection intact. */
    for (; ;) {
        Buf out = {0}, line = {0};
        const char *labels[] = {"Words:", "Characters:", "Paragraphs:"};
        unsigned long counts[3];
        int x, y, w, k, j, button;
        counts[0] = (unsigned long) words;
        counts[1] = (unsigned long) characters;
        counts[2] = (unsigned long) paragraphs;
        dimensions(editor);
        w = editor->cols < 38 ? editor->cols - 2 : 36;
        x = (editor->cols - w) / 2 + 1;
        y = (editor->rows - 6) / 2 + 1;
        button = x + (w - 6) / 2;
        str(&out, "\033[?25l");
        color(editor, &out, C_MENU);
        box_rule(editor, &out, x, y, w, 'l', 'k', w < 25 ?
            (marked ? " Selection stats " : " Document stats ") :
            (marked ? " Selection statistics " : " Document statistics "));
        for (j = 0; j < 3; j++) {
            fmt(&out, "\033[%d;%dH", y + j + 1, x);
            line_art(editor, &out, 'x', 1);
            fmt(&line, " %-12s %lu", labels[j], counts[j]);
            safe_text(editor, &out, line.s, w - 2);
            pad(&out, w - 2 - (int) line.n);
            line_art(editor, &out, 'x', 1);
            line.n = 0;
        }
        free(line.s);
        fmt(&out, "\033[%d;%dH", y + 4, x);
        line_art(editor, &out, 'x', 1);
        pad(&out, button - x - 1);
        color(editor, &out, C_MENU_SEL);
        str(&out, "[ OK ]");
        color(editor, &out, C_MENU);
        pad(&out, x + w - 1 - button - 6);
        line_art(editor, &out, 'x', 1);
        box_rule(editor, &out, x, y + 5, w, 'm', 'j', NULL);
        color(editor, &out, C_NORMAL);
        outall(out.s, out.n);
        free(out.s);
        for (; ;) {
            k = key();
            if (k == K_RESIZE || k == K_ESC || k == K_EOF || k == '\r' || k == '\n' || k == ' ')
                break;
            if (k == K_MOUSE && !mouse.release && !mouse.motion && !mouse.wheel &&
                mouse.button == 0 && mouse.y == y + 4 && mouse.x >= button && mouse.x < button + 6)
                break;
        }
        if (k != K_RESIZE)
            break;
        screenfree(editor);
        render(editor);
    }
    screenfree(editor);
}

/* A paragraph selection ending at column zero does not include that final
 * paragraph. Preflight the entire selection before modifying any block. */
static int paragraph_range(Editor *editor, size_t *first, size_t *last)
{
    Pos position, z;
    size_t i;
    Block *block;
    if (!selection(editor, &position, &z))
        position = z = editor->pos;
    *first = position.b;
    *last = z.b;
    if (z.b > position.b && !z.p)
        (*last)--;
    for (i = *first; i <= *last; i++) {
        block = &editor->d->b[i];
        if (block->hidden || block->invisible)
            continue;
        if (block->ro || !block->style_safe) {
            message(editor, "Selection includes protected paragraphs");
            return 0;
        }
    }
    return 1;
}

/* Apply a paragraph style and/or semantic heading level in one undo step.
 * NULL style and negative level preserve the corresponding property. */
static int apply_para_style(Editor *editor, const char *name, int level)
{
    size_t a, z, i;
    int modified = 0;
    Block *block;
    if (!paragraph_range(editor, &a, &z))
        return 0;
    for (i = a; i <= z; i++) {
        block = &editor->d->b[i];
        if (block->hidden || block->invisible)
            continue;
        if ((name && strcmp(name, block->style)) || (level >= 0 && level != block->heading))
            modified = 1;
    }
    if (modified) {
        change(editor);
        for (i = a; i <= z; i++) {
            block = &editor->d->b[i];
            if (block->hidden || block->invisible)
                continue;
            if ((name && strcmp(name, block->style)) || (level >= 0 && level != block->heading))
                doc_restyle(editor->d, i, name ? name : block->style, level >= 0 ? level : block->heading);
        }
    }
    editor->typing = editor->selecting = 0;
    editor->preferred = -1;
    return 1;
}

/* =====================================================================
 * Document authoring and shared formatting
 * ===================================================================== */

/* Change the semantic heading level of the current paragraph. */
static void heading_level(Editor *editor)
{
    char initial[16], *v, *end;
    long level;
    snprintf(initial, sizeof initial, "%d", editor->d->b[editor->pos.b].heading);
    v = prompt_line(editor, "Outline level (0 = body, 1-10): ", initial);
    if (!v)
        return;
    level = strtol(v, &end, 10);
    if (end == v || *end || level < 0 || level > 10)
        message(editor, "Choose a heading level from 0 to 10");
    else if (apply_para_style(editor, NULL, (int) level))
        message(editor, "Heading level changed");
    free(v);
}

/* Choose a style for the requested formatting scope. */
static void pick_style(Editor *editor)
{
    const char **names;
    size_t i, j, n = 3, sel = 0, top = 0;
    int k, h;
    const char *name;
    if (!editable(editor))
        return;
    if (!editor->d->b[editor->pos.b].style_safe) {
        message(editor, "Paragraph has protected attributes; style unchanged");
        return;
    }
    names = xmalloc((editor->d->ns + 3)*sizeof *names);
    names[0] = "Default body paragraph";
    names[1] = "Heading 1";
    names[2] = "Heading 2";
    for (i = 0; i < editor->d->ns; i++) {
        Style *s = &editor->d->styles[i];
        if (!style_in_source(editor->d, s) || strcmp(s->family, "paragraph") || !*s->name || style_find(editor->d, s->name,
                "paragraph") != s)
            continue;
        for (j = 3; j < n; j++)
            if (!strcmp(names[j], s->name))
                break;
        if (j == n)
            names[n++] = s->name;
    }
    for (; ;) {
        Buf buffer = {0};
        int y, height = editor->rows - 4;
        if (sel < top)
            top = sel;
        if (sel >= top + (size_t) height)
            top = sel - height + 1;
        modal_title(editor, &buffer, "Paragraph styles");
        for (y = 0; y < height && top + (size_t) y < n; y++) {
            size_t k2 = top + y;
            fmt(&buffer, "\033[%d;3H", y + 3);
            if (k2 == sel)
                color(editor, &buffer, C_SELECT);
            safe_text(editor, &buffer, k2 >= 3 ? style_display(editor->d, names[k2], "paragraph") : names[k2],
                editor->cols - 5);
            color(editor, &buffer, C_NORMAL);
        }
        fmt(&buffer, "\033[%d;2H", editor->rows);
        safe_text(editor, &buffer, "Up/Down   Enter Apply   Esc Cancel", editor->cols - 2);
        outall(buffer.s, buffer.n);
        free(buffer.s);
        k = list_mouse(key(), 3, height, top, n, &sel);
        if (k == K_ESC || k == K_EOF)
            break;
        if (k == K_UP && sel)
            sel--;
        else if (k == K_DOWN && sel + 1 < n)
            sel++;
        else if (k == K_RESIZE)
            dimensions(editor);
        else if (k == '\r' || k == '\n') {
            h = sel == 1 ? 1 : sel == 2 ? 2 : 0;
            name = sel >= 3 ? names[sel] : "";
            if (h) {
                const char *pref = h == 1 ? "Heading_20_1" : "Heading_20_2";
                for (j = 3; j < n; j++)
                    if (!strcmp(names[j], pref)) {
                        name = names[j];
                        break;
                    }
            }
            if (apply_para_style(editor, name, sel >= 3 ? -1 : h))
                message(editor, "Paragraph style applied");
            break;
        }
    }
    free(names);
    screenfree(editor);
}

/* Obtain the current value of a formatting property. */
static const char *valueof(const Resolved *resolved)
{
    return *resolved->display ? resolved->display : resolved->value ? resolved->value : "(unspecified)";
}

/* Choose the inline formatting path for property inspection. */
static unsigned inspect_path(Editor *editor)
{
    Block *block = &editor->d->b[editor->pos.b];
    if (editor->typing)
        return editor->path;
    return block->n ? block->g[editor->pos.p < block->n ? editor->pos.p : block->n - 1].path : 0;
}

/* Publish a preflight snapshot as one undo step. Unlike a keystroke,
 * a multi-paragraph operation must be reversible or not run at all. */
static void publish_format_history(Editor *editor, History *history)
{
    Snapshot snap = history->a[0];
    while (editor->undo.n && (editor->undo.n == 32 || editor->undo.bytes + snap.bytes > 4*1024*1024))
        dropfirst(&editor->undo);
    editor->undo.a[editor->undo.n++] = snap;
    editor->undo.bytes += snap.bytes;
    history->n = 0;
    histfree(&editor->redo);
    editor->rev = ++editor->clock;
    editor->layout_dirty = 1;
    editor->typing = editor->group = 0;
}

/* Apply the same direct property to the visible touched paragraphs.
 * Cache the newly generated style per original style, so a large selection
 * with one style does not clone/parse the document once per paragraph.
 * Roll back the entire projection if any paragraph cannot be edited. */
static int apply_para_property(Editor *editor, int id, const char *value, int marked)
{
    Doc *doc = editor->d;
    History history = {0};
    size_t a, z, i, ns = doc->ns, count = 0;
    char **cache;
    if (doc->tracked) {
        message(editor, "Tracked changes: document protected");
        return 0;
    }
    if (marked) {
        if (!paragraph_range(editor, &a, &z))
            return 0;
    } else {
        a = z = editor->pos.b;
        if (!editable(editor) || !doc->b[a].style_safe) {
            message(editor, "Protected paragraph");
            return 0;
        }
    }
    push(editor, &history);
    if (!history.n) {
        message(editor, "Document too large for reversible formatting edit");
        return 0;
    }
    cache = calloc(ns + 1, sizeof *cache);
    if (!cache) {
        histfree(&history);
        message(editor, "Out of memory");
        return 0;
    }
    for (i = a; i <= z; i++) {
        Block *b = &doc->b[i];
        Style *base;
        size_t key;
        if (b->hidden || b->invisible)
            continue;
        base = *b->style ? style_find(doc, b->style, "paragraph") : NULL;
        if (*b->style && !base) {
            err("Unresolved paragraph style; no changes made");
            goto rollback;
        }
        key = base ? (size_t)(base - doc->styles) : ns;
        if (key <= ns && cache[key]) {
            if (strcmp(b->style, cache[key]) && !doc_restyle(doc, i, cache[key], b->heading)) {
                err("Protected paragraph");
                goto rollback;
            }
        } else {
            if (!style_edit_para(doc, i, id, value))
                goto rollback;
            if (key <= ns)
                cache[key] = xs(b->style);
        }
        if (strcmp(b->style, history.a[0].b[i].style))
            count++;
    }
    if (count) {
        publish_format_history(editor, &history);
        if (value)
            message(editor, "Property applied locally; named style preserved (%lu paragraph%s)",
                (unsigned long) count, count == 1 ? "" : "s");
        else
            message(editor, "Property reset to inherit (%lu paragraph%s)", (unsigned long) count,
                count == 1 ? "" : "s");
    } else {
        message(editor, value ? "Property already set" : "Property already inherited or supplied by a named style");
    }
    goto done;
rollback:
    for (i = 0; i < doc->n; i++)
        block_free(&doc->b[i]);
    free(doc->b);
    doc->b = history.a[0].b;
    doc->n = doc->cap = history.a[0].n;
    history.n = 0;
    message(editor, "%s; no paragraphs changed", error_msg);
    count = 0;
done:
    for (i = 0; i <= ns; i++)
        free(cache[i]);
    free(cache);
    histfree(&history);
    return count != 0;
}

/* Preflight and remap all inline paths before changing any marked text.
 * The same reset operation also works on the current typing style. */
static int reset_character_property(Editor *editor, int id)
{
    Doc *doc = editor->d;
    Block *block = &doc->b[editor->pos.b];
    Pos a, z;
    size_t i, j, lo, hi, n = doc->np;
    unsigned *map, old, next;
    int changed = 0;
    if (!editable(editor) || doc->tracked)
        return 0;
    if (propdefs[id].para) {
        message(editor, "Paragraph property - switch to paragraph scope");
        return 0;
    }
    if (!selection(editor, &a, &z)) {
        old = inspect_path(editor);
        if (!block->n || editor->typing) {
            if (!style_reset_char(doc, old, id, &next)) {
                message(editor, "%s", error_msg);
                return 0;
            }
            editor->path = next;
            editor->typing = 1;
            message(editor, "Property inherited for typing");
            return 1;
        }
        a.b = z.b = editor->pos.b;
        a.p = editor->pos.p < block->n ? editor->pos.p : block->n - 1;
        z.p = a.p + 1;
        while (a.p && block->g[a.p - 1].path == old)
            a.p--;
        while (z.p < block->n && block->g[z.p].path == old)
            z.p++;
    }
    map = xmalloc(n*sizeof *map);
    for (i = 0; i < n; i++)
        map[i] = (unsigned) - 1;
    for (i = a.b; i <= z.b; i++) {
        block = &doc->b[i];
        if (block->hidden || block->invisible)
            continue;
        lo = i == a.b ? a.p : 0;
        hi = i == z.b ? z.p : block->n;
        if (lo == hi)
            continue;
        if (block->ro) {
            err("Selection includes protected structure");
            goto fail;
        }
        for (j = lo; j < hi; j++) {
            old = block->g[j].path;
            if (old >= n) {
                err("Invalid character path");
                goto fail;
            }
            if (map[old] == (unsigned) - 1) {
                if (!style_reset_char(doc, old, id, &next))
                    goto fail;
                map[old] = next;
            }
            if (map[old] != old)
                changed = 1;
        }
    }
    if (changed) {
        History history = {0};
        push(editor, &history);
        if (!history.n) {
            err("Document too large for reversible formatting edit");
            goto fail;
        }
        publish_format_history(editor, &history);
        for (i = a.b; i <= z.b; i++) {
            block = &doc->b[i];
            if (block->hidden || block->invisible)
                continue;
            lo = i == a.b ? a.p : 0;
            hi = i == z.b ? z.p : block->n;
            for (j = lo; j < hi; j++) {
                old = block->g[j].path;
                if (map[old] != old) {
                    block->g[j].path = map[old];
                    block->changed = 1;
                }
            }
        }
        message(editor, "Property reset to inherit; named style preserved");
    } else
        message(editor, "Property already inherited or supplied by a named style");
    free(map);
    return changed;
fail:
    message(editor, "%s; no text changed", error_msg);
    free(map);
    return 0;
}

/* Apply a property in the selected formatting scope. */
static int apply_property(Editor *editor, int charscope, int id, const char *v)
{
    Doc *doc = editor->d;
    Block *block = &doc->b[editor->pos.b];
    Pos position, z;
    size_t i, j;
    if (!charscope)
        return apply_para_property(editor, id, v, 1);
    if (!v)
        return reset_character_property(editor, id);
    if (!editable(editor))
        return 0;
    {
        if (propdefs[id].para) {
            message(editor, "Paragraph property - switch to paragraph scope");
            return 0;
        }
        if (!selection(editor, &position, &z)) {
            unsigned path = inspect_path(editor);
            if (!block->n) {
                editor->path = style_edit_char(doc, path, id, v);
                editor->typing = 1;
                return 1;
            }
            position.b = z.b = editor->pos.b;
            position.p = editor->pos.p < block->n ? editor->pos.p : block->n - 1;
            z.p = position.p + 1;
            while (position.p && block->g[position.p - 1].path == path)
                position.p--;
            while (z.p < block->n && block->g[z.p].path == path)
                z.p++;
        }
        for (i = position.b; i <= z.b; i++)
            if (!doc->b[i].hidden && !doc->b[i].invisible && doc->b[i].ro) {
                message(editor, "Selection includes protected structure");
                return 0;
            }
        change(editor);
        for (i = position.b; i <= z.b; i++) {
            unsigned old = (unsigned) - 1, newpath = 0;
            block = &doc->b[i];
            if (block->hidden || block->invisible)
                continue;
            for (j = i == position.b ? position.p : 0; j < (i == z.b ? z.p : block->n); j++) {
                if (block->g[j].path != old) {
                    old = block->g[j].path;
                    newpath = style_edit_char(doc, old, id, v);
                }
                block->g[j].path = newpath;
            }
            block->changed = 1;
        }
        editor->typing = 0;
    }
    message(editor, "Property applied locally; named style preserved");
    return 1;
}

/* A manual page break is a paragraph property, not a printable glyph.
 * Toggle the break before the current paragraph without changing its text. */
static void page_break(Editor *editor)
{
    Block *block = &editor->d->b[editor->pos.b];
    Resolved resolved = style_resolve(editor->d, block, 0, P_BREAK);
    int on = resolved.value && !strcmp(resolved.value, "page");
    if (block->list != NO_NODE || block->table != NO_NODE) {
        message(editor, "Page break requires an ordinary paragraph or heading");
        return;
    }
    if (apply_para_property(editor, P_BREAK, on ? "auto" : "page", 0))
        message(editor, on ? "Page break removed" : "Page break before paragraph");
}

/* Existing links are edited lexically, leaving all other attributes and
 * inline content intact. A paragraph with several links is ambiguous;
 * the structure view can select the exact hyperlink instead. */
static void edit_link_target(Editor *editor)
{
    XmlTree tree;
    Buf xml = {0};
    size_t para, i, link = NO_NODE;
    const char *old;
    char *url;
    if (!current_tree(editor, &tree))
        return;
    para = tree_block_node(&tree, editor->pos.b);
    if (para == NO_NODE) {
        message(editor, "No editable hyperlink here");
        goto done;
    }
    for (i = para + 1; i < tree.count && tree.n[i].depth > tree.n[para].depth; i++) {
        if (!tree_is(&tree, i, NS_TXT "|a"))
            continue;
        if (link != NO_NODE) {
            message(editor, "Several links: choose the exact link in ODT structure");
            goto done;
        }
        link = i;
    }
    if (link == NO_NODE || !(old = xml_attr(&tree.n[link], NS_XLINK "|href"))) {
        message(editor, "No editable hyperlink here");
        goto done;
    }
    {
        FormField fields[2];
        XmlNode *n = &tree.n[link];
        size_t child = n->first;
        int simple = child != NO_NODE && child == n->last &&
            tree.n[child].kind == XN_TEXT && !tree.n[child].truncated &&
            tree.n[child].start == n->open_end && tree.n[child].end == n->close_start;
        const char *label = simple ? tree.n[child].value : "";
        int changed;
        form_init(&fields[0], "Hyperlink target", old, "URL or other ODF link target.");
        form_init(&fields[1], "Link text", label, "Visible text of this simple link.");
        if (form_run(editor, " Edit hyperlink ", fields, simple ? 2 : 1,
                simple ? "Edit destination and visible text." : "Complex label preserved.", NULL, NULL, NULL)) {
            url = fields[0].value.s;
            changed = simple && strcmp(label, fields[1].value.s);
            if (!*url || (simple && !*fields[1].value.s))
                message(editor, "Link target and text must not be empty");
            else if (changed || strcmp(old, url)) {
                if (tree_patch_attribute(&tree, link, NS_XLINK "|href", url, &xml)) {
                    if (changed) {
                        Buf replacement = {0};
                        size_t delta = xml.n - tree.len[n->part];
                        size_t start = n->open_end + delta, end = n->close_start + delta;
                        add(&replacement, xml.s, start);
                        escxml(&replacement, fields[1].value.s);
                        add(&replacement, xml.s + end, xml.n - end);
                        free(xml.s);
                        xml = replacement;
                    }
                    if (commit_structure(editor, &xml, 0, editor->pos.b))
                        message(editor, "Hyperlink updated");
                } else
                    message(editor, "Cannot safely update hyperlink");
            }
        }
        form_free(fields, 2);
    }
done:
    free(xml.s);
    tree_free(&tree);
}

static int link_check(FormField *fields, void *unused)
{
    (void) unused;
    if (!*fields[0].value.s) {
        err("Enter a hyperlink target");
        return 0;
    }
    return -1;
}

/* Insert one simple hyperlink as a structural revision. For now linked
 * paragraphs remain protected by the reader; do not pretend generic span
 * editing can preserve arbitrary hyperlink attributes or boundaries. */
static void hyperlink(Editor *editor)
{
    Doc *doc = editor->d;
    Block *block = &doc->b[editor->pos.b], old, tmp;
    Pos position, z;
    Buf buffer = {0}, xml = {0};
    char *url, *label = NULL;
    size_t j, k = 0, n = 0;
    unsigned path, link;
    int marked = selection(editor, &position, &z);
    if (block->ro) {
        edit_link_target(editor);
        return;
    }
    if (!marked)
        position = z = editor->pos;
    if (position.b != z.b || !block->style_safe) {
        message(editor, "Link requires a single editable paragraph");
        return;
    }
    path = marked ? block->g[position.p].path : curpath(editor);
    for (j = position.p; j < z.p; j++)
        if (block->g[j].path != path || block->g[j].ch == '\n' || block->g[j].ch == '\t') {
            message(editor, "Link requires a single formatting run without line breaks");
            return;
        }
    {
        FormField fields[2];
        int ok;
        form_init(&fields[0], "Hyperlink target", "", "URL or other ODF link target, e.g. https://example.org");
        form_init(&fields[1], "Link text", "", "Leave blank to use the target as the visible text.");
        ok = form_run(editor, " Insert hyperlink ", fields, marked ? 1 : 2,
            marked ? "Marked text will become the link label." : NULL, link_check, NULL, NULL);
        if (!ok) {
            form_free(fields, 2);
            return;
        }
        url = xs(fields[0].value.s);
        if (!marked)
            label = xs(*fields[1].value.s ? fields[1].value.s : url);
        form_free(fields, 2);
    }
    str(&buffer, "<text:a xmlns:text=\"" NS_TXT "\" xmlns:xlink=\"" NS_XLINK "\" xlink:type=\"simple\" xlink:href=\"");
    escxml(&buffer, url);
    str(&buffer, "\">");
    link = pathadd(doc, path, buffer.s, "</text:a>", "");
    free(buffer.s);
    free(url);
    old = *block;
    tmp = block_copy(block);
    *block = tmp;
    if (marked) {
        for (j = position.p; j < z.p; j++)
            block->g[j].path = link;
    } else {
        Glyph *glyph = xmalloc((strlen(label) + 1)*sizeof *glyph);
        size_t len = strlen(label);
        while (k < len) {
            glyph[n].ch = utfget(label, len, &k);
            glyph[n++].path = link;
        }
        glyph_insert(block, position.p, glyph, n);
        free(glyph);
        free(label);
    }
    block->changed = 1;
    doc_xml(doc, &xml);
    block_free(block);
    *block = old;
    if (commit_structure(editor, &xml, 0, position.b)) {
        editor->pos.p = position.p;
        message(editor, "Hyperlink inserted; inline object protected");
    }
    free(xml.s);
}

/* Wrap whole adjacent top-level paragraphs in a named ODF section.
 * Copy the original XML, including styles and namespace bindings. A fresh
 * prefix avoids shadowing a binding used by the wrapped content. */
static void section_insert(Editor *editor)
{
    XmlTree tree;
    Buf xml = {0}, wrapper = {0};
    Pos position, z;
    size_t first, last, i;
    char *name, prefix[40];
    unsigned serial = 0;
    if (!selection(editor, &position, &z))
        position = z = editor->pos;
    else if (z.b > position.b && !z.p)
        z.b--;
    if (!current_tree(editor, &tree))
        return;
    first = tree_block_node(&tree, position.b);
    last = tree_block_node(&tree, z.b);
    if (first == NO_NODE || last == NO_NODE || !tree_is(&tree, tree.n[first].parent, NS_OFF "|text") ||
        tree.n[first].parent != tree.n[last].parent) {
        message(editor, "Section requires adjacent top-level paragraphs");
        goto done;
    }
    for (i = first; ; i = tree.n[i].next) {
        if (i == NO_NODE || (!tree_is(&tree, i, NS_TXT "|p") && !tree_is(&tree, i, NS_TXT "|h")) ||
            tree.n[i].block == NO_NODE
            || editor->d->b[tree.n[i].block].ro) {
            message(editor, "Section requires editable paragraphs or headings");
            goto done;
        }
        if (i == last)
            break;
    }
    name = prompt(editor, "Section name: ", "");
    if (!name || !*name) {
        free(name);
        goto done;
    }
    for (i = 0; i < tree.count; i++)
        if (tree_is(&tree, i, NS_TXT "|section")) {
            const char *v = xml_attr(&tree.n[i], NS_TXT "|name");
            if (v && !strcmp(v, name)) {
                message(editor, "Section name already exists");
                free(name);
                goto done;
            }
        }
    do {
        snprintf(prefix, sizeof prefix, "rwsection%u", ++serial);
    } while (strstr(tree.raw[0], prefix));
    fmt(&wrapper, "<%s:section xmlns:%s=\"" NS_TXT "\" %s:name=\"", prefix, prefix, prefix);
    escxml(&wrapper, name);
    free(name);
    str(&wrapper, "\">");
    add(&wrapper, tree.raw[0] + tree.n[first].start, tree.n[last].end - tree.n[first].start);
    fmt(&wrapper, "</%s:section>", prefix);
    if (tree_replace(&tree, 0, tree.n[first].start, tree.n[last].end, wrapper.s, wrapper.n, &xml) &&
        commit_structure(editor,
            &xml, 0, position.b))
        message(editor, "Section inserted (Ctrl-Z to undo)");
done:
    free(wrapper.s);
    free(xml.s);
    tree_free(&tree);
}

/* Format a section at the cursor, or wrap selected top-level paragraphs
 * and add the style in the same undoable source revision. */
static void section_columns(Editor *editor)
{
    XmlTree tree={0};
    SectionColumns c;
    FormField f[3];
    static const char *const balance[]={"Balanced","Sequential"};
    Pos a,z;
    size_t first,last,i,section;
    const char *existing;
    char *name=NULL,number[16],*end;
    long count;
    Buf wrapper={0},raw={0},xml={0};
    int status,marked=selection(editor,&a,&z);
    if(!marked) a=z=editor->pos;
    else if(z.b>a.b && !z.p) z.b--;
    if(!current_tree(editor,&tree)) return;
    first=tree_block_node(&tree,a.b);last=tree_block_node(&tree,z.b);
    if(first==NO_NODE || last==NO_NODE) goto unsafe;
    section=tree_ancestor(&tree,first,NS_TXT "|section");
    if(section!=NO_NODE) {
        if(tree_ancestor(&tree,last,NS_TXT "|section")!=section ||
            !tree_is(&tree,tree.n[section].parent,NS_OFF "|text")) goto unsafe;
        existing=xml_attr(&tree.n[section],NS_TXT "|name");
        if(!existing || !*existing || xml_attr(&tree.n[section],NS_TXT "|protection-key") ||
            (xml_attr(&tree.n[section],NS_TXT "|protected") &&
             !strcmp(xml_attr(&tree.n[section],NS_TXT "|protected"),"true"))) goto unsafe;
        status=columns_read(&tree,NULL,section,&c);
        if(status<0) {message(editor,"Complex imported section style preserved");goto done;}
        name=xs(existing);
    } else {
        if(!tree_is(&tree,tree.n[first].parent,NS_OFF "|text") ||
            tree.n[first].parent!=tree.n[last].parent) goto unsafe;
        for(i=first;;i=tree.n[i].next) {
            if(i==NO_NODE || (!tree_is(&tree,i,NS_TXT "|p") && !tree_is(&tree,i,NS_TXT "|h")) ||
                tree.n[i].block==NO_NODE || editor->d->b[tree.n[i].block].ro) goto unsafe;
            if(i==last) break;
        }
        name=prompt(editor,"Section name: ","Columns");
        if(!name || !*name) goto done;
        for(i=0;i<tree.count;i++) if(tree_is(&tree,i,NS_TXT "|section") &&
            xml_attr(&tree.n[i],NS_TXT "|name") && !strcmp(xml_attr(&tree.n[i],NS_TXT "|name"),name)) {
            message(editor,"Section name already exists");goto done;
        }
        c.count=2;c.unbalanced=0;strcpy(c.gap,"0.2in");
    }
    snprintf(number,sizeof number,"%d",c.count);
    form_init(f,"Columns",number,"1 to 4 equal-width columns; 1 restores normal flow.");
    form_init(f+1,"Column gap",c.gap,"Physical length (in, cm, mm, pt, pc).");
    form_init(f+2,"Flow",balance[c.unbalanced],"Balanced or sequential (full-height columns).");
    form_choices(f+2,balance,2,c.unbalanced);
    if(!form_run(editor," Section columns ",f,3,NULL,NULL,NULL,NULL)) {form_free(f,3);goto done;}
    count=strtol(f[0].value.s,&end,10);
    if(!f[0].value.n || *end || count<1 || count>4 || f[1].value.n>=sizeof c.gap ||
        !columns_gap_valid(f[1].value.s)) {
        form_free(f,3);message(editor,"Invalid column count or gap");goto done;
    }
    c.count=(int)count;strcpy(c.gap,f[1].value.s);c.unbalanced=f[2].choice;
    form_free(f,3);
    if(section==NO_NODE) {
        char prefix[40];
        unsigned serial=0;
        do {snprintf(prefix,sizeof prefix,"rwsection%u",++serial);} while(strstr(tree.raw[0],prefix));
        fmt(&wrapper,"<%s:section xmlns:%s=\"" NS_TXT "\" %s:name=\"",prefix,prefix,prefix);
        escxml(&wrapper,name);str(&wrapper,"\">");
        add(&wrapper,tree.raw[0]+tree.n[first].start,tree.n[last].end-tree.n[first].start);
        fmt(&wrapper,"</%s:section>",prefix);
        if(!tree_replace(&tree,0,tree.n[first].start,tree.n[last].end,wrapper.s,wrapper.n,&raw)) goto unsafe;
    } else add(&raw,tree.raw[0],tree.len[0]);
    if(columns_apply(&raw,name,&c,&xml) && commit_structure(editor,&xml,0,a.b))
        message(editor,"Section columns updated (%d; Ctrl-Z to undo)",c.count);
    else message(editor,"%s",error_msg);
    goto done;
unsafe:
    message(editor,"Select editable top-level paragraphs or a simple section");
done:
    free(name);free(wrapper.s);free(raw.s);free(xml.s);tree_free(&tree);
}

/* Render a note's one-line text without losing repeated spaces. */
static void note_text(Buf *out, const char *text)
{
    const char *p = text, *q;
    while (*p) {
        q = p;
        if (*p == ' ') {
            while (*q == ' ')
                q++;
            fmt(out, "<text:s xmlns:text=\"" NS_TXT "\" text:c=\"%lu\"/>", (unsigned long)(q - p));
        } else {
            char *v;
            while (*q && *q != ' ')
                q++;
            v = xn(p, q - p);
            escxml(out, v);
            free(v);
        }
        p = q;
    }
}

/* Read the plain one-paragraph header/footer subset. Rich content, other fields,
 * multiple paragraphs and foreign attributes must remain in the document. */
static int running_text(XmlTree *tree, size_t node, Buf *before, Buf *after, size_t *number, size_t *total, size_t *chapter)
{
    size_t p, i;
    Buf *out = before;
    if (tree->n[node].na)
        return 0;
    p = tree->n[node].first;
    if (p == NO_NODE)
        return 1;
    if (!tree_is(tree, p, NS_TXT "|p") || tree->n[p].next != NO_NODE)
        return 0;
    for (i = 0; i < tree->n[p].na; i++)
        if (strcmp(tree->n[p].a[i].name, NS_TXT "|style-name"))
            return 0;
    for (i = tree->n[p].first; i != NO_NODE; i = tree->n[i].next) {
        XmlNode *n = &tree->n[i];
        if (n->kind == XN_TEXT && !n->truncated && !strpbrk(n->value, "\r\n\t"))
            str(out, n->value);
        else if (tree_is(tree, i, NS_TXT "|s") && n->first == NO_NODE) {
            const char *v = xml_attr(n, NS_TXT "|c");
            unsigned long count = 1;
            char *end;
            if (n->na > (v ? 1u : 0u))
                return 0;
            if (v) {
                count = strtoul(v, &end, 10);
                if (*end || !count || count > 4096)
                    return 0;
            }
            while (count--)
                str(out, " ");
        } else if(tree_is(tree,i,NS_TXT "|chapter") && *chapter==NO_NODE &&
            *number==NO_NODE && *total==NO_NODE && !before->n) {
            const char *level=xml_attr(n,NS_TXT "|outline-level");
            const char *format=xml_attr(n,NS_TXT "|display");
            if(!level || strcmp(level,"1") || !format ||
                (strcmp(format,"name") && strcmp(format,"number") && strcmp(format,"number-and-name"))) return 0;
            *chapter=i;
        } else if (tree_is(tree, i, NS_TXT "|page-number") && *number == NO_NODE && *total==NO_NODE) {
            size_t k;
            for (k = 0; k < n->na; k++) {
                const char *key = n->a[k].name, *v = n->a[k].value;
                if ((!strcmp(key, NS_TXT "|select-page") && !strcmp(v, "current")) ||
                    (!strcmp(key, NS_TXT "|page-adjust") && !strcmp(v, "0")) ||
                    (!strcmp(key, NS_STY "|num-format") && !strcmp(v, "1")))
                    continue;
                return 0;
            }
            for (k = n->first; k != NO_NODE; k = tree->n[k].next)
                if (tree->n[k].kind != XN_TEXT || tree->n[k].truncated ||
                    strspn(tree->n[k].value, "0123456789") != strlen(tree->n[k].value))
                    return 0;
            *number = i;
            out = after;
        } else if(tree_is(tree,i,NS_TXT "|page-count") && *total==NO_NODE) {
            size_t k;
            if(n->na && (n->na!=1 || !xml_attr(n,NS_STY "|num-format") ||
                strcmp(xml_attr(n,NS_STY "|num-format"),"1"))) return 0;
            for(k=n->first;k!=NO_NODE;k=tree->n[k].next)
                if(tree->n[k].kind!=XN_TEXT || tree->n[k].truncated ||
                    strspn(tree->n[k].value,"0123456789")!=strlen(tree->n[k].value)) return 0;
            if(*number!=NO_NODE) {
                if(!after->s || strcmp(after->s," of ")) return 0;
                free(after->s);memset(after,0,sizeof *after);
            }
            *total=i;out=after;
        } else
            return 0;
        if (out->n > 4096)
            return 0;
    }
    return 1;
}

/* Keep an imported supported field verbatim when its surroundings change. */
static void running_emit(Buf *out, XmlTree *tree, size_t number,size_t total,
    const char *before, const char *after, int numbered,int chapter)
{
    static const char *const modes[]={"","name","number","number-and-name"};
    if(chapter) fmt(out,"<text:chapter xmlns:text=\"" NS_TXT "\" text:outline-level=\"1\" text:display=\"%s\"/>",modes[chapter]);
    note_text(out, before);
    if (numbered==1 || numbered==3) {
        if (number != NO_NODE)
            add(out, tree->raw[1] + tree->n[number].start, tree->n[number].end - tree->n[number].start);
        else
            str(out, "<text:page-number xmlns:text=\"" NS_TXT "\" text:select-page=\"current\">1</text:page-number>");
    }
    if(numbered==3) note_text(out," of ");
    if(numbered==2 || numbered==3) {
        if(total!=NO_NODE)
            add(out,tree->raw[1]+tree->n[total].start,tree->n[total].end-tree->n[total].start);
        else str(out,"<text:page-count xmlns:text=\"" NS_TXT "\">1</text:page-count>");
    }
    note_text(out, after);
}

/* Edit the regular header/footer of a selected master page in styles.xml.
 * Only its plain text paragraph is changed; page geometry, alternate pages
 * and all unrelated styles remain untouched. */
static void running_edit(Editor *editor, int footer)
{
    XmlTree tree = {0};
    Buf raw = {0}, old = {0}, old_after = {0}, rep = {0}, xml = {0};
    size_t i, j, master = NO_NODE, first = NO_NODE, count = 0, node = NO_NODE, at, p;
    const char *key = footer ? NS_STY "|footer" : NS_STY "|header";
    const char *tag = footer ? "footer" : "header", *name;
    char *choice = NULL, *value = NULL, *after = NULL;
    size_t number = NO_NODE,total=NO_NODE,chapter=NO_NODE;
    int numbered = 0, present,old_mode,chapter_mode=0,old_chapter=0;
    if (editor->d->tracked)
        return;
    if (!package_member(editor->d, "styles.xml", &raw) || !tree_parse(&tree, 1, "styles.xml", raw.s, raw.n) ||
        tree.limited)
        goto unsupported;
    for (i = 0; i < tree.count; i++)
        if (tree_is(&tree, i, NS_STY "|master-page") && tree_is(&tree, tree.n[i].parent,
                NS_OFF "|master-styles")) {
            if (first == NO_NODE)
                first = i;
            name = xml_attr(&tree.n[i], NS_STY "|name");
            if (name && !strcmp(name, "Standard"))
                first = i;
            count++;
        }
    if (first == NO_NODE)
        goto unsupported;
    master = first;
    if (count > 1) {
        FormField field;
        const char **masters = xmalloc(count*sizeof *masters);
        int selected = 0, k = 0;
        for (i = 0; i < tree.count; i++)
            if (tree_is(&tree, i, NS_STY "|master-page") && tree_is(&tree, tree.n[i].parent,
                    NS_OFF "|master-styles")) {
                name = xml_attr(&tree.n[i], NS_STY "|name");
                if (name && *name) {
                    if (i == first)
                        selected = k;
                    masters[k++] = name;
                }
            }
        if (!k) {
            free(masters);
            goto unsupported;
        }
        form_init(&field, "Master page", masters[selected], "Left / Right or F4: choose the master page.");
        form_choices(&field, masters, k, selected);
        if (form_run(editor, " Choose master page ", &field, 1, NULL, NULL, NULL, NULL))
            choice = xs(field.value.s);
        form_free(&field, 1);
        free(masters);
        if (!choice)
            goto done;
        master = NO_NODE;
        for (i = 0; i < tree.count; i++)
            if (tree_is(&tree, i, NS_STY "|master-page") && tree_is(&tree, tree.n[i].parent,
                    NS_OFF "|master-styles")) {
                name = xml_attr(&tree.n[i], NS_STY "|name");
                if (name && !strcmp(name, choice)) {
                    if (master != NO_NODE)
                        goto unsupported;
                    master = i;
                }
            }
        if (master == NO_NODE) {
            message(editor, "Master page not found; see ODT structure");
            goto done;
        }
    }
    for (i = tree.n[master].first; i != NO_NODE; i = tree.n[i].next)
        if (tree_is(&tree, i, key)) {
            if (node != NO_NODE)
                goto unsupported;
            node = i;
        }
    if (node != NO_NODE && !running_text(&tree,node,&old,&old_after,&number,&total,&chapter))
        goto unsupported;
    old_mode=(number!=NO_NODE)+(total!=NO_NODE?2:0);
    if(chapter!=NO_NODE) {
        const char *d=xml_attr(&tree.n[chapter],NS_TXT "|display");
        old_chapter=!strcmp(d,"name")?1:!strcmp(d,"number")?2:3;
    }
    {
        FormField field[4];
        static const char *const chapters[]={"None","Chapter title","Chapter number","Number and title"};
        static const char *const numbers[] = {"None", "Current page","Total pages","Page X of Y"};
        Buf description = {0};
        const char *mastername = xml_attr(&tree.n[master], NS_STY "|name");
        fmt(&description, "Master page: %s (shared across its pages)", mastername ? mastername : "(unnamed)");
        form_init(&field[0], footer ? "Footer text" : "Header text", old.s ? old.s : "",
            "Text before the page number (or the entire ordinary header/footer).");
        form_init(&field[1], "Page number", numbers[old_mode],
            "Left / Right or F4: insert a live decimal page number.");
        form_choices(&field[1], numbers, 4, old_mode);
        form_init(&field[2], "Text after number", old_after.s ? old_after.s : "",
            "Optional suffix. Leave all text blank and choose None to remove.");
        form_init(&field[3],"Running chapter",chapters[old_chapter],"Level 1 chapter field before the ordinary text.");
        form_choices(&field[3],chapters,4,old_chapter);
        if (form_run(editor, footer ? " Page footer " : " Page header ", field, 4, description.s, NULL, NULL,
                NULL)) {
            value = xs(field[0].value.s);
            numbered = field[1].choice;
            chapter_mode=field[3].choice;
            after = xs(field[2].value.s);
        }
        form_free(field, 4);
        free(description.s);
        if (!value)
            goto done;
    }
    present = *value || *after || numbered || chapter_mode;
    if (!present && node != NO_NODE)
        for (i = tree.n[master].first; i != NO_NODE; i = tree.n[i].next)
            if (tree_is(&tree, i, footer ? NS_STY "|footer-left" : NS_STY "|header-left") || tree_is(&tree, i,
                    footer ? NS_STY "|footer-first" : NS_STY "|header-first"))
                goto unsupported;
    if (!strcmp(value, old.s ? old.s : "") && !strcmp(after, old_after.s ? old_after.s : "") &&
        numbered == old_mode && chapter_mode==old_chapter && (node == NO_NODE || present)) {
        message(editor, "Header/footer unchanged");
        goto done;
    }
    if (node != NO_NODE && present && (p = tree.n[node].first) != NO_NODE &&
        tree.n[p].close_start >= tree.n[p].open_end) {
        running_emit(&rep,&tree,number,total,value,after,numbered,chapter_mode);
        if (!tree_replace(&tree, 1, tree.n[p].open_end, tree.n[p].close_start, rep.s, rep.n, &xml))
            goto unsupported;
    } else {
        if (present) {
            fmt(&rep, "<style:%s xmlns:style=\"" NS_STY "\"><text:p xmlns:text=\"" NS_TXT "\">", tag);
            running_emit(&rep,&tree,number,total,value,after,numbered,chapter_mode);
            fmt(&rep, "</text:p></style:%s>", tag);
        }
        if (node != NO_NODE) {
            /* An empty self-closing paragraph can still have a named style. */
            p = tree.n[node].first;
            if (present && p != NO_NODE && tree.n[p].na)
                goto unsupported;
            if (!tree_replace(&tree, 1, tree.n[node].start, tree.n[node].end, rep.s, rep.n, &xml))
                goto unsupported;
        } else if (tree.n[master].close_start < tree.n[master].open_end) {
            Buf wrapper = {0};
            size_t a = tree.n[master].start, z = tree.n[master].open_end, k = a + 1;
            while (k < z && !strchr(" \t\r\n/>", raw.s[k]))
                k++;
            if (z < a + 3 || raw.s[z - 2] != '/')
                goto unsupported;
            add(&wrapper, raw.s + a, z - a - 2);
            str(&wrapper, ">");
            add(&wrapper, rep.s, rep.n);
            str(&wrapper, "</");
            add(&wrapper, raw.s + a + 1, k - a - 1);
            str(&wrapper, ">");
            j = tree_replace(&tree, 1, a, z, wrapper.s, wrapper.n, &xml);
            free(wrapper.s);
            if (!j)
                goto unsupported;
        } else {
            /* Insert the regular header first; the regular footer follows
             * header variants but precedes other footer variants/shapes. */
            at = tree.n[master].close_start;
            for (i = tree.n[master].first; i != NO_NODE; i = tree.n[i].next) {
                if (tree.n[i].kind != XN_ELEMENT)
                    continue;
                if (footer && (tree_is(&tree, i, NS_STY "|header") || tree_is(&tree, i, NS_STY "|header-left") ||
                        tree_is(&tree,
                            i, NS_STY "|header-first")))
                    continue;
                at = tree.n[i].start;
                break;
            }
            if (!tree_replace(&tree, 1, at, at, rep.s, rep.n, &xml))
                goto unsupported;
        }
    }
    if (commit_structure(editor, &xml, 1, editor->pos.b))
        message(editor, "%s %s (Ctrl-Z to undo)", footer ? "Footer" : "Header",
            present ? "updated" : "removed");
    goto done;
unsupported:
    message(editor, "Header/footer or master page is complex; original preserved");
done:
    free(choice);
    free(value);
    free(after);
    free(old_after.s);
    free(raw.s);
    free(old.s);
    free(rep.s);
    free(xml.s);
    tree_free(&tree);
}

/* Metadata is a single transaction. Individual complex/duplicated fields
 * are locked, rather than preventing unrelated simple fields from editing. */
static const char *const meta_keys[] = {
    NS_DC "|title",
    NS_DC "|subject",
    NS_DC "|description",
    NS_DC "|creator",
    NS_META "|initial-creator",
    NS_DC "|language"
};
static const char *const meta_names[] = {"title", "subject", "description", "creator", "initial-creator",
    "language"};

static size_t metadata_root(XmlTree *tree)
{
    size_t i, root = NO_NODE;
    for (i = 0; i < tree->count; i++)
        if (tree_is(tree, i, NS_OFF "|meta") && tree_is(tree, tree->n[i].parent, NS_OFF "|document-meta")) {
            if (root != NO_NODE)
                return NO_NODE;
            root = i;
        }
    return root;
}

/* Read only plain text, never flatten foreign metadata or XML markup. */
static int metadata_field(XmlTree *tree, size_t root, int id, size_t *field, Buf *old)
{
    size_t i, j;
    *field = NO_NODE;
    for (i = tree->n[root].first; i != NO_NODE; i = tree->n[i].next)
        if (tree_is(tree, i, meta_keys[id])) {
            if (*field != NO_NODE || tree->n[i].na)
                return 0;
            *field = i;
        }
    if (*field != NO_NODE)
        for (j = tree->n[*field].first; j != NO_NODE; j = tree->n[j].next) {
            XmlNode *n = &tree->n[j];
            if (n->kind != XN_TEXT || n->truncated || strpbrk(n->value, "\n\r\t"))
                return 0;
            str(old, n->value);
            if (old->n > 4096)
                return 0;
        }
    return 1;
}

/* Reindex each staged change, because edits shift source offsets. Original
 * metadata and all untouched fields stay byte-for-byte intact. */
static int metadata_patch(Buf *raw, int id, const char *value, Buf *xml)
{
    XmlTree tree = {0};
    Buf old = {0}, rep = {0};
    size_t root, field;
    int ok = 0;
    if (!tree_parse(&tree, 3, "meta.xml", raw->s, raw->n) || tree.limited ||
        (root = metadata_root(&tree)) == NO_NODE || !metadata_field(&tree, root, id, &field, &old))
        goto done;
    if (*value) {
        fmt(&rep, "<rwfield:%s xmlns:rwfield=\"%s\">", meta_names[id], id == 4 ? NS_META : NS_DC);
        escxml(&rep, value);
        fmt(&rep, "</rwfield:%s>", meta_names[id]);
    }
    if (field != NO_NODE)
        ok = tree_replace(&tree, 3, tree.n[field].start, tree.n[field].end, rep.s, rep.n, xml);
    else if (tree.n[root].close_start < tree.n[root].open_end) {
        Buf wrapper = {0};
        size_t a = tree.n[root].start, z = tree.n[root].open_end, k = a + 1;
        while (k < z && !strchr(" \t\r\n/>", raw->s[k]))
            k++;
        if (z < a + 3 || raw->s[z - 2] != '/')
            goto done;
        add(&wrapper, raw->s + a, z - a - 2);
        str(&wrapper, ">");
        add(&wrapper, rep.s, rep.n);
        str(&wrapper, "</");
        add(&wrapper, raw->s + a + 1, k - a - 1);
        str(&wrapper, ">");
        ok = tree_replace(&tree, 3, a, z, wrapper.s, wrapper.n, xml);
        free(wrapper.s);
    } else
        ok = tree_replace(&tree, 3, tree.n[root].close_start, tree.n[root].close_start, rep.s, rep.n, xml);
done:
    free(old.s);
    free(rep.s);
    tree_free(&tree);
    return ok;
}

static void metadata_edit(Editor *editor)
{
    static const char *const labels[] = {"Title", "Subject", "Description", "Creator", "Initial creator",
        "Language"};
    static const char *const hints[] = {
        "Document title. Blank removes this field.",
        "Short subject or topic.",
        "A brief plain-text description.",
        "Author or current creator.",
        "Original author of the document.",
        "Language tag, e.g. en-CA, fr or es. Blank removes it."
    };
    XmlTree tree = {0};
    Buf raw = {0}, old[6] = {{0}}, next = {0};
    FormField fields[6];
    size_t root, field;
    int i, changed = 0;
    if (editor->d->tracked)
        return;
    memset(fields, 0, sizeof fields);
    if (!package_member(editor->d, "meta.xml", &raw) || !tree_parse(&tree, 3, "meta.xml", raw.s, raw.n) ||
        tree.limited || (root = metadata_root(&tree)) == NO_NODE)
        goto unsupported;
    for (i = 0; i < 6; i++) {
        int simple = metadata_field(&tree, root, i, &field, &old[i]);
        form_init(&fields[i], labels[i], simple ? old[i].s : "", hints[i]);
        fields[i].locked = !simple;
    }
    tree_free(&tree);
    if (!form_run(editor, " Document metadata ", fields, 6, NULL, NULL, NULL, NULL))
        goto done;
    for (i = 0; i < 6; i++) {
        if (fields[i].locked || !strcmp(fields[i].value.s, old[i].s ? old[i].s : ""))
            continue;
        if (!metadata_patch(&raw, i, fields[i].value.s, &next))
            goto unsupported;
        free(raw.s);
        raw = next;
        memset(&next, 0, sizeof next);
        changed = 1;
    }
    if (!changed)
        message(editor, "Metadata unchanged");
    else if (commit_structure(editor, &raw, 3, editor->pos.b))
        message(editor, "Metadata updated (Ctrl-Z to undo)");
    goto done;
unsupported:
    message(editor, "Metadata missing or complex; original preserved");
done:
    free(raw.s);
    free(next.s);
    for (i = 0; i < 6; i++)
        free(old[i].s);
    form_free(fields, 6);
    tree_free(&tree);
}

/* Native caption indexes: the source identifies a sequence category;
 * Oddtext owns only its marked, simple unpaginated cache. */
static void caption_index(Editor *editor,int tables)
{
    const char *tag=tables?"table-index":"illustration-index";
    const char *name=tables?"Oddtext Tables":"Oddtext Figures";
    const char *title=tables?"List of Tables":"List of Figures";
    const char *category=tables?"Table":"Figure";
    char key[128],sourcekey[128];
    XmlTree tree={0};
    Buf body={0},index={0},xml={0};
    size_t i,j,node,existing=NO_NODE,cache=NO_NODE,source=NO_NODE,count=0,
        target=editor->pos.b;
    const char *style=NULL;
    if(editor->d->tracked || !current_tree(editor,&tree)) return;
    snprintf(key,sizeof key,NS_TXT "|%s",tag);
    snprintf(sourcekey,sizeof sourcekey,NS_TXT "|%s-source",tag);
    node=tree_block_node(&tree,target);
    for(i=0;i<tree.count;i++) if(tree_is(&tree,i,key)) {
        const char *n=xml_attr(&tree.n[i],NS_TXT "|name");
        if(n && !strcmp(n,name)) {
            if(existing!=NO_NODE) goto unsafe;
            existing=i;
        }
    }
    if(existing!=NO_NODE) {
        if(!tree_is(&tree,tree.n[existing].parent,NS_OFF "|text")) goto unsafe;
        for(i=tree.n[existing].first;i!=NO_NODE;i=tree.n[i].next) {
            if(tree_is(&tree,i,NS_TXT "|index-body") && cache==NO_NODE) cache=i;
            else if(tree_is(&tree,i,sourcekey) && source==NO_NODE) source=i;
            else if(tree.n[i].kind!=XN_TEXT) goto unsafe;
        }
        if(cache==NO_NODE || source==NO_NODE || tree.n[cache].na ||
            tree.n[cache].close_start<tree.n[cache].open_end) goto unsafe;
        {
            const char *cat=xml_attr(&tree.n[source],NS_TXT "|caption-sequence-name");
            if(!cat || strcmp(cat,category)) goto unsafe;
        }
        i=tree.n[cache].first;
        if(i==NO_NODE || tree.n[i].kind!=XN_COMMENT ||
            strcmp(tree.n[i].value,"Oddtext unpaginated cache")) {
            if(!confirm_delete_structure(editor,"Rebuild Writer-resaved index cache? Source and styles retained.")) goto done;
        } else for(j=i+1;j<tree.count && tree.n[j].start<tree.n[cache].close_start;j++) {
            XmlNode *n=&tree.n[j];
            if(n->part!=0) goto unsafe;
            if(n->kind==XN_TEXT) continue;
            if(tree_is(&tree,j,NS_TXT "|p") && !n->na) continue;
            if(tree_is(&tree,j,NS_TXT "|s") && n->na==1 &&
                xml_attr(n,NS_TXT "|c") && n->first==NO_NODE) continue;
            if(tree_is(&tree,j,NS_TXT "|index-title") && n->na==1 &&
                xml_attr(n,NS_TXT "|name") && !strcmp(xml_attr(n,NS_TXT "|name"),name)) continue;
            goto unsafe;
        }
    } else if(node==NO_NODE || !tree_is(&tree,tree.n[node].parent,NS_OFF "|text") ||
        editor->d->b[target].ro) goto unsafe;
    fmt(&body,"<!--Oddtext unpaginated cache--><text:index-title xmlns:text=\"" NS_TXT "\" text:name=\"%s\"><text:p>%s</text:p></text:index-title>",name,title);
    for(i=0;i<editor->d->n;i++) {
        Block *b=&editor->d->b[i];
        Buf text={0};
        if(!fields_caption(editor->d,b,category)) continue;
        fields_block_text(editor->d,b,&text);
        if(text.n) {
            str(&body,"<text:p xmlns:text=\"" NS_TXT "\">");
            note_text(&body,text.s);
            str(&body,"</text:p>");count++;
        }
        free(text.s);
    }
    if(existing!=NO_NODE) {
        size_t a=tree.n[cache].open_end,z=tree.n[cache].close_start;
        if(z-a==body.n && !memcmp(tree.raw[0]+a,body.s,body.n)) {
            message(editor,"%s already current",title);goto done;
        }
        if(!tree_replace(&tree,0,a,z,body.s,body.n,&xml)) goto unsafe;
    } else {
        for(i=0;i<editor->d->ns;i++) {
            Style *s=&editor->d->styles[i];
            if(s->part==1 && !s->automatic && !strcmp(s->family,"paragraph") &&
                *s->name && style_in_source(editor->d,s)) {
                style=s->name;
                if(!strcmp(style,"Standard") || !strcmp(style,"Body")) break;
            }
        }
        fmt(&index,"<text:%s xmlns:text=\"" NS_TXT "\" xmlns:style=\"" NS_STY
            "\" text:name=\"%s\" text:protected=\"true\"><text:%s-source text:caption-sequence-name=\"%s\" "
            "text:caption-sequence-format=\"text\" text:use-caption=\"true\">",tag,name,tag,category);
        str(&index,"<text:index-title-template");
        if(style) {str(&index," text:style-name=\"");escxml(&index,style);str(&index,"\"");}
        fmt(&index,">%s</text:index-title-template>",title);
        if(style) {
            fmt(&index,"<text:%s-entry-template text:style-name=\"",tag);
            escxml(&index,style);
            fmt(&index,"\"><text:index-entry-text/><text:index-entry-tab-stop style:type=\"right\" style:leader-char=\".\"/><text:index-entry-page-number/></text:%s-entry-template>",tag);
        }
        fmt(&index,"</text:%s-source><text:index-body>",tag);
        add(&index,body.s,body.n);
        fmt(&index,"</text:index-body></text:%s>",tag);
        if(!tree_replace(&tree,0,tree.n[node].start,tree.n[node].start,index.s,index.n,&xml)) goto unsafe;
    }
    if(commit_structure(editor,&xml,0,existing!=NO_NODE?target:target+count+1))
        message(editor,"%s %s: %lu captions; page numbers in renderer",title,
            existing!=NO_NODE?"refreshed":"inserted",(unsigned long)count);
    goto done;
unsafe:
    message(editor,"Cannot safely insert or refresh %s",title);
done:
    free(body.s);free(index.s);free(xml.s);tree_free(&tree);
}

/* Insert a native ODF index with a cached, unpaginated heading list.
 * Refresh replaces only our own index body, not a foreign index or source.
 * A full renderer can update the index with final page numbers. */
static void toc_insert(Editor *editor)
{
    XmlTree tree;
    Buf body = {0}, index = {0}, xml = {0};
    size_t i, j, node = NO_NODE, existing = NO_NODE, cache = NO_NODE, source = NO_NODE, count = 0,
           target = editor->pos.b;
    int level, refresh = 0;
    char *v = NULL, *end;
    long depth = 3;
    const char *style = NULL;
    if (editor->d->tracked || !current_tree(editor, &tree))
        return;
    node = tree_block_node(&tree, target);
    for (i = 0; i < tree.count; i++)
        if (tree_is(&tree, i, NS_TXT "|table-of-content")) {
            const char *name = xml_attr(&tree.n[i], NS_TXT "|name");
            if (name && !strcmp(name, "Oddtext Contents")) {
                if (existing != NO_NODE)
                    goto unsafe;
                existing = i;
            }
        }
    if (existing != NO_NODE) {
        const char *d;
        if (!tree_is(&tree, tree.n[existing].parent, NS_OFF "|text"))
            goto unsafe;
        for (i = tree.n[existing].first; i != NO_NODE; i = tree.n[i].next) {
            if (tree_is(&tree, i, NS_TXT "|index-body")) {
                if (cache != NO_NODE)
                    goto unsafe;
                cache = i;
            } else if (tree_is(&tree, i, NS_TXT "|table-of-content-source")) {
                if (source != NO_NODE)
                    goto unsafe;
                source = i;
            } else if (tree.n[i].kind != XN_TEXT)
                goto unsafe;
        }
        /* Only replace an explicitly Oddtext-owned cache. A renderer may
         * have rebuilt it; require the original marker and simple structure. */
        if (cache == NO_NODE || source == NO_NODE || tree.n[cache].na ||
            tree.n[cache].close_start < tree.n[cache].open_end)
            goto unsafe;
        i = tree.n[cache].first;
        {
            const char *outline=xml_attr(&tree.n[source],NS_TXT "|use-outline-level");
            const char *marks=xml_attr(&tree.n[source],NS_TXT "|use-index-marks");
            const char *styles=xml_attr(&tree.n[source],NS_TXT "|use-index-source-styles");
            if((outline && strcmp(outline,"true")) || (marks && strcmp(marks,"false")) ||
                (styles && strcmp(styles,"false"))) goto unsafe;
        }
        if (i == NO_NODE || tree.n[i].kind != XN_COMMENT || strcmp(tree.n[i].value,
                "Oddtext unpaginated cache")) {
            if(!confirm_delete_structure(editor,"Rebuild Writer-resaved contents cache? Source and styles retained.")) goto done;
        } else for (j = i + 1; j < tree.count && tree.n[j].start < tree.n[cache].close_start; j++) {
            XmlNode *n = &tree.n[j];
            if (n->part != 0)
                goto unsafe;
            if (n->kind == XN_TEXT)
                continue;
            if (tree_is(&tree, j, NS_TXT "|p") && !n->na)
                continue;
            if (tree_is(&tree, j, NS_TXT "|s") && n->na == 1 && xml_attr(n, NS_TXT "|c") && n->first == NO_NODE)
                continue;
            if (tree_is(&tree, j, NS_TXT "|index-title") && n->na == 1 && xml_attr(n, NS_TXT "|name") &&
                !strcmp(xml_attr(n,
                        NS_TXT "|name"), "Oddtext Contents Title"))
                continue;
            goto unsafe;
        }
        d = xml_attr(&tree.n[source], NS_TXT "|outline-level");
        if (!d)
            goto unsafe;
        depth = strtol(d, &end, 10);
        if (*end || depth < 1 || depth > 10)
            goto unsafe;
        refresh = 1;
    } else {
        if (node == NO_NODE || !tree_is(&tree, tree.n[node].parent, NS_OFF "|text") || editor->d->b[target].ro)
            goto unsafe;
        v = prompt(editor, "Contents depth (1-10): ", "3");
        if (!v)
            goto done;
        depth = strtol(v, &end, 10);
        if (*end || depth < 1 || depth > 10) {
            message(editor, "Enter a depth from 1 to 10");
            goto done;
        }
    }
    str(&body, "<!--Oddtext unpaginated cache--><text:index-title xmlns:text=\"" NS_TXT "\" text:name=\"Oddtext Contents Title\"><text:p>Contents</text:p></text:index-title>");
    for (i = 0; i < editor->d->n; i++) {
        Block *b = &editor->d->b[i];
        Buf heading = {0};
        if (b->hidden || b->invisible || !b->heading || b->heading > depth || b->table != NO_NODE || (b->ro && !b->inline_edit))
            continue;
        if(b->outline_label) {str(&heading,b->outline_label);str(&heading," ");}
        fields_block_text(editor->d,b,&heading);
        if (!heading.n) {
            free(heading.s);
            continue;
        }
        str(&body, "<text:p xmlns:text=\"" NS_TXT "\">");
        if (b->heading > 1)
            fmt(&body, "<text:s text:c=\"%d\"/>", (b->heading - 1)*2);
        note_text(&body, heading.s);
        str(&body, "</text:p>");
        free(heading.s);
        count++;
    }
    if (refresh) {
        size_t a = tree.n[cache].open_end, z = tree.n[cache].close_start;
        if (z - a == body.n && !memcmp(tree.raw[0] + a, body.s, body.n)) {
            message(editor, "Contents already current");
            goto done;
        }
        if (!tree_replace(&tree, 0, a, z, body.s, body.n, &xml))
            goto unsafe;
    } else {
        /* Refer only to a real named paragraph style, if one is available. */
        for (i = 0; i < editor->d->ns; i++) {
            Style *s = &editor->d->styles[i];
            if (s->part != 1 || s->automatic || strcmp(s->family, "paragraph") || !*s->name ||
                !style_in_source(editor->d,
                    s) || style_find(editor->d, s->name, "paragraph") != s)
                continue;
            if (!style)
                style = s->name;
            if (!strcmp(s->name, "Standard") || !strcmp(s->name, "Body")) {
                style = s->name;
                break;
            }
        }
        fmt(&index, "<text:table-of-content xmlns:text=\"" NS_TXT "\" xmlns:style=\"" NS_STY "\" text:name=\"Oddtext Contents\" text:protected=\"true\"><text:table-of-content-source text:outline-level=\"%ld\" text:use-outline-level=\"true\" text:use-index-marks=\"false\" text:use-index-source-styles=\"false\">",
            depth);
        str(&index, "<text:index-title-template");
        if (style) {
            str(&index, " text:style-name=\"");
            escxml(&index, style);
            str(&index, "\"");
        }
        str(&index, ">Contents</text:index-title-template>");
        if (style)
            for (level = 1; level <= depth; level++) {
                fmt(&index, "<text:table-of-content-entry-template text:outline-level=\"%d\" text:style-name=\"",
                    level);
                escxml(&index, style);
                str(&index, "\"><text:index-entry-chapter/><text:index-entry-text/><text:index-entry-tab-stop style:type=\"right\" style:leader-char=\".\"/><text:index-entry-page-number/></text:table-of-content-entry-template>");
            }
        str(&index, "</text:table-of-content-source><text:index-body>");
        add(&index, body.s, body.n);
        str(&index, "</text:index-body></text:table-of-content>");
        if (!tree_replace(&tree, 0, tree.n[node].start, tree.n[node].start, index.s, index.n, &xml))
            goto unsafe;
    }
    /* Leave the cursor in the original paragraph on insertion, rather than
     * on the newly inserted read-only title. Refresh may change block count. */
    if (commit_structure(editor, &xml, 0, refresh ? target : target + count + 1))
        message(editor, "Contents %s: %lu headings; page numbers in renderer",
            refresh ? "refreshed" : "inserted",
            (unsigned long) count);
    goto done;
unsafe:
    message(editor, "Cannot safely insert or refresh this contents index");
done:
    free(v);
    free(body.s);
    free(index.s);
    free(xml.s);
    tree_free(&tree);
}

/* Edit an existing single simple note without reserializing its host
 * paragraph, citation or body wrapper. Complex notes are left intact. */
static void note_edit(Editor *editor, int endnote)
{
    XmlTree tree;
    Buf text = {0}, replacement = {0}, xml = {0};
    size_t para, i, note = NO_NODE, body = NO_NODE, p, j;
    const char *kind = endnote ? "endnote" : "footnote";
    char *v;
    if (!current_tree(editor, &tree))
        return;
    para = tree_block_node(&tree, editor->pos.b);
    if (para == NO_NODE || editor->d->b[editor->pos.b].table != NO_NODE)
        goto protected;
    for (i = para + 1; i < tree.count && tree.n[i].depth > tree.n[para].depth; i++) {
        const char *c = xml_attr(&tree.n[i], NS_TXT "|note-class");
        if (!tree_is(&tree, i, NS_TXT "|note") || !c || strcmp(c, kind))
            continue;
        if (tree.n[i].parent != para)
            goto protected;
        if (note != NO_NODE)
            goto protected;
        note = i;
    }
    if (note == NO_NODE)
        goto protected;
    for (i = tree.n[note].first; i != NO_NODE; i = tree.n[i].next)
        if (tree_is(&tree, i, NS_TXT "|note-body")) {
            if (body != NO_NODE)
                goto protected;
            body = i;
        }
    if (body == NO_NODE || (p = tree.n[body].first) == NO_NODE || !tree_is(&tree, p, NS_TXT "|p") ||
        tree.n[p].next != NO_NODE
        || tree.n[p].close_start < tree.n[p].open_end)
        goto protected;
    for (j = tree.n[p].first; j != NO_NODE; j = tree.n[j].next) {
        XmlNode *node = &tree.n[j];
        if (node->kind == XN_TEXT && !node->truncated) {
            if (strpbrk(node->value, "\r\n\t"))
                goto protected;
            str(&text, node->value);
        } else if (tree_is(&tree, j, NS_TXT "|s") && node->first == NO_NODE && node->na <= 1) {
            const char *c = xml_attr(node, NS_TXT "|c");
            unsigned long count = 1;
            char *end;
            if (node->na && !c)
                goto protected;
            if (c) {
                count = strtoul(c, &end, 10);
                if (*end || !count || count > 4096)
                    goto protected;
            }
            while (count--)
                str(&text, " ");
        } else
            goto protected;
        if (text.n > 4096)
            goto protected;
    }
    v = prompt(editor, endnote ? "Endnote text: " : "Footnote text: ", text.s ? text.s : "");
    if (v) {
        if (!*v) {
            char *yes = prompt(editor, "Remove this note? (y/N): ", "");
            if (yes && (*yes == 'y' || *yes == 'Y') && tree_replace(&tree, 0, tree.n[note].start, tree.n[note].end,
                    NULL,
                    0, &xml) && commit_structure(editor, &xml, 0, editor->pos.b))
                message(editor, "Note removed");
            free(yes);
        } else if (strcmp(v, text.s ? text.s : "")) {
            note_text(&replacement, v);
            if (tree_replace(&tree, 0, tree.n[p].open_end, tree.n[p].close_start, replacement.s, replacement.n, &xml) &&
                commit_structure(editor,
                    &xml, 0, editor->pos.b))
                message(editor, "Note updated");
        }
        free(v);
    }
    goto done;
protected:
    message(editor, "No single simple note of this type; original XML preserved");
done:
    free(text.s);
    free(replacement.s);
    free(xml.s);
    tree_free(&tree);
}

/* A simple note is an inline object, not a second editable body paragraph.
 * Emit a real ODF note and reparse it so the original XML remains protected.
 * Citation glyphs are temporary and used only in serialization. */
static void note_insert(Editor *editor, int endnote)
{
    Doc *doc = editor->d;
    Block *block = &doc->b[editor->pos.b], old;
    Buf buffer = {0}, close = {0}, xml = {0};
    XmlTree tree;
    Pos position, z;
    Glyph g[32];
    char *body, id[64], citation[32];
    size_t at = editor->pos.p, bi = editor->pos.b, i, para, n;
    unsigned number = 1, path;
    const char *kind = endnote ? "endnote" : "footnote";
    if (doc->tracked) {
        message(editor, "Tracked changes: document protected");
        return;
    }
    if (block->ro) {
        note_edit(editor, endnote);
        return;
    }
    if (!block->style_safe || block->table != NO_NODE || selection(editor, &position, &z)) {
        message(editor, "Note requires an unmarked editable paragraph outside tables");
        return;
    }
    body = prompt(editor, endnote ? "Endnote text: " : "Footnote text: ", "");
    if (!body || !*body) {
        free(body);
        return;
    }
    if (!current_tree(editor, &tree)) {
        free(body);
        return;
    }
    para = tree_block_node(&tree, bi);
    if (para == NO_NODE) {
        tree_free(&tree);
        free(body);
        message(editor, "Cannot locate note paragraph");
        return;
    }
    for (i = 0; i < para; i++)
        if (tree_is(&tree, i, NS_TXT "|note")) {
            const char *c = xml_attr(&tree.n[i], NS_TXT "|note-class");
            if (c && !strcmp(c, kind))
                number++;
        }
    do {
        snprintf(id, sizeof id, "Oddtext_Note_%u", ++doc->serial);
    } while (strstr(tree.raw[0], id));
    tree_free(&tree);
    fmt(&buffer, "<text:note xmlns:text=\"" NS_TXT "\" text:id=\"%s\" text:note-class=\"%s\"><text:note-citation>",
        id, kind);
    str(&close, "</text:note-citation><text:note-body><text:p>");
    note_text(&close, body);
    free(body);
    str(&close, "</text:p></text:note-body></text:note>");
    path = pathadd(doc, 0, buffer.s, close.s, "");
    free(buffer.s);
    free(close.s);
    snprintf(citation, sizeof citation, "%u", number);
    n = strlen(citation);
    for (i = 0; i < n; i++) {
        g[i].ch = (unsigned char) citation[i];
        g[i].path = path;
    }
    old = *block;
    *block = block_copy(&old);
    glyph_insert(block, at, g, n);
    block->changed = 1;
    doc_xml(doc, &xml);
    block_free(block);
    *block = old;
    if (commit_structure(editor, &xml, 0, bi)) {
        editor->pos.p = at;
        message(editor, endnote ? "Endnote inserted; inline object protected" : "Footnote inserted; inline object protected");
    }
    free(xml.s);
}

/* Apply a change to a shared style after confirmation. */
static int apply_named(Editor *editor, const char *name, const char *family, int id, const char *value)
{
    History history = {0};
    push(editor, &history);
    if (!history.n) {
        message(editor, "Document too large for reversible shared-style edit");
        return 0;
    }
    if (!style_edit_named(editor->d, name, family, id, value)) {
        histfree(&history);
        message(editor, "%s", error_msg);
        return 0;
    }
    publish_format_history(editor, &history);
    message(editor, *name ? "Shared named style changed" : "Default paragraph style changed");
    return 1;
}

/* Alignment is a small enumerated property: no XML vocabulary required. */
static char *alignment_pick(Editor *editor, const char *value)
{
    static const char *labels[] = {"Left", "Centred", "Right", "Fully justified"};
    static const char *values[] = {"left", "center", "right", "justify"};
    size_t sel = 0;
    int k, i;
    if (value) {
        if (!strcmp(value, "center"))
            sel = 1;
        else if (!strcmp(value, "right") || !strcmp(value, "end"))
            sel = 2;
        else if (!strcmp(value, "justify"))
            sel = 3;
    }
    for (; ;) {
        Buf out = {0};
        modal_title(editor, &out, "Paragraph alignment");
        for (i = 0; i < 4; i++) {
            fmt(&out, "\033[%d;3H", i + 3);
            if ((size_t) i == sel)
                color(editor, &out, C_SELECT);
            str(&out, labels[i]);
            color(editor, &out, C_NORMAL);
        }
        fmt(&out, "\033[%d;2H", editor->rows);
        safe_text(editor, &out, "Arrows / Enter   L left  C centre  R right  J justify  Esc", editor->cols - 3);
        outall(out.s, out.n);
        free(out.s);
        k = list_mouse(key(), 3, 4, 0, 4, &sel);
        if (k == K_ESC || k == K_EOF)
            return NULL;
        if (k == K_UP && sel)
            sel--;
        else if (k == K_DOWN && sel < 3)
            sel++;
        else if (k == 'l' || k == 'L')
            return xs(values[0]);
        else if (k == 'c' || k == 'C')
            return xs(values[1]);
        else if (k == 'r' || k == 'R')
            return xs(values[2]);
        else if (k == 'j' || k == 'J')
            return xs(values[3]);
        else if (k == '\r' || k == '\n')
            return xs(values[sel]);
        else if (k == K_RESIZE)
            dimensions(editor);
    }
}

/* A single help entry per editable property, in property-ID order. */
static const char *const property_help[P_N] = {
    "Typeface name, e.g. Liberation Serif or Courier New. No quotes.",
    "Type a size such as 12pt or a relative size such as 120%.",
    "Thickness of letters: normal, bold or numeric weight (100-900).",
    "Upright (normal), italic or slanted (oblique) letters.",
    "Choose the kind of line drawn beneath the text, or none.",
    "Text colour as six hexadecimal digits, e.g. #003399.",
    "Behind text: #RRGGBB (e.g. #FFFF00), or transparent.",
    "Position lines within the margins: left, centre, right or justified.",
    "Indent the whole paragraph from the left, e.g. 0.5in.",
    "Indent the whole paragraph from the right, e.g. 1cm.",
    "Extra indent for first line; negative makes a hanging indent, e.g. -12pt.",
    "Space above the paragraph, e.g. 6pt (not blank lines).",
    "Space below the paragraph, e.g. 6pt (not blank lines).",
    "Line height: normal, percentage (120%) or a fixed length (14pt).",
    "Start this paragraph on a new page or column, or automatic.",
    "Start the following paragraph on a new page/column, or automatic.",
    "Try to keep this paragraph and the following one on the same page.",
    "Try not to split this paragraph between pages.",
    "Minimum lines at the bottom of a page before a split (1-100).",
    "Minimum lines at the top of the next page after a split (1-100).",
    "Default distance between tab stops, e.g. 0.5in or 36pt.",
    "Explicit stops: 1in:L 3in:R:. 4in:D (L/R/C/D alignment, optional leader), or none.",
    "Choose a line through the middle of the text, or none.",
    "Baseline position and relative size: super 58%, sub 58%, or 0% 100% (normal)."
};

/* Enumerated values are chosen, not memorised. The optional final entry
 * opens a free-form editor for fonts and sizes outside the built-in list. */
static char *value_pick(Editor *editor, const char *title, const char *current,
    const char *const *choices, size_t n, const char *custom, const char *hint)
{
    size_t sel = 0, top = 0, i, count = n + (custom != NULL);
    int k, height, y;
    char *result = NULL;
    for (i = 0; current && i < n; i++)
        if (!strcasecmp(current, choices[i])) {
            sel = i;
            break;
        }
    for (; ;) {
        Buf out = {0};
        height = editor->rows - 5;
        if (height < 1)
            height = 1;
        if (sel < top)
            top = sel;
        if (sel >= top + (size_t) height)
            top = sel - height + 1;
        modal_title(editor, &out, title);
        fmt(&out, "\033[2;2H");
        safe_text(editor, &out, hint, editor->cols - 3);
        for (y = 0; y < height && top + (size_t) y < count; y++) {
            i = top + y;
            fmt(&out, "\033[%d;3H", y + 3);
            if (i == sel)
                color(editor, &out, C_SELECT);
            safe_text(editor, &out, i < n ? choices[i] : custom, editor->cols - 4);
            color(editor, &out, C_NORMAL);
        }
        fmt(&out, "\033[%d;2H", editor->rows);
        safe_text(editor, &out, "Arrows / Enter   PgUp / PgDn   Esc cancel", editor->cols - 3);
        outall(out.s, out.n);
        free(out.s);
        k = list_mouse(key(), 3, height, top, count, &sel);
        if (k == K_ESC || k == K_EOF)
            break;
        if (k == K_RESIZE)
            dimensions(editor);
        else if (k == K_UP && sel)
            sel--;
        else if (k == K_DOWN && sel + 1 < count)
            sel++;
        else if (k == K_PGUP)
            sel = sel > (size_t) height ? sel - height : 0;
        else if (k == K_PGDN)
            sel = sel + height < count ? sel + height : count - 1;
        else if (k == K_HOME)
            sel = 0;
        else if (k == K_END)
            sel = count - 1;
        else if (k == '\r' || k == '\n') {
            result = sel < n ? xs(choices[sel]) : prompt_detail(editor, title, current ? current : "", hint);
            break;
        } else if (custom && (k == 'c' || k == 'C')) {
            result = prompt_detail(editor, title, current ? current : "", hint);
            break;
        }
    }
    screenfree(editor);
    return result;
}

/* Separate document/outline numbering from ordinary list numbering. */
static void document_numbering(Editor *editor)
{
    static const char *const formats[] = {"None","Decimal (1, 2, 3)","Lowercase letters (a, b, c)",
        "Uppercase letters (A, B, C)","Lowercase Roman (i, ii, iii)","Uppercase Roman (I, II, III)"};
    const char codes[] = {0,'1','a','A','i','I'};
    OutlineRule rules[10];
    char rows[12][160], levels[16], start[16];
    const char *choices[12];
    char *choice;
    int k, level, format, mode;
    FormField f[5];
    Buf xml = {0};
    if (!outline_rules(editor->d,rules)) {
        message(editor,"Outline numbering style is ambiguous or unsupported");
        return;
    }
    choices[0] = "Preset: Legal numbering (1.1.1.1.)";
    choices[1] = "Preset: No outline numbering";
    for (k = 0; k < 10; k++) {
        Buf example = {0};
        size_t j;
        const char *style = NULL;
        for (j = 0; j < editor->d->n; j++)
            if (!editor->d->b[j].hidden && editor->d->b[j].heading == k+1) {
                const char *name = editor->d->b[j].style;
                if (!style)
                    style = *name ? style_display(editor->d,name,"paragraph") : "(default)";
                else if (strcmp(style,*name ? style_display(editor->d,name,"paragraph") : "(default)")) {
                    style = "(mixed styles)";
                    break;
                }
            }
        outline_example(rules,k,&example);
        snprintf(rows[k],sizeof rows[k],"Level %2d  %-18.18s  %-24.24s  start %d",k+1,
            style ? style : "(semantic heading)",rules[k].protected_level ? "[protected]" :
            example.n ? example.s : "(unnumbered)",rules[k].start);
        free(example.s);
        choices[k+2] = rows[k];
    }
    choice = value_pick(editor," Document numbering ",NULL,choices,12,NULL,
        "Heading level / paragraph style in use / example / starting value");
    if (!choice)
        return;
    for (mode = 0; mode < 12 && strcmp(choice,choices[mode]); mode++)
        ;
    free(choice);
    if (mode < 2) {
        for (k = 0; k < 10; k++) {
            if (rules[k].protected_level) {
                message(editor,"Preset would replace an unsupported outline level");
                return;
            }
            rules[k].format = mode ? 0 : '1';
            rules[k].levels = mode ? 1 : k+1;
            rules[k].start = 1;
            rules[k].prefix[0] = 0;
            strcpy(rules[k].suffix, ".");
        }
        level = -1;
    } else if (mode < 12) {
        char *end;
        long n, m;
        level = mode-2;
        if (rules[level].protected_level) {
            message(editor,"Imported outline level is protected");
            return;
        }
        for (format = 0; format < 5 && codes[format] != rules[level].format; format++)
            ;
        snprintf(levels,sizeof levels,"%d",rules[level].levels);
        snprintf(start,sizeof start,"%d",rules[level].start);
        form_init(f,"Number format",formats[format],"None disables the label at this heading level.");
        form_choices(f,formats,6,format);
        form_init(f+1,"Display levels",levels,"Number of current and ancestor levels to include.");
        form_init(f+2,"Start at",start,"1-999999; restarts after a higher-level heading.");
        form_init(f+3,"Prefix",rules[level].prefix,"Text before the numbering label.");
        form_init(f+4,"Suffix",rules[level].suffix,"Text after the numbering label.");
        if (!form_run(editor," Outline level properties ",f,5,NULL,NULL,NULL,NULL)) {
            form_free(f,5);
            return;
        }
        n = strtol(f[1].value.s,&end,10);
        if (*end || n < 1 || n > level+1) n = -1;
        m = strtol(f[2].value.s,&end,10);
        if (*end || m < 1 || m > 999999) m = -1;
        if (n < 0 || m < 0 || f[3].value.n >= sizeof rules[level].prefix ||
            f[4].value.n >= sizeof rules[level].suffix) {
            form_free(f,5);
            message(editor,"Invalid display levels, start number or label length");
            return;
        }
        for (k = 3; k <= 4; k++) {
            size_t j;
            for (j = 0; j < f[k].value.n; j++)
                if ((unsigned char)f[k].value.s[j] < 32 || (unsigned char)f[k].value.s[j] > 126) {
                    form_free(f,5);
                    message(editor,"Outline prefix/suffix must be printable ASCII");
                    return;
                }
        }
        rules[level].format = codes[f[0].choice];
        rules[level].levels = (int)n;
        rules[level].start = (int)m;
        strcpy(rules[level].prefix,f[3].value.s);
        strcpy(rules[level].suffix,f[4].value.s);
        form_free(f,5);
    } else
        return;
    if (outline_write(editor->d,rules,level,&xml)) {
        if (commit_structure(editor,&xml,1,editor->pos.b))
            message(editor,"Document numbering updated");
    } else
        message(editor,"%s",error_msg);
    free(xml.s);
}

/* Insert simple direct native atoms without converting their labels into
 * document text. The temporary projection is serialized and committed once. */
static int author_atom(Editor *editor,const Buf *raw,int kind,const char *declare)
{
    Doc *doc=editor->d;
    Block *b=&doc->b[editor->pos.b],old;
    Pos a,z;
    Buf xml={0},next={0};
    size_t bi=editor->pos.b,at=editor->pos.p,oldn=doc->n;
    unsigned atom;
    Glyph g;
    int ok=0;
    if(doc->tracked || (b->ro && !b->inline_edit) || !b->style_safe ||
        b->table!=NO_NODE || selection(editor,&a,&z) ||
        (at && at<b->n && path_atom(doc,b->g[at-1].path) &&
         path_atom(doc,b->g[at-1].path)==path_atom(doc,b->g[at].path))) {
        message(editor,"Use an unmarked editable paragraph outside tables and protected objects");
        return 0;
    }
    atom=doc_raw_atom(doc,raw->s,kind);
    g.ch='?';g.path=atom;
    old=*b;
    *b=block_copy(&old);
    glyph_insert(b,at,&g,1);b->changed=1;
    doc_xml(doc,&xml);
    block_free(b);*b=old;
    if(declare) {
        if(!fields_declare(&xml,declare,&next))
            goto fail;
        free(xml.s);xml=next;memset(&next,0,sizeof next);
    }
    if(commit_structure(editor,&xml,0,bi)) {
        if(declare && doc->n>oldn && bi+1<doc->n)
            editor->pos.b=bi+1;
        if(at<=doc->b[editor->pos.b].n)
            editor->pos.p=at;
        ok=1;
    }
    goto done;
fail:
    message(editor,"%s",error_msg);
done:
    free(xml.s);free(next.s);
    return ok;
}

static void insert_bookmark(Editor *editor)
{
    Doc *doc=editor->d;
    Block *b=&doc->b[editor->pos.b];
    XmlTree tree={0};
    char *name;
    size_t i;
    Buf raw={0},xml={0};
    unsigned atom=editor->pos.p<b->n?path_atom(doc,b->g[editor->pos.p].path):0;
    if(atom && doc->paths[atom].atom==ATOM_BOOKMARK) {
        size_t node=doc_atom_node(doc,b,atom),j;
        const char *old=node==NO_NODE?NULL:xml_attr(&doc->tree->n[node],NS_TXT "|name");
        if(old && (tree_is(doc->tree,node,NS_TXT "|bookmark-start") ||
            tree_is(doc->tree,node,NS_TXT "|bookmark-end")) && current_tree(editor,&tree)) {
            size_t a=NO_NODE,z=NO_NODE,k;
            for(k=0;k<tree.count;k++) {
                const char *n=xml_attr(&tree.n[k],NS_TXT "|name");
                const char *ref=xml_attr(&tree.n[k],NS_TXT "|ref-name");
                const char *href=xml_attr(&tree.n[k],NS_XLINK "|href");
                if((ref && !strcmp(ref,old)) || (href && href[0]=='#' && !strcmp(href+1,old))) goto range_refused;
                if(!n || strcmp(n,old)) continue;
                if(tree_is(&tree,k,NS_TXT "|bookmark-start")) {
                    if(a!=NO_NODE) goto range_refused;
                    a=k;
                } else if(tree_is(&tree,k,NS_TXT "|bookmark-end")) {
                    if(z!=NO_NODE) goto range_refused;
                    z=k;
                }
            }
            if(a==NO_NODE || z==NO_NODE || a>=z) goto range_refused;
            if(!doc->tracked && confirm_delete_structure(editor,"Remove both bookmark markers, keep selected text?")) {
                add(&xml,tree.raw[0],tree.n[a].start);
                add(&xml,tree.raw[0]+tree.n[a].end,tree.n[z].start-tree.n[a].end);
                add(&xml,tree.raw[0]+tree.n[z].end,strlen(tree.raw[0])-tree.n[z].end);
                if(commit_structure(editor,&xml,0,editor->pos.b)) message(editor,"Range bookmark removed");
            }
            tree_free(&tree);free(xml.s);return;
range_refused:
            message(editor,"Range bookmark referenced or ambiguous; original preserved");
            tree_free(&tree);return;
        }
        if(old && tree_is(doc->tree,node,NS_TXT "|bookmark") && current_tree(editor,&tree)) {
            for(j=0;j<tree.count;j++)
                if(tree_is(&tree,j,NS_TXT "|bookmark") &&
                    xml_attr(&tree.n[j],NS_TXT "|name") &&
                    !strcmp(old,xml_attr(&tree.n[j],NS_TXT "|name")))
                    break;
            if(j<tree.count) {
                size_t k;
                for(k=0;k<tree.count;k++) {
                    const char *ref=xml_attr(&tree.n[k],NS_TXT "|ref-name");
                    const char *href=xml_attr(&tree.n[k],NS_XLINK "|href");
                    const char *other=xml_attr(&tree.n[k],NS_TXT "|name");
                    if((ref && !strcmp(ref,old)) || (href && href[0]=='#' && !strcmp(href+1,old)) ||
                        (k!=j && tree_is(&tree,k,NS_TXT "|bookmark") && other && !strcmp(other,old))) {
                        message(editor,"Bookmark is referenced or ambiguous; original preserved");
                        tree_free(&tree);free(xml.s);
                        return;
                    }
                }
            }
            if(j<tree.count && !doc->tracked && confirm_delete_structure(editor,"Remove this bookmark?") &&
                tree_replace(&tree,0,tree.n[j].start,tree.n[j].end,NULL,0,&xml) &&
                commit_structure(editor,&xml,0,editor->pos.b))
                message(editor,"Bookmark removed");
            tree_free(&tree);free(xml.s);
            return;
        }
    }
    name=prompt(editor,"Bookmark name (letters, digits, underscore): ","");
    if(!name) return;
    if(!fields_name_valid(name)) {
        message(editor,"Bookmark requires an identifier of 1-63 characters");
        goto done;
    }
    if(!current_tree(editor,&tree)) goto done;
    for(i=0;i<tree.count;i++)
        if(tree_is(&tree,i,NS_TXT "|bookmark") || tree_is(&tree,i,NS_TXT "|bookmark-start") ||
            tree_is(&tree,i,NS_TXT "|reference-mark") || tree_is(&tree,i,NS_TXT "|reference-mark-start")) {
            const char *n=xml_attr(&tree.n[i],NS_TXT "|name");
            if(n && !strcmp(n,name)) {
                message(editor,"Bookmark name already exists");goto done;
            }
        }
    fmt(&raw,"<text:bookmark xmlns:text=\"" NS_TXT "\" text:name=\"%s\"/>",name);
    {
        Pos a,z;
        if(selection(editor,&a,&z)) {
            Block *block=&doc->b[a.b],old;
            Glyph g;
            size_t k;
            Buf start={0},end={0};
            if(a.b!=z.b || doc->tracked || block->ro || !block->style_safe ||
                block->table!=NO_NODE) {message(editor,"Select ordinary text in one editable paragraph");goto done;}
            for(k=a.p;k<z.p;k++) if(path_atom(doc,block->g[k].path)) {
                message(editor,"Range contains a protected field or object");goto done;
            }
            fmt(&start,"<text:bookmark-start xmlns:text=\"" NS_TXT "\" text:name=\"%s\"/>",name);
            fmt(&end,"<text:bookmark-end xmlns:text=\"" NS_TXT "\" text:name=\"%s\"/>",name);
            old=*block;*block=block_copy(&old);
            g.ch='?';g.path=doc_raw_atom(doc,end.s,ATOM_BOOKMARK);glyph_insert(block,z.p,&g,1);
            g.path=doc_raw_atom(doc,start.s,ATOM_BOOKMARK);glyph_insert(block,a.p,&g,1);
            block->changed=1;doc_xml(doc,&xml);block_free(block);*block=old;
            free(start.s);free(end.s);
            if(commit_structure(editor,&xml,0,a.b)) message(editor,"Range bookmark inserted");
            goto done;
        }
    }
    if(author_atom(editor,&raw,ATOM_BOOKMARK,NULL))
        message(editor,"Bookmark inserted");
done:
    free(raw.s);free(name);tree_free(&tree);
}

static void bookmark_manager(Editor *editor)
{
    XmlTree tree={0};
    const char *choices[256];
    size_t nodes[256],count=0,i,j;
    char *choice;
    if(!current_tree(editor,&tree))
        return;
    for(i=0;i<tree.count && count<256;i++)
        if(tree_is(&tree,i,NS_TXT "|bookmark") || tree_is(&tree,i,NS_TXT "|bookmark-start") ||
            tree_is(&tree,i,NS_TXT "|reference-mark") || tree_is(&tree,i,NS_TXT "|reference-mark-start")) {
            const char *name=xml_attr(&tree.n[i],NS_TXT "|name");
            if(name && *name) {choices[count]=name;nodes[count++]=i;}
        }
    if(!count) {message(editor,"No bookmarks or named anchors");goto done;}
    choice=value_pick(editor," Bookmarks and named anchors ",NULL,choices,count,NULL,"Enter jumps to the selected anchor");
    if(!choice) goto done;
    for(i=0;i<count && strcmp(choice,choices[i]);i++) ;
    free(choice);
    if(i<count) {
        size_t at=nodes[i];
        const char *name=choices[i];
        while(at!=NO_NODE && tree.n[at].block==NO_NODE) at=tree.n[at].parent;
        if(at!=NO_NODE && tree.n[at].block<editor->d->n) {
            Block *b;
            outline_jump(editor,tree.n[at].block);
            b=&editor->d->b[editor->pos.b];
            for(j=0;j<b->n;j++) {
                unsigned atom=path_atom(editor->d,b->g[j].path);
                if(atom && editor->d->paths[atom].atom==ATOM_BOOKMARK) {
                    size_t k=doc_atom_node(editor->d,b,atom);
                    const char *n=k==NO_NODE?NULL:xml_attr(&editor->d->tree->n[k],NS_TXT "|name");
                    if(n && !strcmp(n,name)) {editor->pos.p=j;break;}
                }
            }
            message(editor,"Bookmark: %s",name);
        } else message(editor,"Anchor is inside a protected structure");
    }
done:
    tree_free(&tree);
}

static void insert_document_field(Editor *editor)
{
    static const char *const choices[]={"Document title","Document subject","Author","Filename","Word count","Date","Time"};
    static const char *const tags[]={"title","subject","creator","file-name","word-count","date","time"};
    char *choice=value_pick(editor," Insert document field ",NULL,choices,7,NULL,"Native field; Edit > Update fields refreshes caches");
    Buf value={0},raw={0};
    int i;
    if(!choice) return;
    for(i=0;i<7 && strcmp(choice,choices[i]);i++) ;
    free(choice);
    if(i==7 || !fields_value(editor->d,tags[i],&value)) goto done;
    fmt(&raw,"<text:%s xmlns:text=\"" NS_TXT "\"",tags[i]);
    if(!strcmp(tags[i],"file-name")) str(&raw," text:display=\"name-and-extension\"");
    str(&raw,">");
    if(value.n) escxml(&raw,value.s);
    fmt(&raw,"</text:%s>",tags[i]);
    if(author_atom(editor,&raw,ATOM_FIELD,NULL))
        message(editor,"Document field inserted");
done:
    free(value.s);free(raw.s);
}

static void counter_command(Editor *editor,int insert)
{
    XmlTree tree={0};
    SequenceCounter c[FIELD_LIMIT];
    char rows[FIELD_LIMIT][128],*choice=NULL,*name=NULL,id[64];
    const char *choices[FIELD_LIMIT+1],*declare=NULL;
    size_t count,i;
    Buf raw={0},xml={0},next={0};
    if(!current_tree(editor,&tree)) return;
    if(!fields_counters(&tree,c,&count)) {
        message(editor,"Ambiguous or oversized sequence declarations");goto done;
    }
    choices[0]="New named counter...";
    for(i=0;i<count;i++) {
        snprintf(rows[i],sizeof rows[i],"%-24.24s  %4u fields   %s",c[i].name,c[i].count,
            c[i].protected_counter?"Protected/imported scope":c[i].scope?"Chapter scope":"Document scope");
        if(c[i].scope>0 && !c[i].protected_counter) {
            size_t used=strlen(rows[i]);
            snprintf(rows[i]+used,sizeof rows[i]-used," L%d sep %s",c[i].scope,c[i].separator);
        }
        {
            size_t k,used=strlen(rows[i]);
            Buf value={0};
            for(k=0;k<tree.count;k++) if(tree_is(&tree,k,NS_TXT "|sequence")) {
                const char *v=xml_attr(&tree.n[k],NS_TXT "|name");
                if(v && !strcmp(v,c[i].name)) {
                    free(value.s);memset(&value,0,sizeof value);fields_cached(&tree,k,&value);
                }
            }
            if(value.n) snprintf(rows[i]+used,sizeof rows[i]-used," last %.24s",value.s);
            free(value.s);
        }
        choices[i+1]=rows[i];
    }
    choice=value_pick(editor,insert?" Insert counter field ":" Named sequence counters ",NULL,
        choices,count+1,NULL,"Name / occurrences / reset level / separator");
    if(!choice) goto done;
    if(!strcmp(choice,choices[0])) {
        name=prompt(editor,"Counter name (letters, digits, underscore): ","");
        if(!name) goto done;
        if(!fields_name_valid(name)) {message(editor,"Invalid counter identifier");goto done;}
        for(i=0;i<count;i++)
            if(!strcmp(name,c[i].name)) {message(editor,"Counter already exists");goto done;}
        declare=name;
    } else {
        for(i=0;i<count && strcmp(choice,rows[i]);i++) ;
        if(i==count) goto done;
        if(c[i].protected_counter) {message(editor,"Imported counter scope/formula is protected");goto done;}
        name=xs(c[i].name);
        if(!insert) {
            FormField f[4];
            static const char *const actions[]={"Properties","Rename","Merge into existing","Delete unused"};
            char scope[16],*end;
            long level;
            snprintf(scope,sizeof scope,"%d",c[i].scope);
            form_init(f,"Reset level",scope,"0 = whole document; 1-10 = reset at this or a higher heading.");
            form_init(f+1,"Separator",c[i].separator,"One printable ASCII character between chapter and counter.");
            form_init(f+2,"Action",actions[0],"Rename keeps references; merge uses destination scope.");
            form_choices(f+2,actions,4,0);
            form_init(f+3,"Destination","", "New name or existing counter for merge.");
            if(form_run(editor," Counter numbering properties ",f,4,NULL,NULL,NULL,NULL)) {
                if(f[2].choice) {
                    const char *dest=f[2].choice==3?NULL:f[3].value.s;
                    size_t k;
                    for(k=0;k<count && (!dest || strcmp(dest,c[k].name));k++) ;
                    if((f[2].choice==1 && k<count) || (f[2].choice==2 && k==count))
                        message(editor,"Destination must match selected action");
                    else {
                        static const char *const choices[]={"Cancel","Apply"};
                        char *confirm=property_choice(editor," Counter change ","Apply counter change?",choices[0],choices,2);
                        if(confirm && !strcmp(confirm,"Apply")) {
                        doc_xml(editor->d,&xml);
                        if(fields_counter_change(&xml,name,dest,&next) && commit_structure(editor,&next,0,editor->pos.b))
                            message(editor,"Counter updated");
                        else message(editor,"%s",error_msg);
                        }
                        free(confirm);
                    }
                } else {
                level=strtol(f[0].value.s,&end,10);
                if(!f[0].value.n || *end || level<0 || level>10 || f[1].value.n!=1 ||
                    (unsigned char)f[1].value.s[0]<32 || (unsigned char)f[1].value.s[0]>126)
                    message(editor,"Invalid reset level or separator");
                else {
                    doc_xml(editor->d,&xml);
                    if(fields_scope(&xml,name,(int)level,f[1].value.s,&next) &&
                        commit_structure(editor,&next,0,editor->pos.b))
                        message(editor,"Counter numbering updated");
                }
            }
                }
            form_free(f,4);
            goto done;
        }
    }
    if(!insert) {
        doc_xml(editor->d,&xml);
        if(fields_declare(&xml,name,&next)) {
            size_t bi=editor->pos.b,oldn=editor->d->n;
            if(commit_structure(editor,&next,0,bi)) {
                if(editor->d->n>oldn && bi+1<editor->d->n) editor->pos.b=bi+1;
                message(editor,"Counter declared");
            }
        } else message(editor,"%s",error_msg);
        goto done;
    }
    do {
        snprintf(id,sizeof id,"Oddtext_Sequence_%u",++editor->d->serial);
    } while(strstr(tree.raw[0],id));
    fmt(&raw,"<text:sequence xmlns:text=\"" NS_TXT "\" xmlns:style=\"" NS_STY
        "\" xmlns:ooow=\"http://openoffice.org/2004/writer\" text:name=\"%s\" text:ref-name=\"%s\" "
        "style:num-format=\"1\" text:formula=\"ooow:%s+1\">1</text:sequence>",name,id,name);
    if(author_atom(editor,&raw,ATOM_SEQUENCE,declare))
        message(editor,"Counter field inserted");
done:
    free(name);free(choice);free(raw.s);free(xml.s);free(next.s);tree_free(&tree);
}

/* Numbered captions are ordinary, independently styleable paragraphs.
 * The sequence field is a native ODF atom, not part of the caption text. */
static void numbered_caption(Editor *editor)
{
    static const char *const types[]={"Figure","Table","Equation","Custom..."};
    char *choice=value_pick(editor," Numbered caption ",NULL,types,4,NULL,
        "Insert at the cursor in a caption paragraph; counters are shared by category.");
    char *name=NULL,*caption=NULL,id[64];
    const char *declare=NULL;
    XmlTree tree={0};
    SequenceCounter c[FIELD_LIMIT];
    size_t n,i;
    Buf raw={0};
    if(!choice) return;
    name=!strcmp(choice,"Custom...")?prompt(editor,"Counter name: ",""):xs(choice);
    if(!name || !fields_name_valid(name)) goto done;
    if(!current_tree(editor,&tree) || !fields_counters(&tree,c,&n)) goto done;
    for(i=0;i<n && strcmp(c[i].name,name);i++) ;
    if(i==n) declare=name;
    else if(c[i].protected_counter) {message(editor,"Counter is protected");goto done;}
    caption=prompt(editor,"Caption text: ","");
    if(!caption) goto done;
    do {snprintf(id,sizeof id,"Oddtext_Sequence_%u",++editor->d->serial);}
    while(strstr(tree.raw[0],id));
    escxml(&raw,name);str(&raw,"<text:s xmlns:text=\"" NS_TXT "\"/>");
    fmt(&raw,"<text:sequence xmlns:text=\"" NS_TXT "\" xmlns:style=\"" NS_STY
        "\" xmlns:ooow=\"http://openoffice.org/2004/writer\" text:name=\"%s\" text:ref-name=\"%s\" "
        "style:num-format=\"1\" text:formula=\"ooow:%s+1\">1</text:sequence>",name,id,name);
    if(*caption) {
        str(&raw,":<text:s xmlns:text=\"" NS_TXT "\"/>");
        escxml(&raw,caption);
    }
    {
        size_t pic=NO_NODE,cap=NO_NODE,node=NO_NODE,at;
        Buf paragraph={0},xml={0},declared={0};
        if(!strcmp(name,"Figure") &&
            picture_caption_find(editor->d,&tree,editor->pos.b,&pic,&cap)) {
            if(cap!=NO_NODE) {
                message(editor,"Existing figure caption; insert numbering directly in its paragraph");
                if(tree.n[cap].block!=editor->pos.b) goto caption_done;
            } else node=pic;
        } else if(!strcmp(name,"Table"))
            node=tree_ancestor(&tree,tree_block_node(&tree,editor->pos.b),NS_TABLE "|table");
        if(node!=NO_NODE && tree_is(&tree,tree.n[node].parent,NS_OFF "|text")) {
            str(&paragraph,"<text:p xmlns:text=\"" NS_TXT "\">");
            add(&paragraph,raw.s,raw.n);str(&paragraph,"</text:p>");
            at=tree.n[node].end;
            if(tree_replace(&tree,0,at,at,paragraph.s,paragraph.n,&xml)) {
                int ready=1;
                if(declare) {
                    ready=fields_declare(&xml,declare,&declared);
                    if(ready) {free(xml.s);xml=declared;memset(&declared,0,sizeof declared);}
                }
                if(ready && commit_structure(editor,&xml,0,editor->pos.b))
                    message(editor,"Numbered caption inserted");
                else if(!ready) message(editor,"%s",error_msg);
            }
        } else if(author_atom(editor,&raw,ATOM_SEQUENCE,declare))
            message(editor,"Numbered caption inserted");
caption_done:
        free(paragraph.s);free(xml.s);free(declared.s);
    }
done:
    free(choice);free(name);free(caption);free(raw.s);tree_free(&tree);
}

static void cross_reference(Editor *editor,int mode)
{
    XmlTree tree={0};
    size_t nodes[256],count=0,i;
    const char *choices[256];
    Buf rows[256],raw={0},value={0};
    char *choice=NULL;
    memset(rows,0,sizeof rows);
    if(!current_tree(editor,&tree)) return;
    for(i=0;i<tree.count && count<256;i++) {
        const char *name,*category;
        int seq=tree_is(&tree,i,NS_TXT "|sequence");
        if(mode==2 && !seq && !tree_is(&tree,i,NS_TXT "|bookmark-start") &&
            !tree_is(&tree,i,NS_TXT "|reference-mark-start")) continue;
        if(!seq && !tree_is(&tree,i,NS_TXT "|bookmark") &&
            !tree_is(&tree,i,NS_TXT "|bookmark-start") &&
            !tree_is(&tree,i,NS_TXT "|reference-mark") &&
            !tree_is(&tree,i,NS_TXT "|reference-mark-start")) continue;
        name=xml_attr(&tree.n[i],seq?NS_TXT "|ref-name":NS_TXT "|name");
        if(!name || !*name) continue;
        category=seq?xml_attr(&tree.n[i],NS_TXT "|name"):"Heading anchor";
        fmt(&rows[count],"%s: ",category?category:"Sequence");
        if(seq) {
            Buf cached={0};
            fields_cached(&tree,i,&cached);
            if(cached.n) add(&rows[count],cached.s,cached.n);
            free(cached.s);str(&rows[count]," ");
        }
        fmt(&rows[count],"[%s]",name);
        choices[count]=rows[count].s;nodes[count++]=i;
    }
    if(!count) {message(editor,"No numbered captions or named anchors");goto done;}
    choice=value_pick(editor,mode==1?" Insert page reference ":mode==2?" Insert caption text reference ":" Insert cross-reference ",NULL,choices,count,NULL,
        mode==1?"Page number resolved by print pagination.":mode==2?"Full text of a simple caption or range bookmark.":"Caption number or chapter number at a bookmark/named anchor.");
    if(!choice) goto done;
    for(i=0;i<count && strcmp(choice,choices[i]);i++) ;
    if(i<count) {
        size_t node=nodes[i];
        int seq=tree_is(&tree,node,NS_TXT "|sequence");
        const char *name=xml_attr(&tree.n[node],seq?NS_TXT "|ref-name":NS_TXT "|name");
        const char *tag=seq?"sequence-ref":
            (tree_is(&tree,node,NS_TXT "|bookmark") || tree_is(&tree,node,NS_TXT "|bookmark-start"))?
            "bookmark-ref":"reference-ref";
        if(seq) fields_cached(&tree,node,&value);
        fmt(&raw,"<text:%s xmlns:text=\"" NS_TXT "\" text:reference-format=\"%s\" text:ref-name=\"",tag,mode==1?"page":mode==2?"text":seq?"value":"chapter");
        escxml(&raw,name);str(&raw,"\">");
        escxml(&raw,mode?"?":value.n?value.s:"?");
        fmt(&raw,"</text:%s>",tag);
        if(author_atom(editor,&raw,ATOM_FIELD,NULL)) message(editor,"Cross-reference inserted");
    }
done:
    for(i=0;i<count;i++) free(rows[i].s);
    free(choice);free(raw.s);free(value.s);tree_free(&tree);
}

static void refreshed_index_text(Doc *doc,Block *b,XmlTree *tree,Buf *out)
{
    size_t i,j;
    for(i=0;i<b->n;i++) {
        unsigned atom=path_atom(doc,b->g[i].path);
        if(atom && doc->paths[atom].atom==ATOM_BOOKMARK) continue;
        if(atom && doc->paths[atom].atom==ATOM_SEQUENCE) {
            size_t node=doc_atom_node(doc,b,atom);
            const char *id=node==NO_NODE?NULL:xml_attr(&doc->tree->n[node],NS_TXT "|ref-name");
            for(j=0;id && j<tree->count;j++) if(tree_is(tree,j,NS_TXT "|sequence")) {
                const char *v=xml_attr(&tree->n[j],NS_TXT "|ref-name");
                if(v && !strcmp(id,v)) {
                    Buf value={0};
                    if(fields_cached(tree,j,&value)) {
                        if(value.n) add(out,value.s,value.n);
                        while(i+1<b->n && path_atom(doc,b->g[i+1].path)==atom) i++;
                        free(value.s);break;
                    }
                    free(value.s);
                }
            }
            if(id && j<tree->count) continue;
        }
        utfput(out,b->g[i].ch<32?' ':b->g[i].ch);
    }
}

/* Refresh owned index bodies only; foreign cache templates are preserved.
 * All replacements are assembled into the same structural transaction. */
static unsigned update_index_caches(Doc *doc,Buf *xml)
{
    XmlTree tree={0};
    size_t i,j,k,last=0;
    unsigned changed=0;
    Buf out={0};
    if(!tree_parse(&tree,0,"content.xml",xml->s,xml->n) || tree.limited) goto done;
    for(i=0;i<tree.count;i++) if(tree_is(&tree,i,NS_TXT "|index-body")) {
        size_t parent=tree.n[i].parent,first=tree.n[i].first;
        const char *name=xml_attr(&tree.n[parent],NS_TXT "|name"),*category=NULL;
        const char *title=NULL,*title_name=NULL;
        int depth=0;
        Buf body={0};
        if(!name || first==NO_NODE || tree.n[first].kind!=XN_COMMENT ||
            strcmp(tree.n[first].value,"Oddtext unpaginated cache")) continue;
        if(!strcmp(name,"Oddtext Contents") && tree_is(&tree,parent,NS_TXT "|table-of-content")) {
            for(j=tree.n[parent].first;j!=NO_NODE;j=tree.n[j].next)
                if(tree_is(&tree,j,NS_TXT "|table-of-content-source")) {
                    const char *v=xml_attr(&tree.n[j],NS_TXT "|outline-level");
                    const char *a=xml_attr(&tree.n[j],NS_TXT "|use-index-marks");
                    const char *b=xml_attr(&tree.n[j],NS_TXT "|use-index-source-styles");
                    const char *c=xml_attr(&tree.n[j],NS_TXT "|use-outline-level");
                    if(v && (!a || !strcmp(a,"false")) && (!b || !strcmp(b,"false")) &&
                        (!c || !strcmp(c,"true"))) depth=atoi(v);
                }
            if(depth<1 || depth>10) continue;
            title="Contents";title_name="Oddtext Contents Title";
        } else if((!strcmp(name,"Oddtext Figures") && tree_is(&tree,parent,NS_TXT "|illustration-index")) ||
            (!strcmp(name,"Oddtext Tables") && tree_is(&tree,parent,NS_TXT "|table-index"))) {
            for(j=tree.n[parent].first;j!=NO_NODE;j=tree.n[j].next)
                if(tree_is(&tree,j,NS_TXT "|illustration-index-source") || tree_is(&tree,j,NS_TXT "|table-index-source"))
                    category=xml_attr(&tree.n[j],NS_TXT "|caption-sequence-name");
            if(!category) continue;
            title=!strcmp(name,"Oddtext Figures")?"List of Figures":"List of Tables";title_name=name;
        } else continue;
        /* Same conservative shape as the individual refresh commands. */
        for(k=first+1;k<tree.count && tree.n[k].start<tree.n[i].close_start;k++) {
            XmlNode *n=&tree.n[k];
            if(n->kind==XN_TEXT || (tree_is(&tree,k,NS_TXT "|p") && !n->na) ||
                (tree_is(&tree,k,NS_TXT "|s") && n->na==1 && xml_attr(n,NS_TXT "|c")) ||
                (tree_is(&tree,k,NS_TXT "|index-title") && n->na==1 &&
                 xml_attr(n,NS_TXT "|name") && !strcmp(xml_attr(n,NS_TXT "|name"),title_name))) continue;
            break;
        }
        if(k<tree.count && tree.n[k].start<tree.n[i].close_start) continue;
        fmt(&body,"<!--Oddtext unpaginated cache--><text:index-title xmlns:text=\"" NS_TXT "\" text:name=\"%s\"><text:p>%s</text:p></text:index-title>",title_name,title);
        for(j=0;j<doc->n;j++) {
            Block *b=&doc->b[j];
            Buf value={0};
            if(depth) {
                if(b->hidden || b->invisible || !b->heading || b->heading>depth ||
                    b->table!=NO_NODE || (b->ro && !b->inline_edit)) continue;
                if(b->outline_label) {str(&value,b->outline_label);str(&value," ");}
            } else if(!fields_caption(doc,b,category)) continue;
            refreshed_index_text(doc,b,&tree,&value);
            if(value.n) {
                str(&body,"<text:p xmlns:text=\"" NS_TXT "\">");
                if(depth && b->heading>1) fmt(&body,"<text:s text:c=\"%d\"/>",(b->heading-1)*2);
                note_text(&body,value.s);str(&body,"</text:p>");
            }
            free(value.s);
        }
        if(tree.n[i].open_end>=last && (tree.n[i].close_start-tree.n[i].open_end!=body.n ||
            memcmp(xml->s+tree.n[i].open_end,body.s,body.n))) {
            add(&out,xml->s+last,tree.n[i].open_end-last);
            add(&out,body.s,body.n);last=tree.n[i].close_start;changed++;
        }
        free(body.s);
    }
    if(changed) {
        add(&out,xml->s+last,xml->n-last);free(xml->s);*xml=out;memset(&out,0,sizeof out);
    }
done:
    free(out.s);tree_free(&tree);return changed;
}

static void update_fields(Editor *editor)
{
    Buf raw={0},xml={0};
    doc_xml(editor->d,&raw);
    if(fields_refresh(editor->d,&raw,&xml,0)) {
        unsigned indexes=update_index_caches(editor->d,&xml);
        if(raw.n==xml.n && !memcmp(raw.s,xml.s,raw.n))
            message(editor,"Fields already current");
        else if(commit_structure(editor,&xml,0,editor->pos.b))
            message(editor,indexes?"Fields updated; %u index caches refreshed":"Fields updated",indexes);
    } else message(editor,"%s",error_msg);
    {
        XmlTree audit={0};
        if(current_tree(editor,&audit)) {
            unsigned issues=fields_integrity(&audit);
            if(issues) message(editor,"Reference integrity: %u missing, ambiguous or unpaired markers",issues);
        }
        tree_free(&audit);
    }
    free(raw.s);free(xml.s);
}

/* A small named Unicode catalogue plus a validated arbitrary code point.
 * The ASCII names remain legible in a non-Unicode terminal. */
static void special_character(Editor *editor)
{
    static const char *const choices[] = {
        "U+00A0  Non-breaking space",
        "U+00A3  Pound sterling (£)",
        "U+20AC  Euro (€)",
        "U+00A2  Cent (¢)",
        "U+00A5  Yen (¥)",
        "U+00A9  Copyright (©)",
        "U+00AE  Registered (®)",
        "U+2122  Trademark (™)",
        "U+00B0  Degree (°)",
        "U+00B1  Plus-minus (±)",
        "U+00D7  Multiply (×)",
        "U+00F7  Divide (÷)",
        "U+00B5  Micro (µ)",
        "U+2212  Minus (−)",
        "U+2260  Not equal (≠)",
        "U+2264  Less or equal (≤)",
        "U+2265  Greater or equal (≥)",
        "U+2248  Approximately equal (≈)",
        "U+221E  Infinity (∞)",
        "U+221A  Square root (√)",
        "U+222B  Integral (∫)",
        "U+2202  Partial derivative (∂)",
        "U+2207  Nabla (∇)",
        "U+03B1  Alpha (α)",
        "U+03B2  Beta (β)",
        "U+03B3  Gamma (γ)",
        "U+03B4  Delta (δ)",
        "U+03B5  Epsilon (ε)",
        "U+03B8  Theta (θ)",
        "U+03BB  Lambda (λ)",
        "U+03BC  Mu (μ)",
        "U+03C0  Pi (π)",
        "U+03C3  Sigma (σ)",
        "U+03C6  Phi (φ)",
        "U+03C9  Omega (ω)",
        "U+0394  Capital delta (Δ)",
        "U+03A3  Capital sigma (Σ)",
        "U+03A9  Capital omega (Ω)",
        "U+2190  Left arrow (←)",
        "U+2192  Right arrow (→)",
        "U+2191  Up arrow (↑)",
        "U+2193  Down arrow (↓)",
        "U+2013  En dash (–)",
        "U+2014  Em dash (—)",
        "U+2026  Ellipsis (…) ",
        "U+2018  Left single quote (‘)",
        "U+2019  Right single quote (’)",
        "U+201C  Left double quote (“)",
        "U+201D  Right double quote (”)",
        "U+2022  Bullet (•)",
        "U+00E9  E acute (é)",
        "U+00E8  E grave (è)",
        "U+00E0  A grave (à)",
        "U+00F1  N tilde (ñ)",
        "U+00FC  U umlaut (ü)",
        "U+00DF  Sharp S (ß)",
        "U+00E7  C cedilla (ç)",
        "U+0153  OE ligature (œ)"
    };
    const char *hint = "Choose a character, or C for a hexadecimal Unicode code point.";
    char *v, *end;
    const char *hex;
    unsigned long cp;
    size_t i;
    v = value_pick(editor, " Special character ", NULL, choices, sizeof choices / sizeof *choices,
        "Custom code point (U+....)...", hint);
    if (!v)
        return;
    hex = v;
    if (!strncasecmp(hex, "U+", 2) || !strncasecmp(hex, "0x", 2))
        hex += 2;
    cp = strtoul(hex, &end, 16);
    for (i = 0; i < sizeof choices / sizeof *choices; i++)
        if (!strcmp(v, choices[i]))
            break;
    if (end == hex || !isxdigit((unsigned char)*hex) || (*end && i == sizeof choices / sizeof *choices) ||
        cp < 32 || (cp >= 0x7f && cp <= 0x9f) || (cp >= 0xd800 && cp <= 0xdfff) ||
        cp > 0x10ffff || (cp >= 0xfdd0 && cp <= 0xfdef) || (cp&0xffff) >= 0xfffe)
        message(editor, "Invalid Unicode code point");
    else
        insert_char(editor, (uint32_t) cp);
    free(v);
}

static char *property_input(Editor *editor, int id, const char *value)
{
    static const char *const fonts[] = {
        "Liberation Serif",
        "Liberation Sans",
        "Liberation Mono",
        "Times New Roman",
        "Arial",
        "Courier New",
        "Helvetica",
        "Palatino",
        "Bookman",
        "AvantGarde",
        "DejaVu Sans",
        "DejaVu Serif",
        "DejaVu Sans Mono"
    };
    static const char *const sizes[] = {"8pt", "9pt", "10pt", "11pt", "12pt", "14pt", "16pt", "18pt", "20pt", "24pt",
        "28pt", "36pt", "48pt", "72pt"};
    static const char *const weight[] = {"normal", "bold", "100", "200", "300", "400", "500", "600", "700", "800",
        "900"};
    static const char *const italic[] = {"normal", "italic", "oblique"};
    static const char *const lines[] = {"none", "solid", "dotted", "dash", "long-dash", "dot-dash", "dot-dot-dash",
        "wave"};
    static const char *const breaks[] = {"auto", "page", "column"};
    static const char *const keeps[] = {"auto", "always"};
    const char *const *choices = NULL;
    size_t count = 0;
    char label[100];
    snprintf(label, sizeof label, "%s: ", propdefs[id].label);
    if (id == P_FONT)
        return value_pick(editor, "Font family", value, fonts, sizeof fonts / sizeof *fonts,
            "Custom family...", property_help[id]);
    if (id == P_SIZE)
        return value_pick(editor, "Font size", value, sizes, sizeof sizes / sizeof *sizes,
            "Custom size...", property_help[id]);
    if (id == P_COLOUR || id == P_BG) {
        static const char *const colours[] = {"#000000", "#FFFFFF", "#FF0000", "#008000",
            "#0000FF", "#FFFF00", "#00FFFF", "#FF00FF", "#808080", "transparent"};
        return value_pick(editor, label, value, colours, id == P_BG ? 10 : 9,
            "Custom RGB...", property_help[id]);
    }
    if (id == P_ALIGN)
        return alignment_pick(editor, value);
    if (id == P_POSITION) {
        static const char *const positions[] = {"0% 100%", "super 58%", "sub 58%"};
        return value_pick(editor, "Text position", value, positions, 3, "Custom position... ",
            property_help[id]);
    }
    if (id == P_WEIGHT) {
        choices = weight;
        count = sizeof weight / sizeof *weight;
    } else if (id == P_ITALIC) {
        choices = italic;
        count = sizeof italic / sizeof *italic;
    } else if (id == P_UNDER || id == P_STRIKE) {
        choices = lines;
        count = sizeof lines / sizeof *lines;
    } else if (id == P_BREAK || id == P_BREAK_AFTER) {
        choices = breaks;
        count = sizeof breaks / sizeof *breaks;
    } else if (id == P_KEEP_NEXT || id == P_KEEP_TOGETHER) {
        choices = keeps;
        count = sizeof keeps / sizeof *keeps;
        snprintf(label, sizeof label, "%s (auto/always): ", propdefs[id].label);
    } else if (id == P_ORPHANS || id == P_WIDOWS)
        snprintf(label, sizeof label, "%s (1-100): ", propdefs[id].label);
    else if (id == P_TABS)
        snprintf(label, sizeof label, "Tabs (1in:L 3in:R:. 4in:D or none): ");
    else if (id == P_TAB_DISTANCE)
        snprintf(label, sizeof label, "Tab interval (e.g. 0.5in): ");
    if (choices)
        return value_pick(editor, label, value, choices, count, NULL, property_help[id]);
    return prompt_detail(editor, label, value ? value : "", property_help[id]);
}

/* Convenient character formatting, with exactly the same selection/typing
 * semantics as Bold and Italic. Arbitrary family names remain possible. */
static void direct_font(Editor *editor, int id)
{
    Block *block = &editor->d->b[editor->pos.b];
    Resolved r = style_resolve(editor->d, block, inspect_path(editor), id);
    Pos a, z;
    char *v;
    if (!editable(editor))
        return;
    v = property_input(editor, id, r.value ? valueof(&r) : NULL);
    if (!v)
        return;
    if (id == P_SIZE) {
        char *end;
        strtod(v, &end);
        if (*v && !*end) {
            Buf b = {0};
            fmt(&b, "%spt", v);
            free(v);
            v = b.s;
        }
    }
    if (!style_value_valid(id, v))
        message(editor, "Invalid %s: %s", propdefs[id].label, property_help[id]);
    else if (selection(editor, &a, &z))
        apply_property(editor, 1, id, v);
    else {
        editor->path = style_edit_char(editor->d, curpath(editor), id, v);
        editor->typing = 1;
        message(editor, "%s: %s for typing", propdefs[id].label, v);
    }
    free(v);
}

/* A shared edit must be explicitly authorised; Enter defaults to Cancel. */
static int confirm_shared_style(Editor *editor, const char *title)
{
    static const char *const actions[] = {"Cancel", "OK"};
    char *choice = property_choice(editor, title, "Affects all uses and inheritors",
        actions[0], actions, 2);
    int accepted = choice && !strcmp(choice, actions[1]);
    free(choice);
    return accepted;
}

/* Open the formatting inspector at the specified scope and property. */
static void inspector_at(Editor *editor, const char *initial_name, const char *initial_family, int initial_prop)
{
    int k, sel = initial_prop, top = 0, scope = initial_name ? 2 : 0;
    char *named = initial_name ? xs(initial_name) : NULL,
         *family = xs(initial_family ? initial_family : "paragraph");
    char status[512] = "Enter edits locally; N shared style; D document default";
    if (initial_name)
        snprintf(status, sizeof status, "Shared edit affects every use or inheritor of this style");
    else if (editor->selecting)
        snprintf(status, sizeof status, "Marked range: paragraph edits affect all touched paragraphs");
    for (; ;) {
        Buf out = {0}, line = {0};
        Block *block = &editor->d->b[editor->pos.b];
        int chars = scope == 1 || (scope == 2 && !strcmp(family, "text"));
        int y, height = editor->rows - 8, count = chars ? P_ALIGN + 2 : P_N;
        int prop;
        unsigned path = scope == 1 ? inspect_path(editor) : 0;
        if (height < 1)
            height = 1;
        if (sel >= count)
            sel = count - 1;
        if (sel < top)
            top = sel;
        if (sel >= top + height)
            top = sel - height + 1;
        modal_title(editor, &out, "Formatting inspector");
        if (scope == 2) {
            if (*named) {
                fmt(&out, "\033[2;2HShared named style: ");
                fmt(&line, "%s (%s)", style_display(editor->d, named, family), named);
            } else {
                fmt(&out, "\033[2;2HShared default style: ");
                str(&line, family);
            }
            safe_text(editor, &out, line.s, editor->cols - 23);
        } else {
            fmt(&out, "\033[2;2H%s scope%s - ", scope == 1 ? "Character" : "Paragraph",
                editor->selecting ? " (mark)" : "");
            style_summary(editor->d, block, path, &line, 1);
            safe_text(editor, &out, line.s ? line.s : "", editor->cols - 23);
        }
        free(line.s);
        memset(&line, 0, sizeof line);
        fmt(&out, "\033[4;2H%-19s %-21s %s", "Property", "Effective value", "Source style");
        for (y = 0; y < height && top + y < count; y++) {
            int row = top + y, id = chars && row >= P_ALIGN ? P_STRIKE + (row - P_ALIGN) : row;
            Resolved r = scope == 2 ? style_named_resolve(editor->d, named, family, id) : style_resolve(editor->d,
                block,
                path, id);
            Buf buffer = {0};
            Buf source = {0};
            if (!r.source)
                str(&source, "Application default");
            else if (scope == 2 && r.source->part == 1 &&
                !strcmp(r.source->name, named) && !strcmp(r.source->family, family))
                str(&source, "Defined here");
            else if (!*r.source->name)
                str(&source, "Inherited: default style");
            else if (r.source->automatic)
                fmt(&source, "Automatic: %s", r.source->name);
            else
                fmt(&source, "Inherited: %s", style_display(editor->d, r.source->name, r.source->family));
            fmt(&out, "\033[%d;2H", y + 5);
            if (row == sel)
                color(editor, &out, C_SELECT);
            fmt(&out, "%-19s ", propdefs[id].label);
            safe_text(editor, &buffer, valueof(&r), 20);
            str(&out, buffer.s ? buffer.s : "");
            {
                size_t p = 0;
                int w = 0;
                while (p < buffer.n)
                    w += widthch(editor, utfget(buffer.s, buffer.n, &p), w);
                pad(&out, 21 - w);
            }
            free(buffer.s);
            safe_text(editor, &out, source.s, editor->cols - 45);
            free(source.s);
            if (r.unresolved)
                str(&out, " ?");
            color(editor, &out, C_NORMAL);
        }
        prop = chars && sel >= P_ALIGN ? P_STRIKE + (sel - P_ALIGN) : sel;
        if (editor->rows >= 10) {
            const char *hint = property_help[prop];
            size_t len = strlen(hint), split = len;
            int limit = editor->cols - 8;
            if (split > (size_t) limit) {
                split = limit;
                while (split && hint[split] != ' ')
                    split--;
                if (!split)
                    split = limit;
            }
            fmt(&out, "\033[%d;2H", editor->rows - 3);
            color(editor, &out, C_ACCENT);
            str(&out, "Help: ");
            add(&out, hint, split);
            if (split < len) {
                fmt(&out, "\033[%d;8H", editor->rows - 2);
                safe_text(editor, &out, hint + split + (hint[split] == ' '), editor->cols - 8);
            }
            color(editor, &out, C_NORMAL);
        }
        fmt(&out, "\033[%d;2H", editor->rows - 1);
        safe_text(editor, &out, status, editor->cols - 3);
        fmt(&out, "\033[%d;2H", editor->rows);
        safe_text(editor, &out, "Enter edit  R inherit  Tab para/char  N shared  D default  Esc",
            editor->cols - 3);
        outall(out.s, out.n);
        free(out.s);
        k = key();
        if (k == K_MOUSE) {
            size_t ss = (size_t) sel;
            k = list_mouse(k, 5, height, (size_t) top, (size_t) count, &ss);
            sel = (int) ss;
        }
        if (k == K_ESC || k == K_EOF || ui_action(&editor->cfg, k) == A_PROPERTIES)
            break;
        if (k == K_UP && sel)
            sel--;
        else if (k == K_DOWN && sel + 1 < count)
            sel++;
        else if (k == K_HOME)
            sel = 0;
        else if (k == K_END)
            sel = count - 1;
        else if (k == K_PGUP)
            sel = sel > height ? sel - height : 0;
        else if (k == K_PGDN)
            sel = sel + height < count ? sel + height : count - 1;
        else if (k == '\t' || k == 'p' || k == 'c') {
            scope = k == 'p' ? 0 : k == 'c' ? 1 : scope == 0 ? 1 : 0;
            top = 0;
            snprintf(status, sizeof status, "Enter edits locally; N shared style; D document default");
        } else if (k == 'd' || k == 'D') {
            free(named);
            named = xs("");
            free(family);
            family = xs("paragraph");
            scope = 2;
            top = 0;
            snprintf(status, sizeof status,
                "Document default: affects all paragraphs that inherit this property");
        } else if (k == 'n' || k == 'N') {
            const char *f = scope == 1 ? "text" : "paragraph";
            const char *base = scope == 1 ? (path ? editor->d->paths[path].name : "") : block->style;
            const char *name = style_named_base(editor->d, base, f);
            if (scope == 0 && !name) {
                const char *resolved = clear_base(editor->d, base, f);
                if (resolved && !*resolved)
                    name = "";
            }
            if (scope == 2)
                continue;
            if (name) {
                free(named);
                named = xs(name);
                free(family);
                family = xs(f);
                scope = 2;
                top = 0;
                snprintf(status, sizeof status, "Shared edit affects every use or inheritor of this style");
            } else
                snprintf(status, sizeof status,
                    "No editable named style here; D edits document paragraph defaults.");
        } else if (k == K_RESIZE)
            dimensions(editor);
        else if (k == 'r' || k == 'R') {
            if (scope == 2) {
                Resolved r = style_named_resolve(editor->d, named, family, prop);
                if (!r.source || r.source->part != 1 || strcmp(r.source->name, named) ||
                    strcmp(r.source->family, family) || !style_has_local(r.source, prop))
                    snprintf(status, sizeof status, "Property is already inherited");
                else {
                    if (confirm_shared_style(editor, " Reset shared property to inherit? ")) {
                        if (apply_named(editor, named, family, prop, NULL))
                            snprintf(status, sizeof status, "Property reset to inherit (Ctrl-Z to undo)");
                        else
                            snprintf(status, sizeof status, "%s", editor->msg);
                    } else
                        snprintf(status, sizeof status, "Shared style unchanged");
                }
            } else {
                apply_property(editor, scope == 1, prop, NULL);
                snprintf(status, sizeof status, "%s", editor->msg);
            }
        } else if (k == '\r' || k == '\n') {
            Resolved r = scope == 2 ? style_named_resolve(editor->d, named, family, prop) : style_resolve(editor->d,
                &editor->d->b[editor->pos.b],
                scope == 1 ? inspect_path(editor) : 0, prop);
            char *v = property_input(editor, prop, r.value ? valueof(&r) : NULL);
            if (v) {
                if (!style_value_valid(prop, v))
                    snprintf(status, sizeof status, "Invalid value. %s", property_help[prop]);
                else if (scope == 2) {
                    if (confirm_shared_style(editor, " Change shared style everywhere? ")) {
                        if (apply_named(editor, named, family, prop, v))
                            snprintf(status, sizeof status,
                                *named ? "Shared named style updated (Ctrl-Z to undo)" : "Default paragraph style updated (Ctrl-Z to undo)");
                        else
                            snprintf(status, sizeof status, "%s", editor->msg);
                    } else
                        snprintf(status, sizeof status, "Shared style unchanged");
                } else if (apply_property(editor, scope == 1, prop, v))
                    snprintf(status, sizeof status, "Applied locally. Enter edits; Tab changes scope.");
                else
                    snprintf(status, sizeof status, "%s", editor->msg);
                free(v);
            }
        }
    }
    free(named);
    free(family);
    screenfree(editor);
}

/* Run the formatting property inspector. */
static void inspector_impl(Editor *editor, const char *name, const char *family)
{
    inspector_at(editor, name, family, 0);
}

/* Open the default formatting inspection view. */
static void inspector(Editor *editor)
{
    inspector_impl(editor, NULL, NULL);
}

/* Justification is a direct paragraph command, not an inspector shortcut. */
static void alignment(Editor *editor)
{
    Resolved r = style_resolve(editor->d, &editor->d->b[editor->pos.b], 0, P_ALIGN);
    char *v = alignment_pick(editor, r.value);
    screenfree(editor);
    if (v) {
        if (apply_property(editor, 0, P_ALIGN, v))
            message(editor, "Paragraph alignment applied");
        free(v);
    }
}

/* Open the shared document default style editor. */
static void default_style(Editor *editor)
{
    inspector_at(editor, "", "paragraph", P_ALIGN);
}

/* Apply a common character style as the innermost style layer. Other
 * character properties remain intact; repeated application is a no-op. */
static unsigned named_path(Doc *doc, unsigned path, const char *name)
{
    Buf buffer = {0};
    unsigned result;
    if (!*name)
        return 0;
    if (path && !strcmp(doc->paths[path].name, name))
        return path;
    str(&buffer, "<text:span xmlns:text=\"" NS_TXT "\" text:style-name=\"");
    escxml(&buffer, name);
    str(&buffer, "\">");
    result = pathadd(doc, path, buffer.s, "</text:span>", name);
    free(buffer.s);
    return result;
}

/* Apply a named character style to the selection or typing state. */
static int apply_character_style(Editor *editor, const char *name)
{
    Pos position, z;
    size_t i, j, lo, hi;
    Block *block;
    int modified = 0;
    if (!editable(editor))
        return 0;
    if (!selection(editor, &position, &z)) {
        editor->path = named_path(editor->d, curpath(editor), name);
        editor->typing = 1;
        message(editor, *name ? "Character style set for typing" : "Plain character formatting set for typing");
        return 1;
    }
    for (i = position.b; i <= z.b; i++) {
        block = &editor->d->b[i];
        if (block->hidden || block->invisible)
            continue;
        lo = i == position.b ? position.p : 0;
        hi = i == z.b ? z.p : block->n;
        if (lo == hi)
            continue;
        if (block->ro) {
            message(editor, "Selection includes protected text");
            return 0;
        }
        for (j = lo; j < hi; j++) {
            unsigned path = block->g[j].path;
            if (*name ? (!path || strcmp(editor->d->paths[path].name, name)) : path != 0)
                modified = 1;
        }
    }
    if (modified) {
        change(editor);
        for (i = position.b; i <= z.b; i++) {
            unsigned old = (unsigned) - 1, next = 0;
            block = &editor->d->b[i];
            if (block->hidden || block->invisible)
                continue;
            lo = i == position.b ? position.p : 0;
            hi = i == z.b ? z.p : block->n;
            for (j = lo; j < hi; j++) {
                if (old != block->g[j].path) {
                    old = block->g[j].path;
                    next = named_path(editor->d, old, name);
                }
                if (next != old) {
                    block->g[j].path = next;
                    block->changed = 1;
                }
            }
        }
    }
    editor->typing = 0;
    message(editor, *name ? "Character style applied" : "Character formatting cleared");
    return 1;
}

typedef struct {
    Doc *doc;
    const char *family, **names;
} NewStyleForm;

/* Creating a revision is the final validation step. Get the old version
 * before entering the dialog and publish one undo entry after success. */
static int new_style_check(FormField *fields, void *context)
{
    NewStyleForm *f = context;
    return style_create_named(f->doc, fields[0].value.s, f->family,
        f->names[fields[1].choice]) ? -1 : 0;
}

/* A small manager of common paragraph and character styles. Automatic
 * styles deliberately remain in the legacy picker and structure view. */
static void named_styles(Editor *editor)
{
    int chars = 0, k;
    size_t sel = 0, top = 0;
    char status[256] = "E edits shared style; Enter applies; default is editable";
    for (; ;) {
        const char *family = chars ? "text" : "paragraph", **names, *chosen;
        size_t i, j, n = 0;
        int height, y;
        Buf out = {0};
        dimensions(editor);
        height = editor->rows - 5;
        names = xmalloc((editor->d->ns + 1)*sizeof *names);
        names[n++] = "";
        for (i = 0; i < editor->d->ns; i++) {
            Style *s = &editor->d->styles[i], *active;
            if (s->part != 1 || s->automatic || !*s->name || strcmp(s->family, family) || !style_in_source(editor->d,
                    s))
                continue;
            active = style_find(editor->d, s->name, family);
            if (!active || active->part != 1 || active->automatic)
                continue;
            for (j = 1; j < n; j++)
                if (!strcmp(names[j], s->name))
                    break;
            if (j == n)
                names[n++] = s->name;
        }
        if (height < 1)
            height = 1;
        if (sel >= n)
            sel = n - 1;
        if (sel < top)
            top = sel;
        if (sel >= top + (size_t) height)
            top = sel - height + 1;
        modal_title(editor, &out, chars ? "Named character styles" : "Named paragraph styles");
        for (y = 0; y < height && top + (size_t) y < n; y++) {
            size_t idx = top + y;
            Buf line = {0};
            Style *s = style_find(editor->d, names[idx], family);
            fmt(&out, "\033[%d;3H", y + 3);
            if (idx == sel)
                color(editor, &out, C_SELECT);
            if (!idx)
                str(&line, chars ? "(Clear character formatting)" : "(Default paragraph style)");
            else {
                str(&line, s && *s->display ? s->display : names[idx]);
                if (s && *s->parent)
                    fmt(&line, "  <- %s", style_display(editor->d, s->parent, family));
            }
            safe_text(editor, &out, line.s, editor->cols - 5);
            free(line.s);
            color(editor, &out, C_NORMAL);
        }
        fmt(&out, "\033[%d;2H", editor->rows - 1);
        safe_text(editor, &out, status, editor->cols - 3);
        fmt(&out, "\033[%d;2H", editor->rows);
        safe_text(editor, &out, "Tab family  N new  E edit  R rename  Del delete  Enter apply  Esc",
            editor->cols - 3);
        outall(out.s, out.n);
        free(out.s);
        k = list_mouse(key(), 3, height, top, n, &sel);
        chosen = names[sel];
        if (k == K_ESC || k == K_EOF) {
            free(names);
            break;
        }
        if (k == K_UP && sel)
            sel--;
        else if (k == K_DOWN && sel + 1 < n)
            sel++;
        else if (k == '\t') {
            chars = !chars;
            sel = top = 0;
            *status = 0;
        } else if (k == 'n' || k == 'N') {
            FormField fields[2];
            NewStyleForm f;
            const char **parents = xmalloc(n*sizeof *parents);
            size_t old = editor->d->version, newver;
            parents[0] = chars ? "(No parent)" : "(Document default)";
            for (i = 1; i < n; i++)
                parents[i] = style_display(editor->d, names[i], family);
            form_init(&fields[0], "New style name", "", "A unique name, up to 80 bytes.");
            form_init(&fields[1], "Parent style", parents[sel], "Left / Right or F4: select a parent style.");
            form_choices(&fields[1], parents, (int) n, (int) sel);
            f.doc = editor->d;
            f.family = family;
            f.names = names;
            if (form_run(editor, chars ? " New character style " : " New paragraph style ",
                    fields, 2, NULL, new_style_check, NULL, &f)) {
                newver = editor->d->version;
                editor->d->version = old;
                change(editor);
                editor->d->version = newver;
                sel = n;
                snprintf(status, sizeof status, "Named style created; E edits, Enter applies");
                message(editor, "Named style created");
            }
            free(parents);
            form_free(fields, 2);
        } else if (k == 'r' || k == 'R' || k == K_DEL || k == 'd' || k == 'D') {
            if (!*chosen)
                snprintf(status, sizeof status, "Document defaults cannot be renamed or deleted");
            else {
                int rename = k == 'r' || k == 'R';
                History history = {0};
                char *v = rename ? prompt_detail(editor, " Rename style ", style_display(editor->d, chosen,
                        family),
                    "Changes the visible name only. All existing style references remain valid.") :
                    prompt(editor, "Delete this style if unused? (y/N): ", "");
                if (v && (rename || *v == 'y' || *v == 'Y')) {
                    if (rename && !strcmp(v, style_display(editor->d, chosen, family)))
                        snprintf(status, sizeof status, "Style name unchanged");
                    else {
                        push(editor, &history);
                        if (!history.n)
                            snprintf(status, sizeof status,
                                "Document too large for reversible shared-style edit");
                        else if (style_manage_named(editor->d, chosen, family, rename ? v : NULL)) {
                            publish_format_history(editor, &history);
                            snprintf(status, sizeof status,
                                rename ? "Named style renamed (Ctrl-Z to undo)" : "Named style deleted (Ctrl-Z to undo)");
                            message(editor, "%s", status);
                        } else
                            snprintf(status, sizeof status, "%.250s", error_msg);
                        histfree(&history);
                    }
                }
                free(v);
            }
        } else if (k == 'e' || k == 'E') {
            if (*chosen || !chars)
                inspector_impl(editor, chosen, family);
            else
                snprintf(status, sizeof status, "Choose a named character style to edit");
        } else if (k == '\r' || k == '\n') {
            int ok = chars ? apply_character_style(editor, chosen) : apply_para_style(editor, chosen, -1);
            if (ok) {
                if (!chars)
                    message(editor, "Paragraph style applied");
                free(names);
                break;
            }
            snprintf(status, sizeof status, "%.250s", editor->msg);
        }
        free(names);
    }
    screenfree(editor);
}

/* =====================================================================
 * XML tree inspection
 * ===================================================================== */

/* Collect XML nodes visible in the expanded structure tree. */
static size_t tree_visible(XmlTree *tree, const unsigned char *collapsed, size_t *list)
{
    size_t i, n = 0;
    int skip = -1;
    for (i = 0; i < tree->count; i++) {
        XmlNode *node = &tree->n[i];
        if (skip >= 0 && (int) node->depth > skip)
            continue;
        skip = -1;
        list[n++] = i;
        if (collapsed[i] && node->first != NO_NODE)
            skip = (int) node->depth;
    }
    return n;
}

/* Show details of the selected XML tree node. */
static void node_details(Editor *editor, XmlNode *node)
{
    Buf *lines;
    size_t n = node->na + 2, i, top = 0;
    int k;
    lines = calloc(n, sizeof *lines);
    if (!lines)
        return;
    tree_label(node, &lines[0], 0);
    for (i = 0; i < node->na; i++) {
        Buf tmp = {0};
        fmt(&lines[i + 1], "%lu @%s = ", (unsigned long) i + 1, xml_short(node->a[i].name, &tmp));
        str(&lines[i + 1], node->a[i].value);
        free(tmp.s);
    }
    str(&lines[n - 1], node->value);
    for (; ;) {
        Buf out = {0};
        int y, height = editor->rows - 3;
        modal_title(editor, &out, "XML node attributes");
        for (y = 0; y < height && top + (size_t) y < n; y++) {
            fmt(&out, "\033[%d;2H", y + 3);
            safe_text(editor, &out, lines[top + y].s ? lines[top + y].s : "", editor->cols - 3);
        }
        fmt(&out, "\033[%d;2H", editor->rows);
        str(&out, "Up/Down scroll  Esc return");
        outall(out.s, out.n);
        free(out.s);
        k = key();
        if (k == K_ESC || k == K_EOF || k == '\r')
            break;
        if (k == K_DOWN && top + 1 < n)
            top++;
        if (k == K_UP && top)
            top--;
        if (k == K_RESIZE)
            dimensions(editor);
    }
    for (i = 0; i < n; i++)
        free(lines[i].s);
    free(lines);
}

/* Run the interactive XML structure inspector. */
static void structure(Editor *editor)
{
    XmlTree tree;
    size_t *list, n, sel = 0, top = 0, i;
    unsigned char *collapsed;
    int k;
    busy_begin("Building ODT structure", 1);
    tree_build(editor->d, &tree, 1);
    activity_done(editor);
    if (!tree.count) {
        message(editor, "No XML structure available");
        tree_free(&tree);
        return;
    }
    list = xmalloc(tree.count * sizeof *list);
    collapsed = calloc(tree.count, 1);
    if (!collapsed) {
        free(list);
        tree_free(&tree);
        return;
    }
    for (i = 0; i < tree.count; i++) {
        XmlNode *x = &tree.n[i];
        if (x->part != 0 || x->depth >= 2)
            collapsed[i] = 1;
        if (x->part == 0 && (!strcmp(x->name, NS_OFF "|body") || !strcmp(x->name, NS_OFF "|text")))
            collapsed[i] = 0;
    }
    for (; ;) {
        Buf out = {0};
        size_t at;
        XmlNode *node;
        int y, height = editor->rows - 5;
        n = tree_visible(&tree, collapsed, list);
        if (sel >= n)
            sel = n - 1;
        at = list[sel];
        node = &tree.n[at];
        if (sel < top)
            top = sel;
        if (sel >= top + (size_t) height)
            top = sel - height + 1;
        modal_title(editor, &out, "ODT structure");
        for (y = 0; y < height && top + (size_t) y < n; y++) {
            size_t j = list[top + y];
            XmlNode *x = &tree.n[j];
            Buf buffer = {0};
            int indent = (int) x->depth * 2;
            if (indent > editor->cols / 3)
                indent = editor->cols / 3;
            fmt(&out, "\033[%d;2H", y + 3);
            if (j == at)
                color(editor, &out, C_SELECT);
            pad(&out, indent);
            str(&out, x->first == NO_NODE ? "  " : collapsed[j] ? "+ " : "- ");
            tree_label(x, &buffer, 0);
            safe_text(editor, &out, buffer.s, editor->cols - indent - 5);
            color(editor, &out, C_NORMAL);
            free(buffer.s);
        }
        fmt(&out, "\033[%d;2H%lu attributes, node %lu/%lu", editor->rows - 2, (unsigned long) node->na,
            (unsigned long) at + 1,
            (unsigned long) tree.count);
        fmt(&out, "\033[%d;2H", editor->rows - 1);
        safe_text(editor, &out, "Arrows navigate/expand  Enter jump  Esc return", editor->cols - 3);
        fmt(&out, "\033[%d;2H", editor->rows);
        safe_text(editor, &out, "I Inspect  A Edit attribute  E Edit style  N Insert  D Delete  +/- Move",
            editor->cols - 3);
        outall(out.s, out.n);
        free(out.s);
        k = list_mouse(key(), 3, height, top, n, &sel);
        if (k == K_ESC || k == K_EOF || ui_action(&editor->cfg, k) == A_TREE)
            break;
        if (k == K_UP && sel)
            sel--;
        else if (k == K_DOWN && sel + 1 < n)
            sel++;
        else if (k == K_PGUP)
            sel = sel > (size_t) height ? sel - height : 0;
        else if (k == K_PGDN)
            sel = sel + (size_t) height < n ? sel + height : n - 1;
        else if (k == K_RIGHT) {
            collapsed[at] = 0;
        } else if (k == K_LEFT) {
            if (!collapsed[at] && node->first != NO_NODE)
                collapsed[at] = 1;
            else if (node->parent != NO_NODE) {
                for (i = 0; i < n; i++)
                    if (list[i] == node->parent) {
                        sel = i;
                        break;
                    }
            }
        } else if (k == 'i' || k == 'I')
            node_details(editor, node);
        else if (k == 'a' || k == 'A' || k == 'n' || k == 'N' || k == 'd' || k == 'D' || k == '+' || k == '-') {
            Buf xml = {0};
            int ok = 0, part = node->part;
            size_t target = node->block < editor->d->n ? node->block : editor->pos.b;
            if (editor->d->tracked) {
                message(editor, "Tracked changes: document protected");
                break;
            }
            if (k == 'a' || k == 'A') {
                char *v, *end;
                unsigned long num;
                node_details(editor, node);
                v = prompt(editor, "Attribute number: ", "");
                if (!v)
                    continue;
                num = strtoul(v, &end, 10);
                if (*end || !num || num > node->na) {
                    free(v);
                    message(editor, "Invalid attribute number");
                    break;
                }
                free(v);
                v = prompt(editor, "New value: ", node->a[num - 1].value);
                if (!v)
                    continue;
                if (node->part == 1 || tree_ancestor(&tree, at, NS_OFF "|automatic-styles") != NO_NODE) {
                    char *yes = prompt(editor, "Shared property: change every use? (y/N): ", "");
                    if (!yes || (*yes != 'y' && *yes != 'Y')) {
                            free(v);
                        continue;
                    }
                }
                ok = struct_attribute(editor->d, &tree, at, node->a[num - 1].name, v, &xml);
                free(v);
            } else if (k == 'n' || k == 'N')
                ok = struct_node_insert(&tree, at, &xml);
            else if (k == 'd' || k == 'D') {
                char *v = prompt(editor, "Delete selected paragraph? (y/N): ", "");
                if (!v)
                    continue;
                if (*v == 'y' || *v == 'Y')
                    ok = struct_node_delete(&tree, at, &xml);
                else {
                    free(v);
                    continue;
                }
                free(v);
            } else {
                ok = struct_node_move(&tree, at, k == '+' ? 1 : -1, &xml);
                if (ok) {
                    if (k == '+' && target + 1 < editor->d->n)
                        target++;
                    if (k == '-' && target)
                        target--;
                }
            }
            if (ok)
                commit_structure(editor, &xml, part, target);
            else
                message(editor, "%s", error_msg);
            free(xml.s);
            break;
        } else if (k == 'e' || k == 'E') {
            size_t j = at;
            while (j != NO_NODE && strcmp(tree.n[j].name, NS_STY "|style") && strcmp(tree.n[j].name,
                    NS_STY "|default-style"))
                j = tree.n[j].parent;
            if (j != NO_NODE && tree.n[j].part == 1) {
                const char *name = xml_attr(&tree.n[j], NS_STY "|name"), *family = xml_attr(&tree.n[j],
                    NS_STY "|family");
                if (!name && !strcmp(tree.n[j].name, NS_STY "|default-style"))
                    name = "";
                if (name && family && (!strcmp(family, "paragraph") || (*name && !strcmp(family, "text"))) &&
                    tree.n[j].parent != NO_NODE
                    && !strcmp(tree.n[tree.n[j].parent].name, NS_OFF "|styles")) {
                    inspector_impl(editor, name, family);
                    break;
                }
            }
        } else if (k == '\r' || k == '\n') {
            size_t j = at;
            while (j != NO_NODE && tree.n[j].block == NO_NODE)
                j = tree.n[j].parent;
            if (j != NO_NODE && tree.n[j].block < editor->d->n && !editor->d->b[tree.n[j].block].invisible) {
                editor->pos.b = tree.n[j].block;
                editor->pos.p = 0;
                editor->selecting = editor->typing = 0;
                editor->preferred = -1;
                message(editor, "Jumped from XML structure");
                break;
            }
            collapsed[at] = !collapsed[at];
        } else if (k == K_RESIZE)
            dimensions(editor);
    }
    free(list);
    free(collapsed);
    tree_free(&tree);
    screenfree(editor);
}

/* =====================================================================
 * Command availability, menus and mouse handling
 * ===================================================================== */

/* Menu and keyboard commands share a single registry, including custom bindings. */
static int available(Editor *editor, int a)
{
    Block *block = &editor->d->b[editor->pos.b];
    Pos position, z;
    int marked = selection(editor, &position, &z);
    switch (a) {
    case A_UNDO:
        return editor->undo.n != 0;
    case A_REDO:
        return editor->redo.n != 0;
    case A_CLEAR:
        return editor->selecting != 0;
    case A_CUT:
    case A_COPY:
    case A_SHARED_COPY:
    case A_SHARED_CUT:
        return marked;
    case A_SHARED_PASTE:
    case A_SHARED_TEXT:
        return !block->ro;
    case A_PASTE:
        return !block->ro;
    case A_NEXT:
    case A_FIND_PREV:
        return editor->search != NULL;
    case A_BOLD:
    case A_ITALIC:
    case A_UNDERLINE:
    case A_STRIKE:
    case A_SUPER:
    case A_SUB:
    case A_FONT:
    case A_FONT_SIZE:
        return marked || !block->ro;
    case A_STYLE:
        return !block->ro && block->style_safe;
    case A_LIST_NUMBERING:
        return !block->ro && block->list_ordered;
    case A_CAPTION:
        return !editor->d->tracked;
    case A_LIST_INDENT:
    case A_LIST_OUTDENT:
        return !block->ro && block->list != NO_NODE;
    case A_CLEAR_FORMAT:
        return !block->ro || marked;
    case A_LIST_GROUP_JOIN:
    case A_LIST:
    case A_PARAGRAPH:
        return !block->ro;
    case A_BREAK:
    case A_TAB:
    case A_SPECIAL:
        return !block->ro || block->inline_edit;
    case A_INSERT_TABLE:
        return !block->ro && block->table == NO_NODE;
    case A_PAGE_BREAK:
        return !block->ro && block->style_safe && block->table == NO_NODE && block->list == NO_NODE;
    case A_DOCUMENT_NUMBERING:
    case A_COUNTER_MANAGER:
    case A_NUMBERED_CAPTION:
    case A_PAGE_REFERENCE:
    case A_CAPTION_REFERENCE:
    case A_CROSS_REFERENCE:
    case A_INSERT_COUNTER:
    case A_INSERT_FIELD:
    case A_INSERT_BOOKMARK:
    case A_UPDATE_FIELDS:
    case A_HEADER:
    case A_FOOTER:
    case A_PAGE_SETUP:
    case A_METADATA:
    case A_LIST_FIGURES:
    case A_LIST_TABLES:
    case A_TOC:
        return !editor->d->tracked;
    case A_SECTION_COLUMNS:
        return !editor->d->tracked;
    case A_SECTION:
        return !editor->d->tracked && !block->ro && block->style_safe;
    case A_TEXT_FRAME:
    case A_PICTURE:
        return !editor->d->tracked;
    case A_FOOTNOTE:
    case A_ENDNOTE:
        return !editor->d->tracked && (block->heading || !strcmp(block->label, "p"));
    case A_HYPERLINK:
        return !editor->d->tracked && (block->heading || !strcmp(block->label, "p"));
    case A_GRID:
    case A_COPY_TABLE:
        return block->table != NO_NODE;
    case A_DELETE:
        return marked || !block->ro || block->inline_edit;
    case A_DELETE_TABLE:
        return !editor->d->tracked && (block->table != NO_NODE || !strcmp(block->label, "table"));
    case A_ADD_ROW:
    case A_DEL_ROW:
    case A_ADD_COL:
    case A_DEL_COL:
    case A_MERGE_CELLS:
    case A_SPLIT_CELL:
    case A_TABLE_FORMAT:
        return block->table != NO_NODE && !editor->d->tracked;
    default:
        return 1;
    }
}

/* Determine the checkmark state of a toggle command. */
static int checked(Editor *editor, int a)
{
    unsigned b = glyph_bits(editor->d, &editor->d->b[editor->pos.b], curpath(editor));
    switch (a) {
    case A_BOLD:
        return !!(b & BOLD);
    case A_ITALIC:
        return !!(b & ITALIC);
    case A_UNDERLINE:
        return !!(b & UNDER);
    case A_STRIKE:
        return !!(b & STRIKE);
    case A_SUPER:
        return !!(b&SUPER);
    case A_SUB:
        return !!(b&SUB);
    case A_REVEAL:
        return editor->reveal;
    case A_TEXT_VIEW:
        return editor->text_view;
    case A_EXPAND_OBJECTS:
        return editor->cfg.expand_objects;
    case A_OUTLINE_PANE:
        return editor->pane_requested;
    case A_MOUSE:
        return mouse_on;
    case A_MARK:
        return editor->selecting != 0;
    default:
        return 0;
    }
}

/* Locate a menu at the supplied screen coordinates. */
static int menu_hit(Editor *editor, int x)
{
    int m;
    for (m = 0; m < M_COUNT; m++)
        if (editor->mx[m] && x >= editor->mx[m] && x <= editor->me[m])
            return m;
    return -1;
}

/* Run the menu interaction loop and dispatch the selected command. */
static int menu_loop(Editor *editor, int m)
{
    static const int file_items[] = {
        A_NEW,
        A_OPEN,
        A_SAVE,
        A_SAVE_AS,
        A_NONE,
        A_METADATA,
        A_PAGE_SETUP,
        A_NONE,
        A_PRINT,
        A_PREVIEW,
        A_POSTSCRIPT,
        A_PDF,
        A_HTML,
        A_MARKDOWN,
        A_NONE,
        A_RECOVERY,
        A_QUIT
    };
    static const int format_items[] = {
        A_FONT,
        A_FONT_SIZE,
        A_BOLD,
        A_ITALIC,
        A_UNDERLINE,
        A_STRIKE,
        A_SUPER,
        A_SUB,
        A_CLEAR_FORMAT,
        A_NONE,
        A_ALIGNMENT,
        A_STYLE,
        A_HEADING_LEVEL,
        A_PROPERTIES,
        A_NAMED_STYLES,
        A_DEFAULT_STYLE,
        A_NONE,
        A_DOCUMENT_NUMBERING,
        A_COUNTER_MANAGER,
        A_SECTION_COLUMNS,
        A_LIST_NUMBERING,
        A_LIST_INDENT,
        A_LIST_OUTDENT,
        A_LIST_GROUP_JOIN
    };
    static const int edit_items[] = {
        A_UNDO,
        A_REDO,
        A_MARK,
        A_CLEAR,
        A_CUT,
        A_COPY,
        A_PASTE,
        A_SHARED_TEXT,
        A_FIND,
        A_NEXT,
        A_FIND_PREV,
        A_REPLACE,
        A_SELECT_ALL,
        A_DELETE,
        A_CANONICALIZE,
        A_UPDATE_FIELDS,
        A_SPELL,
        A_SHARED_CLEAR
    };
    static const int view_items[] = {
        A_REVEAL,
        A_TEXT_VIEW,
        A_EXPAND_OBJECTS,
        A_TREE,
        A_OUTLINE,
        A_BOOKMARK_MANAGER,
        A_OUTLINE_PANE,
        A_STATS,
        A_DIAGNOSTICS,
        A_REDRAW,
        A_NONE,
        A_DOC_HOME,
        A_DOC_END,
        A_PARAPREV,
        A_PARANEXT,
        A_HEADING_PREV,
        A_HEADING_NEXT,
        A_REF_PREV,
        A_REF_NEXT,
        A_BODY_FOLD,
        A_UNFOLD_ALL
    };
    int items[A_COUNT], n = 0, sel = 0, top = 0, k = 0, action = A_NONE, previous = -1, drawn_sel = -1,
        drawn_top = -1,
        drawn_rows = 0, drawn_cols = 0, overlay_h = 0;
    editor->mouse_down = 0;
    for (; ;) {
        Buf buffer = {0};
        int a, i, w = 0, labelw = 0, keyw = 0, x, y, h, r, role, act, full;
        full = previous != m || drawn_rows != editor->rows || drawn_cols != editor->cols;
        if (previous != m) {
            sel = top = 0;
        }
        if (full) {
            /* Restore old overlay once when switching menus/resizing, not
             * on every highlight movement. */
            for (r = 2; r < overlay_h + 4 && r < editor->screenrows; r++) {
                free(editor->screen[r]);
                editor->screen[r] = NULL;
            }
            editor->menu = m;
            render(editor);
            previous = m;
            drawn_rows = editor->rows;
            drawn_cols = editor->cols;
        }
        n = 0;
        if (m == M_FILE) {
            n = sizeof file_items / sizeof *file_items;
            memcpy(items, file_items, sizeof file_items);
        } else if (m == M_FORMAT) {
            n = sizeof format_items / sizeof *format_items;
            memcpy(items, format_items, sizeof format_items);
        } else if (m == M_EDIT) {
            n = sizeof edit_items / sizeof *edit_items;
            memcpy(items, edit_items, sizeof edit_items);
        } else if (m == M_VIEW) {
            n = sizeof view_items / sizeof *view_items;
            memcpy(items, view_items, sizeof view_items);
        } else {
            for (a = 1; a < A_COUNT; a++)
                if (commands[a].menu == m)
                    items[n++] = a;
        }
        for (i = 0; i < n; i++) {
            char binding[32];
            int l;
            a = items[i];
            if (!a)
                continue;
            l = (int) strlen(commands[a].label);
            ui_keys(&editor->cfg, a, binding, sizeof binding, 1);
            if (a == A_CLEAR && !*binding)
                strcpy(binding, "Esc");
            if (l > labelw)
                labelw = l;
            if ((int) strlen(binding) > keyw)
                keyw = (int) strlen(binding);
        }
        h = editor->rows - 5;
        if (h > n)
            h = n;
        if (h < 1)
            h = 1;
        if (sel < top)
            top = sel;
        if (sel >= top + h)
            top = sel - h + 1;
        if (top > n - h)
            top = n - h;
        w = labelw + keyw + 8;
        if (w > editor->cols)
            w = editor->cols;
        x = editor->mx[m] ? editor->mx[m] : 1;
        if (x + w - 1 > editor->cols)
            x = editor->cols - w + 1;
        labelw = w - keyw - 8;
        if (labelw < 4) {
            keyw = 0;
            labelw = w - 8;
        }
        full = full || top != drawn_top;
        if (full) {
            str(&buffer, "\033[?25l");
            color(editor, &buffer, C_MENU);
            box_rule(editor, &buffer, x, 3, w, 'l', 'k', NULL);
        }
        for (y = 0; y < h; y++) {
            char binding[32];
            if (!full && top + y != sel && top + y != drawn_sel)
                continue;
            a = items[top + y];
            if (!a) {
                color(editor, &buffer, C_MENU);
                box_rule(editor, &buffer, x, y + 4, w, 't', 'u',
                    m == M_VIEW ? " Navigation " : NULL);
                continue;
            }
            role = top + y == sel ? C_MENU_SEL : available(editor, a) ? C_MENU : C_DISABLED;
            fmt(&buffer, "\033[%d;%dH", y + 4, x);
            color(editor, &buffer, C_MENU);
            line_art(editor, &buffer, 'x', 1);
            color(editor, &buffer, role);
            str(&buffer, " ");
            str(&buffer, appearance_pip(checked(editor, a), !editor->ascii && wcwidth((wchar_t) 0x2022) == 1));
            str(&buffer, " ");
            mnemonic(editor, &buffer, commands[a].label, commands[a].mnemonic, role, labelw);
            pad(&buffer, labelw - (int) strlen(commands[a].label));
            str(&buffer, "  ");
            ui_keys(&editor->cfg, a, binding, sizeof binding, 1);
            if (a == A_CLEAR && !*binding)
                strcpy(binding, "Esc");
            if (keyw) {
                pad(&buffer, keyw - (int) strlen(binding));
                safe_text(editor, &buffer, binding, keyw);
            }
            str(&buffer, " ");
            color(editor, &buffer, C_MENU);
            line_art(editor, &buffer, 'x', 1);
        }
        if (full) {
            box_rule(editor, &buffer, x, h + 4, w, 'm', 'j', NULL);
            if (n > h) {
                fmt(&buffer, "\033[%d;%dH%s", h + 4, x + 2, top + h < n ? " v more " : " ^ more ");
            }
        }
        color(editor, &buffer, C_NORMAL);
        outall(buffer.s, buffer.n);
        free(buffer.s);
        drawn_sel = sel;
        drawn_top = top;
        overlay_h = h;
        k = key();
        act = ui_action(&editor->cfg, k);
        if (k == K_ESC || k == K_EOF || act == A_MENU)
            break;
        if (k == K_RESIZE) {
            drawn_rows = 0;
            continue;
        }
        if (act >= A_MENU_FILE && act <= A_MENU_HELP) {
            int next = act - A_MENU_FILE;
            if (next == m)
                break;
            m = next;
            continue;
        }
        if (k == K_MOUSE) {
            if (mouse.wheel) {
                k = mouse.wheel < 0 ? K_UP : K_DOWN;
            } else if (mouse.release || mouse.motion || mouse.button != 0)
                continue;
            else if (mouse.y == 2) {
                int next = menu_hit(editor, mouse.x);
                if (next < 0 || next == m)
                    break;
                m = next;
                continue;
            } else if (mouse.x > x && mouse.x < x + w - 1 && mouse.y >= 4 && mouse.y < 4 + h) {
                if (!items[top + mouse.y - 4])
                    continue;
                sel = top + mouse.y - 4;
                k = '\r';
            } else if (mouse.y == h + 4 && mouse.x >= x && mouse.x < x + w && n > h) {
                k = top + h < n ? K_PGDN : K_PGUP;
            } else
                break;
        }
        if (k == K_LEFT)
            m = (m + M_COUNT - 1) % M_COUNT;
        else if (k == K_RIGHT)
            m = (m + 1) % M_COUNT;
        else if (k == K_UP)
            do {
                sel = (sel + n - 1) % n;
            } while (!items[sel]);
        else if (k == K_DOWN)
            do {
                sel = (sel + 1) % n;
            } while (!items[sel]);
        else if (k == K_HOME)
            sel = 0;
        else if (k == K_END)
            sel = n - 1;
        else if (k == K_PGUP) {
            sel = sel > h ? sel - h : 0;
            if (!items[sel])
                sel--;
        } else if (k == K_PGDN) {
            sel = sel + h < n ? sel + h : n - 1;
            if (!items[sel])
                sel++;
        } else if (k == '\r') {
            if (available(editor, items[sel])) {
                action = items[sel];
                break;
            }
        } else if (k >= 32 && k < 127) {
            for (i = 0; i < n; i++)
                if (commands[items[i]].mnemonic == tolower(k)) {
                    sel = i;
                    if (available(editor, items[sel]))
                        action = items[sel];
                    break;
                }
            if (action)
                break;
        }
    }
    {
        int r;
        for (r = 2; r < overlay_h + 4 && r < editor->screenrows; r++) {
            free(editor->screen[r]);
            editor->screen[r] = NULL;
        }
    }
    editor->menu = -1;
    render(editor);
    return action;
}

/* Translate a document-area mouse event into cursor or selection changes. */
static void mouse_document(Editor *editor)
{
    size_t i, p;
    int x, w = 0, dir, j;
    Line *line;
    Block *block;
    Pos last = editor->pos;
    if (mouse.wheel) {
        editor->mouse_down = 0;
        editor->selecting = 0;
        dir = mouse.wheel < 0 ? K_UP : K_DOWN;
        for (j = 0; j < 3; j++)
            movement(editor, dir);
        return;
    }
    if (mouse.release) {
        editor->mouse_down = 0;
        return;
    }
    if (mouse.button != 0 || (!editor->mouse_down && mouse.motion) || mouse.y < 3 || mouse.y > editor->rows - 2)
        return;
    if (editor->pane_width && mouse.x <= editor->pane_width) {
        if (!mouse.motion && mouse.y >= 4) {
            size_t index = editor->pane_top + (size_t)(mouse.y - 4);
            if (index < editor->pane_count) {
                outline_jump(editor, editor->pane_headings[index]);
                editor->mouse_down = 0;
            }
        }
        return;
    }
    i = editor->top + (size_t)(mouse.y - 3);
    if (i >= editor->nl)
        i = editor->nl - 1;
    if (editor->lines[i].blank == 6 && !mouse.motion) {
        outline_jump(editor, editor->lines[i].b);
        body_fold(editor);
        return;
    }
    while (i && editor->lines[i].blank)
        i--;
    if (editor->lines[i].blank) {
        while (i + 1 < editor->nl && editor->lines[i].blank)
            i++;
    }
    line = &editor->lines[i];
    if (line->blank)
        return;
    block = &editor->d->b[line->b];
    x = mouse.x - 1 - editor->pane_width - editor->margin - text_origin(editor, line);
    for (p = line->a; p < line->z; p++) {
        int cw = widthch(editor, block->g[p].ch, w);
        if (w + cw > x)
            break;
        w += cw;
    }
    if (line->object_height)
        p = x >= line->width / 2 ? line->z : line->a;
    editor->pos = (Pos){line->b, p};
    editor->typing = 0;
    editor->preferred = -1;
    editor->group = 0;
    if (mouse.motion || mouse.shift) {
        if (!editor->selecting)
            editor->mark = last;
        editor->selecting = 2;
    } else {
        editor->mark = editor->pos;
        editor->selecting = 0;
    }
    editor->mouse_down = 1;
}

/* Display text in a modal viewer. */
static void text_view(Editor *editor, const char *title, const char *const *lines, size_t n)
{
    size_t top = 0, count = n;
    int using_page = !strcmp(title, "Using Oddtext");
    int wrap_page = using_page || !strcmp(title, "About Oddtext");
    int k, y, h;
    for (; ;) {
        Buf buffer = {0};
        char **wrapped = NULL;
        const char *const *display = lines;
        size_t i;
        if (wrap_page) {
            count = 0;
            for (i = 0; i < n; i++) {
                const char *p = lines[i];
                size_t len;
                do {
                    char *line;
                    len = strlen(p);
                    if (len > (size_t)(editor->cols - 4)) {
                        len = editor->cols - 4;
                        while (len && p[len] != ' ')
                            len--;
                        if (!len)
                            len = editor->cols - 4;
                    }
                    line = xmalloc(len + 1);
                    memcpy(line, p, len);
                    line[len] = 0;
                    wrapped = xrealloc(wrapped, (count + 1)*sizeof *wrapped);
                    wrapped[count++] = line;
                    p += len;
                    while (*p == ' ')
                        p++;
                } while (*p);
            }
            display = (const char *const *) wrapped;
        }
        h = editor->rows - 3;
        if (top + (size_t) h > count)
            top = count > (size_t) h ? count - h : 0;
        modal_title(editor, &buffer, title);
        for (y = 0; y < h && top + (size_t) y < count; y++) {
            fmt(&buffer, "\033[%d;2H", y + 2);
            if (using_page && display[top + y][0] == '#') {
                color(editor, &buffer, C_ACCENT);
                str(&buffer, "\033[1m");
                safe_text(editor, &buffer, display[top + y] + 2, editor->cols - 2);
                color(editor, &buffer, C_NORMAL);
            } else
                safe_text(editor, &buffer, display[top + y], editor->cols - 2);
        }
        fmt(&buffer, "\033[%d;1H", editor->rows);
        color(editor, &buffer, C_BAR);
        str(&buffer, "\033[2K ");
        safe_text(editor, &buffer, "Arrows / PgUp / PgDn / wheel   Esc or Enter return", editor->cols - 2);
        outall(buffer.s, buffer.n);
        free(buffer.s);
        if (wrapped) {
            for (i = 0; i < count; i++)
                free(wrapped[i]);
            free(wrapped);
        }
        k = key();
        if (k == K_MOUSE && mouse.wheel)
            k = mouse.wheel < 0 ? K_UP : K_DOWN;
        if (k == K_ESC || k == K_EOF || k == '\r')
            break;
        if (k == K_UP && top)
            top--;
        else if (k == K_DOWN && top + 1 < count)
            top++;
        else if (k == K_PGUP)
            top = top > (size_t) h ? top - h : 0;
        else if (k == K_PGDN)
            top += h;
        else if (k == K_HOME)
            top = 0;
        else if (k == K_END)
            top = count;
        else if (k == K_RESIZE)
            dimensions(editor);
    }
    screenfree(editor);
}

/* Display the read-only formatting report, including unsaved changes. */
static void diagnostics(Editor *editor)
{
    Buf report = {0};
    const char *lines[48];
    char *p, *q;
    size_t n = 0;
    if (!doc_diagnostics(editor->d, &report)) {
        message(editor, "%s", error_msg);
        free(report.s);
        return;
    }
    p = report.s;
    while (p && n < sizeof lines / sizeof *lines) {
        lines[n++] = p;
        q = strchr(p, '\n');
        if (!q)
            break;
        *q = 0;
        p = q + 1;
    }
    text_view(editor, "Formatting diagnostics", lines, n);
    free(report.s);
}

/* Export the live buffer to a new file; never change its active identity
 * or its saved revision, and never overwrite an existing path. */
static void export_postscript(Editor *editor)
{
    Buf suggested = {0}, warnings = {0};
    char *name;
    FILE *out;
    int fd, ok;
    unsigned flags = 0;
    const char *source = editor->d->file;
    if (source) {
        const char *slash = strrchr(source, '/'), *dot = strrchr(source, '.');
        if (dot && (!slash || dot > slash + 1))
            add(&suggested, source, (size_t)(dot - source));
        else
            str(&suggested, source);
    } else
        str(&suggested, "untitled");
    str(&suggested, ".ps");
    name = prompt(editor, "Export PostScript to: ", suggested.s);
    free(suggested.s);
    if (!name || !*name) {
        free(name);
        return;
    }
    fd = open(name, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        message(editor, "Cannot create PostScript: %s", strerror(errno));
        free(name);
        return;
    }
    out = fdopen(fd, "w");
    if (!out) {
        close(fd);
        unlink(name);
        message(editor, "Cannot open PostScript stream");
        free(name);
        return;
    }
    busy_begin("Typesetting document", 1);
    ok = doc_postscript(editor->d, out, &flags);
    if (fclose(out) != 0) {
        ok = 0;
        err("Cannot finish PostScript output");
    }
    activity_done(editor);
    if (!ok) {
        unlink(name);
        message(editor, "%s", error_msg);
    } else {
        postscript_warnings(flags, &warnings);
        if (warnings.n) {
            /* Split at sentence boundaries for a readable terminal modal. */
            const char *lines[16];
            size_t n = 0;
            char *p = warnings.s, *q;
            lines[n++] = "PostScript exported; the active document is unchanged.";
            while (*p && n < 16) {
                lines[n++] = p;
                q = strstr(p, ". ");
                if (!q)
                    break;
                q[1] = 0;
                p = q + 2;
            }
            text_view(editor, "PostScript rendering warnings", lines, n);
        }
        message(editor, "Exported PostScript; active document unchanged");
    }
    free(warnings.s);
    free(name);
}

/* Export a new markup file, without rebasing or saving the live document. */
static void export_markup(Editor *editor, int markdown)
{
    Buf suggested = {0}, output = {0}, warnings = {0};
    const char *source = editor->d->file;
    char *name;
    int fd, ok;
    FILE *stream;
    unsigned flags = 0;
    if (source) {
        const char *slash = strrchr(source, '/'), *dot = strrchr(source, '.');
        if (dot && (!slash || dot > slash + 1))
            add(&suggested, source, (size_t)(dot - source));
        else
            str(&suggested, source);
    } else
        str(&suggested, "untitled");
    str(&suggested, markdown ? ".md" : ".html");
    name = prompt(editor, markdown ? "Export Markdown to: " : "Export HTML to: ", suggested.s);
    free(suggested.s);
    if (!name || !*name) {
        free(name);
        return;
    }
    fd = open(name, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        message(editor, "Cannot create export: %s", strerror(errno));
        free(name);
        return;
    }
    stream = fdopen(fd, "w");
    if (!stream) {
        close(fd);
        unlink(name);
        free(name);
        message(editor, "Cannot open export stream");
        return;
    }
    doc_markup(editor->d, &output, markdown, &flags);
    ok = !output.n || fwrite(output.s, 1, output.n, stream) == output.n;
    if (fclose(stream))
        ok = 0;
    if (!ok) {
        unlink(name);
        message(editor, "Cannot finish export");
    } else {
        markup_warnings(flags, &warnings);
        if (warnings.n) {
            const char *lines[2];
            lines[0] = "Exported; the active document is unchanged.";
            lines[1] = warnings.s;
            text_view(editor, "Markup export warnings", lines, 2);
        }
        message(editor, "Exported %s; active document unchanged", markdown ? "Markdown" : "HTML");
    }
    free(name);
    free(output.s);
    free(warnings.s);
}

/* Shared optional output commands. The live document is never saved or
 * rebased; a private temporary PostScript file belongs to this invocation. */
static void output_document(Editor *editor, int action)
{
    Buf warnings = {0}, suggested = {0};
    unsigned flags = 0;
    char *path, *answer = NULL, *name = NULL;
    int fd = -1, ok = 0;
    const char *source = editor->d->file;
    busy_begin("Typesetting document", 1);
    path = print_temp(editor->d, &flags);
    activity_done(editor);
    if (!path) {
        message(editor, "%s", error_msg);
        return;
    }
    postscript_warnings(flags, &warnings);
    if (warnings.n) {
        const char *lines[16];
        size_t n = 0;
        char *p = warnings.s, *q;
        lines[n++] = "Output may differ from the ODT; document is unchanged.";
        while (*p && n < 16) {
            lines[n++] = p;
            q = strstr(p, ". ");
            if (!q)
                break;
            q[1] = 0;
            p = q + 2;
        }
        text_view(editor, "PostScript rendering warnings", lines, n);
    }
    if (action == A_PRINT) {
        answer = prompt(editor, "Send current buffer to printer? (y/N): ", "");
        if (!answer || (*answer != 'y' && *answer != 'Y')) {
            message(editor, "Print cancelled");
            goto done;
        }
        ok = print_run(editor->cfg.print_command, path, -1);
        if (ok)
            message(editor, "Print command completed; active document unchanged");
    } else if (action == A_PREVIEW) {
        ok = print_preview(editor->cfg.preview_command, path);
        if (ok) {
            message(editor, "Print preview opened in background; active document unchanged");
            free(path);
            path = NULL;
            /* The detached viewer helper now owns the snapshot. */
        }
    } else {
        if (source) {
            const char *slash = strrchr(source, '/'), *dot = strrchr(source, '.');
            if (dot && (!slash || dot > slash + 1))
                add(&suggested, source, (size_t)(dot - source));
            else
                str(&suggested, source);
        } else
            str(&suggested, "untitled");
        str(&suggested, ".pdf");
        name = prompt(editor, "Export PDF to: ", suggested.s);
        if (!name || !*name)
            goto done;
        fd = open(name, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) {
            err("Cannot create PDF: %s", strerror(errno));
            goto failed;
        }
        ok = print_run("ps2pdf %s -", path, fd);
        if (close(fd) < 0) {
            ok = 0;
            err("Cannot finish PDF output");
        }
        fd = -1;
        if (!ok)
            unlink(name);
        else
            message(editor, "Exported PDF; active document unchanged");
    }
    if (!ok)
        goto failed;
    goto done;
failed:
    message(editor, "%s", error_msg);
done:
    if (path)
        unlink(path);
    free(path);
    free(answer);
    free(name);
    free(suggested.s);
    free(warnings.s);
    screenfree(editor);
}

/* The form stages six physical lengths and previews common paper presets.
 * Only a successful complete form creates a style revision. */
typedef struct {
    Doc *doc;
    const char *original;
    Buf xml;
} PageForm;

static int page_form_shortcut(FormField *fields, int k, void *unused)
{
    (void) unused;
    if (k == ALT('a')) {
        form_set(&fields[0], "210mm");
        form_set(&fields[1], "297mm");
    } else if (k == ALT('l')) {
        form_set(&fields[0], "8.5in");
        form_set(&fields[1], "11in");
    } else if (k == ALT('g')) {
        form_set(&fields[0], "8.5in");
        form_set(&fields[1], "14in");
    } else if (k == ALT('o')) {
        char *width = xs(fields[0].value.s);
        form_set(&fields[0], fields[1].value.s);
        form_set(&fields[1], width);
        free(width);
    } else
        return 0;
    return 1;
}

static int page_form_check(FormField *fields, void *context)
{
    PageForm *p = context;
    Buf spec = {0};
    int i, result = -1;
    for (i = 0; i < 6; i++) {
        const char *v = fields[i].value.s;
        if (!*v || strlen(v) > 31 || strpbrk(v, " \t") || !style_value_valid(P_LEFT, v) || strtod(v,
                NULL) < 0) {
            err("Enter a physical length (e.g. 1in, 15mm, 72pt)");
            result = i;
            goto done;
        }
        if (i)
            str(&spec, " ");
        str(&spec, v);
    }
    if (strcmp(spec.s, p->original) && !page_setup_patch(p->doc, spec.s, &p->xml))
        result = 0;
done:
    free(spec.s);
    return result;
}

static void page_setup(Editor *editor)
{
    static const char *const labels[] = {"Page width", "Page height", "Left margin", "Right margin", "Top margin",
        "Bottom margin"};
    static const char *const hints[] = {
        "Width in physical units, e.g. 210mm or 8.5in.",
        "Height in physical units, e.g. 297mm or 11in.",
        "Space from the left edge; e.g. 20mm.",
        "Space from the right edge; e.g. 20mm.",
        "Space from the top edge; e.g. 1in.",
        "Space from the bottom edge; e.g. 1in."
    };
    Buf old = {0};
    PageForm p;
    FormField fields[6];
    char dims[6][32], extra;
    int i;
    memset(&p, 0, sizeof p);
    p.doc = editor->d;
    if (!page_setup_values(editor->d, &old)) {
        message(editor, "%s", error_msg);
        goto done;
    }
    if (sscanf(old.s, "%31s %31s %31s %31s %31s %31s %c", dims[0], dims[1], dims[2], dims[3], dims[4], dims[5],
            &extra) != 6) {
        message(editor, "Page geometry is complex; original preserved");
        goto done;
    }
    p.original = old.s;
    for (i = 0; i < 6; i++)
        form_init(&fields[i], labels[i], dims[i], hints[i]);
    if (form_run(editor, " Page setup ", fields, 6,
            "Tab: fields  Alt-A A4  Alt-L Letter  Alt-G Legal  Alt-O rotate",
            page_form_check, page_form_shortcut, &p)) {
        if (!p.xml.s)
            message(editor, "Page setup unchanged");
        else if (commit_structure(editor, &p.xml, 1, editor->pos.b))
            message(editor, "Page setup updated (Ctrl-Z to undo)");
    }
    form_free(fields, 6);
done:
    free(old.s);
    free(p.xml.s);
}

/* Display the configured keyboard shortcuts. */
static void keybindings(Editor *editor)
{
    char *lines[A_COUNT + 4];
    char keys[512];
    int a, n = 0;
    Buf buffer = {0};
    fmt(&buffer, "Preferences: %s", editor->cfg.path);
    lines[n++] = buffer.s;
    lines[n++] = xs("Edit the file, then Options > Reload preferences.");
    if (*editor->cfg.warning)
        lines[n++] = xs(editor->cfg.warning);
    lines[n++] = xs("Esc always cancels. Dialog navigation is fixed.");
    for (a = 1; a < A_COUNT; a++) {
        Buf line = {0};
        ui_keys(&editor->cfg, a, keys, sizeof keys, 0);
        if (!*keys && (a == A_SHARED_COPY || a == A_SHARED_CUT || a == A_SHARED_PASTE)) continue;
        if (a == A_CLEAR && !*keys)
            strcpy(keys, "Esc");
        fmt(&line, "%-26s %s", commands[a].label, *keys ? keys : "(menu only / unbound)");
        lines[n++] = line.s;
    }
    text_view(editor, "Current key bindings", (const char *const *) lines, n);
    for (a = 0; a < n; a++)
        free(lines[a]);
}

/* Display the editor's built-in help. */
static void help(Editor *e)
{
    const char *lines[] = {
        "Oddtext is an ODT structure editor with a word-processing view.",
        "",
        "# Getting around",
        "Alt + the underlined menu letter opens a menu. Use arrows and Enter, or the underlined command letter. Esc closes a dialog or menu.",
        "Mouse: click menus, drag or Shift-click to select; the wheel moves three lines. Click a list row, then Enter or double-click.",
        "Forms: Tab / Shift-Tab or Up / Down moves between fields; Ctrl-U clears text. Left / Right or Space changes a choice; F4 opens a choice list. Enter applies the whole form; Esc cancels.",
        "",
        "# Files and printing",
        "Open ODT or UTF-8 text; Save As .odt or .txt chooses the format. A lossy text export leaves your formatted document open.",
        "In a file picker use arrows/Enter, click an entry, or type a path. Tab switches list/filename; Alt-A shows all files, Alt-H hidden files, Ctrl-L refreshes.",
        "File > Export PostScript prints the live buffer to a .ps file. Print, Print preview and Export PDF use optional external programs. Preview opens in the background; keep editing while it is open.",
        "File > Page setup changes page size and margins. Alt-A A4, Alt-L Letter, Alt-G Legal, Alt-O swaps dimensions. File > Document metadata edits simple metadata fields together.",
        "Save recovery copy writes a separate snapshot; automatic recovery runs every 60 seconds by default (autosave in preferences). oddtext --recoveries lists snapshots.",
        "",
        "# Editing text",
        "Alt-K starts a mark; move the cursor to select. Shift-arrows also work on terminals that report them. Ctrl-A selects all. Esc clears the mark.",
        "Ctrl-X/C/V cut, copy and paste within and between Oddoffice instances or X11 applications. Paste as text discards formatting. Set clipboard = auto, x11, file or local in preferences.",
        "Ctrl-F finds; Alt-J finds next; Edit > Find previous searches backwards. Ctrl-G opens search/replace with Next/All scope. Both forms offer Ignore case and Whole words; repeat searches reuse the options. Edit > Spell check uses a configured local dictionary (spell_dictionary). Alt-Z canonicalizes safe spans.",
        "",
        "# Formatting",
        "Format > Font family (F) and Font size (Z) pick common values or allow a custom entry. They affect marked text or subsequent typing, like Bold, Italic, Underline and Strikethrough. Superscript (R) and Subscript (T) set text position; status flags show it on a terminal.",
        "The terminal cannot display actual fonts or sizes; use Reveal Codes or Print preview to inspect them. A font need not be installed to name it in ODT.",
        "Format > Document numbering (O): legal-numbering preset or edit each heading level independently. Format > Named counters (Q) manages separate document-wide sequence definitions; Insert > Counter field (V) inserts a native increment.",
        "Insert > List of figures (Y) and List of tables (Z) create or refresh native indexes. Page reference (J) resolves in print; Caption text reference (W) inserts the full simple caption. Header/footer supports Page X of Y.",
        "Insert > Numbered caption (N) adds a native sequence caption; Cross-reference (X) refers to its number or the chapter of a named anchor. Named counters shows occurrences and last value, reset level, separator, rename/merge/delete (guarded).",
        "Insert > Bookmark (K) creates a point or single-paragraph range anchor; invoke on a marker to remove an unreferenced bookmark. View > Bookmarks (B) jumps to anchors. Insert > Document field (D) inserts metadata, filename, date/time or word count; Edit > Update fields/indexes (W) refreshes simple fields and owned index caches, and checks reference integrity.",
        "Insert > Special character (R) lists common symbols. C accepts a hexadecimal Unicode code point, e.g. U+03C0 for pi. PostScript supports common Greek and mathematical symbols.",
        "Insert > Page header or Page footer: Tab to Page number and choose Current page for a live decimal number, with optional text before and after.",
        "Format > Alignment directly changes the current or marked paragraphs. Use Properties (Alt-P) to change margins, line spacing, tab stops and other properties.",
        "Properties: Enter edits the selected property; R removes its local override so it inherits. The Help panel describes it. Tab toggles paragraph/character scope. N edits the shared named style; D edits document defaults. Shared changes require confirmation.",
        "Format > Paragraph style applies a named style; Named styles (Alt-=) manages them. Tab switches paragraph/character, N creates with parent selector, E edits, R renames, Delete deletes an unused style, Enter applies. Clear direct formatting retains named styles.",
        "Alt-0 sets a semantic heading level (0 body, 1-10 headings).",
        "",
        "# Lists, tables and objects",
        "Enter creates a paragraph or list item; Ctrl-J inserts a soft break; Tab inserts a tab. Enter on an empty list item outdents or ends a list. Alt-> indents and Alt-< outdents/removes a bullet. Format > List numbering sets a number, restores automatic numbering, continues a preceding compatible list or restarts at 1. Join lists joins compatible containers.",
        "Table > Copy table sends a rectangular native table to Oddsheet. Paste a copied spreadsheet range after a body paragraph to create a table; Paste as text keeps text only.",
        "Insert > Table creates a grid. Alt-G navigates logical cells; M merges, S splits and F formats the table; C in Table formatting sets the current column width. Table menu also adds/removes rows and columns; Delete table removes the entire table after confirmation.",
        "Insert > Picture (Alt-N, M) opens a PNG/JPEG picker, or edits the image at the cursor. Choose C or Insert > Figure caption to add/edit a caption paragraph; blank removes it. Hyperlink adds a link to marked text or edits an existing link. Footnote/Endnote creates a protected inline note.",
        "Format > Section columns (M) creates or edits a native equal-width section with a gap and balanced/sequential flow. Use paragraph Break before/after = column for manual column breaks. Reveal Codes shows section context.",
        "Insert > Page header/footer edits a shared simple master-page paragraph. Contents inserts or refreshes a heading index; printing lays out live entries with page numbers; Section wraps top-level paragraphs. Page break before toggles a manual break.",
        "",
        "# Views and navigation",
        "Insert > Text frame (Q) inserts or edits a plain standalone as-character frame with width and height.",
        "View > Expand embedded objects shows standalone frames as approximate boxes; Reveal Codes and inline objects stay compact. Set expand_objects = off in preferences to default to compact.",
        "View > Text editor view uses all available editing columns, soft-wrapping without adding line breaks. On by default for plain text, off for ODT. Switching is view-only; formatting and file type are preserved.",
        "View > Reveal Codes (Alt-R), ODT structure (Alt-T), Outline (Alt-Y), Outline pane (Alt-7), statistics and diagnostics. Ctrl-L refreshes.",
        "Ctrl-Up/Down moves between paragraphs; Alt-8/9 between headings; Alt-3/4 between links or note references. Ctrl-Home/End jumps to document ends.",
        "Alt-5 folds/expands a section; Alt-6 expands all. Editing while folded expands sections first: repeat the command. In Outline, Left/Right folds, U/J moves sections, P/D shifts subtree, M marks.",
        "",
        "# Under the hood",
        "Read-only (!) means XML cannot yet be safely edited in text mode. Text near protected inline objects may still be editable. Document fidelity takes precedence over visual resemblance.",
        "ODT structure: I inspect, A attributes, E shared style, N insert, D delete, +/- move; arrows expand/collapse.",
        "Options changes terminal theme, line drawing and mouse support. Help > Key bindings lists actual shortcuts. Preferences: oddtext --default-config > ~/.oddtextrc"
    };
    text_view(e, "Using Oddtext", lines, sizeof lines / sizeof *lines);
}

/* Both applications use the same appearance chooser. Changes remain local
 * to the preview until accepted, so Esc also restores the old colours. */
static void appearance_picker(Editor *editor, int is_border)
{
    Appearance a;
    int k, click, result;
    appearance_start(&a, is_border, is_border ? editor->cfg.borders : editor->cfg.theme);
    for (; ;) {
        Buf buffer = {0};
        dimensions(editor);
        appearance_draw(&a, &buffer, editor->rows, editor->cols, editor->cfg.theme,
            editor->cfg.borders, !editor->ascii);
        if (buffer.n)
            outall(buffer.s, buffer.n);
        free(buffer.s);
        k = key();
        click = 0;
        if (k == K_MOUSE) {
            if (mouse.wheel)
                k = mouse.wheel < 0 ? K_UP : K_DOWN;
            else if (!mouse.release && !mouse.motion && mouse.button == 0)
                click = mouse.y;
        }
        result = appearance_key(&a, k, click);
        if (result < 0)
            break;
        if (result > 0) {
            if (is_border) {
                editor->cfg.borders = a.selected;
                message(editor, "Line drawing: %s (set borders in preferences to persist)",
                    border_names[a.selected]);
            } else {
                editor->cfg.theme = a.selected;
                message(editor, "Theme: %s (set theme in preferences to persist)", themes[a.selected].id);
            }
            break;
        }
    }
    screenfree(editor);
}

/* File dialog. Filesystem browsing never changes cwd or writes anything;
 * the existing document loader/atomic saver remains the authority. */
typedef struct {
    FileList list;
    char *dir;
    Buf name;
    size_t sel, top, cursor;
    int saving, image, field, all, hidden;
    char error[256];
} Chooser;

/* =====================================================================
 * File chooser and filesystem navigation
 * ===================================================================== */

/* Find the start of the preceding UTF-8 character. */
static size_t prev_char(const char *s, size_t i)
{
    if (i) {
        i--;
        while (i && ((unsigned char) s[i] & 0xc0) == 0x80)
            i--;
    }
    return i;
}

/* Find the next UTF-8 character boundary. */
static size_t next_char(const char *s, size_t n, size_t i)
{
    if (i < n) {
        i++;
        while (i < n && ((unsigned char) s[i] & 0xc0) == 0x80)
            i++;
    }
    return i;
}

/* Decode a filename character for display. */
static uint32_t file_glyph(Editor *editor, uint32_t c)
{
    return c < 32 || (c >= 127 && c <= 159) || (editor->ascii && c > 127) ? '?' : c;
}

/* Measure the display width of a filename. */
static int file_width(Editor *editor, const char *s, size_t a, size_t z)
{
    int w = 0;
    while (a < z) {
        uint32_t c = file_glyph(editor, utfget(s, z, &a));
        w += widthch(editor, c, w);
    }
    return w;
}

/* Render filename text safely in a bounded field. */
static void file_text(Editor *editor, Buf *buffer, const char *s, int width, int fill)
{
    size_t i = 0, n = strlen(s);
    int w = 0;
    while (i < n) {
        uint32_t c = file_glyph(editor, utfget(s, n, &i));
        int cw = widthch(editor, c, w);
        if (w + cw > width)
            break;
        utfput(buffer, c);
        w += cw;
    }
    if (fill)
        pad(buffer, width - w);
}

/* Determine the visible suffix of a filename. */
static void file_tail(Editor *editor, Buf *buffer, const char *s, int width)
{
    size_t i = 0, n = strlen(s);
    int cells = file_width(editor, s, 0, n);
    if (cells > width && width > 3) {
        while (i < n && cells > width - 3) {
            uint32_t glyph = file_glyph(editor, utfget(s, n, &i));
            cells -= widthch(editor, glyph, 0);
        }
        str(buffer, "...");
        width -= 3;
    }
    file_text(editor, buffer, s + i, width, 1);
}

/* Replace the filename field's contents. */
static void name_set(Chooser*c, const char *s)
{
    c->name.n = 0;
    str(&c->name, s);
    c->cursor = c->name.n;
}

/* Read the file chooser's current directory. */
static int chooser_scan(Chooser*c, const char *dir, const char *selected)
{
    char *keep = selected ? xs(selected) : NULL;
    size_t i;
    int ok = filelist_load(&c->list, dir, c->all ? 1 : c->image ? 2 : 0, c->hidden, c->error, sizeof c->error);
    if (ok) {
        c->top = c->sel = 0;
        for (i = 0; keep && i < c->list.n; i++)
            if (!strcmp(c->list.v[i].name, keep)) {
                c->sel = i;
                break;
            }
        c->error[0] = 0;
        if (c->list.truncated)
            snprintf(c->error, sizeof c->error, "Directory listing limited to %lu entries; type a path",
                (unsigned long) c->list.n);
    }
    free(keep);
    return ok;
}

/* Navigate into a directory in the chooser. */
static int chooser_enter_dir(Chooser*c, const char *target, int from_list)
{
    char resolved[PATH_MAX], *old = NULL;
    int ok;
    if (!realpath(target, resolved)) {
        snprintf(c->error, sizeof c->error, "Cannot enter directory: %s", strerror(errno));
        return 0;
    }
    if (from_list && c->sel < c->list.n && !strcmp(c->list.v[c->sel].name, ".."))
        old = xs(filelist_basename(c->dir));
    ok = chooser_scan(c, resolved, old);
    free(old);
    if (!ok)
        return 0;
    free(c->dir);
    c->dir = xs(resolved);
    c->field = 0;
    if (!c->saving || !from_list)
        name_set(c, "");
    return 1;
}

/* Accept the current filename or directory selection. */
static char *chooser_accept(Editor *editor, Chooser*c)
{
    char *p, *parent;
    struct stat st, linkst;
    int exists;
    if (c->field) {
        if (!c->name.n) {
            snprintf(c->error, sizeof c->error, "Enter a filename or choose an entry");
            return NULL;
        }
        p = filelist_resolve(c->dir, c->name.s);
    } else {
        if (c->sel >= c->list.n)
            return NULL;
        p = filelist_join(c->dir, c->list.v[c->sel].name);
    }
    if (!p) {
        snprintf(c->error, sizeof c->error, "Cannot resolve path (HOME is unset)");
        return NULL;
    }
    exists = stat(p, &st) == 0;
    if (exists && S_ISDIR(st.st_mode)) {
        chooser_enter_dir(c, p, !c->field);
        free(p);
        return NULL;
    }
    if (!c->saving) {
        if (!exists || !S_ISREG(st.st_mode)) {
            snprintf(c->error, sizeof c->error, "Choose an existing regular document");
            free(p);
            return NULL;
        }
        return p;
    }
    if (exists) {
        if (!S_ISREG(st.st_mode) || (!editor->d->existing && !editor->d->text_existing) || !editor->d->file ||
            strcmp(p,
                editor->d->file) || lstat(p, &linkst) < 0 || S_ISLNK(linkst.st_mode)) {
            snprintf(c->error, sizeof c->error, "Destination exists; choose another filename");
            free(p);
            return NULL;
        }
        return p;
    }
    if (errno != ENOENT) {
        snprintf(c->error, sizeof c->error, "Cannot access destination: %s", strerror(errno));
        free(p);
        return NULL;
    }
    if (lstat(p, &linkst) == 0) {
        snprintf(c->error, sizeof c->error, "Destination exists; choose another filename");
        free(p);
        return NULL;
    }
    if (!*filelist_basename(p)) {
        snprintf(c->error, sizeof c->error, "Enter a filename, not a directory");
        free(p);
        return NULL;
    }
    parent = filelist_dirname(p);
    if (stat(parent, &st) < 0 || !S_ISDIR(st.st_mode)) {
        snprintf(c->error, sizeof c->error, "Destination directory does not exist");
        free(parent);
        free(p);
        return NULL;
    }
    free(parent);
    return p;
}

typedef struct {
    int x, y, w, h, first, nh, field, buttons, help;
} Dialog;

/* Calculate the file chooser's dialog geometry. */
static Dialog chooser_geometry(Editor *editor)
{
    Dialog g;
    g.w = editor->cols > 76 ? 72 : editor->cols - 4;
    if (editor->cols < 32)
        g.w = editor->cols;
    g.h = editor->rows < 12 ? editor->rows : editor->rows >= 16 ? editor->rows - 4 : editor->rows - 2;
    if (g.h > 25)
        g.h = 25;
    g.x = (editor->cols - g.w) / 2 + 1;
    g.y = (editor->rows - g.h) / 2 + 1;
    if (editor->rows < 12) {
        g.first = g.y + 2;
        g.nh = g.h - 5;
        g.field = g.y + g.h - 3;
        g.buttons = g.field + 1;
        g.help = 0;
    } else {
        g.first = g.y + 3;
        g.nh = g.h - 8;
        g.field = g.y + g.h - 4;
        g.buttons = g.field + 1;
        g.help = g.field + 2;
    }
    return g;
}

/* Begin composing one row of a modal dialog. */
static void dialog_row_begin(Editor *editor, Buf *buffer, Dialog g, int y)
{
    fmt(buffer, "\033[%d;%dH", y, g.x);
    color(editor, buffer, C_MENU);
    line_art(editor, buffer, 'x', 1);
}

/* Finish composing one row of a modal dialog. */
static void dialog_row_end(Editor *editor, Buf *buffer)
{
    color(editor, buffer, C_MENU);
    line_art(editor, buffer, 'x', 1);
}

/* Calculate the visible filename field start. */
static size_t chooser_field_start(Editor *editor, Chooser*c, int width)
{
    size_t i = 0;
    int cells = file_width(editor, c->name.s, 0, c->cursor);
    while (i < c->cursor && cells >= width) {
        uint32_t glyph = file_glyph(editor, utfget(c->name.s, c->cursor, &i));
        cells -= widthch(editor, glyph, 0);
    }
    return i;
}

/* Draw the file chooser and its current selection. */
static void chooser_draw(Editor *editor, Chooser*c, Dialog g)
{
    Buf buffer = {0}, detail = {0};
    int y, inside = g.w - 2, inputw = inside - 8, cursorcol;
    size_t start = 0;
    if (c->sel < c->top)
        c->top = c->sel;
    if (c->sel >= c->top + (size_t) g.nh)
        c->top = c->sel - g.nh + 1;
    if (c->list.n <= (size_t) g.nh)
        c->top = 0;
    else if (c->top > c->list.n - g.nh)
        c->top = c->list.n - g.nh;
    str(&buffer, "\033[?25l");
    color(editor, &buffer, C_MENU);
    box_rule(editor, &buffer, g.x, g.y, g.w, 'l', 'k',
        c->saving ? " Save as: " : c->image == 2 ? " Replace with PNG/JPEG file: " : c->image ? " Insert PNG/JPEG file: " : " Open ODT / text: ");
    dialog_row_begin(editor, &buffer, g, g.y + 1);
    str(&buffer, " ");
    if (!g.help && *c->error)
        file_text(editor, &buffer, c->error, inside - 2, 1);
    else {
        str(&buffer, "Dir: ");
        file_tail(editor, &buffer, c->dir, inside - 7);
    }
    str(&buffer, " ");
    dialog_row_end(editor, &buffer);
    if (g.help) {
        fmt(&detail, " %s%s  %lu entries%s ", c->all ? "All files" : c->image ? "PNG / JPEG files" : "ODT / TXT files",
            c->hidden ? " + hidden" : "",
            (unsigned long) c->list.n, c->list.truncated ? " (limited)" : "");
        color(editor, &buffer, C_MENU);
        box_rule(editor, &buffer, g.x, g.y + 2, g.w, 't', 'u', detail.s);
        free(detail.s);
    }
    for (y = 0; y < g.nh; y++) {
        size_t i = c->top + (size_t) y;
        dialog_row_begin(editor, &buffer, g, g.first + y);
        if (i < c->list.n) {
            FileEntry *entry = &c->list.v[i];
            int role = i == c->sel && !c->field ? C_MENU_SEL : C_MENU;
            char size[32];
            int sw = inside >= 30 ? 10 : 6;
            color(editor, &buffer, role);
            str(&buffer, i == c->sel && !c->field ? "> " : "  ");
            file_text(editor, &buffer, entry->name, inside - sw - 3, 1);
            str(&buffer, " ");
            if (entry->dir)
                strcpy(size, "<DIR>");
            else if (sw >= 10) {
                if (entry->size < 1024)
                    snprintf(size, sizeof size, "%llu B", entry->size);
                else
                    snprintf(size, sizeof size, "%llu KB", entry->size / 1024);
            } else
                size[0] = 0;
            pad(&buffer, sw - (int) strlen(size));
            file_text(editor, &buffer, size, sw, 0);
        } else
            pad(&buffer, inside);
        dialog_row_end(editor, &buffer);
    }
    if (g.help) {
        char scroll[64];
        snprintf(scroll, sizeof scroll, " %lu-%lu of %lu ", (unsigned long)(c->top + 1),
            (unsigned long)((c->top + (size_t) g.nh < c->list.n) ? c->top + g.nh : c->list.n),
            (unsigned long) c->list.n);
        color(editor, &buffer, C_MENU);
        box_rule(editor, &buffer, g.x, g.field - 1, g.w, 't', 'u', scroll);
    }
    dialog_row_begin(editor, &buffer, g, g.field);
    str(&buffer, " Name: ");
    color(editor, &buffer, c->field ? C_MENU_SEL : C_NORMAL);
    if (inputw < 1)
        inputw = 1;
    start = chooser_field_start(editor, c, inputw);
    cursorcol = g.x + 8 + file_width(editor, c->name.s, start, c->cursor);
    file_text(editor, &buffer, c->name.s + start, inputw, 1);
    color(editor, &buffer, C_MENU);
    str(&buffer, " ");
    dialog_row_end(editor, &buffer);
    dialog_row_begin(editor, &buffer, g, g.buttons);
    str(&buffer, " ");
    color(editor, &buffer, C_MENU_SEL);
    str(&buffer, c->saving ? "[ Save ]" : "[ Open ]");
    color(editor, &buffer, C_MENU);
    str(&buffer, " [ Cancel ]");
    pad(&buffer, inside - 20);
    dialog_row_end(editor, &buffer);
    if (g.help) {
        dialog_row_begin(editor, &buffer, g, g.help);
        str(&buffer, " ");
        file_text(editor, &buffer, *c->error ? c->error : "Tab: field/list  Enter: choose  Alt-A: all  Alt-H: hidden  Esc",
            inside - 2, 1);
        str(&buffer, " ");
        dialog_row_end(editor, &buffer);
    }
    color(editor, &buffer, C_MENU);
    box_rule(editor, &buffer, g.x, g.y + g.h - 1, g.w, 'm', 'j', NULL);
    color(editor, &buffer, C_NORMAL);
    if (c->field) {
        fmt(&buffer, "\033[%d;%dH\033[?25h", g.field, cursorcol);
    }
    outall(buffer.s, buffer.n);
    free(buffer.s);
}

/* Run the interactive file chooser and return the selected path. */
static char *file_chooser(Editor *editor, int saving)
{
    Chooser c;
    char cwd[PATH_MAX], *result = NULL;
    const char *initial = editor->d->file ? filelist_basename(editor->d->file) : "";
    int k;
    size_t last_click = (size_t) - 1;
    struct timeval clicked = {0, 0};
    Dialog g;
    memset(&c, 0, sizeof c);
    c.saving = saving > 0;
    c.image = saving < 0 ? -saving : 0;
    c.field = c.saving;
    c.dir = editor->d->file ? filelist_dirname(editor->d->file) : getcwd(cwd, sizeof cwd) ? xs(cwd) : xs("/");
    name_set(&c, c.saving ? initial : "");
    if (saving == 2) {
        Buf suggestion = {0};
        size_t len = strlen(initial);
        if (len >= 4 && !strcasecmp(initial + len - 4, ".txt"))
            len -= 4;
        add(&suggestion, initial, len);
        str(&suggestion, ".odt");
        name_set(&c, suggestion.s);
        free(suggestion.s);
    }
    if (!chooser_scan(&c, c.dir, initial)) {
        free(c.dir);
        c.dir = getcwd(cwd, sizeof cwd) ? xs(cwd) : xs("/");
        if (!chooser_scan(&c, c.dir, NULL)) {
            message(editor, "%s", c.error);
            goto done;
        }
    }
    render(editor);
    for (; ;) {
        int accept = 0;
        g = chooser_geometry(editor);
        chooser_draw(editor, &c, g);
        k = key();
        if (k == K_ESC || k == K_EOF || k == CTRL('G'))
            break;
        if (k == K_RESIZE) {
            last_click = (size_t) - 1;
            screenfree(editor);
            render(editor);
            continue;
        }
        if (k == K_MOUSE) {
            if (mouse.wheel) {
                c.field = 0;
                k = mouse.wheel < 0 ? K_UP : K_DOWN;
                last_click = (size_t) - 1;
            } else if (mouse.release || mouse.motion || mouse.button != 0)
                continue;
            else if (mouse.x > g.x && mouse.x < g.x + g.w - 1 && mouse.y >= g.first &&
                mouse.y < g.first + g.nh) {
                size_t i = c.top + (size_t)(mouse.y - g.first);
                struct timeval now;
                if (i >= c.list.n)
                    continue;
                gettimeofday(&now, NULL);
                if (i == last_click && now.tv_sec - clicked.tv_sec <= 1 && now.tv_sec >= clicked.tv_sec) {
                    long elapsed = (long)(now.tv_sec - clicked.tv_sec)*1000000L + now.tv_usec - clicked.tv_usec;
                    if (elapsed >= 0 && elapsed <= 600000)
                        accept = 1;
                }
                c.sel = i;
                c.field = 0;
                last_click = accept ? (size_t) - 1 : i;
                clicked = now;
            } else if (mouse.y == g.field && mouse.x > g.x && mouse.x < g.x + g.w - 1) {
                size_t i = chooser_field_start(editor, &c, g.w - 10);
                int want = mouse.x - g.x - 8, w = 0;
                c.field = 1;
                while (i < c.name.n && w < want) {
                    size_t next = i;
                    uint32_t glyph = file_glyph(editor, utfget(c.name.s, c.name.n, &next));
                    int cw = widthch(editor, glyph, w);
                    if (w + cw > want)
                        break;
                    w += cw;
                    i = next;
                }
                c.cursor = i;
                last_click = (size_t) - 1;
                continue;
            } else if (mouse.y == g.buttons && mouse.x >= g.x + 2 && mouse.x <= g.x + 9)
                accept = 1;
            else if (mouse.y == g.buttons && mouse.x >= g.x + 11 && mouse.x <= g.x + 20)
                break;
            else
                continue;
        } else
            last_click = (size_t) - 1;
        if (k == ALT('a') || k == ALT('h') || k == CTRL('L')) {
            const char *keep = c.sel < c.list.n ? c.list.v[c.sel].name : NULL;
            int oldall = c.all, oldhidden = c.hidden;
            if (k == ALT('a'))
                c.all = !c.all;
            if (k == ALT('h'))
                c.hidden = !c.hidden;
            if (!chooser_scan(&c, c.dir, keep)) {
                c.all = oldall;
                c.hidden = oldhidden;
            }
            continue;
        }
        if (k == '\t') {
            c.field = !c.field;
            if (c.field && !c.name.n && c.saving && c.sel < c.list.n && !c.list.v[c.sel].dir)
                name_set(&c, c.list.v[c.sel].name);
            continue;
        }
        if (k == K_UP || k == K_DOWN || k == K_PGUP || k == K_PGDN) {
            int step = k == K_PGUP ? -g.nh : k == K_PGDN ? g.nh : k == K_UP ? -1 : 1;
            long pos = (long) c.sel + step;
            c.field = 0;
            if (pos < 0)
                pos = 0;
            if (pos >= (long) c.list.n)
                pos = (long) c.list.n - 1;
            c.sel = (size_t) pos;
            continue;
        }
        if (k == '\r' || k == '\n' || accept) {
            result = chooser_accept(editor, &c);
            if (result)
                break;
            last_click = (size_t) - 1;
            continue;
        }
        if (!c.field) {
            if (k == K_HOME) {
                c.sel = 0;
                continue;
            }
            if (k == K_END) {
                c.sel = c.list.n - 1;
                continue;
            }
            if (k == K_LEFT || k == 127 || k == CTRL('H')) {
                char *p = filelist_join(c.dir, "..");
                chooser_enter_dir(&c, p, 1);
                free(p);
                continue;
            }
            if (k == K_RIGHT && c.sel < c.list.n && c.list.v[c.sel].dir) {
                char *p = filelist_join(c.dir, c.list.v[c.sel].name);
                chooser_enter_dir(&c, p, 1);
                free(p);
                continue;
            }
            if (k == CTRL('U') || (k >= 32 && k <= 0x10ffff && k != 127)) {
                c.field = 1;
                name_set(&c, "");
            } else
                continue;
        }
        if (k == K_LEFT)
            c.cursor = prev_char(c.name.s, c.cursor);
        else if (k == K_RIGHT)
            c.cursor = next_char(c.name.s, c.name.n, c.cursor);
        else if (k == K_HOME)
            c.cursor = 0;
        else if (k == K_END)
            c.cursor = c.name.n;
        else if (k == CTRL('U'))
            name_set(&c, "");
        else if (k == 127 || k == CTRL('H') || k == K_DEL) {
            size_t a = k == K_DEL ? c.cursor : prev_char(c.name.s, c.cursor), z = k == K_DEL ? next_char(c.name.s,
                c.name.n,
                c.cursor) : c.cursor;
            if (a < z) {
                memmove(c.name.s + a, c.name.s + z, c.name.n - z + 1);
                c.name.n -= z - a;
                c.cursor = a;
            }
        } else if (k >= 32 && k <= 0x10ffff && k != 127 && c.name.n < PATH_MAX - 4) {
            Buf glyph = {0};
            size_t old = c.name.n;
            utfput(&glyph, (uint32_t) k);
            add(&c.name, glyph.s, glyph.n);
            memmove(c.name.s + c.cursor + glyph.n, c.name.s + c.cursor, old - c.cursor);
            memcpy(c.name.s + c.cursor, glyph.s, glyph.n);
            c.cursor += glyph.n;
            free(glyph.s);
        } else
            continue;
        c.error[0] = 0;
    }
done:
    filelist_free(&c.list);
    free(c.dir);
    free(c.name.s);
    screenfree(editor);
    render(editor);
    return result;
}

/* Cancel is first and focused, with explicit Discard and Save actions. */
static int confirm_changes(Editor *editor)
{
    int selected = 0, result = 0;
    if (editor->rev == editor->saved)
        return 1;
    for (;;) {
        Buf out = {0};
        ConfirmButtons buttons;
        int w, x, y, i, k, h = 9, hit;
        dimensions(editor);
        w = editor->cols - 2;
        if (w > 60)
            w = 60;
        if (editor->rows < h + 2)
            h = editor->rows - 2;
        if (h < 6 || !appearance_confirm_buttons(&buttons, 1, w, 1))
            break;
        x = (editor->cols - w) / 2 + 1;
        y = (editor->rows - h) / 2 + 1;
        appearance_confirm_buttons(&buttons, x, w, 1);
        str(&out, "\033[?25l");
        color(editor, &out, C_DIALOG_BORDER);
        box_rule(editor, &out, x, y, w, 'l', 'k', NULL);
        for (i = 1; i < h - 1; i++) {
            fmt(&out, "\033[%d;%dH", y + i, x);
            color(editor, &out, C_DIALOG_BORDER);
            line_art(editor, &out, 'x', 1);
            color(editor, &out, C_DIALOG);
            pad(&out, w - 2);
            color(editor, &out, C_DIALOG_BORDER);
            line_art(editor, &out, 'x', 1);
        }
        fmt(&out, "\033[%d;%dH", y + 1, x + 2);
        color(editor, &out, C_DIALOG_HEAD);
        safe_text(editor, &out, "Save changes?", w - 4);
        fmt(&out, "\033[%d;%dH", y + 2, x + 2);
        color(editor, &out, C_DIALOG);
        safe_text(editor, &out, "Unsaved changes.", w - 4);
        if (h >= 7) {
            fmt(&out, "\033[%d;%dH", y + 3, x + 2);
            safe_text(editor, &out, "Discard changes or save them.", w - 4);
        }
        for (i = 0; i < buttons.count; i++) {
            fmt(&out, "\033[%d;%dH", y + h - 2, buttons.x[i] - 1);
            color(editor, &out, C_DIALOG_ACCENT);
            str(&out, i == selected ? ">" : " ");
            color(editor, &out, i == selected ? C_BUTTON_SEL : C_BUTTON);
            str(&out, buttons.label[i]);
        }
        color(editor, &out, C_DIALOG_BORDER);
        box_rule(editor, &out, x, y + h - 1, w, 'm', 'j', NULL);
        outall(out.s, out.n);
        free(out.s);
        k = key();
        if (k == K_ESC || k == K_EOF || k == CTRL('G') || k == 'c' || k == 'C')
            break;
        if (k == K_RESIZE) {
            screenfree(editor);
            render(editor);
            continue;
        }
        if (k == '\t' || k == K_RIGHT || k == K_DOWN)
            selected = (selected + 1) % 3;
        else if (k == K_BTAB || k == K_LEFT || k == K_UP)
            selected = (selected + 2) % 3;
        else if (k == 'd' || k == 'D' || k == 'o' || k == 'O' || k == 'n' || k == 'N') {
            result = 1;
            break;
        } else if (k == 's' || k == 'S' || k == 'y' || k == 'Y') {
            result = 2;
            break;
        } else if (k == '\r' || k == '\n' || k == ' ') {
            result = selected;
            break;
        } else if (k == K_MOUSE && !mouse.release && !mouse.motion && !mouse.wheel &&
            mouse.button == 0 && mouse.y == y + h - 2) {
            hit = appearance_confirm_hit(&buttons, mouse.x);
            if (hit >= 0) {
                result = hit;
                break;
            }
        }
    }
    screenfree(editor);
    if (result == 2) {
        render(editor);
        return save(editor, 0);
    }
    return result == 1;
}

/* Create or open a document after checking unsaved changes. */
static void new_open(Editor *editor, int open)
{
    Doc next;
    char *name = NULL;
    struct stat st;
    if (open) {
        name = file_chooser(editor, 0);
        if (!name || !*name) {
            free(name);
            return;
        }
        if (stat(name, &st) < 0 || !S_ISREG(st.st_mode)) {
            message(editor, "Open: choose an existing document");
            free(name);
            return;
        }
    }
    if (!confirm_changes(editor)) {
        free(name);
        return;
    }
    busy_begin("Loading document", 1);
    {
        int loaded = doc_load(&next, name);
        activity_done(editor);
        if (!loaded) {
            message(editor, "%s", error_msg);
            doc_free(&next);
            free(name);
            return;
        }
    }
    free(name);
    recovery_clear(editor);
    histfree(&editor->undo);
    histfree(&editor->redo);
    clipfree(editor);
    free(editor->search);
    editor->search = NULL;
    doc_free(editor->d);
    style_cache_forget(&next);
    *editor->d = next;
    editor->text_view = next.plain;
    screenfree(editor);
    editor->pos = (Pos){0, 0};
    while (editor->pos.b + 1 < next.n && next.b[editor->pos.b].invisible)
        editor->pos.b++;
    editor->top = 0;
    editor->pane_top = 0;
    editor->rev = editor->saved = editor->clock = 0;
    editor->preferred = -1;
    editor->selecting = editor->typing = editor->group = 0;
    editor->layout_dirty = 1;
    message(editor, open ? (next.plain ? "Opened text." : "Opened ODT.") : "New ODT document");
}

/* Never edit a range the author cannot see. Navigation can reveal targets,
 * but editing commands first expand the view and require an explicit retry. */
static int folded_command_safe(int a)
{
    switch (a) {
    case A_TEXT_VIEW:
    case A_EXPAND_OBJECTS:
    case A_BOOKMARK_MANAGER:
    case A_BODY_FOLD:
    case A_UNFOLD_ALL:
    case A_OUTLINE_PANE:
    case A_HEADING_PREV:
    case A_HEADING_NEXT:
    case A_REF_PREV:
    case A_REF_NEXT:
    case A_FIND:
    case A_NEXT:
    case A_FIND_PREV:
    case A_MARK:
    case A_CLEAR:
    case A_SELECT_ALL:
    case A_PARAPREV:
    case A_PARANEXT:
    case A_STATS:
    case A_DIAGNOSTICS:
    case A_SAVE:
    case A_SAVE_AS:
    case A_POSTSCRIPT:
    case A_PRINT:
    case A_PREVIEW:
    case A_PDF:
    case A_HTML:
    case A_MARKDOWN:
    case A_QUIT:
    case A_REDRAW:
    case A_HELP:
    case A_KEYS:
    case A_ABOUT:
    case A_THEME:
    case A_BORDERS:
    case A_MOUSE:
    case A_RELOAD:
    case A_RECOVERY:
        return 1;
    default:
        return 0;
    }
}

/* =====================================================================
 * Command dispatch and editor event loop
 * ===================================================================== */

/* Dispatch an editor command from menus or keyboard input. */
static int execute(Editor *editor, int a)
{
    static const int move_keys[] = {
        K_LEFT,
        K_RIGHT,
        K_UP,
        K_DOWN,
        K_HOME,
        K_END,
        K_PGUP,
        K_PGDN,
        K_DOC_HOME,
        K_DOC_END,
        K_WORDL,
        K_WORDR,
        K_SL,
        K_SR,
        K_SU,
        K_SD
    };
    if (a >= A_LEFT && a <= A_SD) {
        movement(editor, move_keys[a - A_LEFT]);
        return 0;
    }
    if (editor->fold_count && !folded_command_safe(a)) {
        unfold_all(editor);
        message(editor, "Sections expanded; repeat command to edit or inspect");
        return 0;
    }
    switch (a) {
    case A_BODY_FOLD:
        body_fold(editor);
        break;
    case A_UNFOLD_ALL:
        unfold_all(editor);
        message(editor, "All sections expanded");
        break;
    case A_OUTLINE_PANE:
        editor->pane_requested = !editor->pane_requested;
        screenfree(editor);
        message(editor, editor->pane_requested ? "Outline pane on (76+ columns)" : "Outline pane off");
        break;
    case A_REF_PREV:
        reference_jump(editor, -1);
        break;
    case A_REF_NEXT:
        reference_jump(editor, 1);
        break;
    case A_NEW:
        new_open(editor, 0);
        break;
    case A_OPEN:
        new_open(editor, 1);
        break;
    case A_HTML:
    case A_MARKDOWN:
        export_markup(editor, a == A_MARKDOWN);
        break;
    case A_POSTSCRIPT:
        export_postscript(editor);
        break;
    case A_PRINT:
    case A_PREVIEW:
    case A_PDF:
        output_document(editor, a);
        break;
    case A_PAGE_SETUP:
        page_setup(editor);
        break;
    case A_SAVE:
        save(editor, 0);
        break;
    case A_SAVE_AS:
        save(editor, 1);
        break;
    case A_QUIT:
        return confirm_changes(editor);
    case A_UNDO:
        undo(editor, 0);
        break;
    case A_REDO:
        undo(editor, 1);
        break;
    case A_MARK:
        mark(editor);
        break;
    case A_CLEAR:
        editor->selecting = editor->typing = 0;
        break;
    case A_SHARED_CUT:
    case A_CUT:
        clipboard(editor, 1);
        break;
    case A_SHARED_COPY:
    case A_COPY:
        clipboard(editor, 0);
        break;
    case A_PASTE:
    case A_SHARED_PASTE:
        paste(editor, 0);
        break;
    case A_SHARED_TEXT:
        paste(editor, 1);
        break;
    case A_SHARED_CLEAR:
        if (officeclip_clear()) {
            clipfree(editor);
            message(editor, "Clipboard cleared");
        } else
            message(editor, "%s", error_msg);
        break;
    case A_FIND:
        find(editor, 0);
        break;
    case A_NEXT:
        find(editor, 1);
        break;
    case A_FIND_PREV:
        find(editor, -1);
        break;
    case A_CANONICALIZE:
        canonicalize(editor);
        break;
    case A_LIST_GROUP_JOIN:
        join_list_groups(editor);
        break;
    case A_LIST_INDENT:
        list_level(editor, 1);
        break;
    case A_LIST_OUTDENT:
        list_level(editor, -1);
        break;
    case A_CLEAR_FORMAT:
        clear_format(editor);
        break;
    case A_RECOVERY:
        recovery_tick(editor, 1);
        break;
    case A_PARAPREV:
        movement(editor, K_PARAPREV);
        break;
    case A_PARANEXT:
        movement(editor, K_PARANEXT);
        break;
    case A_HEADING_PREV:
        heading_jump(editor, -1);
        break;
    case A_HEADING_NEXT:
        heading_jump(editor, 1);
        break;
    case A_REPLACE:
        replace_text(editor);
        break;
    case A_SPELL:
        spell_check(editor);
        break;
    case A_SELECT_ALL:
        select_all(editor);
        break;
    case A_DIAGNOSTICS:
        diagnostics(editor);
        break;
    case A_STATS:
        statistics(editor);
        break;
    case A_PARAGRAPH:
        enter(editor);
        break;
    case A_BREAK:
        insert_char(editor, '\n');
        break;
    case A_TAB:
        insert_char(editor, '\t');
        break;
    case A_LIST:
        list_command(editor);
        break;
    case A_INSERT_TABLE:
        table_command(editor, 1);
        break;
    case A_COPY_TABLE:
        copy_table(editor);
        break;
    case A_DELETE_TABLE:
        delete_table(editor);
        break;
    case A_GRID:
        table_command(editor, 0);
        break;
    case A_ADD_ROW:
        table_command(editor, 'r');
        break;
    case A_DEL_ROW:
        table_command(editor, 'd');
        break;
    case A_ADD_COL:
        table_command(editor, 'c');
        break;
    case A_DEL_COL:
        table_command(editor, 'x');
        break;
    case A_MERGE_CELLS:
        table_command(editor, 'm');
        break;
    case A_SPLIT_CELL:
        table_command(editor, 's');
        break;
    case A_TABLE_FORMAT:
        table_command(editor, 'f');
        break;
    case A_BOLD:
        format(editor, BOLD);
        break;
    case A_ITALIC:
        format(editor, ITALIC);
        break;
    case A_UNDERLINE:
        format(editor, UNDER);
        break;
    case A_STRIKE:
        format(editor, STRIKE);
        break;
    case A_SUPER:
        format(editor, SUPER);
        break;
    case A_SUB:
        format(editor, SUB);
        break;
    case A_SPECIAL:
        special_character(editor);
        break;
    case A_FONT:
        direct_font(editor, P_FONT);
        break;
    case A_FONT_SIZE:
        direct_font(editor, P_SIZE);
        break;
    case A_STYLE:
        pick_style(editor);
        break;
    case A_PROPERTIES:
        inspector(editor);
        break;
    case A_ALIGNMENT:
        alignment(editor);
        break;
    case A_DEFAULT_STYLE:
        default_style(editor);
        break;
    case A_PAGE_BREAK:
        page_break(editor);
        break;
    case A_HYPERLINK:
        hyperlink(editor);
        break;
    case A_HEADER:
        running_edit(editor, 0);
        break;
    case A_FOOTER:
        running_edit(editor, 1);
        break;
    case A_METADATA:
        metadata_edit(editor);
        break;
    case A_LIST_FIGURES:
        caption_index(editor,0);
        break;
    case A_LIST_TABLES:
        caption_index(editor,1);
        break;
    case A_TOC:
        toc_insert(editor);
        break;
    case A_SECTION_COLUMNS:
        section_columns(editor);
        break;
    case A_SECTION:
        section_insert(editor);
        break;
    case A_INSERT_BOOKMARK:
        insert_bookmark(editor);
        break;
    case A_BOOKMARK_MANAGER:
        bookmark_manager(editor);
        break;
    case A_INSERT_FIELD:
        insert_document_field(editor);
        break;
    case A_COUNTER_MANAGER:
        counter_command(editor,0);
        break;
    case A_INSERT_COUNTER:
        counter_command(editor,1);
        break;
    case A_NUMBERED_CAPTION:
        numbered_caption(editor);
        break;
    case A_PAGE_REFERENCE:
        cross_reference(editor,1);
        break;
    case A_CAPTION_REFERENCE:
        cross_reference(editor,2);
        break;
    case A_CROSS_REFERENCE:
        cross_reference(editor,0);
        break;
    case A_UPDATE_FIELDS:
        update_fields(editor);
        break;
    case A_DOCUMENT_NUMBERING:
        document_numbering(editor);
        break;
    case A_LIST_NUMBERING:
        list_numbering(editor);
        break;
    case A_CAPTION:
        caption_command(editor);
        break;
    case A_TEXT_FRAME:
        text_frame_command(editor);
        break;
    case A_PICTURE:
        picture_command(editor);
        break;
    case A_FOOTNOTE:
        note_insert(editor, 0);
        break;
    case A_ENDNOTE:
        note_insert(editor, 1);
        break;
    case A_NAMED_STYLES:
        named_styles(editor);
        break;
    case A_HEADING_LEVEL:
        heading_level(editor);
        break;
    case A_EXPAND_OBJECTS:
        editor->cfg.expand_objects = !editor->cfg.expand_objects;
        editor->layout_dirty = 1;
        editor->preferred = -1;
        message(editor, editor->cfg.expand_objects ? "Embedded objects expanded" : "Embedded objects compact");
        break;
    case A_TEXT_VIEW:
        editor->text_view = !editor->text_view;
        editor->preferred = -1;
        screenfree(editor);
        message(editor, editor->text_view ? "Text editor view on" : "Text editor view off");
        break;
    case A_REVEAL:
        editor->reveal = !editor->reveal;
        editor->layout_dirty = 1;
        editor->top = 0;
        message(editor, editor->reveal ? "Reveal Codes on - Format > Properties" : "Reveal Codes off");
        break;
    case A_TREE:
        structure(editor);
        break;
    case A_OUTLINE:
        outline(editor);
        break;
    case A_REDRAW:
        screenfree(editor);
        outall("\033[2J", 4);
        break;
    case A_THEME:
        appearance_picker(editor, 0);
        break;
    case A_BORDERS:
        appearance_picker(editor, 1);
        break;
    case A_MOUSE:
        mouse_mode(!mouse_on);
        message(editor, "Mouse %s (set mouse in preferences to persist)", mouse_on ? "on" : "off");
        break;
    case A_RELOAD:
        ui_load(&editor->cfg);
        editor->recovery_interval = editor->cfg.autosave;
        editor->recovery_due = 0;
        configure_mouse(editor);
        screenfree(editor);
        message(editor, "%s", *editor->cfg.warning ? editor->cfg.warning : "Preferences reloaded");
        break;
    case A_HELP:
        help(editor);
        break;
    case A_KEYS:
        keybindings(editor);
        break;
    case A_ABOUT:
        {
            const char *s[] = {
                "Oddtext 0.9.9pl9",
                "Won't be big and professional like GNU",
                "Bobbi + GPT6.2",
                "Structure-first OpenDocument word processing",
                "Portable C / POSIX / ANSI terminals",
                "No linked dependencies other than libc.",
                "Local documents, no network services",
                "ODT packaging uses zip/unzip; print, preview and PDF tools are optional."
            };
            text_view(editor, "About Oddtext", s, sizeof s / sizeof *s);
            break;
        }
    case A_BACKSPACE:
        remove_char(editor, 1);
        break;
    case A_DELETE:
        remove_char(editor, 0);
        break;
    default:
        break;
    }
    return 0;
}

/* Initialise the editor, run the terminal event loop and release its state. */
int editor(Doc *doc)
{
    Editor e;
    int k, a, done = 0;
    const char *no_fast = getenv("ODDTEXT_NOFASTREDRAW");
    memset(&e, 0, sizeof e);
    e.fast_redraw = !(no_fast && *no_fast && strcmp(no_fast, "0"));
    e.d = doc;
    e.text_view = doc->plain;
    e.menu = -1;
    while (e.pos.b + 1 < doc->n && doc->b[e.pos.b].invisible)
        e.pos.b++;
    e.preferred = -1;
    e.ascii = MB_CUR_MAX == 1;
    ui_load(&e.cfg);
    if (!terminal()) {
        err("Interactive terminal required");
        return 0;
    }
    configure_mouse(&e);
    e.recovery_interval = e.cfg.autosave;
    recovery_editor = &e;
    message(&e, "%s", *e.cfg.warning ? e.cfg.warning : doc->tracked ? "Opened ODT. Tracked changes: document read-only." : doc->plain ? (doc->text_existing ? "Opened text document" : "New text document") : doc->existing ? "Opened ODT. ! denotes read-only content." : "New ODT document");
    while (!done && !stop_flag) {
        if (suite_status_capture(&e.status, e.msg) && e.screen && e.screenrows > 0) {
            /* A repeated message is still fresh feedback. */
            free(e.screen[e.screenrows - 1]);
            e.screen[e.screenrows - 1] = NULL;
        }
        render(&e);
        k = key();
        if (k == K_EOF)
            break;
        if (k == K_RESIZE)
            continue;
        if (k < 32 || k == 127 || k > 0x10ffff)
            e.group = 0;
        a = ui_action(&e.cfg, k);
        /* Set only here, before any menu or command dispatch, and consume
         * on the next render. A selected frame cannot supply reusable rows
         * even if the navigation event subsequently clears the selection. */
        e.reuse_rows = e.fast_redraw && !e.selecting &&
            ((k != K_MOUSE && ((a >= A_LEFT && a <= A_WORDR) ||
                a == A_PARAPREV || a == A_PARANEXT || a == A_BACKSPACE ||
                a == A_DELETE || a == A_TAB || a == A_BREAK ||
                (!a && k >= 32 && k <= 0x10ffff && k != 127 &&
                    k != 0xfffe && k != 0xffff))) ||
                (k == K_MOUSE && mouse.wheel));
        if (k == K_MOUSE) {
            if (!mouse.release && !mouse.motion && !mouse.wheel && mouse.button == 0 && mouse.y == 2) {
                int m = menu_hit(&e, mouse.x);
                if (m >= 0)
                    a = menu_loop(&e, m);
            } else
                mouse_document(&e);
        } else if (a >= A_MENU_FILE && a <= A_MENU_HELP)
            a = menu_loop(&e, a - A_MENU_FILE);
        else if (a == A_MENU)
            a = menu_loop(&e, M_FILE);
        else if (k == K_ESC)
            a = A_CLEAR;
        if (a)
            done = execute(&e, a);
        else if (k >= 32 && k <= 0x10ffff && k != 127 && k != 0xfffe && k != 0xffff) {
            if (e.fold_count) {
                unfold_all(&e);
                message(&e, "Sections expanded; repeat key to edit");
            } else
                insert_char(&e, (uint32_t) k);
        }
    }
    recovery_editor = NULL;
    if (done)
        recovery_clear(&e);
    else if (e.rev != e.saved && (e.recovery_interval || e.recovery_path)) {
        if (e.recovery_rev != e.rev || e.snapshot_epoch != e.recovery_epoch || !e.recovery_path)
            recovery_tick(&e, 1);
        if (e.recovery_path)
            fprintf(stderr, "\nRecovery copy (if saved): %s\n", e.recovery_path);
        free(e.recovery_path);
    } else
        recovery_clear(&e);
    restore();
    if (done)
        outall("\033[2J\033[H", 7);
    histfree(&e.undo);
    histfree(&e.redo);
    screenfree(&e);
    free(e.lines);
    free(e.scratch);
    free(e.search);
    free(e.folds);
    free(e.pane_headings);
    clipfree(&e);
    return 1;
}
