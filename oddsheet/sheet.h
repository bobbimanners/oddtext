#ifndef ODDSHEET_H
#define ODDSHEET_H
#include "odf.h"
#include "odfzip.h"
#include <time.h>
#include <sys/time.h>
enum { PROF_CELL, PROF_STYLE, PROF_STYLE_PROBE, PROF_PROPERTY, PROF_FORMULA_HIT, PROF_FORMULA_MISS, PROF_HEIGHT, PROF_RECALC, PROF_PROP_HIT, PROF_CELL_STYLE_HIT, PROF_DATA_PROBE, PROF_DATA_HIT, PROF_CACHE_RESET, PROF_COUNT };
extern FILE *profile_log;
extern unsigned long profile_counts[PROF_COUNT];
#define PROFILE_COUNT(n) do { if (profile_log) profile_counts[n]++; } while (0)
typedef struct { struct timeval wall; clock_t cpu; unsigned long counts[PROF_COUNT]; } ProfileSample;
void profile_start(ProfileSample *s);
void profile_end(ProfileSample *s, const char *phase);
#define T(x) NS_TABLE "|" x
#define O(x) NS_OFF "|" x
#define X(x) NS_TXT "|" x
#define ROWMAX 1048576
#define COLMAX 16384
#define OFNS "urn:oasis:names:tc:opendocument:xmlns:of:1.2"
#define ODSMIME "application/vnd.oasis.opendocument.spreadsheet"
typedef struct {
    size_t node;
    int col, count;
    char *text, *formula_text;
    int state, error, result_kind;
    double value;
} Cell;
typedef struct {
    size_t node;
    int row, count;
    Cell *cells;
    size_t n, cap;
} Row;
typedef struct {
    size_t node;
    int col, count;
} Column;
typedef struct {
    size_t node;
    char *name;
    Row *rows;
    size_t n, cap;
    Column *columns;
    size_t nc, cc;
} Sheet;
typedef struct {
    XmlTree tree, styles;
    Sheet *s;
    size_t n, cap;
    char *path;
    struct stat st;
    int existing, dirty, styles_dirty;
} Book;
typedef struct {
    int row, col, top, left, freeze_r, freeze_c;
} Place;
int view_load(Book *b, Place *places, unsigned char **hidden, int *first, int *last);
void view_save(Book *b, const Place *places, int active, const unsigned char *hidden, int first, int last);
typedef struct {
    int bold, italic, underline, align, fg, bg, wrap, valign;
} CellStyle;
int date_epoch(Book *b, double *epoch);
int date_value(Book *b, const char *s, double *v);
int date_make(Book *b, int y, int m, int d, double *v);
int date_parts(Book *b, double v, int *y, int *m, int *d, int *h, int *mi, int *s);
int date_today(Book *b, double *v);
int time_value(const char *s, double *v);
int number_display(Book *b, int sh, int row, int col, double value, Buf *out);
void number_style_summary(Book *b, const char *name, char *out, size_t cap);
const char *style_property_source(Book *b, const char *name, const char *group, const char *key, const char **source);
const char *style_property(Book *b, const char *name, const char *group, const char *key);
const char *cell_style_name(Book *b, int sh, int row, int col);
XmlNode *lookup_cell_style(Book *b, const char *name, XmlTree **t);
int named_style_manage(Book *b, const char *name, const char *arg, int mode);
int named_style_change(Book *b, const char *name, const char *parent, const char *spec);
int clip_style_export(Book *b, int sh, int row, int col, Buf *out);
int clip_style_import(const char *xml, const char *style, const char *data, Buf *out);
int book_clip_style(Book *b, const char *xml, char *name);
int formula_shared(Book *b, const char *f, int owner);
int cell_format_range(Book *b, int sh, int r0, int c0, int r1, int c1, const char *spec);
int row_fixed(Book *b, int sh, int row);
int row_height(Book *b, int sh, int row);
int row_resize(Book *b, int sh, int row, int height);
/* Display conversion only; native ODF and print widths remain physical. */
#define DEFAULT_COLUMN_CHAR_POINTS 6.0
extern double column_char_points;
int column_width(Book *b, int sh, int col);
int column_resize(Book *b, int sh, int col, int width);
void rich_style(Book *b, const char *name, CellStyle *out);
XmlNode *lookup_text_style(Book *b, const char *name, XmlTree **t);
void cell_style(Book *b, int sh, int row, int col, CellStyle *out);
enum { E_OK, E_VALUE, E_DIV, E_REF, E_CYCLE, E_UNSUPPORTED, E_LIMIT, E_NUM, E_NA};
const char *error_text(int e);
int book_parse(Book *b, const char *xml, size_t len);
int book_open(Book *b, const char *path);
int book_save(Book *b);
int book_save_as(Book *b, const char *path);
int book_recovery(Book *b, const char *path);
char *recovery_candidate(const char *original);
char *recovery_create(const char *original);
void recovery_remove(char *path);
int recovery_list(void);
void book_free(Book *b);
void book_recalc(Book *b);
Cell *book_cell(Book *b, int sheet, int row, int col, Row **rr);
const char *cell_attr(Book *b, Cell *c, const char *key);
int cell_edit(Book *b, int sheet, int row, int col, const char *input);
int book_rich_run(Book *b, int sh, int row, int col, int run, Buf *text, Buf *style);
int book_rich_set(Book *b, int sh, int row, int col, int run, const char *value);
int book_rich_format(Book *b, int sh, int row, int col, int start, int count, const char *kind);
int book_manage_sheet(Book *b, int sh, int mode, const char *name, int dest);
int formula_sheet_manage(Book *b, const char *f, int owner, int target, int mode, const char *name, Buf *out);
int book_add_sheet(Book *b, const char *name);
int book_export_csv(Book *b, int sh, const char *path, const char *delimiter, const char *area);
int book_used_range(Book *b, int sh, int *r1, int *c1);
int book_import_csv(Book *b, const char *path, const char *delimiter, const char *name);
int cell_span(Book *b, int sh, int row, int col, int *nr, int *nc);
int book_merge(Book *b, int sh, int r0, int c0, int r1, int c1, int undo);
int cell_simple(Book *b, Cell *c);
int cell_editable(Book *b, Cell *c);
int cell_covered(Book *b, Cell *c);
void cell_display(Book *b, int sheet, int row, int col, Buf *out);
void cell_input(Book *b, int sheet, int row, int col, Buf *out);
void cell_name(int row, int col, char *out);
int cell_address(const char **p, int *row, int *col);
int formula_result(Book *b, int sheet, int row, int col, double *number, const char **text, int depth);
int formula_eval(Book *b, int sheet, int row, int col, double *result, int depth);
int formula_encode(const char *input, Buf *out);
int formula_shift(const char *f, int dr, int dc, int ds, Buf *out);
int formula_structure(Book *b, const char *f, int owner, int target, int axis, int at, int delta, Buf *out);
int book_sort_keys(Book *b, int sh, int r0, int c0, int r1, int c1, const int *keys, const int *desc, int nkeys,
    int header);
