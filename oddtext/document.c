/* Document projection and XML serialization. Original source bytes remain authoritative for unedited blocks. */
#include "oddtext.h"
#include "tabs.h"
#include "fields.h"
#include <ctype.h>
#define X(ns,tag) ns "|" tag

/* Private cache lifetime hook; keep the public document ABI unchanged. */
void style_cache_forget(Doc *doc);

/* Compare two non-null strings for equality. */
static int eq(const char *a, const char *b)
{
    return !strcmp(a, b);
}

/* Resolve the bold, italic and underline flags for a glyph path. */
unsigned glyph_bits(Doc *doc, const Block *block, unsigned path)
{
    Resolved weight = style_resolve(doc, block, path, P_WEIGHT), i = style_resolve(doc, block, path, P_ITALIC),
             underline = style_resolve(doc, block, path, P_UNDER), strike = style_resolve(doc, block, path,
                 P_STRIKE),
             position = style_resolve(doc, block, path, P_POSITION);
    double rise, scale;
    unsigned bits = 0;
    if (weight.value && (eq(weight.value, "bold") || atoi(weight.value) >= 600))
        bits |= BOLD;
    if (i.value && (eq(i.value, "italic") || eq(i.value, "oblique")))
        bits |= ITALIC;
    if (underline.value && !eq(underline.value, "none"))
        bits |= UNDER;
    if (strike.value && !eq(strike.value, "none"))
        bits |= STRIKE;
    if (position.value && style_position(position.value, &rise, &scale)) {
        if (rise > 0)
            bits |= SUPER;
        else if (rise < 0)
            bits |= SUB;
    }
    return bits;
}

/* Resolve paragraph alignment to the editor's alignment code. */
int block_align(Doc *doc, const Block *block)
{
    Resolved resolved = style_resolve(doc, block, 0, P_ALIGN);
    const char *v = resolved.value;
    if (!v)
        return 0;
    return eq(v, "center") ? 1 : eq(v, "end") || eq(v, "right") ? 2 : eq(v, "justify") ? 3 : 0;
}

/* Intern a non-atomic inline path, reusing an equivalent existing path. */
unsigned pathadd(Doc *doc, unsigned parent, const char *open, const char *close, const char *name)
{
    size_t i;
    Path *path;
    for (i = 1; i < doc->np; i++) {
        path = &doc->paths[i];
        if (!path->atom && path->parent == parent && eq(path->open, open) && eq(path->close, close) &&
            eq(path->name,
                name))
            return (unsigned) i;
    }
    if (doc->np == doc->cp) {
        doc->cp = doc->cp ? doc->cp * 2 : 32;
        doc->paths = xrealloc(doc->paths, doc->cp * sizeof *doc->paths);
    }
    path = &doc->paths[doc->np];
    path->atom = 0;
    path->parent = parent;
    path->open = xs(open);
    path->close = xs(close);
    path->name = xs(name);
    return (unsigned) doc->np++;
}

/* An opaque inline subtree has a unique path. Its projected glyphs are
 * display-only; serialization writes the original subtree exactly once. */
static unsigned atom_path(Doc *doc, XmlTree *tree, const XmlNode *node)
{
    Path *path;
    if (doc->np == doc->cp) {
        doc->cp *= 2;
        doc->paths = xrealloc(doc->paths, doc->cp * sizeof *doc->paths);
    }
    path = &doc->paths[doc->np];
    path->parent = 0;
    path->atom = ATOM_OBJECT;
    if (eq(node->name, X(NS_TXT, "a")))
        path->atom = ATOM_LINK;
    else if (eq(node->name, X(NS_TXT, "note"))) {
        const char *kind = xml_attr(node, X(NS_TXT, "note-class"));
        path->atom = kind && eq(kind, "endnote") ? ATOM_ENDNOTE : ATOM_FOOTNOTE;
    }
    path->open = xn(tree->raw[node->part] + node->start, node->end - node->start);
    path->close = xs("");
    path->name = xs(xml_attr(node, X(NS_TXT, "style-name")) ? xml_attr(node, X(NS_TXT, "style-name")) : "");
    return (unsigned) doc->np++;
}

unsigned doc_raw_atom(Doc *doc, const char *xml, int kind)
{
    unsigned p = pathadd(doc,0,xml,"","");
    doc->paths[p].atom=kind;
    return p;
}

/* Find the nearest atomic object in the inline path ancestry. */
unsigned path_atom(Doc *doc, unsigned path)
{
    while (path) {
        if (doc->paths[path].atom)
            return path;
        path = doc->paths[path].parent;
    }
    return 0;
}

/* Find the end of an XML opening tag, respecting quoted attributes. */
static size_t tagend(const char *xml, size_t length, size_t pos)
{
    int quote = 0;
    for (; pos < length; pos++) {
        int byte = xml[pos];
        if (quote) {
            if (byte == quote)
                quote = 0;
        } else if (byte == '\'' || byte == '"')
            quote = byte;
        else if (byte == '>')
            return pos + 1;
    }
    return length;
}

/* Copy an opening tag, expanding a self-closing tag when necessary. */
static char *opentag(const char *xml, size_t start, size_t end)
{
    if (end >= start + 2 && xml[end - 2] == '/') {
        Buf buffer = {0};
        add(&buffer, xml + start, end - start - 2);
        str(&buffer, ">");
        return buffer.s;
    }
    return xn(xml + start, end - start);
}

/* Construct the matching closing tag from a source opening tag. */
static char *closetag(const char *s, size_t start)
{
    size_t e = start + 1;
    Buf buffer = {0};
    while (s[e] && !isspace((unsigned char) s[e]) && s[e] != '>' && s[e] != '/')
        e++;
    str(&buffer, "</");
    add(&buffer, s + start + 1, e - start - 1);
    str(&buffer, ">");
    return buffer.s;
}

/* Look up an XML attribute, using an empty string when absent. */
static const char *get(const XmlNode *node, const char *key)
{
    const char *v = xml_attr(node, key);
    return v ? v : "";
}

/* Find an immutable inline atom in its original source paragraph. The
 * projected text may have been edited, but the atom retains exact bytes. */
