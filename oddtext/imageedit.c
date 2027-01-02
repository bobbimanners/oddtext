/* Standalone as-character image editing. Resources are immutable package
 * members, separate from XML source revisions and undo history. */
#include "imageedit.h"
#include <ctype.h>
#define D(tag) NS_DRAW "|" tag
#define T(tag) NS_TXT "|" tag
#define O(tag) NS_OFF "|" tag
#define V(tag) NS_SVG "|" tag

double picture_length(const char *value)
{
    char *end;
    double v;
    if (!value || !style_value_valid(P_LEFT, value))
        return 0;
    v = strtod(value, &end);
    if (!strcmp(end, "in"))
        v *= 72;
    else if (!strcmp(end, "cm"))
        v *= 72 / 2.54;
    else if (!strcmp(end, "mm"))
        v *= 72 / 25.4;
    else if (!strcmp(end, "pc"))
        v *= 12;
    return v > 0 && v <= 2000 ? v : 0;
}

/* The immutable resource lives in Pictures/ (or the pending resource
 * spool before save). Never encode compressed data in a source revision. */
static void member_image(Buf *out, const char *member, const PsImage *image)
{
    fmt(out, "<draw:image xmlns:draw=\"" NS_DRAW "\" xmlns:xlink=\"" NS_XLINK
        "\" draw:mime-type=\"image/%s\" xlink:href=\"", image->png ? "png" : "jpeg");
    escxml(out, member);
    str(out, "\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\"/>");
}

static int size_ok(const PsImage *image, double width, double *height)
{
    if (!image || image->width <= 0 || image->height <= 0 || width <= 0 || width > 2000)
        return 0;
    *height = width*image->height / image->width;
    return *height >= 1 && *height <= 2000;
}

/* Explicit insertion after the current top-level paragraph; an empty,
 * style-safe paragraph is reused rather than creating a blank line. */
int picture_insert(Doc *doc, XmlTree *tree, size_t block, const char *member,
    const PsImage *image, double width, Buf *out, size_t *target)
{
    size_t node = tree_block_node(tree, block), a, z;
    Block *b;
    Buf p = {0};
    double height;
    int replace, ok;
    char name[64];
    if (node == NO_NODE || block >= doc->n || (!tree_is(tree, node, T("p")) && !tree_is(tree, node, T("h"))) ||
        !tree_is(tree, tree->n[node].parent, O("text")) || doc->b[block].ro || doc->tracked) {
        err("Insert a picture at an ordinary top-level paragraph");
        return 0;
    }
    if (!size_ok(image, width, &height) || !member || !*member) {
        err("Image dimensions exceed the supported range");
        return 0;
    }
    b = &doc->b[block];
    replace = !b->n && !b->heading && b->style_safe && !b->empty_path;
    a = replace ? tree->n[node].start : tree->n[node].end;
    z = tree->n[node].end;
    *target = block + (replace ? 0 : 1);
    do {
        snprintf(name, sizeof name, "Oddtext_Image_%u", ++doc->serial);
    }
    while (strstr(tree->raw[0], name));
    str(&p, "<text:p xmlns:text=\"" NS_TXT "\"");
    if (replace && *b->style) {
        str(&p, " text:style-name=\"");
        escxml(&p, b->style);
        str(&p, "\"");
    }
    fmt(&p, "><draw:frame xmlns:draw=\"" NS_DRAW "\" xmlns:svg=\"" NS_SVG
        "\" draw:name=\"%s\" text:anchor-type=\"as-char\" svg:width=\"%.6gpt\" svg:height=\"%.6gpt\">",
        name, width, height);
    member_image(&p, member, image);
    str(&p, "</draw:frame></text:p>");
    ok = tree_replace(tree, 0, a, z, p.s, p.n, out);
    free(p.s);
    return ok;
}

/* Find the standalone frame in current assembled XML, not a stale original
 * node index. Only the simple frame/image structure may be changed. */
