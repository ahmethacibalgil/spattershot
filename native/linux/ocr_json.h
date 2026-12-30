#pragma once
#include <stddef.h>

// Recognized lines and words. Boxes are fractions of the image, from the bottom left corner.

typedef struct {
    char *text;
    double x;
    double y;
    double w;
    double h;
} OcrTok;

typedef struct {
    int key_block;
    int key_par;
    int key_line;
    OcrTok *toks;
    size_t tok_count;
    size_t tok_cap;
    double x;
    double y;
    double w;
    double h;
    char *text;
} OcrLine;

typedef struct {
    OcrLine *items;
    size_t count;
    size_t cap;
} OcrLineVec;

// The lines as JSON, or NULL when memory runs out or a coordinate is unusable. The caller frees it.
char *spatter_lnx_lines_json(const OcrLineVec *v);