size_t doc_atom_node(Doc *doc, const Block *block, unsigned atom)
{
    XmlTree *tree = doc->tree;
    size_t i, len;
    const char *raw;
    if (!tree || block->node == NO_NODE || block->node >= tree->count ||
        !atom || atom >= doc->np || !doc->paths[atom].atom)
        return NO_NODE;
    raw = doc->paths[atom].open;
    len = strlen(raw);
    for (i = tree->n[block->node].first; i != NO_NODE; i = tree->n[i].next) {
        XmlNode *node = &tree->n[i];
        if (node->kind == XN_ELEMENT && node->end >= node->start &&
            node->end - node->start == len &&
            !memcmp(tree->raw[node->part] + node->start, raw, len))
            return i;
    }
    return NO_NODE;
}

/* Index style and font definitions from the specified XML part. */
static void read_styles(Doc *doc, XmlTree *tree, int part)
{
    size_t i, j, k;
    for (i = 0; i < tree->count; i++) {
        XmlNode *node = &tree->n[i];
        Style *s;
        if (node->part != part || node->kind != XN_ELEMENT || node->parent == NO_NODE)
            continue;
        if (eq(node->name, X(NS_STY, "font-face"))) {
            face_add(doc, get(node, X(NS_STY, "name")), get(node, X(NS_SVG, "font-family")), part, 0);
            continue;
        }
        if (!eq(node->name, X(NS_STY, "style")) && !eq(node->name, X(NS_STY, "default-style")) && !eq(node->name,
                X(NS_TXT,
                    "list-style")))
            continue;
        if (!tree_is(tree, node->parent, X(NS_OFF, "styles")) && !tree_is(tree, node->parent, X(NS_OFF,
                    "automatic-styles")))
            continue;
        s = style_make(doc, get(node, X(NS_STY, "name")), get(node, X(NS_STY, "parent-style-name")),
            eq(node->name,
                X(NS_TXT, "list-style")) ? "list" : get(node, X(NS_STY, "family")));
        free(s->display);
        s->display = xs(get(node, X(NS_STY, "display-name")));
        s->part = part;
        s->source = doc->source;
        s->automatic = tree_is(tree, node->parent, X(NS_OFF, "automatic-styles"));
        for (j = node->first; j != NO_NODE; j = tree->n[j].next) {
            XmlNode *c = &tree->n[j];
            for (k = 0; k < c->na; k++)
                style_property(s, c->name, c->a[k].name, c->a[k].value);
            if (eq(c->name, X(NS_STY, "paragraph-properties"))) {
                size_t t;
                int found = 0;
                for (t = c->first; t != NO_NODE; t = tree->n[t].next)
                    if (tree_is(tree, t, TAB_KEY)) {
                        Buf spec = {0};
                        int valid = tabs_read(tree, t, &spec);
                        style_property(s, c->name, TAB_KEY, !found && valid ? spec.s : "unsupported");
                        free(spec.s);
                        found = 1;
                    }
            }
            if (eq(s->family, "list") && eq(c->name, X(NS_TXT, "list-level-style-number"))) {
                const char *level = get(c, X(NS_TXT, "level"));
                style_property(s, "list-level", level, "number");
                style_property(s, "list-start", level, get(c, X(NS_TXT, "start-value")));
            }
        }
    }
}

/* Append a projected glyph, respecting the projection size limit. */
static void append_glyph(Block *block, uint32_t codepoint, unsigned path, int *raw, int raw_space)
{
    Glyph glyph;
    if (block->n >= MAX_XML / sizeof (Glyph)) {
        block->ro = 1;
        return;
    }
    glyph.ch = codepoint;
    glyph.path = path;
    glyph_insert(block, block->n, &glyph, 1);
    *raw = raw_space;
}

/* Visible ASCII placeholders for inline objects. An atomic path emits
 * the original object XML, never these synthetic glyphs. */
static void inline_marker(Block *block, const char *label, unsigned path, int *raw)
{
    while (*label)
        append_glyph(block, (unsigned char)*label++, path, raw, 0);
}

