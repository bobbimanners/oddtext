/* Native ODF outline numbering. Heading labels are derived display data,
 * never part of paragraph glyphs or document text. */
#include "numbering.h"
#define T(x) NS_TXT "|" x
#define S(x) NS_STY "|" x
#define O(x) NS_OFF "|" x

static int integer(const char *s, int low, int high, int fallback)
{
    char *end;
    long n;
    if (!s)
        return fallback;
    n = strtol(s, &end, 10);
    return *s && !*end && n >= low && n <= high ? (int)n : -1;
}

static int label_string(const char *s)
{
    size_t i;
    if (!s)
        return 1;
    if (strlen(s) >= 16)
        return 0;
    for (i = 0; s[i]; i++)
        if ((unsigned char)s[i] < 32 || (unsigned char)s[i] > 126)
            return 0;
    return 1;
}

static size_t find_outline(XmlTree *tree, size_t *styles)
{
    size_t i, node = NO_NODE;
    *styles = NO_NODE;
    for (i = 0; i < tree->count; i++)
        if (tree_is(tree, i, O("styles"))) {
            if (*styles != NO_NODE)
                return NO_NODE;
            *styles = i;
        }
    if (*styles == NO_NODE)
        return NO_NODE;
    for (i = tree->n[*styles].first; i != NO_NODE; i = tree->n[i].next)
        if (tree_is(tree, i, T("outline-style"))) {
            if (node != NO_NODE) {
                *styles = NO_NODE;
                return NO_NODE;
            }
            node = i;
        }
    return node;
}

static size_t find_level(XmlTree *tree, size_t root, int level)
{
    size_t i;
    if (root == NO_NODE)
        return NO_NODE;
    for (i = tree->n[root].first; i != NO_NODE; i = tree->n[i].next)
        if (integer(xml_attr(&tree->n[i], T("level")), 1, 10, -1) == level)
            return i;
    return NO_NODE;
}

int outline_rules(Doc *doc, OutlineRule rules[OUTLINE_LEVELS])
{
    XmlTree tree = {0};
    size_t root, styles, i, len;
    const char *raw = style_xml(doc, &len);
    int k, ok = 0, seen[10] = {0};
    memset(rules, 0, OUTLINE_LEVELS*sizeof *rules);
    for (k = 0; k < OUTLINE_LEVELS; k++) {
        rules[k].start = rules[k].levels = 1;
        strcpy(rules[k].suffix, ".");
    }
    if (!strstr(raw,"outline-style"))
        return 1;
    if (!tree_parse(&tree, 1, "styles.xml", raw, len) || tree.limited)
        goto done;
    root = find_outline(&tree, &styles);
    if (styles == NO_NODE)
        goto done;
    if (root != NO_NODE)
        for (i = tree.n[root].first; i != NO_NODE; i = tree.n[i].next) {
            XmlNode *n = &tree.n[i];
            const char *f, *pre, *suf, *sync;
            OutlineRule *r;
            if (n->kind != XN_ELEMENT)
                continue;
            k = integer(xml_attr(n, T("level")), 1, 10, -1);
            if (k < 1)
                goto done;
            r = &rules[k - 1];
            if (seen[k - 1]++)
                goto done;
            f = xml_attr(n, S("num-format"));
            pre = xml_attr(n, S("num-prefix"));
            suf = xml_attr(n, S("num-suffix"));
            sync = xml_attr(n, S("num-letter-sync"));
            r->levels = integer(xml_attr(n, T("display-levels")), 1, k, 1);
            r->start = integer(xml_attr(n, T("start-value")), 1, 999999, 1);
            if (!tree_is(&tree, i, T("outline-level-style-number")) ||
                (f && *f && (f[1] || !strchr("1aAiI", *f))) ||
                r->levels < 1 || r->start < 1 || !label_string(pre) ||
                !label_string(suf) || (sync && strcmp(sync,"false"))) {
                r->protected_level = 1;
                r->levels = r->start = 1;
                continue;
            }
            r->format = f && *f ? *f : 0;
            strcpy(r->prefix, pre ? pre : "");
            strcpy(r->suffix, suf ? suf : "");
        }
    ok = 1;
done:
    tree_free(&tree);
    return ok;
}

