/* A conservative subset of ODF point bookmarks, document fields and
 * document-wide named sequences. Never evaluate arbitrary formulas. */
#include "fields.h"
#include "numbering.h"
#include <time.h>
#define T(x) NS_TXT "|" x
#define S(x) NS_STY "|" x
#define O(x) NS_OFF "|" x

static const char *const tags[] = {"title","subject","creator","file-name","word-count","date","time",NULL};

int fields_kind(XmlTree *tree, size_t node)
{
    const char *name;
    int i;
    if(node>=tree->count || tree->n[node].kind!=XN_ELEMENT)
        return 0;
    name=tree->n[node].name;
    if(strncmp(name,NS_TXT "|",sizeof(NS_TXT "|")-1))
        return 0;
    name+=sizeof(NS_TXT "|")-1;
    if(!strcmp(name,"bookmark") || !strcmp(name,"reference-mark") || !strcmp(name,"bookmark-start") ||
        !strcmp(name,"bookmark-end") || !strcmp(name,"reference-mark-start") || !strcmp(name,"reference-mark-end"))
        return ATOM_BOOKMARK;
    if(!strcmp(name,"sequence-ref") || !strcmp(name,"bookmark-ref") || !strcmp(name,"reference-ref"))
        return ATOM_FIELD;
    if(!strcmp(name,"sequence"))
        return ATOM_SEQUENCE;
    for(i=0;tags[i];i++)
        if(!strcmp(name,tags[i]))
            return ATOM_FIELD;
    return 0;
}

int fields_name_valid(const char *name)
{
    size_t i, n = strlen(name);
    if (!n || n >= 64 || !((name[0] >= 'A' && name[0] <= 'Z') ||
        (name[0] >= 'a' && name[0] <= 'z') || name[0]=='_'))
        return 0;
    for (i=1;i<n;i++)
        if (!((name[i]>='A' && name[i]<='Z') || (name[i]>='a' && name[i]<='z') ||
            (name[i]>='0' && name[i]<='9') || name[i]=='_'))
            return 0;
    return 1;
}

/* Cached text is a single plain-text subtree; complex imported fields
 * remain protected. Empty content is legal. */
int fields_cached(XmlTree *tree, size_t node, Buf *out)
{
    size_t i;
    for (i=tree->n[node].first;i!=NO_NODE;i=tree->n[i].next) {
        XmlNode *n=&tree->n[i];
        if (n->kind!=XN_TEXT || n->truncated || strpbrk(n->value,"\r\n\t"))
            return 0;
        str(out,n->value);
        if (out->n>4096)
            return 0;
    }
    return 1;
}

static int exact_sequence(XmlTree *tree, size_t node, const char *name)
{
    const char *formula=xml_attr(&tree->n[node],T("formula"));
    const char *format=xml_attr(&tree->n[node],S("num-format"));
    char expected[96];
    Buf cached={0};
    int ok;
    if (!fields_name_valid(name) || !formula || (format && strcmp(format,"1")))
        return 0;
    snprintf(expected,sizeof expected,"ooow:%s+1",name);
    ok=!strcmp(expected,formula) && fields_cached(tree,node,&cached) &&
        tree->n[node].close_start>=tree->n[node].open_end;
    free(cached.s);
    return ok;
}

static int main_text(XmlTree *tree,size_t i);

static size_t counter_find(SequenceCounter *c,size_t n,const char *name)
{
    size_t i;
    for(i=0;i<n;i++)
        if(!strcmp(c[i].name,name))
            return i;
    return NO_NODE;
}