/* Project XML inline content into editable glyphs and formatting paths. */
static void inline_text(Doc *doc, XmlTree *tree, size_t node_index, Block *block, unsigned path, int *raw)
{
    XmlNode *n = &tree->n[node_index];
    size_t child_index, offset = 0;
    const char *v;
    if (n->kind == XN_TEXT) {
        size_t len = strlen(n->value), first = 0, last = len;
        if (doc->odfpy_newlines) {
            while (first < len && strchr(" \t\r\n", n->value[first]))
                first++;
            while (last > first && strchr(" \t\r\n", n->value[last - 1]))
                last--;
        }
        if (n->truncated)
            block->ro = 1;
        while (offset < len) {
            uint32_t c = utfget(n->value, len, &offset);
            /* ODFPY-generated paragraphs sometimes contain multiline plain
             * strings. Recover internal line feeds even without bullets,
             * but do not interpret XML indentation at text-node edges as
             * hard breaks. Preserve original XML until an actual edit. */
            if (doc->odfpy_newlines && (c == '\n' || c == '\r') && offset > first + 1 && offset <= last) {
                if (*raw && block->n && block->g[block->n - 1].ch == ' ')
                    block->n--;
                append_glyph(block, '\n', path, raw, 0);
                if (c == '\r' && offset < len && n->value[offset] == '\n')
                    offset++;
                while (offset < len && (n->value[offset] == ' ' || n->value[offset] == '\t'))
                    offset++;
                continue;
            }
            /* Some generators put literal bullets and line feeds in a
             * single paragraph instead of using ODF list or break elements.
             * Recover the intended layout only at a new literal bullet in
             * a bullet-led paragraph; ordinary XML whitespace still folds.
             * Untouched paragraphs retain their exact original XML. */
            if ((c == '\n' || c == '\r') && block->n && block->g[0].ch == 0x2022) {
                size_t next = offset;
                if (c == '\r' && next < len && n->value[next] == '\n')
                    next++;
                while (next < len && (n->value[next] == ' ' || n->value[next] == '\t'))
                    next++;
                if (next < len && utfget(n->value, len, &next) == 0x2022) {
                    if (*raw && block->g[block->n - 1].ch == ' ')
                        block->n--;
                    append_glyph(block, '\n', path, raw, 0);
                    /* Skip indentation, but leave the bullet to be read. */
                    if (c == '\r' && offset < len && n->value[offset] == '\n')
                        offset++;
                    while (offset < len && (n->value[offset] == ' ' || n->value[offset] == '\t'))
                        offset++;
                    continue;
                }
            }
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                if (!block->n || *raw)
                    continue;
                append_glyph(block, ' ', path, raw, 1);
            } else
                append_glyph(block, c, path, raw, 0);
        }
        return;
    }
    if (tree_is(tree, node_index, X(NS_TXT, "span"))) {
        Buf buffer = {0};
        for (child_index = 0; child_index < n->na; child_index++)
            if (!eq(n->a[child_index].name, X(NS_TXT, "style-name")))
                block->ro = 1;
        str(&buffer, "<text:span xmlns:text=\"" NS_TXT "\" text:style-name=\"");
        escxml(&buffer, get(n, X(NS_TXT, "style-name")));
        str(&buffer, "\">");
        path = pathadd(doc, path, buffer.s, "</text:span>", get(n, X(NS_TXT, "style-name")));
        free(buffer.s);
        if (n->first == NO_NODE && !block->n)
            block->empty_path = path;
        for (child_index = n->first; child_index != NO_NODE; child_index = tree->n[child_index].next)
            inline_text(doc, tree, child_index, block, path, raw);
        return;
    }
    /* Writer's soft page breaks are derived pagination hints, not manual
       breaks. Preserve the original bytes until the paragraph is changed. */
    if (tree_is(tree, node_index, X(NS_TXT, "soft-page-break"))) {
        if (n->na || n->first != NO_NODE)
            block->ro = 1;
        return;
    }
    {
        int kind=fields_kind(tree,node_index);
        if(kind) {
            Buf value={0};
            unsigned atom;
            if(path || tree->limited || !fields_cached(tree,node_index,&value)) {
                block->ro=1;
                free(value.s);
                return;
            }
            atom=atom_path(doc,tree,n);
            doc->paths[atom].atom=kind;
            block->inline_edit=1;
            if(kind==ATOM_BOOKMARK) {
                const char *name=xml_attr(n,X(NS_TXT,"name"));
                free(value.s);
                memset(&value,0,sizeof value);
                fmt(&value,"[Bookmark: %s]",name?name:"?");
            } else if(!value.n)
                str(&value,"[Field]");
            offset=0;
            while(offset<value.n)
                append_glyph(block,utfget(value.s,value.n,&offset),atom,raw,0);
            *raw=0;
            free(value.s);
            return;
        }
    }
    /* Direct children can be retained as atomic XML while editing adjacent
     * ordinary text. Nested objects remain protected until namespace and
     * formatting scopes can be preserved safely. */
    if (tree_is(tree, node_index, X(NS_TXT, "a")) || tree_is(tree, node_index, X(NS_TXT, "note")) ||
        tree_is(tree, node_index, X(NS_DRAW, "frame")) || tree_is(tree, node_index, X(NS_DRAW, "image"))) {
        unsigned atom = path;
        size_t first = block->n;
        int link = tree_is(tree, node_index, X(NS_TXT, "a")), note = tree_is(tree, node_index, X(NS_TXT,
                "note"));
        int image = tree_is(tree, node_index, X(NS_DRAW, "image"));
        if (path || tree->limited || n->end <= n->start)
            block->ro = 1;
        else {
            atom = atom_path(doc, tree, n);
            block->inline_edit = 1;
        }
        if (link) {
            int oldro = block->ro, oldinline = block->inline_edit;
            for (child_index = n->first; child_index != NO_NODE; child_index = tree->n[child_index].next)
                inline_text(doc, tree, child_index, block, atom, raw);
            /* Linked runs retain their styles but share one immutable ancestor. */
            if (block->n == first)
                inline_marker(block, "[Link]", atom, raw);
            block->ro = oldro || block->n == first;
            block->inline_edit = oldinline;
        } else if (note)
            inline_marker(block, eq(get(n, X(NS_TXT, "note-class")), "endnote") ? "[Endnote]" : "[Footnote]", atom,
                raw);
        else {
            for (child_index = n->first; child_index != NO_NODE; child_index = tree->n[child_index].next)
                if (tree_is(tree, child_index, X(NS_DRAW, "image")))
                    image = 1;
            inline_marker(block, image ? "[Image]" : "[Frame]", atom, raw);
        }
        *raw = 0;
        return;
    }
    if (tree_is(tree, node_index, X(NS_TXT, "s")) || tree_is(tree, node_index, X(NS_TXT, "tab")) ||
        tree_is(tree,
            node_index, X(NS_TXT, "line-break"))) {
        unsigned long count = 1;
        uint32_t c = tree_is(tree, node_index, X(NS_TXT, "tab")) ? '\t' : tree_is(tree, node_index, X(NS_TXT,
                "line-break")) ? '\n' : ' ';
        if (c == ' ' && (v = xml_attr(n, X(NS_TXT, "c")))) {
            char *e;
            count = strtoul(v, &e, 10);
            if (*e || !count || count > 100000) {
                block->ro = 1;
                count = 1;
            }
        }
        for (child_index = 0; child_index < n->na; child_index++)
            if (c != ' ' || !eq(n->a[child_index].name, X(NS_TXT, "c")))
                block->ro = 1;
        if (n->first != NO_NODE)
            block->ro = 1;
        while (count--)
            append_glyph(block, c, path, raw, 0);
        return;
    }
    block->ro = 1;
}

/* Determine whether the list style at this level is numbered. */
static int ordered(Doc *doc, const char *name, int level)
{
    Style *style = style_find(doc, name, "list");
    char num[16];
    size_t i;
    if (!style)
        return 0;
    snprintf(num, sizeof num, "%d", level);
    for (i = 0; i < style->nprop; i++)
        if (eq(style->prop[i].element, "list-level") && eq(style->prop[i].key, num))
            return 1;
    return 0;
}

/* ODF numbered list styles may start at a value other than 1. */
static int list_value(const char *value, int fallback)
{
    char *end;
    long n;
    if (!value || !*value)
        return fallback;
    n = strtol(value, &end, 10);
    return !*end && n > 0 && n < 1000000 ? (int) n : fallback;
}

static int list_start(Doc *doc, const char *name, int level)
{
    Style *s = style_find(doc, name, "list");
    char key[16];
    size_t i;
    snprintf(key, sizeof key, "%d", level);
    if (s)
        for (i = 0; i < s->nprop; i++)
            if (eq(s->prop[i].element, "list-start") && eq(s->prop[i].key, key))
                return list_value(s->prop[i].value, 1);
    return 1;
}

static const char *list_style_name(XmlTree *tree, size_t i)
{
    const char *name = get(&tree->n[i], X(NS_TXT, "style-name"));
    while (!*name && (i = tree_ancestor(tree, tree->n[i].parent, X(NS_TXT, "list"))) != NO_NODE)
        name = get(&tree->n[i], X(NS_TXT, "style-name"));
    return name;
}

