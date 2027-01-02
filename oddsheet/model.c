#include <limits.h>
/* ODS source XML is authoritative; indexes represent repeated rows/cells as runs. */
#include "calc.h"
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <fcntl.h>
#include <unistd.h>
#define RAW(b) ((b)->tree.raw[0])
static int is(XmlNode *n, const char *s)
{
    return n->kind == XN_ELEMENT && !strcmp(n->name, s);
}

static int repeat(XmlNode *n, const char *key, int max)
{
    const char *v = xml_attr(n, key);
    char *end;
    long k;
    if (!v)
        return 1;
    errno = 0;
    k = strtol(v, &end, 10);
    return errno || *end || k < 1 || k > max ? 0 : (int) k;
}

static void *grow(void *p, size_t *cap, size_t size)
{
    *cap = *cap ? *cap*2 : 16;
    return xrealloc(p, *cap*size);
}

static void text_walk(XmlTree *t, size_t id, Buf *out)
{
    XmlNode *n = &t->n[id];
    size_t k;
    int i, count;
    if (n->kind == XN_TEXT) {
        str(out, n->value);
        return;
    }
    if (is(n, X("s"))) {
        count = repeat(n, X("c"), 4096);
        for (i = 0; i < count; i++)
            str(out, " ");
        return;
    }
    if (is(n, X("tab"))) {
        str(out, " ");
        return;
    }
    if (is(n, X("line-break"))) {
        str(out, "\n");
        return;
    }
    for (k = n->first; k != NO_NODE; k = t->n[k].next)
        text_walk(t, k, out);
}

static char *cell_text(XmlTree *t, XmlNode *n)
{
    Buf out = {0};
    size_t k;
    const char *v;
    int paragraphs = 0;
    for (k = n->first; k != NO_NODE; k = t->n[k].next)
        if (is(&t->n[k], X("p"))) {
            if (paragraphs++)
                str(&out, "\n");
            text_walk(t, k, &out);
        }
    if (!out.s) {
        v = xml_attr(n, O("string-value"));
        if (!v)
            v = xml_attr(n, O("value"));
        if (!v)
            v = xml_attr(n, O("date-value"));
        if (!v)
            v = xml_attr(n, O("boolean-value"));
        if (!v)
            v = xml_attr(n, O("time-value"));
        out.s = xs(v ? v : "");
    }
    return out.s;
}

static void clear_index(Book *b)
{
    size_t i, j, k;
    for (i = 0; i < b->n; i++) {
        Sheet *s = &b->s[i];
        for (j = 0; j < s->n; j++) {
            Row *r = &s->rows[j];
            for (k = 0; k < r->n; k++) {
                free(r->cells[k].text);
                free(r->cells[k].formula_text);
            }
            free(r->cells);
        }
        free(s->rows);
        free(s->columns);
        free(s->name);
    }
    free(b->s);
    b->s = NULL;
    b->n = b->cap = 0;
    tree_free(&b->tree);
}

void book_free(Book *b)
{
    clear_index(b);
    tree_free(&b->styles);
    free(b->path);
    memset(b, 0, sizeof *b);
}

static int index_rows(Book *b, Sheet *s, size_t parent, int *row)
{
    XmlTree *t = &b->tree;
    size_t i, j;
    int col, nr, nc;
    Row *r;
    Cell *c;
    for (i = t->n[parent].first; i != NO_NODE; i = t->n[i].next) {
        XmlNode *n = &t->n[i];
        if (is(n, T("table-row-group")) || is(n, T("table-header-rows")) || is(n, T("table-rows"))) {
            if (!index_rows(b, s, i, row))
                return 0;
            continue;
        }
        if (!is(n, T("table-row")))
            continue;
        nr = repeat(n, T("number-rows-repeated"), ROWMAX);
        if (!nr || *row > ROWMAX - nr)
            return 0;
        if (s->n == s->cap)
            s->rows = grow(s->rows, &s->cap, sizeof *s->rows);
        r = &s->rows[s->n++];
        memset(r, 0, sizeof *r);
        r->node = i;
        r->row = *row;
        r->count = nr;
        *row += nr;
        col = 0;
        for (j = n->first; j != NO_NODE; j = t->n[j].next) {
            XmlNode *cn = &t->n[j];
            if (!is(cn, T("table-cell")) && !is(cn, T("covered-table-cell")))
                continue;
            nc = repeat(cn, T("number-columns-repeated"), COLMAX);
            if (!nc || col > COLMAX - nc)
                return 0;
            if (r->n == r->cap)
                r->cells = grow(r->cells, &r->cap, sizeof *r->cells);
            c = &r->cells[r->n++];
            memset(c, 0, sizeof *c);
            c->node = j;
            c->col = col;
            c->count = nc;
            c->text = cell_text(t, cn);
            col += nc;
        }
    }
    return 1;
}

static int index_columns(Book *b, Sheet *s, size_t parent, int *col)
{
    size_t i;
    int count;
    Column *c;
    XmlTree *t = &b->tree;
    for (i = t->n[parent].first; i != NO_NODE; i = t->n[i].next) {
        XmlNode *n = &t->n[i];
        if (is(n, T("table-column-group")) || is(n, T("table-header-columns")) || is(n, T("table-columns"))) {
            if (!index_columns(b, s, i, col))
                return 0;
            continue;
        }
        if (!is(n, T("table-column")))
            continue;
        count = repeat(n, T("number-columns-repeated"), COLMAX);
        if (!count || *col > COLMAX - count)
            return 0;
        if (s->nc == s->cc)
            s->columns = grow(s->columns, &s->cc, sizeof *s->columns);
        c = &s->columns[s->nc++];
        c->node = i;
        c->col = *col;
        c->count = count;
        *col += count;
    }
    return 1;
}

int book_parse(Book *b, const char *xml, size_t len)
{
    Book temp = {0};
    size_t i, j;
    int row, col;
    Sheet *s;
    const char *name;
    XmlTree *t = &temp.tree;
    if (len > MAX_XML || !tree_parse(t, 0, "content.xml", xml, len) || t->limited)
        goto fail;
    for (i = 0; i < t->count; i++)
        if (is(&t->n[i], O("spreadsheet")) && t->n[i].parent != NO_NODE && is(&t->n[t->n[i].parent], O("body")))
            break;
    if (i == t->count) {
        err("Not an ODS spreadsheet body");
        goto fail;
    }
    for (j = t->n[i].first; j != NO_NODE; j = t->n[j].next)
        if (is(&t->n[j], T("table"))) {
            if (temp.n == temp.cap)
                temp.s = grow(temp.s, &temp.cap, sizeof *temp.s);
            s = &temp.s[temp.n++];
            memset(s, 0, sizeof *s);
            s->node = j;
            name = xml_attr(&t->n[j], T("name"));
            s->name = xs(name ? name : "Sheet");
            row = 0;
            col = 0;
            if (!index_columns(&temp, s, j, &col) || !index_rows(&temp, s, j, &row)) {
                err("Invalid or excessive row/column repetition");
                goto fail;
            }
        }
    if (!temp.n) {
        err("Workbook has no sheets");
        goto fail;
    }
    clear_index(b);
    b->tree = temp.tree;
    b->s = temp.s;
    b->n = temp.n;
    b->cap = temp.cap;
    return 1;
fail:
    clear_index(&temp);
    return 0;
}

Cell *book_cell(Book *b, int sh, int row, int col, Row **rr)
{
    Sheet *s;
    Row *r;
    Cell *c;
    size_t lo, hi, m;
    PROFILE_COUNT(PROF_CELL);
    if (rr)
        *rr = NULL;
    if (sh < 0 || (size_t) sh >= b->n || row < 0 || col < 0 || row >= ROWMAX || col >= COLMAX)
        return NULL;
    s = &b->s[sh];
    lo = 0;
    hi = s->n;
    while (lo < hi) {
        m = lo + (hi - lo) / 2;
        r = &s->rows[m];
        if (row < r->row)
            hi = m;
        else if (row >= r->row + r->count)
            lo = m + 1;
        else {
            if (rr)
                *rr = r;
            lo = 0;
            hi = r->n;
            while (lo < hi) {
                m = lo + (hi - lo) / 2;
                c = &r->cells[m];
                if (col < c->col)
                    hi = m;
                else if (col >= c->col + c->count)
                    lo = m + 1;
                else
                    return c;
            }
            return NULL;
        }
    }
    return NULL;
}

const char *cell_attr(Book *b, Cell *c, const char *key)
{
    return c ? xml_attr(&b->tree.n[c->node], key) : NULL;
}

static int protected_node(XmlNode *n)
{
    const char *v = xml_attr(n, T("protected"));
    return v && strcmp(v, "false") && strcmp(v, "0");
}

static int simple_cell(Book *b, Cell *c, int anchor)
{
    XmlTree *t = &b->tree;
    XmlNode *n;
    size_t i, j;
    int p = 0;
    const char *v;
    if (!c)
        return 1;
    n = &t->n[c->node];
    if (!is(n, T("table-cell")))
        return 0;
    if ((anchor != 1 && (xml_attr(n, T("number-columns-spanned")) || xml_attr(n, T("number-rows-spanned")))) || xml_attr(n,
            T("number-matrix-columns-spanned")) || xml_attr(n, T("number-matrix-rows-spanned")) ||
        protected_node(n))
        return 0;
    v = xml_attr(n, O("value-type"));
    if (v && strcmp(v, "float") && strcmp(v, "string") && strcmp(v, "date") && strcmp(v, "currency") && strcmp(v,
            "percentage") && (anchor != 2 || (strcmp(v, "boolean") && strcmp(v, "time"))) && (strcmp(v, "boolean") ||
            !cell_attr(b, c, T("formula"))))
        return 0;
    for (i = n->first; i != NO_NODE; i = t->n[i].next) {
        if (!is(&t->n[i], X("p")) || ++p > 1 || t->n[i].na)
            return 0;
        for (j = t->n[i].first; j != NO_NODE; j = t->n[j].next)
            if (t->n[j].kind != XN_TEXT && !is(&t->n[j], X("s")) && !is(&t->n[j], X("line-break")) && !is(&t->n[j],
                    X("tab")))
                return 0;
    }
    return 1;
}

int cell_simple(Book *b, Cell *c)
{
    return simple_cell(b, c, 0);
}

int cell_editable(Book *b, Cell *c)
{
    return simple_cell(b, c, 1);
}

int cell_covered(Book *b, Cell *c)
{
    return c && is(&b->tree.n[c->node], T("covered-table-cell"));
}

void cell_name(int row, int col, char *out)
{
    char rev[16];
    int n = 0, i;
    col++;
    do {
        rev[n++] = (char)('A' + (col - 1) % 26);
        col = (col - 1) / 26;
    } while (col);
    for (i = 0; i < n; i++)
        out[i] = rev[n - i - 1];
    sprintf(out + n, "%d", row + 1);
}

int cell_address(const char **p, int *row, int *col)
{
    const char *s = *p;
    long c = 0, r = 0;
    int n = 0;
    if (*s == '$')
        s++;
    while (isalpha((unsigned char)*s)) {
        c = c*26 + toupper((unsigned char)*s++) - 'A' + 1;
        if (c > COLMAX)
            return 0;
        n++;
    }
    if (!n)
        return 0;
    if (*s == '$')
        s++;
    if (!isdigit((unsigned char)*s))
        return 0;
    while (isdigit((unsigned char)*s)) {
        r = r*10 + *s++ - '0';
        if (r > ROWMAX)
            return 0;
    }
    if (r < 1 || c < 1)
        return 0;
    *row = (int) r - 1;
    *col = (int) c - 1;
    *p = s;
    return 1;
}

/* Copy a node's original lexical representation, changing only its repeat attribute. */
static void slice(Book *b, Buf *out, size_t a, size_t z)
{
    if (z > a)
        add(out, RAW(b) + a, z - a);
}

static size_t attr_start(Book *b, XmlNode *n, XmlAttr *a)
{
    size_t q = a->start - 1;
    const char *src = RAW(b);
    while (q > n->start && isspace((unsigned char) src[q - 1]))
        q--;
    if (q > n->start && src[q - 1] == '=')
        q--;
    while (q > n->start && isspace((unsigned char) src[q - 1]))
        q--;
    while (q > n->start && !isspace((unsigned char) src[q - 1]))
        q--;
    return q;
}

static void opening(Book *b, XmlNode *n, Buf *out, const char *skip, int count, const char *extra)
{
    size_t i, p = n->start, z = n->open_end - 1, begin = out->n;
    const char *v;
    if (RAW(b)[z - 1] == '/')
        z--;
    for (i = 0; i < n->na; i++)
        if (skip && !strcmp(n->a[i].name, skip)) {
            slice(b, out, p, attr_start(b, n, &n->a[i]));
            p = n->a[i].end + 1;
        }
    slice(b, out, p, z);
    if (count > 1) {
        v = !strcmp(skip, T("number-rows-repeated")) ? "number-rows-repeated" : "number-columns-repeated";
        if (!strstr(out->s + begin, "xmlns:osrep=\"" NS_TABLE "\""))
            str(out, " xmlns:osrep=\"" NS_TABLE "\"");
        fmt(out, " osrep:%s=\"%d\"", v, count);
    }
    if (extra)
        str(out, extra);
    str(out, ">");
}

static void closing(Book *b, XmlNode *n, Buf *out)
{
    size_t p = n->start + 1, z = p;
    while (z < n->open_end && !isspace((unsigned char) RAW(b)[z]) && RAW(b)[z] != '>' && RAW(b)[z] != '/')
        z++;
    str(out, "</");
    slice(b, out, p, z);
    str(out, ">");
}

static void clone_run(Book *b, XmlNode *n, Buf *out, const char *attr, int count)
{
    if (count < 1)
        return;
    opening(b, n, out, attr, count, NULL);
    if (n->close_start >= n->open_end)
        slice(b, out, n->open_end, n->close_start);
    closing(b, n, out);
}

static void empty_cells(Buf *out, int n)
{
    if (n > 0)
        fmt(out, "<table:table-cell xmlns:table=\"%s\" table:number-columns-repeated=\"%d\"/>", NS_TABLE, n);
}

static void empty_rows(Buf *out, int n)
{
    if (n > 0)
        fmt(out, "<table:table-row xmlns:table=\"%s\" table:number-rows-repeated=\"%d\"><table:table-cell/></table:table-row>", NS_TABLE, n);
}

static int content_attr(const char *a)
{
    return !strcmp(a, T("number-columns-repeated")) || !strcmp(a, T("formula")) || !strcmp(a, O("value-type")) || !strcmp(a,
        O("value")) || !strcmp(a, O("string-value")) || !strcmp(a, O("boolean-value")) || !strcmp(a, O("date-value")) ||
        !strcmp(a, O("time-value")) || !strcmp(a, O("currency")) || !strcmp(a,
            "urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0|value-type");
}

/* Recreate only the changed cell, retaining all other attributes lexically. */
static void cell_open(Book *b, Cell *c, Buf *out)
{
    XmlNode *n;
    size_t i, p, z, begin = out->n;
    if (c) {
        n = &b->tree.n[c->node];
        p = n->start;
        z = n->open_end - 1;
        if (RAW(b)[z - 1] == '/')
            z--;
        for (i = 0; i < n->na; i++)
            if (content_attr(n->a[i].name)) {
                slice(b, out, p, attr_start(b, n, &n->a[i]));
                p = n->a[i].end + 1;
            }
        slice(b, out, p, z);
    } else
        str(out, "<table:table-cell xmlns:table=\"" NS_TABLE "\"");
    if (!strstr(out->s + begin, "xmlns:osoffice=\"" NS_OFF "\""))
        str(out, " xmlns:osoffice=\"" NS_OFF "\"");
    if (!strstr(out->s + begin, "xmlns:ostext=\"" NS_TXT "\""))
        str(out, " xmlns:ostext=\"" NS_TXT "\"");
    if (!strstr(out->s + begin, "xmlns:ostable=\"" NS_TABLE "\""))
        str(out, " xmlns:ostable=\"" NS_TABLE "\"");
    if (!strstr(out->s + begin, "xmlns:osof=\"" OFNS "\""))
        str(out, " xmlns:osof=\"" OFNS "\"");
}

static void cell_close(Book *b, Cell *c, Buf *out)
{
    if (c)
        closing(b, &b->tree.n[c->node], out);
    else
        str(out, "</table:table-cell>");
}

static void cell_text_xml(Buf *out, const char *text)
{
    const char *p = text, *q;
    while (*p) {
        if (*p == ' ') {
            q = p;
            while (*q == ' ')
                q++;
            fmt(out, "<ostext:s ostext:c=\"%lu\"/>", (unsigned long)(q - p));
            p = q;
        } else if (*p == '\n') {
            str(out, "<ostext:line-break/>");
            p++;
        } else if (*p == '\t') {
            str(out, "<ostext:tab/>");
            p++;
        } else {
            q = p;
            while (*q && *q != ' ' && *q != '\n' && *q != '\t')
                q++;
            {
                char *part = xn(p, q - p);
                escxml(out, part);
                free(part);
            }
            p = q;
        }
    }
}

static void cell_content(Book *b, Cell *c, Buf *out, const char *input, const char *formula, double value,
    int error)
{
    char number[64];
    char *end;
    double v;
    const char *text = input;
    int numeric = 0, date = 0;
    size_t begin = out->n;
    cell_open(b, c, out);
    if (formula) {
        str(out, " ostable:formula=\"");
        escxml(out, formula);
        str(out, "\"");
        if (!error) {
            sprintf(number, "%.15g", value);
            text = number;
            numeric = 1;
        } else
            text = error_text(error);
    } else if (*input == '\'')
        text = input + 1;
    else if (strlen(input) >= 10 && date_value(b, input, &v))
        date = 1;
    else if (*input) {
        errno = 0;
        v = strtod(input, &end);
        if (end != input && !*end && !errno && v <= DBL_MAX && v >= -DBL_MAX) {
            sprintf(number, "%.15g", v);
            numeric = 1;
            text = number;
        }
    }
    if (date) {
        str(out, " osoffice:value-type=\"date\" osoffice:date-value=\"");
        escxml(out, input);
        str(out, "\"");
    } else if (numeric) {
        const char *type = cell_attr(b, c, O("value-type")), *currency = cell_attr(b, c, O("currency"));
        if (!type || (strcmp(type, "currency") && strcmp(type, "percentage")))
            type = "float";
        fmt(out, " osoffice:value-type=\"%s\" osoffice:value=\"", type);
        str(out, text);
        str(out, "\"");
        if (!strcmp(type, "currency") && currency) {
            str(out, " osoffice:currency=\"");
            escxml(out, currency);
            str(out, "\"");
        }
    } else if (formula && (error == E_VALUE || error == E_DIV || error == E_REF || error == E_NUM ||
            error == E_NA)) {
        char prefix[32], decl[128], probe[48];
        int serial = 0;
        const char *uri = "urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0";
        /* Avoid conflicting with a local namespace declaration in imported XML. */
        do {
            if (serial)
                sprintf(prefix, "oscalc%d", serial);
            else
                strcpy(prefix, "oscalc");
            sprintf(probe, "xmlns:%s", prefix);
            sprintf(decl, "%s=\"%s\"", probe, uri);
            if (strstr(out->s + begin, decl))
                break;
            if (!strstr(out->s + begin, probe)) {
                fmt(out, " %s", decl);
                break;
            }
            serial++;
        } while (serial < 1000);
        str(out, " osoffice:value-type=\"string\" osoffice:string-value=\"\"");
        if (serial < 1000)
            fmt(out, " %s:value-type=\"error\"", prefix);
    } else if (*text || formula) {
        str(out, " osoffice:value-type=\"string\" osoffice:string-value=\"");
        escxml(out, text);
        str(out, "\"");
    }
    str(out, ">");
    if (*text) {
        str(out, "<ostext:p>");
        cell_text_xml(out, text);
        str(out, "</ostext:p>");
    }
    cell_close(b, c, out);
}

static int patch(Book *b, size_t a, size_t z, Buf *replacement)
{
    Buf out = {0};
    int ok;
    slice(b, &out, 0, a);
    if (replacement->s)
        add(&out, replacement->s, replacement->n);
    slice(b, &out, z, b->tree.len[0]);
    ok = book_parse(b, out.s, out.n);
    free(out.s);
    if (ok)
        b->dirty = 1;
    return ok;
}

/* Resize a column by giving it its own automatic style. Never change a
 * shared style or expand a repeated column run into individual columns. */
#define S(x) NS_STY "|" x
static XmlAttr *attribute(XmlNode *n, const char *key)
{
    size_t i;
    for (i = 0; i < n->na; i++)
        if (!strcmp(n->a[i].name, key))
            return &n->a[i];
    return NULL;
}

int column_resize(Book *b, int sh, int col, int width)
{
    XmlTree *t = &b->tree;
    Sheet *s;
    Column *c = NULL;
    XmlNode *cn = NULL, *sheet, *root = NULL, *aut = NULL, *body = NULL, *old = NULL, *prop = NULL, *n;
    XmlAttr *nameattr, *widthattr, *optimal;
    const char *style, *v;
    char name[64], points[32];
    size_t i, j, k, a, z, sa, sz, p;
    int serial = 0, ok = 0, last = 0;
    Buf def = {0}, styles = {0}, cols = {0}, out = {0};
    if (sh < 0 || (size_t) sh >= b->n || col < 0 || col >= COLMAX || width < 3 || width > 200)
        return 0;
    s = &b->s[sh];
    sheet = &t->n[s->node];
    if (protected_node(sheet)) {
        err("Protected sheet: read-only");
        return 0;
    }
    for (i = 0; i < s->nc; i++)
        if (col >= s->columns[i].col && col < s->columns[i].col + s->columns[i].count) {
            c = &s->columns[i];
            cn = &t->n[c->node];
            break;
        }
    for (i = 0; i < t->count; i++)
        if (is(&t->n[i], O("document-content"))) {
            root = &t->n[i];
            break;
        }
    if (!root)
        goto done;
    for (i = root->first; i != NO_NODE; i = t->n[i].next) {
        if (is(&t->n[i], O("automatic-styles")))
            aut = &t->n[i];
        if (is(&t->n[i], O("body")))
            body = &t->n[i];
    }
    if (!body)
        goto done;
    /* The prefix is local to new nodes. Refuse a rare conflicting input. */
    if (strstr(RAW(b), "xmlns:oswidth")) {
        /* our own earlier generated styles use this prefix; it is safe only with the same URI */
        const char *q = RAW(b);
        while ((q = strstr(q, "xmlns:oswidth")) != NULL) {
            q += strlen("xmlns:oswidth");
            if (strncmp(q, "=\"" NS_STY "\"", strlen("=\"" NS_STY "\""))) {
                err("Conflicting width namespace");
                goto done;
            }
        }
    }
    do {
        sprintf(name, "Oddsheet_Column_%d", ++serial);
        k = 0;
        for (j = 0; j < 2; j++) {
            XmlTree *st = j ? &b->styles : t;
            for (i = 0; i < st->count; i++) {
                v = xml_attr(&st->n[i], S("name"));
                if (v && !strcmp(v, name)) {
                    k = 1;
                    break;
                }
            }
        }
    } while (k);
    sprintf(points, "%.12gpt", width * column_char_points);
    style = cn ? xml_attr(cn, T("style-name")) : NULL;
    if (style) {
        if (aut)
            for (i = aut->first; i != NO_NODE; i = t->n[i].next) {
                n = &t->n[i];
                v = xml_attr(n, S("name"));
                if (is(n, S("style")) && v && !strcmp(v, style)) {
                    old = n;
                    break;
                }
            }
        if (!old) {
            err("Column uses a non-local style; resize not supported");
            goto done;
        }
        for (i = old->first; i != NO_NODE; i = t->n[i].next)
            if (is(&t->n[i], S("table-column-properties"))) {
                prop = &t->n[i];
                break;
            }
        nameattr = attribute(old, S("name"));
        widthattr = prop ? attribute(prop, S("column-width")) : NULL;
        optimal = prop ? attribute(prop, S("use-optimal-column-width")) : NULL;
        if (!nameattr || !widthattr) {
            err("Column style lacks an explicit width; resize not supported");
            goto done;
        }
        slice(b, &def, old->start, nameattr->start);
        str(&def, name);
        p = nameattr->end;
        /* Replace values in lexical order, preserving unrelated properties. */
        if (optimal && optimal->start < widthattr->start) {
            slice(b, &def, p, optimal->start);
            str(&def, "false");
            p = optimal->end;
        }
        slice(b, &def, p, widthattr->start);
        str(&def, points);
        p = widthattr->end;
        if (optimal && optimal->start > widthattr->start) {
            slice(b, &def, p, optimal->start);
            str(&def, "false");
            p = optimal->end;
        }
        slice(b, &def, p, old->end);
    } else
        fmt(&def, "<oswidth:style xmlns:oswidth=\"%s\" oswidth:name=\"%s\" oswidth:family=\"table-column\"><oswidth:table-column-properties oswidth:column-width=\"%s\" oswidth:use-optimal-column-width=\"false\"/></oswidth:style>", NS_STY, name, points);
    if (aut) {
        if (aut->close_start < aut->open_end) {
            sa = aut->start;
            sz = aut->end;
            opening(b, aut, &styles, NULL, 1, NULL);
            str(&styles, def.s);
            closing(b, aut, &styles);
        } else {
            sa = sz = aut->close_start;
            str(&styles, def.s);
        }
    } else {
        sa = sz = body->start;
        fmt(&styles, "<osauto:automatic-styles xmlns:osauto=\"%s\">%s</osauto:automatic-styles>", NS_OFF,
            def.s);
    }
    if (cn) {
        a = cn->start;
        z = cn->end;
        clone_run(b, cn, &cols, T("number-columns-repeated"), col - c->col);
        p = cn->start;
        k = cn->open_end - 1;
        if (RAW(b)[k - 1] == '/')
            k--;
        for (i = 0; i < cn->na; i++)
            if (!strcmp(cn->a[i].name, T("style-name")) || !strcmp(cn->a[i].name,
                    T("number-columns-repeated"))) {
                slice(b, &cols, p, attr_start(b, cn, &cn->a[i]));
                p = cn->a[i].end + 1;
            }
        slice(b, &cols, p, k);
        /* Use the existing table prefix on the element, which is bound in scope. */
        {
            size_t start = cn->start + 1, end = start;
            while (end < cn->open_end && RAW(b)[end] != ':' && RAW(b)[end] != '>' &&
                !isspace((unsigned char) RAW(b)[end]))
                end++;
            if (RAW(b)[end] == ':') {
                str(&cols, " ");
                slice(b, &cols, start, end + 1);
                fmt(&cols, "style-name=\"%s\">", name);
            } else {
                if (strstr(RAW(b), "xmlns:oscol")) {
                    err("Conflicting column namespace");
                    goto done;
                }
                fmt(&cols, " xmlns:oscol=\"%s\" oscol:style-name=\"%s\">", NS_TABLE, name);
            }
        }
        if (cn->close_start >= cn->open_end)
            slice(b, &cols, cn->open_end, cn->close_start);
        closing(b, cn, &cols);
        clone_run(b, cn, &cols, T("number-columns-repeated"), c->col + c->count - col - 1);
    } else {
        if (s->nc) {
            c = &s->columns[s->nc - 1];
            last = c->col + c->count;
            n = &t->n[c->node];
            while (n->parent != s->node)
                n = &t->n[n->parent];
            a = z = n->end;
        } else if (s->n) {
            n = &t->n[s->rows[0].node];
            while (n->parent != s->node)
                n = &t->n[n->parent];
            a = z = n->start;
        } else {
            if (sheet->close_start < sheet->open_end) {
                err("Empty self-closing sheet; enter a cell first");
                goto done;
            }
            a = z = sheet->close_start;
        }
        if (col > last)
            fmt(&cols, "<table:table-column xmlns:table=\"%s\" table:number-columns-repeated=\"%d\"/>", NS_TABLE,
                col - last);
        fmt(&cols, "<table:table-column xmlns:table=\"%s\" table:style-name=\"%s\"/>", NS_TABLE, name);
    }
    if (sz > a) {
        err("Unexpected style/column order");
        goto done;
    }
    slice(b, &out, 0, sa);
    str(&out, styles.s);
    slice(b, &out, sz, a);
    str(&out, cols.s);
    slice(b, &out, z, t->len[0]);
    ok = book_parse(b, out.s, out.n);
    if (ok)
        b->dirty = 1;
done:
    free(def.s);
    free(styles.s);
    free(cols.s);
    free(out.s);
    return ok;
}

