#ifndef ODDTEXT_COLUMNS_H
#define ODDTEXT_COLUMNS_H
#include "oddtext.h"
typedef struct {
    int count, unbalanced;
    char gap[32];
} SectionColumns;
/* 1 = supported columns, 0 = ordinary section, -1 = complex/preserved. */
int columns_read(XmlTree *content, XmlTree *styles, size_t section, SectionColumns *columns);
int columns_apply(const Buf *raw, const char *section_name, const SectionColumns *columns, Buf *out);
int columns_gap_valid(const char *gap);
#endif
