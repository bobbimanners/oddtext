#include "../common/suite.h"
/* Small ANSI terminal spreadsheet. No curses or GUI dependencies. */
#include "sheet.h"
#include "officeclip.h"
#include "keys.h"
#include "filelist.h"
#include <unistd.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <signal.h>
#include <errno.h>
#include <ctype.h>
#include <strings.h>
#include <locale.h>
#include <wchar.h>
#include <time.h>
#include <fcntl.h>
#include <float.h>
#include "appearance.h"
FILE *profile_log;
unsigned long profile_counts[PROF_COUNT];

void profile_start(ProfileSample *s)
{
    if (!profile_log) return;
    gettimeofday(&s->wall, NULL);
    s->cpu = clock();
    memcpy(s->counts, profile_counts, sizeof s->counts);
}

void profile_end(ProfileSample *s, const char *phase)
{
    struct timeval now;
    clock_t cpu;
    int i;
    static const char *names[] = {"cell", "style", "style_probe", "property",
        "formula_hit", "formula_miss", "height", "recalc", "prop_hit",
        "cell_style_hit", "data_probe", "data_hit", "cache_reset"};
    if (!profile_log) return;
    cpu = clock();
    gettimeofday(&now, NULL);
    fprintf(profile_log, "%s wall_ms=%.3f cpu_ms=%.3f", phase,
        (now.tv_sec - s->wall.tv_sec) * 1000.0 + (now.tv_usec - s->wall.tv_usec) / 1000.0,
        (double)(cpu - s->cpu) * 1000.0 / CLOCKS_PER_SEC);
    for (i = 0; i < PROF_COUNT; i++)
        fprintf(profile_log, " %s=%lu", names[i], profile_counts[i] - s->counts[i]);
    fputc('\n', profile_log);
    fflush(profile_log);
}

typedef struct {
    int key;
    const char *name;
} KeyName;
static const KeyName names[] = {
    {K_LEFT, "Left"},
    {K_RIGHT, "Right"},
    {K_UP, "Up"},
    {K_DOWN, "Down"},
    {K_HOME, "Home"},
    {K_END, "End"},
    {K_PGUP, "PgUp"},
    {K_PGDN, "PgDn"},
    {K_DEL, "Delete"},
    {K_DOC_HOME, "Ctrl-Home"},
    {K_DOC_END, "Ctrl-End"},
    {K_WORDL, "Ctrl-Left"},
    {K_WORDR, "Ctrl-Right"},
    {K_SL, "Shift-Left"},
    {K_SR, "Shift-Right"},
    {K_SU, "Shift-Up"},
    {K_SD, "Shift-Down"},
    {127, "Backspace"},
    {13, "Enter"},
    {9, "Tab"},
    {0, "Ctrl-Space"},
    {K_ESC, "Esc"},
    {K_PARAPREV, "Ctrl-Up"},
    {K_PARANEXT, "Ctrl-Down"}
};

/* Compare key and preference names without regard to case. */
static int equal(const char *a, const char *b)
{
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
        a++;
        b++;
    }
    return !*a && !*b;
}

/* Trim leading and trailing whitespace in place. */
static char *trim(char *s)
{
    char *z;
    while (isspace((unsigned char)*s))
        s++;
    z = s + strlen(s);
    while (z > s && isspace((unsigned char) z[-1]))
        *--z = 0;
    return s;
}

/* Translate a printable key name into an internal key code. */
static int parse_key(const char *s)
{
    size_t i;
    int function_number;
    char c, tail;
    for (i = 0; i < sizeof names / sizeof *names; i++)
        if (equal(s, names[i].name))
            return names[i].key;
    if ((s[0] == 'F' || s[0] == 'f') && sscanf(s + 1, "%d%c", &function_number, &tail) == 1 &&
        function_number >= 1
        && function_number <= 12)
        return K_F1 + function_number - 1;
    if (strlen(s) == 6 && tolower((unsigned char) s[0]) == 'c' && tolower((unsigned char) s[1]) == 't' &&
        tolower((unsigned char) s[2]) == 'r'
        && tolower((unsigned char) s[3]) == 'l' && s[4] == '-') {
        c = toupper((unsigned char) s[5]);
        if ((c >= 'A' && c <= 'Z') || c == '@')
            return CTRL(c);
    }
    if (strlen(s) == 5 && tolower((unsigned char) s[0]) == 'a' && tolower((unsigned char) s[1]) == 'l' &&
        tolower((unsigned char) s[2]) == 't'
        && s[3] == '-' && s[4] >= 33 && s[4] <= 126 && s[4] != '[' && s[4] != ',')
        return ALT(tolower((unsigned char) s[4]));
    return -1;
}

static int theme = 0, mouse_pref = 0, autosave = 60, borders = 0;
static char config_warning[256];
static char print_command[512] = "lpr %s", preview_command[512] = "gv %s";
/* Render grid lines to a disposable byte buffer when caching.  The
 * buffer contains only line contents, never a terminal cursor position. */
static Buf *grid_output;
static int terminal_optimise = 1;
static char terminal_stdout_buffer[8192];

/* Emit a run without per-character stdio calls or a temporary string. */
static void grid_write(const char *s, size_t n)
{
    if (!n) return;
    if (grid_output) add(grid_output, s, n);
    else fwrite(s, 1, n, stdout);
}

static void grid_spaces(int n)
{
    static const char spaces[] =
        "                                                                ";
    int k;
    if (!terminal_optimise) {
        while (n-- > 0) {
            if (grid_output) add(grid_output, " ", 1);
            else putchar(' ');
        }
        return;
    }
    while (n > 0) {
        k = n > (int)sizeof spaces - 1 ? (int)sizeof spaces - 1 : n;
        grid_write(spaces, (size_t)k);
        n -= k;
    }
}

static void grid_puts(const char *s)
{
    if (grid_output) str(grid_output, s);
    else fputs(s, stdout);
}

static void grid_putc(int c)
{
    char ch = (char)c;
    if (grid_output) add(grid_output, &ch, 1);
    else putchar(c);
}

/* All grid format strings below emit at most a few dozen bytes. */
static void grid_printf(const char *f, ...)
{
    va_list a;
    char tmp[128];
    int n;
    va_start(a, f);
    if (!grid_output) vprintf(f, a);
    else {
        n = vsnprintf(tmp, sizeof tmp, f, a);
        if (n >= 0 && n < (int)sizeof tmp) add(grid_output, tmp, (size_t)n);
        else if (n >= (int)sizeof tmp) {
            char *large = xmalloc((size_t)n + 1);
            va_end(a);
            va_start(a, f);
            vsnprintf(large, (size_t)n + 1, f, a);
            add(grid_output, large, (size_t)n);
            free(large);
        }
    }
    va_end(a);
}

static void colour(int role)
{
    grid_puts(themes[theme].sgr[role]);
}

#define WIDTH 14
#define MAX_VISIBLE 512
#define EDIT_MAX 4096
#define HISTORY 16
#define HISTORY_BYTES (4u*1024u*1024u)
typedef struct {
    char *xml, *styles;
    size_t n, ns;
    int sh, row, col;
} Snap;
typedef struct {
    Snap s[HISTORY];
    int n;
    size_t bytes;
} Hist;
typedef struct {
    Book *b;
    Place *places;
    size_t nplaces;
    int *tabs;
    int hitcols[MAX_VISIBLE], hitwidth[MAX_VISIBLE], nhit;
    int dragging, freeze_r, freeze_c, fr, fc, native_filter;
    int sh, row, col, top, left, rows, cols;
    int anchor_r, anchor_c, selecting;
    unsigned char *hidden;
    int filter_first, filter_last;
    char **clip, **clip_styles;
    char *cut_xml;
    int cut_sh, cut_r0, cut_c0, cut_r1, cut_c1;
    int clip_rows, clip_cols, clip_r, clip_c, clip_sh, clip_formulas;
    char clip_id[64];
    Hist undo, redo;
    char msg[512];
    SuiteStatus status;
} View;
static struct termios saved;
static int raw_on, mouse_on, mx, my, mb, mrelease;
static void mouse_mode(int on)
{
    if (on != mouse_on) {
        fputs(appearance_mouse_sequence(on, 1), stdout);
        mouse_on = on;
    }
}

static void clear_filter(View *v)
{
    free(v->hidden);
    v->hidden = NULL;
}

static int filtered(View *v)
{
    return v->hidden || v->native_filter;
}

static void ensure_places(View *v)
{
    size_t n = v->b->n;
    if (n > v->nplaces) {
        Place *p = xmalloc(n*sizeof *p);
        memset(p, 0, n*sizeof *p);
        if (v->places)
            memcpy(p, v->places, v->nplaces*sizeof *p);
        free(v->places);
        v->places = p;
        v->nplaces = n;
    }
}

static void store_place(View *v)
{
    ensure_places(v);
    v->places[v->sh].row = v->row;
    v->places[v->sh].col = v->col;
    v->places[v->sh].top = v->top;
    v->places[v->sh].left = v->left;
    v->places[v->sh].freeze_r = v->freeze_r;
    v->places[v->sh].freeze_c = v->freeze_c;
}

static void load_place(View *v, int sh)
{
    ensure_places(v);
    v->sh = sh;
    v->row = v->places[sh].row;
    v->col = v->places[sh].col;
    v->top = v->places[sh].top;
    v->left = v->places[sh].left;
    v->freeze_r = v->places[sh].freeze_r;
    v->freeze_c = v->places[sh].freeze_c;
    v->selecting = v->dragging = 0;
    v->native_filter = book_native_status(v->b, sh);
    if (v->native_filter)
        v->freeze_r = v->freeze_c = 0;
}

static void switch_sheet(View *v, int sh)
{
    if (sh < 0 || (size_t) sh >= v->b->n || sh == v->sh)
        return;
    clear_filter(v);
    store_place(v);
    load_place(v, sh);
}

static volatile sig_atomic_t stop, resized;
static void on_signal(int sig)
{
    if (sig == SIGWINCH)
        resized = 1;
    else
        stop = 1;
}

static void restore(void)
{
    if (raw_on) {
        mouse_mode(0);
        tcsetattr(0, TCSAFLUSH, &saved);
        printf("\033[0m\033[2J\033[H\033[?25h\033[?1049l");
        fflush(stdout);
        raw_on = 0;
    }
}

static int raw(void)
{
    struct termios t;
    if (tcgetattr(0, &saved) < 0)
        return 0;
    t = saved;
    t.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    t.c_oflag &= ~OPOST;
    t.c_cflag |= CS8;
    t.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSAFLUSH, &t) < 0)
        return 0;
    raw_on = 1;
    atexit(restore);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGWINCH, on_signal);
    printf("\033[?1049h\033[2J\033[?25l");
    return 1;
}

static int byte(int timeout)
{
    unsigned char c;
    fd_set f;
    struct timeval tv;
    int k;
    if (stop)
        return K_EOF;
    if (resized) {
        resized = 0;
        return K_RESIZE;
    }
    if (timeout >= 0) {
        FD_ZERO(&f);
        FD_SET(0, &f);
        tv.tv_sec = timeout / 1000;
        tv.tv_usec = (timeout % 1000)*1000;
        k = select(1, &f, NULL, NULL, &tv);
        if (k <= 0)
            return -1;
    }
    k = read(0, &c, 1);
    if (k == 1)
        return c;
    if (k < 0 && errno == EINTR)
        return stop ? K_EOF : K_RESIZE;
    return K_EOF;
}

static int key_wait(int timeout)
{
    int k = byte(timeout), a, b, c;
    char seq[16];
    int n = 0;
    if (k != 27)
        return k;
    a = byte(50);
    if (a < 0)
        return K_ESC;
    if (a != '[' && a != 'O')
        return a >= 33 && a <= 126 ? ALT(tolower(a)) : K_ESC;
    b = byte(50);
    if (b < 0 || b > 255)
        return K_ESC;
    if (a == '[' && b == '<') {
        char report[64];
        int z = 0, used = 0;
        while (z < 63) {
            c = byte(50);
            if (c < 0 || c > 255)
                return K_ESC;
            if (c == 'M' || c == 'm') {
                report[z] = 0;
                if (sscanf(report, "%d;%d;%d%n", &mb, &mx, &my, &used) == 3 && used == z && mx > 0 && my > 0 &&
                    mb >= 0) {
                    mrelease = c == 'm';
                    return K_MOUSE;
                }
                return K_ESC;
            }
            if ((c < '0' || c > '9') && c != ';')
                return K_ESC;
            report[z++] = (char) c;
        }
        return K_ESC;
    }
    if (a == '[' && b == '[') {
        c = byte(50);
        return c >= 'A' && c <= 'E' ? K_F1 + c - 'A' : K_ESC;
    }
    if (a == '[' && b == 'Z')
        return K_BTAB;
    if (b == 'A')
        return K_UP;
    if (b == 'B')
        return K_DOWN;
    if (b == 'C')
        return K_RIGHT;
    if (b == 'D')
        return K_LEFT;
    if (b == 'H')
        return K_HOME;
    if (b == 'F')
        return K_END;
    if (a == 'O' && b >= 'P' && b <= 'S')
        return K_F1 + b - 'P';
    seq[n++] = (char) b;
    while (n < 15 && ((b >= '0' && b <= '9') || b == ';')) {
        c = byte(50);
        if (c < 0 || c > 255)
            break;
        b = c;
        seq[n++] = (char) c;
    }
    seq[n] = 0;
    if (!strcmp(seq, "1;2A"))
        return K_SU;
    if (!strcmp(seq, "1;2B"))
        return K_SD;
    if (!strcmp(seq, "1;2C"))
        return K_SR;
    if (!strcmp(seq, "1;2D"))
        return K_SL;
    if (!strcmp(seq, "11~"))
        return K_F1;
    if (!strcmp(seq, "3~"))
        return K_DEL;
    if (!strcmp(seq, "5~"))
        return K_PGUP;
    if (!strcmp(seq, "6~"))
        return K_PGDN;
    if (!strcmp(seq, "12~"))
        return K_F2;
    if (!strcmp(seq, "1~") || !strcmp(seq, "7~"))
        return K_HOME;
    if (!strcmp(seq, "4~") || !strcmp(seq, "8~"))
        return K_END;
    {
        static const int f[] = {11, 12, 13, 14, 15, 17, 18, 19, 20, 21, 23, 24};
        int i;
        char t[8];
        for (i = 0; i < 12; i++) {
            sprintf(t, "%d~", f[i]);
            if (!strcmp(seq, t))
                return K_F1 + i;
        }
    }
    return K_ESC;
}

static View *recovery_view;
static char *recovery_path, *recovered_path;
static time_t recovery_due;
static void recovery_clear(void)
{
    recovery_remove(recovery_path);
    recovery_path = NULL;
    recovery_remove(recovered_path);
    recovered_path = NULL;
}

static void recovery_tick(int force)
{
    time_t now = time(NULL);
    View *v = recovery_view;
    if (!v || !v->b->dirty || (!force && (!autosave || now < recovery_due)))
        return;
    if (!v->b->path) {
        if (force)
            strcpy(v->msg, "Save the untitled workbook to enable recovery");
        return;
    }
    recovery_due = now + (autosave ? autosave : 60);
    if (!recovery_path)
        recovery_path = recovery_create(v->b->path);
    if (recovery_path && book_recovery(v->b, recovery_path)) {
        if (force)
            strcpy(v->msg, "Recovery copy saved");
    } else
        snprintf(v->msg, sizeof v->msg, "Recovery failed: %.450s", error_msg);
}

static int key(void)
{
    int k;
    /* Full buffering must never hide a prompt while waiting for input.
     * Most dialogs already flush; this also covers less common paths. */
    fflush(stdout);
    do {
        k = key_wait(1000);
        recovery_tick(0);
    } while (k == -1);
    return k;
}

static void dimensions(View *v)
{
    struct winsize w;
    v->rows = 24;
    v->cols = 80;
    if (ioctl(1, TIOCGWINSZ, &w) == 0 && w.ws_row && w.ws_col) {
        v->rows = w.ws_row;
        v->cols = w.ws_col;
    }
}

/* Clip at terminal character boundaries and neutralise control bytes from XML. */
static int print_text(const char *s, int width, int pad, int right)
{
    size_t n, p = 0, start;
    int used = 0, w;
    uint32_t ch;
    Buf buf = {0};
    const unsigned char *ascii = (const unsigned char *)s;
    /* Printable ASCII is always one terminal column per byte. Stop at
     * the clipping boundary, but defer to Unicode if the following byte
     * is non-ASCII (a combining mark might still fit at the boundary).
     * Control bytes also use the original sanitising path. */
    if (terminal_optimise && width >= 0) {
        while (used < width && ascii[used] >= 32 && ascii[used] <= 126)
            used++;
        if (!ascii[used] || (used == width && ascii[used] >= 32 && ascii[used] <= 126)) {
            if (pad && right)
                grid_spaces(right == 2 ? (width - used) / 2 : width - used);
            grid_write(s, (size_t)used);
            if (pad && right != 1)
                grid_spaces(right == 2 ? width - used - (width - used) / 2 : width - used);
            return used;
        }
        used = 0;
    }
    n = strlen(s);
    while (p < n) {
        start = p;
        ch = utfget(s, n, &p);
        if (p <= start)
            break;
        if (ch < 32 || ch == 127 || (ch >= 128 && ch < 160)) {
            ch = '?';
        }
        w = wcwidth((wchar_t) ch);
        if (w < 0) {
            ch = '?';
            w = 1;
        }
        if (used + w > width)
            break;
        utfput(&buf, ch);
        used += w;
    }
    if (pad && right)
        grid_spaces(right == 2 ? (width - used) / 2 : width - used);
    if (buf.s)
        grid_puts(buf.s);
    if (pad && right != 1)
        grid_spaces(right == 2 ? width - used - (width - used) / 2 : width - used);
    free(buf.s);
    return used;
}

static void line(int row)
{
    printf("\033[%d;1H", row);
    colour(C_NORMAL);
    printf("\033[2K");
}

/* Same DEC glyph vocabulary and automatic fallback as Oddtext. */
static void art(char ch, int n)
{
    int mode = appearance_mode(borders, wcwidth((wchar_t) 0x2500) == 1);
    const char *u;
    if (n <= 0)
        return;
    if (mode == BORDER_VT100) {
        grid_puts("\033(0");
        while (n--)
            grid_putc(ch);
        grid_puts("\033(B");
    } else {
        u = appearance_glyph(ch, mode);
        while (n--)
            grid_puts(u);
    }
}

static void rule(int x, int y, int w, char a, char b)
{
    printf("\033[%d;%dH", y, x);
    colour(C_MENU);
    art(a, 1);
    art('q', w - 2);
    art(b, 1);
}

static int visible_rows(View *v)
{
    return v->rows > 5 ? v->rows - 6 : 1;
}

/* Scratch geometry survives only consecutive plain cursor moves; never
 * retain XML pointers. Direct-mapped slots bound memory on large sheets. */
#define GEOM_SLOTS 1024
static struct { int key, value; } width_memo[GEOM_SLOTS], height_memo[GEOM_SLOTS], edge_memo[GEOM_SLOTS];
static int geometry_active;
static unsigned long geometry_generation;

static int grid_width(View *v, int col)
{
    int slot = col & (GEOM_SLOTS - 1), value;
    if (geometry_active && width_memo[slot].key == col + 1)
        return width_memo[slot].value;
    value = column_width(v->b, v->sh, col);
    if (geometry_active) {
        width_memo[slot].key = col + 1;
        width_memo[slot].value = value;
    }
    return value;
}

static int widths(View *v, int *w)
{
    int n = 0, remaining = v->cols - 8, k, c;
    while (remaining > 1 && n < MAX_VISIBLE) {
        c = n < v->fc ? n : v->left + n - v->fc;
        if (c >= COLMAX)
            break;
        k = grid_width(v, c);
        if (k > remaining - 1)
            k = remaining - 1;
        v->hitcols[n] = c;
        w[n++] = k;
        remaining -= k + 1;
    }
    return n;
}

static int hidden_row(View *v, int r)
{
    Row *row;
    const char *vis;
    if (v->hidden && r >= v->filter_first && r <= v->filter_last && v->hidden[r - v->filter_first])
        return 1;
    if (!v->native_filter || r < 0 || r >= ROWMAX)
        return 0;
    book_cell(v->b, v->sh, r, 0, &row);
    vis = row ? xml_attr(&v->b->tree.n[row->node], T("visibility")) : NULL;
    return vis && !strcmp(vis, "filter");
}

static int visible_row(View *v, int r, int step)
{
    while (r >= 0 && r < ROWMAX && hidden_row(v, r))
        r += step;
    return r;
}

static int row_next(View *v, int r)
{
    return visible_row(v, r + 1 == v->fr ? v->top : r + 1, 1);
}

static void bounds(View *v, int *r0, int *c0, int *r1, int *c1)
{
    *r0 = *r1 = v->row;
    *c0 = *c1 = v->col;
    if (v->selecting) {
        if (v->anchor_r < *r0)
            *r0 = v->anchor_r;
        else
            *r1 = v->anchor_r;
        if (v->anchor_c < *c0)
            *c0 = v->anchor_c;
        else
            *c1 = v->anchor_c;
    }
    if (v->selecting == 2) {
        *c0 = 0;
        *c1 = COLMAX - 1;
    }
    if (v->selecting == 3) {
        *r0 = 0;
        *r1 = ROWMAX - 1;
    }
}

static int selected(View *v, int r, int c)
{
    int r0, c0, r1, c1;
    bounds(v, &r0, &c0, &r1, &c1);
    return r >= r0 && r <= r1 && c >= c0 && c <= c1;
}

/* Map RGB onto the eight basic ANSI colours, including on Linux console. */
static int ansi_colour(int rgb)
{
    int r = (rgb >> 16)&255, g = (rgb >> 8)&255, b = rgb&255;
    if (r < 80 && g < 80 && b < 80)
        return 0;
    if (r > 175 && g > 175 && b > 175)
        return 7;
    return (r >= 128 ? 1 : 0) | (g >= 128 ? 2 : 0) | (b >= 128 ? 4 : 0);
}

static void paint(CellStyle *st, int sel, int formula)
{
    colour(C_NORMAL);
    if (st->bold)
        grid_puts("\033[1m");
    if (st->italic)
        grid_puts("\033[3m");
    if (st->underline)
        grid_puts("\033[4m");
    if (st->fg >= 0)
        grid_printf("\033[%dm", 30 + ansi_colour(st->fg));
    else if (formula) {
        colour(C_ACCENT);
        if (st->bold)
            grid_puts("\033[1m");
        if (st->italic)
            grid_puts("\033[3m");
        if (st->underline)
            grid_puts("\033[4m");
    }
    if (st->bg >= 0)
        grid_printf("\033[%dm", 40 + ansi_colour(st->bg));
    if (sel) {
        colour(C_SELECT);
        if (st->bold)
            grid_puts("\033[1m");
        if (st->italic)
            grid_puts("\033[3m");
        if (st->underline)
            grid_puts("\033[4m");
    }
}

static int input_width(const char *s, size_t n);
/* Mixed spans on a single displayed line; wrapping still uses the plain
 * text projection, so layout and cursor positions do not change. */
static int paint_rich(View *v, int row, int col, Cell *cell, const char *plain, int width, int align, CellStyle *base,
    int sel)
{
    int n, i, used = 0, skip = 0, w, pad;
    Buf text = {0}, style = {0};
    CellStyle st;
    if (!cell || cell_simple(v->b, cell) || strchr(plain, '\n') || base->wrap || !*plain || cell_attr(v->b, cell,
            T("formula")))
        return 0;
    n = book_rich_run(v->b, v->sh, row, col, 0, NULL, NULL);
    if (n <= 0 || n > 128)
        return 0;
    /* Validate the projection before emitting anything. */
    for (i = 1; i <= n; i++) {
        book_rich_run(v->b, v->sh, row, col, i, &text, NULL);
        if ((size_t) skip + text.n > strlen(plain) || (text.n && strncmp(plain + skip, text.s, text.n))) {
            free(text.s);
            return 0;
        }
        skip += text.n;
        text.n = 0;
        if (text.s)
            text.s[0] = 0;
    }
    if ((size_t) skip != strlen(plain)) {
        free(text.s);
        return 0;
    }
    w = input_width(plain, strlen(plain));
    if (w > width)
        w = width;
    pad = align == 1 ? width - w : align == 2 ? (width - w) / 2 : 0;
    paint(base, sel, 0);
    print_text("", pad, 1, 0);
    used = pad;
    for (i = 1; i <= n && used < width; i++) {
        text.n = style.n = 0;
        if (text.s)
            text.s[0] = 0;
        if (style.s)
            style.s[0] = 0;
        book_rich_run(v->b, v->sh, row, col, i, &text, &style);
        st = *base;
        rich_style(v->b, style.s, &st);
        paint(&st, sel, 0);
        w = print_text(text.s ? text.s : "", width - used, 0, 0);
        used += w;
        if (w < input_width(text.s ? text.s : "", text.n))
            break;
    }
    paint(base, sel, 0);
    print_text("", width - used, 1, 0);
    free(text.s);
    free(style.s);
    return 1;
}

static const char *menus[] = {"File", "Edit", "Insert", "Format", "View", "Sheet", "Options", "Help"};
static const char mnemonics[] = "fenmvaoh";
static int menu_hot(int group);
static void menu_tab(int i, int active)
{
    const char *p = menus[i];
    int hot = 0, letter = menu_hot(i), role = i == active ? C_MENU_SEL : C_MENU;
    colour(role);
    putchar(' ');
    while (*p) {
        if (!hot && tolower((unsigned char)*p) == letter) {
            fputs("\033[4m", stdout);
            putchar(*p++);
            colour(role);
            hot = 1;
        } else
            putchar(*p++);
    }
    putchar(' ');
}

static void menubar(int active, int width)
{
    int i, used = 0, n;
    line(2);
    colour(C_MENU);
    printf("\033[2K");
    for (i = 0; i < 8; i++) {
        n = (int) strlen(menus[i]) + 2;
        if (used + n > width)
            break;
        used += n;
        menu_tab(i, active);
    }
    printf("\033[0m");
}

static void activate_tab(int group, int width)
{
    int i, x = 1;
    for (i = 0; i < group; i++)
        x += (int) strlen(menus[i]) + 2;
    if (x + (int) strlen(menus[group]) + 1 <= width) {
        printf("\033[2;%dH", x);
        menu_tab(group, group);
        printf("\033[0m");
    }
}

/* Return one visual line, preserving UTF-8 boundaries and explicit breaks.
 * Prefer word boundaries, but split overlong words. */
static const char *visual_line(const char *s, int width, int wrap, Buf *out)
{
    size_t n = strlen(s), p = 0, start, last = 0, end;
    int used = 0, w;
    uint32_t ch;
    while (p < n && s[p] != '\n') {
        start = p;
        ch = utfget(s, n, &p);
        w = wcwidth((wchar_t) ch);
        if (w < 0)
            w = 1;
        if (wrap && used + w > width) {
            p = start;
            if (!p) {
                p = 1;
                while (p < n && ((unsigned char) s[p]&0xc0) == 0x80)
                    p++;
            } else if (last && ch != ' ')
                p = last;
            break;
        }
        used += w;
        if (ch == ' ')
            last = p;
    }
    end = p;
    if (!wrap) {
        while (p < n && s[p] != '\n')
            p++;
        end = p;
    }
    if (wrap && p < n && s[p] != '\n') {
        while (end && s[end - 1] == ' ')
            end--;
        while (s[p] == ' ')
            p++;
    }
    if (out)
        add(out, s, end);
    if (s[p] == '\n')
        p++;
    return s + p;
}

/* A terminal border occupies a line of its own rather than overwriting text. */
/* Private styles.c terminal projection; keep shared headers unchanged. */
extern int terminal_border_mask(Book *b, int sh, int row, int col, int sides);
#define BORDER_TOP 1
#define BORDER_BOTTOM 2
#define BORDER_LEFT 4
#define BORDER_RIGHT 8

static int row_edges(View *v, int row)
{
    int j, c, flags = 0, slot = row & (GEOM_SLOTS - 1);
    if (geometry_active && edge_memo[slot].key == row + 1)
        return edge_memo[slot].value;
    for (j = 0; j < v->nhit; j++) {
        c = v->hitcols[j];
        flags |= terminal_border_mask(v->b, v->sh, row, c, BORDER_TOP | BORDER_BOTTOM);
        if (flags == 3)
            break;
    }
    if (geometry_active) {
        edge_memo[slot].key = row + 1;
        edge_memo[slot].value = flags;
    }
    return flags;
}

static int compute_content_height(View *v, int row)
{
    Row *r;
    Cell *c;
    size_t i;
    int h = row_height(v->b, v->sh, row), n, width, mr, mc, j;
    const char *p, *q;
    CellStyle st;
    if (row_fixed(v->b, v->sh, row))
        return h;
    book_cell(v->b, v->sh, row, 0, &r);
    if (!r)
        return h;
    for (i = 0; i < r->n && h < 100; i++) {
        c = &r->cells[i];
        if (!*c->text || cell_attr(v->b, c, T("formula")))
            continue;
        cell_span(v->b, v->sh, row, c->col, &mr, &mc);
        if (mr > 1)
            continue;
        width = grid_width(v, c->col);
        for (j = 1; j < mc && j < 256 && c->col + j < COLMAX; j++)
            width += grid_width(v, c->col + j) + 1;
        if (strlen(c->text) <= (size_t) width && !strchr(c->text, '\n'))
            continue;
        cell_style(v->b, v->sh, row, c->col, &st);
        if (!st.wrap && !strchr(c->text, '\n'))
            continue;
        p = c->text;
        n = 0;
        do {
            q = visual_line(p, width, st.wrap, NULL);
            n++;
            if (q == p)
                break;
            p = q;
        } while (*p && n < 100);
        if (n < 100 && p > c->text && p[-1] == '\n' && !*p)
            n++;
        if (n > h)
            h = n;
    }
    return h;
}

static int content_height(View *v, int row)
{
    int slot = row & (GEOM_SLOTS - 1), value;
    if (geometry_active && height_memo[slot].key == row + 1)
        return height_memo[slot].value;
    value = compute_content_height(v, row);
    if (geometry_active) {
        height_memo[slot].key = row + 1;
        height_memo[slot].value = value;
    }
    return value;
}

static int display_height(View *v, int row)
{
    int flags = row_edges(v, row);
    PROFILE_COUNT(PROF_HEIGHT);
    return content_height(v, row) + (flags&1 ? 1 : 0) + (flags&2 ? 1 : 0);
}

/* Find the left edge of a vertical merge using the same bounded span size
 * as the editor. Covered cells in other columns remain blank. */
static int vertical_anchor(View *v, int r, int c)
{
    int a, mr, mc;
    for (a = r - 1; a >= 0 && r - a < 256; a--) {
        if (cell_span(v->b, v->sh, a, c, &mr, &mc) && mr > r - a && mr <= 256)
            return a;
        if (!cell_covered(v->b, book_cell(v->b, v->sh, a, c, NULL)))
            break;
    }
    return r;
}

/* Follow automatic styles to the common named ancestor. */
static const char *named_ancestor(Book *b, const char *name, int *direct)
{
    XmlTree *tree;
    XmlNode *node;
    int depth;
    *direct = 0;
    for (depth = 0; name && *name && depth < 32; depth++) {
        node = lookup_cell_style(b, name, &tree);
        if (!node || node->parent == NO_NODE) break;
        if (!strcmp(tree->n[node->parent].name, O("styles"))) return name;
        *direct = 1;
        name = xml_attr(node, NS_STY "|parent-style-name");
    }
    return NULL;
}

/* Only the main loop may request a partial repaint, immediately after a
 * plain cursor key. Dialogs, edits, scrolling and explicit refresh use the
 * normal full redraw. Repaint whole affected rows because text can overflow
 * into neighbouring cells and selection can change that overflow. */
static int cursor_repaint, previous_row;

/* Cache complete physical lines of unselected rows. A selected row is
 * always rendered normally: selection can change text overflow and merges.
 * Cache entries own bytes only; they never retain XML or cell pointers.
 * The direct-mapped cache is limited to 256 * 4096 bytes of retained data. */
#define ROW_PAINT_SLOTS 256
#define ROW_PAINT_LIMIT 4096

typedef struct {
    int row, sub, valid;
    Buf bytes;
} RowPaint;
static RowPaint row_paint[ROW_PAINT_SLOTS];
static Buf row_scratch;
static unsigned long row_paint_generation;
static int row_paint_sheet = -1;

/* Numeric display strings are independent of viewport geometry. Keep a
 * small, fixed-size cache for horizontal scrolls and selected rows too. */
#define VALUE_PAINT_SLOTS 512
#define VALUE_PAINT_LIMIT 256
static struct {
    int valid, row, col, ok;
    double value;
    char text[VALUE_PAINT_LIMIT];
} value_paint[VALUE_PAINT_SLOTS];

static int value_display(View *v, int row, int col, double value, Buf *out,
    int enabled, int *hits)
{
    unsigned long key = (unsigned long)row * 65599u + (unsigned long)col;
    int i = (int)(key & (VALUE_PAINT_SLOTS - 1)), ok;
    if (!enabled)
        return number_display(v->b, v->sh, row, col, value, out);
    if (value_paint[i].valid && value_paint[i].row == row &&
        value_paint[i].col == col &&
        !memcmp(&value_paint[i].value, &value, sizeof value)) {
        if (value_paint[i].ok) str(out, value_paint[i].text);
        (*hits)++;
        return value_paint[i].ok;
    }
    ok = number_display(v->b, v->sh, row, col, value, out);
    if (out->n < VALUE_PAINT_LIMIT) {
        value_paint[i].valid = 1;
        value_paint[i].row = row;
        value_paint[i].col = col;
        value_paint[i].ok = ok;
        memcpy(&value_paint[i].value, &value, sizeof value);
        if (ok) memcpy(value_paint[i].text, out->s ? out->s : "", out->n + 1);
    }
    return ok;
}

static void value_paint_clear(void)
{
    int i;
    for (i = 0; i < VALUE_PAINT_SLOTS; i++) value_paint[i].valid = 0;
}

static void row_paint_clear(void)
{
    int i;
    for (i = 0; i < ROW_PAINT_SLOTS; i++)
        row_paint[i].valid = 0;
}

static RowPaint *row_paint_slot(int row, int sub)
{
    unsigned long key = (unsigned long)row * 31u + (unsigned long)sub;
    return &row_paint[key & (ROW_PAINT_SLOTS - 1)];
}

static void row_paint_finish(RowPaint *slot, int row, int sub)
{
    if (!slot) return;
    grid_output = NULL;
    if (row_scratch.n) fwrite(row_scratch.s, 1, row_scratch.n, stdout);
    if (row_scratch.cap <= ROW_PAINT_LIMIT) {
        Buf old = slot->bytes;
        slot->bytes = row_scratch;
        row_scratch = old;
        slot->row = row;
        slot->sub = sub;
        slot->valid = 1;
    } else {
        free(row_scratch.s);
        memset(&row_scratch, 0, sizeof row_scratch);
    }
}