int row_resize(Book *b, int sh, int row, int height)
{
    XmlTree *t = &b->tree;
    Sheet *s;
    Row *c = NULL;
    XmlNode *cn = NULL, *sheet, *root = NULL, *aut = NULL, *body = NULL, *old = NULL, *prop = NULL, *n;
    XmlAttr *nameattr;
    const char *style, *v;
    char name[64], points[32], prefix[40];
    size_t i, j, k, a, z, sa, sz, p;
    int serial = 0, ok = 0, last = 0;
    Buf def = {0}, styles = {0}, cols = {0}, out = {0};
    if (sh < 0 || (size_t) sh >= b->n || row < 0 || row >= ROWMAX || height < 0 || height > 100)
        return 0;
    s = &b->s[sh];
    sheet = &t->n[s->node];
    if (protected_node(sheet)) {
        err("Protected sheet: read-only");
        return 0;
    }
    for (i = 0; i < s->n; i++)
        if (row >= s->rows[i].row && row < s->rows[i].row + s->rows[i].count) {
            c = &s->rows[i];
            cn = &t->n[c->node];
            break;
        }
    if (c && c->count > 1)
        for (i = 0; i < c->n; i++)
            if (cell_attr(b, &c->cells[i], T("formula")) || !cell_simple(b, &c->cells[i])) {
                err("Repeated complex or formula row");
                goto done;
            }
    for (i = 0; i < t->count; i++)
        if (is(&t->n[i], O("document-content"))) {
            root = &t->n[i];
            break;
        }
    if (!root)
        goto done;
    for (i = root->first; i != NO_NODE; i = t->n[i].next) {
        if (is(&t->n[i], O("automatic-styles")))
            aut = &t->n[i];
        if (is(&t->n[i], O("body")))
            body = &t->n[i];
    }
    if (!body)
        goto done;
    do {
        sprintf(name, "Oddsheet_Row_%d", ++serial);
        sprintf(prefix, "osheight%d", serial);
        k = strstr(RAW(b), prefix) != NULL;
        for (j = 0; j < 2; j++) {
            XmlTree *st = j ? &b->styles : t;
            for (i = 0; i < st->count; i++) {
                v = xml_attr(&st->n[i], S("name"));
                if (v && !strcmp(v, name)) {
                    k = 1;
                    break;
                }
            }
        }
    } while (k);
    sprintf(points, "%dpt", (height ? height : 1)*15);
    style = cn ? xml_attr(cn, T("style-name")) : NULL;
    if (style) {
        if (aut)
            for (i = aut->first; i != NO_NODE; i = t->n[i].next) {
                n = &t->n[i];
                v = xml_attr(n, S("name"));
                if (is(n, S("style")) && v && !strcmp(v, style) && xml_attr(n, S("family")) && !strcmp(xml_attr(n,
                            S("family")), "table-row")) {
                    old = n;
                    break;
                }
            }
        if (!old) {
            err("Row uses a non-local style; resize not supported");
            goto done;
        }
        for (i = old->first; i != NO_NODE; i = t->n[i].next)
            if (is(&t->n[i], S("table-row-properties"))) {
                prop = &t->n[i];
                break;
            }
        nameattr = attribute(old, S("name"));
        if (!nameattr) {
            err("Unnamed row style");
            goto done;
        }
        slice(b, &def, old->start, nameattr->start);
        str(&def, name);
        p = nameattr->end;
        if (prop) {
            slice(b, &def, p, prop->start);
            p = prop->start;
            k = prop->open_end - 1;
            for (i = 0; i < prop->na; i++)
                if (!strcmp(prop->a[i].name, S("row-height")) || !strcmp(prop->a[i].name,
                        S("use-optimal-row-height"))) {
                    slice(b, &def, p, attr_start(b, prop, &prop->a[i]));
                    p = prop->a[i].end + 1;
                }
            if (RAW(b)[k - 1] == '/')
                k--;
            slice(b, &def, p, k);
            fmt(&def, " xmlns:%s=\"%s\" %s:row-height=\"%s\" %s:use-optimal-row-height=\"%s\"", prefix, NS_STY, prefix,
                points, prefix, height ? "false" : "true");
            slice(b, &def, k, old->end);
        } else {
            if (old->close_start < old->open_end) {
                k = old->open_end - 2;
                slice(b, &def, p, k);
                str(&def, ">");
            } else
                slice(b, &def, p, old->close_start);
            fmt(&def, "<%s:table-row-properties xmlns:%s=\"%s\" %s:row-height=\"%s\" %s:use-optimal-row-height=\"%s\"/>",
                prefix, prefix, NS_STY, prefix, points, prefix, height ? "false" : "true");
            closing(b, old, &def);
        }
    } else
        fmt(&def, "<osheight:style xmlns:osheight=\"%s\" osheight:name=\"%s\" osheight:family=\"table-row\"><osheight:table-row-properties osheight:row-height=\"%s\" osheight:use-optimal-row-height=\"%s\"/></osheight:style>", NS_STY, name, points, height ? "false" : "true");

    if (aut) {
        if (aut->close_start < aut->open_end) {
            sa = aut->start;
            sz = aut->end;
            opening(b, aut, &styles, NULL, 1, NULL);
            str(&styles, def.s);
            closing(b, aut, &styles);
        } else {
            sa = sz = aut->close_start;
            str(&styles, def.s);
        }
    } else {
        sa = sz = body->start;
        fmt(&styles, "<osauto:automatic-styles xmlns:osauto=\"%s\">%s</osauto:automatic-styles>", NS_OFF,
            def.s);
    }
    if (cn) {
        a = cn->start;
        z = cn->end;
        clone_run(b, cn, &cols, T("number-rows-repeated"), row - c->row);
        p = cn->start;
        k = cn->open_end - 1;
        if (RAW(b)[k - 1] == '/')
            k--;
        for (i = 0; i < cn->na; i++)
            if (!strcmp(cn->a[i].name, T("style-name")) || !strcmp(cn->a[i].name, T("number-rows-repeated"))) {
                slice(b, &cols, p, attr_start(b, cn, &cn->a[i]));
                p = cn->a[i].end + 1;
            }
        slice(b, &cols, p, k);
        /* Use the existing table prefix on the element, which is bound in scope. */
        {
            size_t start = cn->start + 1, end = start;
            while (end < cn->open_end && RAW(b)[end] != ':' && RAW(b)[end] != '>' &&
                !isspace((unsigned char) RAW(b)[end]))
                end++;
            if (RAW(b)[end] == ':') {
                str(&cols, " ");
                slice(b, &cols, start, end + 1);
                fmt(&cols, "style-name=\"%s\">", name);
            } else {
                fmt(&cols, " xmlns:%s=\"%s\" %s:style-name=\"%s\">", prefix, NS_TABLE, prefix, name);
            }
        }
        if (cn->close_start >= cn->open_end)
            slice(b, &cols, cn->open_end, cn->close_start);
        closing(b, cn, &cols);
        clone_run(b, cn, &cols, T("number-rows-repeated"), c->row + c->count - row - 1);
    } else {
        last = s->n ? s->rows[s->n - 1].row + s->rows[s->n - 1].count : 0;
        if (sheet->close_start < sheet->open_end) {
            err("Empty self-closing sheet; enter a cell first");
            goto done;
        }
        a = z = sheet->close_start;
        empty_rows(&cols, row - last);
        fmt(&cols, "<table:table-row xmlns:table=\"%s\" table:style-name=\"%s\"><table:table-cell/></table:table-row>",
            NS_TABLE, name);
    }
    if (sz > a) {
        err("Unexpected style/row order");
        goto done;
    }
    slice(b, &out, 0, sa);
    str(&out, styles.s);
    slice(b, &out, sz, a);
    str(&out, cols.s);
    slice(b, &out, z, t->len[0]);
    ok = book_parse(b, out.s, out.n);
    if (ok)
        b->dirty = 1;
done:
    free(def.s);
    free(styles.s);
    free(cols.s);
    free(out.s);
    return ok;
}

#undef S
int cell_edit(Book *b, int sh, int row, int col, const char *input)
{
    Row *r = NULL;
    Cell *c;
    Sheet *s;
    XmlNode *rn, *cn, *sn;
    Buf replacement = {0}, body = {0}, f = {0};
    size_t a, z, p;
    int k, ok = 0, lastcol = 0;
    if (sh < 0 || (size_t) sh >= b->n || row < 0 || row >= ROWMAX || col < 0 || col >= COLMAX)
        return 0;
    s = &b->s[sh];
    c = book_cell(b, sh, row, col, &r);
    if (!cell_editable(b, c)) {
        err("Complex, typed, protected or covered cell: read-only");
        goto done;
    }
    if (protected_node(&b->tree.n[s->node])) {
        err("Protected sheet: read-only");
        goto done;
    }
    if (*input == '=' && !formula_encode(input, &f)) {
        err("Cannot encode formula");
        goto done;
    }
    if (r && r->count > 1) {
        for (k = 0; k < (int) r->n; k++)
            if (cell_attr(b, &r->cells[k], T("formula")) || !cell_simple(b, &r->cells[k])) {
                err("Repeated complex or formula row: read-only");
                goto done;
            }
    }
    if (c && c->count > 1 && cell_attr(b, c, T("formula"))) {
        err("Repeated formula cell: read-only");
        goto done;
    }
    if (r) {
        rn = &b->tree.n[r->node];
        a = rn->start;
        z = rn->end;
        clone_run(b, rn, &replacement, T("number-rows-repeated"), row - r->row);
        opening(b, rn, &replacement, T("number-rows-repeated"), 1, NULL);
        p = rn->open_end;
        if (c) {
            cn = &b->tree.n[c->node];
            slice(b, &replacement, p, cn->start);
            clone_run(b, cn, &replacement, T("number-columns-repeated"), col - c->col);
            cell_content(b, c, &replacement, input, f.s, 0, f.s ? E_UNSUPPORTED : 0);
            clone_run(b, cn, &replacement, T("number-columns-repeated"), c->col + c->count - col - 1);
            p = cn->end;
        } else {
            if (r->n)
                lastcol = r->cells[r->n - 1].col + r->cells[r->n - 1].count;
            if (rn->close_start >= p)
                slice(b, &replacement, p, rn->close_start);
            empty_cells(&replacement, col - lastcol);
            cell_content(b, NULL, &replacement, input, f.s, 0, f.s ? E_UNSUPPORTED : 0);
            p = rn->close_start;
        }
        if (rn->close_start >= p)
            slice(b, &replacement, p, rn->close_start);
        closing(b, rn, &replacement);
        clone_run(b, rn, &replacement, T("number-rows-repeated"), r->row + r->count - row - 1);
    } else {
        sn = &b->tree.n[s->node];
        k = s->n ? s->rows[s->n - 1].row + s->rows[s->n - 1].count : 0;
        empty_rows(&body, row - k);
        str(&body, "<table:table-row xmlns:table=\"" NS_TABLE "\">");
        empty_cells(&body, col);
        cell_content(b, NULL, &body, input, f.s, 0, f.s ? E_UNSUPPORTED : 0);
        str(&body, "</table:table-row>");
        if (sn->close_start < sn->open_end) {
            a = sn->start;
            z = sn->end;
            opening(b, sn, &replacement, NULL, 1, NULL);
            str(&replacement, body.s);
            closing(b, sn, &replacement);
        } else {
            a = z = sn->close_start;
            str(&replacement, body.s);
        }
    }
    ok = patch(b, a, z, &replacement);
done:
    free(f.s);
    free(body.s);
    free(replacement.s);
    return ok;
}

/* Merge operations preserve the anchor and all covered-cell style attributes.
 * Refuse nonempty neighbours rather than silently discarding data. */
int cell_span(Book *b, int sh, int row, int col, int *nr, int *nc)
{
    Cell *c = book_cell(b, sh, row, col, NULL);
    XmlNode *n;
    *nr = *nc = 1;
    if (!c)
        return 0;
    n = &b->tree.n[c->node];
    if (!is(n, T("table-cell")))
        return 0;
    *nr = repeat(n, T("number-rows-spanned"), ROWMAX);
    *nc = repeat(n, T("number-columns-spanned"), COLMAX);
    return *nr > 0 && *nc > 0 && (*nr > 1 || *nc > 1);
}

static int merge_part(Book *b, int sh, int row, int col, int mode, int nr, int nc)
{
    Row *r;
    Cell *c = book_cell(b, sh, row, col, &r);
    XmlNode *rn, *cn;
    Buf out = {0};
    size_t a, z, p, i, k;
    int ok, serial = 0;
    char prefix[40];
    if (!c) {
        if (!cell_edit(b, sh, row, col, ""))
            return 0;
        c = book_cell(b, sh, row, col, &r);
    }
    if (!c || !r)
        return 0;
    rn = &b->tree.n[r->node];
    cn = &b->tree.n[c->node];
    a = rn->start;
    z = rn->end;
    clone_run(b, rn, &out, T("number-rows-repeated"), row - r->row);
    opening(b, rn, &out, T("number-rows-repeated"), 1, NULL);
    slice(b, &out, rn->open_end, cn->start);
    clone_run(b, cn, &out, T("number-columns-repeated"), col - c->col);
    do {
        sprintf(prefix, "osmerge%d", ++serial);
    } while (strstr(RAW(b), prefix));
    fmt(&out, "<%s:%s xmlns:%s=\"%s\"", prefix, mode == 2 ? "covered-table-cell" : "table-cell", prefix,
        NS_TABLE);
    p = cn->start + 1;
    while (p < cn->open_end && !isspace((unsigned char) RAW(b)[p]) && RAW(b)[p] != '>' && RAW(b)[p] != '/')
        p++;
    k = cn->open_end - 1;
    if (RAW(b)[k - 1] == '/')
        k--;
    for (i = 0; i < cn->na; i++)
        if (!strcmp(cn->a[i].name, T("number-columns-repeated")) || !strcmp(cn->a[i].name, T("number-columns-spanned")) ||
            !strcmp(cn->a[i].name, T("number-rows-spanned"))) {
            size_t q = attr_start(b, cn, &cn->a[i]);
            if (q >= p)
                slice(b, &out, p, q);
            p = cn->a[i].end + 1;
        }
    slice(b, &out, p, k);
    if (mode == 1) {
        if (nr > 1)
            fmt(&out, " %s:number-rows-spanned=\"%d\"", prefix, nr);
        if (nc > 1)
            fmt(&out, " %s:number-columns-spanned=\"%d\"", prefix, nc);
    }
    str(&out, ">");
    if (cn->close_start >= cn->open_end)
        slice(b, &out, cn->open_end, cn->close_start);
    fmt(&out, "</%s:%s>", prefix, mode == 2 ? "covered-table-cell" : "table-cell");
    clone_run(b, cn, &out, T("number-columns-repeated"), c->col + c->count - col - 1);
    slice(b, &out, cn->end, rn->close_start);
    closing(b, rn, &out);
    clone_run(b, rn, &out, T("number-rows-repeated"), r->row + r->count - row - 1);
    ok = patch(b, a, z, &out);
    free(out.s);
    return ok;
}

int book_merge(Book *b, int sh, int r0, int c0, int r1, int c1, int undo)
{
    int r, c, nr, nc, dirty = b->dirty, ok = 0;
    char *backup;
    size_t len;
    Cell *cell;
    Row *row;
    XmlNode *n;
    if (sh < 0 || (size_t) sh >= b->n || r0 < 0 || c0 < 0 || r0 >= ROWMAX || c0 >= COLMAX ||
        protected_node(&b->tree.n[b->s[sh].node])) {
        err("Invalid or protected merge range");
        return 0;
    }
    if (undo) {
        if (!cell_span(b, sh, r0, c0, &nr, &nc)) {
            err("Select the top-left cell of a merged range");
            return 0;
        }
        r1 = r0 + nr - 1;
        c1 = c0 + nc - 1;
    }
    if (r1 < r0 || c1 < c0 || r1 >= ROWMAX || c1 >= COLMAX || (double)(r1 - r0 + 1)*(c1 - c0 + 1) > 256 || (r0 == r1 &&
            c0 == c1)) {
        err("Select a rectangular range of 2 to 256 cells");
        return 0;
    }
    for (r = r0; r <= r1; r++)
        for (c = c0; c <= c1; c++) {
            cell = book_cell(b, sh, r, c, &row);
            if (row && row->count > 1) {
                size_t i;
                for (i = 0; i < row->n; i++)
                    if (cell_attr(b, &row->cells[i], T("formula")) || !cell_simple(b, &row->cells[i])) {
                        err("Repeated complex row");
                        return 0;
                    }
            }
            if (!cell) {
                if (undo) {
                    err("Incomplete merged range");
                    return 0;
                }
                continue;
            }
            n = &b->tree.n[cell->node];
            if (protected_node(n) || xml_attr(n, T("number-matrix-columns-spanned")) || xml_attr(n,
                    T("number-matrix-rows-spanned")) || (cell->count > 1 && cell_attr(b, cell, T("formula")))) {
                err("Protected or repeated formula cell");
                return 0;
            }
            if (undo) {
                if ((r != r0 || c != c0) && !is(n, T("covered-table-cell"))) {
                    err("Incomplete merged range");
                    return 0;
                }
            } else if (!cell_simple(b, cell) || ((r != r0 || c != c0) && (*cell->text || xml_attr(n, O("value-type")) ||
                        xml_attr(n, T("formula")) || n->first != NO_NODE))) {
                err("Merge requires empty neighbours and simple unmerged cells");
                return 0;
            }
        }
    len = b->tree.len[0];
    backup = xn(RAW(b), len);
    /* Materialise missing cells before introducing covered cells. */
    if (!undo)
        for (r = r0; r <= r1; r++)
            for (c = c0; c <= c1; c++)
                if (!book_cell(b, sh, r, c, NULL) && !cell_edit(b, sh, r, c, ""))
                    goto done;
    for (r = r0; r <= r1; r++)
        for (c = c0; c <= c1; c++)
            if (!merge_part(b, sh, r, c, undo ? 0 : (r == r0 && c == c0 ? 1 : 2), r1 - r0 + 1, c1 - c0 + 1))
                goto done;
    ok = 1;
done:
    if (!ok) {
        book_parse(b, backup, len);
        b->dirty = dirty;
    }
    free(backup);
    return ok;
}

/* Formatting changes only the cell's style reference, never its payload. */
#define S(x) NS_STY "|" x
#define F(x) NS_FO "|" x
static void replace_open(Book *b, XmlNode *n, Buf *out, const char *skip, const char *skip2, const char *extra)
{
    size_t i, p = n->start, z = n->open_end - 1;
    if (RAW(b)[z - 1] == '/')
        z--;
    for (i = 0; i < n->na; i++)
        if ((skip && !strcmp(n->a[i].name, skip)) || (skip2 && !strcmp(n->a[i].name, skip2))) {
            slice(b, out, p, attr_start(b, n, &n->a[i]));
            p = n->a[i].end + 1;
        }
    slice(b, out, p, z);
    if (extra)
        str(out, extra);
    str(out, ">");
}

static void styled_cell(Book *b, Cell *c, Buf *out, const char *name, const char *key)
{
    Buf a = {0};
    XmlNode *n;
    char prefix[40];
    int serial = 0;
    do {
        sprintf(prefix, "oscellfmt%d", ++serial);
    } while (c && strstr(RAW(b), prefix));
    if (*name) {
        fmt(&a, " xmlns:%s=\"%s\" %s:%s=\"", prefix, NS_TABLE, prefix, strchr(key, '|') + 1);
        escxml(&a, name);
        str(&a, "\"");
    }
    if (c) {
        n = &b->tree.n[c->node];
        replace_open(b, n, out, key, T("number-columns-repeated"), a.s);
        if (n->close_start >= n->open_end)
            slice(b, out, n->open_end, n->close_start);
        closing(b, n, out);
    } else {
        str(out, "<table:table-cell xmlns:table=\"" NS_TABLE "\"");
        if (a.s)
            str(out, a.s);
        str(out, "/>");
    }
    free(a.s);
}

static int cell_reference(Book *b, int sh, int row, int col, const char *name, const char *key)
{
    Row *r;
    Cell *c = book_cell(b, sh, row, col, &r);
    Sheet *s = &b->s[sh];
    XmlNode *rn, *cn, *sn;
    Buf out = {0}, body = {0};
    size_t a, z, p;
    int k, last = 0, ok;
    if (protected_node(&b->tree.n[s->node]) || (c && (!is(&b->tree.n[c->node], T("table-cell")) ||
                protected_node(&b->tree.n[c->node]) || xml_attr(&b->tree.n[c->node], T("number-matrix-columns-spanned")) ||
                xml_attr(&b->tree.n[c->node], T("number-matrix-rows-spanned"))))) {
        err("Protected, covered or matrix cell");
        return 0;
    }
    if (r && r->count > 1)
        for (k = 0; k < (int) r->n; k++)
            if (cell_attr(b, &r->cells[k], T("formula")) || !cell_simple(b, &r->cells[k])) {
                err("Repeated complex or formula row");
                return 0;
            }
    if (c && c->count > 1 && (cell_attr(b, c, T("formula")) || !cell_simple(b, c))) {
        err("Repeated complex or formula cell");
        return 0;
    }
    if (r) {
        rn = &b->tree.n[r->node];
        a = rn->start;
        z = rn->end;
        clone_run(b, rn, &out, T("number-rows-repeated"), row - r->row);
        opening(b, rn, &out, T("number-rows-repeated"), 1, NULL);
        p = rn->open_end;
        if (c) {
            cn = &b->tree.n[c->node];
            slice(b, &out, p, cn->start);
            clone_run(b, cn, &out, T("number-columns-repeated"), col - c->col);
            styled_cell(b, c, &out, name, key);
            clone_run(b, cn, &out, T("number-columns-repeated"), c->col + c->count - col - 1);
            p = cn->end;
        } else {
            if (r->n)
                last = r->cells[r->n - 1].col + r->cells[r->n - 1].count;
            if (rn->close_start >= p)
                slice(b, &out, p, rn->close_start);
            empty_cells(&out, col - last);
            styled_cell(b, NULL, &out, name, key);
            p = rn->close_start;
        }
        if (rn->close_start >= p)
            slice(b, &out, p, rn->close_start);
        closing(b, rn, &out);
        clone_run(b, rn, &out, T("number-rows-repeated"), r->row + r->count - row - 1);
    } else {
        sn = &b->tree.n[s->node];
        k = s->n ? s->rows[s->n - 1].row + s->rows[s->n - 1].count : 0;
        empty_rows(&body, row - k);
        str(&body, "<table:table-row xmlns:table=\"" NS_TABLE "\">");
        empty_cells(&body, col);
        styled_cell(b, NULL, &body, name, key);
        str(&body, "</table:table-row>");
        if (sn->close_start < sn->open_end) {
            a = sn->start;
            z = sn->end;
            opening(b, sn, &out, NULL, 1, NULL);
            str(&out, body.s);
            closing(b, sn, &out);
        } else {
            a = z = sn->close_start;
            str(&out, body.s);
        }
    }
    ok = patch(b, a, z, &out);
    free(out.s);
    free(body.s);
    return ok;
}