/* Explicit continue-list points to the unique earlier list ID; implicit
 * continue-numbering finds an earlier completed list of the same style
 * and depth. A first-item start-value takes precedence over either. */
static int list_continue(XmlTree *tree, size_t i, const char *style, int depth, int fallback)
{
    const char *ref = xml_attr(&tree->n[i], X(NS_TXT, "continue-list"));
    const char *cont = xml_attr(&tree->n[i], X(NS_TXT, "continue-numbering"));
    size_t j, found = NO_NODE;
    if (ref && *ref) {
        for (j = 0; j < tree->count; j++) {
            const char *id = xml_attr(&tree->n[j], X(NS_XML, "id"));
            const char *legacy = xml_attr(&tree->n[j], X(NS_TXT, "id"));
            if ((id && eq(id, ref)) || (legacy && eq(legacy, ref))) {
                if (found != NO_NODE)
                    return fallback;
                found = j;
            }
        }
        if (found < i && tree->n[found].list_depth == depth)
            return tree->n[found].list_end;
        return fallback;
    }
    if (cont && (eq(cont, "true") || eq(cont, "1"))) {
        for (j = i; j--;) {
            if (tree->n[j].list_depth == depth && eq(list_style_name(tree, j), style))
                return tree->n[j].list_end;
        }
    }
    return fallback;
}

/* Project the XML document into its sequence of editable and protected blocks. */
static void project(Doc *doc, XmlTree *tree, size_t i, Block context)
{
    XmlNode *n = &tree->n[i];
    size_t j;
    Block b;
    int raw = 0;
    if (n->kind != XN_ELEMENT || tree_is(tree, i, X(NS_TXT, "soft-page-break")))
        return;
    if (tree_is(tree, i, X(NS_TXT, "list"))) {
        int number = 0, first = 1;
        size_t before = doc->n;
        const char *style = list_style_name(tree, i);
        context.list = i;
        context.list_level++;
        context.list_ordered = ordered(doc, style, context.list_level);
        if (context.list_ordered)
            number = list_continue(tree, i, style, context.list_level, list_start(doc, style,
                    context.list_level) - 1);
        for (j = n->first; j != NO_NODE; j = tree->n[j].next) {
            size_t k;
            if (!tree_is(tree, j, X(NS_TXT, "list-item")) && !tree_is(tree, j, X(NS_TXT, "list-header"))) {
                if (!tree_is(tree, j, X(NS_TXT, "soft-page-break")))
                    project(doc, tree, j, context);
                continue;
            }
            context.item = j;
            first = !tree_is(tree, j, X(NS_TXT, "list-header"));
            if (first) {
                number++;
                if (*get(&tree->n[j], X(NS_TXT, "start-value"))) {
                    char *e;
                    long v = strtol(get(&tree->n[j], X(NS_TXT, "start-value")), &e, 10);
                    if (!*e && v > 0 && v < 1000000)
                        number = (int) v;
                }
            }
            context.list_number = number;
            for (k = tree->n[j].first; k != NO_NODE; k = tree->n[k].next) {
                size_t was = doc->n;
                context.list_first = first;
                project(doc, tree, k, context);
                if (doc->n > was)
                    first = 0;
            }
        }
        if (context.list_ordered) {
            n->list_depth = context.list_level;
            n->list_end = number;
        }
        if (doc->n > before)
            return;
    }
    if (tree_is(tree, i, X(NS_TABLE, "table"))) {
        TableMap table_map;
        if (table_map_build(tree, i, &table_map)) {
            size_t q, nt = doc->n;
            for (q = 0; q < table_map.nc; q++) {
                TableCell *c = &table_map.cell[q];
                TableRow *r = &table_map.row[c->row_index];
                Block sub = context;
                size_t before = doc->n;
                /* Covered slots are not independent editable cells: retaining
                   their source bytes avoids duplicated or misplaced content. */
                if (c->covered)
                    continue;
                sub.table = i;
                sub.row = r->node;
                sub.cell = c->node;
                sub.table_row = r->row;
                sub.table_col = c->col;
                sub.table_rrepeat = r->repeat;
                sub.table_crepeat = c->repeat;
                sub.table_rspan = c->rspan;
                sub.table_cspan = c->cspan;
                sub.table_header = r->header;
                sub.ro = context.ro || c->ro;
                /* A list within a cell has its own independent list hierarchy. */
                sub.list = sub.item = NO_NODE;
                sub.list_level = sub.list_first = sub.list_number = sub.list_ordered = 0;
                for (j = tree->n[c->node].first; j != NO_NODE; j = tree->n[j].next)
                    if (!tree_is(tree, j, X(NS_TXT, "soft-page-break")))
                        project(doc, tree, j, sub);
                if (doc->n == before)
                    project(doc, tree, c->node, sub);
            }
            table_map_free(&table_map);
            if (doc->n > nt)
                return;
        }
    }
    if (tree_is(tree, i, X(NS_TXT, "section")) && !eq(get(n, X(NS_TXT, "protected")), "true") && !xml_attr(n,
            X(NS_TXT,
                "protection-key"))) {
        size_t before = doc->n;
        for (j = n->first; j != NO_NODE; j = tree->n[j].next)
            if (tree_is(tree, j, X(NS_TXT, "section-source")))
                break;
        if (j == NO_NODE) {
            for (j = n->first; j != NO_NODE; j = tree->n[j].next)
                project(doc, tree, j, context);
            if (doc->n > before)
                return;
        }
    }
    /* Our cached contents are visible as protected paragraphs. Other
     * applications' indexes remain opaque: their layout may be complex. */
    if ((tree_is(tree, i, X(NS_TXT, "table-of-content")) && eq(get(n, X(NS_TXT, "name")), "Oddtext Contents")) ||
        (tree_is(tree, i, X(NS_TXT, "illustration-index")) && eq(get(n, X(NS_TXT, "name")), "Oddtext Figures")) ||
        (tree_is(tree, i, X(NS_TXT, "table-index")) && eq(get(n, X(NS_TXT, "name")), "Oddtext Tables"))) {
        for (j = n->first; j != NO_NODE; j = tree->n[j].next)
            if (tree_is(tree, j, X(NS_TXT, "index-body"))) {
                size_t k = tree->n[j].first, before = doc->n;
                Block sub = context;
                sub.ro = 1;
                if (k == NO_NODE || tree->n[k].kind != XN_COMMENT || !eq(tree->n[k].value,
                        "Oddtext unpaginated cache"))
                    break;
                for (k = tree->n[k].next; k != NO_NODE; k = tree->n[k].next) {
                    if (tree_is(tree, k, X(NS_TXT, "p")))
                        project(doc, tree, k, sub);
                    else if (tree_is(tree, k, X(NS_TXT, "index-title"))) {
                        size_t q;
                        for (q = tree->n[k].first; q != NO_NODE; q = tree->n[q].next)
                            if (tree_is(tree, q, X(NS_TXT, "p")))
                                project(doc, tree, q, sub);
                    }
                }
                if (doc->n > before)
                    return;
            }
    }
    b = context;
    b.node = i;
    b.parent = n->parent;
    b.start = n->start;
    b.end = n->end;
    b.out_start = n->start;
    b.original = 1;
    b.open = opentag(doc->xml, n->start, n->open_end);
    b.close = closetag(doc->xml, n->start);
    b.style = xs(get(n, X(NS_TXT, "style-name")));
    b.label = xs(strrchr(n->name, '|') ? strrchr(n->name, '|') + 1 : n->name);
    b.heading = tree_is(tree, i, X(NS_TXT, "h"));
    if (b.heading) {
        int l = atoi(get(n, X(NS_TXT, "outline-level")));
        if (l >= 1 && l <= 10)
            b.heading = l;
    }
    b.join_safe = b.style_safe = 1;
    b.ro = !(b.heading || tree_is(tree, i, X(NS_TXT, "p")));
    for (j = 0; j < n->na; j++)
        if (!eq(n->a[j].name, X(NS_TXT, "style-name"))) {
            b.join_safe = 0;
            if (!b.heading || !eq(n->a[j].name, X(NS_TXT, "outline-level")))
                b.style_safe = 0;
        }
    if (tree_is(tree, i, X(NS_TXT, "sequence-decls")) || tree_is(tree, i, X(NS_TXT, "variable-decls")) ||
        tree_is(tree,
            i, X(NS_TXT, "user-field-decls")) || tree_is(tree, i, X(NS_TXT, "dde-connection-decls")) || tree_is(tree, i,
            X(NS_OFF, "forms")))
        b.invisible = 1;
    if (tree_is(tree, i, X(NS_TXT, "tracked-changes"))) {
        b.invisible = 1;
        doc->tracked = 1;
    }
    if (!b.ro) {
        for (j = n->first; j != NO_NODE; j = tree->n[j].next)
            inline_text(doc, tree, j, &b, 0, &raw);
        if (raw && b.n && b.g[b.n - 1].ch == ' ')
            b.n--;
    }
    if (context.ro)
        b.ro = 1;
    if (b.inline_edit) {
        if (b.ro || doc->tracked)
            b.inline_edit = 0;
        b.ro = 1;
    }
    if (!b.ro) {
        const char *ns = strstr(b.open, "xmlns");
        if (ns && (!strstr(b.open, "xmlns:text=\"" NS_TXT "\"") || strstr(ns + 5, " xmlns")))
            b.style_safe = b.join_safe = 0;
    }
    n->block = doc->n;
    doc_insert(doc, doc->n, b);
}