static void redraw_active(View *v, int active)
{
    int i, j, nr, nc, r, c, w[MAX_VISIBLE], k, span, align, formula, sel, sub, h, total, vr, vc, offset, lines_n, msr, msc,
        edges, edge, bodyh, bodyline, ar, mh, mo, merged, zr;
    const char *part;
    Buf segment = {0};
    char addr[32], label[32];
    Buf text = {0};
    const char *type;
    Cell *cell, *next;
    CellStyle st, ns;
    double numeric;
    Buf formatted = {0};
    ProfileSample sample, phase;
    int partial = cursor_repaint && active == -1;
    int navigation = partial, row_cache, rows_reused = 0, rows_rendered = 0, value_hits = 0;
    int value_cache, keep_header, keep_columns;
    RowPaint *slot;
    int oldtop = v->top, oldleft = v->left, oldrows = v->rows, oldcols = v->cols;
    int oldfr = v->fr, oldfc = v->fc;
    const char *full = getenv("ODDSHEET_FULL_REDRAW");
    const char *nocache = getenv("ODDSHEET_NOCACHE");
    const char *norowcache = getenv("ODDSHEET_NOROWCACHE");
    cursor_repaint = 0;
    if ((full && *full && strcmp(full, "0")) || (nocache && *nocache && strcmp(nocache, "0")))
        partial = navigation = 0;
    row_cache = active == -1 && !v->selecting && !filtered(v) &&
        !(full && *full && strcmp(full, "0")) &&
        !(nocache && *nocache && strcmp(nocache, "0")) &&
        !(norowcache && *norowcache && strcmp(norowcache, "0"));
    value_cache = row_cache;
    if (!navigation || !row_cache || row_paint_generation != xml_tree_generation ||
        row_paint_sheet != v->sh) {
        row_paint_clear();
        value_paint_clear();
    }
    row_paint_generation = xml_tree_generation;
    row_paint_sheet = v->sh;
    geometry_active = !(nocache && *nocache && strcmp(nocache, "0"));
    profile_start(&sample);
    profile_start(&phase);
    dimensions(v);
    if (!partial || geometry_generation != xml_tree_generation ||
        oldrows != v->rows || oldcols != v->cols) {
        memset(width_memo, 0, sizeof width_memo);
        memset(height_memo, 0, sizeof height_memo);
        memset(edge_memo, 0, sizeof edge_memo);
        partial = 0;
    }
    geometry_generation = xml_tree_generation;
    /* Only ordinary navigation immediately after a complete valid view
     * may retain its static chrome. Any command, dialog, resize, refresh,
     * XML change or selected range repaints it normally. */
    keep_header = terminal_optimise && partial && oldrows >= 8 && oldcols >= 24 &&
        !v->selecting && !filtered(v);
    nr = visible_rows(v);
    /* Reserve room for at least one scrolling cell. Temporarily suppress a
     * frozen pane on a smaller terminal rather than trapping the cursor. */
    v->fr = v->fc = 0;
    total = 0;
    for (c = 0; c < v->freeze_c && c < MAX_VISIBLE - 1 && total < v->cols - 12; c++)
        total += grid_width(v, c) + 1;
    if (c == v->freeze_c && total < v->cols - 10)
        v->fc = c;
    if (v->left < v->fc)
        v->left = v->fc;
    if (v->col >= v->fc) {
        if (v->col < v->left)
            v->left = v->col;
        if (v->col - v->left >= MAX_VISIBLE - v->fc)
            v->left = v->col;
    }
    nc = widths(v, w);
    while (v->col >= v->fc && v->left < v->col && nc && (v->col >= v->left + nc - v->fc ||
            w[v->fc + v->col - v->left] < grid_width(v, v->col))) {
        v->left++;
        nc = widths(v, w);
    }
    if (oldleft != v->left || oldfc != v->fc) {
        memset(edge_memo, 0, sizeof edge_memo);
        row_paint_clear();
    }
    if (oldrows != v->rows || oldcols != v->cols)
        row_paint_clear();
    v->nhit = nc;
    for (j = 0; j < nc; j++)
        v->hitwidth[j] = w[j];
    total = 0;
    for (r = 0; r < v->freeze_r && total < nr - 1; r++)
        total += display_height(v, r);
    if (r == v->freeze_r && total < nr)
        v->fr = r;
    else
        total = 0;
    h = nr - total;
    if (v->top < v->fr)
        v->top = v->fr;
    if (filtered(v)) {
        int p = visible_row(v, v->row, 1);
        if (p >= ROWMAX)
            p = visible_row(v, v->row, -1);
        if (p >= 0 && p < ROWMAX)
            v->row = p;
        v->top = visible_row(v, v->top, 1);
        if (v->top > v->row)
            v->top = v->row;
        total = 0;
        for (r = v->row; r >= v->top; r = visible_row(v, r - 1, -1)) {
            int rh = display_height(v, r);
            if (r != v->row && total + rh > h) {
                v->top = visible_row(v, r + 1, 1);
                break;
            }
            total += rh;
        }
    } else if (v->row >= v->fr) {
        if (v->row < v->top)
            v->top = v->row;
        if (v->row >= v->top + h)
            v->top = v->row - h + 1;
        total = 0;
        for (r = v->row; r >= v->top; r--) {
            int rh = display_height(v, r);
            if (r != v->row && total + rh > h) {
                v->top = r + 1;
                break;
            }
            total += rh;
        }
    }
    keep_columns = keep_header && oldleft == v->left && oldfc == v->fc;
    if (oldtop != v->top || oldleft != v->left || oldrows != v->rows || oldcols != v->cols ||
        oldfr != v->fr || oldfc != v->fc || v->selecting || filtered(v))
        partial = 0;
    profile_end(&phase, "redraw_geometry");
    profile_start(&phase);
    free(v->tabs);
    v->tabs = xmalloc(v->cols*sizeof *v->tabs);
    for (j = 0; j < v->cols; j++)
        v->tabs[j] = -1;
    if (!keep_header) {
        printf("\033[?25l\033[H");
        line(1);
        colour(C_BAR);
        fputc(' ', stdout); colour(C_APP_NAME); fputs("Oddsheet 0.9pl16", stdout); colour(C_BAR);
        fmt(&text, "  %s%s", v->b->path ? v->b->path : "Untitled", v->b->dirty ? " *" : "");
        print_text(text.s, v->cols - 16, 1, 0);
        free(text.s);
        memset(&text, 0, sizeof text);
        printf("\033[0m");
    }
    if (v->rows < 8 || v->cols < 24) {
        line(2);
        fputs("Terminal too small", stdout);
        fflush(stdout);
        geometry_active = 0;
        profile_end(&sample, "redraw");
        return;
    }
    if (!keep_header) menubar(active, v->cols);
    line(3);
    cell_name(v->row, v->col, addr);
    cell_input(v->b, v->sh, v->row, v->col, &text);
    printf("%-8s ", addr);
    print_text(text.s ? text.s : "", v->cols - 9, 0, 0);
    free(text.s);
    memset(&text, 0, sizeof text);
    if (!keep_columns) {
        line(4);
        colour(C_BAR);
        printf("%7s ", "");
        for (j = 0; j < nc; j++) {
            cell_name(0, v->hitcols[j], label);
            label[strlen(label) - 1] = 0;
            print_text(label, w[j], 1, 0);
            putchar(j + 1 == v->fc ? '|' : ' ');
        }
        printf("\033[0m");
    }
    profile_end(&phase, "redraw_header");
    profile_start(&phase);
    for (i = 0, r = v->fr ? 0 : v->top; i < nr && r < ROWMAX; r = row_next(v, r)) {
        edges = row_edges(v, r);
        bodyh = content_height(v, r);
        h = bodyh + (edges&1 ? 1 : 0) + (edges&2 ? 1 : 0);
        if (partial && r != previous_row && r != v->row) {
            i += h;
            continue;
        }
        for (sub = 0; sub < h && i < nr; sub++, i++) {
            bodyline = sub - (edges&1 ? 1 : 0);
            edge = bodyline < 0 ? 1 : bodyline >= bodyh ? 2 : 0;
            line(i + 5);
            slot = row_cache && r != v->row ? row_paint_slot(r, sub) : NULL;
            if (slot && slot->valid && slot->row == r && slot->sub == sub) {
                fwrite(slot->bytes.s, 1, slot->bytes.n, stdout);
                rows_reused++;
                continue;
            }
            rows_rendered++;
            if (slot) {
                row_scratch.n = 0;
                if (row_scratch.s) row_scratch.s[0] = 0;
                grid_output = &row_scratch;
            }
            colour(C_BAR);
            if (!bodyline)
                grid_printf("%7d", r + 1);
            else
                grid_puts("       ");
            colour(C_NORMAL);
            if (nc && terminal_border_mask(v->b, v->sh, r, v->hitcols[0],
                    edge == 1 ? BORDER_TOP : edge == 2 ? BORDER_BOTTOM : BORDER_LEFT))
                art(edge == 1 ? 'l' : edge == 2 ? 'm' : 'x', 1);
            else
                grid_putc(' ');
            if (edge) {
                for (j = 0; j < nc; j++) {
                    c = v->hitcols[j];
                    if (terminal_border_mask(v->b, v->sh, r, c,
                            edge == 1 ? BORDER_TOP : BORDER_BOTTOM)) {
                        art('q', w[j]);
                        if (j + 1 < nc && terminal_border_mask(v->b, v->sh, r, v->hitcols[j + 1],
                                edge == 1 ? BORDER_TOP : BORDER_BOTTOM))
                            art((terminal_border_mask(v->b, v->sh, r, c, BORDER_RIGHT) || terminal_border_mask(v->b, v->sh, r,
                                        v->hitcols[j + 1], BORDER_LEFT)) ? (edge == 1 ? 'w' : 'v') : 'q', 1);
                        else
                            art(edge == 1 ? 'k' : 'j', 1);
                    } else {
                        print_text("", w[j], 1, 0);
                        if (j + 1 < nc && terminal_border_mask(v->b, v->sh, r, v->hitcols[j + 1],
                                edge == 1 ? BORDER_TOP : BORDER_BOTTOM))
                            art(edge == 1 ? 'l' : 'm', 1);
                        else
                            grid_putc(' ');
                    }
                }
                row_paint_finish(slot, r, sub);
                continue;
            }
            for (j = 0; j < nc; j++) {
                c = v->hitcols[j];
                cell = book_cell(v->b, v->sh, r, c, NULL);
                ar = r;
                if (cell_covered(v->b, cell))
                    ar = vertical_anchor(v, r, c);
                if (ar != r)
                    cell = book_cell(v->b, v->sh, ar, c, NULL);
                type = cell_attr(v->b, cell, O("value-type"));
                if (!cell_covered(v->b, cell) && cell) {
                    if (cell_attr(v->b, cell, T("formula")))
                        cell_display(v->b, v->sh, ar, c, &text);
                    else
                        str(&text, cell->text);
                }
                cell_style(v->b, v->sh, ar, c, &st);
                formula = cell_attr(v->b, cell, T("formula")) != NULL;
                sel = selected(v, r, c);
                if (!cell_covered(v->b, cell) && (formula || (type && (!strcmp(type, "float") || !strcmp(type,
                                    "currency") || !strcmp(type, "percentage") || !strcmp(type, "date") || !strcmp(type, "time")))) &&
                    formula_eval(v->b, v->sh, ar, c, &numeric, 0) == E_OK) {
                    if (value_display(v, ar, c, numeric, &formatted, value_cache, &value_hits)) {
                        free(text.s);
                        text = formatted;
                        memset(&formatted, 0, sizeof formatted);
                    }
                }
                align = st.align == 3 ? 2 : st.align == 2 ? 1 : st.align == 1 ? 0 : ((type && strcmp(type, "string") &&
                        !formula) || (formula && formula_eval(v->b, v->sh, ar, c, &numeric, 0) == E_OK));
                span = w[j];
                k = j;
                merged = cell_span(v->b, v->sh, ar, c, &msr, &msc);
                if (merged) {
                    while (k + 1 < nc && k + 1 != v->fc && v->hitcols[k + 1] == v->hitcols[k] + 1 &&
                        v->hitcols[k + 1] < c + msc && cell_covered(v->b, book_cell(v->b, v->sh, r, v->hitcols[k + 1],
                                NULL))) {
                        if (selected(v, r, v->hitcols[k + 1]))
                            sel = 1;
                        span += 1 + w[++k];
                    }
                }
                /* Overflow only plain, left-aligned strings into visually empty neighbours. */
                if (!merged && k == j && !align && !formula && !st.wrap && !sel && st.bg < 0 && text.s && *text.s &&
                    !strchr(text.s, '\n') && !bodyline && (!type || !strcmp(type, "string")) && cell_simple(v->b,
                        cell)) {
                    while (k + 1 < nc && k + 1 != v->fc && strlen(text.s) > (size_t) span) {
                        next = book_cell(v->b, v->sh, r, v->hitcols[k + 1], NULL);
                        if (selected(v, r, v->hitcols[k + 1]) || (next && (*next->text || cell_attr(v->b, next,
                                        T("formula")) || cell_attr(v->b, next, O("value-type")) || !cell_simple(v->b,
                                        next))))
                            break;
                        cell_style(v->b, v->sh, r, v->hitcols[k + 1], &ns);
                        if (ns.bg >= 0 || terminal_border_mask(v->b, v->sh, r, v->hitcols[k], BORDER_RIGHT) ||
                            terminal_border_mask(v->b, v->sh, r, v->hitcols[k + 1], BORDER_LEFT))
                            break;
                        span += 1 + w[++k];
                    }
                }
                part = text.s ? text.s : "";
                vr = bodyline;
                vc = span;
                mh = bodyh;
                mo = 0;
                if (merged && msr > 1 && msr <= 256 && ar + msr <= ROWMAX) {
                    mh = 0;
                    for (zr = ar; zr < ar + msr; zr++) {
                        int rh = content_height(v, zr);
                        mh += rh;
                        if (zr < r)
                            mo += rh;
                    }
                    vr += mo;
                }
                if (st.valign && mh > 1) {
                    const char *q = part;
                    lines_n = 1;
                    while (*q && lines_n < mh) {
                        const char *nextline = visual_line(q, vc, st.wrap, NULL);
                        if (nextline == q || !*nextline)
                            break;
                        lines_n++;
                        q = nextline;
                    }
                    offset = mh - lines_n;
                    if (st.valign == 1)
                        offset /= 2;
                    vr -= offset;
                }
                if (vr < 0)
                    part = "";
                else if (st.wrap || strchr(part, '\n')) {
                    int z;
                    for (z = 0; z < vr && *part; z++)
                        part = visual_line(part, vc, st.wrap, NULL);
                    if (z == vr)
                        visual_line(part, vc, st.wrap, &segment);
                    part = segment.s ? segment.s : "";
                } else if (vr)
                    part = "";
                if (vr || part != text.s || !paint_rich(v, ar, c, cell, part, span, align, &st, sel)) {
                    paint(&st, sel, formula);
                    print_text(part, span, 1, align);
                }
                if (segment.s) {
                    segment.n = 0;
                    segment.s[0] = 0;
                }
                colour(C_NORMAL);
                if (k + 1 == v->fc || terminal_border_mask(v->b, v->sh, r, c, BORDER_RIGHT) || (k + 1 < nc &&
                        terminal_border_mask(v->b, v->sh, r, v->hitcols[k + 1], BORDER_LEFT)))
                    art('x', 1);
                else
                    grid_putc(' ');
                j = k;
                if (text.s) {
                    text.n = 0;
                    text.s[0] = 0;
                }
            }
            row_paint_finish(slot, r, sub);
        }
    }
    if (!partial)
        for (; i < nr; i++)
            line(i + 5);
    profile_end(&phase, "redraw_grid");
    if (profile_log) fprintf(profile_log, "row_cache reused=%d rendered=%d value_hits=%d\n",
        rows_reused, rows_rendered, value_hits);
    profile_start(&phase);
    free(segment.s);
    free(text.s);
    memset(&text, 0, sizeof text);
    line(v->rows - 1);
    colour(C_BAR);
    fmt(&text, " Sheet %d/%lu: %s%s%s ", v->sh + 1, (unsigned long) v->b->n, v->b->s[v->sh].name, cell_editable(v->b,
            book_cell(v->b, v->sh, v->row, v->col, NULL)) ? "" : " [read-only cell]",
        v->selecting == 2 ? " [rows selected]" : v->selecting == 3 ? " [columns selected]" : v->selecting ? " [selecting]" : v->native_filter ? " [native filter]" : v->hidden ? " [filtered]" : v->cut_xml ? " [cut pending]" : "");
    k = print_text(text.s, v->cols, 0, 0);
    for (j = 0; j < k; j++)
        v->tabs[j] = v->sh;
    free(text.s);
    memset(&text, 0, sizeof text);
    for (i = 0; i < (int) v->b->n && k < v->cols - 4; i++) {
        if (i == v->sh)
            continue;
        colour(C_NORMAL);
        fmt(&text, " [%s]", v->b->s[i].name);
        span = print_text(text.s, v->cols - k, 0, 0);
        for (j = k; j < k + span; j++)
            v->tabs[j] = i;
        k += span;
        free(text.s);
        memset(&text, 0, sizeof text);
    }
    printf("\033[0m");
    line(v->rows);
    {
        int direct;
        const char *named = named_ancestor(v->b, cell_style_name(v->b, v->sh, v->row, v->col), &direct);
        const char *notice = suite_status_text(&v->status, v->msg);
        if (*notice) colour(C_BAR);
        fmt(&text, "%s%sStyle: %s%s", notice, *notice ? " | " : "",
            named ? named : "(default)", direct ? " + direct" : "");
        print_text(text.s, v->cols, 0, 0);
        free(text.s);
    }
    profile_end(&phase, "redraw_footer");
    profile_start(&phase);
    fflush(stdout);
    profile_end(&phase, "redraw_flush");
    geometry_active = 0;
    profile_end(&sample, partial ? "redraw_cursor" : "redraw");
}

static void redraw(View *v)
{
    redraw_active(v, -1);
}

static size_t snap_bytes(const Snap *s)
{
    return s->n + s->ns;
}

static size_t book_bytes(const Book *b)
{
    return b->tree.len[0] + b->styles.len[0];
}

static void snap_free(Snap *s)
{
    free(s->xml);
    free(s->styles);
    memset(s, 0, sizeof *s);
}

static void hist_clear(Hist *h)
{
    int i;
    for (i = 0; i < h->n; i++)
        snap_free(&h->s[i]);
    memset(h, 0, sizeof *h);
}

static void snap_make(Snap *s, View *v)
{
    memset(s, 0, sizeof *s);
    s->n = v->b->tree.len[0];
    s->xml = xn(v->b->tree.raw[0], s->n);
    s->ns = v->b->styles.len[0];
    if (v->b->styles.raw[0])
        s->styles = xn(v->b->styles.raw[0], s->ns);
    s->sh = v->sh;
    s->row = v->row;
    s->col = v->col;
}

static void hist_commit(Hist *h, Snap *s)
{
    size_t n = snap_bytes(s);
    if (n > HISTORY_BYTES) {
        hist_clear(h);
        snap_free(s);
        return;
    }
    while (h->n && (h->n >= HISTORY || h->bytes + n > HISTORY_BYTES)) {
        h->bytes -= snap_bytes(&h->s[0]);
        snap_free(&h->s[0]);
        memmove(h->s, h->s + 1, (--h->n)*sizeof *h->s);
    }
    h->s[h->n++] = *s;
    h->bytes += n;
    memset(s, 0, sizeof *s);
}

static void hist_push(Hist *h, View *v)
{
    Snap s;
    if (book_bytes(v->b) > HISTORY_BYTES) {
        hist_clear(h);
        return;
    }
    snap_make(&s, v);
    hist_commit(h, &s);
}

static void hist_drop(Hist *h)
{
    if (h->n) {
        h->n--;
        h->bytes -= snap_bytes(&h->s[h->n]);
        snap_free(&h->s[h->n]);
    }
}

static void clip_free(View *v);
static int history(View *v, Hist *from, Hist *to)
{
    Snap *s, previous;
    XmlTree style = {0};
    int changed;
    if (!from->n)
        return 0;
    s = &from->s[from->n - 1];
    changed = s->ns != v->b->styles.len[0] || (s->ns && memcmp(s->styles, v->b->styles.raw[0], s->ns));
    if (changed && (!s->styles || !tree_parse(&style, 0, "styles.xml", s->styles, s->ns) || style.limited)) {
        tree_free(&style);
        return 0;
    }
    snap_make(&previous, v);
    if (!book_parse(v->b, s->xml, s->n)) {
        snap_free(&previous);
        tree_free(&style);
        return 0;
    }
    if (changed) {
        tree_free(&v->b->styles);
        v->b->styles = style;
        v->b->styles_dirty = 1;
    }
    hist_commit(to, &previous);
    clear_filter(v);
    free(v->places);
    v->places = NULL;
    v->nplaces = 0;
    v->selecting = v->dragging = v->freeze_r = v->freeze_c = 0;
    v->sh = s->sh;
    v->native_filter = book_native_status(v->b, v->sh);
    v->row = s->row;
    v->col = s->col;
    v->b->dirty = 1;
    hist_drop(from);
    if (v->clip_styles)
        clip_free(v);
    return 1;
}

static size_t prevchar(const char *s, size_t p)
{
    if (p) {
        p--;
        while (p && ((unsigned char) s[p]&0xc0) == 0x80)
            p--;
    }
    return p;
}

static size_t nextchar(const char *s, size_t p, size_t n)
{
    if (p < n) {
        p++;
        while (p < n && ((unsigned char) s[p]&0xc0) == 0x80)
            p++;
    }
    return p;
}

static int input_width(const char *s, size_t n)
{
    size_t i = 0;
    int w = 0, k;
    uint32_t ch;
    while (i < n) {
        ch = utfget(s, n, &i);
        k = wcwidth((wchar_t) ch);
        w += ch < 32 || ch == 127 ? 1 : k > 0 ? k : 0;
    }
    return w;
}

static int function_browser(View *v, char *out, size_t cap);

static int prompt_mode(View *v, const char *label, char *buf, size_t cap, int multiline)
{
    size_t n = strlen(buf), p = n, start, z, lab = strlen(label);
    int k, used, width, x, y, w, i, fieldrow, fieldcol, modal, fresh = 1, oldrows = 0, oldcols = 0;
    for (; ;) {
        dimensions(v);
        if (v->rows != oldrows || v->cols != oldcols)
            fresh = 1;
        oldrows = v->rows;
        oldcols = v->cols;
        modal = !multiline && v->rows >= 9 && v->cols >= 28;
        if (modal) {
            w = v->cols - 4;
            if (w > 92)
                w = 92;
            x = (v->cols - w) / 2 + 1;
            y = (v->rows - 7) / 2 + 1;
            width = w - 4;
            fieldrow = y + 3;
            fieldcol = x + 2;
            if (fresh) {
                size_t split = lab;
                char *part;
                redraw(v);
                rule(x, y, w, 'l', 'k');
                printf("\033[%d;%dH", y, x + 2);
                colour(C_MENU);
                fputs(" Input ", stdout);
                for (i = 1; i <= 5; i++) {
                    printf("\033[%d;%dH", y + i, x);
                    colour(C_MENU);
                    art('x', 1);
                    print_text("", w - 2, 1, 0);
                    art('x', 1);
                }
                if (split > (size_t) width) {
                    split = (size_t) width;
                    while (split && label[split] != ' ')
                        split--;
                    if (!split)
                        split = (size_t) width;
                }
                part = xn(label, split);
                printf("\033[%d;%dH", y + 1, x + 2);
                print_text(part, width, 0, 0);
                free(part);
                if (split < lab) {
                    printf("\033[%d;%dH", y + 2, x + 2);
                    print_text(label + split + (label[split] == ' '), width, 0, 0);
                }
                printf("\033[%d;%dH", y + 5, x + 2);
                print_text("Enter OK   Esc Cancel   Ctrl-U Clear", width, 0, 0);
                rule(x, y + 6, w, 'm', 'j');
                fresh = 0;
            }
            printf("\033[%d;%dH", fieldrow, fieldcol);
            colour(C_MENU_SEL);
        } else {
            width = v->cols > (int) lab + 2 ? v->cols - (int) lab - 2 : 1;
            fieldrow = v->rows;
            fieldcol = (int) lab + 1;
            if (fieldcol > v->cols)
                fieldcol = v->cols;
            line(v->rows);
            colour(C_MENU);
            print_text(label, v->cols > 1 ? v->cols - 1 : 1, 0, 0);
        }
        start = 0;
        used = input_width(buf, p);
        while (start < p && used >= width) {
            z = nextchar(buf, start, p);
            used -= input_width(buf + start, z - start);
            start = z;
        }
        if (multiline) {
            size_t q;
            char *shown = xs(buf + start);
            for (q = 0; shown[q]; q++)
                if (shown[q] == '\n')
                    shown[q] = '|';
            print_text(shown, width, 1, 0);
            free(shown);
        } else
            print_text(buf + start, width, 1, 0);
        printf("\033[0m");
        if (used >= width)
            used = width - 1;
        printf("\033[%d;%dH\033[?25h", fieldrow, fieldcol + used);
        fflush(stdout);
        k = key();
        if (k == K_EOF || k == K_ESC || k == CTRL('g')) {
            printf("\033[?25l");
            return 0;
        }
        if (k == '\r' || k == '\n') {
            printf("\033[?25l");
            return 1;
        }
        if (multiline && k == K_F1) {
            char fn[80];
            size_t len;
            if (function_browser(v, fn, sizeof fn)) {
                len = strlen(fn);
                if (n + len + (!n) < cap) {
                    if (!n) { buf[0] = '='; buf[1] = 0; n = p = 1; }
                    memmove(buf + p + len, buf + p, n - p + 1);
                    memcpy(buf + p, fn, len);
                    n += len; p += len - 1;
                }
            }
            redraw(v); fresh = 1;
        } else if (k == K_LEFT)
            p = prevchar(buf, p);
        else if (k == K_RIGHT)
            p = nextchar(buf, p, n);
        else if (k == K_HOME || k == CTRL('a'))
            p = 0;
        else if (k == K_END || k == CTRL('e'))
            p = n;
        else if (k == 127 || k == 8) {
            z = prevchar(buf, p);
            memmove(buf + z, buf + p, n - p + 1);
            n -= p - z;
            p = z;
        } else if (k == K_DEL) {
            z = nextchar(buf, p, n);
            memmove(buf + p, buf + z, n - z + 1);
            n -= z - p;
        } else if (k == CTRL('u')) {
            n = p = 0;
            buf[0] = 0;
        } else if (multiline && k == CTRL('o') && n + 1 < cap) {
            memmove(buf + p + 1, buf + p, n - p + 1);
            buf[p++] = '\n';
            n++;
        } else if (k >= 32 && k <= 255 && n + 1 < cap) {
            memmove(buf + p + 1, buf + p, n - p + 1);
            buf[p++] = (char) k;
            n++;
        }
    }
}

static int prompt(View *v, const char *label, char *buf, size_t cap)
{
    return prompt_mode(v, label, buf, cap, 0);
}

/* File chooser: list and filename field, using the same bounded directory
 * enumerator as Oddtext. Walk highlights without repainting the workbook. */
static void picker_row(View *v, FileList *list, size_t i, int y, int selected)
{
    char size[32];
    int width = v->cols - 14;
    printf("\033[%d;1H", y);
    colour(selected ? C_MENU_SEL : C_NORMAL);
    if (i >= list->n) {
        print_text("", v->cols, 1, 0);
        return;
    }
    putchar(' ');
    print_text(list->v[i].name, width > 1 ? width : 1, 1, 0);
    if (list->v[i].dir)
        strcpy(size, "<DIR>");
    else
        snprintf(size, sizeof size, "%lu", (unsigned long) list->v[i].size);
    print_text(size, 12, 1, 1);
    putchar(' ');
}

static int file_picker(View *v, const char *title, char *out, size_t cap, int mode, int save)
{
    FileList list = {0};
    char cwd[4096], name[EDIT_MAX], warning[256] = "", *dir, *path, *next;
    size_t sel = 0, top = 0, oldsel = 0, pos, n, start, z;
    int k, h, focus = 1, all = 0, hidden = 0, redrawall = 1, oldrows = 0, oldcols = 0, oldfocus = -1, ok = 0, j, used,
        width;
    struct stat st;
    snprintf(name, sizeof name, "%s", out);
    n = pos = strlen(name);
    dir = v->b->path ? filelist_dirname(v->b->path) : xs(getcwd(cwd, sizeof cwd) ? cwd : ".");
    if (!filelist_load(&list, dir, mode, hidden, warning, sizeof warning)) {
        free(dir);
        dir = xs(getcwd(cwd, sizeof cwd) ? cwd : ".");
        filelist_load(&list, dir, mode, hidden, warning, sizeof warning);
    }
    for (; ;) {
        dimensions(v);
        if (v->rows < 8 || v->cols < 28) {
            free(dir);
            filelist_free(&list);
            return prompt(v, title, out, cap);
        }
        h = v->rows - 5;
        if (sel >= list.n)
            sel = list.n ? list.n - 1 : 0;
        if (sel < top) {
            top = sel;
            redrawall = 1;
        }
        if (sel >= top + (size_t) h) {
            top = sel - h + 1;
            redrawall = 1;
        }
        if (oldrows != v->rows || oldcols != v->cols)
            redrawall = 1;
        if (redrawall) {
            colour(C_NORMAL);
            printf("\033[2J\033[H");
            colour(C_BAR);
            print_text(title, v->cols, 1, 0);
            line(2);
            colour(C_ACCENT);
            print_text(dir, v->cols, 1, 0);
            for (j = 0; j < h; j++)
                picker_row(v, &list, top + j, j + 3, !focus && top + j == sel);
            line(v->rows - 2);
            colour(C_BAR);
            print_text("Tab list/name  Alt-A all  Alt-H hidden  Ctrl-L refresh", v->cols, 1, 0);
            line(v->rows);
            colour(C_BAR);
            print_text(*warning ? warning : list.truncated ? "Directory listing truncated" : "Enter select / open directory   Esc Cancel", v->cols, 1, 0);
        } else if (oldsel != sel || oldfocus != focus) {
            if (oldsel >= top && oldsel < top + (size_t) h)
                picker_row(v, &list, oldsel, 3 + (int)(oldsel - top), 0);
            picker_row(v, &list, sel, 3 + (int)(sel - top), !focus);
        }
        oldsel = sel;
        oldfocus = focus;
        oldrows = v->rows;
        oldcols = v->cols;
        redrawall = 0;
        line(v->rows - 1);
        colour(C_MENU);
        fputs("Filename: ", stdout);
        colour(focus ? C_MENU_SEL : C_MENU);
        width = v->cols - 10;
        start = 0;
        used = input_width(name, pos);
        while (start < pos && used >= width) {
            z = nextchar(name, start, pos);
            used -= input_width(name + start, z - start);
            start = z;
        }
        print_text(name + start, width, 1, 0);
        printf("\033[0m");
        if (focus)
            printf("\033[%d;%dH\033[?25h", v->rows - 1, 11 + used);
        else
            printf("\033[?25l");
        fflush(stdout);
        k = key();
        if (k == K_EOF || k == K_ESC || k == CTRL('g'))
            break;
        if (k == K_RESIZE) {
            redrawall = 1;
            continue;
        }
        if (k == 9 || k == K_BTAB) {
            focus = !focus;
            continue;
        }
        if (k == ALT('a') || k == ALT('h') || k == CTRL('l')) {
            if (k == ALT('a'))
                all = !all;
            if (k == ALT('h'))
                hidden = !hidden;
            warning[0] = 0;
            filelist_load(&list, dir, all ? 1 : mode, hidden, warning, sizeof warning);
            sel = top = 0;
            redrawall = 1;
            continue;
        }
        if (k == K_UP || k == K_DOWN || k == K_PGUP || k == K_PGDN || (!focus && (k == K_HOME || k == K_END))) {
            focus = 0;
            if (k == K_UP && sel)
                sel--;
            else if (k == K_DOWN && sel + 1 < list.n)
                sel++;
            else if (k == K_PGUP)
                sel = sel > (size_t) h ? sel - h : 0;
            else if (k == K_PGDN)
                sel += h;
            else if (k == K_HOME)
                sel = 0;
            else if (k == K_END)
                sel = list.n ? list.n - 1 : 0;
            continue;
        }
        if (k == K_MOUSE && (mb&64) && !mrelease) {
            focus = 0;
            if (mb&1)
                sel += 3;
            else
                sel = sel > 3 ? sel - 3 : 0;
            continue;
        }
        if (k == K_MOUSE && !mrelease && !(mb&96)) {
            if (my >= 3 && my < 3 + h && top + (size_t)(my - 3) < list.n) {
                sel = top + my - 3;
                focus = 0;
            } else if (my == v->rows - 1)
                focus = 1;
            continue;
        }
        if (k == 13 || k == 10) {
            if (focus && *name)
                path = filelist_resolve(dir, name);
            else if (!focus && sel < list.n)
                path = filelist_join(dir, list.v[sel].name);
            else
                continue;
            if (!path)
                continue;
            if (!stat(path, &st) && S_ISDIR(st.st_mode)) {
                next = realpath(path, cwd) ? xs(cwd) : NULL;
                free(path);
                if (next && filelist_load(&list, next, all ? 1 : mode, hidden, warning, sizeof warning)) {
                    free(dir);
                    dir = next;
                    sel = top = 0;
                    name[0] = 0;
                    n = pos = 0;
                    focus = 0;
                    warning[0] = 0;
                } else
                    free(next);
                redrawall = 1;
                continue;
            }
            if (!save && (stat(path, &st) < 0 || !S_ISREG(st.st_mode))) {
                snprintf(warning, sizeof warning, "Not an existing regular file");
                free(path);
                redrawall = 1;
                continue;
            }
            if (save && lstat(path, &st) == 0) {
                snprintf(warning, sizeof warning, "Destination already exists; choose a new filename");
                free(path);
                redrawall = 1;
                continue;
            }
            if (strlen(path) >= cap) {
                strcpy(warning, "Path too long");
                free(path);
                redrawall = 1;
                continue;
            }
            strcpy(out, path);
            free(path);
            ok = 1;
            break;
        }
        if (!focus && k == K_RIGHT && sel < list.n) {
            snprintf(name, sizeof name, "%s", list.v[sel].name);
            n = pos = strlen(name);
            focus = 1;
            continue;
        }
        if (!focus && k >= 32 && k <= 255 && k != 127) {
            focus = 1;
            n = pos = 0;
            name[0] = 0;
        }
        if (!focus)
            continue;
        if (k == K_LEFT)
            pos = prevchar(name, pos);
        else if (k == K_RIGHT)
            pos = nextchar(name, pos, n);
        else if (k == K_HOME || k == CTRL('a'))
            pos = 0;
        else if (k == K_END || k == CTRL('e'))
            pos = n;
        else if (k == CTRL('u')) {
            name[0] = 0;
            n = pos = 0;
        } else if (k == 127 || k == 8) {
            z = prevchar(name, pos);
            memmove(name + z, name + pos, n - pos + 1);
            n -= pos - z;
            pos = z;
        } else if (k == K_DEL) {
            z = nextchar(name, pos, n);
            memmove(name + pos, name + z, n - z + 1);
            n -= z - pos;
        } else if (k >= 32 && k <= 255 && n + 1 < sizeof name) {
            memmove(name + pos + 1, name + pos, n - pos + 1);
            name[pos++] = (char) k;
            n++;
        }
    }
    printf("\033[?25l");
    free(dir);
    filelist_free(&list);
    return ok;
}

