/* Native PostScript output (Level 3 when PNG images are present). Layout is deliberately independent of
 * screen dimensions and never modifies the document or its source XML. */
#include "oddtext.h"
#include <ctype.h>
#include <math.h>
#include "psmetrics.h"
#include "psimage.h"
#include "imageedit.h"
#include "numbering.h"
#include "fields.h"
#include "columns.h"
#include "tabs.h"
#include "ui.h"
#include <strings.h>

#define PS_STY(tag) NS_STY "|" tag
#define PS_FO(tag) NS_FO "|" tag
#define PS_WARN_GLYPH 1u
#define PS_WARN_OBJECT 2u
#define PS_WARN_TABLE 4u
#define PS_WARN_LAYOUT 8u
#define PS_WARN_FONT 16u
#define PS_WARN_STYLE 32u
#define PS_WARN_FURNITURE 64u
#define PS_WARN_GRID 128u
#define PS_WARN_NOTES 256u
#define PS_WARN_NOTE_FALLBACK 512u
#define PS_WARN_PAGINATION 1024u
#define PS_TXT(tag) NS_TXT "|" tag
#define PS_TABLE(tag) NS_TABLE "|" tag
#define PS_PAGE_NUMBER 0x110000u
#define PS_PAGE_COUNT 0x110001u
#define PS_CHAPTER_NAME 0x110002u
#define PS_CHAPTER_NUMBER 0x110003u
#define PS_CHAPTER_BOTH 0x110004u

typedef struct {
    Block block;
    double reserve;
    int present;
} PsFurniture;

typedef struct {
    int font, underline, strike;
    double size, r, g, b, rise;
} PsStyle;

typedef struct {
    unsigned char code;
    PsStyle style;
    double width;
    int hard, tab, space, note, leader, page_ref;
} PsChar;

/* A projected note body and its current output placement. The note map
 * uses one-based indices into this array (zero means an unsupported atom). */
typedef struct {
    PsChar *chars;
    size_t n;
    double height;
    int endnote, placed;
} PsNote;

typedef struct {
    size_t first, end;
    int depth;
    int kind; /* 0 contents, 1 figures, 2 tables */
} PsToc;

typedef struct {
    FILE *out;
    double width, height, left, right, top, bottom, y;
    int pages, active, used, font;
    double size;
    unsigned warnings;
    int region, measure, language_level;
    Doc *doc;
    const UiConfig *config;
    PsFurniture header, footer;
    PsNote *notes;
    size_t note_count, note_cap;
    int *note_map, *page_notes;
    size_t page_note_count;
    double note_reserved;
    PsToc *indexes;
    int index_count, total_pages, column_mode;
    int *page_numbers;
    int counting;
    Block *chapter,*page_chapter;
    int chapter_on_page;
} PsPage;

static void furniture_read(Doc *doc, XmlTree *tree, size_t node,
    PsFurniture *furniture, PsPage *page);
static void furniture_draw(PsPage *page, PsFurniture *furniture, int footer);
static void draw_footnotes(PsPage *page);
static void prepare_line(PsPage *page, PsChar *chars, size_t a, size_t z, double height);
static int print_table(Doc *doc, PsPage *page, size_t a, size_t z, double *first_need);
static int picture(Doc *doc, Block *block, PsPage *page, double *first_need);

/* Reserved footnotes sit above the fixed footer region. */
static double body_bottom(const PsPage *page)
{
    return page->bottom + page->note_reserved;
}

/* Convert physical ODF units to points, with finite bounds for bad input. */
static double length(const char *text, double fallback, int *valid)
{
    char *end;
    double v;
    if (valid)
        *valid = 0;
    if (!text)
        return fallback;
    v = strtod(text, &end);
    if (end == text || !isfinite(v))
        return fallback;
    if (!strcmp(end, "in"))
        v *= 72;
    else if (!strcmp(end, "cm"))
        v *= 72 / 2.54;
    else if (!strcmp(end, "mm"))
        v *= 72 / 25.4;
    else if (!strcmp(end, "pc"))
        v *= 12;
    else if (strcmp(end, "pt"))
        return fallback;
    if (!isfinite(v) || v < -10000 || v > 10000)
        return fallback;
    if (valid)
        *valid = 1;
    return v;
}

/* Locate a single unambiguous master page and its page geometry. This is
 * deliberately stricter than printing, which can approximate multiple masters. */
static size_t setup_node(XmlTree *tree)
{
    size_t i, master = NO_NODE, layout = NO_NODE, properties = NO_NODE;
    const char *name;
    for (i = 0; i < tree->count; i++) {
        if (tree_is(tree, i, PS_STY("master-page"))) {
            if (master != NO_NODE)
                return NO_NODE;
            master = i;
        }
    }
    if (master == NO_NODE)
        return NO_NODE;
    name = xml_attr(&tree->n[master], PS_STY("page-layout-name"));
    if (!name)
        return NO_NODE;
    for (i = 0; i < tree->count; i++) {
        const char *n;
        if (!tree_is(tree, i, PS_STY("page-layout")))
            continue;
        n = xml_attr(&tree->n[i], PS_STY("name"));
        if (n && !strcmp(n, name)) {
            if (layout != NO_NODE)
                return NO_NODE;
            layout = i;
        }
    }
    if (layout == NO_NODE)
        return NO_NODE;
    for (i = tree->n[layout].first; i != NO_NODE; i = tree->n[i].next) {
        if (tree_is(tree, i, PS_STY("page-layout-properties"))) {
            if (properties != NO_NODE)
                return NO_NODE;
            properties = i;
        }
    }
    return properties;
}

static const char *setup_keys[] = {
    PS_FO("page-width"),
    PS_FO("page-height"),
    PS_FO("margin-left"),
    PS_FO("margin-right"),
    PS_FO("margin-top"),
    PS_FO("margin-bottom")
};

/* Return the six editable physical measurements, using the shorthand
 * margin where a side has no explicit value. */
int page_setup_values(Doc *doc, Buf *out)
{
    XmlTree tree = {0};
    size_t len, node, i;
    const char *xml = style_xml(doc, &len), *value, *all;
    if (!xml || !tree_parse(&tree, 1, "styles.xml", xml, len) || tree.limited ||
        (node = setup_node(&tree)) == NO_NODE) {
        tree_free(&tree);
        err("Page setup requires one master page and explicit page layout");
        return 0;
    }
    all = xml_attr(&tree.n[node], PS_FO("margin"));
    for (i = 0; i < 6; i++) {
        value = xml_attr(&tree.n[node], setup_keys[i]);
        if (!value)
            value = i == 0 ? "8.5in" : i == 1 ? "11in" : all ? all : "1in";
        if (i)
            str(out, " ");
        str(out, value);
    }
    tree_free(&tree);
    return 1;
}

/* Patch just geometry attributes, preserving all unfamiliar XML. Each patch
 * reindexes the current bytes because attribute insertion changes offsets. */
int page_setup_patch(Doc *doc, const char *spec, Buf *out)
{
    char values[6][32], extra;
    double points[6];
    int valid;
    size_t i, len, node;
    const char *xml = style_xml(doc, &len);
    Buf current = {0}, next = {0};
    XmlTree tree = {0};
    if (sscanf(spec, "%31s %31s %31s %31s %31s %31s %c", values[0], values[1],
            values[2], values[3], values[4], values[5], &extra) != 6)
        goto invalid;
    for (i = 0; i < 6; i++) {
        points[i] = length(values[i], 0, &valid);
        if (!valid || points[i] < 0)
            goto invalid;
    }
    if (points[0] < 72 || points[1] < 72 || points[0] - points[2] - points[3] < 36 ||
        points[1] - points[4] - points[5] < 36) {
        err("Page must be at least 72pt; margins must leave 36pt of usable area");
        return 0;
    }
    if (!xml)
        goto unsupported;
    add(&current, xml, len);
    for (i = 0; i < 7; i++) {
        const char *key = i < 6 ? setup_keys[i] : PS_STY("print-orientation");
        const char *value = i < 6 ? values[i] : points[0] > points[1] ? "landscape" : "portrait";
        if (!tree_parse(&tree, 1, "styles.xml", current.s, current.n) || tree.limited ||
            (node = setup_node(&tree)) == NO_NODE || !tree_patch_attribute(&tree, node, key, value, &next))
            goto unsupported;
        tree_free(&tree);
        free(current.s);
        current = next;
        memset(&next, 0, sizeof next);
    }
    *out = current;
    return 1;
invalid:
    err("Enter width height left right top bottom in physical units (in, cm, mm, pt)");
    return 0;
unsupported:
    tree_free(&tree);
    free(current.s);
    free(next.s);
    err("Cannot safely change this page layout");
    return 0;
}

/* Resolve a physical paragraph margin and flag unsupported values. */
static double margin(Doc *doc, Block *block, int id, double fallback, PsPage *page)
{
    Resolved resolved = style_resolve(doc, block, 0, id);
    int valid;
    double points = length(resolved.value, fallback, &valid);
    if ((resolved.value && !valid) || resolved.unresolved)
        page->warnings |= PS_WARN_STYLE;
    return points;
}

/* Use the first master page's layout; multi-master layout is not yet
 * implemented. An absent layout uses Letter with one-inch margins. */
static void geometry(Doc *doc, PsPage *p)
{
    XmlTree tree;
    size_t i, n, masters = 0, master = NO_NODE, layout = NO_NODE;
    const char *name = NULL, *xml;
    double all;
    memset(&tree, 0, sizeof tree);
    p->width = 612;
    p->height = 792;
    p->left = p->right = p->top = p->bottom = 72;
    xml = style_xml(doc, &n);
    if (!xml || !n)
        return;
    if (!tree_parse(&tree, 1, "styles.xml", xml, n)) {
        p->warnings |= PS_WARN_LAYOUT;
        tree_free(&tree);
        return;
    }
    for (i = 0; i < tree.count; i++) {
        if (tree_is(&tree, i, PS_STY("master-page"))) {
            if (!masters++)
                master = i;
        }
        if (tree_is(&tree, i, PS_STY("header-left")) ||
            tree_is(&tree, i, PS_STY("footer-left")) ||
            tree_is(&tree, i, PS_STY("header-first")) ||
            tree_is(&tree, i, PS_STY("footer-first")))
            p->warnings |= PS_WARN_FURNITURE;
    }
    if (masters > 1)
        p->warnings |= PS_WARN_LAYOUT;
    if (master != NO_NODE)
        name = xml_attr(&tree.n[master], PS_STY("page-layout-name"));
    for (i = 0; i < tree.count; i++)
        if (tree_is(&tree, i, PS_STY("page-layout"))) {
            const char *s = xml_attr(&tree.n[i], PS_STY("name"));
            if ((!name || (s && !strcmp(s, name))) && layout == NO_NODE)
                layout = i;
        }
    if (layout != NO_NODE)
        for (i = tree.n[layout].first; i != NO_NODE; i = tree.n[i].next) {
            XmlNode *node = &tree.n[i];
            if (!tree_is(&tree, i, PS_STY("page-layout-properties")))
                continue;
            p->width = length(xml_attr(node, PS_FO("page-width")), 612, NULL);
            p->height = length(xml_attr(node, PS_FO("page-height")), 792, NULL);
            all = length(xml_attr(node, PS_FO("margin")), 72, NULL);
            p->left = length(xml_attr(node, PS_FO("margin-left")), all, NULL);
            p->right = length(xml_attr(node, PS_FO("margin-right")), all, NULL);
            p->top = length(xml_attr(node, PS_FO("margin-top")), all, NULL);
            p->bottom = length(xml_attr(node, PS_FO("margin-bottom")), all, NULL);
            break;
        }
    if (p->width < 72 || p->height < 72 || p->left < 0 || p->right < 0 ||
        p->top < 0 || p->bottom < 0 || p->width - p->left - p->right < 36 ||
        p->height - p->top - p->bottom < 36) {
        p->warnings |= PS_WARN_LAYOUT;
        p->width = 612;
        p->height = 792;
        p->left = p->right = p->top = p->bottom = 72;
    }
    if (master != NO_NODE) {
        for (i = tree.n[master].first; i != NO_NODE; i = tree.n[i].next) {
            if (tree_is(&tree, i, PS_STY("header")))
                furniture_read(doc, &tree, i, &p->header, p);
            else if (tree_is(&tree, i, PS_STY("footer")))
                furniture_read(doc, &tree, i, &p->footer, p);
        }
    }
    if (p->height - p->top - p->bottom - p->header.reserve - p->footer.reserve < 36) {
        p->warnings |= PS_WARN_FURNITURE;
        p->header.present = p->footer.present = 0;
        p->header.reserve = p->footer.reserve = 0;
    }
    p->top += p->header.reserve;
    p->bottom += p->footer.reserve;
    tree_free(&tree);
}

/* Test whether a string contains a requested substring. */
static int contains(const char *s, const char *needle)
{
    size_t i, n = strlen(needle);
    if (!s)
        return 0;
    for (; *s; s++) {
        for (i = 0; i < n && s[i] && tolower((unsigned char) s[i]) == needle[i]; i++);
        if (i == n)
            return 1;
    }
    return 0;
}

/* Resolve once per contiguous character-style run, using the existing
 * ODF style resolver. Map font families to the twelve standard faces. */