/* Build the XML index used for document projection. */
static int prepare_tree(XmlTree *tree, char *xml, size_t len, SourceVersion *source, size_t *body)
{
    size_t i;
    memset(source, 0, sizeof *source);
    source->xml = xml;
    source->len = len;
    *body = NO_NODE;
    if (!tree_parse(tree, 0, "content.xml", xml, len))
        return 0;
    for (i = 0; i < tree->count; i++) {
        XmlNode *node = &tree->n[i];
        if (node->kind != XN_ELEMENT)
            continue;
        if (tree_is(tree, i, X(NS_OFF, "body")) && tree_is(tree, node->parent, X(NS_OFF, "document-content")))
            source->body_start = node->start;
        if (tree_is(tree, i, X(NS_OFF, "text")) && tree_is(tree, node->parent, X(NS_OFF, "body"))) {
            *body = i;
            source->text_end = node->close_start;
            if (node->close_start < node->open_end) {
                err("Empty self-closing office:text not supported");
                return 0;
            }
        }
        if (tree_is(tree, node->parent, X(NS_OFF, "document-content"))) {
            if (tree_is(tree, i, X(NS_OFF, "automatic-styles"))) {
                source->auto_start = node->start;
                source->auto_present = node->close_start < node->open_end ? 2 : 1;
                source->auto_end = source->auto_present == 2 ? node->start : node->close_start;
            }
            if (tree_is(tree, i, X(NS_OFF, "font-face-decls"))) {
                source->font_present = node->close_start < node->open_end ? 2 : 1;
                source->font_end = source->font_present == 2 ? node->start : node->close_start;
            }
        }
        if (tree_is(tree, i, X(NS_TXT, "tracked-changes")))
            source->tracked = 1;
    }
    if (*body == NO_NODE || !source->body_start) {
        err("No supported office:text body");
        return 0;
    }
    return 1;
}

/* Activate a stored source revision for projection. */
static void activate(Doc *doc, SourceVersion *source, XmlTree *t, size_t body)
{
    if (doc->tree) {
        tree_free(doc->tree);
        free(doc->tree);
    }
    doc->tree = t;
    doc->body_node = body;
    doc->xml = source->xml;
    doc->len = source->len;
    doc->body_start = source->body_start;
    doc->text_end = source->text_end;
    doc->auto_start = source->auto_start;
    doc->auto_end = source->auto_end;
    doc->auto_present = source->auto_present;
    doc->font_end = source->font_end;
    doc->font_present = source->font_present;
    doc->tracked = source->tracked;
}

/* Build the document projection from its current XML source. */
static void projection(Doc *doc)
{
    size_t i;
    Block ctx;
    int visible = 0;
    for (i = 0; i < doc->n; i++)
        block_free(&doc->b[i]);
    doc->n = 0;
    memset(&ctx, 0, sizeof ctx);
    ctx.node = ctx.parent = ctx.top = ctx.list = ctx.item = ctx.table = ctx.row = ctx.cell = NO_NODE;
    for (i = doc->tree->n[doc->body_node].first; i != NO_NODE; i = doc->tree->n[i].next) {
        ctx.top = i;
        project(doc, doc->tree, i, ctx);
    }
    for (i = 0; i < doc->n; i++) {
        if (!doc->b[i].invisible)
            visible = 1;
        if (doc->tracked) {
            doc->b[i].ro = 1;
            doc->b[i].inline_edit = 0;
        }
    }
    if (!visible) {
        Block block = new_block(NULL);
        block.parent = doc->body_node;
        block.ro = doc->tracked;
        doc_insert(doc, doc->n, block);
    }
}

