#ifndef ODDTEXT_NUMBERING_H
#define ODDTEXT_NUMBERING_H
#include "oddtext.h"
#define OUTLINE_LEVELS 10
typedef struct {
    char format; /* 0 disabled, 1 decimal, a/A alphabetic, i/I Roman */
    int levels, start, protected_level;
    char prefix[16], suffix[16];
} OutlineRule;
int outline_rules(Doc *doc, OutlineRule rules[OUTLINE_LEVELS]);
int outline_write(Doc *doc, const OutlineRule rules[OUTLINE_LEVELS], int level, Buf *out);
void outline_refresh(Doc *doc);
void outline_number(const OutlineRule rules[OUTLINE_LEVELS], int level, const unsigned counts[OUTLINE_LEVELS], Buf *out);
void outline_example(const OutlineRule rules[OUTLINE_LEVELS], int level, Buf *out);
#endif