int fields_counters(XmlTree *tree, SequenceCounter c[FIELD_LIMIT], size_t *count)
{
    size_t i,j;
    *count=0;
    memset(c,0,FIELD_LIMIT*sizeof *c);
    for(i=0;i<tree->count;i++)
        if(tree_is(tree,i,T("sequence-decl")) && tree_is(tree,tree->n[i].parent,T("sequence-decls")) &&
            tree_is(tree,tree->n[tree->n[i].parent].parent,O("text"))) {
            const char *name=xml_attr(&tree->n[i],T("name")), *scope=xml_attr(&tree->n[i],T("display-outline-level"));
            char *end;
            long n=scope?strtol(scope,&end,10):0;
            if(!name || strlen(name)>=sizeof c[0].name || *count==FIELD_LIMIT)
                return 0;
            if(counter_find(c,*count,name)!=NO_NODE)
                return 0;
            j=(*count)++;
            strcpy(c[j].name,name);
            c[j].scope=(scope && (*end || n<0 || n>10))?-1:(int)n;
            {
                const char *sep=xml_attr(&tree->n[i],T("separation-character"));
                if(!sep) sep=".";
                c[j].protected_counter=c[j].scope<0 || !fields_name_valid(name) ||
                    strlen(sep)!=1 || (unsigned char)*sep<32 || (unsigned char)*sep>126;
                if(strlen(sep)<sizeof c[j].separator) strcpy(c[j].separator,sep);
            }
        }
    /* A non-increment formula makes the whole sequence unsafe to refresh. */
    for(i=0;i<tree->count;i++)
        if(tree_is(tree,i,T("sequence"))) {
            const char *name=xml_attr(&tree->n[i],T("name"));
            if(name && (j=counter_find(c,*count,name))!=NO_NODE) {
                c[j].count++;
                if(!exact_sequence(tree,i,name) || !main_text(tree,i))
                    c[j].protected_counter=1;
            }
        }
    return 1;
}

int fields_declare_scoped(const Buf *raw,const char *name,int scope,const char *separator,Buf *out)
{
    XmlTree tree={0};
    Buf decl={0},wrapper={0};
    SequenceCounter c[FIELD_LIMIT];
    size_t count,i,body=NO_NODE,container=NO_NODE,at;
    int ok=0;
    if(!fields_name_valid(name) || !tree_parse(&tree,0,"content.xml",raw->s,raw->n) ||
        tree.limited || !fields_counters(&tree,c,&count))
        goto done;
    if(counter_find(c,count,name)!=NO_NODE || count>=FIELD_LIMIT)
        goto done;
    for(i=0;i<tree.count;i++)
        if(tree_is(&tree,i,O("text")) && tree_is(&tree,tree.n[i].parent,O("body")))
            body=i;
    if(body==NO_NODE || tree.n[body].close_start<tree.n[body].open_end)
        goto done;
    for(i=tree.n[body].first;i!=NO_NODE;i=tree.n[i].next)
        if(tree_is(&tree,i,T("sequence-decls"))) {
            if(container!=NO_NODE) goto done;
            container=i;
        }
    fmt(&decl,"<text:sequence-decl xmlns:text=\"" NS_TXT "\" text:name=\"%s\" text:display-outline-level=\"%d\" text:separation-character=\"",name,scope);
    escxml(&decl,separator);str(&decl,"\"/>");
    if(container==NO_NODE) {
        str(&wrapper,"<text:sequence-decls xmlns:text=\"" NS_TXT "\">");
        add(&wrapper,decl.s,decl.n);
        str(&wrapper,"</text:sequence-decls>");
        at=tree.n[body].open_end;
        /* Variable declarations precede sequence declarations. */
        for(i=tree.n[body].first;i!=NO_NODE;i=tree.n[i].next)
            if(tree_is(&tree,i,T("variable-decls")) || tree_is(&tree,i,T("tracked-changes")) ||
                tree_is(&tree,i,O("forms")))
                at=tree.n[i].end;
        ok=tree_replace(&tree,0,at,at,wrapper.s,wrapper.n,out);
    } else if(tree.n[container].close_start>=tree.n[container].open_end)
        ok=tree_replace(&tree,0,tree.n[container].close_start,tree.n[container].close_start,decl.s,decl.n,out);
    else {
        size_t a=tree.n[container].start+1,z=a;
        while(z<tree.n[container].open_end && !strchr(" \r\n\t/>",raw->s[z])) z++;
        str(&wrapper,">");
        add(&wrapper,decl.s,decl.n);
        str(&wrapper,"</");
        add(&wrapper,raw->s+a,z-a);
        str(&wrapper,">");
        ok=tree_replace(&tree,0,tree.n[container].close_start,tree.n[container].open_end,wrapper.s,wrapper.n,out);
    }
done:
    free(decl.s);free(wrapper.s);tree_free(&tree);
    if(!ok) err("Cannot declare counter; invalid name, duplicate or protected declarations");
    return ok;
}