static size_t find_frame_at(XmlTree *tree, size_t p, size_t *image)
{
    size_t i, j, frame = NO_NODE;
    if (!tree_is(tree, p, T("p")) || !tree_is(tree, tree->n[p].parent, O("text")))
        return NO_NODE;
    *image = NO_NODE;
    for (i = tree->n[p].first; i != NO_NODE; i = tree->n[i].next) {
        XmlNode *n = &tree->n[i];
        if (tree_is(tree, i, D("frame")) && frame == NO_NODE)
            frame = i;
        else if ((n->kind == XN_TEXT && tree_whitespace(tree, n->part, n->start, n->end)) ||
            tree_is(tree, i, T("s")))
            continue;
        else
            return NO_NODE;
    }
    if (frame == NO_NODE)
        return NO_NODE;
    {
        const char *anchor = xml_attr(&tree->n[frame], T("anchor-type"));
        if (anchor && strcmp(anchor, "as-char"))
            return NO_NODE;
    }
    for (j = tree->n[frame].first; j != NO_NODE; j = tree->n[j].next) {
        XmlNode *n = &tree->n[j];
        if (tree_is(tree, j, D("image")) && *image == NO_NODE)
            *image = j;
        else if (n->kind != XN_TEXT || !tree_whitespace(tree, n->part, n->start, n->end))
            return NO_NODE;
    }
    return *image != NO_NODE ? frame : NO_NODE;
}

/* Resize with two lexical attribute patches on staged XML, committed
 * together by the editor so failure never changes the original frame. */
static int frame_size(XmlTree *tree, size_t node, double width, double height, Buf *out)
{
    char v[48], h[48];
    Buf staged = {0};
    XmlTree next = {0};
    size_t i;
    int ok = 0;
    snprintf(v, sizeof v, "%.6gpt", width);
    snprintf(h, sizeof h, "%.6gpt", height);
    if (!tree_patch_attribute(tree, node, V("width"), v, &staged))
        goto done;
    if (!tree_parse(&next, 0, "image-size", staged.s, staged.n) || next.limited)
        goto done;
    for (i = 0; i < next.count; i++)
        if (tree_is(&next, i, D("frame")) && next.n[i].start == tree->n[node].start) {
            ok = tree_patch_attribute(&next, i, V("height"), h, out);
            break;
        }
done:
    tree_free(&next);
    free(staged.s);
    if (!ok)
        err("Cannot safely resize frame");
    return ok;
}

static int replaceable(XmlTree *tree, size_t node)
{
    size_t i;
    XmlNode *n = &tree->n[node];
    for (i = 0; i < n->na; i++) {
        const char *key = n->a[i].name;
        if (strcmp(key, D("mime-type")) && strcmp(key, NS_XLINK "|href") &&
            strcmp(key, NS_XLINK "|type") && strcmp(key, NS_XLINK "|show") &&
            strcmp(key, NS_XLINK "|actuate"))
            return 0;
    }
    for (i = n->first; i != NO_NODE; i = tree->n[i].next)
        if (!tree_is(tree, i, O("binary-data")) &&
            !(tree->n[i].kind == XN_TEXT && tree_whitespace(tree, 0, tree->n[i].start, tree->n[i].end)))
            return 0;
    return 1;
}

int picture_change(XmlTree *tree, size_t block, int op, const char *member,
    const PsImage *image, double width, Buf *out)
{
    size_t node, im, i;
    double height;
    Buf replacement = {0}, staged = {0};
    XmlTree next = {0};
    int ok = 0;
    node = find_frame_at(tree, tree_block_node(tree, block), &im);
    if (node == NO_NODE) {
        err("Select a standalone as-character image paragraph");
        return 0;
    }
    if (op == 'd')
        return tree_replace(tree, 0, tree->n[node].start, tree->n[node].end, NULL, 0, out);
    if (!size_ok(image, width, &height)) {
        err("Image dimensions exceed the supported range");
        return 0;
    }
    if (xml_attr(&tree->n[node], D("transform")) || xml_attr(&tree->n[node], NS_STY "|rel-width") ||
        xml_attr(&tree->n[node], NS_STY "|rel-height")) {
        err("Transformed or relative-size image frame protected");
        return 0;
    }
    if (op == 'r')
        return frame_size(tree, node, width, height, out);
    if (op != 'p' || !member || !*member || !replaceable(tree, im)) {
        err("Image contains unsupported replacement attributes or data");
        return 0;
    }
    member_image(&replacement, member, image);
    if (!tree_replace(tree, 0, tree->n[im].start, tree->n[im].end, replacement.s, replacement.n, &staged))
        goto done;
    if (!tree_parse(&next, 0, "image-replace", staged.s, staged.n) || next.limited)
        goto done;
    for (i = 0; i < next.count; i++)
        if (tree_is(&next, i, D("frame")) && next.n[i].start == tree->n[node].start) {
            ok = frame_size(&next, i, width, height, out);
            break;
        }
done:
    tree_free(&next);
    free(replacement.s);
    free(staged.s);
    if (!ok)
        err("Cannot safely replace picture");
    return ok;
}