/* Store a new immutable source revision. */
static void source_add(Doc *doc, SourceVersion v)
{
    if (doc->nsource == doc->csource) {
        doc->csource = doc->csource ? doc->csource * 2 : 8;
        doc->sources = xrealloc(doc->sources, doc->csource * sizeof *doc->sources);
    }
    doc->source = doc->nsource;
    doc->sources[doc->nsource++] = v;
    doc->source_bytes += v.len;
}

/* Rebuild the document projection after a structural XML edit.
 * On success, ownership of xml->s transfers to the document revision list
 * and the caller's buffer is cleared; on failure it remains with the caller. */
int doc_rebase(Doc *doc, Buf *xml)
{
    XmlTree *tree = calloc(1, sizeof *tree);
    SourceVersion source;
    size_t body;
    if (!tree)
        return 0;
    if (doc->tracked || doc->source_bytes + xml->n > 8u * 1024u * 1024u) {
        free(tree);
        err("Structural revision limit reached or tracked changes present; save and reopen");
        return 0;
    }
    if (!prepare_tree(tree, xml->s, xml->n, &source, &body)) {
        tree_free(tree);
        free(tree);
        return 0;
    }
    source_add(doc, source);
    xml->s = NULL;
    xml->n = xml->cap = 0;
    activate(doc, &source, tree, body);
    read_styles(doc, tree, 0);
    projection(doc);
    return 1;
}

/* Restore a previously stored source revision. */
int doc_select_source(Doc *doc, size_t source)
{
    XmlTree *tree;
    SourceVersion v;
    size_t body;
    if (doc->source == source)
        return 1;
    if (source >= doc->nsource)
        return 0;
    tree = calloc(1, sizeof *tree);
    if (!tree)
        return 0;
    v = doc->sources[source];
    if (!prepare_tree(tree, v.xml, v.len, &v, &body)) {
        tree_free(tree);
        free(tree);
        return 0;
    }
    doc->source = source;
    activate(doc, &v, tree, body);
    return 1;
}

/* Validate XML before accepting a document edit. */
int doc_validate_xml(const char *xml, size_t len)
{
    return xml_validate(xml, len);
}

/* Parse the source XML and initialise the document representation.
 * The document takes ownership of xml; the styles input is copied. */
int doc_parse(Doc *doc, char *xml, size_t len, const char *styles, size_t slen)
{
    XmlTree *tree = calloc(1, sizeof *tree), st = {0};
    SourceVersion source;
    size_t body;
    style_cache_forget(doc);
    doc->xml = xml;
    doc->len = len;
    doc->styles_xml = xn(styles ? styles : "", slen);
    doc->styles_len = slen;
    doc->paths = xmalloc(32 * sizeof *doc->paths);
    doc->cp = 32;
    doc->np = 1;
    memset(doc->paths, 0, sizeof *doc->paths);
    if (!tree)
        return 0;
    if (styles && slen) {
        if (!tree_parse(&st, 1, "styles.xml", styles, slen)) {
            tree_free(&st);
            free(tree);
            return 0;
        }
        read_styles(doc, &st, 1);
        tree_free(&st);
    }
    if (!prepare_tree(tree, xml, len, &source, &body)) {
        tree_free(tree);
        free(tree);
        return 0;
    }
    source_add(doc, source);
    activate(doc, &source, tree, body);
    read_styles(doc, tree, 0);
    projection(doc);
    return 1;
}

/* Release document-owned allocations and revision history. */
void doc_free(Doc *doc)
{
    size_t i, j;
    style_cache_forget(doc);
    for (i = 0; i < doc->n; i++)
        block_free(&doc->b[i]);
    for (i = 0; i < doc->ns; i++) {
        Style *style = &doc->styles[i];
        free(style->name);
        free(style->parent);
        free(style->family);
        free(style->display);
        free(style->raw);
        for (j = 0; j < style->nprop; j++) {
            free(style->prop[j].element);
            free(style->prop[j].key);
            free(style->prop[j].value);
        }
        free(style->prop);
    }
    for (i = 1; i < doc->np; i++) {
        free(doc->paths[i].open);
        free(doc->paths[i].close);
        free(doc->paths[i].name);
    }
    for (i = 0; i < doc->nf; i++) {
        free(doc->faces[i].name);
        free(doc->faces[i].family);
    }
    free(doc->faces);
    for (i = 0; i < doc->nv; i++)
        free(doc->versions[i].xml);
    free(doc->versions);
    for (i = 0; i < doc->nm; i++)
        free(doc->metadata[i].xml);
    free(doc->metadata);
    free(doc->b);
    if (doc->tree) {
        tree_free(doc->tree);
        free(doc->tree);
    }
    if (doc->nsource) {
        for (i = 0; i < doc->nsource; i++)
            free(doc->sources[i].xml);
        free(doc->sources);
    } else
        free(doc->xml);
    free(doc->styles_xml);
    free(doc->styles);
    free(doc->paths);
    free(doc->file);
    package_free_pictures(doc);
    memset(doc, 0, sizeof *doc);
}

/* Construct an editable block for a newly created paragraph. */
Block new_block(const Block *prev)
{
    Block block;
    Buf buffer = {0};
    memset(&block, 0, sizeof block);
    block.node = NO_NODE;
    block.parent = prev ? prev->parent : NO_NODE;
    block.top = prev ? prev->top : NO_NODE;
    block.list = prev ? prev->list : NO_NODE;
    block.item = prev ? prev->item : NO_NODE;
    block.table = prev ? prev->table : NO_NODE;
    block.row = prev ? prev->row : NO_NODE;
    block.cell = prev ? prev->cell : NO_NODE;
    if (prev) {
        block.list_level = prev->list_level;
        block.list_number = prev->list_number;
        block.list_ordered = prev->list_ordered;
        block.table_row = prev->table_row;
        block.table_col = prev->table_col;
        block.table_rrepeat = prev->table_rrepeat;
        block.table_crepeat = prev->table_crepeat;
        block.table_rspan = prev->table_rspan;
        block.table_cspan = prev->table_cspan;
        block.table_header = prev->table_header;
        block.empty_path = prev->empty_path;
    }
    block.changed = 1;
    block.join_safe = block.style_safe = 1;
    block.style = xs(prev && !prev->heading ? prev->style : "");
    block.label = xs("p");
    str(&buffer, "<text:p xmlns:text=\"" NS_TXT "\"");
    if (*block.style) {
        str(&buffer, " text:style-name=\"");
        escxml(&buffer, block.style);
        str(&buffer, "\"");
    }
    str(&buffer, ">");
    block.open = buffer.s;
    block.close = xs("</text:p>");
    return block;
}

