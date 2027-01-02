/* Native equal-width ODF section columns, without altering unrelated
 * styles or inventing private layout metadata. */
#include "columns.h"
#define T(x) NS_TXT "|" x
#define S(x) NS_STY "|" x
#define O(x) NS_OFF "|" x
#define F(x) NS_FO "|" x

static double column_points(const char *gap)
{
    char *end;
    double n,scale;
    if(!gap) return 0;
    n=strtod(gap,&end);
    if(end==gap || !(n>=0)) return -1;
    if(!strcmp(end,"in")) scale=72;
    else if(!strcmp(end,"cm")) scale=72/2.54;
    else if(!strcmp(end,"mm")) scale=72/25.4;
    else if(!strcmp(end,"pt")) scale=1;
    else if(!strcmp(end,"pc")) scale=12;
    else return -1;
    return n*scale<=144?n*scale:-1;
}

int columns_gap_valid(const char *gap)
{
    return gap && column_points(gap)>=0;
}

static int find_style(XmlTree *tree,const char *name,size_t *found)
{
    size_t i;
    if(!tree) return 1;
    for(i=0;i<tree->count;i++) {
        const char *n,*family;
        if(!tree_is(tree,i,S("style"))) continue;
        n=xml_attr(&tree->n[i],S("name"));
        family=xml_attr(&tree->n[i],S("family"));
        if(n && family && !strcmp(n,name) && !strcmp(family,"section")) {
            if(*found!=NO_NODE) return 0;
            *found=i;
        }
    }
    return 1;
}

int columns_read(XmlTree *content,XmlTree *styles,size_t section,SectionColumns *c)
{
    const char *name,*v;
    XmlTree *tree=content;
    size_t style=NO_NODE,other=NO_NODE,prop=NO_NODE,col=NO_NODE,i;
    char *end;
    long n;
    memset(c,0,sizeof *c);c->count=1;strcpy(c->gap,"0.2in");
    if(!tree_is(content,section,T("section"))) return 0;
    name=xml_attr(&content->n[section],T("style-name"));
    if(!name || !*name) return 0;
    if(!find_style(content,name,&style) ||
        (styles && styles!=content && !find_style(styles,name,&other)) ||
        (style!=NO_NODE && other!=NO_NODE)) return -1;
    if(other!=NO_NODE) {tree=styles;style=other;}
    if(style==NO_NODE) return -1;
    /* Unknown styling must not be discarded by the simple columns editor. */
    for(i=0;i<tree->n[style].na;i++)
        if(strcmp(tree->n[style].a[i].name,S("name")) &&
            strcmp(tree->n[style].a[i].name,S("family")) &&
            strcmp(tree->n[style].a[i].name,S("display-name"))) return -1;
    for(i=tree->n[style].first;i!=NO_NODE;i=tree->n[i].next)
        if(tree_is(tree,i,S("section-properties")) && prop==NO_NODE) prop=i;
        else if(tree->n[i].kind!=XN_TEXT) return -1;
    if(prop==NO_NODE) return 0;
    for(i=0;i<tree->n[prop].na;i++) {
        const char *key=tree->n[prop].a[i].name;
        v=tree->n[prop].a[i].value;
        if(!strcmp(key,S("editable")) && !strcmp(v,"false")) continue;
        if(strcmp(key,T("dont-balance-text-columns"))) return -1;
        if(strcmp(v,"true") && strcmp(v,"false")) return -1;
        c->unbalanced=!strcmp(v,"true");
    }
    for(i=tree->n[prop].first;i!=NO_NODE;i=tree->n[i].next)
        if(tree_is(tree,i,S("columns")) && col==NO_NODE) col=i;
        else if(tree->n[i].kind!=XN_TEXT) return -1;
    if(col==NO_NODE) return 0;
    v=xml_attr(&tree->n[col],F("column-count"));
    n=v?strtol(v,&end,10):1;
    if((v && (!*v || *end)) || n<1 || n>4) return -1;
    c->count=(int)n;
    strcpy(c->gap,"0pt");
    v=xml_attr(&tree->n[col],F("column-gap"));
    if(v) {
        if(strlen(v)>=sizeof c->gap || !columns_gap_valid(v)) return -1;
        strcpy(c->gap,v);
    }
    for(i=0;i<tree->n[col].na;i++)
        if(strcmp(tree->n[col].a[i].name,F("column-count")) &&
            strcmp(tree->n[col].a[i].name,F("column-gap"))) return -1;
    /* Writer canonicalizes equal-width columns as relative integer
     * widths (rounding can differ by one) and half-gap inner indents.
     * Accept only that unambiguous pattern, never silently flatten an
     * unequal-width or decorated imported section style. */
    {
        long relative=0;
        int seen=0;
        size_t j;
        double gap=column_points(c->gap);
        for(i=tree->n[col].first;i!=NO_NODE;i=tree->n[i].next) {
            const char *w;
            char *end;
            long value;
            double start,finish,expected_start,expected_finish;
            if(tree->n[i].kind==XN_TEXT) continue;
            if(!tree_is(tree,i,S("column")) || tree->n[i].first!=NO_NODE) return -1;
            w=xml_attr(&tree->n[i],S("rel-width"));
            if(!w) return -1;
            value=strtol(w,&end,10);
            if(value<1 || value>100000000L || strcmp(end,"*") ||
                (relative && value!=relative && (relative<100 || value<100 || value-relative>1 || relative-value>1))) return -1;
            if(!relative) relative=value;
            start=column_points(xml_attr(&tree->n[i],F("start-indent")));
            finish=column_points(xml_attr(&tree->n[i],F("end-indent")));
            expected_start=seen?gap/2:0;
            expected_finish=seen+1==c->count?0:gap/2;
            if(start<0 || finish<0 || start-expected_start>.05 || expected_start-start>.05 ||
                finish-expected_finish>.05 || expected_finish-finish>.05) return -1;
            seen++;
            for(j=0;j<tree->n[i].na;j++) {
                const char *key=tree->n[i].a[j].name;
                if(strcmp(key,S("rel-width")) && strcmp(key,F("start-indent")) &&
                    strcmp(key,F("end-indent"))) return -1;
            }
        }
        if(seen && seen!=c->count) return -1;
    }
    return 1;
}