/* Caption paragraphs are ordinary ODF paragraphs, not private metadata.
 * A direct formatting override still has the common caption style as base. */
int picture_caption_style(Doc *doc, const char *style)
{
    const char *base = style_named_base(doc, style, "paragraph");
    return !strcmp(style, CAPTION_STYLE) || (base && !strcmp(base, CAPTION_STYLE));
}

int picture_caption_find(Doc *doc, XmlTree *tree, size_t block, size_t *pic, size_t *caption)
{
    size_t p = tree_block_node(tree, block), im, q;
    const char *style;
    *pic = *caption = NO_NODE;
    if (p == NO_NODE)
        return 0;
    if (find_frame_at(tree, p, &im) == NO_NODE) {
        if (!picture_caption_style(doc, doc->b[block].style))
            return 0;
        q = tree_prev(tree, p);
        if (find_frame_at(tree, q, &im) == NO_NODE)
            return 0;
        *pic = q;
        *caption = p;
        return 1;
    }
    *pic = p;
    q = tree->n[p].next;
    if (tree_is(tree, q, T("p"))) {
        style = xml_attr(&tree->n[q], T("style-name"));
        if (style && picture_caption_style(doc, style))
            *caption = q;
    }
    return 1;
}

/* The dialog edits simple captions. Rich captions are still directly
 * editable on screen, and their spans/IDs are never discarded. */
int picture_caption_change(XmlTree *tree, size_t pic, size_t caption, const char *text, Buf *out)
{
    Buf p = {0}, escaped = {0};
    size_t a, z, i;
    int ok;
    if (caption != NO_NODE) {
        XmlNode *n = &tree->n[caption];
        for (i = 0; i < n->na; i++)
            if (strcmp(n->a[i].name, T("style-name")))
                goto protected;
        for (i = n->first; i != NO_NODE; i = tree->n[i].next) {
            XmlNode *child = &tree->n[i];
            if (child->kind == XN_TEXT)
                continue;
            if (!tree_is(tree, i, T("s")) || child->first != NO_NODE ||
                (child->na && (!xml_attr(child, T("c")) || child->na != 1)))
                goto protected;
        }
        if (!*text)
            return tree_replace(tree, 0, n->start, n->end, NULL, 0, out);
        a = n->open_end;
        z = n->close_start;
        if (z < a) {
            a = n->start;
            z = n->end;
        }
    } else {
        if (!*text)
            return tree_replace(tree, 0, tree->n[pic].end, tree->n[pic].end, NULL, 0, out);
        a = z = tree->n[pic].end;
    }
    /* Explicit spaces retain leading, trailing and repeated whitespace. */
    while (*text) {
        if (*text == ' ') {
            size_t spaces = 0;
            while (*text == ' ') {
                text++;
                spaces++;
            }
            fmt(&escaped, "<text:s xmlns:text=\"" NS_TXT "\" text:c=\"%lu\"/>", (unsigned long) spaces);
        } else {
            char one[2];
            one[0] = *text++;
            one[1] = 0;
            escxml(&escaped, one);
        }
    }
    if (caption == NO_NODE || tree->n[caption].close_start < tree->n[caption].open_end) {
        const char *style = caption == NO_NODE ? CAPTION_STYLE : xml_attr(&tree->n[caption], T("style-name"));
        str(&p, "<text:p xmlns:text=\"" NS_TXT "\" text:style-name=\"");
        escxml(&p, style ? style : CAPTION_STYLE);
        str(&p, "\">");
        str(&p, escaped.s);
        str(&p, "</text:p>");
    } else
        str(&p, escaped.s);
    ok = tree_replace(tree, 0, a, z, p.s, p.n, out);
    free(p.s);
    free(escaped.s);
    return ok;
protected:
    err("Rich caption protected in dialog; edit the caption paragraph directly");
    return 0;
}

/* A fixed-size, standalone as-character text frame. Other anchors,
 * multiple children, transformations and rich contents are left intact. */