static void rich_edit(View *v)
{
    int n = book_rich_run(v->b, v->sh, v->row, v->col, 0, NULL, NULL), at = 1, top = 1, k, h, j, oldrows = 0,
        oldcols = 0;
    char buf[EDIT_MAX], label[128], no[40];
    Buf text = {0}, style = {0};
    Snap snap;
    if (!n) {
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
        return;
    }
    if (book_bytes(v->b) > HISTORY_BYTES) {
        strcpy(v->msg, "Workbook too large for undoable rich edit");
        return;
    }
    for (; ;) {
        dimensions(v);
        h = v->rows - 5;
        if (h < 1)
            return;
        if (oldrows != v->rows || oldcols != v->cols) {
            redraw(v);
            oldrows = v->rows;
            oldcols = v->cols;
        }
        if (at < top)
            top = at;
        if (at >= top + h)
            top = at - h + 1;
        line(3);
        colour(C_MENU);
        print_text(" Rich text runs (Enter edit, Esc cancel)", v->cols, 1, 0);
        for (j = 0; j < h; j++) {
            line(j + 4);
            if (top + j > n)
                continue;
            colour(top + j == at ? C_MENU_SEL : C_MENU);
            book_rich_run(v->b, v->sh, v->row, v->col, top + j, &text, &style);
            snprintf(no, sizeof no, "%d [%s]", top + j, style.s ? style.s : "plain");
            print_text(no, v->cols > 22 ? 22 : v->cols, 1, 0);
            if (v->cols > 22)
                print_text(text.s ? text.s : "", v->cols - 22, 1, 0);
            free(text.s);
            free(style.s);
            memset(&text, 0, sizeof text);
            memset(&style, 0, sizeof style);
        }
        fflush(stdout);
        k = key();
        if (k == K_UP && at > 1)
            at--;
        else if (k == K_DOWN && at < n)
            at++;
        else if (k == K_PGUP)
            at = at > h ? at - h : 1;
        else if (k == K_PGDN)
            at = at + h <= n ? at + h : n;
        else if (k == K_ESC || k == K_EOF)
            return;
        else if (k == '\r' || k == '\n')
            break;
    }
    book_rich_run(v->b, v->sh, v->row, v->col, at, &text, &style);
    if (text.n >= sizeof buf) {
        strcpy(v->msg, "Run too long for interactive editor");
        goto done;
    }
    snprintf(buf, sizeof buf, "%s", text.s ? text.s : "");
    snprintf(label, sizeof label, "Edit run %d [%s]: ", at, style.s ? style.s : "plain");
    redraw(v);
    if (!prompt_mode(v, label, buf, sizeof buf, 1))
        goto done;
    snap_make(&snap, v);
    if (book_rich_set(v->b, v->sh, v->row, v->col, at, buf)) {
        hist_commit(&v->undo, &snap);
        hist_clear(&v->redo);
        strcpy(v->msg, "Rich text run updated");
    } else {
        snap_free(&snap);
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
    }
done:
    free(text.s);
    free(style.s);
}

static void edit(View *v, int initial)
{
    char buf[EDIT_MAX], label[64], addr[32];
    Buf text = {0};
    int oldn;
    if (initial == 0 && !cell_editable(v->b, book_cell(v->b, v->sh, v->row, v->col, NULL))) {
        rich_edit(v);
        return;
    }
    buf[0] = 0;
    cell_name(v->row, v->col, addr);
    sprintf(label, "%s: ", addr);
    if (initial == 0) {
        cell_input(v->b, v->sh, v->row, v->col, &text);
        if (text.n >= sizeof buf) {
            strcpy(v->msg, "Cell too long for interactive editor");
            free(text.s);
            return;
        }
        if (text.s)
            strcpy(buf, text.s);
    } else if (initial > 0) {
        buf[0] = (char) initial;
        buf[1] = 0;
    }
    free(text.s);
    if (initial != -1 && !prompt_mode(v, label, buf, sizeof buf, 1))
        return;
    oldn = v->undo.n;
    hist_push(&v->undo, v);
    if (cell_edit(v->b, v->sh, v->row, v->col, buf)) {
        hist_clear(&v->redo);
        strcpy(v->msg, "Cell updated");
    } else {
        if (v->undo.n && v->undo.n >= oldn)
            hist_drop(&v->undo);
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
    }
}

static void clip_free(View *v)
{
    int i;
    free(v->cut_xml);
    v->cut_xml = NULL;
    for (i = 0; i < v->clip_rows*v->clip_cols; i++) {
        free(v->clip[i]);
        if (v->clip_styles)
            free(v->clip_styles[i]);
    }
    free(v->clip);
    free(v->clip_styles);
    v->clip = NULL;
    v->clip_styles = NULL;
    v->clip_rows = v->clip_cols = 0;
    v->clip_id[0] = 0;
}

static int copy_values(View *v, int formulas)
{
    int r0 = v->row, c0 = v->col, r1 = r0, c1 = c0, r, c, n = 0, i;
    char **clip, **styles = NULL;
    Cell *cell;
    const char *type, *val, *result_text;
    double result;
    Buf out = {0};
    bounds(v, &r0, &c0, &r1, &c1);
    if (filtered(v) && r0 != r1) {
        strcpy(v->msg, "Clear filter before copying a multi-row range");
        return 0;
    }
    if ((double)(r1 - r0 + 1)*(c1 - c0 + 1) > 256) {
        strcpy(v->msg, "Clipboard limited to 256 cells");
        return 0;
    }
    clip = xmalloc((r1 - r0 + 1)*(c1 - c0 + 1)*sizeof *clip);
    if (formulas == 2)
        styles = xmalloc((r1 - r0 + 1)*(c1 - c0 + 1)*sizeof *styles);
    for (r = r0; r <= r1; r++)
        for (c = c0; c <= c1; c++) {
            cell = book_cell(v->b, v->sh, r, c, NULL);
            type = cell_attr(v->b, cell, O("value-type"));
            if (styles && !cell_simple(v->b, cell))
                goto fail;
            if (formulas && cell_attr(v->b, cell, T("formula"))) {
                val = cell_attr(v->b, cell, T("formula"));
                /* Only relocate formulas in the supported numeric subset. */
                if (formula_result(v->b, v->sh, r, c, &result, NULL, 0) != E_OK || !formula_shift(val, 0, 0, 0,
                        &out))
                    goto fail;
                free(out.s);
                memset(&out, 0, sizeof out);
                str(&out, val);
            } else if (cell_attr(v->b, cell, T("formula"))) {
                if (formula_result(v->b, v->sh, r, c, &result, &result_text, 0))
                    goto fail;
                if (result_text) {
                    str(&out, "'");
                    str(&out, result_text);
                } else
                    fmt(&out, "%.15g", result);
            } else if (type && !strcmp(type, "date")) {
                val = cell_attr(v->b, cell, O("date-value"));
                if (!val || !date_value(v->b, val, &result))
                    goto fail;
                str(&out, val);
            } else if (type && (!strcmp(type, "float") || !strcmp(type, "currency") || !strcmp(type,
                        "percentage"))) {
                val = cell_attr(v->b, cell, O("value"));
                if (!val)
                    goto fail;
                str(&out, val);
            } else if (type && strcmp(type, "string"))
                goto fail;
            else if (cell && *cell->text) {
                str(&out, "'");
                str(&out, cell->text);
            }
            if (styles) {
                val = cell_style_name(v->b, v->sh, r, c);
                styles[n] = xs(val ? val : "");
            }
            clip[n++] = xs(out.s ? out.s : "");
            free(out.s);
            memset(&out, 0, sizeof out);
        }
    clip_free(v);
    v->clip = clip;
    v->clip_styles = styles;
    v->clip_rows = r1 - r0 + 1;
    v->clip_cols = c1 - c0 + 1;
    v->clip_sh = v->sh;
    v->clip_r = r0;
    v->clip_c = c0;
    v->clip_formulas = formulas;
    v->selecting = 0;
    sprintf(v->msg, "Copied %d x %d %s", v->clip_rows, v->clip_cols,
        styles ? "formatted cells" : formulas ? "cells (with formulas)" : "values (not formulas or formatting)");
    return 1;
fail:
    free(out.s);
    for (i = 0; i < n; i++) {
        free(clip[i]);
        if (styles)
            free(styles[i]);
    }
    free(clip);
    free(styles);
    strcpy(v->msg, "Cannot copy unsupported typed value, rich text or formula error");
    return 0;
}

static void paste_values(View *v)
{
    int r, c, dirty = v->b->dirty, ok;
    size_t len = v->b->tree.len[0];
    char *original;
    const char *input;
    Buf shifted = {0}, spec = {0};
    if (!v->clip) {
        strcpy(v->msg, "Clipboard empty");
        return;
    }
    if (filtered(v) && v->clip_rows > 1) {
        strcpy(v->msg, "Clear filter before pasting multiple rows");
        return;
    }
    if (v->row > ROWMAX - v->clip_rows || v->col > COLMAX - v->clip_cols) {
        strcpy(v->msg, "Paste outside sheet");
        return;
    }
    original = xn(v->b->tree.raw[0], len);
    for (r = 0; r < v->clip_rows; r++)
        for (c = 0; c < v->clip_cols; c++) {
            input = v->clip[r*v->clip_cols + c];
            if (v->clip_formulas && (!strncmp(input, "of:=", 4) || !strncmp(input, "osof:=", 6))) {
                if (!formula_shift(input, v->row - v->clip_r, v->col - v->clip_c, v->sh - v->clip_sh,
                        &shifted)) {
                    err("Formula reference outside sheet or unsupported reference");
                    ok = 0;
                } else
                    ok = cell_edit(v->b, v->sh, v->row + r, v->col + c, shifted.s);
                free(shifted.s);
                memset(&shifted, 0, sizeof shifted);
            } else
                ok = cell_edit(v->b, v->sh, v->row + r, v->col + c, input);
            if (ok && v->clip_styles) {
                str(&spec, "style=");
                str(&spec, v->clip_styles[r*v->clip_cols + c]);
                ok = cell_format_range(v->b, v->sh, v->row + r, v->col + c, v->row + r, v->col + c, spec.s);
                free(spec.s);
                memset(&spec, 0, sizeof spec);
            }
            if (!ok) {
                snprintf(v->msg, sizeof v->msg, "Paste cancelled: %.450s", error_msg);
                book_parse(v->b, original, len);
                v->b->dirty = dirty;
                free(original);
                return;
            }
        }
    /* Styles are unchanged by paste; take their snapshot now. */
    if (len + v->b->styles.len[0] <= HISTORY_BYTES) {
        Snap snap;
        memset(&snap, 0, sizeof snap);
        snap.xml = original;
        snap.n = len;
        snap.ns = v->b->styles.len[0];
        if (v->b->styles.raw[0])
            snap.styles = xn(v->b->styles.raw[0], snap.ns);
        snap.sh = v->sh;
        snap.row = v->row;
        snap.col = v->col;
        hist_commit(&v->undo, &snap);
    } else {
        hist_clear(&v->undo);
        free(original);
    }
    hist_clear(&v->redo);
    v->selecting = 0;
    strcpy(v->msg, v->clip_styles ? "Formatted cells pasted" : v->clip_formulas ? "Cells pasted" : "Values pasted");
}

static void shared_field(Buf *out, const char *s)
{
    fmt(out, "%lu\n", (unsigned long) strlen(s));
    str(out, s);
}

static char *shared_get_field(char **p, size_t *left)
{
    char *end, *value;
    long len;
    if (!*left || !isdigit((unsigned char)**p))
        return NULL;
    errno = 0;
    len = strtol(*p, &end, 10);
    if (errno || len < 0 || (size_t)(end - *p) >= *left || *end != '\n')
        return NULL;
    *left -= end - *p + 1;
    *p = end + 1;
    if ((size_t) len > *left || memchr(*p, 0, (size_t) len))
        return NULL;
    value = xn(*p, (size_t) len);
    *p += len;
    *left -= len;
    return value;
}

static int shared_formula(const char *s)
{
    return !strncmp(s, "of:=", 4) || !strncmp(s, "osof:=", 6);
}

/* Quote TSV fields when a cell includes a literal tab, newline or quote. */
static void tsv_field(Buf *out, const char *s)
{
    int quote = strpbrk(s, "\t\r\n\"") != NULL;
    if (quote) str(out, "\"");
    for (; *s; s++) {
        if (quote && *s == '"') str(out, "\"");
        add(out, s, 1);
    }
    if (quote) str(out, "\"");
}

static int copy_shared(View *v, int mode)
{
    Buf out = {0}, style = {0}, text = {0}, cell = {0};
    int i, ok, portable = 1, selected = v->selecting;
    char id[64];
    if (!copy_values(v, mode))
        return 0;
    for (i = 0; i < v->clip_rows*v->clip_cols; i++) {
        if (i) str(&text, i % v->clip_cols ? "\t" : "\n");
        cell_display(v->b, v->clip_sh, v->clip_r + i / v->clip_cols,
            v->clip_c + i % v->clip_cols, &cell);
        tsv_field(&text, cell.s ? cell.s : "");
        free(cell.s);
        memset(&cell, 0, sizeof cell);
    }
    if (mode)
        fmt(&out, "ODDSHEET2 %d %d %d %d %d\n", v->clip_rows, v->clip_cols, v->clip_r, v->clip_c, mode);
    else
        fmt(&out, "ODDSHEET1 %d %d\n", v->clip_rows, v->clip_cols);
    for (i = 0; i < v->clip_rows*v->clip_cols; i++) {
        if (mode && shared_formula(v->clip[i]) && !formula_shared(v->b, v->clip[i], v->sh)) {
            portable = 0;
            break;
        }
        shared_field(&out, v->clip[i]);
        if (mode == 2) {
            if (!clip_style_export(v->b, v->sh, v->clip_r + i / v->clip_cols, v->clip_c + i % v->clip_cols, &style)) {
                portable = 0;
                break;
            }
            shared_field(&out, style.s);
            free(style.s);
            memset(&style, 0, sizeof style);
        }
        if (out.n > OFFCLIP_LIMIT) { portable = 0; break; }
    }
    if (!portable) { free(out.s); memset(&out, 0, sizeof out); }
    ok = officeclip_put(portable ? OFFCLIP_ODS : OFFCLIP_TEXT, &text, &out, id);
    if (ok) {
        strcpy(v->clip_id, id);
        if (!portable)
            strcpy(v->msg, "Copied cells (external paste uses text)");
    } else {
        v->selecting = selected;
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
    }
    free(out.s); free(style.s); free(text.s);
    return ok;
}

/* For the new clipboard, generated style definitions and pasted cells belong
 * to one transaction. A failed relocation or style import rolls back all. */
static void paste_portable(View *v, int nr, int nc, int sr, int sc, int mode, char **values, char **styles)
{
    int i, j, r, c, ok = 0, dirty = v->b->dirty;
    Snap snap;
    Buf shifted = {0}, spec = {0};
    char(*names)[64];
    const char *input;
    if (filtered(v) && nr > 1) {
        strcpy(v->msg, "Clear filter before pasting multiple rows");
        return;
    }
    if (v->row > ROWMAX - nr || v->col > COLMAX - nc || book_bytes(v->b) > HISTORY_BYTES) {
        strcpy(v->msg, "Paste outside sheet or workbook too large for undo");
        return;
    }
    names = xmalloc((size_t) nr*nc*sizeof *names);
    snap_make(&snap, v);
    for (i = 0; i < nr*nc; i++) {
        r = v->row + i / nc;
        c = v->col + i % nc;
        input = values[i];
        if (shared_formula(input)) {
            if (!formula_shared(v->b, input, v->sh) || !formula_shift(input, v->row - sr, v->col - sc, 0,
                    &shifted)) {
                err("Shared formula cannot be relocated");
                goto done;
            }
            input = shifted.s;
        }
        if (!cell_edit(v->b, v->sh, r, c, input))
            goto done;
        free(shifted.s);
        memset(&shifted, 0, sizeof shifted);
        if (mode == 2) {
            for (j = 0; j < i; j++)
                if (!strcmp(styles[i], styles[j]))
                    break;
            if (j < i)
                strcpy(names[i], names[j]);
            else if (!book_clip_style(v->b, styles[i], names[i]))
                goto done;
            str(&spec, "style=");
            str(&spec, names[i]);
            if (!cell_format_range(v->b, v->sh, r, c, r, c, spec.s))
                goto done;
            free(spec.s);
            memset(&spec, 0, sizeof spec);
        }
    }
    ok = 1;
done:
    if (ok) {
        hist_commit(&v->undo, &snap);
        hist_clear(&v->redo);
        v->selecting = 0;
        strcpy(v->msg, mode == 2 ? "Formatted cells pasted" : "Cells pasted");
    } else {
        snprintf(v->msg, sizeof v->msg, "Paste cancelled: %.450s", error_msg);
        book_parse(v->b, snap.xml, snap.n);
        v->b->dirty = dirty;
        snap_free(&snap);
    }
    free(names);
    free(shifted.s);
    free(spec.s);
}

static void paste_shared(View *v, const Buf *data)
{
    Buf in = *data;
    int r, c, n = 0, i, used = 0, sr = 0, sc = 0, mode = 0, ns = 0;
    char *p, **values = NULL, **styles = NULL;
    size_t left;
    if (!strncmp(in.s, "ODDSHEET2 ", 10)) {
        if (sscanf(in.s, "ODDSHEET2 %d %d %d %d %d%n", &r, &c, &sr, &sc, &mode, &used) != 5 || mode < 1 || mode > 2 ||
            sr < 0 || sr >= ROWMAX || sc < 0 || sc >= COLMAX)
            goto invalid;
    } else if (sscanf(in.s, "ODDSHEET1 %d %d%n", &r, &c, &used) != 2)
        goto invalid;
    if (r < 1 || c < 1 || r > 256 || c > 256 || r*c > 256 || used <= 0 || (size_t) used >= in.n || in.s[used] != '\n' ||
        sr > ROWMAX - r || sc > COLMAX - c)
        goto invalid;
    p = in.s + used + 1;
    left = in.n - used - 1;
    values = xmalloc(r*c*sizeof *values);
    if (mode == 2)
        styles = xmalloc(r*c*sizeof *styles);
    for (i = 0; i < r*c; i++) {
        values[n] = shared_get_field(&p, &left);
        if (!values[n])
            goto invalid;
        n++;
        if (values[i][0] == '=' || (!mode && shared_formula(values[i])))
            goto invalid;
        if (mode == 2) {
            styles[ns] = shared_get_field(&p, &left);
            if (!styles[ns])
                goto invalid;
            ns++;
        }
    }
    if (left)
        goto invalid;
    if (mode)
        paste_portable(v, r, c, sr, sc, mode, values, styles);
    else {
        View *tmp = xmalloc(sizeof *tmp);
        *tmp = *v;
        tmp->clip = values;
        tmp->clip_styles = NULL;
        tmp->clip_rows = r;
        tmp->clip_cols = c;
        tmp->clip_formulas = 0;
        paste_values(tmp);
        v->undo = tmp->undo;
        v->redo = tmp->redo;
        v->selecting = tmp->selecting;
        snprintf(v->msg, sizeof v->msg, "%s", tmp->msg);
        free(tmp);
    }
    goto done;
invalid:
    err("Invalid shared clipboard");
    snprintf(v->msg, sizeof v->msg, "%s", error_msg);
done:
    for (i = 0; i < n; i++)
        free(values[i]);
    for (i = 0; i < ns; i++)
        free(styles[i]);
    free(values);
    free(styles);
}

/* A rectangular TSV paste uses one undo transaction. External formula-like
 * text is literal, never interpreted as an executable spreadsheet formula. */
static void paste_text(View *v, const Buf *data, int literal)
{
    char *values[256];
    int n = 0, rows = 1, cols = 0, width = 0, quote, i, bad = 0, end;
    size_t at = 0, start, check = 0;
    uint32_t cp;
    Buf field = {0}, input = {0};
    View *tmp;
    if (!data->n) { strcpy(v->msg, "Clipboard empty"); return; }
    while (check < data->n) {
        start = check;
        cp = utfget(data->s, data->n, &check);
        if ((cp == 0xfffd && (check-start != 3 || memcmp(data->s+start, "\xef\xbf\xbd", 3))) ||
            (cp < 32 && cp != '\t' && cp != '\r' && cp != '\n') ||
            (cp >= 127 && cp <= 159) || cp == 0xfffe || cp == 0xffff) {
            strcpy(v->msg, "Clipboard is not valid UTF-8 text");
            return;
        }
    }
    while (at < data->n || (!n || (at && data->s[at-1] == '\t'))) {
        if (n == 256) { bad = 1; break; }
        quote = at < data->n && data->s[at] == '"';
        if (quote) at++;
        while (at < data->n) {
            char c = data->s[at];
            if (quote && c == '"') {
                at++;
                if (at < data->n && data->s[at] == '"') { add(&field, "\"", 1); at++; continue; }
                quote = 0;
                if (at < data->n && !strchr("\t\r\n", data->s[at])) bad = 1;
                break;
            }
            if (!quote && strchr("\t\r\n", c)) break;
            if ((unsigned char)c < 32 && c != '\t' && c != '\r' && c != '\n') { bad = 1; break; }
            add(&field, &c, 1);
            at++;
        }
        if (quote || bad) { bad = 1; break; }
        if (field.n && (literal || field.s[0] == '=' || field.s[0] == '\'' || shared_formula(field.s)))
            str(&input, "'");
        if (field.n) add(&input, field.s, field.n);
        values[n++] = xs(input.s ? input.s : "");
        free(field.s); memset(&field, 0, sizeof field);
        free(input.s); memset(&input, 0, sizeof input);
        cols++;
        end = at == data->n;
        if (end || data->s[at] != '\t') {
            if (!width) width = cols;
            if (cols != width) { bad = 1; break; }
            cols = 0;
            if (end) break;
            if (data->s[at++] == '\r' && at < data->n && data->s[at] == '\n') at++;
            if (at == data->n) break;
            rows++;
        } else at++;
    }
    if (!bad && width && rows * width == n) {
        tmp = xmalloc(sizeof *tmp);
        *tmp = *v;
        tmp->clip = values;
        tmp->clip_styles = NULL;
        tmp->clip_rows = rows;
        tmp->clip_cols = width;
        tmp->clip_formulas = 0;
        paste_values(tmp);
        v->undo = tmp->undo;
        v->redo = tmp->redo;
        v->selecting = tmp->selecting;
        snprintf(v->msg, sizeof v->msg, "%s", tmp->msg);
        free(tmp);
    } else strcpy(v->msg, "Clipboard text must be rectangular TSV (up to 256 cells)");
    for (i = 0; i < n; i++) free(values[i]);
    free(field.s); free(input.s);
}

static void paste_cut(View *v);
/* Typed packets preserve their types. Untyped text is literal unless the
 * user explicitly requests inference. */
#define PASTE_NORMAL 0
#define PASTE_LITERAL 1
#define PASTE_INFER 2
static void paste_clipboard(View *v, int mode)
{
    OfficeClip data;
    if (!officeclip_get(&data)) {
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
        return;
    }
    if (mode == PASTE_NORMAL && *data.id && !strcmp(data.id, v->clip_id) && (v->clip || v->cut_xml) && (!v->cut_xml || v->sh == v->cut_sh)) {
        if (v->cut_xml) paste_cut(v);
        else paste_values(v);
    } else {
        /* A newer copy in another app cancels an outstanding local move. */
        if (v->cut_xml) clip_free(v);
        if (mode == PASTE_NORMAL && data.kind == OFFCLIP_ODS && data.rich.n) paste_shared(v, &data.rich);
        else paste_text(v, &data.text, mode != PASTE_INFER);
    }
    officeclip_free(&data);
}

typedef struct {
    const char *label;
    int key;
    char hot;
} Item;
#define K_PRINT 4051
#define K_MERGE 4052
#define K_UNMERGE 4053
#define K_REPARENT_STYLE 4054
#define K_RENAME_STYLE 4055
#define K_DELETE_STYLE 4056
#define K_RENAME_SHEET 4057
#define K_DELETE_SHEET 4058
#define K_MOVE_SHEET 4059
#define K_SHARED_FORMULAS 4060
#define K_SHARED_FORMATTED 4061
#define K_OPEN_BOOK 4063
#define K_NEW_BOOK 4064
#define K_IMPORT_CSV 4065
#define K_PAGE_SETUP 4066
#define K_PRINT_AREA 4067
#define K_RICH_FORMAT 4068
#define K_RICH_EDIT 4069
#define K_NATIVE_FILTER 4070
#define K_NATIVE_CLEAR 4071
#define K_SAVE_AS 4072
#define K_HELP_KEYS 4073
#define K_ABOUT 4074
#define K_SELECT_ALL 4075
#define K_CLEAR_MARK 4076
#define K_FIND_PREV 4077
#define K_EXPORT_CSV 4078
#define K_EXPORT_PDF 4079
#define K_PREVIEW 4080
#define K_SPOOL 4081
#define K_UNDERLINE 4082
#define K_CLEAR_DIRECT 4083
#define K_CUT 4084
#define K_CLEAR_RANGE 4085
#define K_FILTER_VALUES 4086
#define K_NATIVE_REAPPLY 4087
#define K_DATABASE_DEFINE 4096
#define K_DATABASE_GOTO 4097
#define K_RECALC 4093
#define K_RECOVERY 4042
static const Item file_items[] = {
    {"New", K_NEW_BOOK, 'n'},
    {"Open...", K_OPEN_BOOK, 'o'},
    {"Save", CTRL('s'), 's'},
    {"Save as...", K_SAVE_AS, 'a'},
    {"Import CSV...", K_IMPORT_CSV, 'i'},
    {"Export CSV...", K_EXPORT_CSV, 'c'},
    {"Page setup...", K_PAGE_SETUP, 'g'},
    {"Set print area...", K_PRINT_AREA, 0},
    {"Print...", K_SPOOL, 't'},
    {"Print preview", K_PREVIEW, 'v'},
    {"Export PostScript...", K_PRINT, 'p'},
    {"Export PDF...", K_EXPORT_PDF, 'e'},
    {"Save recovery copy", K_RECOVERY, 'r'},
    {"Quit", CTRL('q'), 'q'},
    {NULL, 0, 0}
};
#define K_INSERT_ROW 4001
#define K_INSERT_COL 4002
#define K_DELETE_ROW 4003
#define K_DELETE_COL 4004
#define K_COPY_FORMATTED 4005
#define K_PASTE_TEXT 4094
#define K_PASTE_INFER 4095
#define K_FILL_DOWN 4030
#define K_FILL_RIGHT 4031
#define K_FIND 4032
#define K_FIND_NEXT 4033
#define K_MOUSE_TOGGLE 4034
#define K_FREEZE 4035
#define K_UNFREEZE 4036
#define K_REPLACE 4037
#define K_SHARED_COPY 4043
#define K_SHARED_PASTE 4044
#define K_SORT 4045
#define K_SELECT_ROW 4046
#define K_SELECT_COL 4047
#define K_FILTER 4048
#define K_CLEAR_FILTER 4049
#define K_QUICK_FILTER 4062
static const Item edit_items[] = {
    {"Undo", CTRL('z'), 'u'},
    {"Redo", CTRL('y'), 'r'},
    {"Edit cell", K_F2, 'd'},
    {"Mark selection", CTRL('k'), 'm'},
    {"Clear selection", K_CLEAR_MARK, 'l'},
    {"Cut", K_CUT, 't'},
    {"Copy values", CTRL('c'), 'c'},
    {"Copy formulas", CTRL('f'), 'o'},
    {"Copy formatted cells", K_COPY_FORMATTED, 'y'},
    {"Paste", CTRL('v'), 'p'},
    {"Paste as text", K_PASTE_TEXT, 'h'},
    {"Paste and infer types", K_PASTE_INFER, 0},
    {"Find...", K_FIND, 'f'},
    {"Find next", K_FIND_NEXT, 'n'},
    {"Find previous", K_FIND_PREV, 'v'},
    {"Replace...", K_REPLACE, 'e'},
    {"Select all", K_SELECT_ALL, 'a'},
    {"Select whole rows", K_SELECT_ROW, 0},
    {"Select whole columns", K_SELECT_COL, 0},
    {"Clear cell", K_DEL, 0},
    {"Clear contents", K_CLEAR_RANGE, 0},
    {"Delete row", K_DELETE_ROW, 'w'},
    {"Delete column", K_DELETE_COL, 0},
    {"Fill down", K_FILL_DOWN, 'i'},
    {"Fill right", K_FILL_RIGHT, 'g'},
    {"Sort range...", K_SORT, 's'},
    {NULL, 0, 0}
};
static const Item insert_items[] = {
    {"Insert row", K_INSERT_ROW, 'r'},
    {"Insert column", K_INSERT_COL, 'c'},
    {"New worksheet", CTRL('n'), 'n'},
    {"Rename worksheet...", K_RENAME_SHEET, 'e'},
    {"Delete worksheet...", K_DELETE_SHEET, 'd'},
    {"Move worksheet...", K_MOVE_SHEET, 'm'},
    {NULL, 0, 0}
};
#define K_FORMAT_CELL 4010
#define K_FORMAT_STYLE 4011
#define K_FORMAT_BOLD 4012
#define K_FORMAT_ITALIC 4013
#define K_FORMAT_ALIGN 4014
#define K_FORMAT_NUMBER 4015
#define K_FORMAT_COLOUR 4016
#define K_ROW_HEIGHT 4017
#define K_NEW_STYLE 4018
#define K_EDIT_STYLE 4019
#define K_PICK_STYLE 4020
#define K_FONT_FAMILY 4088
#define K_FONT_SIZE 4089
#define K_WRAP_TOGGLE 4090
#define K_MANAGE_STYLES 4091
#define K_DUP_STYLE 4092
static const Item format_items[] = {
    {"Bold", K_FORMAT_BOLD, 'b'},
    {"Italic", K_FORMAT_ITALIC, 'i'},
    {"Underline", K_UNDERLINE, 'u'},
    {"Font family...", K_FONT_FAMILY, 'j'},
    {"Font size...", K_FONT_SIZE, 'z'},
    {"Format text span...", K_RICH_FORMAT, 't'},
    {"Edit rich text runs...", K_RICH_EDIT, 'x'},
    {"Wrap text", K_WRAP_TOGGLE, 0},
    {"Clear direct formatting", K_CLEAR_DIRECT, 'c'},
    {"Alignment...", K_FORMAT_ALIGN, 'a'},
    {"Cell Style...", K_PICK_STYLE, 's'},
    {"Cell Properties...", K_FORMAT_CELL, 'p'},
    {"Manage Styles...", K_MANAGE_STYLES, 'n'},
    {"Number format...", K_FORMAT_NUMBER, 'f'},
    {"Colour...", K_FORMAT_COLOUR, 'o'},
    {"Column width", CTRL('w'), 'w'},
    {"Row height", K_ROW_HEIGHT, 'h'},
    {"Merge cells", K_MERGE, 'm'},
    {"Unmerge cells", K_UNMERGE, 'g'},
    {NULL, 0, 0}
};
static const Item view_items[] = {
    {"Go to cell", CTRL('g'), 'g'},
    {"Refresh screen", CTRL('l'), 'f'},
    {"Freeze panes", K_FREEZE, 'z'},
    {"Unfreeze panes", K_UNFREEZE, 'u'},
    {"Filter selection...", K_FILTER, 's'},
    {"Quick filter by cell", K_QUICK_FILTER, 'q'},
    {"Clear filter", K_CLEAR_FILTER, 'c'},
    {"Native ODF filter...", K_NATIVE_FILTER, 'n'},
    {"Clear native filter", K_NATIVE_CLEAR, 'a'},
    {"Filter by values...", K_FILTER_VALUES, 'v'},
    {"Reapply native filter", K_NATIVE_REAPPLY, 'r'},
    {"Define database range...", K_DATABASE_DEFINE, 'd'},
    {"Select database range...", K_DATABASE_GOTO, 'b'},
    {NULL, 0, 0}
};
static const Item sheet_items[] = {
    {"Previous sheet", K_PGUP, 'p'},
    {"Next sheet", K_PGDN, 'n'},
    {"Choose sheet...", ALT('j'), 'c'},
    {"New worksheet", CTRL('n'), 'w'},
    {"Rename worksheet...", K_RENAME_SHEET, 'r'},
    {"Delete worksheet...", K_DELETE_SHEET, 'd'},
    {"Move worksheet...", K_MOVE_SHEET, 'm'},
    {"Recalculate", K_RECALC, 'a'},
    {NULL, 0, 0}
};
#define K_THEME 4040
#define K_RELOAD 4041
#define K_BORDERS 4050
static const Item options_items[] = {
    {"Colour theme...", K_THEME, 't'},
    {"Line drawing...", K_BORDERS, 'l'},
    {"Mouse support", K_MOUSE_TOGGLE, 'm'},
    {"Reload preferences", K_RELOAD, 'r'},
    {NULL, 0, 0}
};
static const Item help_items[] = {
    {"Using Oddsheet", ALT('?'), 'u'},
    {"Key bindings...", K_HELP_KEYS, 'k'},
    {"About Oddsheet", K_ABOUT, 'a'},
    {NULL, 0, 0}
};
typedef struct {
    const char *name, *defaults;
    int action;
    int keys[12];
} Binding;
#define B(n,d,a) {n,d,a,{0}}
static Binding bindings[] = {
    B("cut", "Ctrl-X, Alt-X", K_CUT),
    B("recalculate", "Ctrl-R", K_RECALC),
    B("clear-contents", "", K_CLEAR_RANGE),
    B("filter-values", "", K_FILTER_VALUES),
    B("reapply-native-filter", "", K_NATIVE_REAPPLY),
    B("export-csv", "", K_EXPORT_CSV),
    B("export-pdf", "", K_EXPORT_PDF),
    B("print-preview", "", K_PREVIEW),
    B("print-command", "", K_SPOOL),
    B("underline", "Ctrl-U", K_UNDERLINE),
    B("clear-direct-formatting", "", K_CLEAR_DIRECT),
    B("save-as", "Alt-W, F8", K_SAVE_AS),
    B("select-all", "Ctrl-A", K_SELECT_ALL),
    B("clear-selection", "", K_CLEAR_MARK),
    B("keybindings", "", K_HELP_KEYS),
    B("about", "", K_ABOUT),
    B("native-filter", "", K_NATIVE_FILTER),
    B("clear-native-filter", "", K_NATIVE_CLEAR),
    B("open", "Ctrl-O", K_OPEN_BOOK),
    B("new-workbook", "Ctrl-N", K_NEW_BOOK),
    B("import-csv", "", K_IMPORT_CSV),
    B("page-setup", "", K_PAGE_SETUP),
    B("print-area", "", K_PRINT_AREA),
    B("rich-format", "", K_RICH_FORMAT),
    B("rich-edit", "", K_RICH_EDIT),
    B("save", "Ctrl-S, Alt-S", CTRL('s')),
    B("print", "Ctrl-P", K_PRINT),
    B("quit", "Alt-Q", CTRL('q')),
    B("undo", "Ctrl-Z, F5", CTRL('z')),
    B("redo", "Ctrl-Y", CTRL('y')),
    B("mark", "Ctrl-K, Alt-K, F4", CTRL('k')),
    B("copy", "Ctrl-C, Alt-C", CTRL('c')),
    B("copy-formulas", "", CTRL('f')),
    B("copy-formatted", "", K_COPY_FORMATTED),
    B("paste", "Ctrl-V", CTRL('v')),
    B("edit-cell", "F2, Enter", K_F2),
    B("delete", "Delete, Backspace, Ctrl-H", K_DEL),
    B("go-to", "Ctrl-G", CTRL('g')),
    B("new-sheet", "", CTRL('n')),
    B("column-width", "Ctrl-W", CTRL('w')),
    B("redraw", "Ctrl-L", CTRL('l')),
    B("left", "Left", K_LEFT),
    B("right", "Right, Tab", K_RIGHT),
    B("up", "Up", K_UP),
    B("down", "Down", K_DOWN),
    B("home", "Home", K_HOME),
    B("end", "End", K_END),
    B("page-up", "PgUp", K_PGUP),
    B("page-down", "PgDn", K_PGDN),
    B("select-left", "Shift-Left", K_SL),
    B("select-right", "Shift-Right", K_SR),
    B("select-up", "Shift-Up", K_SU),
    B("select-down", "Shift-Down", K_SD),
    B("menu", "Alt-;, F10", K_F1),
    B("menu.file", "Alt-F", ALT('f')),
    B("menu.edit", "Alt-E", ALT('e')),
    B("menu.insert", "Alt-N", ALT('n')),
    B("menu.format", "Alt-M", ALT('m')),
    B("menu.view", "Alt-V", ALT('v')),
    B("menu.sheet", "Alt-A", ALT('a')),
    B("menu.options", "Alt-O", ALT('o')),
    B("menu.help", "Alt-H", ALT('h')),
    B("find", "Ctrl-F, F3", K_FIND),
    B("find-next", "Alt-J, F6", K_FIND_NEXT),
    B("find-previous", "", K_FIND_PREV),
    B("choose-sheet", "Alt-Y", ALT('j')),
    B("help", "Alt-?, F1", ALT('?')),
    B("bold", "Alt-B, Ctrl-B", K_FORMAT_BOLD),
    B("italic", "Alt-I", K_FORMAT_ITALIC),
    B("paste-as-text", "", K_PASTE_TEXT),
    B("paste-infer-types", "", K_PASTE_INFER),
    B("shared-copy", "", K_SHARED_COPY),
    B("shared-copy-formulas", "", K_SHARED_FORMULAS),
    B("shared-copy-formatted", "", K_SHARED_FORMATTED),
    B("shared-paste", "", K_SHARED_PASTE),
    B("sort", "", K_SORT),
    B("select-row", "Alt-R", K_SELECT_ROW),
    B("select-column", "Ctrl-Space, Alt-U", K_SELECT_COL),
    B("filter", "", K_FILTER),
    B("quick-filter", "", K_QUICK_FILTER),
    B("clear-filter", "", K_CLEAR_FILTER),
    B("recovery", "", K_RECOVERY),
    B("theme", "", K_THEME),
    B("borders", "", K_BORDERS),
    B("reload-config", "", K_RELOAD),
    B("freeze", "", K_FREEZE),
    B("unfreeze", "", K_UNFREEZE),
    B("fill-down", "", K_FILL_DOWN),
    B("fill-right", "", K_FILL_RIGHT),
    B("insert-row", "", K_INSERT_ROW),
    B("insert-column", "", K_INSERT_COL),
    B("delete-row", "", K_DELETE_ROW),
    B("delete-column", "", K_DELETE_COL),
    B("replace", "", K_REPLACE),
    B("mouse", "", K_MOUSE_TOGGLE),
    B("row-height", "", K_ROW_HEIGHT),
    B("number-format", "", K_FORMAT_NUMBER),
    B("named-styles", "Alt-=, Alt-D, F9", K_PICK_STYLE),
    B("merge", "", K_MERGE),
    B("unmerge", "", K_UNMERGE),
    B("reparent-style", "", K_REPARENT_STYLE),
    B("rename-style", "", K_RENAME_STYLE),
    B("delete-style", "", K_DELETE_STYLE),
    B("rename-sheet", "", K_RENAME_SHEET),
    B("delete-sheet", "", K_DELETE_SHEET),
    B("move-sheet", "", K_MOVE_SHEET),
    B("properties", "Alt-P, F11", K_FORMAT_CELL),
    B("style", "", K_FORMAT_STYLE),
    B("manage-styles", "", K_MANAGE_STYLES),
    B("duplicate-style", "", K_DUP_STYLE),
    B("alignment", "", K_FORMAT_ALIGN),
    B("colour", "", K_FORMAT_COLOUR),
    B("new-named-style", "", K_NEW_STYLE),
    B("edit-named-style", "", K_EDIT_STYLE),
    B("font-family", "", K_FONT_FAMILY),
    B("font-size", "", K_FONT_SIZE),
    B("wrap-text", "", K_WRAP_TOGGLE)
};
#define NB ((int)(sizeof bindings/sizeof *bindings))
static int set_binding(int a, const char *spec)
{
    int list[12], n = 0, i, j, k, h;
    char tmp[512], *p, *q;
    if (strlen(spec) >= sizeof tmp)
        return 0;
    strcpy(tmp, spec);
    p = trim(tmp);
    if (*p && !equal(p, "none"))
        while (p) {
            q = strchr(p, ',');
            if (q)
                *q++ = 0;
            k = parse_key(trim(p));
            if (k < 0 || k == K_ESC || n == 11)
                return 0;
            for (j = 0; j < n && list[j] != k; j++);
            if (j == n)
                list[n++] = k;
            p = q;
        }
    for (j = 0; j < n; j++)
        for (i = 0; i < NB; i++)
            if (i != a)
                for (h = 0; h < 11 && bindings[i].keys[h] >= 0;) {
                    if (bindings[i].keys[h] == list[j]) {
                        memmove(bindings[i].keys + h, bindings[i].keys + h + 1, (11 - h)*sizeof(int));
                        bindings[i].keys[11] = -1;
                    } else
                        h++;
                }
    for (j = 0; j < 12; j++)
        bindings[a].keys[j] = j < n ? list[j] : -1;
    return 1;
}

