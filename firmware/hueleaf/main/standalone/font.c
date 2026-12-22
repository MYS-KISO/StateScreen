#include "font.h"

#include <string.h>

extern const uint8_t font_bin_start[] asm("_binary_font_bin_start");
extern const uint8_t font_bin_end[] asm("_binary_font_bin_end");

#define FONT_MAX_FACES 4

static ss_font_t s_faces[FONT_MAX_FACES];
static int s_face_count;
static bool s_font_ready;

static uint32_t cp_at(const ss_font_t *font, int index)
{
    const uint8_t *p = font->codepoints + (size_t)index * 4;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t utf8_next(const char **p)
{
    const uint8_t *s = (const uint8_t *)(*p);
    uint8_t c = s[0];
    if (c == 0) {
        return 0;
    }

    int n;
    uint32_t cp;
    if (c < 0x80) {
        cp = c;
        n = 1;
    } else if ((c & 0xE0) == 0xC0) {
        cp = c & 0x1F;
        n = 2;
    } else if ((c & 0xF0) == 0xE0) {
        cp = c & 0x0F;
        n = 3;
    } else if ((c & 0xF8) == 0xF0) {
        cp = c & 0x07;
        n = 4;
    } else {
        *p = (const char *)(s + 1);
        return 0xFFFD;
    }

    for (int i = 1; i < n; ++i) {
        if ((s[i] & 0xC0) != 0x80) {
            *p = (const char *)(s + i);
            return 0xFFFD;
        }
        cp = (cp << 6) | (s[i] & 0x3F);
    }

    *p = (const char *)(s + n);
    return cp;
}

bool font_init(void)
{
    if (s_font_ready) {
        return true;
    }

    const uint8_t *p = font_bin_start;
    const uint8_t *end = font_bin_end;
    if (end - p < 8 || memcmp(p, "SSF1", 4) != 0) {
        return false;
    }

    int count = p[4];
    if (count <= 0 || count > FONT_MAX_FACES) {
        return false;
    }
    p += 8;

    for (int i = 0; i < count; ++i) {
        if (p + 8 > end) {
            return false;
        }
        ss_font_t *f = &s_faces[i];
        memset(f, 0, sizeof(*f));
        f->size = p[0];
        f->cell_w = p[1];
        f->cell_h = p[2];
        f->row_bytes = p[3];
        f->count = (uint16_t)(p[4] | (p[5] << 8));
        p += 8;

        if (f->size == 0 || f->cell_w == 0 || f->cell_h == 0 || f->row_bytes == 0) {
            return false;
        }
        size_t total = (size_t)f->count * 4 + f->count +
                       (size_t)f->count * f->cell_h * f->row_bytes;
        if (p + total > end) {
            return false;
        }
        f->codepoints = p;
        f->advances = p + (size_t)f->count * 4;
        f->bitmaps = f->advances + f->count;
        p += total;
    }

    s_face_count = count;
    s_font_ready = true;
    return true;
}

const ss_font_t *font_get(int size)
{
    if (!s_font_ready) {
        return NULL;
    }
    for (int i = 0; i < s_face_count; ++i) {
        if (s_faces[i].size == size) {
            return &s_faces[i];
        }
    }
    return NULL;
}

int font_glyph_index(const ss_font_t *font, uint32_t codepoint)
{
    if (font == NULL || font->count == 0) {
        return -1;
    }
    int lo = 0;
    int hi = (int)font->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint32_t cp = cp_at(font, mid);
        if (cp == codepoint) {
            return mid;
        }
        if (cp < codepoint) {
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return -1;
}

uint8_t font_advance(const ss_font_t *font, uint32_t codepoint)
{
    if (font == NULL) {
        return 0;
    }
    int idx = font_glyph_index(font, codepoint);
    if (idx < 0) {
        idx = font_glyph_index(font, '?');
    }
    if (idx < 0) {
        return (uint8_t)(font->size / 2);
    }
    return font->advances[idx];
}

bool font_glyph_pixel(const ss_font_t *font, int index, int gx, int gy)
{
    if (font == NULL || index < 0 || index >= (int)font->count) {
        return false;
    }
    if (gx < 0 || gx >= (int)font->cell_w || gy < 0 || gy >= (int)font->cell_h) {
        return false;
    }
    size_t row = (size_t)index * font->cell_h + (size_t)gy;
    const uint8_t *byte = font->bitmaps + row * font->row_bytes + (gx >> 3);
    return ((*byte) >> (7 - (gx & 7))) & 1;
}

int font_text_width(const ss_font_t *font, const char *utf8)
{
    if (font == NULL || utf8 == NULL) {
        return 0;
    }
    int width = 0;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        width += font_advance(font, cp);
    }
    return width;
}