int fields_declare(const Buf *raw,const char *name,Buf *out)
{
    return fields_declare_scoped(raw,name,0,".",out);
}

int fields_scope(const Buf *raw,const char *name,int scope,const char *separator,Buf *out)
{
    XmlTree tree={0};
    SequenceCounter counters[FIELD_LIMIT];
    Buf next={0};
    char level[16];
    size_t n,i,j;
    int ok=0;
    if(!tree_parse(&tree,0,"content.xml",raw->s,raw->n) || tree.limited ||
        !fields_counters(&tree,counters,&n)) goto done;
    j=counter_find(counters,n,name);
    if(j==NO_NODE || counters[j].protected_counter) goto done;
    for(i=0;i<tree.count;i++)
        if(tree_is(&tree,i,T("sequence-decl")) && tree_is(&tree,tree.n[i].parent,T("sequence-decls")) &&
            tree_is(&tree,tree.n[tree.n[i].parent].parent,O("text")) && xml_attr(&tree.n[i],T("name")) &&
            !strcmp(xml_attr(&tree.n[i],T("name")),name)) break;
    if(i==tree.count) goto done;
    snprintf(level,sizeof level,"%d",scope);
    if(!tree_patch_attribute(&tree,i,T("display-outline-level"),level,&next)) goto done;
    tree_free(&tree);
    if(!tree_parse(&tree,0,"content.xml",next.s,next.n) || tree.limited) goto done;
    for(i=0;i<tree.count;i++)
        if(tree_is(&tree,i,T("sequence-decl")) && tree_is(&tree,tree.n[i].parent,T("sequence-decls")) &&
            tree_is(&tree,tree.n[tree.n[i].parent].parent,O("text")) && xml_attr(&tree.n[i],T("name")) &&
            !strcmp(xml_attr(&tree.n[i],T("name")),name)) break;
    if(i<tree.count) ok=tree_patch_attribute(&tree,i,T("separation-character"),separator,out);
done:
    tree_free(&tree);free(next.s);
    if(!ok) err("Cannot change counter scope safely");
    return ok;
}

static void metadata(Doc *doc,const char *tag,Buf *out)
{
    XmlTree tree={0};
    Buf raw={0};
    char key[128];
    size_t i;
    snprintf(key,sizeof key,NS_DC "|%s",tag);
    if(package_member(doc,"meta.xml",&raw) && tree_parse(&tree,3,"meta.xml",raw.s,raw.n) && !tree.limited)
        for(i=0;i<tree.count;i++)
            if(tree_is(&tree,i,key) && tree_is(&tree,tree.n[i].parent,O("meta"))) {
                if(!fields_cached(&tree,i,out)) {
                    free(out->s);memset(out,0,sizeof *out);
                }
                break;
            }
    tree_free(&tree);free(raw.s);
}

int fields_value(Doc *doc,const char *tag,Buf *out)
{
    if(!strcmp(tag,"title") || !strcmp(tag,"subject") || !strcmp(tag,"creator"))
        metadata(doc,tag,out);
    else if(!strcmp(tag,"file-name")) {
        const char *name=doc->file?strrchr(doc->file,'/'):NULL;
        if(doc->file) str(out,name?name+1:doc->file);
    } else if(!strcmp(tag,"date") || !strcmp(tag,"time")) {
        char text[64];
        time_t now=time(NULL);
        struct tm *local=localtime(&now);
        if(local && strftime(text,sizeof text,!strcmp(tag,"date")?"%Y-%m-%d":"%H:%M:%S",local))
            str(out,text);
    } else if(!strcmp(tag,"word-count")) {
        size_t i,j;
        unsigned long count=0;
        for(i=0;i<doc->n;i++) {
            Block *b=&doc->b[i];
            int word=0;
            if(b->hidden || b->invisible) continue;
            for(j=0;j<b->n;j++) {
                unsigned atom=path_atom(doc,b->g[j].path);
                uint32_t ch=b->g[j].ch;
                if(atom && doc->paths[atom].atom!=ATOM_LINK) continue;
                if(ch==' ' || ch=='\n' || ch=='\t') word=0;
                else if(!word) { count++; word=1; }
            }
        }
        fmt(out,"%lu",count);
    } else
        return 0;
    return 1;
}