static PsStyle char_style(Doc *doc, Block *block, unsigned path, PsPage *page)
{
    PsStyle style;
    Resolved font = style_resolve(doc, block, path, P_FONT);
    Resolved size = style_resolve(doc, block, path, P_SIZE);
    Resolved color = style_resolve(doc, block, path, P_COLOUR);
    Resolved position = style_resolve(doc, block, path, P_POSITION);
    double rise, scale;
    unsigned bits = glyph_bits(doc, block, path);
    const char *f = font.display[0] ? font.display : font.value;
    unsigned rgb;
    int base = 8, mapped = -1, i;
    memset(&style, 0, sizeof style);
    if (f) {
        for (i = 0; page->config && i < page->config->font_map_count; i++)
            if (!strcasecmp(f, page->config->font_map_source[i])) {
                mapped = page->config->font_map_target[i];
                break;
            }
        if (mapped < 0)
            mapped = ui_font_family(f);
        if (mapped >= 0)
            base = mapped;
        else {
            if (contains(f, "palatino") || contains(f, "p052"))
                base = 12;
            else if (contains(f, "bookman"))
                base = 16;
            else if (contains(f, "avantgarde") || contains(f, "avant garde") || contains(f, "urw gothic"))
                base = 20;
            else if (contains(f, "schoolbook") || contains(f, "newcenturyschlbk"))
                base = 24;
            else if (contains(f, "helvetica narrow") || contains(f, "nimbus sans narrow"))
                base = 28;
            else if (contains(f, "mono") || contains(f, "courier") || contains(f, "consolas") || contains(f,
                    "typewriter"))
                base = 0;
            else if (contains(f, "sans") || contains(f, "arial") || contains(f, "helvetica") ||
                contains(f, "calibri") || contains(f, "verdana") || contains(f, "aptos"))
                base = 4;
            page->warnings |= PS_WARN_FONT;
        }
    }
    style.font = base + ((bits & BOLD) ? 1 : 0) + ((bits & ITALIC) ? 2 : 0);
    style.underline = !!(bits & UNDER);
    style.strike = !!(bits & STRIKE);
    style.size = size.absolute && isfinite(size.points) && size.points >= 1 &&
        size.points <= 200 ? size.points : 12;
    if (size.value && (!size.absolute || size.points < 1 || size.points > 200))
        page->warnings |= PS_WARN_STYLE;
    if (position.value) {
        if (style_position(position.value, &rise, &scale)) {
            style.rise = style.size*rise;
            style.size *= scale;
        } else
            page->warnings |= PS_WARN_STYLE;
    }
    if (font.unresolved || size.unresolved || color.unresolved || position.unresolved)
        page->warnings |= PS_WARN_STYLE;
    if (color.value && color.value[0] == '#' && strlen(color.value) == 7 && sscanf(color.value + 1, "%6x",
            &rgb) == 1) {
        style.r = ((rgb >> 16) & 255) / 255.0;
        style.g = ((rgb >> 8) & 255) / 255.0;
        style.b = (rgb & 255) / 255.0;
    }
    return style;
}

/* Standard western encoding with Windows punctuation, never raw UTF-8
 * in PostScript strings. Missing glyphs are explicitly counted as loss. */
static unsigned char encode(uint32_t ch, PsPage *page)
{
    static const uint32_t extra[32] = {
        0x20ac,
        0,
        0x201a,
        0x0192,
        0x201e,
        0x2026,
        0x2020,
        0x2021,
        0x02c6,
        0x2030,
        0x0160,
        0x2039,
        0x0152,
        0,
        0x017d,
        0,
        0,
        0x2018,
        0x2019,
        0x201c,
        0x201d,
        0x2022,
        0x2013,
        0x2014,
        0x02dc,
        0x2122,
        0x0161,
        0x203a,
        0x0153,
        0,
        0x017e,
        0x0178
    };
    int i;
    if ((ch >= 32 && ch <= 126) || (ch >= 160 && ch <= 255))
        return (unsigned char) ch;
    for (i = 0; i < 32; i++)
        if (extra[i] && extra[i] == ch)
            return (unsigned char)(128 + i);
    page->warnings |= PS_WARN_GLYPH;
    return '?';
}

/* Standard PostScript Symbol fallback, using its native encoding and
 * AFM advance widths (no installed font or library needed by Oddtext). */
static const struct {
    uint32_t ch;
    unsigned char code;
    int width;
} symbols[] = {
    {0x0391, 65, 722},
    /* Alpha */
    {0x0392, 66, 667},
    /* Beta */
    {0x0393, 71, 603},
    /* Gamma */
    {0x0394, 68, 612},
    /* Delta */
    {0x0395, 69, 611},
    /* Epsilon */
    {0x0396, 90, 611},
    /* Zeta */
    {0x0397, 72, 722},
    /* Eta */
    {0x0398, 81, 741},
    /* Theta */
    {0x0399, 73, 333},
    /* Iota */
    {0x039a, 75, 722},
    /* Kappa */
    {0x039b, 76, 686},
    /* Lambda */
    {0x039c, 77, 889},
    /* Mu */
    {0x039d, 78, 722},
    /* Nu */
    {0x039e, 88, 645},
    /* Xi */
    {0x039f, 79, 722},
    /* Omicron */
    {0x03a0, 80, 768},
    /* Pi */
    {0x03a1, 82, 556},
    /* Rho */
    {0x03a3, 83, 592},
    /* Sigma */
    {0x03a4, 84, 611},
    /* Tau */
    {0x03a5, 85, 690},
    /* Upsilon */
    {0x03a6, 70, 763},
    /* Phi */
    {0x03a7, 67, 722},
    /* Chi */
    {0x03a8, 89, 795},
    /* Psi */
    {0x03a9, 87, 768},
    /* Omega */
    {0x03b1, 97, 631},
    /* alpha */
    {0x03b2, 98, 549},
    /* beta */
    {0x03b3, 103, 411},
    /* gamma */
    {0x03b4, 100, 494},
    /* delta */
    {0x03b5, 101, 439},
    /* epsilon */
    {0x03b6, 122, 494},
    /* zeta */
    {0x03b7, 104, 603},
    /* eta */
    {0x03b8, 113, 521},
    /* theta */
    {0x03b9, 105, 329},
    /* iota */
    {0x03ba, 107, 549},
    /* kappa */
    {0x03bb, 108, 549},
    /* lambda */
    {0x03bc, 109, 576},
    /* mu */
    {0x03bd, 110, 521},
    /* nu */
    {0x03be, 120, 493},
    /* xi */
    {0x03bf, 111, 549},
    /* omicron */
    {0x03c0, 112, 549},
    /* pi */
    {0x03c1, 114, 549},
    /* rho */
    {0x03c2, 86, 439},
    /* sigma1 */
    {0x03c3, 115, 603},
    /* sigma */
    {0x03c4, 116, 439},
    /* tau */
    {0x03c5, 117, 576},
    /* upsilon */
    {0x03c6, 102, 521},
    /* phi */
    {0x03c7, 99, 549},
    /* chi */
    {0x03c8, 121, 686},
    /* psi */
    {0x03c9, 119, 686},
    /* omega */
    {0x2190, 172, 987},
    /* arrowleft */
    {0x2191, 173, 603},
    /* arrowup */
    {0x2192, 174, 987},
    /* arrowright */
    {0x2193, 175, 603},
    /* arrowdown */
    {0x2202, 182, 494},
    /* partialdiff */
    {0x2207, 209, 713},
    /* gradient */
    {0x2212, 45, 549},
    /* minus */
    {0x221a, 214, 549},
    /* radical */
    {0x221e, 165, 713},
    /* infinity */
    {0x222b, 242, 274},
    /* integral */
    {0x2248, 187, 549},
    /* approxequal */
    {0x2260, 185, 549},
    /* notequal */
    {0x2264, 163, 549},
    /* lessequal */
    {0x2265, 179, 549},
    /* greaterequal */
};

/* Construct a printable character record and calculate its width. */
static PsChar character(uint32_t ch, PsStyle s, PsPage *page)
{
    PsChar c;
    size_t i;
    memset(&c, 0, sizeof c);
    c.style = s;
    c.hard = ch == '\n';
    c.tab = ch == '\t';
    c.space = ch == ' ';
    if (!c.hard && !c.tab) {
        for (i = 0; i < sizeof symbols / sizeof *symbols; i++)
            if (symbols[i].ch == ch) {
                c.style.font = 32;
                c.code = symbols[i].code;
                c.width = symbols[i].width*s.size / 1000;
                return c;
            }
        c.code = encode(ch, page);
        c.width = ps_width[s.font][c.code - 32] * s.size / 1000;
    }
    return c;
}

/* Emit a new PostScript page and initialise its layout state. */
static void begin_page(PsPage *page)
{
    if (page->active || page->region)
        return;
    page->pages++;
    page->active = 1;
    page->used = 0;
    page->page_note_count = 0;
    page->note_reserved = 0;
    page->font = -1;
    page->y = page->height - page->top;
    fprintf(page->out, "%%%%Page: %d %d\n%%%%BeginPageSetup\n<< /PageSize [%.3f %.3f] >> setpagedevice\n%%%%EndPageSetup\n",
        page->pages, page->pages, page->width, page->height);
    page->chapter_on_page=0;page->page_chapter=page->chapter;
}

/* Finish the current PostScript page. */
static void end_page(PsPage *page)
{
    if (page->region)
        return;
    if (page->active) {
        furniture_draw(page, &page->header, 0);
        furniture_draw(page, &page->footer, 1);
        draw_footnotes(page);
        fputs("showpage\n", page->out);
    }
    page->active = 0;
}

/* Emit a font selection when it differs from the active font. */
static void font_select(PsPage *page, PsStyle style)
{
    if (page->font != style.font || page->size != style.size) {
        fprintf(page->out, "RW%d %.3f scalefont setfont\n", style.font, style.size);
        page->font = style.font;
        page->size = style.size;
    }
}

/* Emit a safely escaped byte in a PostScript string. */
static void ps_byte(FILE *out, unsigned char c)
{
    if (c == '(' || c == ')' || c == '\\')
        fprintf(out, "\\%c", c);
    else if (c < 32 || c > 126)
        fprintf(out, "\\%03o", (unsigned) c);
    else
        fputc(c, out);
}

/* Compare two printable character styles. */
static int same_style(PsStyle style, PsStyle b)
{
    return style.font == b.font && style.size == b.size && style.rise == b.rise && style.underline == b.underline &&
        style.strike == b.strike && style.r == b.r && style.g == b.g
        && style.b == b.b;
}

/* Tabs use fixed 36-point stops relative to the line's text origin. */
static double advance(PsChar character, double x)
{
    return character.tab && character.width <= 0 ? 36 *(1 + (long)(x / 36)) - x : character.width;
}

/* Share baseline and height calculations between measurement and drawing.
 * Raised or lowered runs may extend beyond the normal line box. */
static void line_extents(PsChar *chars, size_t a, size_t z, double base, double *asc, double *desc)
{
    size_t i;
    *asc = base*.82;
    *desc = base*.18;
    for (i = a; i < z; i++) {
        PsStyle s = chars[i].style;
        double up = s.size*.82 + s.rise, down = s.size*.18 - s.rise;
        if (up > *asc)
            *asc = up;
        if (down > *desc)
            *desc = down;
    }
}

/* Position and emit a line of proportional text. */
static void draw_line(PsPage *page, PsChar *character, size_t a, size_t z,
    double left, double right, int align, int justify,
    double base_size, double line_spacing, int percent)
{
    size_t i, j;
    double w = 0, max, asc, desc, h, x, origin, y, extra = 0, run;
    int spaces = 0, tabs = 0;
    PsStyle s;
    for (i = a; i < z; i++) {
        w += advance(character[i], w);
        if (character[i].space)
            spaces++;
        if (character[i].tab)
            tabs++;
    }
    line_extents(character, a, z, base_size, &asc, &desc);
    max = asc + desc;
    h = percent ? max * line_spacing / 100 : line_spacing;
    if (h < max)
        h = max;
    if (!page->region)
        prepare_line(page, character, a, z, h);
    if (w > right - left)
        page->warnings |= PS_WARN_LAYOUT;
    if (page->measure) {
        page->y -= h;
        page->used = 1;
        return;
    }
    x = left;
    if (w < right - left) {
        if (align == 1)
            x += (right - left - w) / 2;
        else if (align == 2)
            x += right - left - w;
        else if (align == 3 && justify && spaces && !tabs)
            extra = (right - left - w) / spaces;
    }
    origin = x;
    y = page->y - asc;
    for (i = a; i < z;) {
        if (character[i].tab) {
            double gap = advance(character[i], x - origin);
            int leader = character[i].leader;
            s = character[i].style;
            if (leader && gap > 2) {
                font_select(page, s);
                fprintf(page->out, "%.3f %.3f %.3f setrgbcolor\n", s.r, s.g, s.b);
                if (leader == '_')
                    fprintf(page->out, "newpath %.3f %.3f moveto %.3f 0 rlineto .5 setlinewidth stroke\n",
                        x + 1, y - s.size*.12, gap - 2);
                else {
                    double step = ps_width[s.font][leader - 32] * s.size / 1000;
                    int n = step > 0 ? (int)((gap - 2) / step) : 0;
                    if (n > 0 && n < 10000) {
                        fprintf(page->out, "%.3f %.3f moveto (", x + 1, y);
                        while (n--)
                            ps_byte(page->out, (unsigned char) leader);
                        fputs(") show\n", page->out);
                    }
                }
            }
            x += gap;
            i++;
            continue;
        }
        s = character[i].style;
        if(character[i].page_ref) {
            font_select(page,s);
            fprintf(page->out,"%.3f %.3f %.3f setrgbcolor\n%.3f %.3f moveto (",s.r,s.g,s.b,x,y+s.rise);
            if(character[i].page_ref>0) fprintf(page->out,"%d",character[i].page_ref);
            else fputs("?",page->out);
            fputs(") show\n",page->out);
            x+=character[i].width;i++;continue;
        }
        j = i;
        run = 0;
        /* With justification, split at spaces so extra advances are explicit. */
        while (j < z && !character[j].tab && !character[j].page_ref && same_style(character[j].style, s)) {
            run += character[j].width;
            j++;
            if (extra && character[j - 1].space)
                break;
        }
        font_select(page, s);
        fprintf(page->out, "%.3f %.3f %.3f setrgbcolor\n%.3f %.3f moveto (", s.r, s.g, s.b, x, y + s.rise);
        {
            size_t k;
            for (k = i; k < j; k++)
                ps_byte(page->out, character[k].code);
        }
        fputs(") show\n", page->out);
        if (s.underline)
            fprintf(page->out, "newpath %.3f %.3f moveto %.3f 0 rlineto %.3f setlinewidth stroke\n", x,
                y + s.rise - s.size * .12,
                run, s.size * .05);
        if (s.strike)
            fprintf(page->out, "newpath %.3f %.3f moveto %.3f 0 rlineto %.3f setlinewidth stroke\n", x,
                y + s.rise + s.size * .27,
                run, s.size * .05);
        x += run + (extra && character[j - 1].space ? extra : 0);
        i = j;
    }
    page->y -= h;
    page->used = 1;
}

