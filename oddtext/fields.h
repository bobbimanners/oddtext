#ifndef ODDTEXT_FIELDS_H
#define ODDTEXT_FIELDS_H
#include "oddtext.h"
#define FIELD_LIMIT 128
typedef struct {
    char name[64];
    unsigned count;
    int scope, protected_counter;
    char separator[16];
} SequenceCounter;
int fields_kind(XmlTree *tree, size_t node);
int fields_name_valid(const char *name);
int fields_counters(XmlTree *tree, SequenceCounter counters[FIELD_LIMIT], size_t *count);
int fields_declare_scoped(const Buf *raw, const char *name, int scope, const char *separator, Buf *out);
int fields_scope(const Buf *raw, const char *name, int scope, const char *separator, Buf *out);
int fields_declare(const Buf *raw, const char *name, Buf *out);
int fields_refresh(Doc *doc, const Buf *raw, Buf *out, int sequences_only);
int fields_cached(XmlTree *tree, size_t node, Buf *out);
int fields_value(Doc *doc, const char *tag, Buf *out);
size_t fields_ref_target(XmlTree *tree,size_t node);
int fields_caption(Doc *doc, Block *block, const char *category);
void fields_block_text(Doc *doc, Block *block, Buf *out);
int fields_counter_change(const Buf *raw,const char *name,const char *dest,Buf *out);
unsigned fields_integrity(XmlTree *tree);
#endif