static int mapped_key(int k)
{
    int i, j;
    if (k == 10)
        k = 13;
    if (k == K_MOUSE || k == K_EOF || k == K_RESIZE || k == K_ESC || k < 0 || (k >= 32 && k <= 255 && k != 127))
        return k;
    for (i = 0; i < NB; i++)
        for (j = 0; j < 12 && bindings[i].keys[j] >= 0; j++)
            if (bindings[i].keys[j] == k)
                return bindings[i].action;
    return -1;
}

static int menu_hot(int group)
{
    int i, j, k;
    for (i = 0; i < NB; i++)
        if (bindings[i].action == ALT(mnemonics[group])) {
            for (j = 0; j < 12 && bindings[i].keys[j] >= 0; j++) {
                k = bindings[i].keys[j];
                if (k >= ALT('a') && k <= ALT('z')) {
                    const char *p = menus[group];
                    while (*p && tolower((unsigned char)*p) != k - ALT(0))
                        p++;
                    if (*p)
                        return k - ALT(0);
                }
            }
            break;
        }
    return 0;
}

/* Equivalent Oddtext action names are accepted as aliases; the established
 * Oddsheet names retain their meaning in existing preferences. */
static int binding_index(const char *name)
{
    static const struct {
        const char *alias, *canonical;
    } aliases[] = {
        {"new", "new-workbook"},
        {"clear-mark", "clear-selection"},
        {"clear-format", "clear-direct-formatting"},
        {"copy-shared", "shared-copy"},
        {"paste-shared", "shared-paste"},
        {"pdf", "export-pdf"},
        {"preview", "print-preview"},
        {"postscript", "print"},
        {"menu.table", "menu.sheet"},
        {NULL, NULL}
    };
    int i;
    for (i = 0; aliases[i].alias; i++)
        if (!strcmp(name, aliases[i].alias)) {
            name = aliases[i].canonical;
            break;
        }
    for (i = 0; i < NB; i++)
        if (!strcmp(name, bindings[i].name))
            return i;
    return -1;
}

static void preference_defaults(void)
{
    int i, j;
    theme = 0;
    officeclip_config("auto");
    mouse_pref = 0;
    autosave = 60;
    column_char_points = DEFAULT_COLUMN_CHAR_POINTS;
    borders = 0;
    config_warning[0] = 0;
    strcpy(print_command, "lpr %s");
    strcpy(preview_command, "gv %s");
    for (i = 0; i < NB; i++)
        for (j = 0; j < 12; j++)
            bindings[i].keys[j] = -1;
    for (i = 0; i < NB; i++)
        set_binding(i, bindings[i].defaults);
}

static void preferences(void)
{
    const char *path = getenv("ODDSHEET_CONFIG"), *home = getenv("HOME");
    char file[4096], linebuf[1024], *p, *q, *end;
    FILE *f;
    int i, n = 0, ok, pass;
    char shared[4096];
    long val;
    double points;
    preference_defaults();
    if (!path || !*path) {
        snprintf(file, sizeof file, "%s/.oddsheetrc", home ? home : ".");
        path = file;
    }
    suite_config_path(shared, sizeof shared);
    for (pass = 0; pass < 2; pass++) {
    n = 0;
    f = fopen(pass ? path : shared, "r");
    if (!f) {
        if (pass && errno != ENOENT)
            snprintf(config_warning, sizeof config_warning, "Cannot read preferences: %s", strerror(errno));
        continue;
    }
    while (fgets(linebuf, sizeof linebuf, f)) {
        n++;
        p = trim(linebuf);
        if (!*p || *p == '#')
            continue;
        q = strchr(p, '=');
        ok = 0;
        if (q) {
            *q++ = 0;
            p = trim(p);
            q = trim(q);
            if (!strcmp(p, "theme")) {
                i = appearance_theme(q);
                if (i >= 0)
                    theme = i, ok = 1;
            } else if (!strcmp(p, "borders")) {
                for (i = 0; i < 4; i++)
                    if (equal(q, border_names[i])) {
                        borders = i;
                        ok = 1;
                        break;
                    }
            } else if (!strcmp(p, "mouse")) {
                if (equal(q, "auto"))
                    mouse_pref = 0, ok = 1;
                else if (equal(q, "on"))
                    mouse_pref = 1, ok = 1;
                else if (equal(q, "off"))
                    mouse_pref = 2, ok = 1;
            } else if (!strcmp(p, "print_command") && strlen(q) < sizeof print_command) {
                strcpy(print_command, q);
                ok = 1;
            } else if (!strcmp(p, "preview_command") && strlen(q) < sizeof preview_command) {
                strcpy(preview_command, q);
                ok = 1;
            } else if (!strncmp(p, "palette.", 8)) {
                ok = appearance_palette_config(p, q);
            } else if (!strcmp(p, "clipboard")) {
                ok = officeclip_config(q);
            } else if (!strcmp(p, "column_char_points")) {
                points = strtod(q, &end);
                if (end != q && !*end && points >= 3.0 && points <= 12.0)
                    column_char_points = points, ok = 1;
            } else if (!strcmp(p, "autosave")) {
                val = strtol(q, &end, 10);
                if (*q && !*end && val >= 0 && val <= 86400)
                    autosave = (int) val, ok = 1;
            } else if (!strncmp(p, "bind.", 5)) {
                i = binding_index(p + 5);
                if (i >= 0)
                    ok = set_binding(i, q);
            }
        }
        if (pass && !ok)
            snprintf(config_warning, sizeof config_warning, "Invalid preference on line %d", n);
    }
    fclose(f);
    }
}

static void key_name(int k, char *out, size_t cap)
{
    size_t j;
    out[0] = 0;
    for (j = 0; j < sizeof names / sizeof *names; j++)
        if (names[j].key == k) {
            snprintf(out, cap, "%s", names[j].name);
            return;
        }
    if (k >= K_F1 && k <= K_F12)
        snprintf(out, cap, "F%d", k - K_F1 + 1);
    else if (k > 0 && k < 27)
        snprintf(out, cap, "Ctrl-%c", 'A' + k - 1);
    else if (k >= ALT(33) && k <= ALT(126))
        snprintf(out, cap, "Alt-%c", toupper(k - ALT(0)));
}

static void print_config(int effective)
{
    int i, j;
    char name[32];
    if (effective)
        preferences();
    else
        preference_defaults();
    puts("# Oddsheet preferences: ~/.oddsheetrc or ODDSHEET_CONFIG\n# Each bind replaces all aliases; last assignment wins on collision.\n# Use none to unbind. Esc is reserved; contextual dialog keys are fixed.");
    printf("theme = %s\nmouse = %s\nborders = %s\nautosave = %d\nprint_command = %s\npreview_command = %s\n",
        themes[theme].id, mouse_pref == 0 ? "auto" : mouse_pref == 1 ? "on" : "off", border_names[borders], autosave,
        print_command, preview_command);
    printf("clipboard = %s\n", officeclip_mode());
    if (effective) appearance_palette_print();
    printf("# Physical ODS points per terminal column character (3-12).\ncolumn_char_points = %.12g\n", column_char_points);
    for (i = 0; i < NB; i++) {
        printf("bind.%s = ", bindings[i].name);
        for (j = 0; j < 12 && bindings[i].keys[j] >= 0; j++) {
            key_name(bindings[i].keys[j], name, sizeof name);
            printf("%s%s", j ? ", " : "", name);
        }
        if (!j)
            printf("none");
        putchar('\n');
    }
    if (effective && *config_warning)
        fprintf(stderr, "%s\n", config_warning);
}

static void configure_mouse(void)
{
    mouse_mode(appearance_mouse_enabled(mouse_pref));
}

static void binding_label(int action, char *out, size_t cap)
{
    int i, k;
    out[0] = 0;
    for (i = 0; i < NB; i++)
        if (bindings[i].action == action) {
            k = bindings[i].keys[0];
            if (k >= 0)
                key_name(k, out, cap);
            else if (action == K_CLEAR_MARK)
                snprintf(out, cap, "Esc");
            return;
        }
}

static const Item *groups[] = {file_items, edit_items, insert_items, format_items, view_items, sheet_items, options_items,
    help_items};
static const char *named_style_at(XmlTree *t, size_t i)
{
    XmlNode *n = &t->n[i];
    const char *family;
    if (n->kind != XN_ELEMENT || strcmp(n->name, NS_STY "|style") || n->parent == NO_NODE || strcmp(t->n[n->parent].name,
            O("styles")))
        return NULL;
    family = xml_attr(n, NS_STY "|family");
    if (!family || strcmp(family, "table-cell"))
        return NULL;
    return xml_attr(n, NS_STY "|name");
}

static int pick_style_for(View *v, char *out, size_t cap, const char *title, int allow_default)
{
    XmlTree *t = &v->b->styles;
    const char **names, *name, *current;
    size_t i, n = 0;
    int direct, at = 0, top = 0, k, h, j, ok = 0, oldat = -1, oldtop = -1, oldrows = 0, oldcols = 0, full;
    for (i = 0; i < t->count; i++)
        if (named_style_at(t, i))
            n++;
    if (!n && !allow_default) {
        strcpy(v->msg, "No named cell styles; create one first");
        return 0;
    }
    names = xmalloc((n+1)*sizeof *names);
    n = 0;
    if (allow_default) names[n++] = "";
    current = named_ancestor(v->b, cell_style_name(v->b, v->sh, v->row, v->col), &direct);
    for (i = 0; i < t->count; i++)
        if ((name = named_style_at(t, i)) != NULL) {
            if (current && !strcmp(current, name))
                at = (int) n;
            names[n++] = name;
        }
    for (; ;) {
        dimensions(v);
        h = v->rows - 3;
        if (h < 2 || v->cols < 12)
            break;
        if (at < top)
            top = at;
        if (at >= top + h)
            top = at - h + 1;
        if (top > (int) n - h)
            top = (int) n > h ? (int) n - h : 0;
        full = oldrows != v->rows || oldcols != v->cols || oldtop != top;
        if (full) {
            colour(C_NORMAL);
            fputs("\033[2J\033[H\033[?25l", stdout);
            colour(C_BAR);
            fputs("\033[2K ", stdout);
            print_text(title, v->cols - 2, 0, 0);
            printf("\033[2;1H");
            colour(C_NORMAL);
            print_text(current ? current : "(default)", v->cols, 1, 0);
            printf("\033[%d;1H", v->rows);
            colour(C_BAR);
            fputs("\033[2K ", stdout);
            print_text("Up/Down or click   Enter choose   Esc cancel", v->cols - 2, 0, 0);
        }
        for (j = 0; j < h && top + j < (int) n; j++) {
            if (!full && top + j != at && top + j != oldat)
                continue;
            printf("\033[%d;2H", j + 3);
            colour(top + j == at ? C_SELECT : C_NORMAL);
            print_text(*names[top + j] ? names[top + j] : "(default parent)", v->cols - 2, 1, 0);
        }
        colour(C_NORMAL);
        fflush(stdout);
        oldat = at;
        oldtop = top;
        oldrows = v->rows;
        oldcols = v->cols;
        k = key();
        if (k == K_MOUSE && (mb&64))
            k = mb&1 ? K_DOWN : K_UP;
        if (k == K_UP && at > 0)
            at--;
        else if (k == K_DOWN && at + 1 < (int) n)
            at++;
        else if (k == K_PGUP)
            at = at > h ? at - h : 0;
        else if (k == K_PGDN)
            at = at + h < (int) n ? at + h : (int) n - 1;
        else if (k == K_HOME)
            at = 0;
        else if (k == K_END)
            at = (int) n - 1;
        else if (k == K_MOUSE && !mrelease && !(mb&35) && my >= 3 && my < 3 + h && top + my - 3 < (int) n)
            at = top + my - 3;
        else if (k == 13 || k == 10) {
            if (strlen(names[at]) < cap) {
                strcpy(out, names[at]);
                ok = 1;
            } else
                strcpy(v->msg, "Style name too long");
            break;
        } else if (k == K_ESC || k == K_EOF)
            break;
    }
    free(names);
    return ok;
}

static int pick_style(View *v, char *out, size_t cap)
{
    return pick_style_for(v, out, cap, "Cell Style - choose named style", 0);
}

/* Pick a value without asking the user to remember formatting syntax. */
static int choose_value_swatch(View *v, const char *title, const char *const *labels, int n, int at, const int *swatches)
{
    int top = 0, h, i, k, oldtop = -1, oldat = -1, oldrows = 0, oldcols = 0, full;
    for (;;) {
        dimensions(v);
        h = v->rows - 3;
        if (h < 2 || v->cols < 20) return -1;
        if (at < top) top = at;
        if (at >= top + h) top = at - h + 1;
        full = top != oldtop || v->rows != oldrows || v->cols != oldcols;
        if (full) {
            colour(C_NORMAL);
            fputs("\033[2J\033[H\033[?25l", stdout);
            colour(C_BAR);
            print_text(title, v->cols, 1, 0);
            printf("\033[%d;1H", v->rows);
            colour(C_BAR);
            print_text("Up/Down or click   Enter Choose   Esc Cancel", v->cols, 1, 0);
        }
        for (i = 0; i < h && top + i < n; i++) {
            if (!full && top + i != at && top + i != oldat) continue;
            printf("\033[%d;1H", i + 2);
            colour(top + i == at ? C_SELECT : C_NORMAL);
            print_text(labels[top + i], v->cols, 1, 0);
            if (swatches && swatches[top + i] >= 0 && v->cols >= 28) {
                printf("\033[%d;%dH\033[%dm    ", i + 2, v->cols - 5,
                       40 + ansi_colour(swatches[top + i]));
                colour(C_NORMAL);
            }
        }
        fflush(stdout);
        oldat = at; oldtop = top; oldrows = v->rows; oldcols = v->cols;
        k = key();
        if (k == K_ESC || k == K_EOF) return -1;
        if (k == K_MOUSE && (mb & 64)) k = mb & 1 ? K_DOWN : K_UP;
        if (k == K_UP && at > 0) at--;
        else if (k == K_DOWN && at + 1 < n) at++;
        else if (k == K_PGUP) at = at > h ? at - h : 0;
        else if (k == K_PGDN) at = at + h < n ? at + h : n - 1;
        else if (k == K_HOME) at = 0;
        else if (k == K_END) at = n - 1;
        else if (k == K_MOUSE && !mrelease && !(mb & 35) && my >= 2 && my < 2 + h && top + my - 2 < n)
            at = top + my - 2;
        else if (k == 13 || k == 10) return at;
    }
}

static int choose_value(View *v, const char *title, const char *const *labels, int n, int at)
{
    return choose_value_swatch(v, title, labels, n, at, NULL);
}

/* Browse only functions recognised by the current calculation engine. */
static int function_browser(View *v, char *out, size_t cap)
{
    static const char *const functions[] = {
        "ABS(n)",
        "ACOS(n)",
        "ACOT(n)",
        "AND(value; ...)",
        "ASIN(n)",
        "ATAN(n)",
        "ATAN2(x; y)",
        "AVEDEV(value; ...)",
        "AVERAGE(value; ...)",
        "AVERAGEIF(criteria-range; criterion [; average-range])",
        "AVERAGEIFS(average-range; criteria-range; criterion; ...)",
        "CEILING(n; significance [; mode])",
        "CHAR(code)",
        "CHOOSE(index; value; ...)",
        "CLEAN(text)",
        "CODE(text)",
        "COLUMN([reference])",
        "COLUMNS(range)",
        "COMBIN(n; k)",
        "COMBINA(n; k)",
        "CONCAT(value; ...)",
        "CONCATENATE(value; ...)",
        "CORREL(range-y; range-x)",
        "COS(angle)",
        "COSH(n)",
        "COT(angle)",
        "COUNT(value; ...)",
        "COUNTA(value; ...)",
        "COUNTBLANK(value; ...)",
        "COUNTIF(criteria-range; criterion)",
        "COUNTIFS(criteria-range; criterion; ...)",
        "COVAR(range-y; range-x)",
        "CSC(angle)",
        "DATE(year; month; day)",
        "DATEVALUE(text)",
        "DAVERAGE(database; field; criteria)",
        "DAY(date)",
        "DAYS(end; start)",
        "DCOUNT(database; field; criteria)",
        "DCOUNTA(database; field; criteria)",
        "DEGREES(radians)",
        "DEVSQ(value; ...)",
        "DGET(database; field; criteria)",
        "DMAX(database; field; criteria)",
        "DMIN(database; field; criteria)",
        "DPRODUCT(database; field; criteria)",
        "DSTDEV(database; field; criteria)",
        "DSTDEVP(database; field; criteria)",
        "DSUM(database; field; criteria)",
        "DVAR(database; field; criteria)",
        "DVARP(database; field; criteria)",
        "EDATE(date; months)",
        "EFFECT(nominal-rate; periods)",
        "EOMONTH(date; months)",
        "ERROR.TYPE(value)",
        "EVEN(n)",
        "EXACT(text1; text2)",
        "EXP(n)",
        "FACT(n)",
        "FACTDOUBLE(n)",
        "FALSE()",
        "FIND(needle; text [; start])",
        "FLOOR(n; significance [; mode])",
        "FORECAST(x; range-y; range-x)",
        "FV(rate; periods; payment [; pv [; type]])",
        "GCD(n; ...)",
        "GEOMEAN(value; ...)",
        "HARMEAN(value; ...)",
        "HLOOKUP(key; range; row [; sorted])",
        "HOUR(time)",
        "IF(test; true-value [; false-value])",
        "IFERROR(value; fallback)",
        "IFNA(value; fallback)",
        "INDEX(range; row [; column])",
        "INT(n)",
        "INTERCEPT(range-y; range-x)",
        "IRR(range [; guess])",
        "ISBLANK(value)",
        "ISERR(value)",
        "ISERROR(value)",
        "ISEVEN(n)",
        "ISLOGICAL(value)",
        "ISNA(value)",
        "ISNUMBER(value)",
        "ISODD(n)",
        "ISTEXT(value)",
        "LARGE(range; k)",
        "LCM(n; ...)",
        "LEFT(text [; count])",
        "LEN(text)",
        "LN(n)",
        "LOG(n [; base])",
        "LOG10(n)",
        "LOWER(text)",
        "MATCH(key; range [; mode])",
        "MAX(value; ...)",
        "MAXIFS(data-range; criteria-range; criterion; ...)",
        "MEDIAN(value; ...)",
        "MID(text; start; count)",
        "MIN(value; ...)",
        "MINIFS(data-range; criteria-range; criterion; ...)",
        "MINUTE(time)",
        "MOD(n; divisor)",
        "MODE(value; ...)",
        "MONTH(date)",
        "MROUND(n; multiple)",
        "N(value)",
        "NA()",
        "NETWORKDAYS(start; end [; holidays])",
        "NOMINAL(effective-rate; periods)",
        "NOT(value)",
        "NOW()",
        "NPER(rate; payment; pv [; fv [; type]])",
        "NPV(rate; value; ...)",
        "ODD(n)",
        "OR(value; ...)",
        "PERCENTILE(range; k)",
        "PERMUT(n; k)",
        "PERMUTATIONA(n; k)",
        "PI()",
        "PMT(rate; periods; pv [; fv [; type]])",
        "POWER(n; exponent)",
        "PRODUCT(value; ...)",
        "PROPER(text)",
        "PV(rate; periods; payment [; fv [; type]])",
        "QUARTILE(range; quart)",
        "QUOTIENT(n; divisor)",
        "RADIANS(degrees)",
        "RANK(n; range [; order])",
        "REPLACE(text; start; count; replacement)",
        "REPT(text; count)",
        "RIGHT(text [; count])",
        "ROUND(n [; digits])",
        "ROUNDDOWN(n [; digits])",
        "ROUNDUP(n [; digits])",
        "ROW([reference])",
        "ROWS(range)",
        "RSQ(range-y; range-x)",
        "SEARCH(needle; text [; start])",
        "SEC(angle)",
        "SECOND(time)",
        "SIGN(n)",
        "SIN(angle)",
        "SINH(n)",
        "SLN(cost; salvage; life)",
        "SLOPE(range-y; range-x)",
        "SMALL(range; k)",
        "SQRT(n)",
        "STDEV(value; ...)",
        "STDEVP(value; ...)",
        "SUBSTITUTE(text; old; new [; occurrence])",
        "SUBTOTAL(code; range; ...)",
        "SUM(value; ...)",
        "SUMIF(criteria-range; criterion [; sum-range])",
        "SUMIFS(sum-range; criteria-range; criterion; ...)",
        "SUMPRODUCT(range; ...)",
        "SUMSQ(value; ...)",
        "SYD(cost; salvage; life; period)",
        "T(value)",
        "TAN(angle)",
        "TANH(n)",
        "TIME(hours; minutes; seconds)",
        "TIMEVALUE(text)",
        "TODAY()",
        "TRIM(text)",
        "TRUE()",
        "TRUNC(n [; digits])",
        "UNICHAR(code)",
        "UNICODE(text)",
        "UPPER(text)",
        "VALUE(text)",
        "VAR(value; ...)",
        "VARP(value; ...)",
        "VLOOKUP(key; range; column [; sorted])",
        "WEEKDAY(date [; type])",
        "WORKDAY(start; days [; holidays])",
        "XOR(value; ...)",
        "YEAR(date)",
    };
    const char *matches[sizeof functions / sizeof functions[0]];
    char query[64] = "";
    int i, n = 0, at;
    size_t len;
    if (!prompt(v, "Function name prefix (blank for all): ", query, sizeof query)) return 0;
    for (i = 0; i < (int)(sizeof functions / sizeof functions[0]); i++)
        if (!strncasecmp(functions[i], query, strlen(query))) matches[n++] = functions[i];
    if (!n) { strcpy(v->msg, "No matching functions"); return 0; }
    at = choose_value(v, "Insert function (semicolon separates arguments)", matches, n, 0);
    if (at < 0) return 0;
    len = strcspn(matches[at], "(");
    if (len + 3 > cap) return 0;
    memcpy(out, matches[at], len); strcpy(out + len, "()");
    return 1;
}

/* Shared guided choices for data operations.  Column indices are relative
 * to the selected rectangle, but labels use actual spreadsheet addresses. */
static int choose_column(View *v, const char *title, int first, int last)
{
    int i, n = last - first + 1, result;
    char **labels = xmalloc((size_t)n * sizeof *labels);
    for (i = 0; i < n; i++) {
        char address[32];
        cell_name(0, first + i, address);
        address[strcspn(address, "0123456789")] = 0;
        labels[i] = xmalloc(48);
        sprintf(labels[i], "Column %s", address);
    }
    result = choose_value(v, title, (const char *const *)labels, n, 0);
    for (i = 0; i < n; i++) free(labels[i]);
    free(labels);
    return result;
}

static int choose_delimiter(View *v, char *out)
{
    static const char *const labels[] = {"Comma (,)", "Semicolon (;)", "Tab"};
    static const char *const values[] = {"comma", "semicolon", "tab"};
    int k = choose_value(v, "CSV delimiter", labels, 3, !strcmp(out,"semicolon") ? 1 : !strcmp(out,"tab") ? 2 : 0);
    if (k < 0) return 0;
    strcpy(out, values[k]);
    return 1;
}

static int choose_header(View *v, int initial)
{
    static const char *const labels[] = {"Include first row in operation", "First row contains headings"};
    return choose_value(v, "First row", labels, 2, initial);
}

static int choose_operator(View *v, int contains)
{
    static const char *const labels[] = {"Equals (=)", "Does not equal (!=)", "Less than (<)",
        "Less than or equal (<=)", "Greater than (>)", "Greater than or equal (>=)", "Contains"};
    return choose_value(v, "Filter comparison", labels, contains ? 7 : 6, 0);
}

static int another_key(View *v, const char *title)
{
    static const char *const labels[] = {"Continue with these choices", "Add another key"};
    return choose_value(v, title, labels, 2, 0);
}

/* Keep the selected definition visible while choosing a management action.
 * The caller returns here after each operation, rebuilding the list because
 * editing styles can invalidate every pointer into styles.xml. */
static int manage_styles(View *v, char *selected, size_t cap)
{
    XmlTree *t = &v->b->styles;
    const char **names, *name, *parent;
    size_t i;
    int n = 0, at = 0, top = 0, h, j, k, action, width, direct;
    char label[512];
    if (!*selected) {
        name = named_ancestor(v->b, cell_style_name(v->b, v->sh, v->row, v->col), &direct);
        if (name && strlen(name) < cap) strcpy(selected, name);
    }
    names = xmalloc((t->count + 1) * sizeof *names);
    for (i = 0; i < t->count; i++)
        if ((name = named_style_at(t, i)) != NULL) {
            if (!strcmp(name, selected)) at = n;
            names[n++] = name;
        }
    for (;;) {
        dimensions(v);
        h = v->rows - 5;
        width = v->cols / 2;
        if (h < 2 || width < 15) { action = K_ESC; break; }
        if (at < top) top = at;
        if (at >= top + h) top = at - h + 1;
        if (top > n - h) top = n > h ? n - h : 0;
        colour(C_NORMAL);
        fputs("\033[2J\033[H\033[?25l", stdout);
        colour(C_BAR);
        print_text(" Manage named cell styles", v->cols, 1, 0);
        line(2); colour(C_BAR); print_text(" Style", width, 1, 0);
        print_text(" Parent", v->cols - width, 1, 0);
        for (j = 0; j < h && top + j < n; j++) {
            name = names[top+j];
            parent = NULL;
            for (i = 0; i < t->count; i++) {
                const char *candidate = named_style_at(t, i);
                if (candidate && !strcmp(candidate, name)) {
                    parent = xml_attr(&t->n[i], NS_STY "|parent-style-name");
                    break;
                }
            }
            printf("\033[%d;1H", j+3);
            colour(top+j == at ? C_SELECT : C_NORMAL);
            snprintf(label, sizeof label, " %s", name);
            print_text(label, width, 1, 0);
            snprintf(label, sizeof label, " %s", parent ? parent : "(default)");
            print_text(label, v->cols-width, 1, 0);
        }
        if (!n) { line(3); print_text("No named styles. Press N to create one.", v->cols, 1, 0); }
        line(v->rows-2); colour(C_MENU);
        print_text(" [N] New  [E] Edit  [R] Rename  [D] Duplicate", v->cols, 1, 0);
        line(v->rows-1); colour(C_MENU);
        print_text(" [P] Parent  [X] Delete  [Esc] Close", v->cols, 1, 0);
        line(v->rows); colour(C_BAR); print_text(suite_status_text(&v->status, v->msg), v->cols, 1, 0);
        fflush(stdout);
        k = key();
        if (k == K_MOUSE && (mb & 64)) k = mb & 1 ? K_DOWN : K_UP;
        if (k == K_MOUSE && !mrelease && !(mb & 35)) {
            if (my >= 3 && my < 3+h && top+my-3 < n) at = top+my-3;
            else if (my == v->rows-2) k = mx < 11 ? 'n' : mx < 21 ? 'e' : mx < 33 ? 'r' : 'd';
            else if (my == v->rows-1) k = mx < 14 ? 'p' : mx < 26 ? 'x' : K_ESC;
        }
        if (k == K_UP && at > 0) at--;
        else if (k == K_DOWN && at+1 < n) at++;
        else if (k == K_HOME) at = 0;
        else if (k == K_END && n) at = n-1;
        else if (k == K_PGUP) at = at > h ? at-h : 0;
        else if (k == K_PGDN && n) at = at+h < n ? at+h : n-1;
        else if (k == K_ESC || k == K_EOF) { action = k; break; }
        else if (k == 'n' || k == 'N') { action = K_NEW_STYLE; break; }
        else if (n && (k == 13 || k == 10 || k == 'e' || k == 'E' || k == 'r' || k == 'R' ||
                       k == 'd' || k == 'D' || k == 'p' || k == 'P' || k == 'x' || k == 'X')) {
            if (strlen(names[at]) >= cap) { strcpy(v->msg, "Style name too long"); continue; }
            strcpy(selected, names[at]);
            action = k == 'r' || k == 'R' ? K_RENAME_STYLE : k == 'd' || k == 'D' ? K_DUP_STYLE :
                k == 'p' || k == 'P' ? K_REPARENT_STYLE : k == 'x' || k == 'X' ? K_DELETE_STYLE : K_EDIT_STYLE;
            break;
        }
    }
    free(names);
    return action;
}

/* Common font presets are identical to the ones in Oddtext. Arbitrary font
 * families remain available through Custom; no system font catalogue needed. */
static int choose_font(View *v, int size, char *out, size_t cap)
{
    static const char *const fonts[] = {"Liberation Serif", "Liberation Sans", "Liberation Mono",
        "Times New Roman", "Arial", "Courier New", "Helvetica", "Palatino", "Bookman", "AvantGarde",
        "DejaVu Sans", "DejaVu Serif", "DejaVu Sans Mono", "Custom family..."};
    static const char *const sizes[] = {"8pt", "9pt", "10pt", "11pt", "12pt", "14pt", "16pt", "18pt",
        "20pt", "24pt", "28pt", "36pt", "48pt", "72pt", "Custom size..."};
    const char *const *labels = size ? sizes : fonts;
    int n = size ? sizeof sizes / sizeof *sizes : sizeof fonts / sizeof *fonts;
    int at = choose_value(v, size ? "Font size" : "Font family", labels, n, 0);
    char value[EDIT_MAX], *end;
    if (at < 0) return 0;
    if (at == n - 1) {
        value[0] = 0;
        if (!prompt(v, size ? "Point size (1-400): " : "Font family: ", value, sizeof value) || !*value)
            return 0;
        if (size) {
            strtod(value, &end);
            if (end != value && !*end && strlen(value) + 2 < sizeof value) strcat(value, "pt");
        }
    } else snprintf(value, sizeof value, "%s", labels[at]);
    if (strlen(value) + 6 > cap) return 0;
    snprintf(out, cap, "%s=%s", size ? "size" : "font", value);
    return 1;
}

/* Number formats and colour specifications are generated by the UI, not
 * entered as internal command strings. The engine still serves the CLI. */