static int style_ref(Book *b, int sh, int row, int col, const char *name)
{
    return cell_reference(b, sh, row, col, name, T("style-name"));
}

static int add_style(Book *b, Buf *def)
{
    XmlTree *t = &b->tree;
    XmlNode *aut = NULL, *body = NULL, *root = NULL;
    size_t i, a, z;
    Buf out = {0};
    int ok;
    for (i = 0; i < t->count; i++)
        if (is(&t->n[i], O("document-content"))) {
            root = &t->n[i];
            break;
        }
    if (!root)
        return 0;
    for (i = root->first; i != NO_NODE; i = t->n[i].next) {
        if (is(&t->n[i], O("automatic-styles")))
            aut = &t->n[i];
        if (is(&t->n[i], O("body")))
            body = &t->n[i];
    }
    if (!body)
        return 0;
    if (aut && aut->close_start >= aut->open_end) {
        a = z = aut->close_start;
        str(&out, def->s);
    } else if (aut) {
        a = aut->start;
        z = aut->end;
        opening(b, aut, &out, NULL, 1, NULL);
        str(&out, def->s);
        closing(b, aut, &out);
    } else {
        a = z = body->start;
        fmt(&out, "<osauto:automatic-styles xmlns:osauto=\"%s\">%s</osauto:automatic-styles>", NS_OFF, def->s);
    }
    ok = patch(b, a, z, &out);
    free(out.s);
    return ok;
}

#undef S
#undef F
#define S(x) NS_STY "|" x
#define F(x) NS_FO "|" x
#define NF "urn:oasis:names:tc:opendocument:xmlns:datastyle:1.0"
static int unique_style(Book *b, const char *name)
{
    size_t i;
    int j;
    const char *v;
    XmlTree *t;
    for (j = 0; j < 2; j++) {
        t = j ? &b->styles : &b->tree;
        for (i = 0; i < t->count; i++) {
            v = xml_attr(&t->n[i], S("name"));
            if (v && !strcmp(v, name))
                return 0;
        }
    }
    return 1;
}

int book_clip_style(Book *b, const char *xml, char *name)
{
    char data[64];
    int serial = 0, ok;
    Buf defs = {0};
    do {
        sprintf(name, "Oddsheet_Shared_%d", ++serial);
        sprintf(data, "Oddsheet_SharedData_%d", serial);
    } while (!unique_style(b, name) || !unique_style(b, data));
    ok = clip_style_import(xml, name, data, &defs) && add_style(b, &defs);
    free(defs.s);
    return ok;
}

static int fmt_colour(const char *v)
{
    int i;
    if (strlen(v) != 7 || *v != '#')
        return 0;
    for (i = 1; i < 7; i++)
        if (!isxdigit((unsigned char) v[i]))
            return 0;
    return 1;
}

typedef struct {
    const char *group, *key, *val, *local, *num;
    int dec;
} Format;
/* Page settings use independent native master/page/table styles. Clone in
 * the original namespace scope; never edit a shared style in place. */
typedef struct {
    size_t a, z;
    Buf xml;
} PagePatch;
static XmlNode *page_child(XmlTree *t, XmlNode *n, const char *key)
{
    size_t i;
    if (n)
        for (i = n->first; i != NO_NODE; i = t->n[i].next)
            if (is(&t->n[i], key))
                return &t->n[i];
    return NULL;
}

static XmlNode *page_named(XmlTree *t, const char *tag, const char *name)
{
    size_t i;
    const char *v;
    if (!name)
        return NULL;
    for (i = 0; i < t->count; i++)
        if (is(&t->n[i], tag) && (v = xml_attr(&t->n[i], S("name"))) != NULL && !strcmp(v, name))
            return &t->n[i];
    return NULL;
}

static XmlNode *page_root(XmlTree *t, const char *key)
{
    size_t i;
    for (i = 0; i < t->count; i++)
        if (is(&t->n[i], key))
            return &t->n[i];
    return NULL;
}

static void page_open(Book *b, XmlNode *n, Buf *out, const char **skip, const char *extra)
{
    size_t i, j, p = n->start, z = n->open_end - 1;
    if (RAW(b)[z - 1] == '/')
        z--;
    for (i = 0; i < n->na; i++)
        for (j = 0; skip[j]; j++)
            if (!strcmp(n->a[i].name, skip[j])) {
                slice(b, out, p, attr_start(b, n, &n->a[i]));
                p = n->a[i].end + 1;
                break;
            }
    slice(b, out, p, z);
    if (extra)
        str(out, extra);
    str(out, ">");
}

static int clone_safe(XmlTree *t, XmlNode *n)
{
    size_t i, j;
    if (!n)
        return 1;
    for (i = (size_t)(n - t->n); i < t->count && t->n[i].start < n->end; i++) {
        XmlNode *q = &t->n[i];
        if (q->kind != XN_ELEMENT)
            continue;
        for (j = 0; j < q->na; j++) {
            const char *key = strrchr(q->a[j].name, '|');
            if (key && !strcmp(key, "|id"))
                return 0;
        }
    }
    return 1;
}

static void page_container(Book *b, XmlNode *n, size_t where, const char *local, const Buf *def,
    PagePatch *change)
{
    if (!n) {
        change->a = change->z = where;
        fmt(&change->xml, "<oscontainer:%s xmlns:oscontainer=\"%s\">%s</oscontainer:%s>", local, NS_OFF, def->s,
            local);
    } else if (n->close_start < n->open_end) {
        change->a = n->start;
        change->z = n->end;
        opening(b, n, &change->xml, NULL, 1, NULL);
        str(&change->xml, def->s);
        closing(b, n, &change->xml);
    } else {
        change->a = change->z = n->close_start;
        str(&change->xml, def->s);
    }
}

static int page_pair(Book *b, PagePatch *a, PagePatch *z, Buf *out)
{
    if (a->z > z->a)
        return 0;
    slice(b, out, 0, a->a);
    str(out, a->xml.s);
    slice(b, out, a->z, z->a);
    str(out, z->xml.s);
    slice(b, out, z->z, b->tree.len[0]);
    return out->n <= MAX_XML;
}

static int local_range(const char *s, int *r0, int *c0, int *r1, int *c1)
{
    if (!cell_address(&s, r0, c0))
        return 0;
    *r1 = *r0;
    *c1 = *c0;
    if (*s == ':') {
        s++;
        if (!cell_address(&s, r1, c1))
            return 0;
    }
    return !*s && *r0 <= *r1 && *c0 <= *c1;
}

static void sheet_endpoint(Buf *a, const char *sheet, int r, int c)
{
    Buf name = {0};
    char addr[32];
    const char *s;
    str(&name, "'");
    for (s = sheet; *s; s++) {
        if (*s == '\'')
            str(&name, "'");
        add(&name, s, 1);
    }
    str(&name, "'.");
    cell_name(r, c, addr);
    str(&name, addr);
    escxml(a, name.s);
    free(name.s);
}

static int area_attr(Book *b, int sh, const char *area, const char *prefix, Buf *a)
{
    int r0, c0, r1, c1;
    if (!strcmp(area, "auto"))
        return 1;
    if (!local_range(area, &r0, &c0, &r1, &c1)) {
        err("Invalid print range");
        return 0;
    }
    fmt(a, " %s:print-ranges=\"", prefix);
    sheet_endpoint(a, b->s[sh].name, r0, c0);
    str(a, ":");
    sheet_endpoint(a, b->s[sh].name, r1, c1);
    str(a, "\"");
    return 1;
}

int book_print_area(Book *b, int sh, const char *area)
{
    XmlNode *n = &b->tree.n[b->s[sh].node];
    Buf extra = {0}, out = {0};
    char prefix[32];
    int serial = 0, ok = 0;
    const char *skip[] = {T("print-ranges"), NULL};
    if (protected_node(n)) {
        err("Protected sheet");
        return 0;
    }
    do {
        sprintf(prefix, "osarea%d", ++serial);
    } while (strstr(RAW(b), prefix));
    fmt(&extra, " xmlns:%s=\"%s\"", prefix, NS_TABLE);
    if (!area_attr(b, sh, area, prefix, &extra))
        goto done;
    page_open(b, n, &out, skip, extra.s);
    if (n->close_start < n->open_end)
        closing(b, n, &out);
    ok = patch(b, n->start, n->open_end, &out);
done:
    free(extra.s);
    free(out.s);
    return ok;
}

int book_page_setup(Book *b, int sh, const PageSetup *p)
{
    Book st = {0};
    XmlTree parsed = {0};
    XmlNode *root, *aut, *masters, *layout = NULL, *master = NULL, *prop = NULL, *table, *oldstyle = NULL, *ca, *body,
            *cr;
    const char *nm, *val, *q, *z;
    int serial = 0, ok = 0, common = 0;
    char pre[32], fp[40], tp[40], ln[64], mn[64], tn[64];
    Buf ld = {0}, md = {0}, td = {0}, args = {0}, options = {0}, layoutxml = {0}, contentxml = {0}, flags = {0};
    PagePatch one = {0}, two = {0}, three = {0}, four = {0};
    const char *name_skip[] = {S("name"), NULL}, *master_skip[] = {S("name"), S("page-layout-name"), NULL},
          *table_skip[] = {S("name"), S("master-page-name"), NULL}, *sheet_skip[] = {T("style-name"), T("print-ranges"),
              NULL};
    const char *prop_skip[] = {
        F("page-width"),
        F("page-height"),
        F("margin"),
        F("margin-left"),
        F("margin-right"),
        F("margin-top"),
        F("margin-bottom"),
        S("print-orientation"),
        S("scale-to"),
        S("scale-to-pages"),
        S("scale-to-X"),
        S("scale-to-Y"),
        S("print"),
        NULL
    };
    if (sh < 0 || (size_t) sh >= b->n)
        return 0;
    table = &b->tree.n[b->s[sh].node];
    if (protected_node(table)) {
        err("Protected sheet");
        return 0;
    }
    root = page_root(&b->styles, O("document-styles"));
    cr = page_root(&b->tree, O("document-content"));
    if (!root || root->close_start < root->open_end || !cr) {
        err("No editable styles.xml or content.xml");
        return 0;
    }
    aut = page_child(&b->styles, root, O("automatic-styles"));
    masters = page_child(&b->styles, root, O("master-styles"));
    ca = page_child(&b->tree, cr, O("automatic-styles"));
    body = page_child(&b->tree, cr, O("body"));
    if (!body)
        return 0;
    st.tree = b->styles;
    /* Borrow, never free. */
    nm = sheet_master(b, sh);
    master = page_named(&b->styles, S("master-page"), nm);
    if (master) {
        layout = page_named(&b->styles, S("page-layout"), xml_attr(master, S("page-layout-name")));
        if (!layout || !aut || !masters || layout->parent != (size_t)(aut - b->styles.n) ||
            master->parent != (size_t)(masters - b->styles.n) || !clone_safe(&b->styles, layout) || !clone_safe(&b->styles,
                master)) {
            err("Complex master/page style cannot safely be cloned");
            goto done;
        }
        prop = page_child(&b->styles, layout, S("page-layout-properties"));
    } else if (strcmp(nm, "Default")) {
        err("Assigned master page not found");
        goto done;
    }
    nm = xml_attr(table, T("style-name"));
    if (nm) {
        oldstyle = page_named(&b->tree, S("style"), nm);
        if (oldstyle && (!ca || oldstyle->parent != (size_t)(ca - b->tree.n) || !clone_safe(&b->tree,
                    oldstyle))) {
            err("Complex automatic table style");
            goto done;
        }
        if (!oldstyle) {
            oldstyle = page_named(&b->styles, S("style"), nm);
            if (!oldstyle || oldstyle->parent == NO_NODE || !is(&b->styles.n[oldstyle->parent], O("styles"))) {
                err("Unresolved or non-common table style");
                goto done;
            }
            common = 1;
        }
        val = xml_attr(oldstyle, S("family"));
        if (!val || strcmp(val, "table")) {
            err("Not a table style");
            goto done;
        }
    }
    do {
        sprintf(pre, "ospage%d", ++serial);
        sprintf(ln, "Oddsheet_Page_%d", serial);
        sprintf(mn, "Oddsheet_Master_%d", serial);
        sprintf(tn, "Oddsheet_Table_%d", serial);
    } while (strstr(RAW(b), pre) || strstr(st.tree.raw[0], pre) || !unique_style(b, ln) || !unique_style(b, mn) ||
        !unique_style(b, tn));
    sprintf(fp, "%sf", pre);
    sprintf(tp, "%st", pre);
    fmt(&args, " xmlns:%s=\"%s\" %s:name=\"%s\"", pre, NS_STY, pre, ln);
    if (layout)
        page_open(&st, layout, &ld, name_skip, args.s);
    else
        fmt(&ld, "<%s:page-layout%s>", pre, args.s);
    free(args.s);
    memset(&args, 0, sizeof args);
    fmt(&options, " xmlns:%s=\"%s\" xmlns:%s=\"%s\" %s:page-width=\"%.3fpt\" %s:page-height=\"%.3fpt\" %s:margin-left=\"%.3fpt\" %s:margin-right=\"%.3fpt\" %s:margin-top=\"%.3fpt\" %s:margin-bottom=\"%.3fpt\" %s:print-orientation=\"%s\" %s:scale-to=\"%d%%\"", pre, NS_STY, fp, NS_FO, fp, p->pw, fp, p->ph, fp, p->l, fp, p->r, fp, p->t, fp, p->b, pre, p->landscape ? "landscape" : "portrait", pre, p->scale);
    /* Preserve non-grid print tokens (objects, charts, etc.). */
    val = prop ? xml_attr(prop, S("print")) : NULL;
    for (q = val ? val : ""; *q; q = z) {
        while (isspace((unsigned char)*q))
            q++;
        z = q;
        while (*z && !isspace((unsigned char)*z))
            z++;
        if (z == q)
            break;
        if ((z - q == 4 && !strncmp(q, "grid", 4)) || (z - q == 7 && !strncmp(q, "headers", 7)))
            continue;
        if (flags.n)
            str(&flags, " ");
        add(&flags, q, z - q);
    }
    if (p->grid) {
        if (flags.n)
            str(&flags, " ");
        str(&flags, "grid");
    }
    if (p->headings) {
        if (flags.n)
            str(&flags, " ");
        str(&flags, "headers");
    }
    if (flags.n) {
        fmt(&options, " %s:print=\"", pre);
        escxml(&options, flags.s);
        str(&options, "\"");
    }
    if (layout && prop)
        slice(&st, &ld, layout->open_end, prop->start);
    if (prop) {
        page_open(&st, prop, &ld, prop_skip, options.s);
        if (prop->close_start >= prop->open_end)
            slice(&st, &ld, prop->open_end, prop->close_start);
        closing(&st, prop, &ld);
    } else
        fmt(&ld, "<%s:page-layout-properties%s/>", pre, options.s);
    if (layout) {
        if (layout->close_start >= layout->open_end)
            slice(&st, &ld, prop ? prop->end : layout->open_end, layout->close_start);
        closing(&st, layout, &ld);
    } else
        fmt(&ld, "</%s:page-layout>", pre);
    fmt(&args, " xmlns:%s=\"%s\" %s:name=\"%s\" %s:page-layout-name=\"%s\"", pre, NS_STY, pre, mn, pre, ln);
    if (master) {
        page_open(&st, master, &md, master_skip, args.s);
        if (master->close_start >= master->open_end)
            slice(&st, &md, master->open_end, master->close_start);
        closing(&st, master, &md);
    } else
        fmt(&md, "<%s:master-page%s/>", pre, args.s);
    free(args.s);
    memset(&args, 0, sizeof args);
    fmt(&args, " xmlns:%s=\"%s\" %s:name=\"%s\" %s:master-page-name=\"%s\"", pre, NS_STY, pre, tn, pre, mn);
    if (oldstyle && !common) {
        page_open(b, oldstyle, &td, table_skip, args.s);
        if (oldstyle->close_start >= oldstyle->open_end)
            slice(b, &td, oldstyle->open_end, oldstyle->close_start);
        closing(b, oldstyle, &td);
    } else {
        fmt(&td, "<%s:style%s %s:family=\"table\"", pre, args.s, pre);
        if (common) {
            fmt(&td, " %s:parent-style-name=\"", pre);
            escxml(&td, nm);
            str(&td, "\"");
        }
        str(&td, "/>");
    }
    free(args.s);
    memset(&args, 0, sizeof args);
    fmt(&args, " xmlns:%s=\"%s\" %s:style-name=\"%s\"", tp, NS_TABLE, tp, tn);
    if (!area_attr(b, sh, p->area, tp, &args))
        goto done;
    page_container(&st, aut, masters ? masters->start : root->close_start, "automatic-styles", &ld, &one);
    page_container(&st, masters, root->close_start, "master-styles", &md, &two);
    if (!page_pair(&st, &one, &two, &layoutxml) || !tree_parse(&parsed, 0, "styles.xml", layoutxml.s, layoutxml.n) ||
        parsed.limited) {
        err("Cannot generate page styles");
        goto done;
    }
    page_container(b, ca, body->start, "automatic-styles", &td, &three);
    four.a = table->start;
    four.z = table->open_end;
    page_open(b, table, &four.xml, sheet_skip, args.s);
    if (table->close_start < table->open_end)
        closing(b, table, &four.xml);
    if (!page_pair(b, &three, &four, &contentxml) || !book_parse(b, contentxml.s, contentxml.n)) {
        err("Cannot assign page style");
        goto done;
    }
    tree_free(&b->styles);
    b->styles = parsed;
    memset(&parsed, 0, sizeof parsed);
    b->styles_dirty = b->dirty = 1;
    ok = 1;
done:
    tree_free(&parsed);
    free(ld.s);
    free(md.s);
    free(td.s);
    free(args.s);
    free(options.s);
    free(layoutxml.s);
    free(contentxml.s);
    free(flags.s);
    free(one.xml.s);
    free(two.xml.s);
    free(three.xml.s);
    free(four.xml.s);
    return ok;
}

/* Reset specifications reuse the same property mapping as explicit edits.
 * Unlike setting an opposite value, reset removes the local attribute. */
static const char *reset_example(const char *spec)
{
    static const char *const fields[][2] = {
        {"font", "font=Sans"}, {"size", "size=12pt"}, {"weight", "bold"},
        {"slant", "italic"}, {"underline", "underline"}, {"align", "left"},
        {"vertical", "top"}, {"wrap", "wrap"}, {"border", "border"},
        {"fg", "fg=#000000"}, {"bg", "bg=transparent"}, {"number", "general"}
    };
    size_t i;
    if (strncmp(spec, "inherit=", 8)) return NULL;
    for (i = 0; i < sizeof fields / sizeof fields[0]; i++)
        if (!strcmp(spec + 8, fields[i][0])) return fields[i][1];
    return NULL;
}

static int parse_format(const char *spec, Format *f)
{
    const char *group = NULL, *key = NULL, *val = NULL, *local = NULL, *num = NULL, *arg;
    char *end;
    long d;
    int dec = 2;
    const char *example = reset_example(spec);
    if (example) spec = example;
    if (!strncmp(spec, "font=", 5) && spec[5] && !strpbrk(spec + 5, "<>&\"'\r\n\t")) {
        group = "text-properties"; key = F("font-family"); local = "font-family"; val = spec + 5;
    } else if (!strncmp(spec, "size=", 5)) {
        double pt = strtod(spec + 5, &end);
        if (end == spec + 5 || strcmp(end, "pt") || !(pt >= 1 && pt <= 400) || strspn(spec + 5, "0123456789.") != (size_t)(end - spec - 5)) {
            err("Font size must be 1 to 400 pt"); return 0;
        }
        group = "text-properties"; key = F("font-size"); local = "font-size"; val = spec + 5;
    } else if (!strcmp(spec, "bold") || !strcmp(spec, "normal")) {
        group = "text-properties";
        key = F("font-weight");
        local = "font-weight";
        val = !strcmp(spec, "bold") ? "bold" : "normal";
    } else if (!strcmp(spec, "italic") || !strcmp(spec, "roman")) {
        group = "text-properties";
        key = F("font-style");
        local = "font-style";
        val = !strcmp(spec, "italic") ? "italic" : "normal";
    } else if (!strcmp(spec, "underline") || !strcmp(spec, "no-underline")) {
        group = "text-properties";
        key = S("text-underline-style");
        local = "text-underline-style";
        val = !strcmp(spec, "underline") ? "solid" : "none";
    } else if (!strcmp(spec, "left") || !strcmp(spec, "right") || !strcmp(spec, "center")) {
        group = "paragraph-properties";
        key = F("text-align");
        local = "text-align";
        val = spec;
    } else if (!strncmp(spec, "fg=", 3) && fmt_colour(spec + 3)) {
        group = "text-properties";
        key = F("color");
        local = "color";
        val = spec + 3;
    } else if (!strncmp(spec, "bg=", 3) && (fmt_colour(spec + 3) || !strcmp(spec + 3, "transparent"))) {
        group = "table-cell-properties";
        key = F("background-color");
        local = "background-color";
        val = spec + 3;
    } else if (!strcmp(spec, "top") || !strcmp(spec, "middle") || !strcmp(spec, "bottom")) {
        group = "table-cell-properties";
        key = S("vertical-align");
        local = "vertical-align";
        val = spec;
    } else if (!strcmp(spec, "wrap") || !strcmp(spec, "nowrap")) {
        group = "table-cell-properties";
        key = F("wrap-option");
        local = "wrap-option";
        val = !strcmp(spec, "wrap") ? "wrap" : "no-wrap";
    } else if (!strcmp(spec, "border") || !strcmp(spec, "no-border")) {
        group = "table-cell-properties";
        key = F("border");
        local = "border";
        val = !strcmp(spec, "border") ? "0.75pt solid #000000" : "none";
    } else if (!strcmp(spec, "date"))
        num = "date";
    else if (!strcmp(spec, "general"))
        num = "general";
    else {
        arg = strchr(spec, '=');
        if (arg) {
            d = strtol(arg + 1, &end, 10);
            if (end != arg + 1 && !*end && d >= 0 && d <= 15) {
                dec = (int) d;
                if (!strncmp(spec, "number=", 7))
                    num = "number";
                else if (!strncmp(spec, "currency=", 9))
                    num = "currency";
                else if (!strncmp(spec, "percent=", 8))
                    num = "percentage";
            }
        }
    }
    if (!group && !num) {
        err("Unknown format: %s", spec);
        return 0;
    }
    f->group = group;
    f->key = key;
    f->val = val;
    f->local = local;
    f->num = num;
    f->dec = dec;
    return 1;
}

static void number_style(Buf *def, const char *num, const char *data, int dec)
{
    if (num && !strcmp(num, "general")) {
        /* A number element without fixed decimal places is ODF General. */
        fmt(def, "<n:number-style xmlns:n=\"%s\" xmlns:s=\"%s\" s:name=\"%s\"><n:number n:min-integer-digits=\"1\"/></n:number-style>", NF, NS_STY, data);
    } else if (num) {
        fmt(def, "<n:%s-style xmlns:n=\"%s\" xmlns:s=\"%s\" s:name=\"%s\">", num, NF, NS_STY, data);
        if (!strcmp(num, "date"))
            str(def, "<n:year n:style=\"long\"/><n:text>-</n:text><n:month n:style=\"long\"/><n:text>-</n:text><n:day n:style=\"long\"/>");
        else {
            if (!strcmp(num, "currency"))
                str(def, "<n:currency-symbol n:language=\"en\" n:country=\"CA\">$</n:currency-symbol>");
            fmt(def, "<n:number n:decimal-places=\"%d\" n:min-integer-digits=\"1\" n:grouping=\"%s\"/>", dec, !strcmp(num,
                    "percentage") ? "false" : "true");
            if (!strcmp(num, "percentage"))
                str(def, "<n:text>%</n:text>");
        }
        fmt(def, "</n:%s-style>", num);
    }
}