/* Do not count headings/fields in indexes, notes or drawing text. */
static int main_text(XmlTree *tree,size_t i)
{
    while(i!=NO_NODE) {
        if(tree_is(tree,i,T("index-body")) || tree_is(tree,i,T("note")) ||
            tree_is(tree,i,NS_DRAW "|frame")) return 0;
        if(tree_is(tree,i,O("text"))) return 1;
        i=tree->n[i].parent;
    }
    return 0;
}

static int heading_level(XmlTree *tree,size_t i)
{
    const char *s=xml_attr(&tree->n[i],T("outline-level"));
    char *end;
    long n=s?strtol(s,&end,10):1;
    if(s && *end) return 0;
    return n>=1 && n<=10?(int)n:0;
}

size_t fields_ref_target(XmlTree *tree,size_t i)
{
    XmlNode *node=&tree->n[i];
    const char *ref=xml_attr(node,T("ref-name"));
    size_t j,found=NO_NODE;
    int seq=tree_is(tree,i,T("sequence-ref")),bookmark=tree_is(tree,i,T("bookmark-ref"));
    if(!ref) return NO_NODE;
    for(j=0;j<tree->count;j++) {
        const char *name;
        if(seq ? !tree_is(tree,j,T("sequence")) :
            bookmark ? (!tree_is(tree,j,T("bookmark")) && !tree_is(tree,j,T("bookmark-start"))) :
            (!tree_is(tree,j,T("reference-mark")) && !tree_is(tree,j,T("reference-mark-start")))) continue;
        name=xml_attr(&tree->n[j],seq?T("ref-name"):T("name"));
        if(name && !strcmp(name,ref)) {
            if(found!=NO_NODE) return NO_NODE;
            found=j;
        }
    }
    return found;
}

/* Conservative full-caption references to simple caption paragraphs. */
static int caption_text(XmlTree *tree,size_t found,Buf *values,Buf *out)
{
    size_t p=tree->n[found].parent,j;
    if(!tree_is(tree,p,T("p"))) return 0;
    for(j=tree->n[p].first;j!=NO_NODE;j=tree->n[j].next) {
        XmlNode *n=&tree->n[j];
        if(j==found) {
            if(values[j].n) add(out,values[j].s,values[j].n);
            else if(!fields_cached(tree,j,out)) return 0;
        } else if(n->kind==XN_TEXT && !n->truncated) str(out,n->value);
        else if(tree_is(tree,j,T("s"))) {
            const char *c=xml_attr(n,T("c"));
            long spaces=c?strtol(c,NULL,10):1;
            if(spaces<1 || spaces>4096) return 0;
            while(spaces--) str(out," ");
        } else if(tree_is(tree,j,T("bookmark"))) continue;
        else return 0;
        if(out->n>4096) return 0;
    }
    return 1;
}

/* Range text: accept ordinary text and space/span markup, not nested fields
 * or structural objects. Match exactly one end following the start. */