static int choose_number(View *v, char *out, size_t cap, int staged)
{
    static const char *const kinds[] = {"Number (1,234.50)", "Currency ($1,234.50)",
        "Percentage (12.50%)", "Date (2026-12-31)", "General (automatic precision)"};
    static const char *const prefix[] = {"number", "currency", "percent"};
    const char *labels[16];
    char samples[16][96], num[64];
    int kind, d, i, at = 0;
    if (staged) {
        static const char *const actions[] = {"Leave unchanged", "Choose number format..."};
        i = choose_value(v, "Number format", actions, 2, 1);
        if (i < 0) return 0;
        if (!i) { *out = 0; return 1; }
    }
    if (!strncmp(out, "currency=", 9)) at = 1;
    else if (!strncmp(out, "percent=", 8)) at = 2;
    else if (!strcmp(out, "date")) at = 3;
    else if (!strcmp(out, "general")) at = 4;
    kind = choose_value(v, "Number format - category", kinds, 5, at);
    if (kind < 0) return 0;
    if (kind >= 3) { snprintf(out, cap, "%s", kind == 3 ? "date" : "general"); return 1; }
    for (i = 0; i < 16; i++) {
        snprintf(num, sizeof num, "%.*f", i, kind == 2 ? 12.5 : 234.5);
        snprintf(samples[i], sizeof samples[i], "%2d decimal places   %s%s%s%s", i,
                 kind == 1 ? "$" : "", kind == 2 ? "" : "1,", num, kind == 2 ? "%" : "");
        labels[i] = samples[i];
    }
    at = 2;
    if (!strncmp(out, prefix[kind], strlen(prefix[kind])) && strchr(out, '=')) {
        i = atoi(strchr(out, '=') + 1);
        if (i >= 0 && i <= 15) at = i;
    }
    d = choose_value(v, "Number format - decimal places and example", labels, 16, at);
    if (d < 0) return 0;
    snprintf(out, cap, "%s=%d", prefix[kind], d);
    return 1;
}

static int choose_colour(View *v, int background, char *out, size_t cap, int staged)
{
    static const char *const names[] = {"Black", "Red", "Green", "Yellow", "Blue", "Magenta", "Cyan", "White",
        "Grey", "Dark red", "Dark green", "Dark blue", "Orange", "Purple"};
    static const int rgb[] = {0x000000, 0xff0000, 0x00ff00, 0xffff00, 0x0000ff, 0xff00ff, 0x00ffff, 0xffffff,
        0x808080, 0x800000, 0x008000, 0x000080, 0xffa500, 0x800080};
    const char *labels[18];
    int swatches[18], n = 0, i, at, offset = 0, custom, transparent = -1;
    char display[14][48], input[32];
    CellStyle st;
    int current;
    cell_style(v->b, v->sh, v->row, v->col, &st);
    current = staged ? -1 : (background ? st.bg : st.fg);
    if (*out && out[3] == '#') current = (int)strtol(out + 4, NULL, 16);
    if (staged) { labels[n] = "Leave unchanged"; swatches[n++] = -1; offset = 1; }
    at = 0;
    for (i = 0; i < 14; i++) {
        snprintf(display[i], sizeof display[i], "%-14s #%06X", names[i], rgb[i]);
        labels[n] = display[i]; swatches[n] = rgb[i];
        if (rgb[i] == current) at = n;
        n++;
    }
    if (background) {
        transparent = n; labels[n] = "Transparent (no fill)"; swatches[n++] = -1;
        if (current < 0 || !strcmp(out, "bg=transparent")) at = transparent;
    }
    custom = n; labels[n] = "Custom RGB..."; swatches[n++] = -1;
    i = choose_value_swatch(v, background ? "Background colour" : "Text colour", labels, n, at, swatches);
    if (i < 0) return 0;
    if (staged && i == 0) { *out = 0; return 1; }
    if (i == transparent) snprintf(out, cap, "bg=transparent");
    else if (i == custom) {
        snprintf(input, sizeof input, "#%06X", current < 0 ? 0 : current & 0xffffff);
        for (;;) {
            if (!prompt(v, "Custom colour (#RRGGBB): ", input, sizeof input)) return 0;
            if (strlen(input) == 7 && input[0] == '#' && strspn(input + 1, "0123456789abcdefABCDEF") == 6) break;
            if (!prompt(v, "Invalid RGB; enter #RRGGBB: ", input, sizeof input)) return 0;
            if (strlen(input) == 7 && input[0] == '#' && strspn(input + 1, "0123456789abcdefABCDEF") == 6) break;
        }
        snprintf(out, cap, "%s=%s", background ? "bg" : "fg", input);
    } else snprintf(out, cap, "%s=#%06X", background ? "bg" : "fg", rgb[i-offset]);
    return 1;
}

/* Stage formatting edits without modifying the workbook. Unchanged fields
 * are deliberately not written: inherited styles and mixed selections survive. */
#define FMT_FIELDS 14
#define FMT_LEN (EDIT_MAX + 8)
typedef struct { char value[FMT_FIELDS][FMT_LEN]; } FormatDraft;

/* Resolve a staged property without mutating the XML. Automatic style IDs
 * are implementation details; display their role rather than a long ID. */
static void format_preview(View *v, const FormatDraft *draft, const char *named,
                           int row, int col, int field, char *value, size_t cap,
                           char *status, size_t status_cap)
{
    static const char *const groups[] = {NULL, NULL, "text-properties", "text-properties", "text-properties",
        "text-properties", "text-properties", "paragraph-properties", "table-cell-properties", "table-cell-properties",
        "table-cell-properties", "text-properties", "table-cell-properties", NULL};
    static const char *const keys[] = {NULL, NULL, NS_FO "|font-family", NS_FO "|font-size", NS_FO "|font-weight",
        NS_FO "|font-style", NS_STY "|text-underline-style", NS_FO "|text-align", NS_STY "|vertical-align",
        NS_FO "|wrap-option", NS_FO "|border", NS_FO "|color", NS_FO "|background-color", NULL};
    Book *b = v->b;
    const char *style = named ? named : cell_style_name(b, v->sh, row, col);
    const char *source = NULL, *current = NULL, *parent, *origin = "default";
    XmlTree *tree;
    XmlNode *node;
    char group[80];
    int direct, automatic = 0, reset;
    if (!named && !strncmp(draft->value[0], "style=", 6))
        style = draft->value[0] + 6;
    else if (!named && draft->value[1][0])
        style = named_ancestor(b, style, &direct);
    if (field == 0) {
        current = named_ancestor(b, style, &direct);
        snprintf(value, cap, "%s", current ? current : "(default)");
        snprintf(status, status_cap, "%s", direct ? "direct" : "named");
        return;
    }
    value[0] = status[0] = 0;
    if (field == 1) return;
    reset = !strncmp(draft->value[field], "inherit=", 8);
    node = lookup_cell_style(b, style, &tree);
    if (node && node->parent != NO_NODE)
        automatic = !strcmp(tree->n[node->parent].name, O("automatic-styles"));
    if (groups[field]) snprintf(group, sizeof group, "%s|%s", NS_STY, groups[field]);
    if (reset && node && (named || automatic)) {
        parent = xml_attr(node, NS_STY "|parent-style-name");
        style = parent;
        automatic = 0;
    }
    current = style_property_source(b, style, groups[field] ? group : NULL,
        field == 13 ? NS_STY "|data-style-name" : keys[field], &source);
    if (source) {
        origin = "inherited";
        if (!reset && style && !strcmp(source, style)) {
            if (named) origin = "local";
            else if (automatic) origin = "override";
        }
    }
    if (field == 13) number_style_summary(b, current, value, cap);
    else snprintf(value, cap, "%s", current ? current : "(not specified)");
    if (source && strcmp(origin, "override"))
        snprintf(status, status_cap, "%s: %.32s", origin, source);
    else snprintf(status, status_cap, "%s", origin);
}

static int choose_format(View *v, FormatDraft *draft, const char *named)
{
    static const char *const fields[] = {"Named style", "Clear direct formatting", "Font family", "Font size",
        "Weight", "Slant", "Underline", "Horizontal alignment", "Vertical alignment", "Wrap text", "Border",
        "Text colour", "Background colour", "Number format"};
    static const char *const options[][4] = {
        {NULL}, {"Leave unchanged", "Clear direct formatting", NULL}, {NULL}, {NULL},
        {"Leave unchanged", "Bold", "Normal", NULL}, {"Leave unchanged", "Italic", "Roman", NULL},
        {"Leave unchanged", "Underline", "No underline", NULL}, {"Leave unchanged", "Left", "Centre", "Right"},
        {"Leave unchanged", "Top", "Middle", "Bottom"}, {"Leave unchanged", "Wrap", "Do not wrap", NULL},
        {"Leave unchanged", "Border", "No border", NULL}
    };
    static const char *const specs[][4] = {
        {NULL}, {"", "clear-direct", NULL}, {NULL}, {NULL}, {"", "bold", "normal", NULL},
        {"", "italic", "roman", NULL}, {"", "underline", "no-underline", NULL},
        {"", "left", "center", "right"}, {"", "top", "middle", "bottom"}, {"", "wrap", "nowrap", NULL},
        {"", "border", "no-border", NULL}
    };
    char display[FMT_FIELDS + 2][160], input[EDIT_MAX], *value;
    const char *labels[FMT_FIELDS + 2];
    static const char *const resets[] = {NULL, NULL, "font", "size", "weight", "slant", "underline", "align", "vertical", "wrap", "border", "fg", "bg", "number"};
    char caption[160], status[64], summary[96], other[96], other_status[64];
    int first = named ? 2 : 0, i, n = FMT_FIELDS - first, at = 0, k, count;
    int r0, c0, r1, c1, r, c, mixed, mixed_source, large;
    bounds(v, &r0, &c0, &r1, &c1);
    /* Avoid walking millions of cells on a 486. Large selections explicitly
     * report that uniformity was not checked, rather than assuming it. */
    large = !named && (double)(r1-r0+1)*(c1-c0+1) > 256;
    memset(draft, 0, sizeof *draft);
    for (;;) {
        for (i = first; i < FMT_FIELDS; i++) {
            format_preview(v, draft, named, v->row, v->col, i,
                           summary, sizeof summary, status, sizeof status);
            mixed = mixed_source = 0;
            if (!named && !large && i != 1) {
                for (r = r0; r <= r1 && !mixed; r++) {
                    for (c = c0; c <= c1 && !mixed; c++) {
                        if (r == v->row && c == v->col) continue;
                        format_preview(v, draft, named, r, c, i,
                                       other, sizeof other, other_status, sizeof other_status);
                        if (strcmp(summary, other)) mixed = 1;
                        if (strcmp(status, other_status)) mixed_source = 1;
                    }
                }
            }
            if (i != 1 && large) {
                strcpy(summary, "(large selection: not checked)");
                strcpy(status, "unknown");
            } else if (mixed) {
                strcpy(summary, "(mixed values)");
                strcpy(status, "mixed");
            } else if (mixed_source) strcpy(status, "mixed sources");
            if (i >= 2 && !strncmp(draft->value[i], "inherit=", 8))
                snprintf(display[i-first], sizeof display[0], "%-23s [inherit -> %s] %.55s", fields[i], status, summary);
            else if (draft->value[i][0])
                snprintf(display[i-first], sizeof display[0], "%-23s [pending] %.80s", fields[i], draft->value[i]);
            else if (i != 1)
                snprintf(display[i-first], sizeof display[0], "%-23s [%s] %.55s", fields[i], status, summary);
            else snprintf(display[i-first], sizeof display[0], "%s", fields[i]);
            labels[i-first] = display[i-first];
        }
        labels[n] = "[ OK - Apply changes ]";
        labels[n+1] = "[ Cancel ]";
        snprintf(caption, sizeof caption, "%s - %s", named ? "Named style properties" : "Cell Properties", named ? named : large ? "large selection" : (r0 != r1 || c0 != c1) ? "selection" : "values and sources");
        at = choose_value(v, caption, labels, n+2, at);
        if (at < 0 || at == n+1) return 0;
        if (at == n) return 1;
        i = at + first;
        value = draft->value[i];
        if (i >= 2) {
            static const char *const actions[] = {"Set explicit value...", "Inherit (remove local override)", "Leave unchanged"};
            k = choose_value(v, fields[i], actions, 3, 0);
            if (k < 0) continue;
            if (k == 1) { snprintf(value, FMT_LEN, "inherit=%s", resets[i]); continue; }
            if (k == 2) { *value = 0; continue; }
        }
        if (i == 0) {
            static const char *const style_actions[] = {"Leave unchanged", "Choose named style..."};
            k = choose_value(v, fields[i], style_actions, 2, 0);
            if (k == 0) *value = 0;
            else if (k == 1 && pick_style(v, input, sizeof input)) snprintf(value, FMT_LEN, "style=%s", input);
        } else if (i == 2 || i == 3) {
            choose_font(v, i == 3, value, FMT_LEN);
        } else if (i <= 10) {
            for (count = 0; count < 4 && options[i][count]; count++);
            k = choose_value(v, fields[i], options[i] + (i >= 2), count - (i >= 2), 0);
            if (k >= 0) strcpy(value, specs[i][k + (i >= 2)]);
        } else {
            if (i == 13) choose_number(v, value, FMT_LEN, 0);
            else choose_colour(v, i == 12, value, FMT_LEN, 0);
        }
    }
}

/* Roll back the complete staged operation if any property fails. The same
 * snapshot becomes a single undo record on success. */
static int apply_format_draft(View *v, FormatDraft *draft, const char *name,
                             int r0, int c0, int r1, int c1, Snap *snap)
{
    Book *b = v->b;
    XmlTree styles = {0};
    int i, changed = 0, dirty = b->dirty, styles_dirty = b->styles_dirty;
    char error[512];
    if (name && (!snap->styles || !tree_parse(&styles, 0, "styles.xml", snap->styles, snap->ns) || styles.limited)) {
        tree_free(&styles); return 0;
    }
    for (i = 0; i < FMT_FIELDS; i++) {
        if (!draft->value[i][0]) continue;
        if (!(name ? named_style_change(b, name, NULL, draft->value[i]) :
            cell_format_range(b, v->sh, r0, c0, r1, c1, draft->value[i]))) {
            snprintf(error, sizeof error, "%s", error_msg);
            book_parse(b, snap->xml, snap->n);
            if (name) { tree_free(&b->styles); b->styles = styles; memset(&styles, 0, sizeof styles); }
            b->dirty = dirty; b->styles_dirty = styles_dirty;
            snprintf(v->msg, sizeof v->msg, "%s", error);
            tree_free(&styles);
            return 0;
        }
        changed = 1;
    }
    tree_free(&styles);
    return changed;
}

/* Separators are visual only: keyboard indices still refer to commands. */
static int menu_gap(int group, int i)
{
    return (group == 0 && (i == 4 || i == 6 || i == 8 || i == 12)) || (group == 1 && (i == 3 || i == 5 || i == 11 ||
            i == 15 || i == 18 || i == 22)) ||
        (group == 3 && (i == 7 || i == 10 || i == 15)) || (group == 4 && (i == 2 || i == 4 ||
                i == 7)) ||
        (group == 5 && (i == 3 || i == 4 || i == 7)) || (group == 6 && i == 3);
}

static void menu_label(const char *label, int width, int hot)
{
    int i;
    for (i = 0; i < width; i++) {
        if (!*label) {
            putchar(' ');
            continue;
        }
        if (hot && tolower((unsigned char)*label) == hot) {
            printf("\033[4m%c\033[24m", *label++);
            hot = 0;
        } else
            putchar(*label++);
    }
}

static int menu(View *v, int group)
{
    int i, k, at = 0, n, x, w, h, top = 0, y, j, need, labelw, keyw, hit[64], gap, oldgroup = -1, oldtop = -1, oldat = -1, oldj = 0, full,
        repaint;
    const Item *items;
    CellStyle state;
    char lab[80], shortcut[24], *z;
    cell_style(v->b, v->sh, v->row, v->col, &state);
    for (; ;) {
        items = groups[group];
        for (n = 0; items[n].label; n++);
        if (v->rows < 7 || v->cols < 12)
            return K_ESC;
        labelw = keyw = 0;
        for (i = 0; i < n; i++) {
            snprintf(lab, sizeof lab, "%s", items[i].label);
            z = strstr(lab, "  ");
            if (z)
                *z = 0;
            binding_label(items[i].key, shortcut, sizeof shortcut);
            if ((int) strlen(lab) > labelw)
                labelw = strlen(lab);
            if ((int) strlen(shortcut) > keyw)
                keyw = strlen(shortcut);
        }
        /* Match Oddtext: border, three-column marker gutter, label,
         * two-column shortcut gap, shortcut, padding, border. */
        w = labelw + keyw + 8;
        if (w > v->cols)
            w = v->cols;
        labelw = w - keyw - 8;
        if (labelw < 4) {
            keyw = 0;
            labelw = w - 8;
        }
        x = 1;
        for (i = 0; i < group; i++)
            x += (int) strlen(menus[i]) + 2;
        if (x + w - 1 > v->cols)
            x = v->cols - w + 1;
        h = v->rows - 5;
        if (h > 62)
            h = 62;
        if (at < top)
            top = at;
        for (; ;) {
            need = 0;
            for (i = top; i <= at; i++)
                need += 1 + (i > top && menu_gap(group, i));
            if (need <= h)
                break;
            top++;
        }
        /* The grid is already visible on entry. Restore it only when
         * changing overlays, not when walking a menu. */
        j = 0;
        for (i = top; i < n && j < h; i++) {
            gap = i > top && menu_gap(group, i);
            if (gap && j + 1 >= h)
                break;
            j += 1 + gap;
        }
        repaint = oldgroup >= 0 && (oldgroup != group || j < oldj);
        full = oldgroup != group || oldtop != top || repaint;
        if (repaint)
            redraw_active(v, group);
        else if (oldgroup != group)
            activate_tab(group, v->cols);
        if (full)
            rule(x, 3, w, 'l', 'k');
        y = 4;
        j = 0;
        for (i = top; i < n && j < h; i++) {
            gap = i > top && menu_gap(group, i);
            if (gap && j + 1 >= h)
                break;
            if (gap) {
                if (full)
                    rule(x, y, w, 't', 'u');
                y++;
                hit[j++] = -1;
            }
            hit[j++] = i;
            if (!full && (at == oldat || (i != at && i != oldat))) {
                y++;
                continue;
            }
            printf("\033[%d;%dH", y++, x);
            colour(C_MENU);
            art('x', 1);
            colour(i == at ? C_MENU_SEL : C_MENU);
            putchar(' ');
            fputs(appearance_pip((items[i].key == K_FORMAT_BOLD && state.bold) || (items[i].key == K_FORMAT_ITALIC && state.italic) || (items[i].key == K_UNDERLINE && state.underline) || (items[i].key == K_WRAP_TOGGLE && state.wrap) || (items[i].key == K_MOUSE_TOGGLE && mouse_on) || (items[i].key == K_FREEZE && (v->freeze_r || v->freeze_c)) || (items[i].key == K_FILTER && filtered(v)) || (items[i].key == K_NATIVE_FILTER && v->native_filter), wcwidth((wchar_t) 0x2022) == 1), stdout);
            putchar(' ');
            snprintf(lab, sizeof lab, "%s", items[i].label);
            z = strstr(lab, "  ");
            if (z)
                *z = 0;
            menu_label(lab, labelw, items[i].hot);
            fputs("  ", stdout);
            binding_label(items[i].key, shortcut, sizeof shortcut);
            if (keyw)
                printf("%*s", keyw, shortcut);
            putchar(' ');
            colour(C_MENU);
            art('x', 1);
        }
        if (full) {
            rule(x, y, w, 'm', 'j');
            if (i < n || top > 0) {
                printf("\033[%d;%dH", y, x + 2);
                colour(C_MENU);
                fputs(i < n ? " v more " : " ^ more ", stdout);
            }
        }
        printf("\033[0m");
        fflush(stdout);
        oldat = at;
        oldtop = top;
        oldgroup = group;
        oldj = j;
        k = key();
        if (k == K_MOUSE && (mb&64))
            k = mb&1 ? K_DOWN : K_UP;
        if (k == K_UP)
            at = (at + n - 1) % n;
        else if (k == K_DOWN)
            at = (at + 1) % n;
        else if (k == K_LEFT || k == K_RIGHT) {
            group = (group + (k == K_LEFT ? 7 : 1)) % 8;
            at = top = 0;
        } else if (k == '\r' || k == '\n')
            return items[at].key;
        else if (k == K_HOME)
            at = 0;
        else if (k == K_END)
            at = n - 1;
        else if (k == K_PGUP)
            at = at > h ? at - h : 0;
        else if (k == K_PGDN)
            at = at + h < n ? at + h : n - 1;
        else if (k >= 32 && k < 127) {
            for (i = 0; i < n; i++)
                if (items[i].hot == tolower(k))
                    return items[i].key;
        } else if (k == K_MOUSE && !mrelease && !(mb&96)) {
            if (my >= 4 && my < 4 + j && mx > x && mx < x + w - 1) {
                if (hit[my - 4] >= 0)
                    return items[hit[my - 4]].key;
            } else if (my == 2) {
                need = 1;
                for (i = 0; i < 8; i++) {
                    w = strlen(menus[i]) + 2;
                    if (mx >= need && mx < need + w) {
                        if (i == group)
                            return K_ESC;
                        group = i;
                        at = top = 0;
                        break;
                    }
                    need += w;
                }
            } else if (my == 4 + j && mx >= x && mx < x + w) {
                if (i < n)
                    at = at + h < n ? at + h : n - 1;
                else if (top > 0)
                    at = at > h ? at - h : 0;
            } else
                return K_ESC;
        } else if (k == K_F1)
            return ALT('?');
        else if (k == K_ESC || k == K_EOF || k == K_RESIZE)
            return k;
        else {
            int action = mapped_key(k);
            if (action >= ALT('a') && action <= ALT('z')) {
                const char *m = strchr(mnemonics, action - ALT(0));
                if (m) {
                    if (group == (int)(m - mnemonics))
                        return K_ESC;
                    group = (int)(m - mnemonics);
                    at = top = 0;
                }
            } else if (action == K_F1)
                return K_ESC;
        }
    }
}

/* Return 0=OK/discard, 1=save, 2=cancel. Cancel is first and focused. */
static int confirm(View *v, const char *title, const char *message, int save)
{
    ConfirmButtons buttons;
    int at = 0, w, x, y, h, i, k, hit, oldrows = 0, oldcols = 0, fresh;
    for (;;) {
        dimensions(v);
        fresh = v->rows != oldrows || v->cols != oldcols;
        if (fresh)
            redraw(v);
        oldrows = v->rows;
        oldcols = v->cols;
        w = v->cols - 2;
        if (w > 60)
            w = 60;
        h = v->rows < 11 ? v->rows - 2 : 9;
        if (h < 6)
            return 2;
        x = (v->cols - w) / 2 + 1;
        y = (v->rows - h) / 2 + 1;
        if (!appearance_confirm_buttons(&buttons, x, w, save))
            return 2;
        if (fresh) {
            printf("\033[%d;%dH", y, x);
            colour(C_DIALOG_BORDER);
            art('l', 1); art('q', w - 2); art('k', 1);
            for (i = 1; i < h - 1; i++) {
                printf("\033[%d;%dH", y + i, x);
                colour(C_DIALOG_BORDER);
                art('x', 1);
                colour(C_DIALOG);
                print_text("", w - 2, 1, 0);
                colour(C_DIALOG_BORDER);
                art('x', 1);
            }
            printf("\033[%d;%dH", y + 1, x + 2);
            colour(C_DIALOG_HEAD);
            print_text(title, w - 4, 0, 0);
            printf("\033[%d;%dH", y + 2, x + 2);
            colour(C_DIALOG);
            print_text(message, w - 4, 0, 0);
            printf("\033[%d;%dH", y + h - 1, x);
            colour(C_DIALOG_BORDER);
            art('m', 1); art('q', w - 2); art('j', 1);
        }
        for (i = 0; i < buttons.count; i++) {
            printf("\033[%d;%dH", y + h - 2, buttons.x[i] - 1);
            colour(C_DIALOG_ACCENT);
            fputs(i == at ? ">" : " ", stdout);
            colour(i == at ? C_BUTTON_SEL : C_BUTTON);
            fputs(buttons.label[i], stdout);
        }
        fflush(stdout);
        k = key();
        if (k == K_ESC || k == K_EOF || k == 'c' || k == 'C')
            return 2;
        if (k == 9 || k == K_RIGHT || k == K_DOWN)
            at = (at + 1) % buttons.count;
        else if (k == K_BTAB || k == K_LEFT || k == K_UP)
            at = (at + buttons.count - 1) % buttons.count;
        else if (k == 'o' || k == 'O' || (!save && (k == 'y' || k == 'Y')) ||
            (save && (k == 'd' || k == 'D')))
            return 0;
        else if (save && (k == 's' || k == 'S' || k == 'y' || k == 'Y'))
            return 1;
        else if (k == '\r' || k == '\n' || k == ' ')
            return at == 0 ? 2 : at - 1;
        else if (k == K_MOUSE && !mrelease && !(mb & 96) && my == y + h - 2) {
            hit = appearance_confirm_hit(&buttons, mx);
            if (hit >= 0)
                return hit == 0 ? 2 : hit - 1;
        }
    }
}

/* Fill is a single XML transaction and preserves the user's clipboard. */
static void cut_range(View *v)
{
    int r0, c0, r1, c1;
    bounds(v, &r0, &c0, &r1, &c1);
    if (filtered(v)) {
        strcpy(v->msg, "Clear filter before cutting");
        return;
    }
    if ((double)(r1 - r0 + 1)*(c1 - c0 + 1) > 256 || book_bytes(v->b) > HISTORY_BYTES) {
        strcpy(v->msg, "Cut limited to 256 cells in an undoable workbook");
        return;
    }
    if (!copy_shared(v, 2)) {
        Buf text = {0}, cell = {0}, rich = {0};
        char id[64];
        int r, c, ok;
        for (r = r0; r <= r1; r++)
            for (c = c0; c <= c1; c++) {
                if (r != r0 || c != c0) str(&text, c == c0 ? "\n" : "\t");
                cell_display(v->b, v->sh, r, c, &cell);
                tsv_field(&text, cell.s ? cell.s : "");
                free(cell.s); memset(&cell, 0, sizeof cell);
            }
        ok = officeclip_put(OFFCLIP_TEXT, &text, &rich, id);
        free(text.s);
        if (!ok) { snprintf(v->msg, sizeof v->msg, "%s", error_msg); return; }
        clip_free(v);
        strcpy(v->clip_id, id);
    }
    v->cut_xml = xn(v->b->tree.raw[0], v->b->tree.len[0]);
    v->cut_sh = v->sh;
    v->cut_r0 = r0;
    v->cut_c0 = c0;
    v->cut_r1 = r1;
    v->cut_c1 = c1;
    v->selecting = 0;
    strcpy(v->msg, "Cut pending: move to destination and Paste; Esc cancels");
}

static void paste_cut(View *v)
{
    Snap snap;
    int r, c, nr = v->cut_r1 - v->cut_r0 + 1, nc = v->cut_c1 - v->cut_c0 + 1, overwrite = 0;
    if (v->sh != v->cut_sh || filtered(v)) {
        strcpy(v->msg, "Cut/Paste moves within the original unfiltered sheet");
        return;
    }
    if (strcmp(v->cut_xml, v->b->tree.raw[0])) {
        clip_free(v);
        strcpy(v->msg, "Cut cancelled: workbook changed");
        return;
    }
    if (v->row > ROWMAX - nr || v->col > COLMAX - nc) {
        strcpy(v->msg, "Move outside sheet");
        return;
    }
    for (r = v->row; r < v->row + nr && !overwrite; r++)
        for (c = v->col; c < v->col + nc; c++) {
            Cell *cell = book_cell(v->b, v->sh, r, c, NULL);
            if (r >= v->cut_r0 && r <= v->cut_r1 && c >= v->cut_c0 && c <= v->cut_c1)
                continue;
            if (cell && (*cell->text || cell_attr(v->b, cell, O("value-type")) || cell_attr(v->b, cell,
                        T("formula")))) {
                overwrite = 1;
                break;
            }
        }
    if (overwrite && confirm(v, "Replace destination cells?", "Existing destination contents will be replaced.",
            0) != 0)
        return;
    snap_make(&snap, v);
    if (book_move_range(v->b, v->sh, v->cut_r0, v->cut_c0, v->cut_r1, v->cut_c1, v->row, v->col)) {
        hist_commit(&v->undo, &snap);
        hist_clear(&v->redo);
        clip_free(v);
        v->selecting = 0;
        strcpy(v->msg, "Cells moved");
    } else {
        snap_free(&snap);
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
    }
}

static void clear_contents(View *v)
{
    int r0, c0, r1, c1;
    Snap snap;
    if (filtered(v)) {
        strcpy(v->msg, "Clear filter before clearing a range");
        return;
    }
    if (book_bytes(v->b) > HISTORY_BYTES) {
        strcpy(v->msg, "Workbook too large for undoable range clear");
        return;
    }
    bounds(v, &r0, &c0, &r1, &c1);
    if (v->selecting && confirm(v, "Clear selected contents?", "Cell formatting will be retained.", 0) != 0)
        return;
    snap_make(&snap, v);
    if (book_clear_range(v->b, v->sh, r0, c0, r1, c1)) {
        hist_commit(&v->undo, &snap);
        hist_clear(&v->redo);
        v->selecting = 0;
        strcpy(v->msg, "Cell contents cleared");
    } else {
        snap_free(&snap);
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
    }
}

static void fill(View *v, int axis)
{
    int r0 = v->row, r1 = v->row, c0 = v->col, c1 = v->col, r, c, n = 0, i, ok = 1, dirty = v->b->dirty;
    Snap snap;
    char **inputs, **styles;
    Buf out = {0}, shift = {0}, spec = {0};
    const char *val;
    Cell *cell;
    double result;
    if (!v->selecting) {
        strcpy(v->msg, "Select a range first");
        return;
    }
    if (filtered(v)) {
        strcpy(v->msg, "Clear filter before filling ranges");
        return;
    }
    bounds(v, &r0, &c0, &r1, &c1);
    if ((axis ? c0 == c1 : r0 == r1) || (double)(r1 - r0 + 1)*(c1 - c0 + 1) > 256 ||
        book_bytes(v->b) > HISTORY_BYTES) {
        strcpy(v->msg, "Fill requires 2 to 256 cells and undoable workbook");
        return;
    }
    inputs = xmalloc(256*sizeof *inputs);
    styles = xmalloc(256*sizeof *styles);
    for (i = 0; i < (axis ? r1 - r0 + 1 : c1 - c0 + 1); i++) {
        r = r0 + (axis ? i : 0);
        c = c0 + (axis ? 0 : i);
        cell = book_cell(v->b, v->sh, r, c, NULL);
        if (!cell_simple(v->b, cell)) {
            ok = 0;
            break;
        }
        cell_input(v->b, v->sh, r, c, &out);
        val = cell_attr(v->b, cell, T("formula"));
        if (val) {
            if (formula_result(v->b, v->sh, r, c, &result, NULL, 0) != E_OK) {
                ok = 0;
                break;
            }
            free(out.s);
            memset(&out, 0, sizeof out);
            str(&out, val);
        } else if (cell && *cell->text && (!cell_attr(v->b, cell, O("value-type")) || !strcmp(cell_attr(v->b, cell,
                        O("value-type")), "string"))) {
            free(out.s);
            memset(&out, 0, sizeof out);
            str(&out, "'");
            str(&out, cell->text);
        }
        inputs[n] = xs(out.s ? out.s : "");
        free(out.s);
        memset(&out, 0, sizeof out);
        val = cell_style_name(v->b, v->sh, r, c);
        styles[n++] = xs(val ? val : "");
    }
    if (!ok)
        strcpy(v->msg, "Fill source contains unsupported cell");
    else {
        snap_make(&snap, v);
        for (r = r0; r <= r1 && ok; r++)
            for (c = c0; c <= c1 && ok; c++) {
                if (axis ? c == c0 : r == r0)
                    continue;
                i = axis ? r - r0 : c - c0;
                val = inputs[i];
                if (!strncmp(val, "of:=", 4) || !strncmp(val, "osof:=", 6)) {
                    if (!formula_shift(val, axis ? 0 : r - r0, axis ? c - c0 : 0, 0, &shift)) {
                        err("Unsupported formula relocation");
                        ok = 0;
                        break;
                    }
                    val = shift.s;
                }
                ok = cell_edit(v->b, v->sh, r, c, val);
                free(shift.s);
                memset(&shift, 0, sizeof shift);
                if (ok) {
                    str(&spec, "style=");
                    str(&spec, styles[i]);
                    ok = cell_format_range(v->b, v->sh, r, c, r, c, spec.s);
                    free(spec.s);
                    memset(&spec, 0, sizeof spec);
                }
            }
        if (ok) {
            hist_commit(&v->undo, &snap);
            hist_clear(&v->redo);
            strcpy(v->msg, "Range filled");
        } else {
            snprintf(v->msg, sizeof v->msg, "Fill cancelled: %.450s", error_msg);
            book_parse(v->b, snap.xml, snap.n);
            v->b->dirty = dirty;
            snap_free(&snap);
        }
    }
    free(shift.s);
    free(out.s);
    for (i = 0; i < n; i++) {
        free(inputs[i]);
        free(styles[i]);
    }
    free(inputs);
    free(styles);
}

/* Search state survives Find Next/Previous, even after the range highlight clears. */
static int search_ignore_case, search_formulas, search_sheet = -1;
static int search_r0, search_c0, search_r1 = ROWMAX-1, search_c1 = COLMAX-1;

static const char *search_match(const char *text, const char *needle)
{
    size_t n = strlen(needle);
    if (!text) return NULL;
    if (!search_ignore_case) return strstr(text, needle);
    for (; *text; text++) if (!strncasecmp(text, needle, n)) return text;
    return NULL;
}

static int search_cell(Book *b, Cell *cell, const char *needle)
{
    return search_match(search_formulas ? cell_attr(b, cell, T("formula")) : cell->text, needle) != NULL;
}

static void search_scope(View *v, int *r0, int *c0, int *r1, int *c1)
{
    *r0 = *c0 = 0; *r1 = ROWMAX-1; *c1 = COLMAX-1;
    if (search_sheet == v->sh) {
        *r0 = search_r0; *c0 = search_c0; *r1 = search_r1; *c1 = search_c1;
    }
}

/* Search sparse rectangular runs without expanding repeated rows or cells. */
static void find_direction(View *v, const char *needle, int reverse)
{
    Sheet *s = &v->b->s[v->sh];
    size_t i, j;
    int r, c, br = -1, bc = -1, wr = -1, wc = -1;
    int r0,c0,r1,c1,lo,hi,left,right;
    Row *rr;
    Cell *cc;
    if (!*needle) { strcpy(v->msg, "No search text"); return; }
    search_scope(v, &r0,&c0,&r1,&c1);
    for (i = 0; i < s->n; i++) {
        rr = &s->rows[i];
        lo = rr->row > r0 ? rr->row : r0;
        hi = rr->row + rr->count - 1; if (hi > r1) hi = r1;
        if (lo > hi) continue;
        for (j = 0; j < rr->n; j++) {
            cc = &rr->cells[j];
            left = cc->col > c0 ? cc->col : c0;
            right = cc->col + cc->count - 1; if (right > c1) right = c1;
            if (left > right || !search_cell(v->b, cc, needle)) continue;
            r = reverse ? hi : lo; c = reverse ? right : left;
            if (wr < 0 || (reverse ? (r > wr || (r == wr && c > wc)) : (r < wr || (r == wr && c < wc)))) {
                wr = r; wc = c;
            }
            if (!reverse) {
                if (hi < v->row) continue;
                if (r < v->row) r = v->row;
                if (r == v->row && c <= v->col) {
                    if (v->col < right) c = v->col + 1;
                    else { r++; c = left; }
                }
                if (r > hi) continue;
            } else {
                if (lo > v->row) continue;
                if (r > v->row) r = v->row;
                if (r == v->row && c >= v->col) {
                    if (v->col > left) c = v->col - 1;
                    else { r--; c = right; }
                }
                if (r < lo) continue;
            }
            if (br < 0 || (reverse ? (r > br || (r == br && c > bc)) : (r < br || (r == br && c < bc)))) {
                br = r; bc = c;
            }
        }
    }
    if (br < 0) { br = wr; bc = wc; }
    if (br < 0) strcpy(v->msg, "Text not found");
    else { v->row = br; v->col = bc; v->selecting = 0; strcpy(v->msg, "Text found"); }
}