static int format_definition(Book *b, const char *base, const char *spec, char *created, int *serial, Buf *defs)
{
    const char *group, *key, *val, *local, *num;
    Format f;
    char name[64], data[64], prefix[40];
    int dec, ok = 0, found = 0, reset = reset_example(spec) != NULL;
    XmlTree *t = NULL;
    XmlNode *old = NULL, *q;
    size_t i, p;
    Buf def = {0}, extra = {0}, prop = {0};
    if (!strncmp(spec, "style=", 6)) {
        if (spec[6] && !lookup_cell_style(b, spec + 6, &t)) {
            err("Unknown cell style");
            return 0;
        }
        return 0;
    }
    if (!parse_format(spec, &f))
        return 0;
    group = f.group;
    key = f.key;
    val = f.val;
    local = f.local;
    num = f.num;
    dec = f.dec;
    do {
        sprintf(name, "Oddsheet_Cell_%d", ++*serial);
        sprintf(data, "Oddsheet_Data_%d", *serial);
        sprintf(prefix, "osfmt%d", *serial);
    } while (!unique_style(b, name) || !unique_style(b, data) || strstr(RAW(b), prefix));
    if (num && !reset)
        number_style(&def, num, data, dec);
    if (group && !reset)
        fmt(&prop, " xmlns:%s=\"%s\" %s:%s=\"%s\"", prefix, !strncmp(key, NS_STY "|", strlen(NS_STY) + 1) ? NS_STY : NS_FO,
            prefix, local, val);
    if (base)
        old = lookup_cell_style(b, base, &t);
    /* Automatic styles cannot be parents of automatic styles. Clone the local
       definition and change only the requested attribute; named styles can be parents. */
    if (old && t == &b->tree && old->parent != NO_NODE && is(&t->n[old->parent], O("automatic-styles"))) {
        fmt(&extra, " xmlns:%s=\"%s\" %s:name=\"%s\"", prefix, NS_STY, prefix, name);
        if (num && !reset)
            fmt(&extra, " %s:data-style-name=\"%s\"", prefix, data);
        replace_open(b, old, &def, S("name"), num ? S("data-style-name") : NULL, extra.s);
        p = old->open_end;
        for (i = old->first; i != NO_NODE; i = t->n[i].next) {
            q = &t->n[i];
            if (group && q->kind == XN_ELEMENT && !strncmp(q->name, NS_STY "|", strlen(NS_STY) + 1) &&
                !strcmp(q->name + strlen(NS_STY) + 1, group)) {
                slice(b, &def, p, q->start);
                replace_open(b, q, &def, key, !strcmp(key, F("font-family")) ? S("font-name") : NULL, prop.s);
                if (q->close_start >= q->open_end)
                    slice(b, &def, q->open_end, q->close_start);
                closing(b, q, &def);
                p = q->end;
                found = 1;
            }
        }
        if (old->close_start >= p)
            slice(b, &def, p, old->close_start);
        if (group && !found && !reset)
            fmt(&def, "<%s:%s xmlns:f=\"%s\" f:%s=\"%s\"/>", prefix, group, !strncmp(key, NS_STY "|",
                    strlen(NS_STY) + 1) ? NS_STY : NS_FO, local, val);
        closing(b, old, &def);
    } else {
        if (base && !old) {
            err("Unknown inherited cell style");
            goto done;
        }
        if (old && old->parent != NO_NODE && !is(&t->n[old->parent], O("styles"))) {
            err("Non-local automatic style: formatting protected");
            goto done;
        }
        fmt(&def, "<s:style xmlns:s=\"%s\" s:name=\"%s\" s:family=\"table-cell\"", NS_STY, name);
        if (base) {
            str(&def, " s:parent-style-name=\"");
            escxml(&def, base);
            str(&def, "\"");
        }
        if (num)
            fmt(&def, " s:data-style-name=\"%s\"", data);
        str(&def, ">");
        if (group)
            fmt(&def, "<s:%s xmlns:f=\"%s\" f:%s=\"%s\"/>", group, !strncmp(key, NS_STY "|",
                    strlen(NS_STY) + 1) ? NS_STY : NS_FO, local, val);
        str(&def, "</s:style>");
    }
    str(defs, def.s);
    strcpy(created, name);
    ok = 1;
done:
    free(def.s);
    free(extra.s);
    free(prop.s);
    return ok;
}

/* Clear local automatic formatting without changing the named style.
 * Never alter inherited row/column defaults or the shared definition. */
static const char *clear_style(Book *b, const char *base)
{
    XmlTree *t = NULL;
    XmlNode *n;
    const char *parent;
    int depth = 0;
    if (!base || !*base)
        return "";
    while (depth++ < 32) {
        n = lookup_cell_style(b, base, &t);
        if (!n || n->parent == NO_NODE) {
            err("Unresolved cell style");
            return NULL;
        }
        if (is(&t->n[n->parent], O("styles")))
            return base;
        if (!is(&t->n[n->parent], O("automatic-styles"))) {
            err("Unsupported cell style");
            return NULL;
        }
        parent = xml_attr(n, S("parent-style-name"));
        if (!parent || !*parent)
            return "";
        base = parent;
    }
    err("Cyclic style inheritance");
    return NULL;
}

static int format_one(Book *b, int sh, int row, int col, const char *spec, char *created)
{
    XmlTree *t = NULL;
    Buf defs = {0};
    int serial = 0, ok;
    if (!strcmp(spec, "clear-direct")) {
        const char *base = cell_attr(b, book_cell(b, sh, row, col, NULL), T("style-name")), *name = clear_style(b,
            base);
        return name ? (!base || !strcmp(base, name) ? 1 : style_ref(b, sh, row, col, name)) : 0;
    }
    if (!strncmp(spec, "style=", 6)) {
        if (spec[6] && !lookup_cell_style(b, spec + 6, &t)) {
            err("Unknown cell style");
            return 0;
        }
        return style_ref(b, sh, row, col, spec + 6);
    }
    ok = format_definition(b, cell_style_name(b, sh, row, col), spec, created, &serial, &defs) && add_style(b, &defs) &&
        style_ref(b, sh, row, col, created);
    free(defs.s);
    return ok;
}

/* Run-based format operation: split only at range and effective-style
 * boundaries; the rectangular area is never materialised as individual cells. */
typedef struct {
    char *base;
    char name[64];
} StyleMap;
typedef struct {
    Book *b;
    int sh, c0, c1, serial;
    const char *spec;
    StyleMap *map;
    size_t n, cap;
    Buf defs;
} RangeFmt;
static const char *range_style(RangeFmt *f, const char *base)
{
    size_t i;
    StyleMap *m;
    if (!strcmp(f->spec, "clear-direct"))
        return clear_style(f->b, base);
    if (!strncmp(f->spec, "style=", 6))
        return f->spec + 6;
    if (reset_example(f->spec)) {
        XmlTree *tree = NULL;
        XmlNode *node;
        if (!base || !*base) return "";
        node = lookup_cell_style(f->b, base, &tree);
        if (!node || node->parent == NO_NODE) { err("Unresolved cell style"); return NULL; }
        if (!is(&tree->n[node->parent], O("automatic-styles"))) return base;
        if (tree != &f->b->tree) { err("Non-local automatic style: formatting protected"); return NULL; }
    }
    if (!base)
        base = "";
    for (i = 0; i < f->n; i++)
        if (!strcmp(f->map[i].base, base))
            return f->map[i].name;
    if (f->n >= 4096) {
        err("Too many distinct styles in range");
        return NULL;
    }
    if (f->n == f->cap)
        f->map = grow(f->map, &f->cap, sizeof *f->map);
    m = &f->map[f->n];
    if (!format_definition(f->b, *base ? base : NULL, f->spec, m->name, &f->serial, &f->defs))
        return NULL;
    m->base = xs(base);
    f->n++;
    return m->name;
}

static const char *col_default(RangeFmt *f, int col, int *end)
{
    Sheet *s = &f->b->s[f->sh];
    size_t lo = 0, hi = s->nc, m;
    Column *cl;
    while (lo < hi) {
        m = lo + (hi - lo) / 2;
        cl = &s->columns[m];
        if (col < cl->col)
            hi = m;
        else if (col >= cl->col + cl->count)
            lo = m + 1;
        else {
            *end = cl->col + cl->count;
            return xml_attr(&f->b->tree.n[cl->node], T("default-cell-style-name"));
        }
    }
    *end = lo < s->nc ? s->columns[lo].col : COLMAX;
    return NULL;
}

static int formatted_run(RangeFmt *f, Buf *out, Cell *cell, const char *rowbase, int c0, int c1)
{
    Book *b = f->b;
    XmlNode *n = cell ? &b->tree.n[cell->node] : NULL;
    const char *base, *name;
    int end, seg;
    Buf attr = {0};
    if (n && (!is(n, T("table-cell")) || protected_node(n) || xml_attr(n, T("number-matrix-columns-spanned")) || xml_attr(n,
                T("number-matrix-rows-spanned")) || xml_attr(n, T("number-columns-spanned")) || xml_attr(n,
                T("number-rows-spanned")))) {
        err("Range intersects protected, merged or matrix cells");
        return 0;
    }
    while (c0 < c1) {
        base = cell_attr(b, cell, T("style-name"));
        if (!base && strcmp(f->spec, "clear-direct") && !reset_example(f->spec))
            base = rowbase;
        end = c1;
        if (!base && strncmp(f->spec, "style=", 6) && strcmp(f->spec, "clear-direct") && !reset_example(f->spec)) {
            base = col_default(f, c0, &end);
            if (end > c1)
                end = c1;
        }
        seg = end - c0;
        if (seg <= 0)
            return 0;
        if (cell && cell->count > 1 && (c0 != cell->col || seg != cell->count) && (cell_attr(b, cell, T("formula")) ||
                !cell_simple(b, cell) || xml_attr(n, NS_XML "|id"))) {
            err("Cannot split repeated complex or formula cells");
            return 0;
        }
        name = range_style(f, base);
        if (!name)
            return 0;
        /* An empty name means revert to the row/column default. */
        if (n) {
            char prefix[40];
            int j = 0;
            do {
                sprintf(prefix, "osrange%d", ++j);
            } while (strstr(RAW(b), prefix));
            if (*name || seg > 1)
                fmt(&attr, " xmlns:%s=\"%s\"", prefix, NS_TABLE);
            if (*name) {
                fmt(&attr, " %s:style-name=\"", prefix);
                escxml(&attr, name);
                str(&attr, "\"");
            }
            if (seg > 1)
                fmt(&attr, " %s:number-columns-repeated=\"%d\"", prefix, seg);
            replace_open(b, n, out, T("style-name"), T("number-columns-repeated"), attr.s);
            if (n->close_start >= n->open_end)
                slice(b, out, n->open_end, n->close_start);
            closing(b, n, out);
            free(attr.s);
            memset(&attr, 0, sizeof attr);
        } else {
            fmt(out, "<table:table-cell xmlns:table=\"%s\"", NS_TABLE);
            if (*name) {
                str(out, " table:style-name=\"");
                escxml(out, name);
                str(out, "\"");
            }
            if (seg > 1)
                fmt(out, " table:number-columns-repeated=\"%d\"", seg);
            str(out, "/>");
        }
        c0 = end;
    }
    return 1;
}

static int formatted_row(RangeFmt *f, Buf *out, Row *r, int count)
{
    Book *b = f->b;
    XmlNode *rn = r ? &b->tree.n[r->node] : NULL, *cn;
    size_t i, p = rn ? rn->open_end : 0;
    int c = 0, a, z, first = f->c0, last = f->c1 + 1;
    const char *rowbase = rn ? xml_attr(rn, T("default-cell-style-name")) : NULL;
    if (rn)
        opening(b, rn, out, T("number-rows-repeated"), count, NULL);
    else {
        fmt(out, "<table:table-row xmlns:table=\"%s\"", NS_TABLE);
        if (count > 1)
            fmt(out, " table:number-rows-repeated=\"%d\"", count);
        str(out, ">");
    }
    if (r)
        for (i = 0; i < r->n; i++) {
            Cell *cell = &r->cells[i];
            cn = &b->tree.n[cell->node];
            a = cell->col;
            z = a + cell->count;
            slice(b, out, p, cn->start);
            p = cn->end;
            if (a >= last || z <= first) {
                slice(b, out, cn->start, cn->end);
            } else {
                if (a < first)
                    clone_run(b, cn, out, T("number-columns-repeated"), first - a);
                if (!formatted_run(f, out, cell, rowbase, a > first ? a : first, z < last ? z : last))
                    return 0;
                if (z > last)
                    clone_run(b, cn, out, T("number-columns-repeated"), z - last);
            }
            c = z;
        }
    if (c < last) {
        if (c < first) {
            empty_cells(out, first - c);
            c = first;
        }
        if (!formatted_run(f, out, NULL, rowbase, c, last))
            return 0;
    }
    if (rn) {
        if (rn->close_start >= p)
            slice(b, out, p, rn->close_start);
        closing(b, rn, out);
    } else
        str(out, "</table:table-row>");
    return out->n <= MAX_XML;
}

static int large_format(Book *b, int sh, int r0, int c0, int r1, int c1, const char *spec)
{
    RangeFmt f;
    Sheet *s = &b->s[sh];
    XmlNode *sheet = &b->tree.n[s->node], *rn;
    Buf out = {0};
    size_t i, j, p = 0, len = b->tree.len[0];
    int a, z, end = r1 + 1, last = 0, dirty = b->dirty, ok = 0;
    char *original;
    XmlTree *t = NULL;
    memset(&f, 0, sizeof f);
    f.b = b;
    f.sh = sh;
    f.c0 = c0;
    f.c1 = c1;
    f.spec = spec;
    if (protected_node(sheet)) {
        err("Protected sheet");
        return 0;
    }
    if (!strncmp(spec, "style=", 6) && spec[6] && !lookup_cell_style(b, spec + 6, &t)) {
        err("Unknown cell style");
        return 0;
    }
    original = xn(RAW(b), len);
    for (i = 0; i < s->n; i++) {
        Row *r = &s->rows[i];
        rn = &b->tree.n[r->node];
        a = r->row;
        z = a + r->count;
        last = z;
        if (z <= r0 || a >= end)
            continue;
        if (r->count > 1 && (a < r0 || z > end)) {
            if (xml_attr(rn, NS_XML "|id")) {
                err("Cannot split repeated rows with IDs");
                goto done;
            }
            for (j = 0; j < r->n; j++)
                if (cell_attr(b, &r->cells[j], T("formula")) || !cell_simple(b, &r->cells[j]) || cell_attr(b, &r->cells[j],
                        NS_XML "|id")) {
                    err("Cannot split repeated complex or formula rows");
                    goto done;
                }
        }
        slice(b, &out, p, rn->start);
        p = rn->end;
        if (a < r0)
            clone_run(b, rn, &out, T("number-rows-repeated"), r0 - a);
        if (!formatted_row(&f, &out, r, (z < end ? z : end) - (a > r0 ? a : r0)))
            goto done;
        if (z > end)
            clone_run(b, rn, &out, T("number-rows-repeated"), z - end);
    }
    if (last < end) {
        if (sheet->close_start < sheet->open_end) {
            err("Empty self-closing sheet; enter a cell first");
            goto done;
        }
        slice(b, &out, p, sheet->close_start);
        p = sheet->close_start;
        if (last < r0) {
            empty_rows(&out, r0 - last);
            last = r0;
        }
        if (!formatted_row(&f, &out, NULL, end - last))
            goto done;
    }
    slice(b, &out, p, len);
    if (out.n > MAX_XML || !book_parse(b, out.s, out.n)) {
        err("Range formatting produced invalid or oversized XML");
        goto done;
    }
    if (f.defs.n && !add_style(b, &f.defs)) {
        char msg[512];
        snprintf(msg, sizeof msg, "%s", error_msg);
        book_parse(b, original, len);
        b->dirty = dirty;
        err("Cannot install range styles: %s", msg);
        goto done;
    }
    b->dirty = 1;
    ok = 1;
done:
    for (i = 0; i < f.n; i++)
        free(f.map[i].base);
    free(f.map);
    free(f.defs.s);
    free(out.s);
    free(original);
    return ok;
}

int cell_format_range(Book *b, int sh, int r0, int c0, int r1, int c1, const char *spec)
{
    char *original, *bases[256], names[256][64];
    size_t len;
    int dirty, r, c, ok = 1, n = 0, i;
    const char *base;
    if (sh < 0 || (size_t) sh >= b->n || r0 < 0 || c0 < 0 || r1 < r0 || c1 < c0 || r1 >= ROWMAX ||
        c1 >= COLMAX) {
        err("Invalid formatting range");
        return 0;
    }
    if (reset_example(spec) || (double)(r1 - r0 + 1)*(c1 - c0 + 1) > 256)
        return large_format(b, sh, r0, c0, r1, c1, spec);
    len = b->tree.len[0];
    original = xn(RAW(b), len);
    dirty = b->dirty;
    for (r = r0; r <= r1 && ok; r++)
        for (c = c0; c <= c1; c++) {
            if (!strncmp(spec, "style=", 6) || !strcmp(spec, "clear-direct")) {
                if (!format_one(b, sh, r, c, spec, names[0])) {
                    ok = 0;
                    break;
                }
                continue;
            }
            base = cell_style_name(b, sh, r, c);
            if (!base)
                base = "";
            for (i = 0; i < n; i++)
                if (!strcmp(base, bases[i]))
                    break;
            if (i < n)
                ok = style_ref(b, sh, r, c, names[i]);
            else {
                bases[n] = xs(base);
                ok = format_one(b, sh, r, c, spec, names[n]);
                n++;
            }
            if (!ok)
                break;
        }
    for (i = 0; i < n; i++)
        free(bases[i]);
    if (!ok) {
        char msg[512];
        snprintf(msg, sizeof msg, "%s", error_msg);
        book_parse(b, original, len);
        b->dirty = dirty;
        err("%s", msg);
    }
    free(original);
    return ok;
}

/* Stable multi-key sort. Generate self-contained cell fragments
 * first, then replace the selected row segments in a single XML transaction.
 * Never reinterpret a number through the interactive cell input parser. */
#define SORT_LIMIT 8192
#define SORT_KEYS 8
typedef struct {
    char *xml;
    const char *text;
    double number;
    int kind;
} SortCell;
static int sort_cell(Book *b, int sh, int r, int c, int dr, SortCell *out)
{
    static const char *attrs[] = {"value-type", "value", "string-value", "date-value", "currency", "boolean-value",
        "time-value"};
    Cell *cell = book_cell(b, sh, r, c, NULL);
    const char *type = cell_attr(b, cell, O("value-type")), *name, *v, *f = cell_attr(b, cell, T("formula")),
          *result = NULL;
    Buf xml = {0}, key = {0}, shift = {0};
    size_t i;
    XmlNode *n;
    if (!simple_cell(b, cell, 2) || (type && strcmp(type, "float") && strcmp(type, "currency") && strcmp(type,
                "percentage") && strcmp(type, "date") && strcmp(type, "boolean") && strcmp(type, "time") && strcmp(type,
                "string"))) {
        err("Sort supports only simple typed cells and local formulas");
        return 0;
    }
    if (cell) {
        n = &b->tree.n[cell->node];
        for (i = 0; i < n->na; i++) {
            const char *at = n->a[i].name;
            if (!content_attr(at) && strcmp(at, T("style-name"))) {
                err("Sort refuses cells with additional metadata");
                return 0;
            }
        }
        if (cell_attr(b, cell, "urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0|value-type")) {
            v = cell_attr(b, cell, "urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0|value-type");
            if (!type || strcmp(v, type)) {
                err("Sort refuses non-standard typed cell");
                return 0;
            }
        }
    }
    out->text = cell ? cell->text : "";
    if (f) {
        /* Validate the whole expression, including inactive IF branches.
         * A moved formula has copy-style relative reference relocation. */
        if ((type && strcmp(type, "float") && strcmp(type, "string") && strcmp(type, "boolean")) ||
            !formula_shared(b, f, sh) || formula_result(b, sh, r, c, &out->number, &result, 0) != E_OK ||
            !formula_shift(f, dr, 0, 0, &shift)) {
            free(shift.s);
            err("Sort refuses unsupported, repeated, cross-sheet or invalid formula");
            return 0;
        }
        out->kind = result ? 1 : 0;
        out->text = result ? result : "";
    } else if (type && strcmp(type, "string")) {
        if (formula_eval(b, sh, r, c, &out->number, 0) != E_OK) {
            err("Invalid sort value");
            return 0;
        }
        out->kind = 0;
    } else
        out->kind = (type || *out->text) ? 1 : 2;
    name = cell_style_name(b, sh, r, c);
    fmt(&xml, "<table:table-cell xmlns:table=\"%s\" xmlns:office=\"%s\" xmlns:ostext=\"%s\"", NS_TABLE, NS_OFF,
        NS_TXT);
    if (name) {
        str(&xml, " table:style-name=\"");
        escxml(&xml, name);
        str(&xml, "\"");
    }
    if (f) {
        fmt(&xml, " xmlns:osof=\"%s\" table:formula=\"osof:", OFNS);
        escxml(&xml, shift.s);
        str(&xml, "\"/>");
        free(shift.s);
        out->xml = xml.s;
        return 1;
    }
    for (i = 0; i < sizeof attrs / sizeof *attrs; i++) {
        fmt(&key, "%s|%s", NS_OFF, attrs[i]);
        v = cell_attr(b, cell, key.s);
        if (v) {
            fmt(&xml, " office:%s=\"", attrs[i]);
            escxml(&xml, v);
            str(&xml, "\"");
        }
        key.n = 0;
        key.s[0] = 0;
    }
    if (!type && *out->text) {
        str(&xml, " office:value-type=\"string\" office:string-value=\"");
        escxml(&xml, out->text);
        str(&xml, "\"");
    }
    if (*out->text) {
        str(&xml, "><ostext:p>");
        cell_text_xml(&xml, out->text);
        str(&xml, "</ostext:p></table:table-cell>");
    } else
        str(&xml, "/>");
    free(key.s);
    out->xml = xml.s;
    return 1;
}

static int sort_compare(SortCell *cells, int nc, int a, int b, const int *keys, const int *desc, int nkeys)
{
    int i, cmp;
    for (i = 0; i < nkeys; i++) {
        SortCell *x = &cells[a*nc + keys[i]], *y = &cells[b*nc + keys[i]];
        if (x->kind != y->kind)
            cmp = x->kind - y->kind;
        else if (x->kind == 0)
            cmp = x->number > y->number ? 1 : x->number < y->number ? -1 : 0;
        else
            cmp = strcmp(x->text, y->text);
        if (cmp)
            return (desc[i] && x->kind != 2 && y->kind != 2) ? -cmp : cmp;
    }
    return 0;
}

static void sort_merge(SortCell *cells, int nc, int *order, int *tmp, int lo, int hi, const int *keys, const int *desc,
    int nkeys)
{
    int mid = lo + (hi - lo) / 2, i = lo, j = mid, k = lo;
    if (hi - lo < 2)
        return;
    sort_merge(cells, nc, order, tmp, lo, mid, keys, desc, nkeys);
    sort_merge(cells, nc, order, tmp, mid, hi, keys, desc, nkeys);
    while (i < mid && j < hi) {
        if (sort_compare(cells, nc, order[i], order[j], keys, desc, nkeys) <= 0)
            tmp[k++] = order[i++];
        else
            tmp[k++] = order[j++];
    }
    while (i < mid)
        tmp[k++] = order[i++];
    while (j < hi)
        tmp[k++] = order[j++];
    for (k = lo; k < hi; k++)
        order[k] = tmp[k];
}

static void sorted_row(Book *b, Buf *out, Row *r, int c0, int c1, SortCell *cells)
{
    XmlNode *rn = r ? &b->tree.n[r->node] : NULL, *cn;
    size_t i, p = rn ? rn->open_end : 0;
    int last = 0, a, z, c, inserted = 0;
    if (rn)
        opening(b, rn, out, T("number-rows-repeated"), 1, NULL);
    else
        fmt(out, "<table:table-row xmlns:table=\"%s\">", NS_TABLE);
    if (r)
        for (i = 0; i < r->n; i++) {
            Cell *cell = &r->cells[i];
            cn = &b->tree.n[cell->node];
            a = cell->col;
            z = a + cell->count;
            slice(b, out, p, cn->start);
            p = cn->end;
            if (z <= c0 || a > c1)
                slice(b, out, cn->start, cn->end);
            else {
                if (a < c0)
                    clone_run(b, cn, out, T("number-columns-repeated"), c0 - a);
                if (!inserted) {
                    for (c = c0; c <= c1; c++)
                        str(out, cells[c - c0].xml);
                    inserted = 1;
                }
                if (z > c1 + 1)
                    clone_run(b, cn, out, T("number-columns-repeated"), z - c1 - 1);
            }
            last = z;
        }
    if (!inserted) {
        empty_cells(out, c0 - last);
        for (c = c0; c <= c1; c++)
            str(out, cells[c - c0].xml);
    }
    if (rn) {
        if (rn->close_start >= p)
            slice(b, out, p, rn->close_start);
        closing(b, rn, out);
    } else
        str(out, "</table:table-row>");
}