static int range_text(XmlTree *tree,size_t start,Buf *out)
{
    size_t i,end=NO_NODE;
    const char *name=xml_attr(&tree->n[start],T("name"));
    const char *tag=tree_is(tree,start,T("bookmark-start"))?T("bookmark-end"):T("reference-mark-end");
    if(!name || (!tree_is(tree,start,T("bookmark-start")) &&
        !tree_is(tree,start,T("reference-mark-start")))) return 0;
    for(i=0;i<tree->count;i++) if(tree_is(tree,i,tag)) {
        const char *n=xml_attr(&tree->n[i],T("name"));
        if(n && !strcmp(n,name)) {
            if(end!=NO_NODE || i<=start) return 0;
            end=i;
        }
    }
    if(end==NO_NODE || tree->n[start].parent!=tree->n[end].parent) return 0;
    for(i=start+1;i<end;i++) {
        XmlNode *n=&tree->n[i];
        if(n->kind==XN_TEXT && !n->truncated) str(out,n->value);
        else if(tree_is(tree,i,T("s"))) {
            const char *v=xml_attr(n,T("c"));
            long count=v?strtol(v,NULL,10):1;
            if(count<1 || count>4096) return 0;
            while(count--) str(out," ");
        } else if(!tree_is(tree,i,T("span"))) return 0;
        if(out->n>4096) return 0;
    }
    return 1;
}

static int ref_value(XmlTree *tree,size_t i,Buf *values,Buf *out)
{
    XmlNode *node=&tree->n[i];
    const char *format=xml_attr(node,T("reference-format"));
    size_t found;
    int seq=tree_is(tree,i,T("sequence-ref"));
    if(!format) return 0;
    if(seq && strcmp(format,"value") && strcmp(format,"text")) return 0;
    if(!seq && strcmp(format,"chapter") && strcmp(format,"text")) return 0;
    found=fields_ref_target(tree,i);
    /* Preserve unknown formats; supported dangling references remain visible. */
    if(found==NO_NODE) {str(out,"[Missing reference]");return 1;}
    if(!strcmp(format,"text")) return seq?caption_text(tree,found,values,out):range_text(tree,found,out);
    if(values[found].n) add(out,values[found].s,values[found].n);
    else if(seq) return fields_cached(tree,found,out);
    else return 0;
    return 1;
}

int fields_refresh(Doc *doc,const Buf *raw,Buf *out,int sequences_only)
{
    XmlTree tree={0};
    SequenceCounter c[FIELD_LIMIT];
    OutlineRule rules[10];
    unsigned counts[FIELD_LIMIT]={0}, chapters[10]={0};
    size_t i,j,n,last=0;
    int ok=0,k,level,valid=outline_rules(doc,rules),chapter=-1;
    Buf *values=NULL;
    if(!tree_parse(&tree,0,"content.xml",raw->s,raw->n) || tree.limited ||
        !fields_counters(&tree,c,&n)) goto done;
    values=calloc(tree.count,sizeof *values);
    if(!values) goto done;
    for(i=0;i<tree.count;i++) {
        XmlNode *node=&tree.n[i];
        int kind=fields_kind(&tree,i);
        if(!kind && !tree_is(&tree,i,T("h")) && !tree_is(&tree,i,T("bookmark-start")) &&
            !tree_is(&tree,i,T("reference-mark-start"))) continue;
        if(!main_text(&tree,i)) continue;
        if(tree_is(&tree,i,T("h")) && (level=heading_level(&tree,i))!=0) {
            const char *header=xml_attr(node,T("is-list-header"));
            const char *restart=xml_attr(node,T("restart-numbering"));
            const char *start=xml_attr(node,T("start-value"));
            if(header && !strcmp(header,"true")) continue;
            chapter=level-1;
            if(valid) {
                if(!chapters[chapter] || (restart && !strcmp(restart,"true"))) {
                    long v=start?strtol(start,NULL,10):rules[chapter].start;
                    chapters[chapter]=v>0 && v<=999999?(unsigned)v:1;
                } else chapters[chapter]++;
                for(k=level;k<10;k++) chapters[k]=0;
            }
            for(j=0;j<n;j++) if(c[j].scope>=level) counts[j]=0;
        } else if(kind==ATOM_SEQUENCE) {
            const char *name=xml_attr(node,T("name"));
            if(name && (j=counter_find(c,n,name))!=NO_NODE && !c[j].protected_counter) {
                k=c[j].scope-1;
                if(k>=0) {
                    if(!valid || rules[k].protected_level || !rules[k].format) continue;
                    if(chapters[k]) {
                        outline_number(rules,k,chapters,&values[i]);
                        if(values[i].n) str(&values[i],c[j].separator);
                    }
                }
                fmt(&values[i],"%u",++counts[j]);
            }
        } else if(valid && chapter>=0 && (kind==ATOM_BOOKMARK ||
            tree_is(&tree,i,T("bookmark-start")) || tree_is(&tree,i,T("reference-mark-start")))) {
            outline_number(rules,chapter,chapters,&values[i]);
        }
    }
    for(i=0;i<tree.count;i++) {
        XmlNode *node=&tree.n[i];
        int kind=fields_kind(&tree,i), update=0;
        Buf value={0},old={0};
        if(kind==ATOM_SEQUENCE && values[i].n) {
            add(&value,values[i].s,values[i].n);update=1;
        } else if(tree_is(&tree,i,T("sequence-ref")) || tree_is(&tree,i,T("bookmark-ref")) ||
            tree_is(&tree,i,T("reference-ref"))) {
            if(main_text(&tree,i)) update=ref_value(&tree,i,values,&value);
        } else if(!sequences_only && kind==ATOM_FIELD) {
            const char *tag=strrchr(node->name,'|');
            const char *display=xml_attr(node,T("display"));
            if(tag && ((!strcmp(tag+1,"file-name") && node->na==1 && display &&
                !strcmp(display,"name-and-extension")) || (strcmp(tag+1,"file-name") && node->na==0)))
                update=fields_value(doc,tag+1,&value);
        }
        if(update && fields_cached(&tree,i,&old) && node->close_start>=node->open_end &&
            node->open_end>=last && (old.n!=value.n || (old.n && memcmp(old.s,value.s,old.n)))) {
            add(out,raw->s+last,node->open_end-last);
            if(value.n) escxml(out,value.s);
            last=node->close_start;
        }
        free(value.s);free(old.s);
    }
    add(out,raw->s+last,raw->n-last);
    ok=1;
done:
    if(values) {for(i=0;i<tree.count;i++) free(values[i].s);free(values);}
    tree_free(&tree);
    if(!ok) err("Cannot safely refresh fields or counter declarations");
    return ok;
}