static void find_next(View *v, const char *needle) { find_direction(v, needle, 0); }
static void find_previous(View *v, const char *needle) { find_direction(v, needle, 1); }

static int replaceable(Book *b, Cell *cell, const char *needle)
{
    const char *type = cell_attr(b, cell, O("value-type"));
    return cell && cell_simple(b, cell) && !cell_attr(b, cell, T("formula")) &&
        (!type || !strcmp(type, "string")) && search_match(cell->text, needle);
}

/* Replace literal text only; stage the batch before modifying the workbook. */
static void replace_text(View *v, const char *needle)
{
    static const char *const modes[] = {"Current cell only", "All matches in search scope"};
    char replacement[EDIT_MAX] = "", message[80];
    struct { int r,c; char *value; } changes[256];
    int r0,c0,r1,c1,lo,hi,left,right,r,c,n=0,k,mode,ok=1,dirty;
    size_t i,j;
    Sheet *sheet = &v->b->s[v->sh];
    Cell *cell;
    Row *row;
    const char *p,*q;
    Buf out = {0};
    Snap snap;
    if (!*needle || book_bytes(v->b) > HISTORY_BYTES || filtered(v)) {
        strcpy(v->msg, "Find text first; clear filters; replacement must be undoable"); return;
    }
    if (!prompt(v, "Replace text with: ", replacement, sizeof replacement)) return;
    mode = choose_value(v, "Replace literal text", modes, 2, 0);
    if (mode < 0) return;
    search_scope(v,&r0,&c0,&r1,&c1);
    if (!mode) { r0=r1=v->row; c0=c1=v->col; }
    for (i=0; i<sheet->n && ok; i++) {
        row=&sheet->rows[i]; lo=row->row>r0?row->row:r0;
        hi=row->row+row->count-1; if (hi>r1) hi=r1;
        if (lo>hi) continue;
        for (j=0; j<row->n && ok; j++) {
            cell=&row->cells[j]; left=cell->col>c0?cell->col:c0;
            right=cell->col+cell->count-1; if (right>c1) right=c1;
            if (left>right || !replaceable(v->b,cell,needle)) continue;
            if ((double)(hi-lo+1)*(right-left+1)>256-n) {
                strcpy(v->msg,"Replacement limited to 256 matching cells"); ok=0; break;
            }
            str(&out,"'"); p=cell->text;
            while ((q=search_match(p,needle))!=NULL) {
                add(&out,p,q-p); str(&out,replacement); p=q+strlen(needle);
                if (out.n>=EDIT_MAX) break;
            }
            if (out.n<EDIT_MAX) str(&out,p);
            if (out.n>=EDIT_MAX) { strcpy(v->msg,"Replacement too long"); ok=0; break; }
            for (r=lo;r<=hi;r++) for (c=left;c<=right;c++) {
                changes[n].r=r; changes[n].c=c; changes[n++].value=xs(out.s);
            }
            free(out.s); memset(&out,0,sizeof out);
        }
    }
    if (ok && !n) strcpy(v->msg,"No matching editable text");
    if (ok && n && mode) {
        snprintf(message,sizeof message,"Replace text in %d cells?",n);
        if (confirm(v,"Replace all",message,0)!=0) ok=0;
    }
    if (ok && n) {
        dirty=v->b->dirty; snap_make(&snap,v);
        for (k=0;k<n && ok;k++) ok=cell_edit(v->b,v->sh,changes[k].r,changes[k].c,changes[k].value);
        if (ok) {
            hist_commit(&v->undo,&snap); hist_clear(&v->redo);
            snprintf(v->msg,sizeof v->msg,"Text replaced in %d cell%s",n,n==1?"":"s");
        } else {
            snprintf(v->msg,sizeof v->msg,"Replace cancelled: %.450s",error_msg);
            book_parse(v->b,snap.xml,snap.n); v->b->dirty=dirty; snap_free(&snap);
        }
    }
    for (k=0;k<n;k++) free(changes[k].value);
    free(out.s);
}

static void filter_range(View *v)
{
    int r0, c0, r1, c1, r, header = 1, match, cmp, shown = 0, n = 0, i, cols[8], kinds[8], numeric[8], any = 0, hit;
    char target[8][EDIT_MAX], *end;
    double wanted[8], value;
    unsigned char *hidden;
    Buf text = {0};
    Cell *cell;
    const char *type;
    if (v->native_filter) {
        strcpy(v->msg, "Clear native filter before applying a view filter");
        return;
    }
    bounds(v, &r0, &c0, &r1, &c1);
    if (!v->selecting || r1 - r0 > 99999) {
        strcpy(v->msg, "Select a range with up to 100000 rows");
        return;
    }
    for (;;) {
        i = choose_column(v, "Filter key column", c0, c1);
        if (i < 0) return;
        cols[n] = c0 + i;
        kinds[n] = choose_operator(v, 1);
        if (kinds[n] < 0) return;
        target[n][0] = 0;
        if (!prompt(v, "Compare with value: ", target[n], sizeof target[n])) return;
        n++;
        if (n == 8) break;
        i = another_key(v, "Filter criteria");
        if (i < 0) return;
        if (!i) break;
    }
    for (i = 0; i < n; i++) {
        errno = 0;
        wanted[i] = strtod(target[i], &end);
        numeric[i] = (*target[i] && !*end && !errno && wanted[i] <= DBL_MAX && wanted[i] >= -DBL_MAX);
        if (!numeric[i])
            numeric[i] = date_value(v->b, target[i], &wanted[i]);
    }
    if (n > 1) {
        static const char *const modes[] = {"All criteria (AND)", "Any criterion (OR)"};
        any = choose_value(v, "Combine criteria", modes, 2, 0);
        if (any < 0) return;
    }
    header = choose_header(v, 1);
    if (header < 0) return;
    hidden = xmalloc((size_t)(r1 - r0 + 1));
    memset(hidden, 0, (size_t)(r1 - r0 + 1));
    for (r = r0 + header; r <= r1; r++) {
        match = !any;
        for (i = 0; i < n; i++) {
            int kind = kinds[i];
            cell = book_cell(v->b, v->sh, r, cols[i], NULL);
            type = cell_attr(v->b, cell, O("value-type"));
            if (numeric[i] && kind != 6) {
                if (cell && (cell_attr(v->b, cell, T("formula")) || (type && strcmp(type, "string"))) && formula_eval(v->b,
                        v->sh, r, cols[i], &value, 0) == E_OK)
                    cmp = value > wanted[i] ? 1 : value < wanted[i] ? -1 : 0;
                else {
                    if (!any) { match = 0; break; }
                    continue;
                }
            } else {
                cell_display(v->b, v->sh, r, cols[i], &text);
                cmp = strcmp(text.s ? text.s : "", target[i]);
            }
            hit = kind == 0 ? cmp == 0 : kind == 1 ? cmp != 0 : kind == 2 ? cmp < 0 : kind == 3 ? cmp <= 0 : kind == 4 ? cmp > 0 : kind == 5 ? cmp >= 0 : strstr(text.s ? text.s : "", target[i]) != NULL;
            free(text.s);
            memset(&text, 0, sizeof text);
            if (any && hit) { match = 1; break; }
            if (!any && !hit) { match = 0; break; }
        }
        hidden[r - r0] = !match;
        if (match)
            shown++;
    }
    clear_filter(v);
    v->hidden = hidden;
    v->filter_first = r0;
    v->filter_last = r1;
    v->freeze_r = v->freeze_c = 0;
    v->selecting = 0;
    v->row = v->top = r0;
    snprintf(v->msg, sizeof v->msg, "Filter: %d matching rows (view only)", shown);
}

/* Equality filter from the active cell. Without a selection, infer a
 * contiguous block in that column; the first row stays visible as header. */
static void quick_filter(View *v)
{
    int r0, c0, r1, c1, r, shown = 0, match;
    double value, wanted;
    const char *target, *result;
    unsigned char *mask;
    Cell *cell;
    Buf text = {0};
    int numeric;
    if (v->native_filter) {
        strcpy(v->msg, "Clear native filter before applying a quick filter");
        return;
    }
    if (v->selecting)
        bounds(v, &r0, &c0, &r1, &c1);
    else {
        r0 = r1 = v->row;
        c0 = c1 = v->col;
        while (r0 > 0 && r1 - r0 < 99999) {
            cell = book_cell(v->b, v->sh, r0 - 1, v->col, NULL);
            if (!cell || (!*cell->text && !cell_attr(v->b, cell, O("value-type")) && !cell_attr(v->b, cell,
                        T("formula"))))
                break;
            r0--;
        }
        while (r1 < ROWMAX - 1 && r1 - r0 < 99999) {
            cell = book_cell(v->b, v->sh, r1 + 1, v->col, NULL);
            if (!cell || (!*cell->text && !cell_attr(v->b, cell, O("value-type")) && !cell_attr(v->b, cell,
                        T("formula"))))
                break;
            r1++;
        }
    }
    if (r0 >= v->row || r1 - r0 >= 100000) {
        strcpy(v->msg, "Quick filter: choose a data cell below a header (up to 100000 rows)");
        return;
    }
    if (formula_result(v->b, v->sh, v->row, v->col, &wanted, &target, 0) != E_OK) {
        strcpy(v->msg, "Invalid quick filter value");
        return;
    }
    cell = book_cell(v->b, v->sh, v->row, v->col, NULL);
    numeric = target == NULL && cell && (cell_attr(v->b, cell, O("value-type")) || cell_attr(v->b, cell,
            T("formula")));
    if (!numeric) {
        cell_display(v->b, v->sh, v->row, v->col, &text);
        target = text.s ? text.s : "";
    }
    mask = xmalloc((size_t)(r1 - r0 + 1));
    mask[0] = 0;
    for (r = r0 + 1; r <= r1; r++) {
        if (numeric) {
            cell = book_cell(v->b, v->sh, r, v->col, NULL);
            match = cell && (cell_attr(v->b, cell, O("value-type")) || cell_attr(v->b, cell, T("formula"))) &&
                formula_result(v->b, v->sh, r, v->col, &value, &result, 0) == E_OK && !result &&
                value == wanted;
        } else {
            Buf val = {0};
            cell_display(v->b, v->sh, r, v->col, &val);
            match = !strcmp(target, val.s ? val.s : "");
            free(val.s);
        }
        mask[r - r0] = !match;
        shown += match;
    }
    free(text.s);
    clear_filter(v);
    v->hidden = mask;
    v->filter_first = r0;
    v->filter_last = r1;
    v->freeze_r = v->freeze_c = 0;
    v->selecting = 0;
    v->top = r0;
    snprintf(v->msg, sizeof v->msg, "Quick filter: %d matching rows", shown);
}

/* Distinct-value checklist. Keep typed numeric/text/blank keys separate.
 * Hash lookups avoid scanning the entire distinct list for every row. */
#define FILTER_CHOICES 256
typedef struct {
    char *key, *label;
    int checked, count, id;
} FilterChoice;
static int choice_cmp(const void *a, const void *b)
{
    const FilterChoice *x = a, *y = b;
    int c = strcmp(x->label, y->label);
    return c ? c : strcmp(x->key, y->key);
}

static unsigned long choice_hash(const char *s)
{
    unsigned long h = 5381;
    while (*s)
        h = (h*33) ^ (unsigned char)*s++;
    return h;
}

static void filter_values(View *v)
{
    FilterChoice choices[FILTER_CHOICES];
    int slots[512], map[FILTER_CHOICES], n = 0, at = 0, top = 0, r0, c0, r1, c1, r, i, j, k, h, shown = 0, match,
        oldat = -1, oldtop = -1, oldrows = 0, oldcols = 0, repaint = 1, header = 1, persist = 0;
    unsigned short *rows = NULL;
    unsigned char *mask = NULL;
    Buf keybuf = {0};
    const char *value, *type;
    double d;
    char no[32];
    Cell *cell;
    unsigned long slot;
    memset(choices, 0, sizeof choices);
    memset(slots, 0, sizeof slots);
    if (v->native_filter) {
        strcpy(v->msg, "Clear native filter before using the value checklist");
        return;
    }
    if (v->selecting)
        bounds(v, &r0, &c0, &r1, &c1);
    else if (v->hidden) {
        r0 = v->filter_first;
        r1 = v->filter_last;
        c0 = c1 = v->col;
    } else {
        r0 = r1 = v->row;
        c0 = c1 = v->col;
        while (r0 > 0 && r1 - r0 < 99999) {
            cell = book_cell(v->b, v->sh, r0 - 1, v->col, NULL);
            if (!cell || (!*cell->text && !cell_attr(v->b, cell, O("value-type")) && !cell_attr(v->b, cell,
                        T("formula"))))
                break;
            r0--;
        }
        while (r1 + 1 < ROWMAX && r1 - r0 < 99999) {
            cell = book_cell(v->b, v->sh, r1 + 1, v->col, NULL);
            if (!cell || (!*cell->text && !cell_attr(v->b, cell, O("value-type")) && !cell_attr(v->b, cell,
                        T("formula"))))
                break;
            r1++;
        }
    }
    if (v->col < c0 || v->col > c1 || r1 - r0 >= 100000 || r1 == r0) {
        strcpy(v->msg, "Choose a data column in a range of 2 to 100000 rows");
        return;
    }
    {
        char head[8] = "y";
        if (!prompt(v, "First row is header (y/n): ", head, sizeof head))
            return;
        if (!equal(head, "y") && !equal(head, "n")) {
            strcpy(v->msg, "Invalid header option");
            return;
        }
        header = equal(head, "y");
    }
    rows = xmalloc((r1 - r0 + 1)*sizeof *rows);
    for (r = r0 + header; r <= r1; r++) {
        cell = book_cell(v->b, v->sh, r, v->col, NULL);
        type = cell_attr(v->b, cell, O("value-type"));
        keybuf.n = 0;
        if (keybuf.s)
            keybuf.s[0] = 0;
        if (formula_result(v->b, v->sh, r, v->col, &d, &value, 0) != E_OK) {
            strcpy(v->msg, "Cannot evaluate a filter key");
            goto done;
        }
        if (value) {
            str(&keybuf, "T");
            str(&keybuf, value);
        } else if (cell && (type || cell_attr(v->b, cell, T("formula"))))
            fmt(&keybuf, "N%.17g", d);
        else
            str(&keybuf, "B");
        slot = choice_hash(keybuf.s)&511;
        while (slots[slot] && strcmp(choices[slots[slot] - 1].key, keybuf.s))
            slot = (slot + 1)&511;
        if (!slots[slot]) {
            if (n == FILTER_CHOICES) {
                strcpy(v->msg, "More than 256 distinct values; use criteria filter");
                goto done;
            }
            slots[slot] = n + 1;
            choices[n].key = xs(keybuf.s);
            if (keybuf.s[0] == 'B')
                choices[n].label = xs("(blank)");
            else if (keybuf.s[0] == 'N') {
                sprintf(no, "%.15g", d);
                choices[n].label = xs(no);
            } else
                choices[n].label = xs(keybuf.s[1] ? keybuf.s + 1 : "(empty text)");
            choices[n].checked = 1;
            choices[n].id = n;
            n++;
        }
        i = slots[slot] - 1;
        choices[i].count++;
        rows[r - r0] = (unsigned short) i;
    }
    qsort(choices, n, sizeof *choices, choice_cmp);
    for (i = 0; i < n; i++)
        map[choices[i].id] = i;
    for (; ;) {
        dimensions(v);
        h = v->rows - 3;
        if (h < 1 || v->cols < 22) {
            strcpy(v->msg, "Terminal too small for checklist");
            goto done;
        }
        if (at < top)
            top = at;
        if (at >= top + h)
            top = at - h + 1;
        if (top != oldtop || v->rows != oldrows || v->cols != oldcols)
            repaint = 1;
        if (repaint) {
            colour(C_NORMAL);
            printf("\033[2J\033[H");
            colour(C_BAR);
            print_text("Filter by values (view only)", v->cols, 1, 0);
        }
        for (j = 0; j < h; j++) {
            i = top + j;
            if (!repaint && i != at && i != oldat)
                continue;
            printf("\033[%d;1H", j + 2);
            colour(i == at ? C_MENU_SEL : C_NORMAL);
            if (i >= n) {
                print_text("", v->cols, 1, 0);
                continue;
            }
            printf(" [%c] ", choices[i].checked ? 'x' : ' ');
            print_text(choices[i].label, v->cols - 15, 1, 0);
            sprintf(no, "%d", choices[i].count);
            print_text(no, 10, 1, 1);
        }
        if (repaint) {
            line(v->rows);
            colour(C_BAR);
            print_text("Space toggle   A all   N none   Enter apply   P persist   Esc cancel", v->cols, 1, 0);
        }
        fflush(stdout);
        oldat = at;
        oldtop = top;
        oldrows = v->rows;
        oldcols = v->cols;
        repaint = 0;
        k = key();
        if (k == K_ESC || k == K_EOF)
            goto done;
        if (k == 13 || k == 10 || k == 'p' || k == 'P') {
            persist = k == 'p' || k == 'P';
            break;
        }
        if (k == K_UP && at)
            at--;
        else if (k == K_DOWN && at < n - 1)
            at++;
        else if (k == K_PGUP)
            at = at > h ? at - h : 0;
        else if (k == K_PGDN)
            at = at + h < n ? at + h : n - 1;
        else if (k == K_HOME)
            at = 0;
        else if (k == K_END)
            at = n - 1;
        else if (k == ' ')
            choices[at].checked = !choices[at].checked;
        else if (k == 'a' || k == 'A' || k == 'n' || k == 'N') {
            match = k == 'a' || k == 'A';
            for (i = 0; i < n; i++)
                choices[i].checked = match;
            repaint = 1;
        } else if (k == K_MOUSE && !mrelease && !(mb&96) && my >= 2 && my < 2 + h && top + my - 2 < n) {
            at = top + my - 2;
            choices[at].checked = !choices[at].checked;
        }
    }
    if (persist) {
        NativeKey keys[NATIVE_KEYS];
        char area[128], a[32], z[32];
        int count = 0;
        Snap snap;
        for (i = 0; i < n; i++) if (choices[i].checked) {
            if (count == NATIVE_KEYS || choices[i].key[0] == 'B' ||
                !strcmp(choices[i].key, "T")) {
                strcpy(v->msg, "Native checklist: up to 8 nonblank values only"); goto done;
            }
            keys[count].field = v->col - c0 + 1;
            keys[count].op = "=";
            keys[count].type = choices[i].key[0] == 'N' ? "number" : "text";
            keys[count].value = choices[i].key + 1;
            count++;
        }
        if (!count || book_bytes(v->b) > HISTORY_BYTES) {
            strcpy(v->msg, "Select values and use an undoable workbook"); goto done;
        }
        cell_name(r0,c0,a); cell_name(r1,c1,z);
        sprintf(area,"%s:%s",a,z);
        snap_make(&snap,v);
        if (book_native_multi(v->b,v->sh,area,keys,count,1,header)) {
            hist_commit(&v->undo,&snap); hist_clear(&v->redo);
            clear_filter(v);
            v->native_filter = book_native_status(v->b,v->sh);
            v->selecting = v->freeze_r = v->freeze_c = 0;
        } else snap_free(&snap);
        snprintf(v->msg,sizeof v->msg,"%s",error_msg);
        goto done;
    }
    mask = xmalloc(r1 - r0 + 1);
    if (header)
        mask[0] = 0;
    for (r = r0 + header; r <= r1; r++) {
        match = choices[map[rows[r - r0]]].checked;
        mask[r - r0] = !match;
        shown += match;
    }
    clear_filter(v);
    v->hidden = mask;
    mask = NULL;
    v->filter_first = r0;
    v->filter_last = r1;
    v->freeze_r = v->freeze_c = v->selecting = 0;
    v->top = r0;
    v->row = visible_row(v, r0, 1);
    if (v->row >= ROWMAX)
        v->row = r0;
    snprintf(v->msg, sizeof v->msg, "Filter: %d matching rows (value checklist)", shown);
done:
    for (i = 0; i < n; i++) {
        free(choices[i].key);
        free(choices[i].label);
    }
    free(rows);
    free(mask);
    free(keybuf.s);
}

static int mouse_action(View *v)
{
    int i, x = 9, r = v->fr ? 0 : v->top, y = 5, h, c = -1;
    if (mrelease) {
        v->dragging = 0;
        return 0;
    }
    if ((mb&64) && !(mb&2)) {
        int step = (mb&1) ? 1 : -1;
        for (i = 0; i < 3; i++) {
            int dest = visible_row(v, v->row + step, step);
            if (dest >= 0 && dest < ROWMAX)
                v->row = dest;
        }
        return 0;
    }
    if ((mb&64) || (mb&3) != 0)
        return 0;
    if (my == 2 && !(mb&32)) {
        x = 1;
        for (i = 0; i < 8; i++) {
            h = strlen(menus[i]) + 2;
            if (mx >= x && mx < x + h)
                return menu(v, i);
            x += h;
        }
        return 0;
    }
    if (my == v->rows - 1 && mx <= v->cols && v->tabs && !(mb&32)) {
        if (v->tabs[mx - 1] >= 0)
            switch_sheet(v, v->tabs[mx - 1]);
        return 0;
    }
    if (my < 4 || my >= v->rows - 1 || v->rows < 8 || v->cols < 24)
        return 0;
    for (i = 0; i < v->nhit; i++) {
        if (mx < x + v->hitwidth[i] + 1) {
            c = v->hitcols[i];
            break;
        }
        x += v->hitwidth[i] + 1;
    }
    if (my == 4 && mx >= 9 && c >= 0) {
        if (mb&32) {
            if (!v->dragging || v->selecting != 3)
                return 0;
        } else {
            v->dragging = 1;
            if (!(mb&4) || v->selecting != 3)
                v->anchor_c = c;
            v->anchor_r = v->row;
            v->selecting = 3;
        }
        v->col = c;
        return 0;
    }
    if (my < 5)
        return 0;
    if (c < 0 && mx >= 9)
        return 0;
    while (r < ROWMAX && y <= my) {
        h = display_height(v, r);
        if (my < y + h)
            break;
        y += h;
        r = row_next(v, r);
    }
    if (r >= ROWMAX)
        return 0;
    if (mx < 9) {
        if (mb&32) {
            if (!v->dragging || v->selecting != 2)
                return 0;
        } else {
            v->dragging = 1;
            if (!(mb&4) || v->selecting != 2)
                v->anchor_r = r;
            v->anchor_c = v->col;
            v->selecting = 2;
        }
        v->row = r;
        return 0;
    }
    if (mb&32 && v->selecting > 1)
        return 0;
    if (mb&32) {
        if (!v->dragging)
            return 0;
        v->selecting = 1;
    } else {
        v->dragging = 1;
        if (mb&4) {
            if (v->selecting != 1) {
                v->anchor_r = v->row;
                v->anchor_c = v->col;
            }
            v->selecting = 1;
        } else {
            v->selecting = 0;
            v->anchor_r = r;
            v->anchor_c = c;
        }
    }
    v->row = r;
    v->col = c;
    return 0;
}

static void offer_recovery(View *v)
{
    Book copy = {0};
    char *candidate;
    if (!v->b->path)
        return;
    candidate = recovery_candidate(v->b->path);
    if (!candidate)
        return;
    if (confirm(v, "Recovery copy found", "Restore unsaved edits? Original is unchanged.", 0) == 0) {
        if (book_open(&copy, candidate) && copy.existing && copy.styles.raw[0] && book_parse(v->b, copy.tree.raw[0],
                copy.tree.len[0])) {
            tree_free(&v->b->styles);
            v->b->styles = copy.styles;
            memset(&copy.styles, 0, sizeof copy.styles);
            v->b->dirty = v->b->styles_dirty = 1;
            recovered_path = candidate;
            candidate = NULL;
            free(v->places);
            v->places = NULL;
            v->nplaces = 0;
            ensure_places(v);
            clear_filter(v);
            load_place(v, view_load(v->b, v->places, &v->hidden, &v->filter_first, &v->filter_last));
            clear_filter(v);
            strcpy(v->msg, "Recovered unsaved edits; save to update original");
        } else
            snprintf(v->msg, sizeof v->msg, "Cannot restore recovery: %.450s", error_msg);
    }
    book_free(&copy);
    free(candidate);
}

/* First save of an unnamed workbook is a create-only operation. A
 * failed or cancelled Save leaves the untitled workbook open. */
static int save_view(View *v)
{
    Book *b = v->b;
    char name[EDIT_MAX] = "untitled.ods";
    int newname = !b->path;
    if (newname) {
        if (!file_picker(v, "Save workbook as: ", name, sizeof name, 3, 1) || !*name) {
            err("Save cancelled");
            return 0;
        }
        b->path = odf_absolute(name);
        if (!b->path)
            return 0;
    }
    if (book_save(b))
        return 1;
    if (newname && !b->existing) {
        free(b->path);
        b->path = NULL;
    }
    return 0;
}

/* Open/New replace the session only after the candidate has loaded and
 * the user has dealt with dirty changes. Failed opens never lose edits. */
static int open_view(View *v, int fresh)
{
    Book next = {0};
    char path[EDIT_MAX] = "";
    int k;
    if (!fresh && (!file_picker(v, "Open ODS workbook: ", path, sizeof path, 3, 0) || !*path))
        return 0;
    if (v->b->dirty) {
        k = confirm(v, "Unsaved changes.", "Discard changes or save them.", 1);
        if (k == 2)
            return 0;
        if (k == 1) {
            if (!save_view(v) || strstr(error_msg, "stale")) {
                snprintf(v->msg, sizeof v->msg, "%s", error_msg);
                return 0;
            }
            recovery_clear();
        }
    }
    error_msg[0] = 0;
    if (!book_open(&next, fresh ? NULL : path) || (!fresh && !next.existing)) {
        if (!next.existing && (!*error_msg || (!fresh && access(path, F_OK) < 0 && errno == ENOENT)))
            err("Workbook does not exist; use New workbook");
        snprintf(v->msg, sizeof v->msg, "Open failed: %.480s", error_msg);
        book_free(&next);
        return 0;
    }
    store_place(v);
    view_save(v->b, v->places, v->sh, v->hidden, v->filter_first, v->filter_last);
    recovery_clear();
    clear_filter(v);
    hist_clear(&v->undo);
    hist_clear(&v->redo);
    clip_free(v);
    free(v->places);
    v->places = NULL;
    v->nplaces = 0;
    free(v->tabs);
    v->tabs = NULL;
    v->nhit = 0;
    book_free(v->b);
    *v->b = next;
    ensure_places(v);
    load_place(v, view_load(v->b, v->places, &v->hidden, &v->filter_first, &v->filter_last));
    recovery_due = time(NULL) + autosave;
    strcpy(v->msg, fresh ? "New workbook" : "Workbook opened");
    offer_recovery(v);
    return 1;
}

/* Parse with the real importer, not a second, approximate CSV parser. */
static int csv_preview(View *v, const char *path, const char *delimiter)
{
    Book preview;
    char lines[10][160], heading[80];
    const char *labels[12];
    int r, c, n = 2, at;
    size_t used;
    Buf text = {0};
    memset(&preview, 0, sizeof preview);
    if (!book_open(&preview, NULL) || !book_import_csv(&preview, path, delimiter, "Preview")) {
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
        book_free(&preview); return -1;
    }
    labels[0] = "Import with this delimiter";
    labels[1] = "Change delimiter";
    for (r = 0; r < 10; r++) {
        used = (size_t)snprintf(lines[r], sizeof lines[r], "%2d: ", r + 1);
        for (c = 0; c < 5; c++) {
            Cell *cell = book_cell(&preview, (int)preview.n - 1, r, c, NULL);
            if (cell) {
                cell_display(&preview, (int)preview.n - 1, r, c, &text);
                if (text.s) {
                    size_t j;
                    for (j = 0; j < text.n; j++) if ((unsigned char)text.s[j] < 32) text.s[j] = ' ';
                    used += (size_t)snprintf(lines[r]+used, sizeof lines[r]-used, "%-20.20s", text.s);
                } else used += (size_t)snprintf(lines[r]+used, sizeof lines[r]-used, "%-20s", "");
                free(text.s); memset(&text, 0, sizeof text);
            } else used += (size_t)snprintf(lines[r]+used, sizeof lines[r]-used, "%-20s", "");
            if (c < 4) { lines[r][used++] = '|'; lines[r][used] = 0; }
        }
        labels[n++] = lines[r];
    }
    book_free(&preview);
    snprintf(heading, sizeof heading, "CSV preview: %s (first 10 rows / 5 columns)", delimiter);
    for (;;) {
        at = choose_value(v, heading, labels, n, 0);
        if (at < 2) return at;
    }
}

static void import_view(View *v)
{
    char path[EDIT_MAX] = "", delimiter[16] = "comma", name[256] = "Imported";
    Snap snap;
    int choice;
    if (book_bytes(v->b) > HISTORY_BYTES) {
        strcpy(v->msg, "Workbook too large for undoable CSV import");
        return;
    }
    if (!file_picker(v, "CSV input path: ", path, sizeof path, 4, 0) || !*path) return;
    do {
        if (!choose_delimiter(v, delimiter)) return;
        choice = csv_preview(v, path, delimiter);
        if (choice < 0) return;
    } while (choice == 1);
    if (!prompt(v, "New worksheet name: ", name, sizeof name)) return;
    snap_make(&snap, v);
    if (book_import_csv(v->b, path, delimiter, name)) {
        hist_commit(&v->undo, &snap);
        hist_clear(&v->redo);
        switch_sheet(v, (int) v->b->n - 1);
    } else
        snap_free(&snap);
    snprintf(v->msg, sizeof v->msg, "%s", error_msg);
}

/* Stage page properties in one revisitable list; only Apply writes ODF. */
static void setup_view(View *v, int area_only)
{
    PageSetup p;
    char area[128], paper[128], orient[32], margins[128], scale[16], flags[32], a[32], z[32];
    char field[6][160], temp[128];
    const char *labels[8];
    int r0, c0, r1, c1, ok, choice, at = 0, i, flag = 0;
    static const char *const papers[] = {"Keep current dimensions", "Letter", "A4", "Legal", "Custom dimensions"};
    static const char *const orientations[] = {"Portrait", "Landscape"};
    static const char *const printflags[] = {"No grid or headings", "Grid", "Headings", "Grid and headings"};
    static const char *const flagvalues[] = {"plain", "grid", "headings", "grid,headings"};
    Snap snap;
    if (book_bytes(v->b) > HISTORY_BYTES) {
        strcpy(v->msg, "Workbook too large for undoable page setup");
        return;
    }
    sheet_page_info(v->b, v->sh, &p);
    strcpy(area, p.area);
    if (v->selecting) {
        bounds(v, &r0, &c0, &r1, &c1);
        cell_name(r0, c0, a);
        cell_name(r1, c1, z);
        sprintf(area, "%s:%s", a, z);
    }
    if (area_only) {
        if (!prompt(v, "Print area (auto or A1:D20): ", area, sizeof area)) return;
    } else {
        sprintf(paper, "%.3fpt,%.3fpt", p.pw, p.ph);
        strcpy(orient, p.landscape ? "landscape" : "portrait");
        sprintf(margins, "%.3fpt,%.3fpt,%.3fpt,%.3fpt", p.l, p.r, p.t, p.b);
        sprintf(scale, "%d", p.scale);
        flag = (p.grid != 0) + 2*(p.headings != 0);
        for (i = 0; i < 6; i++) labels[i] = field[i];
        labels[6] = "[ Apply page setup ]"; labels[7] = "[ Cancel ]";
        for (;;) {
            snprintf(field[0],sizeof field[0],"Print area: %s",area);
            snprintf(field[1],sizeof field[1],"Paper size: %s",paper);
            snprintf(field[2],sizeof field[2],"Orientation: %s",orient);
            snprintf(field[3],sizeof field[3],"Margins: %s",margins);
            snprintf(field[4],sizeof field[4],"Scale: %s%%",scale);
            snprintf(field[5],sizeof field[5],"Print: %s",printflags[flag]);
            at = choose_value(v,"Page setup (changes pending)",labels,8,at);
            if (at < 0 || at == 7) return;
            if (at == 6) {
                strcpy(flags,flagvalues[flag]);
                if (sheet_page_parse(&p,area,paper,orient,margins,scale,flags)) break;
                /* Report invalid settings, then return to the staged editor. */
                confirm(v,"Invalid page setup",error_msg,0);
            } else if (at == 0) {
                strcpy(temp,area);
                if (prompt(v,"Print area (auto or A1:D20): ",temp,sizeof temp)) strcpy(area,temp);
            } else if (at == 1) {
                choice = choose_value(v,"Paper size",papers,5,0);
                if (choice == 4) {
                    strcpy(temp,paper);
                    if (prompt(v,"Paper width,height (with units): ",temp,sizeof temp)) strcpy(paper,temp);
                } else if (choice > 0) strcpy(paper,choice == 1 ? "letter" : choice == 2 ? "a4" : "legal");
            } else if (at == 2) {
                choice = choose_value(v,"Page orientation",orientations,2,!strcmp(orient,"landscape"));
                if (choice >= 0) strcpy(orient,choice ? "landscape" : "portrait");
            } else if (at == 3) {
                strcpy(temp,margins);
                if (prompt(v,"Margins (left,right,top,bottom or one length): ",temp,sizeof temp)) strcpy(margins,temp);
            } else if (at == 4) {
                char val[16]; strcpy(val,scale);
                if (prompt(v,"Print scale as percent (1-400): ",val,sizeof val)) strcpy(scale,val);
            } else if (at == 5) {
                choice = choose_value(v,"Printed grid and headings",printflags,4,flag);
                if (choice >= 0) flag=choice;
            }
        }
    }
    snap_make(&snap, v);
    ok = area_only ? book_print_area(v->b, v->sh, area) : book_page_setup(v->b, v->sh, &p);
    if (ok) {
        hist_commit(&v->undo, &snap);
        hist_clear(&v->redo);
        strcpy(v->msg, area_only ? "Print area updated" : "Page setup updated");
    } else {
        snap_free(&snap);
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
    }
}

static int positive(const char *s, int *n)
{
    char *end;
    long k = strtol(s, &end, 10);
    if (end == s || *end || k < 1 || k > 65536)
        return 0;
    *n = (int) k;
    return 1;
}