/* A paragraph plan is local to one paragraph (or bounded lookahead).
 * Line metrics and character ranges are shared by measurement and painting. */
typedef struct {
    size_t a, z;
    double left, max, ascent, height, notes;
    int justify;
} PsLine;

typedef struct {
    PsChar *c;
    PsLine *line;
    size_t n, cap, lines, linecap;
    PsStyle base;
    TabSet tabs;
    double left, right, first, top, bottom, spacing;
    int align, percent, before, after, keep, next, orphans, widows;
} PsParagraph;

static int page_break(Doc *doc, Block *block, int id, PsPage *page)
{
    Resolved r = style_resolve(doc, block, 0, id);
    if (r.value && !strcmp(r.value, "page"))
        return 1;
    if (r.value && strcmp(r.value, "auto") && (strcmp(r.value,"column") || !page->column_mode))
        page->warnings |= PS_WARN_STYLE;
    return 0;
}

static int keep_property(Doc *doc, Block *block, int id, int fallback, PsPage *page)
{
    Resolved r = style_resolve(doc, block, 0, id);
    if (!r.value)
        return fallback;
    if (!strcmp(r.value, "always"))
        return 1;
    if (strcmp(r.value, "auto"))
        page->warnings |= PS_WARN_STYLE;
    return 0;
}

static int line_minimum(Doc *doc, Block *block, int id, PsPage *page)
{
    Resolved r = style_resolve(doc, block, 0, id);
    if (r.value) {
        if (style_value_valid(id, r.value))
            return atoi(r.value);
        page->warnings |= PS_WARN_STYLE;
    }
    return doc->plain ? 1 : 2;
}

/* Avoid assuming a projected note's placeholder is as long as its
 * printed reference (which may have several decimal digits). */
static void para_char(PsParagraph *para, PsChar c)
{
    if (para->n == para->cap) {
        para->cap *= 2;
        para->c = xrealloc(para->c, para->cap * sizeof *para->c);
    }
    para->c[para->n++] = c;
}

static void para_line(PsParagraph *para, PsPage *page,
    size_t a, size_t z, double left, int justify)
{
    PsLine *line;
    size_t i;
    if (para->lines == para->linecap) {
        para->linecap = para->linecap ? para->linecap * 2 : 16;
        para->line = xrealloc(para->line, para->linecap * sizeof *para->line);
    }
    line = &para->line[para->lines++];
    line->a = a;
    line->z = z;
    line->left = left;
    line->justify = justify;
    line_extents(para->c, a, z, para->base.size, &line->ascent, &line->max);
    line->max += line->ascent;
    line->notes = 0;
    for (i = a; i < z; i++) {
        PsChar *c = &para->c[i];
        if (c->note) {
            PsNote *note = &page->notes[c->note - 1];
            if (!note->placed && !note->endnote)
                line->notes += note->height;
        }
    }
    line->height = para->percent ? line->max * para->spacing / 100 : para->spacing;
    if (line->height < line->max)
        line->height = line->max;
}

static void para_free(PsParagraph *para)
{
    free(para->c);
    free(para->line);
}

/* Resolve the tab field before wrapping. Stops are measured from the
 * paragraph margin, not from a first-line indent or the last tab. Right,
 * centre and decimal stops align the field ending at the next tab/break. */
static double tab_gap(PsParagraph *para, size_t at, double x, double avail, PsPage *page)
{
    PsChar *c = &para->c[at];
    double field = 0, before_dot = -1, before_comma = -1, align, target, gap;
    size_t i;
    c->leader = 0;
    for (i = at + 1; i < para->n && !para->c[i].hard && !para->c[i].tab; i++) {
        if (para->c[i].code == '.' && before_dot < 0)
            before_dot = field;
        if (para->c[i].code == ',' && before_comma < 0)
            before_comma = field;
        field += para->c[i].width;
    }
    for (i = 0; i < para->tabs.count; i++) {
        TabStop *t = &para->tabs.stop[i];
        if (t->position <= x + .00001)
            continue;
        align = 0;
        if (t->kind == 'R')
            align = field;
        else if (t->kind == 'C')
            align = field / 2;
        else if (t->kind == 'D') {
            align = t->decimal == ',' ? before_comma : before_dot;
            if (align < 0)
                align = field;
        }
        target = t->position - align;
        if (target <= x + .00001)
            continue;
        gap = target - x;
        /* A right/centre/decimal field too wide to fit can still wrap.
         * Use the stop as an ordinary left tab in that case. */
        if (t->kind != 'L' && gap + field > avail + .00001) {
            gap = t->position - x;
            page->warnings |= PS_WARN_STYLE;
        }
        c->leader = t->leader;
        return gap;
    }
    target = para->tabs.count ? para->tabs.stop[para->tabs.count - 1].position : 0;
    if (target > x)
        target = x;
    return target + para->tabs.interval *(1 + (long)((x - target) / para->tabs.interval)) - x;
}

/* Word wrap on spaces, falling back to character boundaries. The same
 * plan is used in cells, in body paragraphs and during keep-next lookahead. */
static void para_plan(Doc *doc, Block *block, PsPage *p, PsParagraph *para)
{
    PsStyle s;
    size_t i, a, z, break_at;
    unsigned path = (unsigned) - 1;
    double w, avail, dx;
    int valid, first_line = 1;
    Resolved resolved;
    memset(para, 0, sizeof *para);
    para->base = s = char_style(doc, block, 0, p);
    para->align = block_align(doc, block);
    para->left = p->left + margin(doc, block, P_LEFT, 0, p);
    para->right = p->width - p->right - margin(doc, block, P_RIGHT, 0, p);
    para->first = margin(doc, block, P_FIRST, 0, p);
    para->top = margin(doc, block, P_TOP, 0, p);
    para->bottom = margin(doc, block, P_BOTTOM, doc->plain ? 0 : 6, p);
    if (para->top < 0)
        para->top = 0;
    if (para->bottom < 0)
        para->bottom = 0;
    if (block->list != NO_NODE) {
        para->left += LIST_STEP_PT *(block->list_level > 0 ? block->list_level : 1);
        para->first = 0;
        if (para->align != 0) {
            para->align = 0;
            p->warnings |= PS_WARN_LAYOUT;
        }
    }
    if (para->left < p->left - (p->region ? 0 : 36))
        para->left = p->left - (p->region ? 0 : 36);
    if (para->right > p->width - (p->region ? p->right : 0))
        para->right = p->width - (p->region ? p->right : 0);
    if (para->right - para->left < 12) {
        para->left = p->left;
        para->right = p->width - p->right;
        p->warnings |= PS_WARN_LAYOUT;
    }
    if (para->first < (p->region ? p->left - para->left : -36) ||
        para->right - para->left - para->first < 12) {
        para->first = 0;
        p->warnings |= PS_WARN_LAYOUT;
    }
    resolved = style_resolve(doc, block, 0, P_LINE);
    para->spacing = 120;
    para->percent = 1;
    if (resolved.value && strcmp(resolved.value, "normal")) {
        char *end;
        double v = strtod(resolved.value, &end);
        if (end != resolved.value && !strcmp(end, "%") && isfinite(v) && v >= 50 && v <= 500)
            para->spacing = v;
        else {
            v = length(resolved.value, 0, &valid);
            if (valid && v > 0 && v <= 500) {
                para->spacing = v;
                para->percent = 0;
            } else
                p->warnings |= PS_WARN_STYLE;
        }
    }
    resolved = style_resolve(doc, block, 0, P_TABS);
    if (!tabs_parse(resolved.value, &para->tabs)) {
        tabs_parse(NULL, &para->tabs);
        p->warnings |= PS_WARN_STYLE;
    }
    resolved = style_resolve(doc, block, 0, P_TAB_DISTANCE);
    if (resolved.value) {
        double distance = length(resolved.value, 36, &valid);
        if (valid && distance >= 1 && distance <= 10000)
            para->tabs.interval = distance;
        else
            p->warnings |= PS_WARN_STYLE;
    }
    para->before = page_break(doc, block, P_BREAK, p);
    para->after = page_break(doc, block, P_BREAK_AFTER, p);
    para->keep = keep_property(doc, block, P_KEEP_TOGETHER, block->heading != 0, p);
    para->next = keep_property(doc, block, P_KEEP_NEXT, block->heading != 0, p);
    para->orphans = line_minimum(doc, block, P_ORPHANS, p);
    para->widows = line_minimum(doc, block, P_WIDOWS, p);
    para->cap = block->n + 1 + (block->outline_label ? strlen(block->outline_label) + 1 : 0);
    para->c = xmalloc(para->cap * sizeof *para->c);
    if (block->outline_label) {
        const char *q;
        for (q = block->outline_label; *q; q++)
            para_char(para, character((unsigned char)*q, para->base, p));
        para_char(para, character(' ', para->base, p));
    }
    for (i = 0; i < block->n; i++) {
        unsigned atom;
        int note;
        if (block->g[i].path != path) {
            path = block->g[i].path;
            s = path ? char_style(doc, block, path, p) : para->base;
        }
        atom = path_atom(doc, path);
        note = atom && p->note_map ? p->note_map[atom] : 0;
        if (note) {
            char number[32];
            size_t j;
            PsStyle small = s;
            small.size *= .8;
            snprintf(number, sizeof number, "[%d]", note);
            for (j = 0; number[j]; j++) {
                PsChar ch = character((unsigned char) number[j], small, p);
                if (!j)
                    ch.note = note;
                para_char(para, ch);
            }
            while (i + 1 < block->n && path_atom(doc, block->g[i + 1].path) == atom)
                i++;
            continue;
        }
        if (atom && (doc->paths[atom].atom == ATOM_BOOKMARK ||
            doc->paths[atom].atom == ATOM_FIELD || doc->paths[atom].atom == ATOM_SEQUENCE)) {
            size_t node=doc_atom_node(doc,block,atom);
            Buf cached={0};
            const char *format=node==NO_NODE?NULL:xml_attr(&doc->tree->n[node],PS_TXT("reference-format"));
            if(format && !strcmp(format,"page") && doc->paths[atom].atom==ATOM_FIELD) {
                size_t target=fields_ref_target(doc->tree,node);
                PsChar ref=character('?',s,p);
                while(target!=NO_NODE && doc->tree->n[target].block==NO_NODE)
                    target=doc->tree->n[target].parent;
                ref.page_ref=-1;
                if(target!=NO_NODE && doc->tree->n[target].block<doc->n && p->page_numbers &&
                    p->page_numbers[doc->tree->n[target].block])
                    ref.page_ref=p->page_numbers[doc->tree->n[target].block];
                ref.width=character('0',s,p).width*5;
                para_char(para,ref);
            } else if (doc->paths[atom].atom != ATOM_BOOKMARK && node != NO_NODE &&
                fields_cached(doc->tree,node,&cached)) {
                size_t at=0;
                while(at<cached.n)
                    para_char(para,character(utfget(cached.s,cached.n,&at),s,p));
            }
            free(cached.s);
            while(i+1<block->n && path_atom(doc,block->g[i+1].path)==atom) i++;
            continue;
        }
        if (atom && doc->paths[atom].atom != ATOM_LINK)
            p->warnings |= PS_WARN_OBJECT;
        para_char(para, character(block->g[i].ch, s, p));
    }
    if (block->ro && !block->inline_edit)
        p->warnings |= PS_WARN_OBJECT;
    if (block->table != NO_NODE && !p->region)
        p->warnings |= PS_WARN_TABLE;
    a = 0;
    do {
        double left = para->left + (first_line ? para->first : 0);
        avail = para->right - left;
        w = 0;
        break_at = NO_NODE;
        z = a;
        while (z < para->n && !para->c[z].hard) {
            if (para->c[z].tab) {
                dx = tab_gap(para, z, left - para->left + w, avail - w, p);
                if (z == a && dx >= avail) {
                    dx = avail > 12 ? 12 : avail / 2;
                    para->c[z].leader = 0;
                    p->warnings |= PS_WARN_STYLE;
                }
                para->c[z].width = dx;
            } else
                dx = para->c[z].width;
            if (w + dx > avail && z > a) {
                if (break_at != NO_NODE && break_at > a)
                    z = break_at;
                break;
            }
            w += dx;
            if (para->c[z].space)
                break_at = z + 1;
            z++;
        }
        i = z;
        while (i > a && para->c[i - 1].space && z < para->n && !para->c[z].hard)
            i--;
        para_line(para, p, a, i, left, z < para->n && !para->c[z].hard);
        first_line = 0;
        if (z == para->n)
            break;
        if (para->c[z].hard) {
            a = z + 1;
            if (a == para->n) {
                para_line(para, p, a, a, para->left, 0);
                break;
            }
        } else
            a = z;
    } while (a <= para->n);
}

static void para_need(const PsParagraph *para, size_t count, double *height, double *notes)
{
    size_t i;
    for (i = 0; i < count; i++) {
        *height += para->line[i].height;
        *notes += para->line[i].notes;
    }
}

static double note_space(double notes, int has_notes)
{
    return notes > 0 ? notes + (has_notes ? 0 : 8) : 0;
}

/* Determine the shortest legal first fragment of the next paragraph.
 * Keep chains include the first row group of a following table or an
 * entire standalone picture. Explicit page breaks take precedence. */