/* A caption is a visible paragraph carrying a sequence of the chosen
 * category. Do not infer categories from typed labels or index caches. */
int fields_caption(Doc *doc,Block *b,const char *category)
{
    size_t i;
    if(b->hidden || b->invisible || b->heading || b->table!=NO_NODE ||
        !doc->tree || b->node==NO_NODE ||
        tree_ancestor(doc->tree,b->node,T("index-body"))!=NO_NODE) return 0;
    for(i=0;i<b->n;i++) {
        unsigned atom=path_atom(doc,b->g[i].path);
        if(atom && doc->paths[atom].atom==ATOM_SEQUENCE) {
            size_t node=doc_atom_node(doc,b,atom);
            const char *name=node==NO_NODE?NULL:xml_attr(&doc->tree->n[node],T("name"));
            if(name && !strcmp(name,category)) return 1;
        }
    }
    return 0;
}

void fields_block_text(Doc *doc,Block *b,Buf *out)
{
    size_t i;
    for(i=0;i<b->n;i++) {
        unsigned atom=path_atom(doc,b->g[i].path);
        uint32_t ch=b->g[i].ch;
        if(atom && doc->paths[atom].atom==ATOM_BOOKMARK) continue;
        if(ch<32) ch=' ';
        utfput(out,ch);
    }
}


