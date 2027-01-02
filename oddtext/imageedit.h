#ifndef ODDTEXT_IMAGEEDIT_H
#define ODDTEXT_IMAGEEDIT_H
#include "oddtext.h"
#include "psimage.h"
double picture_length(const char *value);
int picture_insert(Doc *doc, XmlTree *tree, size_t block, const char *member,
    const PsImage *image, double width, Buf *out, size_t *target);
int picture_change(XmlTree *tree, size_t block, int op, const char *member,
    const PsImage *image, double width, Buf *out);
#define CAPTION_STYLE "Figure_20_Caption"
int picture_caption_style(Doc *doc, const char *style);
int picture_caption_find(Doc *doc, XmlTree *tree, size_t block, size_t *pic, size_t *caption);
int picture_caption_change(XmlTree *tree, size_t pic, size_t caption, const char *text, Buf *out);
size_t text_frame_find(XmlTree *tree,size_t paragraph,size_t *content);
int text_frame_plain(XmlTree *tree,size_t content,Buf *out);
int text_frame_change(XmlTree *tree,size_t paragraph,size_t frame,size_t content,const char *text,double width,double height,Buf *out);
#endif