/* Patch the section to reference a dedicated automatic style. The previous
 * style is retained intact, including other uses of it. */
int columns_apply(const Buf *raw,const char *section_name,const SectionColumns *c,Buf *out)
{
    XmlTree tree={0};
    Buf style={0},patched={0},wrapper={0};
    size_t i,section=NO_NODE,automatic=NO_NODE,body=NO_NODE,at;
    char name[64];
    unsigned serial=0;
    int ok=0;
    if(c->count<1 || c->count>4 || !columns_gap_valid(c->gap) ||
        !tree_parse(&tree,0,"content.xml",raw->s,raw->n) || tree.limited) goto done;
    for(i=0;i<tree.count;i++) {
        if(tree_is(&tree,i,T("section"))) {
            const char *n=xml_attr(&tree.n[i],T("name"));
            if(n && !strcmp(n,section_name)) {
                if(section!=NO_NODE) goto done;
                section=i;
            }
        }
        if(tree_is(&tree,i,O("body"))) body=i;
        if(tree_is(&tree,i,O("automatic-styles"))) {
            if(automatic!=NO_NODE) goto done;
            automatic=i;
        }
    }
    if(section==NO_NODE || (automatic==NO_NODE && body==NO_NODE)) goto done;
    do {snprintf(name,sizeof name,"Oddtext_Columns_%u",++serial);} while(strstr(raw->s,name));
    fmt(&style,"<style:style xmlns:style=\"" NS_STY "\" xmlns:fo=\"" NS_FO "\" xmlns:text=\"" NS_TXT
        "\" style:name=\"%s\" style:family=\"section\"><style:section-properties text:dont-balance-text-columns=\"%s\">"
        "<style:columns fo:column-count=\"%d\" fo:column-gap=\"",name,c->unbalanced?"true":"false",c->count);
    escxml(&style,c->gap);str(&style,"\"/></style:section-properties></style:style>");
    if(automatic==NO_NODE) {
        str(&wrapper,"<office:automatic-styles xmlns:office=\"" NS_OFF "\">");
        add(&wrapper,style.s,style.n);str(&wrapper,"</office:automatic-styles>");
        at=tree.n[body].start;
        if(!tree_replace(&tree,0,at,at,wrapper.s,wrapper.n,&patched)) goto done;
    } else if(tree.n[automatic].close_start>=tree.n[automatic].open_end) {
        at=tree.n[automatic].close_start;
        if(!tree_replace(&tree,0,at,at,style.s,style.n,&patched)) goto done;
    } else {
        size_t a=tree.n[automatic].start+1,z=a;
        while(z<tree.n[automatic].open_end && !strchr(" \r\n\t/>",raw->s[z])) z++;
        str(&wrapper,">");add(&wrapper,style.s,style.n);str(&wrapper,"</");
        add(&wrapper,raw->s+a,z-a);str(&wrapper,">");
        if(!tree_replace(&tree,0,tree.n[automatic].close_start,tree.n[automatic].open_end,wrapper.s,wrapper.n,&patched)) goto done;
    }
    tree_free(&tree);
    if(!tree_parse(&tree,0,"content.xml",patched.s,patched.n) || tree.limited) goto done;
    for(i=0;i<tree.count;i++) if(tree_is(&tree,i,T("section")) &&
        xml_attr(&tree.n[i],T("name")) && !strcmp(xml_attr(&tree.n[i],T("name")),section_name)) break;
    if(i<tree.count) ok=tree_patch_attribute(&tree,i,T("style-name"),name,out);
done:
    free(style.s);free(patched.s);free(wrapper.s);tree_free(&tree);
    if(!ok) err("Cannot safely apply section columns");
    return ok;
}