/* Preserve sequence reference identities. Merge uses destination scope. */
int fields_counter_change(const Buf *raw,const char *name,const char *dest,Buf *out)
{
    XmlTree tree={0};
    SequenceCounter c[FIELD_LIMIT];
    Buf work={0},next={0};
    size_t n,i,j,k;
    int ok=0,merge=0;
    char formula[96];
    add(&work,raw->s,raw->n);
    if(!tree_parse(&tree,0,"content.xml",work.s,work.n) || tree.limited ||
        !fields_counters(&tree,c,&n)) goto done;
    j=counter_find(c,n,name);
    if(j==NO_NODE || c[j].protected_counter || (!dest && c[j].count)) goto done;
    if(dest) {
        if(!fields_name_valid(dest) || !strcmp(name,dest)) goto done;
        k=counter_find(c,n,dest);
        if(k!=NO_NODE) {
            if(c[k].protected_counter) goto done;
            merge=1;
        }
        snprintf(formula,sizeof formula,"ooow:%s+1",dest);
    }
    /* Index sources refer to counter names; merging their categories would
       silently change the meaning of an index, so refuse that case. */
    for(i=0;i<tree.count;i++) {
        const char *cat=xml_attr(&tree.n[i],T("caption-sequence-name"));
        if(cat && !strcmp(cat,name)) goto done;
    }
    for(i=tree.count;i--;) {
        const char *v=xml_attr(&tree.n[i],T("name"));
        const char *cat=xml_attr(&tree.n[i],T("caption-sequence-name"));
        const char *attr=NULL,*value=dest;
        if(cat && !strcmp(cat,name)) attr=T("caption-sequence-name");
        else if(v && !strcmp(v,name) && tree_is(&tree,i,T("sequence-decl"))) {
            if(!dest || merge) {
                if(!tree_replace(&tree,0,tree.n[i].start,tree.n[i].end,NULL,0,&next)) goto done;
            } else attr=T("name");
        } else if(v && !strcmp(v,name) && tree_is(&tree,i,T("sequence"))) {
            if(!dest || !tree_patch_attribute(&tree,i,T("formula"),formula,&next)) goto done;
            tree_free(&tree);free(work.s);work=next;memset(&next,0,sizeof next);
            if(!tree_parse(&tree,0,"content.xml",work.s,work.n) || tree.limited) goto done;
            attr=T("name");
        } else continue;
        if(attr && !tree_patch_attribute(&tree,i,attr,value,&next)) goto done;
        tree_free(&tree);free(work.s);work=next;memset(&next,0,sizeof next);
        if(!tree_parse(&tree,0,"content.xml",work.s,work.n) || tree.limited) goto done;
    }
    *out=work;memset(&work,0,sizeof work);ok=1;
done:
    tree_free(&tree);free(work.s);free(next.s);
    if(!ok) err("Counter change refused: used, protected or linked to an index");
    return ok;
}

unsigned fields_integrity(XmlTree *tree)
{
    size_t i,j;
    unsigned count=0;
    for(i=0;i<tree->count;i++) {
        const char *name;
        if(tree_is(tree,i,T("sequence-ref")) || tree_is(tree,i,T("bookmark-ref")) ||
            tree_is(tree,i,T("reference-ref"))) {
            if(fields_ref_target(tree,i)==NO_NODE) count++;
        } else if(tree_is(tree,i,T("bookmark-start")) || tree_is(tree,i,T("bookmark-end")) ||
            tree_is(tree,i,T("reference-mark-start")) || tree_is(tree,i,T("reference-mark-end"))) {
            int start=tree_is(tree,i,T("bookmark-start")) || tree_is(tree,i,T("reference-mark-start"));
            const char *other=tree_is(tree,i,T("bookmark-start"))?T("bookmark-end"):
                tree_is(tree,i,T("bookmark-end"))?T("bookmark-start"):
                start?T("reference-mark-end"):T("reference-mark-start");
            unsigned matches=0;
            name=xml_attr(&tree->n[i],T("name"));
            for(j=0;name && j<tree->count;j++) if(tree_is(tree,j,other)) {
                const char *v=xml_attr(&tree->n[j],T("name"));
                if(v && !strcmp(name,v) && (start?j>i:j<i)) matches++;
            }
            if(matches!=1) count++;
        } else if(tree_is(tree,i,T("sequence")) || tree_is(tree,i,T("bookmark")) ||
            tree_is(tree,i,T("reference-mark"))) {
            const char *attr=tree_is(tree,i,T("sequence"))?T("ref-name"):T("name");
            name=xml_attr(&tree->n[i],attr);
            for(j=0;name && j<i;j++) if(tree_is(tree,j,tree->n[i].name)) {
                const char *v=xml_attr(&tree->n[j],attr);
                if(v && !strcmp(name,v)) {count++;break;}
            }
        }
    }
    return count;
}