/* A direct break-before belongs to the existing paragraph. Do not repeat
 * it on Enter. Named styles intentionally retain their shared semantics. */
int doc_split(Doc *doc, size_t idx, size_t pos)
{
    Block *block = &doc->b[idx], n;
    Style *s;
    Resolved resolved;
    int clear = 0;
    if (block->ro)
        return 0;
    n = new_block(block);
    s = style_find(doc, n.style, "paragraph");
    resolved = style_resolve(doc, &n, 0, P_BREAK);
    if (s && s->automatic && resolved.source == s && resolved.value && eq(resolved.value, "page"))
        clear = 1;
    glyph_insert(&n, 0, block->g ? block->g + pos : NULL, block->n - pos);
    if (clear) {
        /* Stage the new paragraph so cloning sees the original style, and
         * refuse the split if that style cannot be preserved safely. */
        doc_insert(doc, idx + 1, n);
        if (!style_edit_para(doc, idx + 1, P_BREAK, "auto")) {
            block_free(&doc->b[idx + 1]);
            memmove(&doc->b[idx + 1], &doc->b[idx + 2], (doc->n - idx - 2)*sizeof *doc->b);
            doc->n--;
            return 0;
        }
    } else
        doc_insert(doc, idx + 1, n);
    block = &doc->b[idx];
    glyph_delete(block, pos, block->n - pos);
    block->changed = 1;
    return 1;
}

/* Join compatible adjacent document blocks. */
int doc_join(Doc *d, size_t idx, size_t next)
{
    Block *a = &d->b[idx], *b = &d->b[next];
    size_t i;
    if (a->parent != b->parent || a->ro || b->ro || a->heading || b->heading || !eq(a->style, b->style))
        return 0;
    /* Never discard IDs or other structural attributes of the second block. */
    if (!b->join_safe)
        return 0;
    if (a->original && b->original)
        for (i = a->end; i < b->start; i++)
            if (!isspace((unsigned char) d->xml[i])) {
                /* hidden intermediate blocks are permitted only on subsequent joins */
                size_t j;
                int covered = 0;
                for (j = idx + 1; j < next; j++)
                    if (d->b[j].hidden && d->b[j].original && i >= d->b[j].start && i < d->b[j].end) {
                        i = d->b[j].end - 1;
                        covered = 1;
                        break;
                    }
                if (!covered)
                    return 0;
            }
    glyph_insert(a, a->n, b->g, b->n);
    a->changed = 1;
    b->hidden = 1;
    return 1;
}

/* Change the style of a document block. */
int doc_restyle(Doc *doc, size_t idx, const char *style, int heading)
{
    Block *block = &doc->b[idx];
    Buf buffer = {0};
    char *name = xs(style);
    if (block->ro || !block->style_safe) {
        free(name);
        return 0;
    }
    str(&buffer, heading ? "<text:h xmlns:text=\"" NS_TXT "\"" : "<text:p xmlns:text=\"" NS_TXT "\"");
    if (heading)
        fmt(&buffer, " text:outline-level=\"%d\"", heading);
    if (*name) {
        str(&buffer, " text:style-name=\"");
        escxml(&buffer, name);
        str(&buffer, "\"");
    }
    str(&buffer, ">");
    free(block->open);
    free(block->close);
    free(block->style);
    free(block->label);
    block->open = buffer.s;
    block->close = xs(heading ? "</text:h>" : "</text:p>");
    block->style = name;
    block->label = xs(heading ? "h" : "p");
    block->heading = heading;
    block->join_safe = !heading;
    block->changed = 1;
    return 1;
}

/* Construct an inline style path for a formatting override. */
unsigned style_overlay(Doc *doc, unsigned path, unsigned bit, int on)
{
    if (bit == SUPER || bit == SUB)
        return style_edit_char(doc, path, P_POSITION,
            on ? (bit == SUPER ? "super 58%" : "sub 58%") : "0% 100%");
    {
        int p = bit == BOLD ? P_WEIGHT : bit == ITALIC ? P_ITALIC : bit == STRIKE ? P_STRIKE : P_UNDER;
        return style_edit_char(doc, path, p,
            on ? (bit == BOLD ? "bold" : bit == ITALIC ? "italic" : "solid") : ((bit == UNDER ||
                    bit == STRIKE) ? "none" : "normal"));
    }
}

/* Emit opening tags for an inline formatting path. */
static void openpath(Doc *doc, Buf *out, unsigned path)
{
    if (!path)
        return;
    openpath(doc, out, doc->paths[path].parent);
    str(out, doc->paths[path].open);
}

/* Emit closing tags for an inline formatting path. */
static void closepath(Doc *doc, Buf *out, unsigned path)
{
    while (path) {
        str(out, doc->paths[path].close);
        path = doc->paths[path].parent;
    }
}

/* Serialize a block while preserving original XML where possible. */
void doc_emit_block(Doc *doc, Buf *out, Block *block)
{
    size_t j;
    unsigned path = 0;
    if (block->hidden)
        return;
    if (block->original && !block->changed) {
        add(out, doc->xml + block->start, block->end - block->start);
        return;
    }
    str(out, block->open);
    if (!block->n && block->empty_path) {
        openpath(doc, out, block->empty_path);
        closepath(doc, out, block->empty_path);
    }
    for (j = 0; j < block->n; j++) {
        Glyph glyph = block->g[j];
        unsigned atom = path_atom(doc, glyph.path);
        if (atom) {
            closepath(doc, out, path);
            path = 0;
            str(out, doc->paths[atom].open);
            while (j + 1 < block->n && path_atom(doc, block->g[j + 1].path) == atom)
                j++;
            continue;
        }
        if (glyph.path != path) {
            closepath(doc, out, path);
            openpath(doc, out, glyph.path);
            path = glyph.path;
        }
        if (glyph.ch == ' ') {
            size_t k = j + 1;
            while (k < block->n && block->g[k].ch == ' ' && block->g[k].path == path)
                k++;
            fmt(out, "<text:s xmlns:text=\"" NS_TXT "\" text:c=\"%lu\"/>", (unsigned long)(k - j));
            j = k - 1;
        } else if (glyph.ch == '\t')
            str(out, "<text:tab xmlns:text=\"" NS_TXT "\"/>");
        else if (glyph.ch == '\n')
            str(out, "<text:line-break xmlns:text=\"" NS_TXT "\"/>");
        else if (glyph.ch == '&')
            str(out, "&amp;");
        else if (glyph.ch == '<')
            str(out, "&lt;");
        else if (glyph.ch == '>')
            str(out, "&gt;");
        else
            utfput(out, glyph.ch);
    }
    closepath(doc, out, path);
    str(out, block->close);
}