static int following_need(Doc *doc, Block *block, PsPage *page,
    double *height, double *notes)
{
    size_t pos = block - doc->b + 1, frame, count;
    int depth, found = 0;
    for (depth = 0; depth < 16; depth++) {
        PsParagraph next;
        Block *b;
        while (pos < doc->n && (doc->b[pos].hidden || doc->b[pos].invisible))
            pos++;
        if (pos == doc->n)
            return found;
        b = &doc->b[pos++];
        if (b->table != NO_NODE) {
            PsPage probe = *page;
            size_t z = pos;
            double h = 0;
            while (z < doc->n && doc->b[z].table == b->table)
                z++;
            if (print_table(doc, &probe, pos - 1, z, &h)) {
                *height += h;
                return 1;
            }
            return found;
        }
        if (psimage_candidate(doc, b, &frame) != NO_NODE) {
            PsPage probe = *page;
            double h = 0;
            if (picture(doc, b, &probe, &h)) {
                *height += h;
                return 1;
            }
            return found;
        }
        para_plan(doc, b, page, &next);
        if (next.before) {
            para_free(&next);
            return found;
        }
        found = 1;
        *height += next.top;
        count = next.keep || next.next ? next.lines : (size_t) next.orphans;
        if (count > next.lines || next.lines - count < (size_t) next.widows)
            count = next.lines;
        para_need(&next, count, height, notes);
        if (!next.next || next.after) {
            para_free(&next);
            return 1;
        }
        *height += next.bottom;
        para_free(&next);
    }
    page->warnings |= PS_WARN_PAGINATION;
    return 1;
}

/* Find how many consecutive lines fit, including new footnote reservation.
 * The eventual prepare_line call still owns and commits note placement. */
static size_t para_fit(const PsParagraph *para, size_t start, PsPage *page, double room)
{
    size_t i;
    double height = 0, notes = 0;
    for (i = start; i < para->lines; i++) {
        height += para->line[i].height;
        notes += para->line[i].notes;
        if (height + note_space(notes, page->page_note_count != 0) > room + .000001)
            break;
    }
    return i - start;
}

static void para_paint_line(Block *block, PsPage *p, const PsParagraph *para, size_t i)
{
    const PsLine *line = &para->line[i];
    if (!i && !p->region && p->counting && p->page_numbers) {
        prepare_line(p, para->c, line->a, line->z, line->height);
        p->page_numbers[block - p->doc->b] = p->pages;
    }
    if(!i && block->heading==1 && block->table==NO_NODE) {
        p->chapter=block;
        if(!p->chapter_on_page) {p->page_chapter=block;p->chapter_on_page=1;}
    }
    if (!i && block->list != NO_NODE && block->list_first) {
        PsChar mark[32];
        char label[32];
        size_t m = 0, k;
        double mw = 0;
        if (!p->region)
            prepare_line(p, para->c, line->a, line->z, line->height);
        if (block->list_ordered) {
            snprintf(label, sizeof label, "%d.", block->list_number);
            for (k = 0; label[k]; k++)
                mark[m++] = character((unsigned char) label[k], para->base, p);
        } else
            mark[m++] = character(0x2022, para->base, p);
        for (k = 0; k < m; k++)
            mw += mark[k].width;
        if (!p->measure) {
            font_select(p, para->base);
            fprintf(p->out, "%.3f %.3f %.3f setrgbcolor\n%.3f %.3f moveto (",
                para->base.r, para->base.g, para->base.b,
                para->left - mw - LIST_GAP_PT, p->y - line->ascent);
            for (k = 0; k < m; k++)
                ps_byte(p->out, mark[k].code);
            fputs(") show\n", p->out);
        }
    }
    draw_line(p, para->c, line->a, line->z, line->left, para->right,
        para->align, line->justify, para->base.size, para->spacing, para->percent);
}

/* Choose page-sized fragments before painting. A constraint that cannot
 * fit on an empty page is relaxed, not allowed to cause an endless break. */
static void paragraph(Doc *doc, Block *block, PsPage *p)
{
    PsParagraph para;
    size_t start = 0, fit, i, remaining, minimum;
    double full = p->height - p->top - p->bottom, height = 0, notes = 0;
    double top, needed;
    para_plan(doc, block, p, &para);
    if (p->region) {
        if (para.before || para.after)
            p->warnings |= PS_WARN_LAYOUT;
        if (p->used)
            p->y -= para.top;
        for (i = 0; i < para.lines; i++)
            para_paint_line(block, p, &para, i);
        p->y -= para.bottom;
        para_free(&para);
        return;
    }
    if (para.before && p->active && p->used)
        end_page(p);
    begin_page(p);
    /* Headings and explicit keep-together paragraphs move as one unit
     * whenever possible. A keep-next chain includes the first legal
     * fragment of the following text/table, or a complete image. */
    if (para.keep || (para.next && !para.after && block->table == NO_NODE)) {
        int following = 0;
        para_need(&para, para.lines, &height, &notes);
        if (para.next && !para.after && block->table == NO_NODE) {
            double h = 0, n = 0;
            following = following_need(doc, block, p, &h, &n);
            if (following) {
                if (height + para.bottom + h + note_space(notes + n, 0) <= full) {
                    height += para.bottom + h;
                    notes += n;
                } else
                    p->warnings |= PS_WARN_PAGINATION;
            }
        }
        needed = height + note_space(notes, 0);
        if (needed <= full && (para.keep || following)) {
            if (p->used && p->y - body_bottom(p) < para.top + height +
                note_space(notes, p->page_note_count != 0)) {
                end_page(p);
                begin_page(p);
            }
        } else if (para.keep && needed > full)
            p->warnings |= PS_WARN_PAGINATION;
    }
    while (start < para.lines) {
        top = !start && p->used ? para.top : 0;
        remaining = para.lines - start;
        fit = para_fit(&para, start, p, p->y - body_bottom(p) - top);
        minimum = (size_t) para.orphans;
        if (start && (size_t) para.widows > minimum)
            minimum = (size_t) para.widows;
        if (fit < remaining) {
            size_t allowed = remaining > (size_t) para.widows ?
                remaining - para.widows : 0;
            if (fit > allowed && allowed >= minimum)
                fit = allowed;
            if (fit < minimum || remaining - fit < (size_t) para.widows) {
                if (p->used) {
                    end_page(p);
                    begin_page(p);
                    continue;
                }
                p->warnings |= PS_WARN_PAGINATION;
            }
            if (!fit)
                fit = 1;
            /* huge line/note: prepare_line issues the warning */
        }
        p->y -= top;
        for (i = start; i < start + fit; i++)
            para_paint_line(block, p, &para, i);
        start += fit;
        if (start < para.lines) {
            end_page(p);
            begin_page(p);
        }
    }
    p->y -= para.bottom;
    if (para.after)
        end_page(p);
    para_free(&para);
}

/* Wrap note text with the same metric and line renderer as the body. Note
 * text deliberately has a single type size; explicit paragraph breaks are
 * preserved. The supplied page can be either a real page or a local region. */
static void note_flow(PsPage *page, const PsNote *note)
{
    size_t a = 0, z, i, last_space;
    double available = page->width - page->left - page->right;
    while (a < note->n) {
        double width = 0;
        z = a;
        last_space = NO_NODE;
        while (z < note->n && !note->chars[z].hard) {
            double dx = advance(note->chars[z], width);
            if (width + dx > available && z > a) {
                if (last_space != NO_NODE)
                    z = last_space;
                break;
            }
            width += dx;
            if (note->chars[z].space)
                last_space = z + 1;
            z++;
        }
        i = z;
        while (i > a && note->chars[i - 1].space)
            i--;
        draw_line(page, note->chars, a, i, page->left,
            page->width - page->right, 0, 0, 9, 120, 1);
        a = z < note->n && note->chars[z].hard ? z + 1 : z;
    }
    page->y -= 3;
}

/* Measuring and painting use the same nonpaginating region so reservation
 * is exactly the space that the footnote renderer will consume. */
static double note_region(PsPage *page, const PsNote *note, double top, int measure)
{
    PsPage region = *page;
    region.region = 1;
    region.measure = measure;
    region.font = -1;
    region.y = top;
    note_flow(&region, note);
    page->warnings |= region.warnings;
    return top - region.y;
}

/* Plain text subset of a note body. Unsupported markup is not silently
 * discarded: the caller retains the placeholder instead. */
static int note_text(XmlTree *tree, size_t node, Buf *out)
{
    XmlNode *n = &tree->n[node];
    size_t i;
    if (n->kind == XN_TEXT) {
        const char *p = n->value;
        if (n->truncated)
            return 0;
        for (; *p; p++) {
            if (strchr(" \t\r\n", *p)) {
                if (out->n && out->s[out->n - 1] != ' ' && out->s[out->n - 1] != '\n')
                    str(out, " ");
            } else
                add(out, p, 1);
            if (out->n > 16384)
                return 0;
        }
    } else if (tree_is(tree, node, PS_TXT("s"))) {
        const char *count = xml_attr(n, PS_TXT("c"));
        long spaces = 1;
        char *end;
        if (count) {
            spaces = strtol(count, &end, 10);
            if (*end || spaces < 1 || spaces > 4096)
                return 0;
        }
        while (spaces--)
            str(out, " ");
    } else if (tree_is(tree, node, PS_TXT("tab")))
        str(out, "\t");
    else if (tree_is(tree, node, PS_TXT("line-break")))
        str(out, "\n");
    else if (tree_is(tree, node, PS_TXT("span")) || tree_is(tree, node, PS_TXT("a"))) {
        for (i = n->first; i != NO_NODE; i = tree->n[i].next)
            if (!note_text(tree, i, out))
                return 0;
    } else if (n->kind != XN_COMMENT && n->kind != XN_PI)
        return 0;
    return out->n <= 16384;
}

/* Index direct, immutable note atoms once, before painting any pages.
 * References inside table cells are intentionally deferred to endnotes. */
static void collect_notes(Doc *doc, PsPage *page)
{
    size_t i, j, node, body, p, child, offset, total = 0;
    unsigned atom;
    XmlTree *tree = doc->tree;
    if (!tree)
        return;
    page->note_map = xmalloc(doc->np * sizeof *page->note_map);
    memset(page->note_map, 0, doc->np * sizeof *page->note_map);
    for (i = 0; i < doc->n; i++) {
        Block *block = &doc->b[i];
        if (block->hidden || block->invisible)
            continue;
        for (j = 0; j < block->n; j++) {
            Buf text = {0};
            PsNote note;
            PsStyle style;
            int valid = 1, paragraphs = 0, kind;
            atom = path_atom(doc, block->g[j].path);
            if (!atom || page->note_map[atom] ||
                (doc->paths[atom].atom != ATOM_FOOTNOTE && doc->paths[atom].atom != ATOM_ENDNOTE))
                continue;
            kind = doc->paths[atom].atom;
            node = doc_atom_node(doc, block, atom);
            if (node == NO_NODE)
                continue;
            body = NO_NODE;
            for (p = tree->n[node].first; p != NO_NODE; p = tree->n[p].next)
                if (tree_is(tree, p, PS_TXT("note-body"))) {
                    if (body != NO_NODE)
                        valid = 0;
                    body = p;
                }
            if (!valid || body == NO_NODE)
                continue;
            fmt(&text, "[%lu] ", (unsigned long) page->note_count + 1);
            for (p = tree->n[body].first; p != NO_NODE; p = tree->n[p].next) {
                if (tree->n[p].kind != XN_ELEMENT)
                    continue;
                if (!tree_is(tree, p, PS_TXT("p"))) {
                    valid = 0;
                    break;
                }
                if (paragraphs++)
                    str(&text, "\n");
                for (child = tree->n[p].first; child != NO_NODE; child = tree->n[child].next)
                    if (!note_text(tree, child, &text)) {
                        valid = 0;
                        break;
                    }
                if (!valid)
                    break;
            }
            if (!valid || !paragraphs || text.n > 65536u - total) {
                free(text.s);
                continue;
            }
            total += text.n;
            memset(&note, 0, sizeof note);
            memset(&style, 0, sizeof style);
            style.font = 8;
            style.size = 9;
            note.chars = xmalloc((text.n + 1) * sizeof *note.chars);
            offset = 0;
            while (offset < text.n)
                note.chars[note.n++] = character(utfget(text.s, text.n, &offset), style, page);
            free(text.s);
            note.endnote = kind == ATOM_ENDNOTE;
            note.height = note_region(page, &note, 0, 1);
            if (!note.endnote && (block->table != NO_NODE ||
                    note.height + 8 > (page->height - page->top - page->bottom) / 2)) {
                note.endnote = 1;
                page->warnings |= PS_WARN_NOTE_FALLBACK;
            }
            if (page->note_count == page->note_cap) {
                page->note_cap = page->note_cap ? page->note_cap * 2 : 16;
                page->notes = xrealloc(page->notes, page->note_cap * sizeof *page->notes);
            }
            page->notes[page->note_count++] = note;
            page->note_map[atom] = (int) page->note_count;
            page->warnings |= PS_WARN_NOTES;
        }
    }
    if (page->note_count)
        page->page_notes = xmalloc(page->note_count * sizeof *page->page_notes);
}

/* Additional space required by the references on one body line. Each
 * immutable note atom has exactly one generated reference. */
static double pending_notes(PsPage *page, PsChar *chars, size_t a, size_t z)
{
    double extra = 0;
    size_t i;
    for (i = a; i < z; i++)
        if (chars[i].note) {
            PsNote *note = &page->notes[chars[i].note - 1];
            if (!note->endnote && !note->placed)
                extra += note->height;
        }
    if (extra && !page->page_note_count)
        extra += 8;
    return extra;
}

/* Decide the page before emitting either a list label or its first line.
 * If a line plus its notes cannot fit even on a fresh page, put those
 * notes at the end of the document rather than overlap body content. */
static void prepare_line(PsPage *page, PsChar *chars, size_t a, size_t z, double height)
{
    double extra;
    size_t i;
    begin_page(page);
    extra = pending_notes(page, chars, a, z);
    if (page->used && page->y - height - extra < body_bottom(page)) {
        end_page(page);
        begin_page(page);
        extra = pending_notes(page, chars, a, z);
    }
    if (extra && page->y - height - extra < body_bottom(page)) {
        for (i = a; i < z; i++)
            if (chars[i].note) {
                PsNote *note = &page->notes[chars[i].note - 1];
                if (!note->placed)
                    note->endnote = 1;
            }
        extra = 0;
        page->warnings |= PS_WARN_NOTE_FALLBACK;
    }
    for (i = a; i < z; i++)
        if (chars[i].note) {
            PsNote *note = &page->notes[chars[i].note - 1];
            if (!note->endnote && !note->placed) {
                note->placed = 1;
                page->page_notes[page->page_note_count++] = chars[i].note;
            }
        }
    page->note_reserved += extra;
    if (page->y - height < body_bottom(page))
        page->warnings |= PS_WARN_LAYOUT;
}