int book_sort_keys(Book *b, int sh, int r0, int c0, int r1, int c1, const int *keys, const int *desc, int nkeys,
    int header)
{
    SortCell *cells = NULL;
    int *order = NULL, *tmp = NULL, nr, nc, r, c, i, lo, hi, k, last = 0, ok = 0, changed = 0;
    size_t ri, p = 0;
    Sheet *s;
    XmlNode *rn, *sheet;
    Buf out = {0};
    nr = r1 - r0 + 1;
    nc = c1 - c0 + 1;
    if (sh < 0 || (size_t) sh >= b->n || r0 < 0 || c0 < 0 || r1 >= ROWMAX || c1 >= COLMAX || nr < 1 || nc < 1 ||
        (double) nr*nc > SORT_LIMIT || nkeys < 1 || nkeys > SORT_KEYS) {
        err("Sort requires a range of at most 8192 cells and 1 to 8 keys");
        return 0;
    }
    if (book_native_status(b, sh)) {
        err("Clear native filter before sorting");
        return 0;
    }
    for (i = 0; i < nkeys; i++)
        if (keys[i] < 0 || keys[i] >= nc) {
            err("Invalid sort key");
            return 0;
        }
    s = &b->s[sh];
    sheet = &b->tree.n[s->node];
    if (protected_node(sheet)) {
        err("Protected sheet");
        return 0;
    }
    if (header) {
        r0++;
        nr--;
    }
    if (nr < 2)
        return 1;
    cells = xmalloc(nr*nc*sizeof *cells);
    memset(cells, 0, nr*nc*sizeof *cells);
    order = xmalloc(nr*sizeof *order);
    tmp = xmalloc(nr*sizeof *tmp);
    for (r = 0; r < nr; r++) {
        order[r] = r;
        for (c = 0; c < nc; c++)
            if (!sort_cell(b, sh, r0 + r, c0 + c, 0, &cells[r*nc + c]))
                goto done;
    }
    sort_merge(cells, nc, order, tmp, 0, nr, keys, desc, nkeys);
    for (r = 0; r < nr; r++)
        if (order[r] != r) {
            changed = 1;
            break;
        }
    if (!changed) {
        ok = 1;
        goto done;
    }
    /* Generate relocated fragments only once the destination is known.
     * No workbook mutation until every formula has been checked. */
    for (r = 0; r < nr; r++)
        if (order[r] != r)
            for (c = 0; c < nc; c++) {
                SortCell *sc = &cells[order[r]*nc + c];
                if (cell_attr(b, book_cell(b, sh, r0 + order[r], c0 + c, NULL), T("formula"))) {
                    free(sc->xml);
                    sc->xml = NULL;
                    if (!sort_cell(b, sh, r0 + order[r], c0 + c, r - order[r], sc))
                        goto done;
                }
            }
    for (ri = 0; ri < s->n; ri++) {
        Row *row = &s->rows[ri];
        rn = &b->tree.n[row->node];
        lo = row->row;
        hi = lo + row->count;
        last = hi;
        if (hi <= r0 || lo > r1)
            continue;
        /* Do not split a repeated row carrying relative formulas or merged cells. */
        if (row->count > 1)
            for (k = 0; k < (int) row->n; k++)
                if (cell_attr(b, &row->cells[k], T("formula")) || !cell_simple(b, &row->cells[k])) {
                    err("Sort refuses repeated complex/formula rows");
                    goto done;
                }
        slice(b, &out, p, rn->start);
        p = rn->end;
        if (lo < r0)
            clone_run(b, rn, &out, T("number-rows-repeated"), r0 - lo);
        for (r = lo > r0 ? lo : r0; r < hi && r <= r1; r++)
            sorted_row(b, &out, row, c0, c1, &cells[order[r - r0]*nc]);
        if (hi > r1 + 1)
            clone_run(b, rn, &out, T("number-rows-repeated"), hi - r1 - 1);
        if (out.n > MAX_XML) {
            err("Sorted XML too large");
            goto done;
        }
    }
    if (last <= r1) {
        if (sheet->close_start < sheet->open_end) {
            err("Empty self-closing sheet");
            goto done;
        }
        slice(b, &out, p, sheet->close_start);
        p = sheet->close_start;
        if (last < r0) {
            empty_rows(&out, r0 - last);
            last = r0;
        }
        for (r = last; r <= r1; r++)
            sorted_row(b, &out, NULL, c0, c1, &cells[order[r - r0]*nc]);
    }
    slice(b, &out, p, b->tree.len[0]);
    if (out.n > MAX_XML || !book_parse(b, out.s, out.n)) {
        err("Sort produced invalid or oversized XML");
        goto done;
    }
    b->dirty = 1;
    ok = 1;
done:
    if (cells)
        for (i = 0; i < nr*nc; i++)
            free(cells[i].xml);
    free(cells);
    free(order);
    free(tmp);
    free(out.s);
    return ok;
}

int book_sort(Book *b, int sh, int r0, int c0, int r1, int c1, int key, int desc, int header)
{
    return book_sort_keys(b, sh, r0, c0, r1, c1, &key, &desc, 1, header);
}

/* Common (named) cell styles belong to styles.xml, not content.xml. */
static int named_node(Book *b, XmlNode *n, XmlTree *t)
{
    return n && t == &b->styles && n->parent != NO_NODE && is(&t->n[n->parent], O("styles"));
}

int named_style_change(Book *b, const char *name, const char *parent, const char *spec)
{
    XmlTree *t = &b->styles, *where = NULL, parsed = {0};
    XmlNode *old = NULL, *container = NULL, *q, *par;
    Book view = {0};
    Buf def = {0}, out = {0}, prop = {0}, extra = {0}, dataxml = {0};
    Format f;
    size_t i, p;
    int ok = 0, found = 0, serial = 0, reset = spec && reset_example(spec);
    char prefix[40], data[64];
    if (!t->count || !t->raw[0]) {
        err("No editable styles.xml");
        return 0;
    }
    for (i = 0; i < t->count; i++)
        if (is(&t->n[i], O("styles")) && t->n[i].parent != NO_NODE && is(&t->n[t->n[i].parent],
                O("document-styles"))) {
            container = &t->n[i];
            break;
        }
    if (!container) {
        err("No common style container in styles.xml");
        return 0;
    }
    view.tree = *t;
    /* Borrow the raw tree for the lexical splice helpers only. */
    if (parent) {
        if (!*name || strlen(name) > 128 || !unique_style(b, name)) {
            err("Empty, too long or duplicate style name");
            return 0;
        }
        for (p = 0; name[p]; p++)
            if (!((name[p] >= 'a' && name[p] <= 'z') || (name[p] >= 'A' && name[p] <= 'Z') || name[p] == '_' || (p &&
                        name[p] >= '0' && name[p] <= '9') || (p && name[p] == '-'))) {
                err("Use letters, digits, underscores or hyphens in style names");
                return 0;
            }
        if (*parent) {
            par = lookup_cell_style(b, parent, &where);
            if (!named_node(b, par, where)) {
                err("Parent must be a named cell style");
                return 0;
            }
        }
        fmt(&def, "<s:style xmlns:s=\"%s\" s:name=\"%s\" s:family=\"table-cell\"", NS_STY, name);
        if (*parent) {
            str(&def, " s:parent-style-name=\"");
            escxml(&def, parent);
            str(&def, "\"");
        }
        str(&def, "/>");
        slice(&view, &out, 0, container->close_start < container->open_end ? container->start : container->close_start);
        if (container->close_start < container->open_end)
            opening(&view, container, &out, NULL, 1, NULL);
        str(&out, def.s);
        if (container->close_start < container->open_end)
            closing(&view, container, &out);
        slice(&view, &out, container->close_start < container->open_end ? container->end : container->close_start,
            t->len[0]);
    } else {
        old = lookup_cell_style(b, name, &where);
        if (!named_node(b, old, where)) {
            err("Not a named cell style");
            return 0;
        }
        if (!parse_format(spec, &f))
            return 0;
        do {
            sprintf(prefix, "osnamed%d", ++serial);
            sprintf(data, "Oddsheet_NamedData_%d", serial);
        } while (strstr(t->raw[0], prefix) || !unique_style(b, data));
        if (f.num && !reset) {
            number_style(&dataxml, f.num, data, f.dec);
            fmt(&extra, " xmlns:%s=\"%s\" %s:data-style-name=\"%s\"", prefix, NS_STY, prefix, data);
        }
        if (f.group && !reset)
            fmt(&prop, " xmlns:%s=\"%s\" %s:%s=\"%s\"", prefix, !strncmp(f.key, NS_STY "|",
                    strlen(NS_STY) + 1) ? NS_STY : NS_FO, prefix, f.local, f.val);
        replace_open(&view, old, &def, f.num ? S("data-style-name") : NULL, NULL, extra.s);
        p = old->open_end;
        for (i = old->first; i != NO_NODE; i = t->n[i].next) {
            q = &t->n[i];
            if (f.group && q->kind == XN_ELEMENT && !strncmp(q->name, NS_STY "|", strlen(NS_STY) + 1) &&
                !strcmp(q->name + strlen(NS_STY) + 1, f.group)) {
                slice(&view, &def, p, q->start);
                replace_open(&view, q, &def, f.key, !strcmp(f.key, F("font-family")) ? S("font-name") : NULL, prop.s);
                if (q->close_start >= q->open_end)
                    slice(&view, &def, q->open_end, q->close_start);
                closing(&view, q, &def);
                p = q->end;
                found = 1;
            }
        }
        if (old->close_start >= p)
            slice(&view, &def, p, old->close_start);
        if (f.group && !found && !reset)
            fmt(&def, "<%s:%s xmlns:%s=\"%s\" xmlns:f=\"%s\" f:%s=\"%s\"/>", prefix, f.group, prefix, NS_STY,
                !strncmp(f.key, NS_STY "|", strlen(NS_STY) + 1) ? NS_STY : NS_FO, f.local, f.val);
        closing(&view, old, &def);
        slice(&view, &out, 0, old->start);
        str(&out, def.s);
        slice(&view, &out, old->end, container->close_start);
        if (dataxml.s)
            str(&out, dataxml.s);
        slice(&view, &out, container->close_start, t->len[0]);
    }
    if (out.n <= MAX_XML && tree_parse(&parsed, 0, "styles.xml", out.s, out.n) && !parsed.limited) {
        tree_free(t);
        *t = parsed;
        memset(&parsed, 0, sizeof parsed);
        b->dirty = b->styles_dirty = 1;
        ok = 1;
    } else
        err("Named style edit could not be parsed; workbook unchanged");
    tree_free(&parsed);
    free(def.s);
    free(out.s);
    free(prop.s);
    free(extra.s);
    free(dataxml.s);
    return ok;
}

/* Named-style management. Only cell-style references in the two authoritative
 * ODF style/content parts are rewritten; deletion of referenced styles is refused. */
static int valid_style_name(const char *name)
{
    size_t p;
    if (!*name || strlen(name) > 128)
        return 0;
    for (p = 0; name[p]; p++)
        if (!((name[p] >= 'a' && name[p] <= 'z') || (name[p] >= 'A' && name[p] <= 'Z') || name[p] == '_' || (p &&
                    name[p] >= '0' && name[p] <= '9') || (p && name[p] == '-')))
            return 0;
    return 1;
}

static int style_reference(XmlNode *n, XmlAttr *a)
{
    if (!strcmp(a->name, T("default-cell-style-name")))
        return 1;
    if (!strcmp(a->name, T("style-name")))
        return is(n, T("table-cell")) || is(n, T("covered-table-cell"));
    if (!strcmp(a->name, S("parent-style-name")) || !strcmp(a->name, S("next-style-name"))) {
        const char *f = xml_attr(n, S("family"));
        return f && !strcmp(f, "table-cell");
    }
    if (!strcmp(a->name, S("apply-style-name")))
        return 1;
    return 0;
}

int named_style_manage(Book *b, const char *name, const char *arg, int mode)
{
    XmlTree *where = NULL, *t, *par_tree = NULL, parsed = {0};
    XmlNode *old, *par, *n;
    XmlAttr *attr;
    Book view = {0};
    Buf parts[2] = {{0}, {0}}, extra = {0};
    size_t i, j, p;
    int part, ok = 0, depth = 0;
    const char *parent;
    old = lookup_cell_style(b, name, &where);
    if (!named_node(b, old, where)) {
        err("Not a named cell style");
        return 0;
    }
    if (mode == 3) {
        /* Copy the definition, retaining properties, parent and data style. */
        char prefix[40];
        int serial = 0;
        if (!valid_style_name(arg) || !unique_style(b, arg)) {
            err("Invalid or duplicate new style name");
            goto done;
        }
        view.tree = b->styles;
        t = &view.tree;
        do { sprintf(prefix, "oscopy%d", ++serial); } while (strstr(t->raw[0], prefix));
        fmt(&extra, " xmlns:%s=\"%s\" %s:name=\"", prefix, NS_STY, prefix);
        escxml(&extra, arg);
        str(&extra, "\"");
        slice(&view, &parts[1], 0, old->end);
        replace_open(&view, old, &parts[1], S("name"), S("display-name"), extra.s);
        if (old->close_start >= old->open_end)
            slice(&view, &parts[1], old->open_end, old->close_start);
        closing(&view, old, &parts[1]);
        slice(&view, &parts[1], old->end, t->len[0]);
    } else if (mode == 0) {
        /* reparent */
        parent = arg;
        while (*parent) {
            if (!strcmp(parent, name) || ++depth > 30) {
                err("Style inheritance cycle or excessive depth");
                goto done;
            }
            par = lookup_cell_style(b, parent, &par_tree);
            if (!named_node(b, par, par_tree)) {
                err("Parent must be a named cell style");
                goto done;
            }
            parent = xml_attr(par, S("parent-style-name"));
            if (!parent)
                parent = "";
        }
        view.tree = b->styles;
        t = &view.tree;
        slice(&view, &parts[1], 0, old->start);
        if (*arg) {
            char prefix[40];
            int serial = 0;
            do {
                sprintf(prefix, "osparent%d", ++serial);
            } while (strstr(t->raw[0], prefix));
            fmt(&extra, " xmlns:%s=\"%s\" %s:parent-style-name=\"", prefix, NS_STY, prefix);
            escxml(&extra, arg);
            str(&extra, "\"");
        }
        replace_open(&view, old, &parts[1], S("parent-style-name"), NULL, extra.s);
        if (old->close_start >= old->open_end)
            slice(&view, &parts[1], old->open_end, old->close_start);
        closing(&view, old, &parts[1]);
        slice(&view, &parts[1], old->end, t->len[0]);
    } else {
        for (part = 0; part < 2; part++) {
            t = part ? &b->styles : &b->tree;
            for (i = 0; i < t->count; i++) {
                const char *other = xml_attr(&t->n[i], S("name"));
                if (&t->n[i] != old && other && !strcmp(other, name)) {
                    err("Style name is ambiguous across definitions");
                    goto done;
                }
            }
        }
        if (mode == 1 && (!valid_style_name(arg) || !unique_style(b, arg))) {
            err("Invalid or duplicate new style name");
            goto done;
        }
        for (part = 0; part < 2; part++) {
            t = part ? &b->styles : &b->tree;
            view.tree = *t;
            p = 0;
            for (i = 0; i < t->count; i++) {
                n = &t->n[i];
                if (n->kind != XN_ELEMENT)
                    continue;
                if (mode == 2 && n == old) {
                    slice(&view, &parts[part], p, n->start);
                    p = n->end;
                    continue;
                }
                if (n->start < p)
                    continue;
                for (j = 0; j < n->na; j++) {
                    attr = &n->a[j];
                    if (strcmp(attr->value, name))
                        continue;
                    if (!style_reference(n, attr) && !(n == old && (!strcmp(attr->name, S("name")) || !strcmp(attr->name,
                                    S("display-name"))))) {
                        /* Unknown style-bearing attributes may encode references. */
                        if (strstr(attr->name, "style-name") && !strcmp(attr->value, name)) {
                            err("Unrecognised style reference; operation refused");
                            goto done;
                        }
                        continue;
                    }
                    if (mode == 2) {
                        err("Style is in use; reassign its cells and children before deleting");
                        goto done;
                    }
                    if (attr->start < p) {
                        err("Unexpected XML attribute order");
                        goto done;
                    }
                    slice(&view, &parts[part], p, attr->start);
                    escxml(&parts[part], arg);
                    p = attr->end;
                }
            }
            slice(&view, &parts[part], p, t->len[0]);
        }
    }
    if (!parts[1].s || parts[1].n > MAX_XML || !tree_parse(&parsed, 0, "styles.xml", parts[1].s, parts[1].n) ||
        parsed.limited) {
        err("Style operation could not be parsed");
        goto done;
    }
    if (parts[0].s && (parts[0].n != b->tree.len[0] || memcmp(parts[0].s, b->tree.raw[0], parts[0].n))) {
        if (!book_parse(b, parts[0].s, parts[0].n))
            goto done;
    }
    tree_free(&b->styles);
    b->styles = parsed;
    memset(&parsed, 0, sizeof parsed);
    b->dirty = b->styles_dirty = 1;
    ok = 1;
done:
    tree_free(&parsed);
    free(parts[0].s);
    free(parts[1].s);
    free(extra.s);
    return ok;
}

#undef S
#undef F
#undef NF
int book_add_sheet(Book *b, const char *name)
{
    size_t i, p;
    Buf out = {0};
    int ok;
    if (!*name) {
        err("Empty sheet name");
        return 0;
    }
    for (i = 0; i < b->n; i++)
        if (!strcmp(name, b->s[i].name)) {
            err("Sheet name already exists");
            return 0;
        }
    p = b->tree.n[b->s[b->n - 1].node].end;
    str(&out, "<table:table xmlns:table=\"" NS_TABLE "\" table:name=\"");
    escxml(&out, name);
    str(&out, "\"><table:table-row><table:table-cell/></table:table-row></table:table>");
    ok = patch(b, p, p, &out);
    free(out.s);
    return ok;
}

/* Bounded UTF-8 CSV import. Parse once and splice a new worksheet in a
 * single transaction, rather than rebuilding the XML index per field. */
#define CSV_BYTES (4u*1024u*1024u)
#define CSV_CELLS 100000
#define CSV_FIELD 65536
static int text_valid(const char *s, size_t n)
{
    size_t i = 0, at;
    uint32_t ch;
    while (i < n) {
        at = i;
        ch = utfget(s, n, &i);
        if ((ch == 0xfffd && i - at == 1) || (ch < 32 && ch != '\t' && ch != '\n' && ch != '\r') || ch == 0xfffe ||
            ch == 0xffff)
            return 0;
    }
    return 1;
}

static int csv_number(const char *s)
{
    const char *p = s;
    char *end;
    int digits = 0, all = 0;
    double x;
    if (*p == '-' || *p == '+')
        p++;
    if (*p == '0' && isdigit((unsigned char) p[1]))
        return 0;
    while (isdigit((unsigned char)*p)) {
        p++;
        all++;
        digits++;
    }
    if (*p == '.') {
        p++;
        while (isdigit((unsigned char)*p)) {
            p++;
            all++;
            digits++;
        }
    }
    if (!all || digits > 15)
        return 0;
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-')
            p++;
        if (!isdigit((unsigned char)*p))
            return 0;
        while (isdigit((unsigned char)*p))
            p++;
    }
    if (*p)
        return 0;
    errno = 0;
    x = strtod(s, &end);
    return !errno && !*end && x <= DBL_MAX && x >= -DBL_MAX;
}

static int csv_cell(Buf *out, Buf *field, int quoted)
{
    const char *v = field->s ? field->s : "";
    int num;
    if (!field->n) {
        str(out, "<table:table-cell/>");
        return 1;
    }
    if (!text_valid(v, field->n))
        return 0;
    num = !quoted && csv_number(v);
    fmt(out, "<table:table-cell office:value-type=\"%s\" office:%s=\"", num ? "float" : "string",
        num ? "value" : "string-value");
    escxml(out, v);
    str(out, "\"><ostext:p>");
    cell_text_xml(out, v);
    str(out, "</ostext:p></table:table-cell>");
    return 1;
}

int book_import_csv(Book *b, const char *path, const char *delimiter, const char *name)
{
    FILE *f = NULL;
    int fd = -1, ch, sep, state = 0, quoted = 0, rows = 0, cols = 0, cells = 0, openrow = 0, ok = 0;
    size_t i, readn = 0;
    struct stat st;
    Buf input = {0}, field = {0}, out = {0};
    char raw[4096], byte;
    if (!strcmp(delimiter, "comma") || !strcmp(delimiter, ","))
        sep = ',';
    else if (!strcmp(delimiter, "semicolon") || !strcmp(delimiter, ";"))
        sep = ';';
    else if (!strcmp(delimiter, "tab") || !strcmp(delimiter, "\t"))
        sep = '\t';
    else {
        err("Delimiter: comma, semicolon or tab");
        return 0;
    }
    if (!*name || strlen(name) > 255 || !text_valid(name, strlen(name))) {
        err("Invalid worksheet name");
        return 0;
    }
    for (i = 0; i < b->n; i++)
        if (!strcmp(name, b->s[i].name)) {
            err("Worksheet name already exists");
            return 0;
        }
    fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > CSV_BYTES) {
        err("CSV must be a regular file no larger than 4 MiB");
        goto done;
    }
    f = fdopen(fd, "rb");
    if (!f) {
        err("Cannot read CSV");
        goto done;
    }
    fd = -1;
    while ((readn = fread(raw, 1, sizeof raw, f)) > 0) {
        if (input.n + readn > CSV_BYTES) {
            err("CSV exceeds 4 MiB");
            goto done;
        }
        add(&input, raw, readn);
    }
    if (ferror(f)) {
        err("CSV read failed");
        goto done;
    }
    i = 0;
    if (input.n >= 3 && !memcmp(input.s, "\357\273\277", 3))
        i = 3;
    fmt(&out, "<table:table xmlns:table=\"%s\" xmlns:office=\"%s\" xmlns:ostext=\"%s\" table:name=\"", NS_TABLE, NS_OFF,
        NS_TXT);
    escxml(&out, name);
    str(&out, "\">");
    /* state: 0 unquoted; 1 inside quotes; 2 closing quote seen. */
    while (i < input.n || openrow) {
        if (!openrow) {
            str(&out, "<table:table-row>");
            openrow = 1;
            cols = 0;
        }
        ch = i < input.n ? (unsigned char) input.s[i++] : EOF;
        if (state == 1) {
            if (ch == EOF) {
                err("Unclosed CSV quote at record %d", rows + 1);
                goto done;
            }
            if (ch == '"') {
                if (i < input.n && input.s[i] == '"')
                    i++;
                else {
                    state = 2;
                    continue;
                }
            } else if (ch == '\r') {
                if (i < input.n && input.s[i] == '\n')
                    i++;
                ch = '\n';
            }
            byte = (char) ch;
            add(&field, &byte, 1);
        } else if (ch == sep || ch == '\r' || ch == '\n' || ch == EOF) {
            if (++cols > COLMAX || ++cells > CSV_CELLS || !csv_cell(&out, &field, quoted) ||
                out.n > MAX_XML - b->tree.len[0]) {
                err("CSV too large or invalid UTF-8 at record %d field %d", rows + 1, cols);
                goto done;
            }
            field.n = 0;
            if (field.s)
                field.s[0] = 0;
            state = quoted = 0;
            if (ch != sep) {
                if (ch == '\r' && i < input.n && input.s[i] == '\n')
                    i++;
                str(&out, "</table:table-row>");
                openrow = 0;
                if (++rows > ROWMAX) {
                    err("Too many CSV rows");
                    goto done;
                }
            }
        } else if (state == 2) {
            err("Unexpected character after CSV quote at record %d", rows + 1);
            goto done;
        } else if (ch == '"') {
            if (field.n) {
                err("Unexpected CSV quote at record %d", rows + 1);
                goto done;
            }
            state = quoted = 1;
        } else {
            byte = (char) ch;
            add(&field, &byte, 1);
        }
        if (field.n > CSV_FIELD) {
            err("CSV field exceeds 64 KiB");
            goto done;
        }
    }
    if (!rows)
        str(&out, "<table:table-row><table:table-cell/></table:table-row>");
    str(&out, "</table:table>");
    i = b->tree.n[b->s[b->n - 1].node].end;
    ok = patch(b, i, i, &out);
    if (ok)
        err("Imported %d CSV record%s (%d cells)", rows, rows == 1 ? "" : "s", cells);