static void database_view(View *v, int define)
{
    int r0, c0, r1, c1, header;
    char name[128] = "", a[32], z[32], area[80];
    Snap snap;
    if (filtered(v)) { strcpy(v->msg, "Clear filter first"); return; }
    if (!prompt(v, "Database range name: ", name, sizeof name)) return;
    if (!define) {
        if (!book_database_get(v->b, v->sh, name, &r0, &c0, &r1, &c1)) {
            strcpy(v->msg, "No such database range on this sheet"); return;
        }
        v->row = r0; v->col = c0;
        v->top = r0; v->left = c0;
        v->anchor_r = r1; v->anchor_c = c1;
        v->selecting = 1;
        snprintf(v->msg, sizeof v->msg, "Database range: %s", name);
        return;
    }
    if (!v->selecting || book_bytes(v->b) > HISTORY_BYTES) {
        strcpy(v->msg, "Select a range; workbook must be undoable"); return;
    }
    bounds(v, &r0, &c0, &r1, &c1);
    cell_name(r0, c0, a); cell_name(r1, c1, z);
    sprintf(area, "%s:%s", a, z);
    header = choose_header(v, 1);
    if (header < 0) return;
    snap_make(&snap, v);
    if (book_database_define(v->b, v->sh, name, area, header)) {
        hist_commit(&v->undo, &snap); hist_clear(&v->redo);
    } else snap_free(&snap);
    snprintf(v->msg, sizeof v->msg, "%s", error_msg);
}

static void native_filter_view(View *v, int clear)
{
    static const char *const operators[] = {"=", "!=", "<", "<=", ">", ">="};
    static const char *const types[] = {"Text", "Number"};
    char area[128] = "", value[NATIVE_KEYS][EDIT_MAX], a[32], z[32];
    const char *p;
    NativeKey keys[NATIVE_KEYS];
    int r0, c0, r1, c1, count = 0, any = 0, ok, k, header = 1;
    Snap snap;
    if (book_bytes(v->b) > HISTORY_BYTES) {
        strcpy(v->msg, "Workbook too large for undoable filter");
        return;
    }
    if (!clear) {
        if (v->selecting) {
            bounds(v, &r0, &c0, &r1, &c1);
            cell_name(r0, c0, a);
            cell_name(r1, c1, z);
            sprintf(area, "%s:%s", a, z);
        }
        if (!prompt(v, "Native filter range: ", area, sizeof area)) return;
        p = area;
        if (!cell_address(&p, &r0, &c0)) goto invalid;
        r1 = r0; c1 = c0;
        if (*p == ':') {
            p++;
            if (!cell_address(&p, &r1, &c1)) goto invalid;
        }
        if (*p || r1 < r0 || c1 < c0 || r1-r0 >= 100000) goto invalid;
        do {
            k = choose_column(v, "Native filter key column", c0, c1);
            if (k < 0) return;
            keys[count].field = k + 1;
            k = choose_operator(v, 0);
            if (k < 0) return;
            keys[count].op = operators[k];
            k = choose_value(v, "Filter value type", types, 2, 0);
            if (k < 0) return;
            keys[count].type = k ? "number" : "text";
            value[count][0] = 0;
            if (!prompt(v, "Filter value: ", value[count], sizeof value[count])) return;
            keys[count].value = value[count];
            count++;
            if (count == NATIVE_KEYS) break;
            k = another_key(v, "Native filter criteria");
            if (k < 0) return;
        } while (k);
        if (count > 1) {
            static const char *const modes[] = {"All criteria (AND)", "Any criterion (OR)"};
            any = choose_value(v, "Combine criteria", modes, 2, 0);
            if (any < 0) return;
        }
        header = choose_header(v, 1);
        if (header < 0) return;
    }
    snap_make(&snap, v);
    ok = clear ? book_native_clear(v->b, v->sh) : book_native_multi(v->b, v->sh, area, keys, count, any, header);
    if (ok) {
        hist_commit(&v->undo, &snap);
        hist_clear(&v->redo);
        clear_filter(v);
        v->native_filter = book_native_status(v->b, v->sh);
        v->selecting = v->freeze_r = v->freeze_c = 0;
    } else
        snap_free(&snap);
    snprintf(v->msg, sizeof v->msg, "%s", error_msg);
    return;
invalid:
    strcpy(v->msg, "Invalid native filter range (100000-row limit)");
}

/* Character positions are Unicode codepoints, matching book_rich_format.
 * Mark mode also works on older consoles without Shift-arrow reporting. */
static int select_text_span(View *v, const char *text, int *start, int *count)
{
    size_t len = strlen(text), pos = 0, *offsets;
    int n = 0, at = 0, anchor = 0, marked = 0, top = 0, i, k, w, used, lo, hi;
    uint32_t ch;
    char piece[8], status[100];
    offsets = xmalloc((len+1)*sizeof *offsets);
    while (pos < len) { offsets[n++] = pos; utfget(text, len, &pos); }
    offsets[n] = len;
    if (!n) { free(offsets); return 0; }
    for (;;) {
        dimensions(v);
        if (v->rows < 6 || v->cols < 20) break;
        if (at < top) top = at;
        if (at >= top+v->cols/2) top = at-v->cols/2+1;
        lo = anchor < at ? anchor : at; hi = anchor > at ? anchor : at;
        colour(C_NORMAL); fputs("\033[2J\033[H\033[?25l", stdout);
        colour(C_BAR); print_text(" Format text span - select characters", v->cols, 1, 0);
        line(3); used = 0;
        for (i = top; i < n; i++) {
            pos = offsets[i]; ch = utfget(text, len, &pos);
            w = wcwidth((wchar_t)ch); if (w < 1) w = 1;
            if (used+w > v->cols-1) break;
            colour(i == at || (marked && i >= lo && i <= hi) ? C_SELECT : C_NORMAL);
            memcpy(piece, text+offsets[i], offsets[i+1]-offsets[i]);
            piece[offsets[i+1]-offsets[i]] = 0;
            print_text(piece, w, 1, 0); used += w;
        }
        line(5); snprintf(status, sizeof status, "Characters %d-%d of %d", marked ? lo+1 : at+1, marked ? hi+1 : at+1, n);
        print_text(status, v->cols, 1, 0);
        line(v->rows-1); colour(C_BAR); print_text("Arrows move   Shift-Arrows extend   Space mark/unmark", v->cols, 1, 0);
        line(v->rows); colour(C_BAR); print_text("Ctrl-A all   Home/End   Enter format   Esc cancel", v->cols, 1, 0);
        fflush(stdout); k = key();
        if (k == K_ESC || k == K_EOF) break;
        if (k == 13 || k == 10) { *start = marked ? lo+1 : at+1; *count = marked ? hi-lo+1 : 1; free(offsets); return 1; }
        if (k == 1) { anchor = 0; at = n-1; marked = 1; continue; }
        if (k == ' ') { marked = !marked; anchor = at; continue; }
        if (k == K_SL || k == K_SR) { if (!marked) { anchor = at; marked = 1; } k = k == K_SL ? K_LEFT : K_RIGHT; }
        if (k == K_LEFT && at > 0) at--;
        else if (k == K_RIGHT && at+1 < n) at++;
        else if (k == K_HOME) at = 0;
        else if (k == K_END) at = n-1;
        else if (k == K_MOUSE && !mrelease && !(mb & 35) && my == 3) {
            used = 0;
            for (i = top; i < n; i++) {
                pos = offsets[i]; ch = utfget(text, len, &pos); w = wcwidth((wchar_t)ch); if (w < 1) w = 1;
                if (used+w > v->cols-1) break;
                if (mx > used && mx <= used+w) { at = i; break; }
                used += w;
            }
        }
        if (!marked) anchor = at;
    }
    free(offsets); return 0;
}

static void rich_format_view(View *v)
{
    static const char *const actions[] = {"Bold", "Normal weight", "Italic", "Roman (not italic)",
        "Underline", "No underline", "Font family...", "Font size...", "Text colour..."};
    static const char *const specs[] = {"bold", "normal", "italic", "roman", "underline", "no-underline"};
    char kind[EDIT_MAX+8], title[180];
    int a, n, action;
    Cell *cell = book_cell(v->b, v->sh, v->row, v->col, NULL);
    Snap snap;
    if (!cell || !cell->text || !*cell->text) { strcpy(v->msg, "Select a text cell first"); return; }
    if (book_bytes(v->b) > HISTORY_BYTES) { strcpy(v->msg, "Workbook too large for undoable rich format"); return; }
    if (!select_text_span(v, cell->text, &a, &n)) return;
    snprintf(title, sizeof title, "Format characters %d-%d", a, a+n-1);
    action = choose_value(v, title, actions, 9, 0);
    if (action < 0) return;
    kind[0] = 0;
    if (action < 6) strcpy(kind, specs[action]);
    else if (action < 8) { if (!choose_font(v, action == 7, kind, sizeof kind)) return; }
    else if (!choose_colour(v, 0, kind, sizeof kind, 0)) return;
    snap_make(&snap, v);
    if (book_rich_format(v->b, v->sh, v->row, v->col, a, n, kind)) {
        hist_commit(&v->undo, &snap);
        hist_clear(&v->redo);
        strcpy(v->msg, "Text span formatted");
    } else {
        snap_free(&snap);
        snprintf(v->msg, sizeof v->msg, "%s", error_msg);
    }
}

static void appearance_picker(View *v, int is_border)
{
    Appearance a;
    int k, click, result;
    appearance_start(&a, is_border, is_border ? borders : theme);
    for (; ;) {
        Buf b = {0};
        dimensions(v);
        if (v->rows < 5 || v->cols < 12)
            break;
        appearance_draw(&a, &b, v->rows, v->cols, theme, borders, wcwidth((wchar_t) 0x2500) == 1);
        if (b.n) {
            fwrite(b.s, 1, b.n, stdout);
            fflush(stdout);
        }
        free(b.s);
        k = key();
        click = 0;
        if (k == K_MOUSE) {
            if (mb&64)
                k = mb&1 ? K_DOWN : K_UP;
            else if (!mrelease && !(mb&35))
                click = my;
        }
        result = appearance_key(&a, k, click);
        if (result < 0)
            break;
        if (result > 0) {
            if (is_border) {
                borders = a.selected;
                snprintf(v->msg, sizeof v->msg, "Line drawing: %s (set borders in preferences to persist)",
                    border_names[borders]);
            } else {
                theme = a.selected;
                snprintf(v->msg, sizeof v->msg, "Theme: %s (set theme in preferences to persist)",
                    themes[theme].id);
            }
            break;
        }
    }
}

static void text_view(View *v, const char *title, const char *const *lines, int n)
{
    int top = 0, h, k, i, j, count, width, len;
    char **wrapped;
    const char *p;
    char *part;
    for (; ;) {
        dimensions(v);
        if (v->rows < 5 || v->cols < 12)
            return;
        h = v->rows - 3;
        width = v->cols - 4;
        count = 0;
        wrapped = NULL;
        for (i = 0; i < n; i++) {
            p = lines[i];
            do {
                len = strlen(p);
                if (len > width) {
                    len = width;
                    while (len && p[len] != ' ')
                        len--;
                    if (!len)
                        len = width;
                }
                part = xmalloc(len + 1);
                memcpy(part, p, len);
                part[len] = 0;
                wrapped = xrealloc(wrapped, (count + 1)*sizeof *wrapped);
                wrapped[count++] = part;
                p += len;
                while (*p == ' ')
                    p++;
            } while (*p);
        }
        if (top > count - h)
            top = count > h ? count - h : 0;
        colour(C_NORMAL);
        printf("\033[2J\033[H\033[?25l");
        colour(C_BAR);
        printf("\033[2K ");
        print_text(title, v->cols - 2, 0, 0);
        colour(C_NORMAL);
        for (j = 0; j < h && top + j < count; j++) {
            printf("\033[%d;2H", j + 2);
            p = wrapped[top + j];
            colour(*p == '#' ? C_ACCENT : C_NORMAL);
            print_text(*p == '#' ? p + 2 : p, v->cols - 2, 0, 0);
        }
        printf("\033[%d;1H", v->rows);
        colour(C_BAR);
        printf("\033[2K ");
        print_text("Arrows / PgUp / PgDn / wheel   Esc or Enter return", v->cols - 2, 0, 0);
        printf("\033[0m");
        fflush(stdout);
        for (i = 0; i < count; i++)
            free(wrapped[i]);
        free(wrapped);
        k = key();
        if (k == K_ESC || k == K_EOF || k == 13 || k == 10)
            return;
        if (k == K_UP && top)
            top--;
        else if (k == K_DOWN && top < count - h)
            top++;
        else if (k == K_PGUP)
            top = top > h ? top - h : 0;
        else if (k == K_PGDN)
            top += h;
        else if (k == K_HOME)
            top = 0;
        else if (k == K_END)
            top = count;
        else if (k == K_MOUSE && (mb&64)) {
            if (mb&1)
                top += 3;
            else
                top = top > 3 ? top - 3 : 0;
        }
    }
}

static void help_page(View *v)
{
    const char *lines[] = {
        "Oddsheet is a structure-first OpenDocument spreadsheet editor.",
        "",
        "# Getting around",
        "Alt + the underlined menu letter opens a menu. Use arrows and Enter, or the underlined command letter. Esc closes a menu or dialog.",
        "Arrow keys move the cell cursor; PgUp/PgDn change sheets. Ctrl-G goes to a cell. F2 or Enter edits; typing replaces the cell. F1 while editing browses supported functions by name and inserts a function call at the cursor.",
        "Alt-K marks a range; Shift-arrows extend it if the terminal supports them. Esc clears selection. Alt-R marks rows, Ctrl-Space or Alt-U marks columns.",
        "",
        "# Files and printing",
        "Ctrl-N starts a new workbook; Ctrl-O opens an ODS. Ctrl-S saves; Alt-W/F8 saves as. In the file picker, Tab switches filename/list, arrows select, Alt-A shows all files, Alt-H hidden files, Ctrl-L refreshes.",
        "File > Import CSV previews the first ten parsed rows (five columns), with a choice to change the delimiter or import into a new worksheet. Export CSV writes values. Page setup offers paper and orientation pickers, margins, scale and printed grid/headings; Set print area changes the saved ODF range.",
        "File > Export PostScript writes the live worksheet; Ctrl-P opens that dialog. Print/preview use configured commands (lpr/gv by default); PDF needs ps2pdf. Recovery copies are separate.",
        "",
        "# Editing and formatting",
        "Ctrl-C copies values; Edit also offers Copy formulas and Copy formatted cells. Ctrl-V pastes from Oddoffice or X11. Paste preserves typed cells; untyped text remains literal. Paste as text discards formatting; Paste and infer types interprets numbers and ISO dates, never formulas. Ctrl-X marks a pending same-sheet move (up to 256 cells); Paste commits it. Elsewhere Cut pastes a copy. Delete clears contents; Ctrl-Z/Y undo/redo.",
        "Ctrl-F or F3 finds stored cell text or formula source, with optional case-insensitivity and selection scope. Alt-J or F6 repeats; Edit > Find previous searches backwards. Replace changes ordinary text in the current cell or all matching cells in scope (up to 256; one undo). Formulas and rich text are not replaced.",
        "Format > Properties (Alt-P/F11) opens a multi-property editor; shows active-cell values and their sources; select a field to set an override or inherit, then OK to commit together; Font family and Font size offer presets and custom values; Cell Style (Alt-=, Alt-D/F9) picks a named style. Manage Styles creates, edits, renames, duplicates, reparents or deletes unused definitions. Alt-B/I and Ctrl-U toggle bold/italic/underline. A menu pip marks the active cell state. Wrap text toggles wrapping. Clear direct formatting retains named styles. Number format (including General) and Colour offer pickers with examples and swatches. Format text span highlights a character range (Shift-arrows or Space mark; Ctrl-A all) and offers text emphasis, font and colour; F2 edits runs.",
        "",
        "# Data",
        "Select a rectangular range then use Edit > Sort range. View filters hide rows locally; Filter by values offers a checkbox list for the current column. Native ODF filter saves a criterion and visibility; Reapply recalculates it. Clear filters before structural edits. Sheet > Recalculate (Ctrl-R) refreshes formula results.",
        "Format > Column width offers explicit width or fitting displayed content. Row height offers automatic height or a fixed line count. Options changes theme, line drawing and mouse support. Help > Key bindings lists current shortcuts; use oddsheet --default-config > ~/.oddsheetrc."
    };
    text_view(v, "Using Oddsheet", lines, sizeof lines / sizeof *lines);
}

static void about_page(View *v)
{
    const char *lines[] = {
        "Oddsheet 0.9pl16",
        "Won't be big and professional like GNU",
        "Bobbi + GPT6.2",
        "Structure-first OpenDocument spreadsheets",
        "Portable C / POSIX / ANSI terminals",
        "No linked dependencies other than libc and libm.",
        "Local documents, no network services",
        "ODS packaging uses zip/unzip; print, preview and PDF tools are optional."
    };
    text_view(v, "About Oddsheet", lines, sizeof lines / sizeof *lines);
}

static void keys_page(View *v)
{
    char *lines[NB + 1], name[32];
    Buf b;
    int i, j, k, g, found;
    const char *label;
    lines[0] = xs("Esc always cancels. Dialog navigation is fixed.");
    for (i = 0; i < NB; i++) {
        label = bindings[i].name;
        found = 0;
        for (g = 0; g < 8 && !found; g++)
            for (j = 0; groups[g][j].label; j++)
                if (groups[g][j].key == bindings[i].action) {
                    label = groups[g][j].label;
                    found = 1;
                    break;
                }
        memset(&b, 0, sizeof b);
        fmt(&b, "%-30s ", label);
        for (j = 0; j < 12 && (k = bindings[i].keys[j]) >= 0; j++) {
            key_name(k, name, sizeof name);
            fmt(&b, "%s%s", j ? ", " : "", name);
        }
        if (!j)
            fmt(&b, "(menu only / unbound)");
        lines[i + 1] = b.s;
    }
    text_view(v, "Current key bindings", (const char *const *) lines, NB + 1);
    for (i = 0; i <= NB; i++)
        free(lines[i]);
}

static int interactive(Book *b)
{
    View v;
    int k, done = 0, r, c, oldn, discard = 0, managing = 0;
    int pending_key = -1, repeats, next_key;
    const char *no_coalesce = getenv("ODDSHEET_NOCOALESCE");
    const char *full_redraw = getenv("ODDSHEET_FULL_REDRAW");
    const char *no_cache = getenv("ODDSHEET_NOCACHE");
    const char *no_termopt = getenv("ODDSHEET_NOTERMOPT");
    char selected_style[EDIT_MAX] = "";
    char buf[EDIT_MAX], search[EDIT_MAX];
    const char *p;
    search[0] = 0;
    terminal_optimise = !(no_termopt && *no_termopt && strcmp(no_termopt, "0"));
    /* stdout is only used for terminal drawing in interactive mode.
     * Avoid tty line-buffering overhead; explicit flushes in redraw,
     * key and restore keep prompts and screen updates synchronous. */
    if (terminal_optimise)
        setvbuf(stdout, terminal_stdout_buffer, _IOFBF, sizeof terminal_stdout_buffer);
    preferences();
    memset(&v, 0, sizeof v);
    v.b = b;
    if (!raw()) {
        fputs("Cannot initialise terminal\n", stderr);
        return 1;
    }
    ensure_places(&v);
    load_place(&v, view_load(b, v.places, &v.hidden, &v.filter_first, &v.filter_last));
    recovery_view = &v;
    recovery_due = time(NULL) + autosave;
    configure_mouse();
    snprintf(v.msg, sizeof v.msg, "%s", config_warning);
    offer_recovery(&v);
    while (!done && !stop) {
        suite_status_capture(&v.status, v.msg);
        repeats = 1;
        if (managing) {
            k = manage_styles(&v, selected_style, sizeof selected_style);
            if (k == K_EOF) break;
            if (k == K_ESC) { managing = 0; continue; }
        } else {
            redraw(&v);
            if (pending_key != -1) {
                k = mapped_key(pending_key);
                pending_key = -1;
            } else k = mapped_key(key());
            previous_row = v.row;
            cursor_repaint = !v.selecting && !filtered(&v) &&
                (k == K_LEFT || k == K_RIGHT || k == K_UP || k == K_DOWN || k == '\t');
            if (cursor_repaint && !(no_coalesce && *no_coalesce && strcmp(no_coalesce, "0")) &&
                !(full_redraw && *full_redraw && strcmp(full_redraw, "0")) &&
                !(no_cache && *no_cache && strcmp(no_cache, "0"))) {
                while (repeats < 32) {
                    next_key = key_wait(0);
                    if (next_key == -1) break;
                    if (mapped_key(next_key) != k) {
                        pending_key = next_key;
                        break;
                    }
                    repeats++;
                }
            }
        }
        if (k == K_MOUSE)
            k = mouse_action(&v);
        if (k == K_F1)
            k = menu(&v, 0);
        else if (k >= ALT('a') && k <= ALT('z')) {
            const char *m = strchr(mnemonics, k - ALT(0));
            if (m)
                k = menu(&v, (int)(m - mnemonics));
        }

        if (k == K_EOF)
            break;
        if (k == K_SL || k == K_SR || k == K_SU || k == K_SD) {
            if (!v.selecting) {
                v.selecting = 1;
                v.anchor_r = v.row;
                v.anchor_c = v.col;
            }
            k = k == K_SL ? K_LEFT : k == K_SR ? K_RIGHT : k == K_SU ? K_UP : K_DOWN;
        }
        if (k == K_MANAGE_STYLES) {
            managing = 1;
            selected_style[0] = 0;
            continue;
        }
        switch (k) {
        case K_OPEN_BOOK:
        case K_NEW_BOOK:
            if (open_view(&v, k == K_NEW_BOOK)) {
                search[0] = 0; search_sheet = -1;
            }
            break;
        case K_IMPORT_CSV:
            import_view(&v);
            break;
        case K_SAVE_AS:
            buf[0] = 0;
            if (file_picker(&v, "Save workbook as (new path): ", buf, sizeof buf, 3, 1) && *buf) {
                if (book_save_as(b, buf))
                    recovery_clear();
                snprintf(v.msg, sizeof v.msg, "%s", error_msg);
            }
            break;
        case K_ABOUT:
            about_page(&v);
            break;
        case K_HELP_KEYS:
            keys_page(&v);
            break;
        case K_SELECT_ALL:
            {
                int rr, cc;
                book_used_range(b, v.sh, &rr, &cc);
                v.anchor_r = v.anchor_c = 0;
                v.row = rr;
                v.col = cc;
                v.selecting = 1;
                break;
            }
        case K_CLEAR_MARK:
            v.selecting = 0;
            break;
        case K_PAGE_SETUP:
        case K_PRINT_AREA:
            setup_view(&v, k == K_PRINT_AREA);
            break;
        case K_RICH_FORMAT:
            rich_format_view(&v);
            break;
        case K_RICH_EDIT:
            rich_edit(&v);
            break;
        case K_EXPORT_CSV:
        case K_PRINT:
        case K_EXPORT_PDF:
        case K_PREVIEW:
        case K_SPOOL:
            {
                char path[EDIT_MAX] = "", area[128] = "auto", opts[128] = "native", delimiter[16] = "comma", a[32], z[32],
                *ps;
                int r0, c0, r1, c1;
                if (v.selecting) {
                    bounds(&v, &r0, &c0, &r1, &c1);
                    cell_name(r0, c0, a);
                    cell_name(r1, c1, z);
                    sprintf(area, "%s:%s", a, z);
                }
                if (k == K_EXPORT_CSV) {
                    if (!file_picker(&v, "CSV output file (new path): ", path, sizeof path, 4, 1) || !prompt(&v,
                            "CSV range (auto or A1:D20): ", area, sizeof area) || !choose_delimiter(&v, delimiter))
                        break;
                    book_export_csv(b, v.sh, path, delimiter, area);
                } else {
                    if ((k == K_PRINT || k == K_EXPORT_PDF) && !file_picker(&v,
                            k == K_PRINT ? "PostScript output file (new path): " : "PDF output file (new path): ", path,
                            sizeof path, 1, 1))
                        break;
                    if (!prompt(&v, "Print range (auto or A1:D20): ", area, sizeof area)) break;
                    {
                        static const char *const modes[] = {"Use saved page setup", "Fit to page", "Custom output overrides"};
                        int mode = choose_value(&v, "Print options", modes, 3, 0);
                        if (mode < 0) break;
                        if (mode == 1) strcpy(opts, "native,fit");
                        if (mode == 2 && !prompt(&v, "Options (native,fit,landscape,grid,headings): ", opts, sizeof opts)) break;
                    }
                    if (k == K_PRINT)
                        sheet_print(b, v.sh, path, area, opts);
                    else if (k == K_EXPORT_PDF)
                        sheet_pdf(b, v.sh, path, area, opts);
                    else if ((ps = sheet_print_temp(b, v.sh, area, opts)) != NULL) {
                        if (k == K_PREVIEW) {
                            if (print_preview(preview_command, ps))
                                err("Print preview opened in background");
                            else
                                unlink(ps);
                        } else {
                            if (print_run(print_command, ps, -1))
                                err("Sent to print command");
                            unlink(ps);
                        }
                        free(ps);
                    }
                }
                snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                break;
            }
        case K_SELECT_ROW:
        case K_SELECT_COL:
            v.selecting = k == K_SELECT_ROW ? 2 : 3;
            v.anchor_r = v.row;
            v.anchor_c = v.col;
            break;
        case K_RECALC:
            book_recalc(b);
            strcpy(v.msg, "Workbook recalculated");
            break;
        case K_FILTER:
            filter_range(&v);
            break;
        case K_FILTER_VALUES:
            filter_values(&v);
            break;
        case K_NATIVE_REAPPLY:
            {
                Snap snap;
                if (book_bytes(b) > HISTORY_BYTES) {
                    strcpy(v.msg, "Workbook too large for undoable filter");
                    break;
                }
                snap_make(&snap, &v);
                if (book_native_reapply(b, v.sh)) {
                    hist_commit(&v.undo, &snap);
                    hist_clear(&v.redo);
                    v.native_filter = book_native_status(b, v.sh);
                    v.row = visible_row(&v, v.row, 1);
                    if (v.row >= ROWMAX)
                        v.row = 0;
                    v.top = v.row;
                } else
                    snap_free(&snap);
                snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                break;
            }
        case K_QUICK_FILTER:
            quick_filter(&v);
            break;
        case K_CLEAR_FILTER:
            clear_filter(&v);
            strcpy(v.msg, v.native_filter ? "Native filter active; use Clear native filter" : "Filter cleared");
            break;
        case K_DATABASE_DEFINE:
        case K_DATABASE_GOTO:
            database_view(&v, k == K_DATABASE_DEFINE);
            break;
        case K_NATIVE_FILTER:
        case K_NATIVE_CLEAR:
            native_filter_view(&v, k == K_NATIVE_CLEAR);
            break;
        case K_BORDERS:
            appearance_picker(&v, 1);
            break;
        case K_THEME:
            appearance_picker(&v, 0);
            break;
        case K_SORT:
            {
                int r0, c0, r1, c1, keys[8], desc[8], nkeys = 0, header;
                Snap snap;
                bounds(&v, &r0, &c0, &r1, &c1);
                if (r0 == r1) {
                    strcpy(v.msg, "Select at least two rows to sort");
                    break;
                }
                if (filtered(&v)) {
                    strcpy(v.msg, "Clear filter before sorting");
                    break;
                }
                for (;;) {
                    static const char *const directions[] = {"Ascending", "Descending"};
                    int col = choose_column(&v, "Sort key column", c0, c1);
                    int direction, more, i;
                    if (col < 0) { nkeys = 0; break; }
                    for (i = 0; i < nkeys; i++) if (keys[i] == col) break;
                    if (i < nkeys) { strcpy(v.msg, "Column already selected"); nkeys = 0; break; }
                    direction = choose_value(&v, "Sort direction", directions, 2, 0);
                    if (direction < 0) { nkeys = 0; break; }
                    keys[nkeys] = col;
                    desc[nkeys++] = direction;
                    if (nkeys == 8 || nkeys == c1 - c0 + 1) break;
                    more = another_key(&v, "Sort keys");
                    if (more < 0) { nkeys = 0; break; }
                    if (!more) break;
                }
                if (!nkeys) break;
                header = choose_header(&v, 0);
                if (header < 0) break;
                if (book_bytes(b) > HISTORY_BYTES) {
                    strcpy(v.msg, "Workbook too large for undoable sort");
                    break;
                }
                snap_make(&snap, &v);
                if (book_sort_keys(b, v.sh, r0, c0, r1, c1, keys, desc, nkeys, header)) {
                    hist_commit(&v.undo, &snap);
                    hist_clear(&v.redo);
                    strcpy(v.msg, "Range sorted");
                } else {
                    snap_free(&snap);
                    snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                }
                break;
            }
        case K_SHARED_COPY:
        case K_SHARED_FORMULAS:
        case K_SHARED_FORMATTED:
            copy_shared(&v, k == K_SHARED_COPY ? 0 : k == K_SHARED_FORMULAS ? 1 : 2);
            break;
        case K_SHARED_PASTE:
            paste_clipboard(&v, PASTE_NORMAL);
            break;
        case K_RECOVERY:
            if (b->dirty)
                recovery_tick(1);
            else
                strcpy(v.msg, "No unsaved changes");
            break;
        case K_RELOAD:
            preferences();
            recovery_due = time(NULL) + autosave;
            configure_mouse();
            snprintf(v.msg, sizeof v.msg, "%s", *config_warning ? config_warning : "Preferences reloaded");
            break;
        case K_FREEZE:
            if (filtered(&v)) {
                strcpy(v.msg, "Clear filter before freezing panes");
                break;
            }
            if (v.row >= visible_rows(&v) || v.col >= MAX_VISIBLE - 1)
                strcpy(v.msg, "Freeze near the top-left of the sheet");
            else {
                v.freeze_r = v.row;
                v.freeze_c = v.col;
                v.top = v.row;
                v.left = v.col;
                strcpy(v.msg, "Frozen rows above and columns left of cursor");
            }
            break;
        case K_UNFREEZE:
            v.freeze_r = v.freeze_c = 0;
            strcpy(v.msg, "Panes unfrozen");
            break;
        case K_MOUSE_TOGGLE:
            mouse_mode(!mouse_on);
            snprintf(v.msg, sizeof v.msg, "Mouse %s (set mouse in preferences to persist)",
                mouse_on ? "on" : "off");
            break;
        case K_FIND:
            if (filtered(&v)) {
                strcpy(v.msg, "Clear filter before finding text");
                break;
            }
            strcpy(buf, search);
            if (prompt(&v, "Find text: ", buf, sizeof buf)) {
                static const char *const modes[] = {"Cell text - case sensitive", "Cell text - ignore case", "Formula source - case sensitive", "Formula source - ignore case"};
                int mode = choose_value(&v, "Find in current sheet", modes, 4, search_ignore_case + 2*search_formulas);
                if (mode < 0) break;
                if (v.selecting) {
                    static const char *const scopes[] = {"Current worksheet", "Selected range"};
                    int scope = choose_value(&v, "Search scope", scopes, 2, 1);
                    if (scope < 0) break;
                    search_sheet = scope ? v.sh : -1;
                    if (scope) bounds(&v,&search_r0,&search_c0,&search_r1,&search_c1);
                } else search_sheet = -1;
                search_ignore_case = mode & 1; search_formulas = mode / 2;
                strcpy(search, buf);
                find_next(&v, search);
            }
            break;
        case K_FIND_PREV:
        case K_FIND_NEXT:
            if (filtered(&v)) {
                strcpy(v.msg, "Clear filter before finding text");
                break;
            }
            if (k == K_FIND_PREV)
                find_previous(&v, search);
            else
                find_next(&v, search);
            break;
        case K_REPLACE:
            if (search_formulas) strcpy(v.msg, "Replace is limited to literal cell text");
            else replace_text(&v, search);
            break;
        case K_FILL_DOWN:
        case K_FILL_RIGHT:
            fill(&v, k == K_FILL_RIGHT);
            break;
        case K_EOF:
            done = 1;
            break;
        case K_ESC:
            v.selecting = 0;
            if (v.cut_xml) {
                clip_free(&v);
                strcpy(v.msg, "Cut cancelled");
            }
            break;
        case CTRL('k'):
            if (v.selecting)
                v.selecting = 0;
            else {
                v.selecting = 1;
                v.anchor_r = v.row;
                v.anchor_c = v.col;
            }
            break;
        case CTRL('c'):
            copy_shared(&v, 0);
            break;
        case CTRL('f'):
            copy_shared(&v, 1);
            break;
        case K_COPY_FORMATTED:
            copy_shared(&v, 2);
            break;
        case K_CUT:
            cut_range(&v);
            break;
        case K_CLEAR_RANGE:
            clear_contents(&v);
            break;
        case K_PASTE_INFER:
            paste_clipboard(&v, PASTE_INFER);
            break;
        case K_PASTE_TEXT:
            paste_clipboard(&v, PASTE_LITERAL);
            break;
        case CTRL('v'):
            paste_clipboard(&v, PASTE_NORMAL);
            break;
        case CTRL('l'):
            break;
        case ALT('?'):
            help_page(&v);
            break;
        case K_RENAME_SHEET:
        case K_DELETE_SHEET:
        case K_MOVE_SHEET:
            {
                int mode = k == K_RENAME_SHEET ? 0 : k == K_DELETE_SHEET ? 1 : 2, dest = v.sh, old = v.sh;
                long number;
                char *end;
                Snap snap;
                if (book_bytes(b) > HISTORY_BYTES) {
                    strcpy(v.msg, "Workbook too large for undoable worksheet edit");
                    break;
                }
                buf[0] = 0;
                if (mode == 0) {
                    snprintf(buf, sizeof buf, "%s", b->s[v.sh].name);
                    if (!prompt(&v, "Rename worksheet: ", buf, sizeof buf))
                        break;
                } else if (mode == 1) {
                    if (confirm(&v, "Delete current worksheet?", "References to it become #REF!.", 0) != 0)
                        break;
                } else {
                    sprintf(buf, "%d", v.sh + 1);
                    if (!prompt(&v, "Move to position (1-based): ", buf, sizeof buf))
                        break;
                    number = strtol(buf, &end, 10);
                    if (!*buf || *end || number < 1 || (size_t) number > b->n) {
                        strcpy(v.msg, "Invalid position");
                        break;
                    }
                    dest = (int) number - 1;
                }
                store_place(&v);
                snap_make(&snap, &v);
                if (book_manage_sheet(b, v.sh, mode, buf, dest)) {
                    hist_commit(&v.undo, &snap);
                    hist_clear(&v.redo);
                    clear_filter(&v);
                    clip_free(&v);
                    v.selecting = v.dragging = 0;
                    if (mode == 1) {
                        if (v.nplaces > (size_t) old) {
                            memmove(v.places + old, v.places + old + 1, (v.nplaces - old - 1)*sizeof *v.places);
                            v.nplaces--;
                        }
                        load_place(&v, old < (int) b->n ? old : (int) b->n - 1);
                    } else if (mode == 2 && dest != old) {
                        Place place = v.places[old];
                        if (dest > old)
                            memmove(v.places + old, v.places + old + 1, (dest - old)*sizeof *v.places);
                        else
                            memmove(v.places + dest + 1, v.places + dest, (old - dest)*sizeof *v.places);
                        v.places[dest] = place;
                        load_place(&v, dest);
                    }
                    strcpy(v.msg, "Worksheet updated");
                } else {
                    snap_free(&snap);
                    snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                }
                break;
            }
        case ALT('j'):
            buf[0] = 0;
            if (prompt(&v, "Worksheet name or number: ", buf, sizeof buf)) {
                size_t j;
                char *end;
                long num;
                for (j = 0; j < b->n; j++)
                    if (!strcmp(buf, b->s[j].name))
                        break;
                if (j == b->n) {
                    num = strtol(buf, &end, 10);
                    if (*buf && !*end && num > 0 && (size_t) num <= b->n)
                        j = (size_t) num - 1;
                }
                if (j < b->n) {
                    switch_sheet(&v, (int) j);
                } else
                    strcpy(v.msg, "Unknown worksheet");
            }
            break;
        case K_FORMAT_CELL:
            {
                int r0, c0, r1, c1;
                Snap snap;
                FormatDraft *draft;
                bounds(&v, &r0, &c0, &r1, &c1);
                if (filtered(&v) && r0 != r1) { strcpy(v.msg, "Clear filter before formatting multiple rows"); break; }
                if (book_bytes(b) > HISTORY_BYTES) { strcpy(v.msg, "Workbook too large for undoable formatting"); break; }
                draft = calloc(1, sizeof *draft);
                if (!draft) { strcpy(v.msg, "Not enough memory"); break; }
                if (choose_format(&v, draft, NULL)) {
                    snap_make(&snap, &v);
                    if (apply_format_draft(&v, draft, NULL, r0, c0, r1, c1, &snap)) {
                        hist_commit(&v.undo, &snap); hist_clear(&v.redo);
                        strcpy(v.msg, "Cell formatting applied");
                    } else snap_free(&snap);
                }
                free(draft);
                break;
            }
        case K_UNDERLINE:
        case K_CLEAR_DIRECT:
        case K_FONT_FAMILY:
        case K_FONT_SIZE:
        case K_WRAP_TOGGLE:
        case K_FORMAT_STYLE:
        case K_FORMAT_BOLD:
        case K_FORMAT_ITALIC:
        case K_FORMAT_ALIGN:
        case K_FORMAT_NUMBER:
        case K_FORMAT_COLOUR:
        case K_PICK_STYLE:
            {
                int r0 = v.row, r1 = v.row, c0 = v.col, c1 = v.col;
                char spec[EDIT_MAX + 8];
                Snap snap;
                CellStyle st;
                cell_style(b, v.sh, v.row, v.col, &st);
                spec[0] = 0;
                buf[0] = 0;
                if (k == K_FORMAT_BOLD)
                    strcpy(spec, st.bold ? "normal" : "bold");
                else if (k == K_FORMAT_ITALIC)
                    strcpy(spec, st.italic ? "roman" : "italic");
                else if (k == K_UNDERLINE)
                    strcpy(spec, st.underline ? "no-underline" : "underline");
                else if (k == K_CLEAR_DIRECT)
                    strcpy(spec, "clear-direct");
                else if (k == K_WRAP_TOGGLE)
                    strcpy(spec, st.wrap ? "nowrap" : "wrap");
                else if (k == K_FONT_FAMILY || k == K_FONT_SIZE) {
                    if (!choose_font(&v, k == K_FONT_SIZE, spec, sizeof spec)) break;
                } else if (k == K_PICK_STYLE || k == K_FORMAT_STYLE) {
                    if (!pick_style(&v, buf, sizeof buf))
                        break;
                    sprintf(spec, "style=%s", buf);
                } else if (k == K_FORMAT_NUMBER) {
                    if (!choose_number(&v, spec, sizeof spec, 0)) break;
                } else if (k == K_FORMAT_COLOUR) {
                    static const char *const targets[] = {"Text colour", "Background colour"};
                    int target = choose_value(&v, "Colour - choose target", targets, 2, 0);
                    if (target < 0 || !choose_colour(&v, target, spec, sizeof spec, 0)) break;
                } else {
                    static const char *const aligns[] = {"Left", "Centre", "Right"};
                    static const char *const values[] = {"left", "center", "right"};
                    int target = choose_value(&v, "Horizontal alignment", aligns, 3,
                                              st.align == 3 ? 1 : st.align == 2 ? 2 : 0);
                    if (target < 0) break;
                    strcpy(spec, values[target]);
                }
                bounds(&v, &r0, &c0, &r1, &c1);
                if (filtered(&v) && r0 != r1) {
                    strcpy(v.msg, "Clear filter before formatting multiple rows");
                    break;
                }
                if (book_bytes(b) > HISTORY_BYTES) {
                    strcpy(v.msg, "Workbook too large for undoable formatting");
                    break;
                }
                snap_make(&snap, &v);
                if (cell_format_range(b, v.sh, r0, c0, r1, c1, spec)) {
                    hist_commit(&v.undo, &snap);
                    hist_clear(&v.redo);
                    strcpy(v.msg, "Cell formatting applied");
                } else {
                    snap_free(&snap);
                    snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                }
                break;
            }
        case K_EDIT_STYLE:
            {
                char name[EDIT_MAX];
                Snap snap;
                FormatDraft *draft;
                if (managing) strcpy(name, selected_style);
                else if (!pick_style_for(&v, name, sizeof name, "Edit named style", 0)) break;
                if (book_bytes(b) > HISTORY_BYTES) { strcpy(v.msg, "Workbook too large for undoable style editing"); break; }
                draft = calloc(1, sizeof *draft);
                if (!draft) { strcpy(v.msg, "Not enough memory"); break; }
                if (choose_format(&v, draft, name)) {
                    snap_make(&snap, &v);
                    if (apply_format_draft(&v, draft, name, 0, 0, 0, 0, &snap)) {
                        hist_commit(&v.undo, &snap); hist_clear(&v.redo);
                        strcpy(v.msg, "Named style updated");
                    } else snap_free(&snap);
                }
                free(draft);
                break;
            }
        case K_NEW_STYLE:
            {
                char name[EDIT_MAX], value[EDIT_MAX];
                Snap snap;
                name[0] = value[0] = 0;
                if (!prompt(&v, "New style name: ", name, sizeof name))
                    break;
                if (!pick_style_for(&v, value, sizeof value, "Choose parent for new style", 1))
                    break;
                if (book_bytes(b) > HISTORY_BYTES) {
                    strcpy(v.msg, "Workbook too large for undoable style editing");
                    break;
                }
                snap_make(&snap, &v);
                if (named_style_change(b, name, value, NULL)) {
                    hist_commit(&v.undo, &snap);
                    hist_clear(&v.redo);
                    strcpy(v.msg, "Named style created; use Cell Style to apply it");
                    if (managing) strcpy(selected_style, name);
                } else {
                    snap_free(&snap);
                    snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                }
                break;
            }
        case K_REPARENT_STYLE:
        case K_RENAME_STYLE:
        case K_DELETE_STYLE:
        case K_DUP_STYLE:
            {
                char name[EDIT_MAX], value[EDIT_MAX];
                Snap snap;
                int mode = k == K_REPARENT_STYLE ? 0 : k == K_RENAME_STYLE ? 1 : k == K_DUP_STYLE ? 3 : 2;
                if (managing) strcpy(name, selected_style);
                else if (!pick_style_for(&v, name, sizeof name, mode == 0 ? "Reparent style" : mode == 1 ? "Rename style" : mode == 3 ? "Duplicate style" : "Delete unused style", 0))
                    break;
                value[0] = 0;
                if (mode == 2) {
                    if (confirm(&v, "Delete named style?", name, 0) != 0)
                        break;
                } else if (mode == 0) {
                    if (!pick_style_for(&v, value, sizeof value, "Choose new parent", 1)) break;
                } else if (!prompt(&v, "New style name: ", value, sizeof value))
                    break;
                if (book_bytes(b) > HISTORY_BYTES) {
                    strcpy(v.msg, "Workbook too large for undoable style editing");
                    break;
                }
                snap_make(&snap, &v);
                if (named_style_manage(b, name, value, mode)) {
                    hist_commit(&v.undo, &snap);
                    hist_clear(&v.redo);
                    if (v.clip_styles)
                        clip_free(&v);
                    if (managing && (mode == 1 || mode == 3)) strcpy(selected_style, value);
                    if (managing && mode == 2) selected_style[0] = 0;
                    strcpy(v.msg, "Named style updated");
                } else {
                    snap_free(&snap);
                    snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                }
                break;
            }
        case K_MERGE:
        case K_UNMERGE:
            {
                int r0, c0, r1, c1;
                Snap snap;
                bounds(&v, &r0, &c0, &r1, &c1);
                if (filtered(&v) || book_bytes(b) > HISTORY_BYTES) {
                    strcpy(v.msg, "Clear filter or reduce workbook size before merging");
                    break;
                }
                if (k == K_UNMERGE) {
                    r0 = v.row;
                    c0 = v.col;
                }
                snap_make(&snap, &v);
                if (book_merge(b, v.sh, r0, c0, r1, c1, k == K_UNMERGE)) {
                    hist_commit(&v.undo, &snap);
                    hist_clear(&v.redo);
                    v.selecting = 0;
                    v.row = r0;
                    v.col = c0;
                    strcpy(v.msg, k == K_MERGE ? "Cells merged" : "Cells unmerged");
                } else {
                    snap_free(&snap);
                    snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                }
                break;
            }
        case K_ROW_HEIGHT:
            {
                char *end;
                long height;
                if (row_fixed(b, v.sh, v.row))
                    sprintf(buf, "%d", row_height(b, v.sh, v.row));
                else
                    strcpy(buf, "auto");
                {
                    static const char *const modes[] = {"Automatic height", "Set height in lines"};
                    int mode = choose_value(&v, "Row height", modes, 2, row_fixed(b, v.sh, v.row) != 0);
                    if (mode < 0) break;
                    if (!mode) strcpy(buf, "auto");
                    else if (!strcmp(buf, "auto")) sprintf(buf, "%d", row_height(b, v.sh, v.row));
                }
                if (prompt(&v, "Row height (auto or lines): ", buf, sizeof buf)) {
                    height = strtol(buf, &end, 10);
                    if (!strcmp(buf, "auto")) {
                        height = 0;
                        end = buf + 4;
                    }
                    if (end == buf || *end || height < 0 || height > 100 || (!height && strcmp(buf, "auto")))
                        strcpy(v.msg, "Height must be auto or 1 to 100 lines");
                    else if (book_bytes(b) > HISTORY_BYTES)
                        strcpy(v.msg, "Workbook too large for undoable resizing");
                    else {
                        hist_push(&v.undo, &v);
                        if (row_resize(b, v.sh, v.row, (int) height)) {
                            hist_clear(&v.redo);
                            strcpy(v.msg, "Row resized");
                        } else {
                            hist_drop(&v.undo);
                            snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                        }
                    }
                }
                break;
            }
        case CTRL('w'):
            {
                char *end;
                long width;
                sprintf(buf, "%d", grid_width(&v, v.col));
                {
                    static const char *const modes[] = {"Set width in characters", "Fit to displayed cell contents"};
                    int mode = choose_value(&v, "Column width", modes, 2, 0);
                    if (mode < 0) break;
                    if (mode == 1) {
                        Sheet *sheet = &b->s[v.sh];
                        size_t i;
                        int best = 3, w;
                        Buf val = {0};
                        for (i = 0; i < sheet->n; i++) {
                            cell_display(b, v.sh, sheet->rows[i].row, v.col, &val);
                            if (val.s) {
                                char *start = val.s, *end;
                                do {
                                    end = strchr(start, '\n');
                                    w = input_width(start, end ? (size_t)(end-start) : strlen(start)) + 1;
                                    if (w > best) best = w;
                                    if (end) start = end + 1;
                                } while (end);
                            }
                            free(val.s); memset(&val, 0, sizeof val);
                        }
                        sprintf(buf, "%d", best > 200 ? 200 : best);
                    }
                }
                if (prompt(&v, "Column width (chars): ", buf, sizeof buf)) {
                    width = strtol(buf, &end, 10);
                    if (end == buf || *end || width < 3 || width > 200)
                        strcpy(v.msg, "Width must be 3 to 200 characters");
                    else {
                        oldn = v.undo.n;
                        hist_push(&v.undo, &v);
                        if (column_resize(b, v.sh, v.col, (int) width)) {
                            hist_clear(&v.redo);
                            strcpy(v.msg, "Column resized");
                        } else {
                            if (v.undo.n && v.undo.n >= oldn)
                                hist_drop(&v.undo);
                            snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                        }
                    }
                }
                break;
            }
        case K_INSERT_ROW:
        case K_INSERT_COL:
        case K_DELETE_ROW:
        case K_DELETE_COL:
            {
                int axis = k == K_INSERT_COL || k == K_DELETE_COL, delta = (k == K_INSERT_ROW ||
                    k == K_INSERT_COL) ? 1 : -1;
                if (delta < 0 && confirm(&v, axis ? "Delete current column?" : "Delete current row?",
                        "References will be adjusted.", 0) != 0)
                    break;
                if (book_bytes(b) > HISTORY_BYTES) {
                    strcpy(v.msg, "Workbook too large for undoable structural edit");
                    break;
                }
                {
                    Snap snap;
                    snap_make(&snap, &v);
                    if (book_structure(b, v.sh, axis, axis ? v.col : v.row, delta)) {
                        hist_commit(&v.undo, &snap);
                        hist_clear(&v.redo);
                        clear_filter(&v);
                        v.selecting = v.freeze_r = v.freeze_c = 0;
                        clip_free(&v);
                        strcpy(v.msg, "Structural edit complete");
                    } else {
                        snap_free(&snap);
                        snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                    }
                }
                break;
            }
        case K_LEFT:
            while (repeats-- > 0 && v.col > 0) v.col--;
            break;
        case K_RIGHT:
        case '\t':
            while (repeats-- > 0 && v.col < COLMAX - 1) v.col++;
            break;
        case K_UP:
            while (repeats-- > 0) {
                r = visible_row(&v, v.row - 1, -1);
                if (r < 0) break;
                v.row = r;
            }
            break;
        case K_DOWN:
            while (repeats-- > 0) {
                r = visible_row(&v, v.row + 1, 1);
                if (r >= ROWMAX) break;
                v.row = r;
            }
            break;
        case K_HOME:
            v.col = 0;
            break;
        case K_END:
            {
                Sheet *s = &b->s[v.sh];
                if (s->n)
                    v.row = s->rows[s->n - 1].row;
                break;
            }
        case K_PGUP:
            if (v.sh > 0) {
                switch_sheet(&v, v.sh - 1);
            }
            break;
        case K_PGDN:
            if ((size_t)(v.sh + 1) < b->n) {
                switch_sheet(&v, v.sh + 1);
            }
            break;
        case K_F2:
        case '\r':
        case '\n':
            edit(&v, 0);
            break;
        case K_DEL:
        case 127:
        case 8:
            if (v.selecting)
                clear_contents(&v);
            else
                edit(&v, -1);
            break;
        case CTRL('s'):
            if (save_view(&v))
                recovery_clear();
            snprintf(v.msg, sizeof v.msg, "%s", error_msg);
            break;
        case CTRL('q'):
            if (b->dirty) {
                k = confirm(&v, "Unsaved changes.", "Discard changes or save them.", 1);
                if (k == 1) {
                    if (save_view(&v)) {
                        recovery_clear();
                        if (strstr(error_msg, "stale")) {
                            snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                        } else
                            done = 1;
                    } else
                        snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                } else if (k == 0) {
                    discard = 1;
                    done = 1;
                }
            } else
                done = 1;
            break;
        case CTRL('g'):
            buf[0] = 0;
            if (prompt(&v, "Go to cell: ", buf, sizeof buf)) {
                p = buf;
                if (cell_address(&p, &r, &c) && !*p) {
                    v.row = r;
                    v.col = c;
                } else
                    strcpy(v.msg, "Invalid cell address");
            }
            break;
        case CTRL('n'):
            buf[0] = 0;
            if (prompt(&v, "New sheet: ", buf, sizeof buf)) {
                oldn = v.undo.n;
                hist_push(&v.undo, &v);
                if (book_add_sheet(b, buf)) {
                    hist_clear(&v.redo);
                    switch_sheet(&v, (int) b->n - 1);
                } else {
                    if (v.undo.n && v.undo.n >= oldn)
                        hist_drop(&v.undo);
                    snprintf(v.msg, sizeof v.msg, "%s", error_msg);
                }
            }
            break;
        case CTRL('z'):
            if (!history(&v, &v.undo, &v.redo))
                strcpy(v.msg, "Nothing to undo");
            break;
        case CTRL('y'):
            if (!history(&v, &v.redo, &v.undo))
                strcpy(v.msg, "Nothing to redo");
            break;
        default:
            if (k >= 32 && k <= 255)
                edit(&v, k);
            break;
        }
    }
    if (!b->dirty || discard)
        recovery_clear();
    else if (autosave || recovery_path) {
        recovery_tick(1);
        if (recovery_path)
            fprintf(stderr, "\nRecovery copy (if saved): %s\n", recovery_path);
        free(recovery_path);
        recovery_path = NULL;
    }
    free(recovered_path);
    recovered_path = NULL;
    recovery_view = NULL;
    store_place(&v);
    view_save(b, v.places, v.sh, v.hidden, v.filter_first, v.filter_last);
    clear_filter(&v);
    free(v.places);
    free(v.tabs);
    for (r = 0; r < ROW_PAINT_SLOTS; r++) free(row_paint[r].bytes.s);
    free(row_scratch.s);
    clip_free(&v);
    hist_clear(&v.undo);
    hist_clear(&v.redo);
    restore();
    return 0;
}