/* Paint the page's reserved notes immediately before showpage. */
static void draw_footnotes(PsPage *page)
{
    double top;
    size_t i;
    if (!page->page_note_count)
        return;
    top = body_bottom(page) - 8;
    fprintf(page->out, "%%%%OddtextFootnotes: %lu\ngsave 0 setgray .5 setlinewidth newpath %.3f %.3f moveto 72 0 rlineto stroke grestore\n",
        (unsigned long) page->page_note_count, page->left, top + 4);
    for (i = 0; i < page->page_note_count; i++) {
        PsNote *note = &page->notes[page->page_notes[i] - 1];
        top -= note_region(page, note, top, 0);
    }
    page->font = -1;
}

/* Endnotes and notes that could not safely fit below their references use
 * a separate, normally paginated section, never an unbounded footer. */
static void draw_endnotes(PsPage *page)
{
    size_t i, j;
    int heading = 0;
    for (i = 0; i < page->note_count; i++) {
        PsNote *note = &page->notes[i];
        if (!note->endnote && note->placed)
            continue;
        if (!note->placed && !note->endnote)
            page->warnings |= PS_WARN_NOTE_FALLBACK;
        if (!heading) {
            PsStyle style;
            PsChar chars[5];
            const char *title = "Notes";
            end_page(page);
            begin_page(page);
            fputs("%%OddtextEndnotes\n", page->out);
            memset(&style, 0, sizeof style);
            style.font = 9;
            style.size = 12;
            for (j = 0; j < 5; j++)
                chars[j] = character((unsigned char) title[j], style, page);
            draw_line(page, chars, 0, 5, page->left, page->width - page->right, 0, 0, 12, 120, 1);
            page->y -= 6;
            heading = 1;
        }
        note_flow(page, note);
    }
}

/* Extract simple page furniture, retaining page-number fields as tokens.
 * Rich spans and unsupported fields are approximated, never edited. */
static void furniture_text(XmlTree *tree, size_t node, PsFurniture *furniture,
    PsPage *page)
{
    XmlNode *n = &tree->n[node];
    Glyph glyph;
    size_t i = 0, child, bytes;
    const char *value;
    long count;
    glyph.path = 0;
    if (n->kind == XN_TEXT && n->value) {
        bytes = strlen(n->value);
        while (i < bytes) {
            glyph.ch = utfget(n->value, bytes, &i);
            if (glyph.ch == '\n' || glyph.ch == '\r' || glyph.ch == '\t')
                glyph.ch = ' ';
            glyph_insert(&furniture->block, furniture->block.n, &glyph, 1);
        }
    } else if(tree_is(tree,node,PS_TXT("chapter"))) {
        const char *level=xml_attr(n,PS_TXT("outline-level"));
        value=xml_attr(n,PS_TXT("display"));
        if(level && !strcmp(level,"1") && value &&
            (!strcmp(value,"name") || !strcmp(value,"number") || !strcmp(value,"number-and-name"))) {
            glyph.ch=!strcmp(value,"name")?PS_CHAPTER_NAME:!strcmp(value,"number")?PS_CHAPTER_NUMBER:PS_CHAPTER_BOTH;
            glyph_insert(&furniture->block,furniture->block.n,&glyph,1);
        } else page->warnings|=PS_WARN_FURNITURE;
    } else if (tree_is(tree, node, PS_TXT("page-count"))) {
        glyph.ch=PS_PAGE_COUNT;
        glyph_insert(&furniture->block,furniture->block.n,&glyph,1);
        if((value=xml_attr(n,PS_STY("num-format"))) && strcmp(value,"1")) page->warnings|=PS_WARN_FURNITURE;
    } else if (tree_is(tree, node, PS_TXT("page-number"))) {
        glyph.ch = PS_PAGE_NUMBER;
        glyph_insert(&furniture->block, furniture->block.n, &glyph, 1);
        if (((value = xml_attr(n, PS_TXT("page-adjust"))) && strcmp(value, "0")) ||
            ((value = xml_attr(n, PS_TXT("select-page"))) && strcmp(value, "current")) ||
            ((value = xml_attr(n, PS_STY("num-format"))) && strcmp(value, "1")))
            page->warnings |= PS_WARN_FURNITURE;
    } else if (tree_is(tree, node, PS_TXT("s"))) {
        value = xml_attr(n, PS_TXT("c"));
        count = value ? strtol(value, NULL, 10) : 1;
        if (count < 1 || count > 1000) {
            count = 1;
            page->warnings |= PS_WARN_FURNITURE;
        }
        glyph.ch = ' ';
        while (count--)
            glyph_insert(&furniture->block, furniture->block.n, &glyph, 1);
    } else if (n->kind == XN_ELEMENT) {
        page->warnings |= PS_WARN_FURNITURE;
        if (tree_is(tree, node, PS_TXT("tab")) || tree_is(tree, node, PS_TXT("line-break"))) {
            glyph.ch = ' ';
            glyph_insert(&furniture->block, furniture->block.n, &glyph, 1);
        } else {
            for (child = n->first; child != NO_NODE; child = tree->n[child].next)
                furniture_text(tree, child, furniture, page);
        }
    }
}

/* Reserve space inside the physical margins for one paragraph of furniture. */
static void furniture_read(Doc *doc, XmlTree *tree, size_t node,
    PsFurniture *furniture, PsPage *page)
{
    size_t i, child, para = NO_NODE;
    const char *name;
    PsStyle style;
    if (furniture->present) {
        page->warnings |= PS_WARN_FURNITURE;
        return;
    }
    for (i = tree->n[node].first; i != NO_NODE; i = tree->n[i].next) {
        if (tree_is(tree, i, PS_TXT("p")) && para == NO_NODE)
            para = i;
        else if (tree->n[i].kind == XN_ELEMENT)
            page->warnings |= PS_WARN_FURNITURE;
    }
    if (para == NO_NODE)
        return;
    name = xml_attr(&tree->n[para], PS_TXT("style-name"));
    furniture->block.style = xs(name ? name : "");
    furniture->block.list = furniture->block.table = NO_NODE;
    furniture->present = 1;
    for (child = tree->n[para].first; child != NO_NODE; child = tree->n[child].next)
        furniture_text(tree, child, furniture, page);
    style = char_style(doc, &furniture->block, 0, page);
    furniture->reserve = style.size * 1.2 + 8;
}

/* Paint furniture without advancing the body's cursor or starting a page. */
static void furniture_draw(PsPage *page, PsFurniture *furniture, int footer)
{
    PsPage region;
    PsChar *chars;
    PsStyle style;
    size_t i, j = 0, k;
    char number[32];
    if (!furniture->present)
        return;
    region = *page;
    region.region = 1;
    region.font = -1;
    region.y = footer ? page->bottom - 8 : page->height - page->top + furniture->reserve;
    style = char_style(page->doc, &furniture->block, 0, &region);
    chars = xmalloc((furniture->block.n * (page->page_chapter?page->page_chapter->n+4096:24) + 1) * sizeof *chars);
    for (i = 0; i < furniture->block.n; i++) {
        uint32_t ch = furniture->block.g[i].ch;
        if (ch == PS_PAGE_NUMBER || ch == PS_PAGE_COUNT) {
            snprintf(number,sizeof number,"%d",ch==PS_PAGE_NUMBER?page->pages:page->total_pages);
            for (k = 0; number[k]; k++)
                chars[j++] = character((unsigned char) number[k], style, &region);
        } else if(ch>=PS_CHAPTER_NAME && ch<=PS_CHAPTER_BOTH) {
            Block *b=page->page_chapter;
            if(b) {
                Buf value={0};
                size_t at=0;
                if(ch!=PS_CHAPTER_NAME && b->outline_label) str(&value,b->outline_label);
                if(ch!=PS_CHAPTER_NUMBER) {
                    if(value.n) str(&value," ");
                    fields_block_text(page->doc,b,&value);
                }
                while(at<value.n) chars[j++]=character(utfget(value.s,value.n,&at),style,&region);
                free(value.s);
            }
        } else
            chars[j++] = character(ch, style, &region);
    }
    draw_line(&region, chars, 0, j, region.left, region.width - region.right,
        block_align(page->doc, &furniture->block), 0, style.size, 120, 1);
    page->warnings |= region.warnings;
    page->font = -1;
    free(chars);
}

/* A print-only cell plan. Source blocks remain in document order, whereas
 * the printed rectangles are positioned by logical grid coordinates. */
typedef struct {
    size_t first, last;
    double required, pad[4];
    /* left, right, top, bottom */
    const char *border[4], *background;
    int valign;
    /* top=0, middle=1, bottom=2 */
} PsCell;

/* Read table-family properties with inherited side-specific overrides.
 * Bound traversal in case of cyclic styles. */
static const char *table_property(Doc *doc, const XmlNode *node,
    const char *family, const char *element,
    const char *key, const char *shorthand)
{
    const char *name = xml_attr(node, PS_TABLE("style-name"));
    Style *s = name ? style_find(doc, name, family) : NULL;
    int depth;
    size_t i;
    for (depth = 0; depth < 32; depth++) {
        const char *fallback = NULL;
        if (!s)
            s = style_find(doc, "", family);
        if (!s)
            break;
        for (i = 0; i < s->nprop; i++) {
            Property *p = &s->prop[i];
            if (strcmp(p->element, element))
                continue;
            if (!strcmp(p->key, key))
                return p->value;
            if (shorthand && !strcmp(p->key, shorthand))
                fallback = p->value;
        }
        if (fallback)
            return fallback;
        if (!*s->name)
            break;
        s = s->parent && *s->parent ? style_find(doc, s->parent, family) : NULL;
    }
    return NULL;
}

static const char *cell_property(Doc *doc, const XmlNode *node,
    const char *key, const char *shorthand)
{
    return table_property(doc, node, "table-cell",
        PS_STY("table-cell-properties"), key, shorthand);
}

static double column_width(Doc *doc, const XmlNode *node, int *relative)
{
    const char *v = table_property(doc, node, "table-column",
        PS_STY("table-column-properties"), PS_STY("column-width"), NULL);
    double w = length(v, 0, NULL);
    char *end;
    *relative = 0;
    if (w > 0)
        return w;
    v = table_property(doc, node, "table-column",
        PS_STY("table-column-properties"), PS_STY("rel-column-width"), NULL);
    if (v) {
        w = strtod(v, &end);
        if (end != v && !strcmp(end, "*") && w > 0 && w <= 100000000) {
            *relative = 1;
            return w;
        }
    }
    return 0;
}

static int cell_rgb(const char *value, unsigned *rgb)
{
    size_t i;
    if (!value || strlen(value) != 7 || value[0] != '#')
        return 0;
    for (i = 1; i < 7; i++)
        if (!isxdigit((unsigned char) value[i]))
            return 0;
    return sscanf(value + 1, "%6x", rgb) == 1;
}

static void cell_color(FILE *out, unsigned rgb)
{
    fprintf(out, "%.3f %.3f %.3f setrgbcolor ",
        ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0,
        (rgb & 255) / 255.0);
}

/* Uniform default borders for unstyled cells, or explicit solid ODF
 * borders. Unsupported patterns are approximated and reported. */
static double cell_border(const char *value, unsigned *rgb, PsPage *page)
{
    char units[32], pattern[32], color[32], extra;
    double width;
    int valid;
    *rgb = 0;
    if (!value)
        return .5;
    if (!strcmp(value, "none") || !strcmp(value, "hidden"))
        return 0;
    if (sscanf(value, "%31s %31s %31s %c", units, pattern, color, &extra) == 3) {
        width = length(units, .5, &valid);
        if (valid && width >= 0 && width <= 20 && cell_rgb(color, rgb)) {
            if (strcmp(pattern, "solid"))
                page->warnings |= PS_WARN_STYLE;
            return width;
        }
    }
    page->warnings |= PS_WARN_STYLE;
    return .5;
}

static void cell_style(Doc *doc, PsPage *page, const XmlNode *node,
    PsCell *cell, double width)
{
    static const char *padding[] = {
        PS_FO("padding-left"),
        PS_FO("padding-right"),
        PS_FO("padding-top"),
        PS_FO("padding-bottom")
    };
    static const char *border[] = {
        PS_FO("border-left"),
        PS_FO("border-right"),
        PS_FO("border-top"),
        PS_FO("border-bottom")
    };
    int i, valid;
    for (i = 0; i < 4; i++) {
        const char *value = cell_property(doc, node, padding[i], PS_FO("padding"));
        cell->pad[i] = length(value, 4, &valid);
        if (value && (!valid || cell->pad[i] < 0 || cell->pad[i] > 100)) {
            cell->pad[i] = 4;
            page->warnings |= PS_WARN_STYLE;
        }
        cell->border[i] = cell_property(doc, node, border[i], PS_FO("border"));
    }
    if (width - cell->pad[0] - cell->pad[1] < 12) {
        cell->pad[0] = cell->pad[1] = 4;
        page->warnings |= PS_WARN_STYLE;
    }
    cell->background = cell_property(doc, node, PS_FO("background-color"), NULL);
    {
        const char *v = cell_property(doc, node, PS_STY("vertical-align"), NULL);
        cell->valign = 0;
        if (v && !strcmp(v, "middle"))
            cell->valign = 1;
        else if (v && !strcmp(v, "bottom"))
            cell->valign = 2;
        else if (v && strcmp(v, "top") && strcmp(v, "automatic"))
            page->warnings |= PS_WARN_STYLE;
    }
}

/* Use the existing paragraph engine in a bounded cell region. Measuring
 * and painting follow the same path, so their line heights agree. */
static double cell_layout(Doc *doc, PsPage *page, const PsCell *cell,
    double left, double right, double top, int measure)
{
    PsPage region = *page;
    size_t i;
    region.region = 1;
    region.measure = measure;
    region.font = -1;
    region.left = left + cell->pad[0];
    region.right = page->width - right + cell->pad[1];
    region.y = top - cell->pad[2];
    region.used = 0;
    for (i = cell->first; i < cell->last; i++)
        if (!doc->b[i].hidden && !doc->b[i].invisible)
            paragraph(doc, &doc->b[i], &region);
    page->warnings |= region.warnings;
    if (!measure)
        page->font = -1;
    return top - region.y + cell->pad[3];
}

