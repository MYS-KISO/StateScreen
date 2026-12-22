#ifndef STANDALONE_FONT_H
#define STANDALONE_FONT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 一档点阵字库（数据直接指向 Flash 中嵌入的 font.bin，不占 RAM） */
typedef struct {
    uint8_t size;          /* 字号（像素） */
    uint8_t cell_w;        /* 字形位图方块宽 */
    uint8_t cell_h;        /* 字形位图方块高 */
    uint8_t row_bytes;     /* 每行字节数（MSB 在左） */
    uint16_t count;        /* 字符数 */
    const uint8_t *codepoints; /* count × uint32 LE，升序 */
    const uint8_t *advances;   /* count × uint8 */
    const uint8_t *bitmaps;    /* count × cell_h × row_bytes */
} ss_font_t;

bool font_init(void);
const ss_font_t *font_get(int size);

int font_glyph_index(const ss_font_t *font, uint32_t codepoint);
uint8_t font_advance(const ss_font_t *font, uint32_t codepoint);
bool font_glyph_pixel(const ss_font_t *font, int index, int gx, int gy);

/* 按字库实际 advance 计算 UTF-8 文本宽度（缺字按 '?' 计算） */
int font_text_width(const ss_font_t *font, const char *utf8);

/* UTF-8 解码：返回码点并推进指针；非法序列返回 0xFFFD 并前进 1 字节 */
uint32_t utf8_next(const char **p);

#endif /* STANDALONE_FONT_H */