static void number(Buf *out, char format, unsigned n)
{
    static const unsigned values[] = {1000,900,500,400,100,90,50,40,10,9,5,4,1};
    static const char *const romans[] = {"M","CM","D","CD","C","XC","L","XL","X","IX","V","IV","I"};
    int k;
    if ((format == 'a' || format == 'A') && n) {
        char text[16];
        size_t z = 0;
        while (n && z < sizeof text) {
            n--;
            text[z++] = (char)((format == 'a' ? 'a' : 'A') + n%26);
            n /= 26;
        }
        while (z)
            add(out, text + --z, 1);
    } else if ((format == 'i' || format == 'I') && n && n <= 3999) {
        for (k = 0; k < 13; k++)
            while (n >= values[k]) {
                const char *p;
                for (p = romans[k]; *p; p++) {
                    char c = format == 'i' ? (char)(*p + 'a' - 'A') : *p;
                    add(out, &c, 1);
                }
                n -= values[k];
            }
    } else
        fmt(out, "%u", n);
}

static void label(const OutlineRule rules[10], int level, const unsigned counts[10], Buf *out)
{
    const OutlineRule *r = &rules[level];
    int k, first = 1;
    if (!r->format || r->protected_level)
        return;
    str(out, r->prefix);
    for (k = level - r->levels + 1; k <= level; k++) {
        if (!rules[k].format || rules[k].protected_level)
            continue;
        if (!first)
            str(out, ".");
        number(out, rules[k].format, counts[k]);
        first = 0;
    }
    str(out, r->suffix);
}

/* Chapter prefixes omit the heading's decorative prefix and suffix. */
void outline_number(const OutlineRule rules[10], int level, const unsigned counts[10], Buf *out)
{
    OutlineRule copy[10];
    memcpy(copy,rules,sizeof copy);
    copy[level].prefix[0]=copy[level].suffix[0]=0;
    label(copy,level,counts,out);
}

void outline_example(const OutlineRule rules[10], int level, Buf *out)
{
    unsigned counts[10];
    int k;
    for (k = 0; k < 10; k++)
        counts[k] = rules[k].start;
    label(rules, level, counts, out);
}

void outline_refresh(Doc *doc)
{
    OutlineRule rules[10];
    unsigned counts[10] = {0};
    size_t i;
    int k, l, enabled = 0, valid = outline_rules(doc, rules);
    for (k = 0; valid && k < 10; k++)
        if (rules[k].format)
            enabled = 1;
    for (i = 0; i < doc->n; i++) {
        Block *b = &doc->b[i];
        Buf out = {0};
        const char *restart = NULL, *start = NULL, *header = NULL;
        free(b->outline_label);
        b->outline_label = NULL;
        if (!enabled || b->hidden || b->invisible || !b->heading || b->heading > 10)
            continue;
        l = b->heading - 1;
        if (doc->tree && b->node != NO_NODE && b->node < doc->tree->count &&
            tree_is(doc->tree, b->node, T("h"))) {
            XmlNode *n = &doc->tree->n[b->node];
            size_t parent=n->parent;
            int index=0;
            while(parent!=NO_NODE) {
                if(tree_is(doc->tree,parent,T("index-body"))) { index=1;break; }
                parent=doc->tree->n[parent].parent;
            }
            if(index) continue;
            restart = xml_attr(n,T("restart-numbering"));
            start = xml_attr(n,T("start-value"));
            header = xml_attr(n,T("is-list-header"));
        }
        if (header && !strcmp(header,"true"))
            continue;
        if (!counts[l] || (restart && !strcmp(restart,"true"))) {
            int n = integer(start, 1, 999999, rules[l].start);
            counts[l] = n > 0 ? (unsigned)n : (unsigned)rules[l].start;
        } else if (counts[l] < 999999)
            counts[l]++;
        for (k = l + 1; k < 10; k++)
            counts[k] = 0;
        label(rules, l, counts, &out);
        if (out.n)
            b->outline_label = out.s;
        else
            free(out.s);
    }
}

static void level_xml(Buf *out, const OutlineRule *r, int level)
{
    char f[2];
    f[0] = r->format; f[1] = 0;
    fmt(out, "<text:outline-level-style-number xmlns:text=\"" NS_TXT "\" xmlns:style=\"" NS_STY
        "\" text:level=\"%d\" style:num-format=\"%s\" text:display-levels=\"%d\" text:start-value=\"%d\" style:num-prefix=\"",
        level, f, r->levels, r->start);
    escxml(out, r->prefix);
    str(out, "\" style:num-suffix=\"");
    escxml(out, r->suffix);
    str(out, "\"/>");
}