/* Check all covered slots against their anchors. The small occupancy
 * array tracks the exclusive ending row of each active column span. */
static int cell_grid_valid(const TableMap *map)
{
    size_t i, j;
    int occupied[64] = {0};
    int k, start, end;
    for (i = 0; i < map->nr; i++) {
        const TableRow *row = &map->row[i];
        if (row->repeat != 1 || row->cols != map->cols)
            return 0;
        for (j = row->first; j < row->first + row->count; j++) {
            const TableCell *cell = &map->cell[j];
            start = cell->col - 1;
            if (cell->covered) {
                if (cell->rspan != 1 || cell->cspan != 1)
                    return 0;
                for (k = start; k < start + cell->repeat; k++)
                    if (occupied[k] <= (int) i)
                        return 0;
            } else {
                end = start + cell->cspan;
                if (cell->repeat != 1 || end > map->cols ||
                    i + cell->rspan > map->nr)
                    return 0;
                for (k = start; k < end; k++) {
                    if (occupied[k] > (int) i)
                        return 0;
                    occupied[k] = (int) i + cell->rspan;
                }
            }
        }
    }
    return 1;
}

/* Draw a cell's borders after all backgrounds and text have been emitted.
 * Equal borders use a rectangle; unequal borders use individual strokes. */
static void cell_edges(PsPage *page, const PsCell *cell,
    double left, double right, double top, double bottom)
{
    double w[4];
    unsigned rgb[4];
    int i, same = 1;
    for (i = 0; i < 4; i++) {
        w[i] = cell_border(cell->border[i], &rgb[i], page);
        if (i && (w[i] != w[0] || rgb[i] != rgb[0]))
            same = 0;
    }
    if (same) {
        if (w[0] > 0) {
            fputs("gsave ", page->out);
            cell_color(page->out, rgb[0]);
            fprintf(page->out, "%.3f setlinewidth %.3f %.3f %.3f %.3f rectstroke grestore\n",
                w[0], left, bottom, right - left, top - bottom);
        }
    } else {
        double x[] = {left, right, left, left}, y[] = {bottom, bottom, top, bottom};
        double dx[] = {0, 0, right - left, right - left}, dy[] = {top - bottom, top - bottom, 0, 0};
        for (i = 0; i < 4; i++)
            if (w[i] > 0) {
                fputs("gsave ", page->out);
                cell_color(page->out, rgb[i]);
                fprintf(page->out, "%.3f setlinewidth newpath %.3f %.3f moveto %.3f %.3f rlineto stroke grestore\n",
                    w[i], x[i], y[i], dx[i], dy[i]);
            }
    }
}

/* Paint a contiguous group of rows. No span may cross a group boundary.
 * Paint all fills before any strokes, to avoid hiding adjacent borders. */
static void table_paint(Doc *doc, PsPage *page, const TableMap *map,
    const PsCell *cells, const double *edges, const double *offset,
    size_t first, size_t last)
{
    size_t i, j;
    int pass;
    double origin = page->y + offset[first];
    for (pass = 0; pass < 3; pass++)
        for (i = first; i < last; i++) {
            const TableRow *row = &map->row[i];
            if (pass == 1)
                fprintf(page->out, "%%%%OddtextTableRow: %d\n", row->row);
            for (j = row->first; j < row->first + row->count; j++) {
                const TableCell *slot = &map->cell[j];
                const PsCell *cell = &cells[j];
                double left, right, top, bottom;
                unsigned rgb;
                if (slot->covered)
                    continue;
                left = edges[slot->col - 1];
                right = edges[slot->col - 1 + slot->cspan];
                top = origin - offset[i];
                bottom = origin - offset[i + slot->rspan];
                if (pass == 0) {
                    if (cell_rgb(cell->background, &rgb)) {
                        fputs("gsave ", page->out);
                        cell_color(page->out, rgb);
                        fprintf(page->out, "%.3f %.3f %.3f %.3f rectfill grestore\n",
                            left, bottom, right - left, top - bottom);
                    } else if (cell->background && strcmp(cell->background, "transparent"))
                        page->warnings |= PS_WARN_STYLE;
                } else if (pass == 1) {
                    double slack = top - bottom - cell->required;
                    if (slack > 0)
                        top -= slack * cell->valign / 2;
                    cell_layout(doc, page, cell, left, right, top, 0);
                } else
                    cell_edges(page, cell, left, right, top, bottom);
            }
        }
    page->y -= offset[last] - offset[first];
    page->used = 1;
}

/* Print merged grids with whole-row pagination. Vertical spans bind rows
 * into indivisible groups. Validate and measure the entire table before
 * painting, so a malformed/oversized grid can safely fall back to text. */
static int print_table(Doc *doc, PsPage *page, size_t a, size_t z, double *first_need)
{
    TableMap map;
    PsCell *cells = NULL;
    double *offset = NULL;
    size_t *group = NULL;
    size_t i, j, k, cursor, col_node, ncols = 0, end, headers = 0;
    double edges[65], widths[64], available, target, actual, h, maximum;
    double ml = 0, mr = 0;
    const char *align, *v;
    int ok = 0, rel, valid, flexible[64];
    double fixed = 0, weights = 0, weight_sum = 0;
    int weighted = 0, automatic[64];
    XmlTree *tree = doc->tree;
    size_t table = doc->b[a].table;
    if (!tree || table >= tree->count ||
        tree_ancestor(tree, tree->n[table].parent, PS_TABLE("table")) != NO_NODE ||
        !table_map_build(tree, table, &map))
        return 0;
    if (map.cols < 1 || map.cols > 64 || map.rows > 10000 ||
        map.nc > 65536 || !cell_grid_valid(&map))
        goto done;
    for (i = table + 1; i < tree->count && tree->n[i].start < tree->n[table].end; i++)
        if (tree_is(tree, i, PS_TABLE("table")))
            goto done;
    available = page->width - page->left - page->right;
    if (available / map.cols < 20)
        goto done;
    /* Table width and horizontal alignment are bounded by page margins. */
    align = table_property(doc, &tree->n[table], "table",
        PS_STY("table-properties"), PS_TABLE("align"), NULL);
    target = length(table_property(doc, &tree->n[table], "table",
            PS_STY("table-properties"), PS_STY("width"), NULL), 0, NULL);
    v = table_property(doc, &tree->n[table], "table",
        PS_STY("table-properties"), PS_STY("rel-width"), NULL);
    if (v) {
        char *end;
        double pct = strtod(v, &end);
        if (end != v && !strcmp(end, "%") && pct > 0 && pct <= 100)
            target = available * pct / 100;
        else
            page->warnings |= PS_WARN_STYLE;
    }
    if (align && !strcmp(align, "margins")) {
        ml = length(table_property(doc, &tree->n[table], "table",
                PS_STY("table-properties"), PS_FO("margin-left"), NULL), 0, NULL);
        mr = length(table_property(doc, &tree->n[table], "table",
                PS_STY("table-properties"), PS_FO("margin-right"), NULL), 0, NULL);
        if (ml < 0 || mr < 0 || ml + mr >= available) {
            ml = mr = 0;
            page->warnings |= PS_WARN_STYLE;
        }
        target = available - ml - mr;
    }
    if (align && !strcmp(align, "auto"))
        target = available;
    if (target > available) {
        target = available;
        page->warnings |= PS_WARN_GRID;
    }
    /* Absolute columns retain their widths where possible. Relative and
     * unspecified columns distribute the remaining table width. */
    for (i = 0; i < (size_t) map.cols; i++) {
        int before, repeat;
        col_node = table_column_node(tree, table, (int) i + 1, &before, &repeat);
        rel = 0;
        widths[i] = col_node == NO_NODE ? 0 : column_width(doc, &tree->n[col_node], &rel);
        flexible[i] = rel || widths[i] <= 0;
        automatic[i] = widths[i] <= 0;
        if (flexible[i]) {
            if (rel) {
                weight_sum += widths[i];
                weighted++;
            }
            ncols++;
        } else
            fixed += widths[i];
    }
    for (i = 0; i < (size_t) map.cols; i++)
        if (flexible[i]) {
            if (automatic[i])
                widths[i] = weighted ? weight_sum / weighted : 1;
            weights += widths[i];
        }
    actual = target > 0 ? target : (ncols ? available : fixed);
    if (actual > available) {
        actual = available;
        page->warnings |= PS_WARN_GRID;
    }
    if (!ncols) {
        for (i = 0; i < (size_t) map.cols; i++)
            widths[i] *= actual / fixed;
    } else {
        double share = actual - fixed;
        if (share < 20*ncols) {
            double room = actual - 20*ncols;
            if (room <= 0 || fixed <= 0)
                goto done;
            for (i = 0; i < (size_t) map.cols; i++)
                if (!flexible[i])
                    widths[i] *= room / fixed;
            share = 20*ncols;
            page->warnings |= PS_WARN_GRID;
        }
        for (i = 0; i < (size_t) map.cols; i++)
            if (flexible[i])
                widths[i] = share*widths[i] / weights;
    }
    for (i = 0; i < (size_t) map.cols; i++)
        if (widths[i] < 20)
            goto done;
    edges[0] = page->left + ml;
    if (align && !strcmp(align, "center"))
        edges[0] = page->left + (available - actual) / 2;
    else if (align && !strcmp(align, "right"))
        edges[0] = page->left + available - actual;
    else if (align && strcmp(align, "left") && strcmp(align, "margins") &&
        strcmp(align, "auto"))
        page->warnings |= PS_WARN_STYLE;
    for (i = 0; i < (size_t) map.cols; i++)
        edges[i + 1] = edges[i] + widths[i];
    cells = xmalloc(map.nc * sizeof *cells);
    offset = xmalloc((map.nr + 1) * sizeof *offset);
    group = xmalloc(map.nr * sizeof *group);
    for (i = 0; i < map.nr; i++) {
        const XmlNode *row = &tree->n[map.row[i].node];
        const char *rh = table_property(doc, row, "table-row",
            PS_STY("table-row-properties"), PS_STY("row-height"), NULL);
        const char *mh = table_property(doc, row, "table-row",
            PS_STY("table-row-properties"), PS_STY("min-row-height"), NULL);
        offset[i] = 18;
        h = length(rh, 0, &valid);
        if (rh && (!valid || h < 0))
            page->warnings |= PS_WARN_STYLE;
        if (h > offset[i])
            offset[i] = h;
        h = length(mh, 0, &valid);
        if (mh && (!valid || h < 0))
            page->warnings |= PS_WARN_STYLE;
        if (h > offset[i])
            offset[i] = h;
    }
    cursor = a;
    for (i = 0; i < map.nc; i++) {
        TableCell *slot = &map.cell[i];
        PsCell *cell = &cells[i];
        double left = edges[slot->col - 1], right = edges[slot->col - 1 + slot->cspan];
        cell->first = cursor;
        while (cursor < z && doc->b[cursor].cell == slot->node)
            cursor++;
        cell->last = cursor;
        if (slot->covered) {
            if (cell->first != cell->last)
                goto done;
            continue;
        }
        cell_style(doc, page, &tree->n[slot->node], cell, right - left);
        cell->required = cell_layout(doc, page, cell, left, right, 0, 1);
        if (slot->rspan == 1 && cell->required > offset[slot->row_index])
            offset[slot->row_index] = cell->required;
    }
    if (cursor != z)
        goto done;
    /* Allocate any extra height required by spanning cells across their
     * rows. Increasing heights cannot invalidate earlier measurements. */
    for (i = 0; i < map.nc; i++) {
        TableCell *slot = &map.cell[i];
        if (slot->covered || slot->rspan == 1)
            continue;
        h = 0;
        end = slot->row_index + slot->rspan;
        for (j = slot->row_index; j < end; j++)
            h += offset[j];
        if (h < cells[i].required) {
            double extra = (cells[i].required - h) / slot->rspan;
            for (j = slot->row_index; j < end; j++)
                offset[j] += extra;
        }
    }
    /* Change row heights into cumulative vertical offsets. */
    h = 0;
    for (i = 0; i < map.nr; i++) {
        double height = offset[i];
        offset[i] = h;
        h += height;
    }
    offset[map.nr] = h;
    maximum = page->height - page->top - page->bottom;
    while (headers < map.nr && map.row[headers].header)
        headers++;
    /* A group ends after the last row touched by any of its spans. */
    for (i = 0; i < map.nr; i = end) {
        end = i + 1;
        for (j = i; j < end; j++)
            for (k = map.row[j].first; k < map.row[j].first + map.row[j].count; k++) {
                TableCell *slot = &map.cell[k];
                if (!slot->covered && j + slot->rspan > end)
                    end = j + slot->rspan;
            }
        group[i] = end;
        if (offset[end] - offset[i] > maximum)
            goto done;
        if (i < headers && end > headers)
            headers = 0;
        /* a span crosses the header/body boundary */
    }
    if (headers == map.nr || (headers && offset[headers] >= maximum))
        headers = 0;
    if (first_need) {
        /* Lookahead shares this exact row-height/span/header plan; it
         * deliberately never opens a page or emits PostScript. */
        *first_need = offset[group[0]];
        if (headers && offset[group[headers]] <= maximum)
            *first_need = offset[group[headers]];
        ok = 1;
        goto done;
    }
    begin_page(page);
    /* Keep the initial header with the first body group when they fit. */
    if (headers && offset[group[headers]] <= maximum && page->used &&
        page->y - offset[group[headers]] < body_bottom(page)) {
        end_page(page);
        begin_page(page);
    }
    for (i = 0; i < map.nr; i = end) {
        end = group[i];
        h = offset[end] - offset[i];
        if (page->used && page->y - h < body_bottom(page)) {
            end_page(page);
            begin_page(page);
            if (headers && i >= headers && h + offset[headers] <= maximum)
                table_paint(doc, page, &map, cells, edges, offset, 0, headers);
            else if (headers && i >= headers)
                page->warnings |= PS_WARN_GRID;
        }
        table_paint(doc, page, &map, cells, edges, offset, i, end);
    }
    page->y -= 6;
    ok = 1;
done:
    free(group);
    free(offset);
    free(cells);
    table_map_free(&map);
    return ok;
}