static void usage(void)
{
    puts("Oddsheet 0.9pl16 - native ODS terminal spreadsheet\nUsage: oddsheet [workbook.ods [commands...]]\n  --default-config   --keybindings   --recoveries\n  --sheet NAME   --add-sheet NAME   --set A1 VALUE   --get A1\n  --rename-sheet NAME  --delete-sheet  --move-sheet POSITION\n  --insert-row A1  --delete-row A1  --insert-column A1  --delete-column A1\n  --format A1:B2 SPEC   --list-styles  --list-named-styles\n  --row-height A1 LINES|auto\n  --merge A1:B2  --unmerge A1\n  --rename-style OLD NEW  --reparent-style NAME PARENT  --delete-style NAME\n  --new-style NAME PARENT (use - for default)   --edit-style NAME SPEC\n  --print-ps FILE RANGE OPTIONS (auto or A1:D20; native,fit,landscape,grid,headings)\n  --clear A1:B2  --move-range A1:B2 D4\n  --import-csv PATH comma|semicolon|tab NAME\n  --export-csv PATH comma|semicolon|tab RANGE\n  --export-pdf PATH RANGE OPTIONS\n  --validation-list RANGE COUNT VALUE ...\n  --define-database NAME RANGE header|noheader\n  --native-filter RANGE FIELD OP text|number VALUE header|noheader\n  --native-multi RANGE and|or header|noheader COUNT FIELD OP TYPE VALUE ...\n  --clear-native-filter  --reapply-native-filter\n  --page-setup RANGE PAPER ORIENTATION MARGINS SCALE FLAGS\n  --print-area RANGE   --rich-format A1 START COUNT SPEC (bold/italic/underline/font/size/fg and corresponding off values)\n  --rich-set A1 RUN TEXT  --rich-runs A1\n  --save         --save-as PATH    --list-sheets\nWithout a filename: new untitled workbook. Without commands: interactive editor. Batch changes are saved only with --save or --save-as.");
}

int main(int argc, char **argv)
{
    Book b = {0};
    int i, sh = 0, r, c, rc = 0;
    size_t j;
    const char *p;
    Buf out = {0};
    const char *profile_path = getenv("ODDSHEET_PROFILE");
    ProfileSample sample;
    if (profile_path && *profile_path) {
        profile_log = fopen(profile_path, "a");
        if (!profile_log) perror("ODDSHEET_PROFILE");
    }
    setlocale(LC_CTYPE, "");
    setlocale(LC_NUMERIC, "C");
    if (argc >= 2 && (!strcmp(argv[1], "--default-config") || !strcmp(argv[1], "--keybindings"))) {
        print_config(!strcmp(argv[1], "--keybindings"));
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "--recoveries"))
        return recovery_list();
    if (argc >= 2 && !strcmp(argv[1], "--version")) {
        puts("Oddsheet 0.9pl16");
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "--help")) {
        usage();
        return 0;
    }
    profile_start(&sample);
    if (!book_open(&b, argc >= 2 ? argv[1] : NULL)) {
        fprintf(stderr, "Oddsheet: %s\n", error_msg);
        book_free(&b);
        return 1;
    }
    profile_end(&sample, "open_total");
    if (argc <= 2)
        rc = interactive(&b);
    else
        for (i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "--sheet") && i + 1 < argc) {
                p = argv[++i];
                for (j = 0; j < b.n; j++)
                    if (!strcmp(p, b.s[j].name))
                        break;
                if (j == b.n) {
                    err("Unknown sheet: %s", p);
                    rc = 1;
                    break;
                }
                sh = (int) j;
            } else if (!strcmp(argv[i], "--add-sheet") && i + 1 < argc) {
                if (!book_add_sheet(&b, argv[++i])) {
                    rc = 1;
                    break;
                }
                sh = (int) b.n - 1;
            } else if (!strcmp(argv[i], "--rename-sheet") && i + 1 < argc) {
                if (!book_manage_sheet(&b, sh, 0, argv[++i], 0)) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--delete-sheet")) {
                if (!book_manage_sheet(&b, sh, 1, NULL, 0)) {
                    rc = 1;
                    break;
                }
                if ((size_t) sh >= b.n)
                    sh = (int) b.n - 1;
            } else if (!strcmp(argv[i], "--move-sheet") && i + 1 < argc) {
                char *end;
                long dest = strtol(argv[++i], &end, 10);
                if (*end || dest < 1 || (size_t) dest > b.n || !book_manage_sheet(&b, sh, 2, NULL,
                        (int) dest - 1)) {
                    rc = 1;
                    break;
                }
                sh = (int) dest - 1;
            } else if (!strcmp(argv[i], "--list-named-styles")) {
                for (j = 0; j < b.styles.count; j++) {
                    p = named_style_at(&b.styles, j);
                    if (p)
                        puts(p);
                }
            } else if (!strcmp(argv[i], "--list-styles")) {
                int part;
                XmlTree *t;
                const char *name, *family;
                for (part = 0; part < 2; part++) {
                    t = part ? &b.styles : &b.tree;
                    for (j = 0; j < t->count; j++) {
                        name = xml_attr(&t->n[j], NS_STY "|name");
                        family = xml_attr(&t->n[j], NS_STY "|family");
                        if (name && family && !strcmp(family, "table-cell"))
                            puts(name);
                    }
                }
            } else if (!strcmp(argv[i], "--list-sheets")) {
                for (j = 0; j < b.n; j++)
                    puts(b.s[j].name);
            } else if ((!strcmp(argv[i], "--set") && i + 2 < argc) || (!strcmp(argv[i], "--get") &&
                    i + 1 < argc)) {
                int setting = !strcmp(argv[i], "--set");
                p = argv[++i];
                if (!cell_address(&p, &r, &c) || *p) {
                    err("Invalid cell address: %s", argv[i]);
                    rc = 1;
                    break;
                }
                if (setting) {
                    if (!cell_edit(&b, sh, r, c, argv[++i])) {
                        rc = 1;
                        break;
                    }
                } else {
                    cell_display(&b, sh, r, c, &out);
                    puts(out.s ? out.s : "");
                    free(out.s);
                    memset(&out, 0, sizeof out);
                }
            } else if ((!strcmp(argv[i], "--insert-row") || !strcmp(argv[i], "--delete-row") || !strcmp(argv[i],
                        "--insert-column") || !strcmp(argv[i], "--delete-column")) && i + 1 < argc) {
                int axis = strstr(argv[i], "column") != NULL, delta = strstr(argv[i], "insert") ? 1 : -1;
                p = argv[++i];
                if (!cell_address(&p, &r, &c) || *p) {
                    err("Invalid cell address");
                    rc = 1;
                    break;
                }
                if (!book_structure(&b, sh, axis, axis ? c : r, delta)) {
                    rc = 1;
                    break;
                }
            } else if ((!strcmp(argv[i], "--new-style") || !strcmp(argv[i], "--edit-style")) && i + 2 < argc) {
                int creating = !strcmp(argv[i], "--new-style");
                const char *name = argv[++i], *arg;
                arg = argv[++i];
                if (!named_style_change(&b, name, creating ? (!strcmp(arg, "-") ? "" : arg) : NULL,
                        creating ? NULL : arg)) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--row-height") && i + 2 < argc) {
                char *end;
                long height;
                p = argv[++i];
                if (!cell_address(&p, &r, &c) || *p) {
                    err("Invalid cell address");
                    rc = 1;
                    break;
                }
                height = strtol(argv[++i], &end, 10);
                if (!strcmp(argv[i], "auto")) {
                    height = 0;
                    end = argv[i] + 4;
                }
                if (*end || height < 0 || height > 100 || (!height && strcmp(argv[i], "auto")) || !row_resize(&b, sh, r,
                        (int) height)) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--sort-keys") && i + 3 < argc) {
                int r1, c1, keys[8], desc[8], nkeys = 0, header;
                char *end;
                long n;
                p = argv[++i];
                if (!cell_address(&p, &r, &c) || *p++ != ':' || !cell_address(&p, &r1, &c1) || *p) {
                    err("Invalid sort range");
                    rc = 1;
                    break;
                }
                p = argv[++i];
                while (*p && nkeys < 8) {
                    n = strtol(p, &end, 10);
                    if (end == p || n < 1 || n > COLMAX || (*end != 'a' && *end != 'd'))
                        break;
                    keys[nkeys] = (int) n - 1;
                    desc[nkeys++] = *end++ == 'd';
                    if (!*end) {
                        p = end;
                        break;
                    }
                    if (*end++ != ',' || !*end)
                        break;
                    p = end;
                }
                if (*p || !nkeys) {
                    err("Invalid sort keys");
                    rc = 1;
                    break;
                }
                p = argv[++i];
                header = !strcmp(p, "header");
                if (!header && strcmp(p, "noheader")) {
                    err("Use header or noheader");
                    rc = 1;
                    break;
                }
                if (!book_sort_keys(&b, sh, r, c, r1, c1, keys, desc, nkeys, header)) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--sort") && i + 4 < argc) {
                int r1, c1, key, desc, header;
                char *end;
                long n;
                p = argv[++i];
                if (!cell_address(&p, &r, &c) || *p++ != ':' || !cell_address(&p, &r1, &c1) || *p) {
                    err("Invalid sort range");
                    rc = 1;
                    break;
                }
                n = strtol(argv[++i], &end, 10);
                if (*end || n < 1 || n > COLMAX) {
                    err("Invalid sort key");
                    rc = 1;
                    break;
                }
                key = (int) n - 1;
                p = argv[++i];
                desc = !strcmp(p, "desc");
                if (!desc && strcmp(p, "asc")) {
                    err("Use asc or desc");
                    rc = 1;
                    break;
                }
                p = argv[++i];
                header = !strcmp(p, "header");
                if (!header && strcmp(p, "noheader")) {
                    err("Use header or noheader");
                    rc = 1;
                    break;
                }
                if (!book_sort(&b, sh, r, c, r1, c1, key, desc, header)) {
                    rc = 1;
                    break;
                }
            } else if ((!strcmp(argv[i], "--rename-style") || !strcmp(argv[i], "--reparent-style") || !strcmp(argv[i],
                        "--delete-style")) && i + 1 < argc) {
                int mode = !strcmp(argv[i], "--rename-style") ? 1 : !strcmp(argv[i], "--delete-style") ? 2 : 0;
                const char *name = argv[++i], *arg = "";
                if (mode != 2) {
                    if (i + 1 >= argc) {
                        rc = 1;
                        break;
                    }
                    arg = argv[++i];
                    if (mode == 0 && !strcmp(arg, "-"))
                        arg = "";
                }
                if (!named_style_manage(&b, name, arg, mode)) {
                    rc = 1;
                    break;
                }
            } else if ((!strcmp(argv[i], "--merge") || !strcmp(argv[i], "--unmerge")) && i + 1 < argc) {
                int r1, c1, unmerge = !strcmp(argv[i], "--unmerge");
                p = argv[++i];
                if (!cell_address(&p, &r, &c)) {
                    err("Invalid merge range");
                    rc = 1;
                    break;
                }
                r1 = r;
                c1 = c;
                if (*p == ':' && !unmerge) {
                    p++;
                    if (!cell_address(&p, &r1, &c1)) {
                        err("Invalid merge range");
                        rc = 1;
                        break;
                    }
                }
                if (*p || !book_merge(&b, sh, r, c, r1, c1, unmerge)) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--format") && i + 2 < argc) {
                int r1, c1;
                p = argv[++i];
                if (!cell_address(&p, &r, &c)) {
                    err("Invalid range");
                    rc = 1;
                    break;
                }
                r1 = r;
                c1 = c;
                if (*p == ':') {
                    p++;
                    if (!cell_address(&p, &r1, &c1)) {
                        err("Invalid range");
                        rc = 1;
                        break;
                    }
                }
                if (*p || !cell_format_range(&b, sh, r, c, r1, c1, argv[++i])) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--validation-list") && i + 2 < argc) {
                const char *area = argv[++i];
                int count;
                if (!positive(argv[++i], &count) || count > argc-i-1 ||
                    !book_validation_list(&b, sh, area, count, (const char **)(argv+i+1))) {
                    rc = 1; break;
                }
                i += count;
            } else if (!strcmp(argv[i], "--define-database") && i + 3 < argc) {
                const char *name = argv[++i], *area = argv[++i], *head = argv[++i];
                if ((strcmp(head, "header") && strcmp(head, "noheader")) ||
                    !book_database_define(&b, sh, name, area, !strcmp(head, "header"))) {
                    rc = 1; break;
                }
            } else if (!strcmp(argv[i], "--native-multi") && i + 4 < argc) {
                const char *area = argv[++i], *mode = argv[++i], *head = argv[++i];
                NativeKey keys[NATIVE_KEYS];
                int count, k;
                if (!positive(argv[++i], &count) || count > NATIVE_KEYS || count > (argc-i-1)/4 ||
                    (strcmp(mode,"and") && strcmp(mode,"or")) || (strcmp(head,"header") && strcmp(head,"noheader"))) {
                    err("Invalid native multi filter arguments"); rc = 1; break;
                }
                for (k = 0; k < count; k++) {
                    if (!positive(argv[++i], &keys[k].field)) break;
                    keys[k].op = argv[++i]; keys[k].type = argv[++i]; keys[k].value = argv[++i];
                }
                if (k != count || !book_native_multi(&b,sh,area,keys,count,!strcmp(mode,"or"),!strcmp(head,"header"))) {
                    rc = 1; break;
                }
            } else if (!strcmp(argv[i], "--native-filter") && i + 6 < argc) {
                const char *area = argv[++i], *field = argv[++i], *op = argv[++i], *type = argv[++i], *value = argv[++i],
                *head = argv[++i];
                int f;
                if (!positive(field, &f) || (strcmp(head, "header") && strcmp(head, "noheader"))) {
                    err("Invalid filter field or header option");
                    rc = 1;
                    break;
                }
                if (!book_native_filter(&b, sh, area, f, op, type, value, !strcmp(head, "header"))) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--reapply-native-filter")) {
                if (!book_native_reapply(&b, sh)) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--clear-native-filter")) {
                if (!book_native_clear(&b, sh)) {
                    rc = 1;
                    break;
                }
            } else if ((!strcmp(argv[i], "--clear") && i + 1 < argc) || (!strcmp(argv[i], "--move-range") &&
                    i + 2 < argc)) {
                int move = !strcmp(argv[i], "--move-range"), r1, c1, dr = 0, dc = 0;
                p = argv[++i];
                if (!cell_address(&p, &r, &c)) {
                    err("Invalid range");
                    rc = 1;
                    break;
                }
                r1 = r;
                c1 = c;
                if (*p == ':') {
                    p++;
                    if (!cell_address(&p, &r1, &c1)) {
                        err("Invalid range");
                        rc = 1;
                        break;
                    }
                }
                if (*p || r1 < r || c1 < c) {
                    err("Invalid range");
                    rc = 1;
                    break;
                }
                if (move) {
                    p = argv[++i];
                    if (!cell_address(&p, &dr, &dc) || *p) {
                        err("Invalid move destination");
                        rc = 1;
                        break;
                    }
                }
                if (move ? !book_move_range(&b, sh, r, c, r1, c1, dr, dc) : !book_clear_range(&b, sh, r, c, r1,
                        c1)) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--export-csv") && i + 3 < argc) {
                const char *path = argv[++i], *delim = argv[++i], *area = argv[++i];
                if (!book_export_csv(&b, sh, path, delim, area)) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--export-pdf") && i + 3 < argc) {
                const char *path = argv[++i], *area = argv[++i], *opts = argv[++i];
                if (!sheet_pdf(&b, sh, path, area, opts)) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--import-csv") && i + 3 < argc) {
                const char *path = argv[++i], *delim = argv[++i], *name = argv[++i];
                if (!book_import_csv(&b, path, delim, name)) {
                    rc = 1;
                    break;
                }
                sh = (int) b.n - 1;
            } else if (!strcmp(argv[i], "--print-area") && i + 1 < argc) {
                if (!book_print_area(&b, sh, argv[++i])) {
                    rc = 1;
                    break;
                }
            } else if (!strcmp(argv[i], "--page-setup") && i + 6 < argc) {
                PageSetup setup;
                const char *area = argv[++i], *paper = argv[++i], *orient = argv[++i], *margins = argv[++i],
                *scale = argv[++i], *flags = argv[++i];
                if (!sheet_page_parse(&setup, area, paper, orient, margins, scale, flags) || !book_page_setup(&b, sh,
                        &setup)) {
                    rc = 1;
                    break;
                }
            } else if ((!strcmp(argv[i], "--rich-format") && i + 4 < argc) || (!strcmp(argv[i], "--rich-set") &&
                    i + 3 < argc) || (!strcmp(argv[i], "--rich-runs") && i + 1 < argc)) {
                int kind = !strcmp(argv[i], "--rich-format") ? 2 : !strcmp(argv[i], "--rich-set") ? 1 : 0, a, n,
                run;
                p = argv[++i];
                if (!cell_address(&p, &r, &c) || *p) {
                    err("Invalid cell address");
                    rc = 1;
                    break;
                }
                if (kind == 2) {
                    if (!positive(argv[++i], &a) || !positive(argv[++i], &n) || !book_rich_format(&b, sh, r, c, a, n,
                            argv[++i])) {
                        rc = 1;
                        break;
                    }
                } else if (kind == 1) {
                    if (!positive(argv[++i], &a) || !book_rich_set(&b, sh, r, c, a, argv[++i])) {
                        rc = 1;
                        break;
                    }
                } else {
                    n = book_rich_run(&b, sh, r, c, 0, NULL, NULL);
                    if (!n) {
                        rc = 1;
                        break;
                    }
                    for (run = 1; run <= n; run++) {
                        Buf text = {0}, style = {0};
                        book_rich_run(&b, sh, r, c, run, &text, &style);
                        printf("%d [%s] %s\n", run, style.s ? style.s : "plain", text.s ? text.s : "");
                        free(text.s);
                        free(style.s);
                    }
                }
            } else if (!strcmp(argv[i], "--print-ps") && i + 3 < argc) {
                const char *path = argv[++i], *area = argv[++i], *opts = argv[++i];
                if (!sheet_print(&b, sh, path, area, opts)) {
                    rc = 1;
                    break;
                }
                fprintf(stderr, "%s\n", error_msg);
            } else if (!strcmp(argv[i], "--save-as") && i + 1 < argc) {
                if (!book_save_as(&b, argv[++i])) {
                    rc = 1;
                    break;
                }
                fprintf(stderr, "%s\n", error_msg);
            } else if (!strcmp(argv[i], "--save")) {
                if (!book_save(&b)) {
                    rc = 1;
                    break;
                }
                fprintf(stderr, "%s\n", error_msg);
            } else {
                err("Unknown or incomplete command: %s", argv[i]);
                rc = 1;
                break;
            }
        }
    if (rc && *error_msg)
        fprintf(stderr, "Oddsheet: %s\n", error_msg);
    book_free(&b);
    return rc;
}