/* Mark styles used by the generated document content. */
static void mark_style(Doc *doc, const char *name, const char *family, unsigned char *used, int depth)
{
    Style *style = style_find(doc, name, family);
    if (!style || depth > 64)
        return;
    if (style->generated) {
        size_t i = (size_t)(style - doc->styles);
        if (used[i])
            return;
        used[i] = 1;
    }
    if (*style->parent)
        mark_style(doc, style->parent, family, used, depth + 1);
}

/* Serialize the generated font-face declarations. */
static void generated_faces(Doc *doc, Buf *out, unsigned char *faces)
{
    size_t i;
    for (i = 0; i < doc->nf; i++)
        if (faces[i]) {
            str(out, "<style:font-face xmlns:style=\"" NS_STY "\" xmlns:svg=\"" NS_SVG "\" style:name=\"");
            escxml(out, doc->faces[i].name);
            str(out, "\" svg:font-family=\"");
            escxml(out, doc->faces[i].family);
            str(out, "\"/>");
        }
}

/* Serialize the generated style definitions required by the document. */
static void genstyles(Doc *doc, Buf *out, unsigned char *used)
{
    size_t i;
    for (i = 0; i < doc->ns; i++)
        if (used[i])
            str(out, doc->styles[i].raw);
}

/* Insert generated XML into the appropriate source section. */
static void insert_section(Doc *doc, Buf *out, size_t *c, int present, size_t at, const char *tag,
    unsigned char *used,
    int font)
{
    if (at < *c)
        return;
    add(out, doc->xml + *c, at - *c);
    *c = at;
    if (present == 2) {
        size_t e = tagend(doc->xml, doc->len, at);
        char *op = opentag(doc->xml, at, e), *cl = closetag(doc->xml, at);
        str(out, op);
        if (font)
            generated_faces(doc, out, used);
        else
            genstyles(doc, out, used);
        str(out, cl);
        free(op);
        free(cl);
        *c = e;
    } else {
        if (!present)
            fmt(out, "<office:%s xmlns:office=\"" NS_OFF "\">", tag);
        if (font)
            generated_faces(doc, out, used);
        else
            genstyles(doc, out, used);
        if (!present)
            fmt(out, "</office:%s>", tag);
    }
}

/* Assemble the current content.xml from source ranges and edited blocks. */
void doc_xml(Doc *doc, Buf *out)
{
    size_t i, c = 0;
    unsigned char *used = calloc(doc->ns + 1, 1), *faces = calloc(doc->nf + 1, 1);
    int any = 0, anyfont = 0;
    if (!used || !faces) {
        fputs("Out of memory\n", stderr);
        exit(2);
    }
    for (i = 0; i < doc->n; i++) {
        Block *block = &doc->b[i];
        size_t j;
        unsigned prev = (unsigned) - 1;
        if (block->hidden || !block->changed)
            continue;
        mark_style(doc, block->style, "paragraph", used, 0);
        if (!block->n && block->empty_path) {
            unsigned p = block->empty_path;
            while (p) {
                mark_style(doc, doc->paths[p].name, "text", used, 0);
                p = doc->paths[p].parent;
            }
        }
        for (j = 0; j < block->n; j++) {
            unsigned path = block->g[j].path;
            if (path == prev)
                continue;
            prev = path;
            while (path) {
                mark_style(doc, doc->paths[path].name, "text", used, 0);
                path = doc->paths[path].parent;
            }
        }
    }
    for (i = 0; i < doc->ns; i++)
        if (used[i]) {
            size_t j, k;
            any = 1;
            for (j = 0; j < doc->styles[i].nprop; j++)
                if (eq(doc->styles[i].prop[j].key, X(NS_STY, "font-name")))
                    for (k = 0; k < doc->nf; k++)
                        if (doc->faces[k].generated && eq(doc->faces[k].name, doc->styles[i].prop[j].value)) {
                            size_t q;
                            for (q = 0; q < doc->nf; q++)
                                if (!doc->faces[q].generated && face_in_source(doc, &doc->faces[q]) &&
                                    eq(doc->faces[q].name, doc->faces[k].name))
                                    break;
                            if (q == doc->nf) {
                                faces[k] = 1;
                                anyfont = 1;
                            }
                        }
        }
    if (anyfont) {
        size_t at = doc->font_present ? doc->font_end : doc->body_start;
        if (!doc->font_present && doc->auto_present) {
            /* locate start of automatic-styles, not its end */
            size_t pos = doc->auto_start;
            at = pos;
        }
        insert_section(doc, out, &c, doc->font_present, at, "font-face-decls", faces, 1);
    }
    if (any) {
        size_t at = doc->auto_present ? doc->auto_end : doc->body_start;
        insert_section(doc, out, &c, doc->auto_present, at, "automatic-styles", used, 0);
    }
    for (i = 0; i < doc->n; i++) {
        Block *b = &doc->b[i];
        if (b->original) {
            if (b->start >= c)
                add(out, doc->xml + c, b->start - c);
            b->out_start = out->n;
            doc_emit_block(doc, out, b);
            c = b->end;
        } else {
            if (c < doc->text_end && i == 0) {
                size_t j = 0;
                while (j < doc->n && !doc->b[j].original)
                    j++;
                {
                    size_t at = j < doc->n ? doc->b[j].start : doc->text_end;
                    if (at > c) {
                        add(out, doc->xml + c, at - c);
                        c = at;
                    }
                }
            }
            b->out_start = out->n;
            doc_emit_block(doc, out, b);
        }
    }
    if (c < doc->len)
        add(out, doc->xml + c, doc->len - c);
    free(used);
    free(faces);
}