done:
    if (f)
        fclose(f);
    if (fd >= 0)
        close(fd);
    free(input.s);
    free(field.s);
    free(out.s);
    return ok;
}

/* Determine extent from actual values rather than formatting or blank runs. */
int book_used_range(Book *b, int sh, int *r1, int *c1)
{
    Sheet *s;
    size_t i, j;
    int found = 0;
    *r1 = *c1 = 0;
    if (sh < 0 || (size_t) sh >= b->n)
        return 0;
    s = &b->s[sh];
    for (i = 0; i < s->n; i++)
        for (j = 0; j < s->rows[i].n; j++) {
            Row *r = &s->rows[i];
            Cell *c = &r->cells[j];
            if (*c->text || cell_attr(b, c, O("value-type")) || cell_attr(b, c, T("formula"))) {
                if (r->row + r->count - 1 > *r1)
                    *r1 = r->row + r->count - 1;
                if (c->col + c->count - 1 > *c1)
                    *c1 = c->col + c->count - 1;
                found = 1;
            }
        }
    return found;
}

static void csv_quote(Buf *out, const char *p)
{
    str(out, "\"");
    while (*p) {
        if (*p == '"')
            str(out, "\"");
        add(out, p++, 1);
    }
    str(out, "\"");
}

int book_export_csv(Book *b, int sh, const char *path, const char *delimiter, const char *area)
{
    int sep, r0 = 0, c0 = 0, r1 = 0, c1 = 0, r, c, fd = -1, ok = 0;
    char ch, num[64];
    const char *type, *value, *result;
    double number;
    Buf out = {0}, tmp = {0};
    if (sh < 0 || (size_t) sh >= b->n)
        return 0;
    if (!strcmp(delimiter, "comma") || !strcmp(delimiter, ","))
        sep = ',';
    else if (!strcmp(delimiter, "semicolon") || !strcmp(delimiter, ";"))
        sep = ';';
    else if (!strcmp(delimiter, "tab") || !strcmp(delimiter, "\t"))
        sep = '\t';
    else {
        err("Delimiter: comma, semicolon or tab");
        return 0;
    }
    if (!strcmp(area, "auto"))
        book_used_range(b, sh, &r1, &c1);
    else if (!local_range(area, &r0, &c0, &r1, &c1)) {
        err("Invalid CSV export range");
        return 0;
    }
    if ((double)(r1 - r0 + 1)*(c1 - c0 + 1) > CSV_CELLS) {
        err("CSV export limited to 100000 cells");
        return 0;
    }
    for (r = r0; r <= r1; r++) {
        for (c = c0; c <= c1; c++) {
            Cell *cell = book_cell(b, sh, r, c, NULL);
            if (c > c0) {
                ch = (char) sep;
                add(&out, &ch, 1);
            }
            if (!cell || cell_covered(b, cell))
                continue;
            type = cell_attr(b, cell, O("value-type"));
            value = NULL;
            if (cell_attr(b, cell, T("formula"))) {
                if (formula_result(b, sh, r, c, &number, &result, 0) != E_OK) {
                    err("CSV export refused unevaluable formula at row %d column %d", r + 1, c + 1);
                    goto done;
                }
                if (result)
                    csv_quote(&out, result);
                else {
                    sprintf(num, "%.15g", number);
                    str(&out, num);
                }
            } else if (type && (!strcmp(type, "float") || !strcmp(type, "currency") || !strcmp(type,
                        "percentage"))) {
                if (formula_result(b, sh, r, c, &number, &result, 0) != E_OK) {
                    err("Invalid numeric value in CSV range");
                    goto done;
                }
                sprintf(num, "%.15g", number);
                str(&out, num);
            } else {
                if (type && !strcmp(type, "date"))
                    value = cell_attr(b, cell, O("date-value"));
                else if (type && !strcmp(type, "boolean"))
                    value = cell_attr(b, cell, O("boolean-value"));
                else if (type && !strcmp(type, "time"))
                    value = cell_attr(b, cell, O("time-value"));
                if (!value)
                    value = cell->text;
                if (*value || type)
                    csv_quote(&out, value);
            }
            if (out.n > CSV_BYTES) {
                err("CSV exceeds 4 MiB export limit");
                goto done;
            }
        }
        str(&out, "\r\n");
        if (out.n > CSV_BYTES) {
            err("CSV exceeds 4 MiB export limit");
            goto done;
        }
    }
    fmt(&tmp, "%s.oddsheet-XXXXXX", path);
    fd = mkstemp(tmp.s);
    if (fd < 0) {
        err("Cannot create CSV output: %s", strerror(errno));
        goto done;
    }
    {
        size_t n = 0;
        ssize_t w;
        while (n < out.n) {
            w = write(fd, out.s + n, out.n - n);
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0) {
                err("CSV write failed");
                goto done;
            }
            n += (size_t) w;
        }
    }
    if (fsync(fd) < 0) {
        err("CSV write failed");
        goto done;
    }
    if (close(fd) < 0) {
        fd = -1;
        err("CSV close failed");
        goto done;
    }
    fd = -1;
    if (link(tmp.s, path) < 0) {
        err("Cannot create CSV destination: %s", strerror(errno));
        goto done;
    }
    ok = 1;
    err("Exported %d CSV records", r1 - r0 + 1);
done:
    if (fd >= 0)
        close(fd);
    if (tmp.s)
        unlink(tmp.s);
    free(tmp.s);
    free(out.s);
    return ok;
}

/* Rich text: edit one flat text run at a time without flattening unrelated
 * spans or paragraphs. Ordinary cell replacement remains protected. */
static int rich_leaf(XmlNode *n)
{
    if (n->truncated)
        return 0;
    return n->kind == XN_TEXT || is(n, X("s")) || is(n, X("tab")) || is(n, X("line-break"));
}

static Cell *rich_cell(Book *b, int sh, int row, int col)
{
    Row *r;
    Cell *c = book_cell(b, sh, row, col, &r);
    XmlNode *n;
    const char *v;
    size_t i, j, k;
    if (!c || r->count != 1 || c->count != 1 || protected_node(&b->tree.n[b->s[sh].node]))
        return NULL;
    n = &b->tree.n[c->node];
    v = xml_attr(n, O("value-type"));
    if (!is(n, T("table-cell")) || (v && strcmp(v, "string")) || xml_attr(n, T("formula")) || protected_node(n) ||
        xml_attr(n, T("number-columns-spanned")) || xml_attr(n, T("number-rows-spanned")) || xml_attr(n,
            T("number-matrix-columns-spanned")) || xml_attr(n, T("number-matrix-rows-spanned")))
        return NULL;
    for (i = n->first; i != NO_NODE; i = b->tree.n[i].next) {
        XmlNode *p = &b->tree.n[i];
        if (!is(p, X("p")))
            return NULL;
        for (j = p->first; j != NO_NODE; j = b->tree.n[j].next) {
            XmlNode *q = &b->tree.n[j];
            if (rich_leaf(q))
                continue;
            if (!is(q, X("span")) || q->truncated)
                return NULL;
            for (k = q->first; k != NO_NODE; k = b->tree.n[k].next)
                if (!rich_leaf(&b->tree.n[k]))
                    return NULL;
        }
    }
    return c;
}

int book_rich_run(Book *b, int sh, int row, int col, int run, Buf *text, Buf *style)
{
    Cell *c = rich_cell(b, sh, row, col);
    size_t i, j;
    int n = 0;
    const char *v;
    if (!c) {
        err("Rich editor supports flat text paragraphs and spans only");
        return 0;
    }
    for (i = b->tree.n[c->node].first; i != NO_NODE; i = b->tree.n[i].next)
        for (j = b->tree.n[i].first; j != NO_NODE; j = b->tree.n[j].next) {
            if (++n == run) {
                if (text)
                    text_walk(&b->tree, j, text);
                v = xml_attr(&b->tree.n[j], X("style-name"));
                if (style && v)
                    str(style, v);
            }
        }
    return n;
}

int book_rich_set(Book *b, int sh, int row, int col, int run, const char *value)
{
    Cell *c = rich_cell(b, sh, row, col);
    XmlNode *n, *pick = NULL;
    size_t i, j;
    int index = 0, paragraph = 0, ok = 0;
    Buf text = {0}, out = {0};
    if (!c || run < 1 || strlen(value) > CSV_FIELD || !text_valid(value, strlen(value))) {
        err("Unsupported rich cell or invalid run text");
        return 0;
    }
    n = &b->tree.n[c->node];
    for (i = n->first; i != NO_NODE; i = b->tree.n[i].next) {
        if (paragraph++)
            str(&text, "\n");
        for (j = b->tree.n[i].first; j != NO_NODE; j = b->tree.n[j].next) {
            if (++index == run) {
                pick = &b->tree.n[j];
                str(&text, value);
            } else
                text_walk(&b->tree, j, &text);
        }
    }
    if (!pick) {
        err("Text run out of range");
        goto done;
    }
    cell_open(b, c, &out);
    str(&out, " osoffice:value-type=\"string\" osoffice:string-value=\"");
    escxml(&out, text.s ? text.s : "");
    str(&out, "\">");
    slice(b, &out, n->open_end, pick->start);
    if (is(pick, X("span")))
        opening(b, pick, &out, NULL, 1, NULL);
    cell_text_xml(&out, value);
    if (is(pick, X("span")))
        closing(b, pick, &out);
    slice(b, &out, pick->end, n->close_start);
    cell_close(b, c, &out);
    ok = patch(b, n->start, n->end, &out);
done:
    free(text.s);
    free(out.s);
    return ok;
}

/* Format a selection across flat paragraphs/runs without flattening
 * other inline styles. New automatic text definitions inherit named styles
 * or clone local automatic definitions, just like cell-level formatting. */
static int rich_definition(Book *b, const char *base, const char *kind, char *name, int *serial, Buf *defs)
{
    XmlTree *t = NULL;
    XmlNode *old = NULL, *q;
    Buf def = {0}, attr = {0}, extra = {0};
    size_t i, p;
    int found = 0, ok = 0;
    const char *key, *local, *uri, *value;
    char prefix[40], proprefix[40];
    if (!strcmp(kind, "bold") || !strcmp(kind, "normal")) {
        key = NS_FO "|font-weight";
        local = "font-weight";
        uri = NS_FO;
        value = !strcmp(kind, "bold") ? "bold" : "normal";
    } else if (!strcmp(kind, "italic") || !strcmp(kind, "roman")) {
        key = NS_FO "|font-style";
        local = "font-style";
        uri = NS_FO;
        value = !strcmp(kind, "italic") ? "italic" : "normal";
    } else if (!strcmp(kind, "underline") || !strcmp(kind, "no-underline")) {
        key = NS_STY "|text-underline-style";
        local = "text-underline-style";
        uri = NS_STY;
        value = !strcmp(kind, "underline") ? "solid" : "none";
    } else {
        Format f;
        if (!parse_format(kind, &f) || !f.group || strcmp(f.group, "text-properties")) {
            err("Select a text formatting property");
            return 0;
        }
        key = f.key;
        local = f.local;
        uri = !strncmp(key, NS_STY "|", strlen(NS_STY)+1) ? NS_STY : NS_FO;
        value = f.val;
    }
    do {
        sprintf(name, "Oddsheet_Rich_%d", ++*serial);
        sprintf(prefix, "osrichstyle%d", *serial);
        sprintf(proprefix, "osrichprop%d", *serial);
    } while (!unique_style(b, name) || strstr(RAW(b), prefix) || strstr(RAW(b), proprefix));
    if (base && *base) {
        old = lookup_text_style(b, base, &t);
        if (!old || old->parent == NO_NODE) {
            err("Unresolved inline style");
            goto done;
        }
    }
    fmt(&attr, " xmlns:%s=\"%s\" %s:%s=\"%s\"", proprefix, uri, proprefix, local, value);
    if (old && t == &b->tree && is(&t->n[old->parent], O("automatic-styles"))) {
        if (!clone_safe(t, old)) {
            err("Identified inline style cannot be cloned");
            goto done;
        }
        fmt(&extra, " xmlns:%s=\"%s\" %s:name=\"%s\"", prefix, NS_STY, prefix, name);
        replace_open(b, old, &def, NS_STY "|name", NULL, extra.s);
        p = old->open_end;
        for (i = old->first; i != NO_NODE; i = t->n[i].next) {
            q = &t->n[i];
            if (!is(q, NS_STY "|text-properties"))
                continue;
            slice(b, &def, p, q->start);
            replace_open(b, q, &def, key, !strcmp(key, NS_FO "|font-family") ? NS_STY "|font-name" : NULL, attr.s);
            if (q->close_start >= q->open_end)
                slice(b, &def, q->open_end, q->close_start);
            closing(b, q, &def);
            p = q->end;
            found = 1;
        }
        if (old->close_start >= p)
            slice(b, &def, p, old->close_start);
        if (!found)
            fmt(&def, "<%s:text-properties%s/>", prefix, attr.s);
        closing(b, old, &def);
    } else {
        if (old && !is(&t->n[old->parent], O("styles"))) {
            err("Nonlocal automatic inline style protected");
            goto done;
        }
        fmt(&def, "<style:style xmlns:style=\"%s\" style:name=\"%s\" style:family=\"text\"", NS_STY, name);
        if (base && *base) {
            str(&def, " style:parent-style-name=\"");
            escxml(&def, base);
            str(&def, "\"");
        }
        fmt(&def, "><style:text-properties%s/></style:style>", attr.s);
    }
    str(defs, def.s);
    ok = 1;
done:
    free(def.s);
    free(attr.s);
    free(extra.s);
    return ok;
}

static void rich_piece(Book *b, XmlNode *q, Buf *out, const char *text, size_t n, const char *style)
{
    char *part;
    if (!n)
        return;
    if (style) {
        str(out, "<ostext:span ostext:style-name=\"");
        escxml(out, style);
        str(out, "\">");
    } else if (is(q, X("span")))
        opening(b, q, out, NULL, 1, NULL);
    part = xn(text, n);
    cell_text_xml(out, part);
    free(part);
    if (style)
        str(out, "</ostext:span>");
    else if (is(q, X("span")))
        closing(b, q, out);
}

int book_rich_format(Book *b, int sh, int row, int col, int start, int count, const char *kind)
{
    Cell *c = rich_cell(b, sh, row, col);
    XmlNode *n, *para, *q;
    size_t i, j, k, p, off = 0, first = 0, last = 0, len, a, z, origlen = b->tree.len[0];
    int serial = 0, dirty = b->dirty, ok = 0, found = 0, paragraph = 0;
    char name[64], *original = NULL;
    const char *base;
    Buf out = {0}, def = {0}, run = {0};
    if (!c || start < 1 || count < 1 || count > CSV_FIELD || !clone_safe(&b->tree, &b->tree.n[c->node])) {
        err("Select characters in a flat text cell");
        return 0;
    }
    len = strlen(c->text);
    for (k = 1; k < (size_t) start && first < len; k++)
        utfget(c->text, len, &first);
    if (k != (size_t) start || first == len) {
        err("Text span starts beyond cell");
        return 0;
    }
    last = first;
    for (k = 0; k < (size_t) count && last < len; k++)
        utfget(c->text, len, &last);
    if (k != (size_t) count) {
        err("Text span ends beyond cell");
        return 0;
    }
    n = &b->tree.n[c->node];
    cell_open(b, c, &out);
    str(&out, " osoffice:value-type=\"string\" osoffice:string-value=\"");
    escxml(&out, c->text);
    str(&out, "\">");
    p = n->open_end;
    for (i = n->first; i != NO_NODE; i = b->tree.n[i].next) {
        para = &b->tree.n[i];
        if (paragraph++)
            off++;
        slice(b, &out, p, para->open_end);
        p = para->open_end;
        for (j = para->first; j != NO_NODE; j = b->tree.n[j].next) {
            q = &b->tree.n[j];
            run.n = 0;
            if (run.s)
                run.s[0] = 0;
            text_walk(&b->tree, j, &run);
            if (run.n && off < last && off + run.n > first) {
                if (is(q, X("span")))
                    for (k = 0; k < q->na; k++)
                        if (strcmp(q->a[k].name, X("style-name"))) {
                            err("Inline span has additional attributes");
                            goto done;
                        }
                if (++found > 256) {
                    err("Selection crosses more than 256 text runs");
                    goto done;
                }
                a = first > off ? first - off : 0;
                z = last < off + run.n ? last - off : run.n;
                base = xml_attr(q, X("style-name"));
                if (!rich_definition(b, base, kind, name, &serial, &def))
                    goto done;
                slice(b, &out, p, q->start);
                rich_piece(b, q, &out, run.s, a, NULL);
                rich_piece(b, q, &out, run.s + a, z - a, name);
                rich_piece(b, q, &out, run.s + z, run.n - z, NULL);
                p = q->end;
            }
            off += run.n;
        }
        slice(b, &out, p, para->end);
        p = para->end;
    }
    if (!found || off != len) {
        err("Could not map selection to flat text runs");
        goto done;
    }
    slice(b, &out, p, n->close_start);
    cell_close(b, c, &out);
    original = xn(RAW(b), origlen);
    if (patch(b, n->start, n->end, &out) && add_style(b, &def))
        ok = 1;
    if (!ok) {
        book_parse(b, original, origlen);
        b->dirty = dirty;
    }
done:
    free(original);
    free(out.s);
    free(def.s);
    free(run.s);
    return ok;
}

#define NATIVE_FILTER_PREFIX "Oddsheet_Filter_"
#define NATIVE_ROWS 100000
/* Accept flat Boolean groups only; preserve other shapes untouched. */
static int native_keys(XmlTree *t, XmlNode *f, NativeKey *keys, int *any)
{
    XmlNode *c, *group;
    size_t j;
    int count = 0;
    const char *v;
    char *end;
    long field;
    if (!f || f->na || f->first == NO_NODE || f->first != f->last)
        return 0;
    group = &t->n[f->first];
    *any = is(group, T("filter-or"));
    if (*any || is(group, T("filter-and"))) {
        if (group->na) return 0;
        j = group->first;
    } else j = f->first;
    for (; j != NO_NODE; j = c->next) {
        c = &t->n[j];
        if (count == NATIVE_KEYS || !is(c, T("filter-condition")) || c->first != NO_NODE || c->na != 5)
            return 0;
        v = xml_attr(c, T("field-number"));
        if (!v || !*v) return 0;
        field = strtol(v, &end, 10);
        if (*end || field < 0 || field >= INT_MAX) return 0;
        keys[count].field = (int)field + 1;
        keys[count].op = xml_attr(c, T("operator"));
        keys[count].type = xml_attr(c, T("data-type"));
        keys[count].value = xml_attr(c, T("value"));
        v = xml_attr(c, T("case-sensitive"));
        if (!keys[count].op || !keys[count].type || !keys[count].value || !v || strcmp(v, "true")) return 0;
        count++;
    }
    return count;
}

/* Only manipulate simple range definitions and our supported filter shape. */
static int native_simple(XmlTree *t, XmlNode *n)
{
    size_t i;
    XmlNode *f;
    NativeKey keys[NATIVE_KEYS];
    int any;
    for (i = 0; i < n->na; i++) {
        const char *k = n->a[i].name;
        if (strcmp(k, T("name")) && strcmp(k, T("target-range-address")) &&
            strcmp(k, T("contains-header")) && strcmp(k, T("display-filter-buttons")) &&
            strncmp(k, "xmlns", 5))
            return 0;
    }
    if (n->first == NO_NODE)
        return 1;
    f = page_child(t, n, T("filter"));
    return f && n->first == n->last && native_keys(t, f, keys, &any);

}

static XmlNode *native_owned(Book *b, int sh, int *r0, int *c0, int *r1, int *c1, int *foreign)
{
    size_t i;
    const char *name, *address;
    XmlNode *found = NULL;
    int a, c, z, d, k;
    *foreign = 0;
    for (i = 0; i < b->tree.count; i++)
        if (is(&b->tree.n[i], T("database-range"))) {
            XmlNode *n = &b->tree.n[i];
            name = xml_attr(n, T("name"));
            address = xml_attr(n, T("target-range-address"));
            if (address && sheet_native_range(address, b->s[sh].name, &a, &c, &z, &d)) {
                if (native_simple(&b->tree, n) && n->first == NO_NODE)
                    continue;
                if (!found && name && native_simple(&b->tree, n) &&
                    page_child(&b->tree, n, T("filter"))) {
                    found = n;
                    *r0 = a;
                    *c0 = c;
                    *r1 = z;
                    *c1 = d;
                } else
                    *foreign = 1;
            } else {
                /* Only ignore a range if known to refer to another sheet. */
                for (k = 0; (size_t) k < b->n; k++)
                    if (k != sh && address && sheet_native_range(address, b->s[k].name, &a, &c, &z, &d))
                        break;
                if ((size_t) k == b->n)
                    *foreign = 1;
            }
        }
    return found;
}

/* Explicit literal lists use the standard ODF validation condition grammar.
 * Limit this initial implementation to modest ranges; each reference edit
 * reparses the document. Roll back the entire operation on failure. */
int book_validation_list(Book *b, int sh, const char *area, int count, const char **values)
{
    int r0, c0, r1, c1, r, c, i, serial = 0, ok = 0, dirty = b->dirty;
    size_t len = b->tree.len[0], a, z;
    char name[64], *backup;
    const char *p;
    XmlNode *spread, *defs;
    Buf condition = {0}, def = {0}, out = {0};
    if (!local_range(area, &r0, &c0, &r1, &c1) || count < 1 || count > 128 ||
        (double)(r1-r0+1)*(c1-c0+1) > 1024 || protected_node(&b->tree.n[b->s[sh].node])) {
        err("Invalid validation range or list (maximum 1024 cells, 128 values)");
        return 0;
    }
    for (r = r0; r <= r1; r++)
        for (c = c0; c <= c1; c++)
            if (cell_attr(b, book_cell(b, sh, r, c, NULL), T("content-validation-name"))) {
                err("Existing validation: refusing to overwrite");
                return 0;
            }
    str(&condition, "of:cell-content-is-in-list(");
    for (i = 0; i < count; i++) {
        if (!*values[i] || !text_valid(values[i], strlen(values[i]))) goto done;
        if (i) str(&condition, ";");
        str(&condition, "\"");
        for (p = values[i]; *p; p++) {
            if (*p == '"') str(&condition, "\"");
            add(&condition, p, 1);
        }
        str(&condition, "\"");
    }
    str(&condition, ")");
    do { sprintf(name, "OddsheetValidation%d", ++serial); } while (strstr(RAW(b), name));
    fmt(&def, "<table:content-validation xmlns:table=\"%s\" xmlns:of=\"%s\" table:name=\"%s\" table:condition=\"", NS_TABLE, OFNS, name);
    escxml(&def, condition.s);
    str(&def, "\" table:base-cell-address=\"");
    sheet_endpoint(&def, b->s[sh].name, r0, c0);
    str(&def, "\" table:allow-empty-cell=\"true\" table:display-list=\"unsorted\"><table:error-message table:display=\"true\" table:message-type=\"stop\"/></table:content-validation>");
    backup = xn(RAW(b), len);
    spread = &b->tree.n[b->tree.n[b->s[sh].node].parent];
    defs = page_child(&b->tree, spread, T("content-validations"));
    if (defs && defs->close_start >= defs->open_end) {
        a = z = defs->close_start;
        str(&out, def.s);
    } else if (defs) {
        a = defs->start; z = defs->end;
        opening(b, defs, &out, NULL, 1, NULL);
        str(&out, def.s); closing(b, defs, &out);
    } else {
        a = z = b->tree.n[b->s[0].node].start;
        fmt(&out, "<table:content-validations xmlns:table=\"%s\">%s</table:content-validations>", NS_TABLE, def.s);
    }
    if (patch(b, a, z, &out)) {
        ok = 1;
        for (r = r0; r <= r1 && ok; r++)
            for (c = c0; c <= c1 && ok; c++)
                ok = cell_reference(b, sh, r, c, name, T("content-validation-name"));
    }
    if (!ok) { book_parse(b, backup, len); b->dirty = dirty; }
    free(backup);
done:
    free(condition.s); free(def.s); free(out.s);
    return ok;
}

/* Explicit database ranges are native ODF metadata, not formula names.
 * Never overwrite an existing definition (including foreign metadata). */