int book_sort(Book *b, int sh, int r0, int c0, int r1, int c1, int key, int desc, int header);
int book_clear_range(Book *b, int sh, int r0, int c0, int r1, int c1);
int book_move_range(Book *b, int sh, int r0, int c0, int r1, int c1, int dest_r, int dest_c);
int formula_move(Book *b, const char *f, int owner, int sh, int r0, int c0, int r1, int c1, int dr, int dc,
    Buf *out);
int book_structure(Book *b, int sh, int axis, int at, int delta);
int formula_decode(const char *input, Buf *out);
int book_refresh_cache(Book *b, Buf *out, int *unsupported);
double print_length(const char *v, double fallback);
double column_points(Book *b, int sh, int col);
double row_points(Book *b, int sh, int row);
int print_axis_info(Book *b, int sh, int axis, int at, int *header, int *before, int *after);
int cell_print_font(Book *b, int sh, int r, int c);
const char *cell_print_border(Book *b, int sh, int r, int c, const char *side);
double cell_print_size(Book *b, int sh, int row, int col);
const char *sheet_master(Book *b, int sh);
typedef struct {
    double pw, ph, l, r, t, b;
    int scale, grid, headings, landscape;
    char area[128];
} PageSetup;
int sheet_page_info(Book *b, int sh, PageSetup *p);
int sheet_page_parse(PageSetup *p, const char *area, const char *paper, const char *orient, const char *margins,
    const char *scale, const char *flags);
int book_page_setup(Book *b, int sh, const PageSetup *p);
int book_print_area(Book *b, int sh, const char *area);
int sheet_native_range(const char *p, const char *sheet, int *r0, int *c0, int *r1, int *c1);
int book_validation_list(Book *b, int sh, const char *area, int count, const char **values);
int book_database_define(Book *b, int sh, const char *name, const char *area, int header);
int book_database_get(Book *b, int sh, const char *name, int *r0, int *c0, int *r1, int *c1);
int book_native_status(Book *b, int sh);
#define NATIVE_KEYS 8
typedef struct {
    int field;
    const char *op, *type, *value;
} NativeKey;
int book_native_multi(Book *b, int sh, const char *area, const NativeKey *keys, int count, int any, int header);
int book_native_filter(Book *b, int sh, const char *area, int field, const char *op, const char *type, const char *value,
    int header);
int book_native_reapply(Book *b, int sh);
int book_native_clear(Book *b, int sh);
int print_run(const char *command, const char *path, int output);
int print_preview(const char *command, const char *path);
char *sheet_print_temp(Book *b, int sh, const char *area, const char *options);
int sheet_pdf(Book *b, int sh, const char *path, const char *area, const char *options);
int sheet_print(Book *b, int sh, const char *path, const char *area, const char *options);
#endif
