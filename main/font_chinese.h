#pragma once
#include <stdint.h>

typedef struct { 
    uint16_t unicode; 
    const uint8_t *data; 
    uint8_t width; 
} cn_glyph_t;

extern const cn_glyph_t cn_font_table[];
extern const int cn_font_count;
int cn_font_lookup(uint16_t unicode);