/* Insert content inside a normal or self-closing element without
 * reserializing other markup or changing its namespace prefix. */
static int append_child(XmlTree *tree, size_t root, const Buf *child, Buf *out)
{
    XmlNode *n = &tree->n[root];
    int part = n->part;
    const char *raw = tree->raw[part];
    Buf tail = {0};
    size_t a, z;
    int ok;
    if (n->close_start >= n->open_end)
        return tree_replace(tree, part, n->close_start, n->close_start, child->s, child->n, out);
    a = n->start + 1;
    z = a;
    while (z < n->open_end && !strchr(" \r\n\t/>",raw[z]))
        z++;
    str(&tail, ">");
    add(&tail, child->s, child->n);
    str(&tail, "</");
    add(&tail, raw + a, z-a);
    str(&tail, ">");
    ok = tree_replace(tree,part,n->close_start,n->open_end,tail.s,tail.n,out);
    free(tail.s);
    return ok;
}

static int patch_level(Buf *raw, const OutlineRule *r, int level)
{
    static const char *const keys[] = {S("num-format"),T("display-levels"),T("start-value"),
        S("num-prefix"),S("num-suffix")};
    const char *values[5];
    char f[2], levels[16], start[16];
    int k, ok = 0;
    f[0] = r->format; f[1] = 0;
    snprintf(levels,sizeof levels,"%d",r->levels);
    snprintf(start,sizeof start,"%d",r->start);
    values[0]=f; values[1]=levels; values[2]=start; values[3]=r->prefix; values[4]=r->suffix;
    for (k = 0; k < 5; k++) {
        XmlTree tree = {0};
        Buf patched = {0};
        size_t root, styles, node;
        ok = 0;
        if (!tree_parse(&tree,1,"styles.xml",raw->s,raw->n) || tree.limited)
            goto iteration;
        root = find_outline(&tree,&styles);
        node = find_level(&tree,root,level);
        if (node == NO_NODE && root != NO_NODE) {
            Buf child = {0};
            level_xml(&child,r,level);
            ok = append_child(&tree,root,&child,&patched);
            free(child.s);
            k = 5;
        } else if (tree_is(&tree,node,T("outline-level-style-number")))
            ok = tree_patch_attribute(&tree,node,keys[k],values[k],&patched);
iteration:
        tree_free(&tree);
        if (!ok) {
            free(patched.s);
            return 0;
        }
        free(raw->s);
        *raw = patched;
    }
    return ok;
}

int outline_write(Doc *doc, const OutlineRule rules[10], int level, Buf *out)
{
    XmlTree tree = {0};
    Buf raw = {0}, child = {0};
    size_t len, root, styles;
    const char *src = style_xml(doc,&len);
    int k, ok = 0;
    if (!tree_parse(&tree,1,"styles.xml",src,len) || tree.limited)
        goto done;
    root = find_outline(&tree,&styles);
    if (styles == NO_NODE)
        goto done;
    if (root == NO_NODE) {
        char name[64];
        unsigned serial=0;
        do {
            snprintf(name,sizeof name,"Oddtext_Outline_%u",serial++);
        } while(strstr(src,name));
        fmt(&child,"<text:outline-style xmlns:text=\"" NS_TXT "\" xmlns:style=\"" NS_STY "\" style:name=\"%s\">",name);
        for (k = 0; k < 10; k++)
            level_xml(&child,&rules[k],k+1);
        str(&child,"</text:outline-style>");
        ok = append_child(&tree,styles,&child,out);
    } else {
        add(&raw,src,len);
        for (k = 0; k < 10; k++)
            if ((level < 0 || level == k) &&
                (rules[k].protected_level || !patch_level(&raw,&rules[k],k+1)))
                goto done;
        *out = raw;
        memset(&raw,0,sizeof raw);
        ok = 1;
    }
done:
    free(raw.s);
    free(child.s);
    tree_free(&tree);
    if (!ok)
        err("Unsupported or ambiguous outline style; original preserved");
    return ok;
}