int book_database_define(Book *b, int sh, const char *name, const char *area, int header)
{
    int r0, c0, r1, c1, ok;
    size_t i;
    XmlNode *spread, *db, *named;
    Buf range = {0};
    PagePatch change = {0};
    if (!*name || !text_valid(name, strlen(name)) ||
        !strncmp(name, NATIVE_FILTER_PREFIX, strlen(NATIVE_FILTER_PREFIX)) ||
        !local_range(area, &r0, &c0, &r1, &c1) ||
        protected_node(&b->tree.n[b->s[sh].node])) {
        err("Invalid database name or range, or protected sheet");
        return 0;
    }
    for (i = 0; i < b->tree.count; i++) {
        const char *nm = xml_attr(&b->tree.n[i], T("name"));
        if (nm && !strcmp(nm, name) && is(&b->tree.n[i], T("database-range"))) {
            err("Database range already exists");
            return 0;
        }
    }
    spread = &b->tree.n[b->tree.n[b->s[sh].node].parent];
    db = page_child(&b->tree, spread, T("database-ranges"));
    fmt(&range, "<table:database-range xmlns:table=\"%s\" table:name=\"", NS_TABLE);
    escxml(&range, name);
    str(&range, "\" table:target-range-address=\"");
    sheet_endpoint(&range, b->s[sh].name, r0, c0);
    str(&range, ":");
    sheet_endpoint(&range, b->s[sh].name, r1, c1);
    fmt(&range, "\" table:contains-header=\"%s\"/>", header ? "true" : "false");
    if (db) {
        if (db->close_start < db->open_end) {
            change.a = db->start;
            change.z = db->end;
            opening(b, db, &change.xml, NULL, 1, NULL);
            str(&change.xml, range.s);
            closing(b, db, &change.xml);
        } else {
            change.a = change.z = db->close_start;
            str(&change.xml, range.s);
        }
    } else {
        named = page_child(&b->tree, spread, T("named-expressions"));
        change.a = change.z = named ? named->end : b->tree.n[b->s[b->n - 1].node].end;
        fmt(&change.xml, "<table:database-ranges xmlns:table=\"%s\">%s</table:database-ranges>", NS_TABLE, range.s);
    }
    ok = patch(b, change.a, change.z, &change.xml);
    free(range.s);
    free(change.xml.s);
    if (ok) err("Database range defined");
    return ok;
}

int book_database_get(Book *b, int sh, const char *name, int *r0, int *c0, int *r1, int *c1)
{
    size_t i;
    for (i = 0; i < b->tree.count; i++) {
        XmlNode *n = &b->tree.n[i];
        const char *nm = xml_attr(n, T("name"));
        const char *addr = xml_attr(n, T("target-range-address"));
        if (is(n, T("database-range")) && nm && addr && !strcmp(nm, name))
            return sheet_native_range(addr, b->s[sh].name, r0, c0, r1, c1);
    }
    return 0;
}

int book_native_status(Book *b, int sh)
{
    size_t i;
    const char *v;
    Sheet *s = &b->s[sh];
    int a, c, z, d, foreign;
    for (i = 0; i < s->n; i++) {
        v = xml_attr(&b->tree.n[s->rows[i].node], T("visibility"));
        if (v && !strcmp(v, "filter"))
            return 1;
    }
    return native_owned(b, sh, &a, &c, &z, &d, &foreign) != NULL;
}

/* Recreate only runs with changed visibility. Preserve all other row
 * attributes and payload; repeated complex/formula rows cannot be split. */
static int native_rows(Book *b, int sh, int r0, int r1, const unsigned char *mask, int clear, Buf *out,
    size_t *cursor)
{
    Sheet *s = &b->s[sh];
    size_t i, j;
    XmlNode *rn;
    const char *v;
    int lo, hi, a, z, k, wanted, old, changed, prefixn = 0;
    char prefix[40], extra[160];
    const char *skip[] = {T("visibility"), T("number-rows-repeated"), NULL};
    do {
        sprintf(prefix, "osfilter%d", ++prefixn);
    } while (strstr(RAW(b), prefix));
    for (i = 0; i < s->n; i++) {
        Row *r = &s->rows[i];
        lo = r->row;
        hi = lo + r->count;
        if (hi <= r0 || lo > r1)
            continue;
        rn = &b->tree.n[r->node];
        v = xml_attr(rn, T("visibility"));
        old = v && !strcmp(v, "filter");
        if (!clear && v && strcmp(v, "visible")) {
            err("Existing hidden rows: native filter refused");
            return 0;
        }
        if (clear && !old)
            continue;
        a = lo > r0 ? lo : r0;
        z = hi < r1 + 1 ? hi : r1 + 1;
        changed = 0;
        for (k = a; k < z; k++)
            if ((clear ? 0 : mask[k - r0]) != old) {
                changed = 1;
                break;
            }
        if (!changed)
            continue;
        if (r->count > 1) {
            for (j = 0; j < r->n; j++)
                if (cell_attr(b, &r->cells[j], T("formula")) || !cell_simple(b, &r->cells[j])) {
                    err("Cannot split repeated complex or formula rows");
                    return 0;
                }
            if (!clone_safe(&b->tree, rn)) {
                err("Cannot split identified row");
                return 0;
            }
        }
        slice(b, out, *cursor, rn->start);
        *cursor = rn->end;
        clone_run(b, rn, out, T("number-rows-repeated"), a - lo);
        while (a < z) {
            int e = a + 1;
            wanted = clear ? 0 : mask[a - r0];
            while (e < z && (clear ? 0 : mask[e - r0]) == wanted)
                e++;
            if (wanted == old)
                clone_run(b, rn, out, T("number-rows-repeated"), e - a);
            else {
                Buf attrs = {0};
                snprintf(extra, sizeof extra, " xmlns:%s=\"%s\"", prefix, NS_TABLE);
                str(&attrs, extra);
                if (wanted)
                    fmt(&attrs, " %s:visibility=\"filter\"", prefix);
                if (e - a > 1)
                    fmt(&attrs, " %s:number-rows-repeated=\"%d\"", prefix, e - a);
                page_open(b, rn, out, skip, attrs.s);
                if (rn->close_start >= rn->open_end)
                    slice(b, out, rn->open_end, rn->close_start);
                closing(b, rn, out);
                free(attrs.s);
            }
            a = e;
        }
        clone_run(b, rn, out, T("number-rows-repeated"), hi - z);
        if (out->n > MAX_XML) {
            err("Native filter XML too large");
            return 0;
        }
    }
    return 1;
}

int book_native_multi(Book *b, int sh, const char *area, const NativeKey *keys, int count, int any, int header)
{
    int r0, c0, r1, c1, a, c, z, d, foreign, r, cmp, number, shown = 0, k;
    size_t pos = 0, i;
    double wanted[NATIVE_KEYS], x;
    char *end;
    const char *result;
    unsigned char *mask = NULL;
    Buf out = {0}, range = {0};
    XmlNode *db, *spread, *table, *target = NULL;
    PagePatch container = {0};
    int ok = 0;
    if (!local_range(area, &r0, &c0, &r1, &c1) || r1-r0 >= NATIVE_ROWS || count < 1 || count > NATIVE_KEYS ||
        (header != 0 && header != 1) || (any != 0 && any != 1)) {
        err("Invalid native filter range or key count"); return 0;
    }
    for (k = 0; k < count; k++) {
        const NativeKey *key = &keys[k];
        const char *op = key->op;
        if (key->field < 1 || key->field > c1-c0+1 ||
            (strcmp(op,"=") && strcmp(op,"!=") && strcmp(op,"<") && strcmp(op,"<=") && strcmp(op,">") && strcmp(op,">="))) {
            err("Invalid native filter field or operator"); return 0;
        }
        if (!strcmp(key->type,"number")) {
            errno = 0;
            wanted[k] = strtod(key->value, &end);
            if (end == key->value || *end || errno || !(wanted[k] <= DBL_MAX && wanted[k] >= -DBL_MAX)) {
                err("Invalid numeric filter value"); return 0;
            }
        } else if (strcmp(key->type,"text") || !text_valid(key->value,strlen(key->value))) {
            err("Invalid filter type or value"); return 0;
        }
    }
    table = &b->tree.n[b->s[sh].node];
    if (protected_node(table) || book_native_status(b, sh) || native_owned(b, sh, &a, &c, &z, &d, &foreign) ||
        foreign) {
        err("Clear existing native filter or database metadata first (foreign ranges protected)");
        return 0;
    }
    if (!b->s[sh].n || r1 >= b->s[sh].rows[b->s[sh].n - 1].row + b->s[sh].rows[b->s[sh].n - 1].count) {
        err("Native filter range extends beyond stored rows");
        return 0;
    }
    mask = xmalloc((size_t)(r1 - r0 + 1));
    memset(mask, 0, (size_t)(r1 - r0 + 1));
    for (r = r0 + header; r <= r1; r++) {
        int match = !any;
        for (k = 0; k < count; k++) {
            const NativeKey *key = &keys[k];
            const char *op = key->op;
            int col = c0 + key->field - 1, hit = 0;
            Cell *cell = book_cell(b, sh, r, col, NULL);
            int e = formula_result(b, sh, r, col, &x, &result, 0), comparable = 1;
            number = !strcmp(key->type, "number");
            if (e != E_OK) { err("Cannot evaluate native filter key at row %d", r+1); goto done; }
            if (number && !result && cell && (cell_attr(b,cell,T("formula")) || cell_attr(b,cell,O("value-type"))))
                cmp = x > wanted[k] ? 1 : x < wanted[k] ? -1 : 0;
            else if (!number && result) cmp = strcmp(result,key->value);
            else if (!number && (!cell || (!cell_attr(b,cell,O("value-type")) && !cell_attr(b,cell,T("formula")))))
                cmp = strcmp("",key->value);
            else comparable = 0;
            if (comparable)
                hit = !strcmp(op,"=") ? cmp == 0 : !strcmp(op,"!=") ? cmp != 0 : !strcmp(op,"<") ? cmp < 0 :
                    !strcmp(op,"<=") ? cmp <= 0 : !strcmp(op,">") ? cmp > 0 : cmp >= 0;
            if (any) match |= hit; else match &= hit;
        }
        mask[r - r0] = !match;
        shown += match;
    }
    /* Avoid hiding any existing merge: row-based filtering can cut a merge. */
    for (i = 0; i < b->s[sh].n; i++) {
        Row *rr = &b->s[sh].rows[i];
        size_t j;
        if (rr->row > r1)
            break;
        for (j = 0; j < rr->n; j++) {
            int mr, mc;
            if (cell_span(b, sh, rr->row, rr->cells[j].col, &mr, &mc) && mr > 1 &&
                rr->row + rr->count + mr - 2 >= r0) {
                err("Native filter refuses vertical merges in affected rows");
                goto done;
            }
        }
    }
    spread = &b->tree.n[table->parent];
    db = page_child(&b->tree, spread, T("database-ranges"));
    for (i = 0; i < b->tree.count; i++) {
        XmlNode *n = &b->tree.n[i];
        const char *addr, *h;
        if (!is(n, T("database-range")) || !native_simple(&b->tree, n))
            continue;
        addr = xml_attr(n, T("target-range-address"));
        if (!addr || !sheet_native_range(addr, b->s[sh].name, &a, &c, &z, &d) ||
            a != r0 || c != c0 || z != r1 || d != c1)
            continue;
        h = xml_attr(n, T("contains-header"));
        if (target || header != (!h || !strcmp(h, "true") || !strcmp(h, "1"))) {
            err("Ambiguous database range or header mismatch");
            goto done;
        }
        target = n;
    }
    if (target) {
        opening(b, target, &range, NULL, 1, NULL);
    } else {
        /* Name uniquely even across other sheets. */
        for (i = 1; ; i++) {
            char name[64];
            size_t j;
            sprintf(name, NATIVE_FILTER_PREFIX "%lu", (unsigned long) i);
            for (j = 0; j < b->tree.count; j++) {
                const char *nm = xml_attr(&b->tree.n[j], T("name"));
                if (nm && !strcmp(nm, name))
                    break;
            }
            if (j == b->tree.count) {
                fmt(&range, "<table:database-range xmlns:table=\"%s\" table:name=\"%s\" table:target-range-address=\"",
                    NS_TABLE, name);
                break;
            }
        }
        sheet_endpoint(&range, b->s[sh].name, r0, c0);
        str(&range, ":");
        sheet_endpoint(&range, b->s[sh].name, r1, c1);
        fmt(&range, "\" table:contains-header=\"%s\" table:display-filter-buttons=\"true\">", header ? "true" : "false");
    }
    fmt(&range, "<table:filter xmlns:table=\"%s\">", NS_TABLE);
    if (count > 1) fmt(&range, "<table:filter-%s>", any ? "or" : "and");
    for (k = 0; k < count; k++) {
        const NativeKey *key = &keys[k];
        fmt(&range, "<table:filter-condition table:field-number=\"%d\" table:data-type=\"%s\" table:case-sensitive=\"true\" table:operator=\"", key->field-1, key->type);
        escxml(&range,key->op);
        str(&range,"\" table:value=\"");
        escxml(&range,key->value);
        str(&range,"\"/>");
    }
    if (count > 1) fmt(&range,"</table:filter-%s>",any ? "or" : "and");
    str(&range,"</table:filter>");
    if (target) {
        closing(b, target, &range);
        container.a = target->start;
        container.z = target->end;
        str(&container.xml, range.s);
    } else {
        str(&range, "</table:database-range>");
        if (db) {
            if (db->close_start < db->open_end) {
                container.a = db->start;
                container.z = db->end;
                opening(b, db, &container.xml, NULL, 1, NULL);
                str(&container.xml, range.s);
                closing(b, db, &container.xml);
            } else {
                container.a = container.z = db->close_start;
                str(&container.xml, range.s);
            }
        } else {
            XmlNode *named = page_child(&b->tree, spread, T("named-expressions"));
            container.a = container.z = named ? named->end : b->tree.n[b->s[b->n - 1].node].end;
            fmt(&container.xml, "<table:database-ranges xmlns:table=\"%s\">%s</table:database-ranges>", NS_TABLE,
                range.s);
        }
    }
    if (!native_rows(b, sh, r0, r1, mask, 0, &out, &pos) || pos > container.a)
        goto done;
    slice(b, &out, pos, container.a);
    str(&out, container.xml.s);
    slice(b, &out, container.z, b->tree.len[0]);
    if (out.n > MAX_XML || !book_parse(b, out.s, out.n)) {
        err("Invalid native filter XML");
        goto done;
    }
    b->dirty = 1;
    err("Native filter: %d matching rows", shown);
    ok = 1;
done:
    free(mask);
    free(out.s);
    free(range.s);
    free(container.xml.s);
    return ok;
}

int book_native_filter(Book *b, int sh, const char *area, int field, const char *op, const char *type, const char *value, int header)
{
    NativeKey key;
    key.field = field; key.op = op; key.type = type; key.value = value;
    return book_native_multi(b, sh, area, &key, 1, 0, header);
}

int book_native_clear(Book *b, int sh)
{
    int r0, c0, r1, c1, foreign, ok = 0;
    size_t pos = 0;
    Buf out = {0};
    XmlNode *n = native_owned(b, sh, &r0, &c0, &r1, &c1, &foreign);
    if (!n || foreign || r1 - r0 >= NATIVE_ROWS || protected_node(&b->tree.n[b->s[sh].node])) {
        err("No safely clearable Oddsheet native filter (foreign ranges protected)");
        return 0;
    }
    if (!native_rows(b, sh, r0, r1, NULL, 1, &out, &pos) || pos > n->start)
        goto done;
    if (strncmp(xml_attr(n, T("name")), NATIVE_FILTER_PREFIX, strlen(NATIVE_FILTER_PREFIX))) {
        slice(b, &out, pos, n->start);
        opening(b, n, &out, NULL, 1, NULL);
        closing(b, n, &out);
    } else {
        if (n->parent != NO_NODE && b->tree.n[n->parent].first == (size_t)(n - b->tree.n) &&
            b->tree.n[n->parent].last == (size_t)(n - b->tree.n))
            n = &b->tree.n[n->parent];
        slice(b, &out, pos, n->start);
    }
    slice(b, &out, n->end, b->tree.len[0]);
    if (out.n > MAX_XML || !book_parse(b, out.s, out.n)) {
        err("Invalid native clear XML");
        goto done;
    }
    b->dirty = 1;
    err("Native filter cleared");
    ok = 1;
done:
    free(out.s);
    return ok;
}

/* Reapply the stored simple criterion in a temporary workbook. On any
 * failure keep both the original visibility mask and the original filter. */
int book_native_reapply(Book *b, int sh)
{
    Book tmp = {0};
    int r0, c0, r1, c1, foreign, ok = 0, header, count, any;
    char area[128], a[32], z[32];
    NativeKey keys[NATIVE_KEYS];
    XmlNode *n = native_owned(b, sh, &r0, &c0, &r1, &c1, &foreign);
    const char *v;
    if (!n || foreign || !(count = native_keys(&b->tree, page_child(&b->tree,n,T("filter")),keys,&any))) {
        err("No safely reapplicable Oddsheet native filter"); return 0;
    }
    v = xml_attr(n,T("contains-header"));
    header = !v || !strcmp(v,"true") || !strcmp(v,"1");
    cell_name(r0, c0, a);
    cell_name(r1, c1, z);
    sprintf(area, "%s:%s", a, z);
    if (book_parse(&tmp, RAW(b), b->tree.len[0]) && book_native_clear(&tmp, sh) && book_native_multi(&tmp, sh, area, keys, count, any, header) && book_parse(b, RAW(&tmp), tmp.tree.len[0])) {
        b->dirty = 1;
        ok = 1;
    }
    book_free(&tmp);
    return ok;
}

void book_recalc(Book *b)
{
    size_t i, j, k;
    PROFILE_COUNT(PROF_RECALC);
    for (i = 0; i < b->n; i++)
        for (j = 0; j < b->s[i].n; j++)
            for (k = 0; k < b->s[i].rows[j].n; k++) {
                Cell *c = &b->s[i].rows[j].cells[k];
                c->state = 0;
                free(c->formula_text);
                c->formula_text = NULL;
            }
}

void cell_display(Book *b, int sh, int row, int col, Buf *out)
{
    Row *r;
    Cell *c = book_cell(b, sh, row, col, &r);
    double v;
    int e;
    const char *result;
    if (!c)
        return;
    if (cell_attr(b, c, T("formula"))) {
        e = formula_result(b, sh, row, col, &v, &result, 0);
        if (!e) {
            if (result)
                str(out, result);
            else
                fmt(out, "%.12g", v);
        } else if (e == E_UNSUPPORTED) {
            str(out, "~");
            str(out, c->text);
        } else
            str(out, error_text(e));
    } else
        str(out, c->text);
}

void cell_input(Book *b, int sh, int row, int col, Buf *out)
{
    Cell *c = book_cell(b, sh, row, col, NULL);
    const char *f, *v;
    if (!c)
        return;
    f = cell_attr(b, c, T("formula"));
    if (f) {
        if (!formula_decode(f, out))
            str(out, f);
        return;
    }
    v = cell_attr(b, c, O("value"));
    if (!v)
        v = cell_attr(b, c, O("date-value"));
    if (v)
        str(out, v);
    else {
        const char *type = cell_attr(b, c, O("value-type"));
        if (type && !strcmp(type, "string")) {
            char *end;
            double date;
            (void) strtod(c->text, &end);
            if (*c->text == '=' || *c->text == '\'' || (end != c->text && !*end) || date_value(b, c->text,
                    &date))
                str(out, "'");
        }
        str(out, c->text);
    }
}

int book_refresh_cache(Book *b, Buf *out, int *unsupported)
{
    size_t i, j, k, p = 0;
    Sheet *s;
    Row *r;
    Cell *c;
    const char *f, *result;
    double v;
    int e;
    *unsupported = 0;
    book_recalc(b);
    for (i = 0; i < b->n; i++) {
        s = &b->s[i];
        for (j = 0; j < s->n; j++) {
            r = &s->rows[j];
            for (k = 0; k < r->n; k++) {
                c = &r->cells[k];
                f = cell_attr(b, c, T("formula"));
                if (!f)
                    continue;
                e = formula_result(b, (int) i, r->row, c->col, &v, &result, 0);
                if (!e && result) {
                    const char *cached = cell_attr(b, c, O("string-value"));
                    if (cached && !strcmp(cached, result))
                        continue;
                }
                if (!e && c->result_kind == V_BOOL) {
                    const char *cached = cell_attr(b, c, O("boolean-value"));
                    if (cached && (!strcmp(cached, v ? "true" : "false") || !strcmp(cached, v ? "1" : "0")))
                        continue;
                }
                if (!e && !result && c->result_kind != V_BOOL) {
                    const char *cached = cell_attr(b, c, O("value"));
                    char rounded[64], *end;
                    double old;
                    sprintf(rounded, "%.15g", v);
                    if (cached) {
                        old = strtod(cached, &end);
                        if (end != cached && !*end && old == strtod(rounded, NULL))
                            continue;
                    }
                }
                if (e == E_UNSUPPORTED || e == E_LIMIT || e == E_CYCLE || r->count > 1 || c->count > 1 || !cell_simple(b,
                        c) || (cell_attr(b, c, O("date-value")) != NULL)) {
                    (*unsupported)++;
                    continue;
                }
                if (e && !strcmp(c->text, error_text(e)) && cell_attr(b, c,
                        "urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0|value-type"))
                    continue;
                slice(b, out, p, b->tree.n[c->node].start);
                if (!e && c->result_kind == V_BOOL) {
                    cell_open(b, c, out);
                    str(out, " ostable:formula=\"");
                    escxml(out, f);
                    fmt(out, "\" osoffice:value-type=\"boolean\" osoffice:boolean-value=\"%s\"><ostext:p>%s</ostext:p>",
                        v ? "true" : "false", v ? "TRUE" : "FALSE");
                    cell_close(b, c, out);
                } else if (!e && result) {
                    cell_open(b, c, out);
                    str(out, " ostable:formula=\"");
                    escxml(out, f);
                    str(out, "\" osoffice:value-type=\"string\" osoffice:string-value=\"");
                    escxml(out, result);
                    str(out, "\">");
                    if (*result) {
                        str(out, "<ostext:p>");
                        cell_text_xml(out, result);
                        str(out, "</ostext:p>");
                    }
                    cell_close(b, c, out);
                } else
                    cell_content(b, c, out, "", f, v, e);
                p = b->tree.n[c->node].end;
            }
        }
    }
    slice(b, out, p, b->tree.len[0]);
    return 1;
}

/* A structural edit is transactional: rewrite references in a temporary book,
 * then splice row/column runs. Never expand repeated empty cells. */
static int blank_run(Book *b, Cell *c)
{
    XmlNode *n = &b->tree.n[c->node];
    return is(n, T("table-cell")) && !cell_attr(b, c, T("formula")) && !cell_attr(b, c, O("value-type")) &&
        n->first == NO_NODE;
}

static void axis_run(Book *b, XmlNode *n, Buf *out, const char *attr, int start, int count, int at, int delta, int limit,
    int row)
{
    int before = at - start, after = count - before;
    if (delta > 0) {
        clone_run(b, n, out, attr, before);
        if (row == 1)
            empty_rows(out, 1);
        else if (row == 0)
            empty_cells(out, 1);
        else
            str(out, "<table:table-column xmlns:table=\"" NS_TABLE "\"/>");
        if (start + count == limit)
            after--;
        clone_run(b, n, out, attr, after);
    } else {
        clone_run(b, n, out, attr, count - 1);
    }
}

static void structural_attr(Buf *out, const char *v)
{
    /* Either quote character may delimit the original XML attribute. */
    Buf part = {0};
    const char *p = v, *q;
    while ((q = strchr(p, '\'')) != NULL) {
        part.n = 0;
        if (part.s)
            part.s[0] = 0;
        add(&part, p, q - p);
        escxml(out, part.s ? part.s : "");
        str(out, "&apos;");
        p = q + 1;
    }
    escxml(out, p);
    free(part.s);
}

/* Rename (0), delete (1), or move (2) a sheet. Refuse unknown reference
 * syntax and address-bearing metadata rather than silently break a workbook. */