size_t text_frame_find(XmlTree *tree,size_t paragraph,size_t *content)
{
    size_t i,j,frame=NO_NODE,box=NO_NODE;
    *content=NO_NODE;
    if(!tree_is(tree,paragraph,T("p"))) return NO_NODE;
    for(i=tree->n[paragraph].first;i!=NO_NODE;i=tree->n[i].next) {
        XmlNode *n=&tree->n[i];
        if(tree_is(tree,i,D("frame")) && frame==NO_NODE) frame=i;
        else if(n->kind!=XN_TEXT || !tree_whitespace(tree,n->part,n->start,n->end)) return NO_NODE;
    }
    if(frame==NO_NODE) return NO_NODE;
    {
        const char *anchor=xml_attr(&tree->n[frame],T("anchor-type"));
        if(!anchor || strcmp(anchor,"as-char") || xml_attr(&tree->n[frame],D("transform")) ||
            xml_attr(&tree->n[frame],NS_STY "|rel-width") || xml_attr(&tree->n[frame],NS_STY "|rel-height"))
            return NO_NODE;
    }
    for(i=tree->n[frame].first;i!=NO_NODE;i=tree->n[i].next) {
        XmlNode *n=&tree->n[i];
        if(tree_is(tree,i,D("text-box")) && box==NO_NODE) box=i;
        else if(n->kind!=XN_TEXT || !tree_whitespace(tree,n->part,n->start,n->end)) return NO_NODE;
    }
    if(box==NO_NODE) return NO_NODE;
    for(j=tree->n[box].first;j!=NO_NODE;j=tree->n[j].next) {
        XmlNode *n=&tree->n[j];
        if(tree_is(tree,j,T("p")) && *content==NO_NODE) *content=j;
        else if(n->kind!=XN_TEXT || !tree_whitespace(tree,n->part,n->start,n->end)) return NO_NODE;
    }
    return *content==NO_NODE?NO_NODE:frame;
}

int text_frame_plain(XmlTree *tree,size_t content,Buf *out)
{
    size_t i;
    for(i=tree->n[content].first;i!=NO_NODE;i=tree->n[i].next) {
        XmlNode *n=&tree->n[i];
        if(n->kind==XN_TEXT && !n->truncated && !strpbrk(n->value,"\r\n\t")) str(out,n->value);
        else if(tree_is(tree,i,T("s")) && n->first==NO_NODE) {
            const char *v=xml_attr(n,T("c"));
            char *end;
            long count=v?strtol(v,&end,10):1;
            if((v && *end) || count<1 || count>4096 || n->na>(v?1u:0u)) return 0;
            while(count--) str(out," ");
        } else return 0;
        if(out->n>8192) return 0;
    }
    return 1;
}

int text_frame_change(XmlTree *tree,size_t paragraph,size_t frame,size_t content,const char *text,
    double width,double height,Buf *out)
{
    Buf body={0},staged={0},resized={0};
    XmlTree parsed={0};
    size_t i;
    int ok=0;
    if(width<24 || height<24 || width>720 || height>720 || strlen(text)>8192) goto done;
    while(*text) {
        if(*text==' ') str(&body,"<text:s xmlns:text=\"" NS_TXT "\"/>");
        else {char c[2];c[0]=*text;c[1]=0;escxml(&body,c);}
        text++;
    }
    if(frame!=NO_NODE) {
        XmlNode *n=&tree->n[content];
        if(n->close_start<n->open_end) goto done;
        if(!tree_replace(tree,0,n->open_end,n->close_start,body.s,body.n,&staged) ||
            !tree_parse(&parsed,0,"content.xml",staged.s,staged.n) || parsed.limited) goto done;
        for(i=0;i<parsed.count;i++) if(tree_is(&parsed,i,D("frame")) &&
            parsed.n[i].start==tree->n[frame].start) break;
        if(i<parsed.count) ok=frame_size(&parsed,i,width,height,out);
    } else {
        char name[64];
        unsigned serial=0;
        do {snprintf(name,sizeof name,"Oddtext_Frame_%u",++serial);} while(strstr(tree->raw[0],name));
        fmt(&resized,"<text:p xmlns:text=\"" NS_TXT "\"><draw:frame xmlns:draw=\"" NS_DRAW
            "\" xmlns:svg=\"" NS_SVG "\" draw:name=\"%s\" text:anchor-type=\"as-char\" "
            "svg:width=\"%.6gpt\" svg:height=\"%.6gpt\"><draw:text-box><text:p>",name,width,height);
        if(body.n) add(&resized,body.s,body.n);
        str(&resized,"</text:p></draw:text-box></draw:frame></text:p>");
        ok=tree_replace(tree,0,tree->n[paragraph].end,tree->n[paragraph].end,resized.s,resized.n,out);
    }
done:
    free(body.s);free(staged.s);free(resized.s);tree_free(&parsed);
    if(!ok) err("Cannot safely change simple text frame");
    return ok;
}