/* A picture occupying a paragraph is kept on one page. Use the frame's
 * physical dimensions, preserving aspect ratio when one is missing. */
static int picture(Doc *doc, Block *block, PsPage *page, double *first_need)
{
    size_t frame;
    size_t image_node = psimage_candidate(doc, block, &frame);
    XmlNode *node;
    PsImage image;
    double width, height, left, right, top, bottom, maximum, scale = 1, x, caption = 0;
    int valid_width, valid_height, align;
    if (image_node == NO_NODE || !psimage_load_node(doc, image_node, &image))
        return 0;
    if (image.png && page->language_level < 3) {
        free(image.data.s);
        return 0;
    }
    node = &doc->tree->n[frame];
    width = length(xml_attr(node, NS_SVG "|width"), 0, &valid_width);
    height = length(xml_attr(node, NS_SVG "|height"), 0, &valid_height);
    if (!valid_width || width <= 0) {
        width = valid_height && height > 0 ? height * image.width / image.height : image.width * .75;
        page->warnings |= PS_WARN_LAYOUT;
    }
    if (!valid_height || height <= 0) {
        height = width * image.height / image.width;
        page->warnings |= PS_WARN_LAYOUT;
    }
    left = page->left + margin(doc, block, P_LEFT, 0, page);
    right = page->width - page->right - margin(doc, block, P_RIGHT, 0, page);
    if (left < page->left || right > page->width - page->right || right - left < 12) {
        left = page->left;
        right = page->width - page->right;
        page->warnings |= PS_WARN_LAYOUT;
    }
    if (width > right - left)
        scale = (right - left) / width;
    maximum = page->height - page->top - page->bottom;
    if (height * scale > maximum)
        scale = maximum / height;
    if (scale < 1) {
        width *= scale;
        height *= scale;
        page->warnings |= PS_WARN_LAYOUT;
    }
    top = margin(doc, block, P_TOP, 0, page);
    bottom = margin(doc, block, P_BOTTOM, 6, page);
    if (block + 1 < doc->b + doc->n && !page_break(doc, block, P_BREAK_AFTER, page)) {
        Block *next = block + 1;
        if (!next->hidden && !next->invisible && next->parent == block->parent &&
            picture_caption_style(doc, next->style)) {
            PsParagraph para;
            double h = 0, notes = 0;
            para_plan(doc, next, page, &para);
            para_need(&para, para.lines, &h, &notes);
            if (!para.before && !notes && height + top + bottom + h + para.top + para.bottom <= maximum)
                caption = (bottom > 0 ? bottom : 0) + (para.top > 0 ? para.top : 0) + h;
            para_free(&para);
        }
    }
    if (first_need) {
        int before = page_break(doc, block, P_BREAK, page);
        *first_need = height + (top > 0 ? top : 0) + caption;
        free(image.data.s);
        return !before;
    }
    if (page_break(doc, block, P_BREAK, page) && page->active && page->used)
        end_page(page);
    begin_page(page);
    if (page->used && page->y - height - (top > 0 ? top : 0) - caption < body_bottom(page)) {
        end_page(page);
        begin_page(page);
    }
    if (page->used && top > 0)
        page->y -= top;
    align = block_align(doc, block);
    x = align == 1 ? left + (right - left - width) / 2 :
        align == 2 ? right - width : left;
    if (!page->counting)
        psimage_emit(page->out, &image, x, page->y - height, width, height);
    page->y -= height + (bottom > 0 ? bottom : 0);
    page->used = 1;
    free(image.data.s);
    if (page_break(doc, block, P_BREAK_AFTER, page))
        end_page(page);
    return 1;
}

/* Standalone simple text boxes flow as one reserved rectangle. The
 * terminal does not attempt to edit their inner glyphs directly.
 * Unknown frame graphics are rendered as plain text with a warning. */
static size_t frame_line(PsChar *c,size_t a,size_t n,double room)
{
    size_t z=a,last=a;
    double w=0;
    while(z<n && (z==a || w+c[z].width<=room)) {
        w+=c[z].width;
        if(c[z].space) last=z+1;
        z++;
    }
    return z<n && last>a?last:z;
}

static int text_frame(Doc *doc,Block *block,PsPage *p)
{
    size_t content,frame,i=0,n=0,a,z,lines=0;
    XmlTree *tree=doc->tree;
    Buf text={0};
    PsChar *chars=NULL;
    PsStyle style;
    PsPage region;
    double width,height,room,left,right,x,spacing,maximum,need;
    int align,ok=0;
    if(!tree || block->node==NO_NODE || block->table!=NO_NODE) return 0;
    frame=text_frame_find(tree,block->node,&content);
    if(frame==NO_NODE || !text_frame_plain(tree,content,&text)) goto done;
    width=picture_length(xml_attr(&tree->n[frame],NS_SVG "|width"));
    height=picture_length(xml_attr(&tree->n[frame],NS_SVG "|height"));
    if(width<24 || height<24) goto done;
    left=p->left;right=p->width-p->right;maximum=p->height-p->top-p->bottom;
    if(width>right-left) {width=right-left;p->warnings|=PS_WARN_LAYOUT;}
    if(height>maximum) {height=maximum;p->warnings|=PS_WARN_LAYOUT;}
    if(width<24) goto done;
    style=char_style(doc,block,0,p);spacing=style.size*1.2;
    room=width-12;
    chars=xmalloc((text.n+1)*sizeof *chars);
    while(i<text.n) chars[n++]=character(utfget(text.s,text.n,&i),style,p);
    for(a=0;a<n;a=z) {z=frame_line(chars,a,n,room);lines++;}
    need=spacing*(lines?lines:1)+12;
    if(need>maximum) {p->warnings|=PS_WARN_LAYOUT;goto done;}
    if(need>height) {height=need;p->warnings|=PS_WARN_LAYOUT;}
    if(xml_attr(&tree->n[frame],NS_DRAW "|style-name")) p->warnings|=PS_WARN_LAYOUT;
    if(page_break(doc,block,P_BREAK,p) && p->active && p->used) end_page(p);
    begin_page(p);
    if(p->used && p->y-height<body_bottom(p)) {end_page(p);begin_page(p);}
    if(p->counting && p->page_numbers) p->page_numbers[block-doc->b]=p->pages;
    align=block_align(doc,block);
    x=align==1?left+(right-left-width)/2:align==2?right-width:left;
    region=*p;region.region=1;region.font=-1;region.y=p->y-6;
    for(a=0;a<n;a=z) {
        z=frame_line(chars,a,n,room);
        draw_line(&region,chars,a,z,x+6,x+width-6,0,0,style.size,120,1);
    }
    p->warnings|=region.warnings;p->font=-1;p->y-=height;p->used=1;ok=1;
    if(page_break(doc,block,P_BREAK_AFTER,p)) end_page(p);
done:
    free(text.s);free(chars);return ok;
}

/* Only Oddtext's native, deliberately unpaginated index cache is
 * replaced at print time. Foreign indexes are preserved as imported. */
static int toc_find(Doc *doc, PsToc *toc,int kind)
{
    XmlTree *tree = doc->tree;
    size_t i,j,idx=NO_NODE;
    const char *tag=kind==1?PS_TXT("illustration-index"):kind==2?PS_TXT("table-index"):PS_TXT("table-of-content");
    const char *name_expected=kind==1?"Oddtext Figures":kind==2?"Oddtext Tables":"Oddtext Contents";
    toc->kind=kind;
    if (!tree)
        return 0;
    toc->depth = 10;
    toc->first = NO_NODE;
    for (i = 0; i < tree->count; i++)
        if (tree_is(tree, i, tag)) {
            const char *name = xml_attr(&tree->n[i], PS_TXT("name"));
            int depth=10,source_ok=0,body=0;
            if (!name || strcmp(name, name_expected))
                continue;
            for (j = tree->n[i].first; j != NO_NODE; j = tree->n[j].next) {
                if (tree_is(tree, j, PS_TXT("table-of-content-source"))) {
                    const char *v = xml_attr(&tree->n[j], PS_TXT("outline-level"));
                    const char *outline=xml_attr(&tree->n[j],PS_TXT("use-outline-level"));
                    const char *marks=xml_attr(&tree->n[j],PS_TXT("use-index-marks"));
                    const char *styles=xml_attr(&tree->n[j],PS_TXT("use-index-source-styles"));
                    if(v && atoi(v)>=1 && atoi(v)<=10) depth=atoi(v);
                    if(!kind && (!outline || !strcmp(outline,"true")) && (!marks || !strcmp(marks,"false")) &&
                        (!styles || !strcmp(styles,"false"))) source_ok=1;
                }
                if(kind && tree_is(tree,j,kind==1?PS_TXT("illustration-index-source"):PS_TXT("table-index-source"))) {
                    const char *cat=xml_attr(&tree->n[j],PS_TXT("caption-sequence-name"));
                    const char *format=xml_attr(&tree->n[j],PS_TXT("caption-sequence-format"));
                    const char *use=xml_attr(&tree->n[j],PS_TXT("use-caption"));
                    if(cat && !strcmp(cat,kind==1?"Figure":"Table") && format && !strcmp(format,"text") &&
                        (!use || !strcmp(use,"true"))) source_ok=1;
                }
                if(tree_is(tree,j,PS_TXT("index-body"))) body=1;
            }
            if (source_ok && body) {
                idx=i;
                toc->depth = depth;
                break;
            }
        }
    if (idx == NO_NODE)
        return 0;
    for (i = 0; i < doc->n; i++) {
        if (tree_ancestor(tree, doc->b[i].node, tag) == idx) {
            if (toc->first == NO_NODE)
                toc->first = i;
            toc->end = i + 1;
        } else if (toc->first != NO_NODE)
            break;
    }
    if (toc->first == NO_NODE)
        return 0;
    return 1;
}

static int toc_heading(Block *b, int depth)
{
    return b->heading > 0 && b->heading <= depth && !b->hidden && !b->invisible &&
        b->table == NO_NODE && (!b->ro || b->inline_edit) && b->n;
}

/* Use a constant-width page-number reserve on BOTH passes: the output
 * cannot repaginate when a one-digit number becomes a two-digit number. */
static void toc_draw(Doc *doc, PsPage *page,PsToc *toc)
{
    PsStyle base = char_style(doc, &doc->b[toc->first], 0, page), title;
    PsChar head[32], *c;
    const char *label = toc->kind==1?"List of Figures":toc->kind==2?"List of Tables":"Contents";
    size_t i, j, a, z, n, k, last;
    double left, right = page->width - page->right, w, reserve, nw, limit;
    char number[24];
    if (base.size < 6 || base.size > 24)
        base.size = 12;
    base.rise = 0;
    base.strike = base.underline = 0;
    if (base.font >= 32)
        base.font = 0;
    title = base;
    title.size = base.size + 2;
    title.font = 1;
    for (i = 0; label[i]; i++)
        head[i] = character((unsigned char) label[i], title, page);
    draw_line(page, head, 0, i, page->left, right, 0, 0, title.size, 130, 1);
    reserve = character('0', base, page).width*10 + 8;
    for (i = 0; i < doc->n; i++) {
        Block *b = &doc->b[i];
        if (toc->kind ? !fields_caption(doc,b,toc->kind==1?"Figure":"Table") : !toc_heading(b,toc->depth))
            continue;
        left = page->left + (toc->kind?0:(b->heading - 1)*12);
        if (right - left < reserve + 36)
            left = page->left;
        limit = right - left - reserve;
        if (limit < 1)
            limit = 1;
        c = xmalloc((b->n + 25 + (b->outline_label ? strlen(b->outline_label)+1 : 0))*sizeof *c);
        n = 0;
        if (b->outline_label) {
            const char *q;
            for (q = b->outline_label; *q; q++)
                c[n++] = character((unsigned char)*q, base, page);
            c[n++] = character(' ', base, page);
        }
        for (k = 0; k < b->n; k++) {
            uint32_t ch = b->g[k].ch;
            unsigned atom=path_atom(doc,b->g[k].path);
            if(atom && doc->paths[atom].atom==ATOM_BOOKMARK) continue;
            c[n++] = character(ch < 32 ? ' ' : ch, base, page);
        }
        while (n > 1 && c[n - 1].code == ' ')
            n--;
        a = 0;
        while (a < n) {
            z = a;
            w = 0;
            last = a;
            while (z < n && (z == a || w + c[z].width <= limit)) {
                w += c[z].width;
                if (c[z].space || c[z].code == ' ')
                    last = z + 1;
                z++;
            }
            if (z < n && last > a)
                z = last;
            if (z < n) {
                draw_line(page, c, a, z, left, right, 0, 0, base.size, 120, 1);
                a = z;
                while (a < n && c[a].code == ' ')
                    a++;
                continue;
            }
            w = 0;
            for (j = a; j < z; j++)
                w += c[j].width;
            if (page->page_numbers[i])
                snprintf(number, sizeof number, "%d", page->page_numbers[i]);
            else
                strcpy(number, "?");
            nw = 0;
            for (k = 0; number[k]; k++)
                nw += character((unsigned char) number[k], base, page).width;
            c[z] = character(' ', base, page);
            c[z].tab = 1;
            c[z].leader = '.';
            c[z].width = right - left - w - nw;
            if (c[z].width < 1)
                c[z].width = 1;
            for (k = 0; number[k]; k++)
                c[z + 1 + k] = character((unsigned char) number[k], base, page);
            draw_line(page, c, a, z + 1 + k, left, right, 0, 0, base.size, 120, 1);
            break;
        }
        free(c);
    }
    page->y -= base.size*.5;
}

/* Flow a simple section through equal-width columns. The terminal never
 * changes reading order. The same flow runs during counting and painting.
 * Complex sections (tables, embedded pictures, notes, nested sections,
 * explicit page breaks) remain intact and take the ordinary print path. */