int book_manage_sheet(Book *b, int sh, int mode, const char *name, int dest)
{
    Book tmp = {0};
    Buf out = {0}, f = {0}, wrapped = {0}, moved = {0};
    size_t i, j, p = 0, start, end;
    int owner = -1, ok = 0, k, idx;
    XmlNode *n;
    XmlAttr *a;
    const char *key;
    if (sh < 0 || (size_t) sh >= b->n || mode < 0 || mode > 2)
        return 0;
    if (protected_node(&b->tree.n[b->s[sh].node])) {
        err("Protected sheet");
        return 0;
    }
    if (mode == 0) {
        if (!name || !*name) {
            err("Empty sheet name");
            return 0;
        }
        for (i = 0; i < b->n; i++)
            if ((int) i != sh && !strcmp(name, b->s[i].name)) {
                err("Sheet name already exists");
                return 0;
            }
    }
    if (mode == 1 && b->n == 1) {
        err("Cannot delete the last worksheet");
        return 0;
    }
    if (mode == 2 && (dest < 0 || (size_t) dest >= b->n)) {
        err("Invalid worksheet position");
        return 0;
    }
    if (mode == 2 && dest == sh) {
        err("Worksheet already at that position");
        return 1;
    }
    for (i = 0; i < b->tree.count; i++) {
        n = &b->tree.n[i];
        if (n->kind != XN_ELEMENT)
            continue;
        if (is(n, T("table")))
            for (j = 0; j < b->n; j++)
                if (b->s[j].node == i) {
                    owner = (int) j;
                    break;
                }
        if (owner >= 0 && n->start >= b->tree.n[b->s[owner].node].end)
            owner = -1;
        if (mode == 1 && owner == sh && n->start >= b->tree.n[b->s[sh].node].start &&
            n->end <= b->tree.n[b->s[sh].node].end)
            continue;
        if (strstr(n->name, "|object") || is(n, T("named-expression")) || is(n, T("content-validation")) ||
            is(n, T("table-source")) || is(n, T("data-pilot-table"))) {
            err("Worksheet edit blocked by unsupported workbook metadata");
            goto done;
        }
        for (j = 0; j < n->na; j++) {
            a = &n->a[j];
            key = a->name;
            f.n = 0;
            if (f.s)
                f.s[0] = 0;
            if (mode == 0 && i == b->s[sh].node && !strcmp(key, T("name")))
                str(&f, name);
            else if (!strcmp(key, T("formula"))) {
                if (!formula_sheet_manage(b, a->value, owner, sh, mode, name, &f)) {
                    err("Cannot safely relocate formula");
                    goto done;
                }
            } else if (strstr(key, "range-address") || strstr(key, "cell-address") || strstr(key,
                    "print-ranges")) {
                wrapped.n = 0;
                if (wrapped.s)
                    wrapped.s[0] = 0;
                str(&wrapped, "of:=[");
                str(&wrapped, a->value);
                str(&wrapped, "]");
                if (!formula_sheet_manage(b, wrapped.s, owner, sh, mode, name, &f) || strstr(f.s, "#REF!")) {
                    err("Worksheet edit blocked by address-bearing metadata");
                    goto done;
                }
                f.n--;
                f.s[f.n] = 0;
                memmove(f.s, f.s + 5, f.n - 4);
                f.n -= 5;
            } else
                continue;
            if (strcmp(a->value, f.s)) {
                if (a->start < p) {
                    err("Unexpected XML attribute order");
                    goto done;
                }
                slice(b, &out, p, a->start);
                structural_attr(&out, f.s);
                p = a->end;
            }
        }
        if (owner >= 0 && n->end > b->tree.n[b->s[owner].node].end)
            owner = -1;
    }
    slice(b, &out, p, b->tree.len[0]);
    if (!book_parse(&tmp, out.s, out.n))
        goto done;
    if (mode == 1) {
        n = &tmp.tree.n[tmp.s[sh].node];
        start = n->start;
        end = n->end;
        slice(&tmp, &moved, 0, start);
        slice(&tmp, &moved, end, tmp.tree.len[0]);
    } else if (mode == 2) {
        /* Move table elements between their existing slots, leaving all
         * inter-table XML (comments, whitespace, metadata) in place. */
        p = 0;
        for (k = 0; k < (int) tmp.n; k++) {
            n = &tmp.tree.n[tmp.s[k].node];
            slice(&tmp, &moved, p, n->start);
            p = n->end;
            idx = k == dest ? sh : sh < dest && k >= sh && k < dest ? k + 1 : sh > dest && k > dest &&
                k <= sh ? k - 1 : k;
            n = &tmp.tree.n[tmp.s[idx].node];
            slice(&tmp, &moved, n->start, n->end);
        }
        slice(&tmp, &moved, p, tmp.tree.len[0]);
    }
    if (mode == 0)
        ok = book_parse(b, out.s, out.n);
    else
        ok = book_parse(b, moved.s, moved.n);
    if (ok) {
        b->dirty = 1;
        err("Worksheet updated");
    }
done:
    book_free(&tmp);
    free(out.s);
    free(f.s);
    free(wrapped.s);
    free(moved.s);
    return ok;
}

int book_structure(Book *b, int sh, int axis, int at, int delta)
{
    Book tmp = {0};
    Buf refs = {0}, f = {0}, out = {0};
    size_t i, j, k, p = 0;
    int ok = 0, limit = axis ? COLMAX : ROWMAX, owner = -1;
    Sheet *s;
    XmlNode *n;
    XmlAttr *a;
    double v;
    if (sh < 0 || (size_t) sh >= b->n || at < 0 || at >= limit || (delta != 1 && delta != -1))
        return 0;
    if (book_native_status(b, sh)) {
        err("Clear native filter before structural edits");
        return 0;
    }
    if (protected_node(&b->tree.n[b->s[sh].node])) {
        err("Protected sheet");
        return 0;
    }
    /* Fail closed on address-bearing metadata and structures we cannot relocate. */
    for (i = 0; i < b->tree.count; i++) {
        n = &b->tree.n[i];
        if (n->kind != XN_ELEMENT)
            continue;
        if (strstr(n->name, "|object") || strstr(n->name, "|object-ole") || is(n, T("named-range")) ||
            is(n, T("named-expression")) || is(n, T("content-validation")) || is(n, T("table-source")) ||
            is(n, T("data-pilot-table"))) {
            err("Structural edit blocked by unsupported workbook metadata");
            goto done;
        }
        for (j = 0; j < n->na; j++) {
            const char *key = n->a[j].name;
            if (strstr(key, "range-address") || strstr(key, "cell-address") || strstr(key, "print-ranges")) {
                /* Database ranges use the same endpoints without brackets. */
                if (is(n, T("database-range")) && !strcmp(key, T("target-range-address")))
                    continue;
                err("Structural edit blocked by address-bearing metadata");
                goto done;
            }
        }
    }
    for (i = 0; i < b->n; i++)
        for (j = 0; j < b->s[i].n; j++) {
            Row *r = &b->s[i].rows[j];
            for (k = 0; k < r->n; k++) {
                Cell *c = &r->cells[k];
                n = &b->tree.n[c->node];
                if ((int) i == sh && (is(n, T("covered-table-cell")) || xml_attr(n, T("number-columns-spanned")) ||
                        xml_attr(n, T("number-rows-spanned")) || xml_attr(n, T("number-matrix-columns-spanned")) || xml_attr(n,
                            T("number-matrix-rows-spanned")))) {
                    err("Structural edit blocked by merged or matrix cells");
                    goto done;
                }
                if ((int) i == sh && delta > 0 && ((axis && c->col + c->count == limit) || (!axis &&
                            r->row + r->count == limit)) && !blank_run(b, c)) {
                    err("Insertion would discard a cell at the sheet boundary");
                    goto done;
                }
                if (cell_attr(b, c, T("formula")) && (r->count > 1 || c->count > 1 || formula_eval(b, (int) i, r->row,
                            c->col, &v, 0) == E_UNSUPPORTED)) {
                    err("Structural edit blocked by unsupported or repeated formula");
                    goto done;
                }
            }
        }
    for (i = 0; i < b->tree.count; i++) {
        n = &b->tree.n[i];
        if (n->kind != XN_ELEMENT)
            continue;
        if (is(n, T("table"))) {
            for (j = 0; j < b->n; j++)
                if (b->s[j].node == i) {
                    owner = (int) j;
                    break;
                }
        }
        a = attribute(n, T("formula"));
        if (a) {
            f.n = 0;
            if (f.s)
                f.s[0] = 0;
            if (!formula_structure(b, a->value, owner, sh, axis, at, delta, &f)) {
                err("Cannot relocate formula reference");
                goto done;
            }
            if (strcmp(a->value, f.s)) {
                slice(b, &refs, p, a->start);
                structural_attr(&refs, f.s);
                p = a->end;
            }
        } else if (is(n, T("database-range")) && (a = attribute(n, T("target-range-address"))) != NULL) {
            Buf wrapped = {0};
            str(&wrapped, "of:=[");
            str(&wrapped, a->value);
            str(&wrapped, "]");
            f.n = 0;
            if (f.s)
                f.s[0] = 0;
            if (!formula_structure(b, wrapped.s, -1, sh, axis, at, delta, &f) || strstr(f.s, "#REF!")) {
                free(wrapped.s);
                err("Cannot relocate database range");
                goto done;
            }
            if (axis && strcmp(wrapped.s, f.s)) {
                free(wrapped.s);
                err("Column edit would change a database range; sort/filter metadata protected");
                goto done;
            }
            free(wrapped.s);
            f.s[f.n - 1] = 0;
            if (strcmp(a->value, f.s + 5)) {
                slice(b, &refs, p, a->start);
                structural_attr(&refs, f.s + 5);
                p = a->end;
            }
        }
    }
    slice(b, &refs, p, b->tree.len[0]);
    if (!book_parse(&tmp, refs.s, refs.n))
        goto done;
    s = &tmp.s[sh];
    p = 0;
    if (!axis) {
        for (j = 0; j < s->n; j++) {
            Row *r = &s->rows[j];
            n = &tmp.tree.n[r->node];
            if (at >= r->row && at < r->row + r->count) {
                if (n->start < p) {
                    err("Nonstandard row/column order");
                    goto done;
                }
                slice(&tmp, &out, p, n->start);
                axis_run(&tmp, n, &out, T("number-rows-repeated"), r->row, r->count, at, delta, limit, 1);
                if (delta < 0 && s->n == 1 && r->count == 1)
                    empty_rows(&out, 1);
                p = n->end;
            } else if (delta > 0 && r->row + r->count == limit) {
                if (n->start < p) {
                    err("Nonstandard row/column order");
                    goto done;
                }
                slice(&tmp, &out, p, n->start);
                clone_run(&tmp, n, &out, T("number-rows-repeated"), r->count - 1);
                p = n->end;
            }
        }
    } else {
        for (j = 0; j < s->nc; j++) {
            Column *c = &s->columns[j];
            n = &tmp.tree.n[c->node];
            if (at >= c->col && at < c->col + c->count) {
                if (n->start < p) {
                    err("Nonstandard row/column order");
                    goto done;
                }
                slice(&tmp, &out, p, n->start);
                axis_run(&tmp, n, &out, T("number-columns-repeated"), c->col, c->count, at, delta, limit, 2);
                p = n->end;
            } else if (delta > 0 && c->col + c->count == limit) {
                if (n->start < p) {
                    err("Nonstandard row/column order");
                    goto done;
                }
                slice(&tmp, &out, p, n->start);
                clone_run(&tmp, n, &out, T("number-columns-repeated"), c->count - 1);
                p = n->end;
            }
        }
        for (j = 0; j < s->n; j++) {
            Row *r = &s->rows[j];
            for (k = 0; k < r->n; k++) {
                Cell *c = &r->cells[k];
                n = &tmp.tree.n[c->node];
                if (at >= c->col && at < c->col + c->count) {
                    if (n->start < p) {
                        err("Nonstandard row/column order");
                        goto done;
                    }
                    slice(&tmp, &out, p, n->start);
                    axis_run(&tmp, n, &out, T("number-columns-repeated"), c->col, c->count, at, delta, limit,
                        0);
                    if (delta < 0 && r->n == 1 && c->count == 1)
                        empty_cells(&out, 1);
                    p = n->end;
                } else if (delta > 0 && c->col + c->count == limit) {
                    if (n->start < p) {
                        err("Nonstandard row/column order");
                        goto done;
                    }
                    slice(&tmp, &out, p, n->start);
                    clone_run(&tmp, n, &out, T("number-columns-repeated"), c->count - 1);
                    p = n->end;
                }
            }
        }
    }
    slice(&tmp, &out, p, tmp.tree.len[0]);
    ok = book_parse(b, out.s, out.n);
    if (ok)
        b->dirty = 1;
done:
    book_free(&tmp);
    free(refs.s);
    free(f.s);
    free(out.s);
    return ok;
}

/* Clear existing runs without materializing empty space. Explicit content
 * deletion permits simple and flat rich text, but never annotations,
 * matrices, merges, validation or other cell metadata. */
static int clearable(Book *b, int sh, Row *r, Cell *c)
{
    XmlNode *n = &b->tree.n[c->node];
    size_t i;
    if (!simple_cell(b, c, 2) && !rich_cell(b, sh, r->row, c->col))
        return 0;
    for (i = 0; i < n->na; i++)
        if (!content_attr(n->a[i].name) && strcmp(n->a[i].name, T("style-name")))
            return 0;
    return clone_safe(&b->tree, n);
}

static void blank_cell_style(Book *b, Cell *c, Buf *out, int count, int dropstyle)
{
    const char *style = dropstyle ? NULL : cell_attr(b, c, T("style-name"));
    fmt(out, "<table:table-cell xmlns:table=\"%s\"", NS_TABLE);
    if (count > 1)
        fmt(out, " table:number-columns-repeated=\"%d\"", count);
    if (style) {
        str(out, " table:style-name=\"");
        escxml(out, style);
        str(out, "\"");
    }
    str(out, "/>");
}

static int clear_range_internal(Book *b, int sh, int r0, int c0, int r1, int c1, int dropstyle)
{
    Sheet *s;
    Row *row;
    XmlNode *rn, *cn;
    size_t i, j, p = 0, q;
    int a, z, x, y, changed = 0, ok = 0, count;
    Buf out = {0};
    if (sh < 0 || (size_t) sh >= b->n || r0 < 0 || c0 < 0 || r1 < r0 || c1 < c0 || r1 >= ROWMAX ||
        c1 >= COLMAX) {
        err("Invalid clear range");
        return 0;
    }
    s = &b->s[sh];
    if (protected_node(&b->tree.n[s->node]) || book_native_status(b, sh)) {
        err("Protected or filtered sheet");
        return 0;
    }
    for (i = 0; i < s->n; i++) {
        row = &s->rows[i];
        a = row->row;
        z = a + row->count;
        if (z <= r0 || a > r1)
            continue;
        rn = &b->tree.n[row->node];
        if (protected_node(rn) || !clone_safe(&b->tree, rn)) {
            err("Protected or identified row");
            goto done;
        }
        if (row->count > 1 && (a < r0 || z > r1 + 1))
            for (j = 0; j < row->n; j++)
                if (cell_attr(b, &row->cells[j], T("formula")) || !cell_simple(b, &row->cells[j])) {
                    err("Cannot split repeated complex/formula row");
                    goto done;
                }
        for (j = 0; j < row->n; j++) {
            Cell *c = &row->cells[j];
            if (c->col <= c1 && c->col + c->count > c0 && !clearable(b, sh, row, c)) {
                err("Range contains protected, merged or complex cells");
                goto done;
            }
        }
        if (!row->n || row->cells[row->n - 1].col + row->cells[row->n - 1].count <= c0)
            continue;
        slice(b, &out, p, rn->start);
        p = rn->end;
        if (a < r0)
            clone_run(b, rn, &out, T("number-rows-repeated"), r0 - a);
        count = (z < r1 + 1 ? z : r1 + 1) - (a > r0 ? a : r0);
        opening(b, rn, &out, T("number-rows-repeated"), count, NULL);
        q = rn->open_end;
        for (j = 0; j < row->n; j++) {
            Cell *c = &row->cells[j];
            cn = &b->tree.n[c->node];
            x = c->col;
            y = x + c->count;
            slice(b, &out, q, cn->start);
            q = cn->end;
            if (y <= c0 || x > c1) {
                slice(b, &out, cn->start, cn->end);
                continue;
            }
            if (x < c0)
                clone_run(b, cn, &out, T("number-columns-repeated"), c0 - x);
            blank_cell_style(b, c, &out, (y < c1 + 1 ? y : c1 + 1) - (x > c0 ? x : c0), dropstyle);
            if (y > c1 + 1)
                clone_run(b, cn, &out, T("number-columns-repeated"), y - c1 - 1);
            changed = 1;
        }
        if (rn->close_start >= q)
            slice(b, &out, q, rn->close_start);
        closing(b, rn, &out);
        if (z > r1 + 1)
            clone_run(b, rn, &out, T("number-rows-repeated"), z - r1 - 1);
        if (out.n > MAX_XML) {
            err("Clear range XML exceeds limit");
            goto done;
        }
    }
    if (!changed) {
        ok = 1;
        goto done;
    }
    slice(b, &out, p, b->tree.len[0]);
    if (out.n > MAX_XML || !book_parse(b, out.s, out.n)) {
        err("Clear range failed");
        goto done;
    }
    b->dirty = 1;
    ok = 1;
done:
    free(out.s);
    return ok;
}

int book_clear_range(Book *b, int sh, int r0, int c0, int r1, int c1)
{
    return clear_range_internal(b, sh, r0, c0, r1, c1, 0);
}

/* Use self-contained XML fragments for move; preserve exact typed values,
 * not the display or interactive input parser's interpretation. */
static int move_fragment(Book *b, int sh, int r, int c, SortCell *out)
{
    Cell *cell = book_cell(b, sh, r, c, NULL);
    const char *name, *v, *key;
    Buf xml = {0};
    XmlNode *n;
    size_t i;
    if (!cell) {
        name = cell_style_name(b, sh, r, c);
        fmt(&xml, "<table:table-cell xmlns:table=\"%s\"", NS_TABLE);
        if (name) {
            str(&xml, " table:style-name=\"");
            escxml(&xml, name);
            str(&xml, "\"");
        }
        str(&xml, "/>");
        out->xml = xml.s;
        return 1;
    }
    n = &b->tree.n[cell->node];
    if (!simple_cell(b, cell, 2)) {
        err("Move supports simple cells only");
        return 0;
    }
    fmt(&xml, "<table:table-cell xmlns:table=\"%s\" xmlns:office=\"%s\" xmlns:ostext=\"%s\" xmlns:osof=\"%s\"", NS_TABLE,
        NS_OFF, NS_TXT, OFNS);
    name = cell_style_name(b, sh, r, c);
    if (name) {
        str(&xml, " table:style-name=\"");
        escxml(&xml, name);
        str(&xml, "\"");
    }
    for (i = 0; i < n->na; i++) {
        key = n->a[i].name;
        v = n->a[i].value;
        if (!strcmp(key, T("style-name")) || !strcmp(key, T("number-columns-repeated")))
            continue;
        if (!strcmp(key, T("formula"))) {
            const char *eq = strchr(v, '=');
            if (!eq)
                goto fail;
            str(&xml, " table:formula=\"osof:");
            escxml(&xml, eq);
            str(&xml, "\"");
        } else if (!strncmp(key, NS_OFF "|", strlen(NS_OFF) + 1) && content_attr(key)) {
            fmt(&xml, " office:%s=\"", key + strlen(NS_OFF) + 1);
            escxml(&xml, v);
            str(&xml, "\"");
        } else if (!strcmp(key, "urn:org:documentfoundation:names:experimental:calc:xmlns:calcext:1.0|value-type")) {
            const char *type = cell_attr(b, cell, O("value-type"));
            if (!type || strcmp(type, v))
                goto fail;
        } else
            goto fail;
    }
    if (*cell->text) {
        str(&xml, "><ostext:p>");
        cell_text_xml(&xml, cell->text);
        str(&xml, "</ostext:p></table:table-cell>");
    } else
        str(&xml, "/>");
    out->xml = xml.s;
    return 1;
fail:
    free(xml.s);
    err("Move refuses extra cell metadata");
    return 0;
}

static int put_rectangle(Book *b, int sh, int r0, int c0, int r1, int c1, SortCell *cells)
{
    Sheet *s = &b->s[sh];
    XmlNode *sheet = &b->tree.n[s->node], *rn;
    size_t i, j, p = 0;
    int a, z, r, last = 0, nc = c1 - c0 + 1, ok = 0;
    Buf out = {0};
    for (i = 0; i < s->n; i++) {
        Row *row = &s->rows[i];
        a = row->row;
        z = a + row->count;
        last = z;
        if (z <= r0 || a > r1)
            continue;
        rn = &b->tree.n[row->node];
        if (protected_node(rn) || !clone_safe(&b->tree, rn))
            goto done;
        if (row->count > 1)
            for (j = 0; j < row->n; j++)
                if (cell_attr(b, &row->cells[j], T("formula")) || !cell_simple(b, &row->cells[j]))
                    goto done;
        for (j = 0; j < row->n; j++)
            if (row->cells[j].col <= c1 && row->cells[j].col + row->cells[j].count > c0 && !clearable(b, sh, row,
                    &row->cells[j]))
                goto done;
        slice(b, &out, p, rn->start);
        p = rn->end;
        if (a < r0)
            clone_run(b, rn, &out, T("number-rows-repeated"), r0 - a);
        for (r = a > r0 ? a : r0; r < z && r <= r1; r++)
            sorted_row(b, &out, row, c0, c1, cells + (r - r0)*nc);
        if (z > r1 + 1)
            clone_run(b, rn, &out, T("number-rows-repeated"), z - r1 - 1);
    }
    if (last <= r1) {
        if (sheet->close_start < sheet->open_end)
            goto done;
        slice(b, &out, p, sheet->close_start);
        p = sheet->close_start;
        if (last < r0) {
            empty_rows(&out, r0 - last);
            last = r0;
        }
        for (r = last; r <= r1; r++)
            sorted_row(b, &out, NULL, c0, c1, cells + (r - r0)*nc);
    }
    slice(b, &out, p, b->tree.len[0]);
    if (out.n <= MAX_XML)
        ok = book_parse(b, out.s, out.n);
done:
    free(out.s);
    if (!ok)
        err("Move destination contains protected or unsupported cells");
    return ok;
}

int book_move_range(Book *b, int sh, int r0, int c0, int r1, int c1, int dest_r, int dest_c)
{
    Book tmp = {0};
    Buf refs = {0}, f = {0};
    SortCell *cells = NULL;
    int nr = r1 - r0 + 1, nc = c1 - c0 + 1, dr = dest_r - r0, dc = dest_c - c0, r, c, owner = -1, ok = 0;
    size_t i, j, k, p = 0;
    XmlNode *n;
    XmlAttr *a;
    if (sh < 0 || (size_t) sh >= b->n || r0 < 0 || c0 < 0 || r1 >= ROWMAX || c1 >= COLMAX || nr < 1 || nc < 1 ||
        (double) nr*nc > 256 || dest_r < 0 || dest_c < 0 || dest_r > ROWMAX - nr || dest_c > COLMAX - nc) {
        err("Move limited to 256 cells within one worksheet");
        return 0;
    }
    if (!dr && !dc)
        return 1;
    if (book_native_status(b, sh) || protected_node(&b->tree.n[b->s[sh].node])) {
        err("Protected or filtered sheet");
        return 0;
    }
    /* Address-bearing objects, names, validation and dynamically referenced
     * cells cannot safely be repaired. Refuse the transaction, not the file. */
    for (i = 0; i < b->tree.count; i++) {
        n = &b->tree.n[i];
        if (n->kind != XN_ELEMENT)
            continue;
        if (strstr(n->name, "|object") || strstr(n->name, "|object-ole") || is(n, T("named-range")) ||
            is(n, T("named-expression")) || is(n, T("content-validation")) || is(n, T("data-pilot-table")) ||
            is(n, T("table-source"))) {
            err("Move blocked by workbook metadata");
            goto done;
        }
        for (j = 0; j < n->na; j++)
            if (strstr(n->a[j].name, "range-address") || strstr(n->a[j].name, "cell-address") || strstr(n->a[j].name,
                    "print-ranges")) {
                err("Move blocked by address-bearing metadata");
                goto done;
            }
    }
    for (i = 0; i < b->n; i++)
        for (j = 0; j < b->s[i].n; j++) {
            Row *row = &b->s[i].rows[j];
            for (k = 0; k < row->n; k++) {
                Cell *cell = &row->cells[k];
                if (cell_attr(b, cell, T("formula")) && (row->count > 1 || cell->count > 1)) {
                    err("Move blocked by repeated formula");
                    goto done;
                }
            }
        }
    for (i = 0; i < b->tree.count; i++) {
        n = &b->tree.n[i];
        if (n->kind != XN_ELEMENT)
            continue;
        if (is(n, T("table")))
            for (j = 0; j < b->n; j++)
                if (i == b->s[j].node) {
                    owner = (int) j;
                    break;
                }
        a = attribute(n, T("formula"));
        if (!a)
            continue;
        f.n = 0;
        if (f.s)
            f.s[0] = 0;
        if (owner < 0 || !formula_move(b, a->value, owner, sh, r0, c0, r1, c1, dr, dc, &f)) {
            err("Move blocked by unsupported reference or partially intersecting formula range");
            goto done;
        }
        if (strcmp(a->value, f.s)) {
            slice(b, &refs, p, a->start);
            structural_attr(&refs, f.s);
            p = a->end;
        }
    }
    slice(b, &refs, p, b->tree.len[0]);
    if (!book_parse(&tmp, refs.s, refs.n))
        goto done;
    cells = xmalloc(nr*nc*sizeof *cells);
    memset(cells, 0, nr*nc*sizeof *cells);
    for (r = 0; r < nr; r++)
        for (c = 0; c < nc; c++)
            if (!move_fragment(&tmp, sh, r0 + r, c0 + c, &cells[r*nc + c]))
                goto done;
    if (!clear_range_internal(&tmp, sh, r0, c0, r1, c1, 1) || !put_rectangle(&tmp, sh, dest_r, dest_c, dest_r + nr - 1,
            dest_c + nc - 1, cells))
        goto done;
    if (!book_parse(b, tmp.tree.raw[0], tmp.tree.len[0]))
        goto done;
    b->dirty = 1;
    ok = 1;
    err("Cells moved");
done:
    if (cells) {
        for (r = 0; r < nr*nc; r++)
            free(cells[r].xml);
        free(cells);
    }
    book_free(&tmp);
    free(refs.s);
    free(f.s);
    return ok;
}