static double column_limit(PsPage *p,const SectionColumns *c,double top,
    double remaining,int col,double largest)
{
    double room=top-body_bottom(p),desired=remaining/(c->count-col);
    if(c->unbalanced || desired>room) return body_bottom(p);
    if(desired<largest) desired=largest;
    return top-desired>body_bottom(p)?top-desired:body_bottom(p);
}

static int column_section(Doc *doc,PsPage *p,size_t a,size_t z,const SectionColumns *c)
{
    double left=p->left,right=p->right,gap,width,top,lowest,limit,remaining=0,largest=1;
    size_t i,j,k;
    int col=0,used=0,valid,region=p->region,forced=0;
    if(c->count<2) return 0;
    gap=length(c->gap,0,&valid);
    width=(p->width-left-right-gap*(c->count-1))/c->count;
    if(!valid || width<48) {p->warnings|=PS_WARN_LAYOUT;return 0;}
    for(i=a;i<z;i++) {
        Block *b=&doc->b[i];
        Resolved before=style_resolve(doc,b,0,P_BREAK),after=style_resolve(doc,b,0,P_BREAK_AFTER);
        if(b->hidden || b->invisible) continue;
        if(b->table!=NO_NODE || (b->ro && !b->inline_edit) ||
            (before.value && strcmp(before.value,"auto") && strcmp(before.value,"column")) ||
            (after.value && strcmp(after.value,"auto") && strcmp(after.value,"column"))) goto complex;
        for(j=0;j<b->n;j++) {
            unsigned atom=path_atom(doc,b->g[j].path);
            if(atom && doc->paths[atom].atom!=ATOM_LINK &&
                doc->paths[atom].atom!=ATOM_BOOKMARK && doc->paths[atom].atom!=ATOM_FIELD &&
                doc->paths[atom].atom!=ATOM_SEQUENCE) goto complex;
        }
    }
    /* Measure at the column width without altering physical page geometry. */
    p->right=p->width-left-width;p->region=1;p->column_mode=1;
    for(i=a;i<z;i++) {
        Block *b=&doc->b[i];
        PsParagraph para;
        if(b->hidden || b->invisible) continue;
        para_plan(doc,b,p,&para);
        remaining+=para.top+para.bottom;
        for(j=0;j<para.lines;j++) {
            remaining+=para.line[j].height;
            if(para.line[j].height>largest) largest=para.line[j].height;
        }
        para_free(&para);
    }
    p->right=right;p->region=region;
    begin_page(p);
    if(p->used && p->y-body_bottom(p)<largest) {end_page(p);begin_page(p);}
    top=lowest=p->y;
    limit=column_limit(p,c,top,remaining,col,largest);
    for(i=a;i<z;i++) {
        Block *b=&doc->b[i];
        PsParagraph para;
        double indent=col*(width+gap),start_left=left+indent;
        Resolved before=style_resolve(doc,b,0,P_BREAK),after=style_resolve(doc,b,0,P_BREAK_AFTER);
        if(b->hidden || b->invisible) continue;
        if(before.value && !strcmp(before.value,"column")) forced=1;
        p->left=start_left;p->right=p->width-start_left-width;p->region=1;
        para_plan(doc,b,p,&para);
        p->region=region;
        for(j=0;j<para.lines;j++) {
            double extra=!j?para.top:0,need=extra+para.line[j].height;
            if(!j && (para.keep || para.next)) {
                double whole=extra;
                for(k=0;k<para.lines;k++) whole+=para.line[k].height;
                if(whole<=top-limit) need=whole;
            }
            if(used && (forced || p->y-need<limit-.001)) {
                double shift;
                if(p->y<lowest) lowest=p->y;
                col++;
                if(col==c->count) {
                    p->left=left;p->right=right;
                    end_page(p);begin_page(p);
                    col=0;top=lowest=p->y;
                } else p->y=top;
                limit=column_limit(p,c,top,remaining,col,largest);
                shift=left+col*(width+gap)-start_left;
                start_left+=shift;p->left=start_left;p->right=p->width-start_left-width;
                para.left+=shift;para.right+=shift;
                for(k=0;k<para.lines;k++) para.line[k].left+=shift;
                used=0;
            }
            forced=0;
            if(!j && p->counting && p->page_numbers) p->page_numbers[i]=p->pages;
            p->y-=extra;
            p->region=1;
            para_paint_line(b,p,&para,j);
            p->region=region;
            remaining-=extra+para.line[j].height;
            used=1;
        }
        p->y-=para.bottom;remaining-=para.bottom;
        if(after.value && !strcmp(after.value,"column")) forced=1;
        para_free(&para);
    }
    if(p->y<lowest) lowest=p->y;
    p->left=left;p->right=right;p->y=lowest;p->region=region;p->column_mode=0;
    return 1;
complex:
    p->warnings|=PS_WARN_LAYOUT;
    return 0;
}

static void print_body(Doc *doc, PsPage *page)
{
    size_t i,last_section=NO_NODE,styles_len;
    XmlTree styles={0};
    const char *style_data=style_xml(doc,&styles_len);
    if(doc->tree && doc->tree->raw[0] && strstr(doc->tree->raw[0],"section"))
        tree_parse(&styles,1,"styles.xml",style_data,styles_len);
    for (i = 0; i < doc->n; i++) {
        Block *block = &doc->b[i];
        int index;
        size_t section=doc->tree && block->node!=NO_NODE?
            tree_ancestor(doc->tree,block->node,PS_TXT("section")):NO_NODE;
        if(section!=NO_NODE && section!=last_section) {
            SectionColumns c;
            size_t z=i+1;
            int status=columns_read(doc->tree,&styles,section,&c);
            while(z<doc->n && doc->b[z].node!=NO_NODE &&
                tree_ancestor(doc->tree,doc->b[z].node,PS_TXT("section"))==section) z++;
            if(status>0 && c.count>1 && tree_is(doc->tree,doc->tree->n[section].parent,NS_OFF "|text")) {
                size_t k;
                for(k=doc->tree->n[section].first;k!=NO_NODE;k=doc->tree->n[k].next)
                    if(!tree_is(doc->tree,k,PS_TXT("p")) && !tree_is(doc->tree,k,PS_TXT("h")) &&
                        doc->tree->n[k].kind==XN_ELEMENT) break;
                if(k!=NO_NODE) {page->warnings|=PS_WARN_LAYOUT;status=-1;}
            }
            if(status>0 && c.count>1 && tree_is(doc->tree,doc->tree->n[section].parent,NS_OFF "|text")) {
                if(column_section(doc,page,i,z,&c)) {i=z-1;last_section=section;continue;}
            } else if(status<0 || (status>0 && c.count>1)) page->warnings|=PS_WARN_LAYOUT;
        }
        last_section=section;
        for(index=0;index<page->index_count;index++)
            if(i==page->indexes[index].first) break;
        if(index<page->index_count) {
            toc_draw(doc,page,&page->indexes[index]);
            i=page->indexes[index].end-1;
            continue;
        }
        if (block->table == NO_NODE && (block->hidden || block->invisible))
            continue;
        if (block->table != NO_NODE) {
            size_t z = i + 1;
            while (z < doc->n && doc->b[z].table == block->table)
                z++;
            if (print_table(doc, page, i, z, NULL))
                i = z - 1;
            else {
                size_t k;
                page->warnings |= PS_WARN_TABLE;
                for (k = i; k < z; k++)
                    if (!doc->b[k].hidden && !doc->b[k].invisible)
                        paragraph(doc, &doc->b[k], page);
                i = z - 1;
            }
        } else if (!picture(doc, block, page, NULL) && !text_frame(doc,block,page))
            paragraph(doc, block, page);
        else if(page->counting && page->page_numbers) page->page_numbers[i]=page->pages;
        if (ferror(page->out))
            break;
    }
    tree_free(&styles);
    draw_endnotes(page);
    if (!page->pages)
        begin_page(page);
    end_page(page);
}

static void free_page(PsPage *page)
{
    size_t i;
    block_free(&page->header.block);
    block_free(&page->footer.block);
    for (i = 0; i < page->note_count; i++)
        free(page->notes[i].chars);
    free(page->notes);
    free(page->note_map);
    free(page->page_notes);
}

/* Write DSC PostScript to an already-open stream; caller owns the stream.
 * Warnings describe approximate or unsupported rendering, not document loss. */
int doc_postscript(Doc *doc, FILE *out, unsigned *warnings)
{
    PsPage page;
    PsToc indexes[3];
    int index_count=0,kind,need_count=0;
    UiConfig config;
    size_t i;
    int j;
    memset(&page, 0, sizeof page);
    page.out = out;
    page.doc = doc;
    outline_refresh(doc);
    ui_load(&config);
    page.config = &config;
    geometry(doc, &page);
    collect_notes(doc, &page);
    page.language_level = 2;
    for (i = 0; i < doc->n; i++) {
        size_t frame;
        size_t image_node = psimage_candidate(doc, &doc->b[i], &frame);
        if (image_node != NO_NODE && psimage_level(doc, image_node) == 3) {
            page.language_level = 3;
            break;
        }
    }
    memset(indexes,0,sizeof indexes);
    for(kind=0;kind<3;kind++) if(toc_find(doc,&indexes[index_count],kind)) index_count++;
    page.indexes=indexes;page.index_count=index_count;
    for(i=0;i<page.header.block.n;i++) if(page.header.block.g[i].ch==PS_PAGE_COUNT) need_count=1;
    for(i=0;i<page.footer.block.n;i++) if(page.footer.block.g[i].ch==PS_PAGE_COUNT) need_count=1;
    if(doc->tree) for(i=0;i<doc->tree->count;i++) {
        XmlNode *n=&doc->tree->n[i];
        const char *format=xml_attr(n,PS_TXT("reference-format"));
        if(format && !strcmp(format,"page") &&
            (tree_is(doc->tree,i,PS_TXT("sequence-ref")) || tree_is(doc->tree,i,PS_TXT("bookmark-ref")) ||
            tree_is(doc->tree,i,PS_TXT("reference-ref")))) {need_count=1;break;}
    }
    if (index_count || need_count) {
        PsPage counting = {0};
        FILE *sink = fopen("/dev/null", "w");
        page.page_numbers=calloc(doc->n?doc->n:1,sizeof *page.page_numbers);
        if (!sink || !page.page_numbers) {
            if(sink) fclose(sink);
            free_page(&page);
            free(page.page_numbers);
            err("Cannot open pagination sink");
            return 0;
        }
        counting.out = sink;
        counting.doc = doc;
        counting.config = &config;
        counting.language_level = page.language_level;
        counting.counting = 1;
        counting.indexes=indexes;counting.index_count=index_count;counting.page_numbers=page.page_numbers;
        geometry(doc, &counting);
        collect_notes(doc, &counting);
        print_body(doc, &counting);
        page.total_pages=counting.pages;
        free_page(&counting);
        fclose(sink);
    }
    fputs("%!PS-Adobe-3.0\n%%Creator: Oddtext\n%%Pages: (atend)\n", out);
    fprintf(out, "%%%%LanguageLevel: %d\n", page.language_level);
    fprintf(out, "%%%%BoundingBox: 0 0 %d %d\n", (int)(page.width + 0.999999), (int)(page.height + 0.999999));
    fputs("%%EndComments\n%%BeginProlog\n/RWEnc 256 array def\n0 1 255 {RWEnc exch /.notdef put} for\n", out);
    for (j = 32; j < 256; j++)
        fprintf(out, "RWEnc %d /%s put\n", j, ps_encoding[j - 32]);
    fputs("/RWReencode { findfont dup length dict begin {1 index /FID ne {def} {pop pop} ifelse} forall /Encoding RWEnc def currentdict end definefont } bind def\n",
        out);
    for (j = 0; j < 12; j++)
        fprintf(out, "/RW%d /RWFont%d /%s RWReencode def\n", j, j, ps_font_names[j]);
    /* Extended faces are looked up only if used, to avoid needless
     * substitutions or errors on printers with the core font set. */
    for (j = 12; j < 32; j++)
        fprintf(out, "/RW%d { /RWFont%d /%s RWReencode dup /RW%d exch def } bind def\n",
            j, j, ps_font_names[j], j);
    fputs("/RW32 {/Symbol findfont dup /RW32 exch def} bind def\n%%EndProlog\n", out);
    print_body(doc, &page);
    fprintf(out, "%%%%Trailer\n%%%%Pages: %d\n%%%%EOF\n", page.pages);
    free_page(&page);
    free(page.page_numbers);
    if (warnings)
        *warnings = page.warnings;
    if (fflush(out) == EOF || ferror(out)) {
        err("Cannot write PostScript output");
        return 0;
    }
    return 1;
}

/* Format accumulated PostScript rendering limitations. */
void postscript_warnings(unsigned flags, Buf *out)
{
    if (flags & PS_WARN_GLYPH)
        str(out, "Unsupported characters replaced with '?'. ");
    if (flags & PS_WARN_OBJECT)
        str(out, "Inline objects or protected content may be omitted or shown as placeholders. ");
    if (flags & PS_WARN_TABLE)
        str(out, "Complex or oversized tables printed as paragraphs, not grids. ");
    if (flags & PS_WARN_LAYOUT)
        str(out, "Some page layout is approximate (including multiple masters). ");
    if (flags & PS_WARN_FONT)
        str(out, "Fonts substituted with standard PostScript faces. ");
    if (flags & PS_WARN_FURNITURE)
        str(out, "Complex headers or footers approximated; only first-master single paragraphs supported. ");
    if (flags & PS_WARN_GRID)
        str(out, "Some table column widths or repeated headers approximated. ");
    if (flags & PS_WARN_PAGINATION)
        str(out, "Some keep or widow/orphan constraints could not fit on a page. ");
    if (flags & PS_WARN_STYLE)
        str(out, "Some style properties could not be resolved. ");
    if (flags & PS_WARN_NOTES)
        str(out, "Notes use sequential numeric references and plain nine-point text. ");
    if (flags & PS_WARN_NOTE_FALLBACK)
        str(out, "Some footnotes moved to the end to avoid overlap. ");
}
