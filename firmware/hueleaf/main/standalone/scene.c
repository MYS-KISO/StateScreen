#include "scene.h"
#include "store.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "font.h"
#include "screen_driver.h"
#include "screen_rotation.h"

static const char *TAG = "scene";

/* 设备颜色值（与 screen_driver.h 的 screen_color_t 一致） */
#define COLOR_BLACK 0
#define COLOR_WHITE 1
#define COLOR_YELLOW 2
#define COLOR_RED 3
#define COLOR_BLUE 5
#define COLOR_GREEN 6

#define FRAME_W 480
#define FRAME_H 720
#define FRAME_COL_BYTES 360
#define FRAME_BYTES 172800

#define MAX_ELEMS 96
#define POOL_BYTES 2560

#define ALIGN_LEFT 0
#define ALIGN_CENTER 1
#define ALIGN_RIGHT 2

enum {
    ELEM_FILL = 1,
    ELEM_OUTLINE = 2,
    ELEM_LINE = 3,
    ELEM_TEXT = 4,
    ELEM_DITHER_FILL = 5,   /* 两种颜色 4×4 Bayer 有序抖动混色（如红+黄≈橙） */
};

typedef struct {
    uint8_t type;
    uint8_t color;
    uint8_t color2;
    uint8_t align;
    uint8_t font_size;
    uint8_t thickness;
    uint8_t hashed;      /* 是否参与内容指纹（刷新时间、进度条为 0） */
    uint8_t radius;      /* 圆角半径（仅圆角元素 >0；其余为 0 表示直角） */
    uint8_t halo_color;  /* 文字 1px 外描边颜色；0xFF 表示无描边 */
    int16_t x0;
    int16_t y0;
    int16_t x1;
    int16_t y1;
    uint16_t text_off;
    uint16_t text_len;
} ss_elem_t;

static struct {
    ss_elem_t elems[MAX_ELEMS];
    int count;
    char pool[POOL_BYTES];
    size_t pool_used;
} s_scene;

static uint8_t s_pixels[FRAME_H];
static uint8_t s_col[FRAME_COL_BYTES];

static void copy_utf8(char *dst, size_t cap, const char *src)
{
    if (cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len < cap) {
        memcpy(dst, src, len + 1);
        return;
    }
    size_t n = cap - 1;
    while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80) {
        n--;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static ss_elem_t *new_elem(uint8_t type, bool hashed)
{
    if (s_scene.count >= MAX_ELEMS) {
        ESP_LOGW(TAG, "元素超出上限，忽略一项");
        return NULL;
    }
    ss_elem_t *e = &s_scene.elems[s_scene.count++];
    memset(e, 0, sizeof(*e));
    e->type = type;
    e->hashed = hashed ? 1 : 0;
    return e;
}

static void add_fill(int x0, int y0, int x1, int y1, uint8_t color, bool hashed)
{
    ss_elem_t *e = new_elem(ELEM_FILL, hashed);
    if (e == NULL) {
        return;
    }
    e->x0 = (int16_t)x0;
    e->y0 = (int16_t)y0;
    e->x1 = (int16_t)x1;
    e->y1 = (int16_t)y1;
    e->color = color;
}

/* 两种墨色混成中间色（六色屏没有橙色，红+黄≈橙）；4×4 Bayer 抖动，
 * 圆角版本见 add_round_dither_fill。 */


static void add_outline(int x0, int y0, int x1, int y1, uint8_t color,
                        int thickness, bool hashed)
{
    ss_elem_t *e = new_elem(ELEM_OUTLINE, hashed);
    if (e == NULL) {
        return;
    }
    e->x0 = (int16_t)x0;
    e->y0 = (int16_t)y0;
    e->x1 = (int16_t)x1;
    e->y1 = (int16_t)y1;
    e->color = color;
    e->thickness = (uint8_t)(thickness > 0 ? thickness : 1);
}

/* 圆角矩形填充（radius >= 高度一半时是两端半圆的胶囊） */
static void add_round_fill(int x0, int y0, int x1, int y1, uint8_t color,
                           int radius, bool hashed)
{
    ss_elem_t *e = new_elem(ELEM_FILL, hashed);
    if (e == NULL) {
        return;
    }
    e->x0 = (int16_t)x0;
    e->y0 = (int16_t)y0;
    e->x1 = (int16_t)x1;
    e->y1 = (int16_t)y1;
    e->color = color;
    e->radius = (uint8_t)(radius > 0 ? radius : 0);
}

static void add_round_dither_fill(int x0, int y0, int x1, int y1,
                                  uint8_t color_a, uint8_t color_b,
                                  int radius, bool hashed)
{
    ss_elem_t *e = new_elem(ELEM_DITHER_FILL, hashed);
    if (e == NULL) {
        return;
    }
    e->x0 = (int16_t)x0;
    e->y0 = (int16_t)y0;
    e->x1 = (int16_t)x1;
    e->y1 = (int16_t)y1;
    e->color = color_a;
    e->color2 = color_b;
    e->radius = (uint8_t)(radius > 0 ? radius : 0);
}

static void add_round_outline(int x0, int y0, int x1, int y1, uint8_t color,
                              int thickness, int radius, bool hashed)
{
    ss_elem_t *e = new_elem(ELEM_OUTLINE, hashed);
    if (e == NULL) {
        return;
    }
    e->x0 = (int16_t)x0;
    e->y0 = (int16_t)y0;
    e->x1 = (int16_t)x1;
    e->y1 = (int16_t)y1;
    e->color = color;
    e->thickness = (uint8_t)(thickness > 0 ? thickness : 1);
    e->radius = (uint8_t)(radius > 0 ? radius : 0);
}

static void add_line(int x0, int x1, int y, int thickness, uint8_t color, bool hashed)
{
    ss_elem_t *e = new_elem(ELEM_LINE, hashed);
    if (e == NULL) {
        return;
    }
    e->x0 = (int16_t)x0;
    e->x1 = (int16_t)x1;
    e->y0 = (int16_t)y;
    e->y1 = (int16_t)y;
    e->color = color;
    e->thickness = (uint8_t)(thickness > 0 ? thickness : 1);
}

static void add_text_ex(int x, int y, int size, uint8_t color, int halo_color,
                        int align, const char *text, bool hashed)
{
    const ss_font_t *font = font_get(size);
    if (font == NULL || text == NULL || text[0] == '\0') {
        return;
    }
    size_t len = strlen(text);
    if (s_scene.pool_used + len + 1 > POOL_BYTES) {
        ESP_LOGW(TAG, "文本池溢出，忽略一项");
        return;
    }
    if (align == ALIGN_CENTER) {
        x -= font_text_width(font, text) / 2;
    } else if (align == ALIGN_RIGHT) {
        x -= font_text_width(font, text);
    }
    ss_elem_t *e = new_elem(ELEM_TEXT, hashed);
    if (e == NULL) {
        return;
    }
    e->x0 = (int16_t)x;
    e->y0 = (int16_t)y;
    e->x1 = e->x0;
    e->y1 = e->y0;
    e->color = color;
    e->halo_color = (uint8_t)(halo_color >= 0 ? halo_color : 0xFF);
    e->font_size = (uint8_t)size;
    e->align = (uint8_t)align;
    e->text_off = (uint16_t)s_scene.pool_used;
    e->text_len = (uint16_t)len;
    memcpy(s_scene.pool + s_scene.pool_used, text, len + 1);
    s_scene.pool_used += len + 1;
}

static void add_text(int x, int y, int size, uint8_t color, int align,
                     const char *text, bool hashed)
{
    add_text_ex(x, y, size, color, -1, align, text, hashed);
}

/* 超宽文本截断并追加省略号（不切断 UTF-8 字符） */
static void fit_text(int size, const char *text, int max_w, char *out, size_t cap)
{
    const ss_font_t *font = font_get(size);
    if (font == NULL || out == NULL || cap == 0) {
        if (out != NULL && cap > 0) {
            out[0] = '\0';
        }
        return;
    }
    if (text == NULL) {
        out[0] = '\0';
        return;
    }
    if (font_text_width(font, text) <= max_w) {
        copy_utf8(out, cap, text);
        return;
    }

    const char *ellipsis = "…";
    int ell_w = font_text_width(font, ellipsis);
    int width = 0;
    const char *p = text;
    while (*p) {
        const char *next = p;
        uint32_t cp = utf8_next(&next);
        int adv = font_advance(font, cp);
        if (width + adv + ell_w > max_w) {
            break;
        }
        width += adv;
        p = next;
    }

    size_t n = (size_t)(p - text);
    size_t ell_len = strlen(ellipsis);
    if (n + ell_len + 1 > cap) {
        n = cap > ell_len + 1 ? cap - ell_len - 1 : 0;
    }
    memcpy(out, text, n);
    memcpy(out + n, ellipsis, ell_len);
    out[n + ell_len] = '\0';
}

static uint32_t fnv1a_update(uint32_t h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t scene_hash(void)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < s_scene.count; ++i) {
        const ss_elem_t *e = &s_scene.elems[i];
        if (!e->hashed) {
            continue;
        }
        h = fnv1a_update(h, &e->type, sizeof(e->type));
        h = fnv1a_update(h, &e->color, sizeof(e->color));
        h = fnv1a_update(h, &e->color2, sizeof(e->color2));
        h = fnv1a_update(h, &e->align, sizeof(e->align));
        h = fnv1a_update(h, &e->font_size, sizeof(e->font_size));
        h = fnv1a_update(h, &e->thickness, sizeof(e->thickness));
        h = fnv1a_update(h, &e->x0, sizeof(e->x0));
        h = fnv1a_update(h, &e->y0, sizeof(e->y0));
        h = fnv1a_update(h, &e->x1, sizeof(e->x1));
        h = fnv1a_update(h, &e->y1, sizeof(e->y1));
        h = fnv1a_update(h, &e->text_len, sizeof(e->text_len));
        if (e->text_len > 0) {
            h = fnv1a_update(h, s_scene.pool + e->text_off, e->text_len);
        }
    }
    return h;
}

/* ===== 天气区右侧小标签（预警 / ▲+N / 降雨提示）布局 =====
 * 与 tools/preview_standalone.py 同步：行内从左往右按顺序排、整行右对齐；
 * 最多 3 行（课表页高 24、生活页高 27，间隔 3），放不下的预警合成黑色「▲+N」色块，
 * 降雨提示排在最后，能放下才放。 */
#define ALERT_MAX_ROWS 3
#define ALERT_TAG_H 24
#define LIFE_ALERT_TAG_H 27
#define ALERT_TEXT_GAP 30
#define ALERT_TAG_RADIUS 4
#define STATUS_PILL_RADIUS 8
#define ORANGE_RED_THRESHOLD 6   /* 橙色预警：红 10/16(62.5%) + 黄 6/16 的 4×4 Bayer 有序抖动 */

#define CHIP_LEVEL_RAIN 0x10
#define CHIP_LEVEL_OVERFLOW 0x11

#define CHIP_TEXT_LEN 64
#define CHIP_PER_ROW 8

typedef struct {
    char text[CHIP_TEXT_LEN];
    uint8_t level;
    int w;
} chip_t;

typedef struct {
    chip_t items[CHIP_PER_ROW];
    int count;
} chip_row_t;

static int chip_fit_w(const ss_font_t *small, const char *text)
{
    return (small ? font_text_width(small, text) : 120) + 30;
}

/* 尝试把 c 放进第 r 行（行宽不够先截断）；成功返回 true 并写入截断后的项 */
static bool chip_try_place(chip_row_t *row, int r, const int *x_min,
                           const chip_t *c, const ss_font_t *small)
{
    int avail = 460 - x_min[r];
    if (avail < 96) {
        avail = 96;
    }
    chip_t f = *c;
    if (f.w > avail) {
        char tmp[CHIP_TEXT_LEN];
        fit_text(17, f.text, avail - 30 > 8 ? avail - 30 : 8, tmp, sizeof(tmp));
        snprintf(f.text, sizeof(f.text), "%s", tmp);
        f.w = chip_fit_w(small, f.text);
    }
    int used = 0;
    for (int k = 0; k < row->count; ++k) {
        used += row->items[k].w + 6;
    }
    if (used + f.w > avail || row->count >= CHIP_PER_ROW) {
        return false;
    }
    row->items[row->count++] = f;
    return true;
}

/* 按顺序从左往右贪心分行；返回没能放下的 chip 数 */
static int layout_chips(const chip_t *chips, int n, chip_row_t *rows,
                        const int *x_min, const ss_font_t *small)
{
    int dropped = 0;
    int used_rows = 0;
    for (int i = 0; i < ALERT_MAX_ROWS; ++i) {
        rows[i].count = 0;
    }
    for (int i = 0; i < n; ++i) {
        if (used_rows > 0 &&
            chip_try_place(&rows[used_rows - 1], used_rows - 1, x_min, &chips[i], small)) {
            continue;
        }
        if (used_rows < ALERT_MAX_ROWS &&
            chip_try_place(&rows[used_rows], used_rows, x_min, &chips[i], small)) {
            used_rows++;
        } else {
            dropped++;
        }
    }
    return dropped;
}

static void balance_badge(int x, int y, int max_width, bool compact, const char *amount)
{
    const ss_font_t *font = font_get(34);
    int size = font && font_text_width(font, amount) <= max_width ? 34 : 24;
    font = font_get(size);
    if (!font) return;
    char fit[64];
    fit_text(size, amount, max_width, fit, sizeof(fit));
    int left = x - (compact ? 6 : 10);
    int right = x + font_text_width(font, fit) + (compact ? 8 : 10);
    int top = y - (compact ? 1 : 3);
    add_round_fill(left, top, right, top+(compact ? 38 : 44), COLOR_RED, 8, true);
    add_text(x, y+(34-size)/2, size, COLOR_WHITE, ALIGN_LEFT, fit, true);
}

static void balance_threshold_row(int y, const char *label, bool has_value,
                                  double value, double warn_below)
{
    const ss_font_t *font = font_get(34);
    if (!font) return;
    int x = 24 + font_text_width(font, "电费 ") + 6;
    bool low = has_value && value < warn_below;
    int color = !has_value || low ? COLOR_BLACK : COLOR_GREEN;
    add_text(24, y, 34, color, ALIGN_LEFT, label, true);
    char buf[64];
    if (has_value) snprintf(buf, sizeof(buf), "¥%.2f", value);
    else strcpy(buf, "—");
    if (low) balance_badge(x, y, 456-x, true, buf);
    else add_text(x, y, 34, color, ALIGN_LEFT, buf, true);
}

static const char *weekday_cn[7] = {"一", "二", "三", "四", "五", "六", "日"};
static int16_t trend_y[2][7];
static bool show_trends;

static struct tm scene_header(time_t now, const char *ip, int battery_soc, bool powered)
{
    show_trends = false;
    s_scene.count = 0;
    s_scene.pool_used = 0;

    struct tm tm;
    if (localtime_r(&now, &tm) == NULL) {
        memset(&tm, 0, sizeof(tm));
    }

    char buf[256];

    /* ============ 顶栏：左侧仅日期(34px 大字)；右侧两行右对齐：
     * 第 1 行 刷新时间 + 电池框/百分比，第 2 行 IP ============ */
    snprintf(buf, sizeof(buf), "%d月%d日 周%s",
             tm.tm_mon + 1, tm.tm_mday, weekday_cn[(tm.tm_wday + 6) % 7]);
    add_text(20, 8, 34, COLOR_BLACK, ALIGN_LEFT, buf, true);

    /* 右上第 1 行：电池框 + 百分比整体右对齐，刷新时间放在电池左侧 */
    int refresh_right = 460;
    if (battery_soc >= 0) {
        int soc = battery_soc > 100 ? 100 : (battery_soc < 0 ? 0 : battery_soc);
        char pct[16];
        snprintf(pct, sizeof(pct), "%d%%", soc);
        const ss_font_t *f17 = font_get(17);
        int pct_w = f17 ? font_text_width(f17, pct) : 40;
        bool critical = !powered && soc <= 10;
        uint8_t ink = critical ? COLOR_WHITE : (!powered && soc <= 20 ? COLOR_RED : COLOR_BLACK);
        int right = critical ? 455 : 460;
        int text_x = right - pct_w;
        /* 电池框放在百分比左侧：整体右对齐，按百分比宽度动态定位，
         * 这样 100% 也不会压到电池框。外框 24×12 + 正极凸起 + 按百分比的液面。 */
        int bx = text_x - 31, by = 12, bw = 24, bh = 12;
        if (critical) add_round_fill(bx - 5, 6, 459, 28, COLOR_RED, 5, true);
        add_outline(bx, by, bx + bw - 1, by + bh - 1, ink, 1, true);
        add_fill(bx + bw, by + 3, bx + bw + 1, by + bh - 4, ink, true);
        int inner = bw - 4; /* 20px 最大液面宽度 */
        int fill_w = inner * soc / 100;
        if (soc > 0 && fill_w < 1) {
            fill_w = 1;
        }
        if (fill_w > 0 && fill_w <= inner) {
            add_fill(bx + 2, by + 2, bx + 2 + fill_w - 1, by + bh - 3, ink, true);
        }
        add_text(right, 8, 17, ink, ALIGN_RIGHT, pct, true);
        refresh_right = bx - (critical ? 11 : 6);
    }
    snprintf(buf, sizeof(buf), "刷新 %02d:%02d", tm.tm_hour, tm.tm_min);
    add_text(refresh_right, 8, 17, COLOR_BLACK, ALIGN_RIGHT, buf, false);
    if (ip != NULL && ip[0]) {
        snprintf(buf, sizeof(buf), "IP %s", ip);
        add_text(460, 28, 17, COLOR_BLACK, ALIGN_RIGHT, buf, true);
    }
    add_line(16, 464, 52, 2, COLOR_BLACK, true);

    return tm;
}

static int local_day(const struct tm *t)
{
    return schedule_days_from_civil(t->tm_year+1900, t->tm_mon+1, t->tm_mday);
}

static void life_text(int x, int y, int size, int color, int align, int width, const char *text)
{
    char fit[128];
    if (size > 17 && font_get(size) && font_text_width(font_get(size), text) > width)
        size = size == 38 ? 34 : (size == 34 ? 24 : 17);
    fit_text(size, text, width, fit, sizeof(fit));
    add_text(x,y,size,color,align,fit,true);
}

static void single_alert(const ss_weather_t *w, int y)
{
    static const char *level[] = {"","蓝色","黄色","橙色","红色"};
    static const uint8_t bg[] = {COLOR_BLACK,COLOR_BLUE,COLOR_YELLOW,COLOR_RED,COLOR_RED};
    int l = w->alert_levels[0] <= 4 ? w->alert_levels[0] : 0;
    char label[96], fit[96];
    const char *kind = w->alerts[0];
    if (strstr(kind,"预警"))
        snprintf(label,sizeof(label),"▲ %s",kind);
    else
        snprintf(label,sizeof(label),"▲ %s%s预警",kind,strstr(kind,"色") ? "" : level[l]);
    if (l == 3)
        add_round_dither_fill(280,y,460,y+33,COLOR_RED,COLOR_YELLOW,6,true);
    else
        add_round_fill(280,y,460,y+33,bg[l],6,true);
    if (l == 2)
        add_round_outline(280,y,460,y+33,COLOR_BLACK,1,6,true);
    int size = font_get(24) && font_text_width(font_get(24),label)<=176 ? 24 : 17;
    fit_text(size,label,176,fit,sizeof(fit));
    add_text_ex(370,y+(size==24 ? 2 : 6),size,
                l==2 || l==3 ? COLOR_BLACK : COLOR_WHITE,l==3 ? COLOR_WHITE : -1,
                ALIGN_CENTER,fit,true);
}

static void weather_alerts(const ss_weather_t *weather, int weather_text_w, bool life)
{
    bool single = weather->alert_count == 1 && weather->alerts[0][0];
    if (single) single_alert(weather, life ? 70 : 62);
    /* 右侧小标签（预警 / ▲+N / 降雨提示）：行内从左往右按顺序排、整行右对齐；
     * 最多 3 行（课表页高 24、生活页高 27，间隔 3），放不下的预警合成黑色「▲+N」色块，
     * 降雨提示排在最后，能放下才放。与 tools/preview_standalone.py 同步。 */
    const ss_font_t *small = font_get(17);
    int high_low_w = 0;
    if (weather->has_high_low) {
        char hl[64];
        snprintf(hl, sizeof(hl), life ? "最高 %s℃ / 最低 %s℃" : "最高 %s / 最低 %s", weather->high, weather->low);
        high_low_w = small ? font_text_width(small, hl) : 0;
    }
    int x_min[ALERT_MAX_ROWS];
    for (int r = 0; r < ALERT_MAX_ROWS; ++r) {
        int xm;
        if (!single && r <= 1) {
            xm = (life ? 22 : 20) + weather_text_w + ALERT_TEXT_GAP;
        } else if (high_low_w) {
            xm = (life ? 24 : 20) + high_low_w + ALERT_TEXT_GAP;
        } else {
            xm = 20;
        }
        if (xm < 20) {
            xm = 20;
        }
        if (xm > 364) {
            xm = 364;
        }
        x_min[r] = xm;
    }

    chip_t alert_chips[SS_MAX_ALERTS];
    int n_alert = 0;
    int src_rows = weather->alert_count > SS_MAX_ALERTS ? SS_MAX_ALERTS
                                                       : (int)weather->alert_count;
    for (int i = 0; !single && i < src_rows; ++i) {
        if (weather->alerts[i][0] == '\0') {
            break;
        }
        chip_t c;
        memset(&c, 0, sizeof(c));
        snprintf(c.text, sizeof(c.text), "▲ %s", weather->alerts[i]);
        c.level = weather->alert_levels[i];
        c.w = chip_fit_w(small, c.text);
        alert_chips[n_alert++] = c;
    }

    chip_row_t rows[ALERT_MAX_ROWS];
    int dropped = layout_chips(alert_chips, n_alert, rows, x_min, small);
    int placed_alerts = n_alert - dropped;
    int remaining = single ? 0 : (int)weather->alert_count - placed_alerts;
    if (remaining < 0) {
        remaining = 0;
    }
    while (remaining > 0) {
        chip_t trial[SS_MAX_ALERTS + 1];
        int tn = 0;
        for (int i = 0; i < placed_alerts; ++i) {
            trial[tn++] = alert_chips[i];
        }
        chip_t ov;
        memset(&ov, 0, sizeof(ov));
        snprintf(ov.text, sizeof(ov.text), "▲+%d", remaining);
        ov.level = CHIP_LEVEL_OVERFLOW;
        ov.w = chip_fit_w(small, ov.text);
        trial[tn++] = ov;
        chip_row_t rows_try[ALERT_MAX_ROWS];
        int d = layout_chips(trial, tn, rows_try, x_min, small);
        if (d == 0) {
            memcpy(rows, rows_try, sizeof(rows));
            break;
        }
        if (placed_alerts == 0) {
            break;
        }
        /* 三行都满了：少显示一条预警腾出位置放 ▲+N 色块 */
        placed_alerts--;
        remaining++;
    }

    if (weather->rain_stop_in_hours > 0 || weather->rain_in_hours > 0) {
        chip_t trial[SS_MAX_ALERTS + 3];
        int tn = 0;
        for (int r = 0; r < ALERT_MAX_ROWS; ++r) {
            for (int k = 0; k < rows[r].count; ++k) {
                trial[tn++] = rows[r].items[k];
            }
        }
        chip_t rc;
        memset(&rc, 0, sizeof(rc));
        if (weather->rain_stop_in_hours > 0) {
            snprintf(rc.text, sizeof(rc.text), "%dh后雨停", weather->rain_stop_in_hours);
        } else {
            snprintf(rc.text, sizeof(rc.text), "%dh后%s", weather->rain_in_hours,
                     weather->rain_text[0] ? weather->rain_text : "小雨");
        }
        rc.level = CHIP_LEVEL_RAIN;
        rc.w = chip_fit_w(small, rc.text);
        trial[tn++] = rc;
        chip_row_t rows_try[ALERT_MAX_ROWS];
        if (layout_chips(trial, tn, rows_try, x_min, small) == 0) {
            memcpy(rows, rows_try, sizeof(rows));
        }
    }

    for (int r = 0; r < ALERT_MAX_ROWS; ++r) {
        if (rows[r].count == 0) {
            continue;
        }
        int total_w = 0;
        for (int k = 0; k < rows[r].count; ++k) {
            total_w += rows[r].items[k].w + 6;
        }
        total_w -= 6;
        int x = 460 - total_w;
        int height = life ? LIFE_ALERT_TAG_H : ALERT_TAG_H;
        int top = single ? (life ? 110 : 102) : 56 + r * (height + 3);
        int text_y = top + (life ? 3 : 1);
        int bottom = top + height - 1;
        for (int k = 0; k < rows[r].count; ++k) {
            const chip_t *c = &rows[r].items[k];
            int box_x = x;
            int box_x1 = x + c->w;
            uint8_t fg = COLOR_WHITE;
            int halo = -1;
            if (c->level == CHIP_LEVEL_RAIN) {
                add_round_outline(box_x, top, box_x1, bottom, COLOR_BLUE, 2,
                                  ALERT_TAG_RADIUS, true);
                fg = COLOR_BLUE;
            } else if (c->level == CHIP_LEVEL_OVERFLOW) {
                add_round_fill(box_x, top, box_x1, bottom, COLOR_BLACK,
                               ALERT_TAG_RADIUS, true);
                fg = COLOR_WHITE;
            } else if (c->level == 3) {
                /* 六色屏无橙：红+黄 4×4 Bayer 有序抖动（62.5% 红），黑字加 1px 白描边保证可读 */
                add_round_dither_fill(box_x, top, box_x1, bottom, COLOR_RED,
                                      COLOR_YELLOW, ALERT_TAG_RADIUS, true);
                fg = COLOR_BLACK;
                halo = COLOR_WHITE;
            } else if (c->level == 2) {
                add_round_fill(box_x, top, box_x1, bottom, COLOR_YELLOW,
                               ALERT_TAG_RADIUS, true);
                add_round_outline(box_x, top, box_x1, bottom, COLOR_BLACK, 1,
                                  ALERT_TAG_RADIUS, true);
                fg = COLOR_BLACK;
            } else if (c->level == 1) {
                add_round_fill(box_x, top, box_x1, bottom, COLOR_BLUE,
                               ALERT_TAG_RADIUS, true);
                fg = COLOR_WHITE;
            } else {
                add_round_fill(box_x, top, box_x1, bottom, COLOR_RED,
                               ALERT_TAG_RADIUS, true);
                fg = COLOR_WHITE;
            }
            if (halo >= 0) {
                add_text_ex(box_x + c->w / 2, text_y, 17, fg, halo,
                            ALIGN_CENTER, c->text, true);
            } else {
                add_text(box_x + c->w / 2, text_y, 17, fg, ALIGN_CENTER, c->text, true);
            }
            x += c->w + 6;
        }
    }
}

static void life_weather(const ss_weather_t *w, time_t now, const struct tm *tm)
{
    char buf[96];
    struct tm updated = {0};
    bool today = w->valid && localtime_r(&w->updated,&updated) && local_day(&updated)==local_day(tm);
    bool fresh = today && now>=w->updated && now-w->updated<3600;
    if (w->valid) {
        snprintf(buf,sizeof(buf),"%s %s℃",w->text,w->temp);
        int weather_width = font_get(38) ? font_text_width(font_get(38),buf) : 222;
        if (weather_width > 222) weather_width = 222;
        life_text(22,64,38,COLOR_BLUE,ALIGN_LEFT,222,buf);
        if (fresh && w->has_high_low) {
            snprintf(buf,sizeof(buf),"最高 %s℃ / 最低 %s℃",w->high,w->low);
            life_text(24,114,17,COLOR_BLACK,ALIGN_LEFT,220,buf);
        } else if (!fresh) {
            strftime(buf,sizeof(buf),"更新 %m/%d %H:%M",&updated);
            add_text(24,114,17,COLOR_RED,ALIGN_LEFT,buf,true);
        }
        if (fresh) weather_alerts(w,weather_width,true);
    } else add_text(22,64,34,COLOR_BLUE,ALIGN_LEFT,"天气 —",true);
    add_line(16,464,149,1,COLOR_BLACK,true);
    for (int i=0; i<SS_VISIBLE_HOURS; ++i) {
        int x = 55+i*74;
        time_t slot = now-now%3600+(i+1)*3600;
        struct tm t;
        localtime_r(&slot,&t);
        strftime(buf,sizeof(buf),"%H:00",&t);
        add_text(x,161,17,COLOR_BLACK,ALIGN_CENTER,buf,true);
        int j = w->first_hour ? (int)((slot-w->first_hour)/3600) : -1;
        bool cached = j>=0 && j<SS_CACHED_HOURS;
        int code = cached ? w->hours[j].code : -1;
        int temp = cached ? w->hours[j].temp : -999;
        const char *text = code<0 ? "—" : weather_code_text(code);
        life_text(x,186,24,strstr(text,"雨") ? COLOR_BLUE : COLOR_BLACK,ALIGN_CENTER,72,text);
        if (temp>=-99 && temp<=99) snprintf(buf,sizeof(buf),"%d℃",temp);
        else strcpy(buf,"—");
        add_text(x,218,17,COLOR_BLUE,ALIGN_CENTER,buf,true);
    }
    for (int i=0; i<3; ++i) {
        int y = 251+i*33;
        time_t date = now+(i+1)*86400;
        struct tm t;
        localtime_r(&date,&t);
        snprintf(buf,sizeof(buf),"%s%s  %02d/%02d",i ? "周" : "明天",
                 i ? weekday_cn[(t.tm_wday+6)%7] : "",t.tm_mon+1,t.tm_mday);
        add_text(24,y,24,COLOR_BLACK,ALIGN_LEFT,buf,true);
        bool ok = today && w->first_hour;
        int code = ok ? w->days[i].code : -1;
        life_text(211,y,24,COLOR_BLACK,ALIGN_CENTER,106,code<0 ? "—" : weather_code_text(code));
        int hi = w->days[i].high, lo = w->days[i].low;
        if (ok && hi>=lo && lo>=-99 && hi<=99)
            snprintf(buf,sizeof(buf),"%d℃ / %d℃",hi,lo);
        else strcpy(buf,"—");
        life_text(456,y,24,COLOR_BLUE,ALIGN_RIGHT,184,buf);
    }
    add_line(16,464,356,2,COLOR_BLACK,true);
}

/* Seven fixed x-coordinates. A missing point breaks the line on both sides. */
static void life_trend(int row, int top, int day, const int *values)
{
    char buf[64];
    int peak=1, count=0, total=0, first_month=0, month=0;
    int base = top+109;
    add_line(219,447,base,1,COLOR_BLACK,true);
    for (int i=0; i<7; ++i) {
        int yr,d;
        schedule_date_from_days(day-7+i,&yr,&month,&d);
        if (!i) first_month=month;
        snprintf(buf,sizeof(buf),"%02d",d);
        add_text(228+i*35,base+6,17,COLOR_BLACK,ALIGN_CENTER,buf,true);
        if (values[i]<0) continue;
        ++count;
        total += values[i];
        if (values[i]>peak) peak=values[i];
    }
    if (first_month==month) snprintf(buf,sizeof(buf),"%d月",month);
    else snprintf(buf,sizeof(buf),"%d月>%d月",first_month,month);
    add_text(218,top+4,17,COLOR_BLACK,ALIGN_LEFT,buf,true);
    if (count==7) snprintf(buf,sizeof(buf),"近7日共 ¥%.2f",total/100.0);
    else strcpy(buf,"近7日 —");
    life_text(452,top+4,17,COLOR_BLUE,ALIGN_RIGHT,144,buf);
    for (int i=0; i<7; ++i)
        trend_y[row][i] = values[i]<0 ? -1 : base-(int)((int64_t)values[i]*58/peak);
    if (!count) add_text(333,top+58,24,COLOR_BLACK,ALIGN_CENTER,"—",true);
}

static void draw_trends(int x)
{
    if (x<224 || x>442) return;
    for (int r=0; r<2; ++r) {
        for (int i=0; i<7; ++i) {
            int y=trend_y[r][i], dx=x-(228+i*35);
            if (y<0) continue;
            if (dx>=-4 && dx<=4)
                for (int d=-4; d<=4; ++d)
                    if (dx*dx+d*d<=16) s_pixels[y+d]=COLOR_BLUE;
            if (dx<0 || dx>=35 || i==6 || trend_y[r][i+1]<0) continue;
            int mid = y+(trend_y[r][i+1]-y)*dx/35;
            for (int d=-1; d<=1; ++d) s_pixels[mid+d]=COLOR_BLUE;
        }
    }
}

/* Search the actual teaching weeks, even across a long break. */
static void life_next(const ss_schedule_t *schedule, const struct tm *tm)
{
    int today = local_day(tm), minute = tm->tm_hour*60 + tm->tm_min;
    const ss_course_t *next = NULL;
    int best_day = 0, best_min = 0;
    for (int i=0; i<schedule->course_count; ++i) {
        const ss_course_t *c = &schedule->courses[i];
        int start = schedule_minutes(c->start);
        int day = today + (c->day + 7 - tm->tm_wday) % 7;
        if (day == today && start <= minute) day += 7;
        if (schedule->has_term_start && c->week_count) {
            int found = 0;
            for (int j=0; j<c->week_count; ++j) {
                int first = schedule->term_start_day + 7*(c->weeks[j]-1);
                if (first+6 < day) continue;
                int candidate = first + ((day-first)%7+7)%7;
                if (candidate >= day && (!found || candidate < found)) found = candidate;
            }
            if (!found) continue;
            day = found;
        }
        if (!next || day < best_day || (day == best_day && start < best_min)) {
            next = c;
            best_day = day;
            best_min = start;
        }
    }
    add_line(16,464,674,2,COLOR_BLACK,true);
    add_round_outline(18,684,97,709,COLOR_BLUE,2,6,true);
    add_text(58,686,17,COLOR_BLUE,ALIGN_CENTER,"下一节课",true);
    if (next) {
        int year, month, day;
        schedule_date_from_days(best_day,&year,&month,&day);
        char line[SS_COURSE_NAME_LEN + SS_COURSE_ROOM_LEN + 64];
        snprintf(line,sizeof(line),"%02d/%02d 周%s %s · %s%s%s",
                 month,day,weekday_cn[next->day-1],next->start,next->name,
                 next->room[0] ? " · " : "",next->room);
        life_text(105,686,17,COLOR_BLACK,ALIGN_LEFT,359,line);
    } else add_text(105,686,17,COLOR_BLACK,ALIGN_LEFT,"暂无课程",true);
}

uint32_t scene_life(const ss_schedule_t *schedule, const ss_weather_t *w, const ss_balance_t *b,
                    time_t now, const char *ip, int battery_soc, bool powered)
{
    struct tm tm = scene_header(now,ip,battery_soc,powered);
    life_weather(w,now,&tm);
    life_next(schedule,&tm);
    int cents[2][7], day=local_day(&tm);
    history_read(day,cents);
    char md[8], buf[96];
    strftime(md,sizeof(md),"%m/%d",&tm);
    for (int row=0;row<2;++row) {
        int y=row ? 526 : 367;
        bool has=row ? b->has_meal : b->has_electricity;
        double amount=row ? b->meal : b->electricity;
        add_text(22,y,24,COLOR_BLUE,ALIGN_LEFT,row ? "饭卡余额" : "电费余额",true);
        if (has) snprintf(buf,sizeof(buf),"¥%.2f",amount);
        else strcpy(buf,"—");
        if (has && amount < (row ? 30 : 10))
            balance_badge(22, y+36, 184, false, buf);
        else
            life_text(22,y+36,34,has ? COLOR_GREEN : COLOR_BLACK,ALIGN_LEFT,184,buf);
        if (row && b->has_spend && !strcmp(md,b->spend_date))
            snprintf(buf,sizeof(buf),"今日 ¥%.2f",b->today_spent);
        else if (!row && cents[0][6]>=0)
            snprintf(buf,sizeof(buf),"昨日 ¥%.2f",cents[0][6]/100.0);
        else strcpy(buf,row ? "今日 —" : "昨日 —");
        life_text(22,y+81,24,COLOR_BLACK,ALIGN_LEFT,184,buf);
        life_trend(row,y,day,cents[row]);
    }
    add_line(16,464,515,1,COLOR_BLACK,true);
    if (b->has_last) {
        const char *when = b->last_date[0] && strcmp(md,b->last_date) ? b->last_date : b->last_time;
        snprintf(buf,sizeof(buf),"最近 %s ¥%.2f",when,b->last_amount);
        life_text(22,643,17,COLOR_BLACK,ALIGN_LEFT,184,buf);
    }
    struct tm updated;
    if (b->updated && localtime_r(&b->updated,&updated)) {
        bool stale=local_day(&updated)!=day;
        strftime(buf,sizeof(buf),stale ? "更新 %m/%d %H:%M" : "更新 %H:%M",&updated);
        add_text(22,484,17,stale ? COLOR_RED : COLOR_BLACK,ALIGN_LEFT,buf,true);
    }
    show_trends=true;
    return fnv1a_update(scene_hash(),trend_y,sizeof(trend_y));
}

uint32_t scene_build(const ss_schedule_t *schedule,
                     const ss_weather_t *weather,
                     const ss_balance_t *balance,
                     time_t now,
                     int reminder_min,
                     const char *ip,
                     int battery_soc, bool powered)
{
    struct tm tm = scene_header(now,ip,battery_soc,powered);
    char buf[256];
    /* ============ 天气区 ============ */
    bool weather_valid = weather != NULL && weather->valid;
    if (weather_valid) {
        snprintf(buf, sizeof(buf), "%s %s℃", weather->text, weather->temp);
        const ss_font_t *weather_font = font_get(34);
        int weather_text_w = weather_font ? font_text_width(weather_font, buf) : 200;
        if (weather->alert_count == 1 && weather_text_w > 248)
            life_text(20,56,34,COLOR_BLUE,ALIGN_LEFT,248,buf);
        else
            add_text(20, 56, 34, COLOR_BLUE, ALIGN_LEFT, buf, true);

        weather_alerts(weather, weather_text_w, false);
        if (weather->has_high_low) {
            snprintf(buf, sizeof(buf), "最高 %s / 最低 %s", weather->high, weather->low);
            add_text(20, 102, 17, COLOR_BLUE, ALIGN_LEFT, buf, true);
        }
    } else {
        add_text(20, 60, 24, COLOR_BLACK, ALIGN_LEFT, "天气未接入", true);
    }
    add_line(16, 464, 140, 1, COLOR_BLACK, true);

    /* ============ 主课程区 ============ */
    ss_course_view_t view;
    schedule_today_view(schedule, now, &view);
    int now_min = tm.tm_hour * 60 + tm.tm_min;

    if (!view.has_courses || view.count == 0) {
        add_text(28, 176, 34, COLOR_BLACK, ALIGN_LEFT, "近期没有排课", true);
        add_text(28, 236, 24, COLOR_BLACK, ALIGN_LEFT, "可在设备网页或课表中添加", true);
    } else {
        const ss_course_t *head = view.items[0];
        int start_min = schedule_minutes(head->start);
        int end_min = schedule_minutes(head->end[0] ? head->end : head->start);
        bool running = view.is_today && start_min <= now_min && now_min < end_min;
        bool soon = view.is_today && reminder_min > 0 &&
                    (start_min - now_min) > 0 && (start_min - now_min) <= reminder_min;

        uint8_t text_color = COLOR_BLACK;
        if (soon) {
            add_fill(12, 146, 468, 326, COLOR_BLUE, true);
            text_color = COLOR_WHITE;
            add_text(28, 152, 24, COLOR_WHITE, ALIGN_LEFT, "即将开始", true);
        } else if (running) {
            /* 「正在上」反色圆角标签（红底白字），与「即将开始」反色风格呼应 */
            const ss_font_t *f24 = font_get(24);
            int tw = f24 ? font_text_width(f24, "正在上") : 72;
            add_round_fill(18, 148, 28 + tw + 10, 148 + 36 - 1,
                           COLOR_RED, STATUS_PILL_RADIUS, true);
            add_text(28, 151, 24, COLOR_WHITE, ALIGN_LEFT, "正在上", true);
        } else {
            const char *headline = "下一节";
            if (view.is_today) {
                headline = "下一节";
            } else if (view.is_tomorrow) {
                headline = "明天";
            } else {
                headline = view.title;
            }
            add_text(28, 152, 24, COLOR_BLUE, ALIGN_LEFT, headline, true);
        }

        const ss_font_t *huge = font_get(38);
        const ss_font_t *big = font_get(34);
        const char *name = head->name[0] ? head->name : "?";
        if (huge != NULL && font_text_width(huge, name) <= 420) {
            add_text(28, 188, 38, text_color, ALIGN_LEFT, name, true);
        } else if (big != NULL && font_text_width(big, name) <= 420) {
            add_text(28, 190, 34, text_color, ALIGN_LEFT, name, true);
        } else {
            fit_text(24, name, 420, buf, sizeof(buf));
            add_text(28, 196, 24, text_color, ALIGN_LEFT, buf, true);
        }

        snprintf(buf, sizeof(buf), "%s - %s", head->start, head->end);
        add_text(28, 234, 34, text_color, ALIGN_LEFT, buf, true);

        if (head->room[0] || head->teacher[0]) {
            /* 教室后面带上老师：教室·老师（六色屏字库无「•」，用间隔号「·」） */
            char raw[160];
            if (head->room[0] && head->teacher[0]) {
                snprintf(raw, sizeof(raw), "%s·%s", head->room, head->teacher);
            } else if (head->room[0]) {
                snprintf(raw, sizeof(raw), "%s", head->room);
            } else {
                snprintf(raw, sizeof(raw), "%s", head->teacher);
            }
            fit_text(24, raw, 420, buf, sizeof(buf));
            add_text(28, 280, 24, text_color, ALIGN_LEFT, buf, true);
        }

        if (running) {
            /* 竖线与进度条：不参与内容指纹，避免每分钟触发全刷 */
            add_fill(444, 150, 445, 322, COLOR_BLACK, false);
            int span = end_min - start_min;
            int filled = span > 0 ? (int)((long)(now_min - start_min) * 172 / span) : 0;
            if (filled < 0) {
                filled = 0;
            }
            if (filled > 172) {
                filled = 172;
            }
            if (filled > 0) {
                add_fill(452, 150, 468, 150 + filled, COLOR_BLUE, false);
            }
        }
    }
    add_line(16, 464, 336, 1, COLOR_BLACK, true);

    /* ============ 课程列表 ============ */
    add_text(20, 342, 24, COLOR_BLACK, ALIGN_LEFT,
             view.title[0] ? view.title : "暂无课程", true);

    if (view.has_courses && view.count > 1) {
        int line_y = 382;
        for (int i = 1; i < view.count && i < 4; ++i) {
            const ss_course_t *c = view.items[i];
            add_text(20, line_y, 24, COLOR_BLUE, ALIGN_LEFT, c->start, true);
            fit_text(24, c->name, 360, buf, sizeof(buf));
            add_text(96, line_y, 24, COLOR_BLACK, ALIGN_LEFT, buf, true);
            if (c->room[0] || c->teacher[0]) {
                char raw[160];
                if (c->room[0] && c->teacher[0]) {
                    snprintf(raw, sizeof(raw), "%s·%s", c->room, c->teacher);
                } else if (c->room[0]) {
                    snprintf(raw, sizeof(raw), "%s", c->room);
                } else {
                    snprintf(raw, sizeof(raw), "%s", c->teacher);
                }
                fit_text(17, raw, 360, buf, sizeof(buf));
                add_text(96, line_y + 32, 17, COLOR_BLACK, ALIGN_LEFT, buf, true);
            }
            line_y += 66;
        }
    } else if (view.has_courses && view.count == 1) {
        add_text(20, 396, 24, COLOR_BLACK, ALIGN_LEFT,
                 view.is_today ? "今天没有更多课了" : "只排了这一节", true);
    }
    add_line(16, 464, 584, 1, COLOR_BLACK, true);

    /* ============ 余额区 ============ */
    if (balance != NULL) {
        balance_threshold_row(592, "电费", balance->has_electricity,
                              balance->electricity, 10.0);
        balance_threshold_row(636, "饭卡", balance->has_meal,
                              balance->meal, 30.0);
    } else {
        add_text(24, 592, 34, COLOR_BLACK, ALIGN_LEFT, "电费 —", true);
        add_text(24, 636, 34, COLOR_BLACK, ALIGN_LEFT, "饭卡 —", true);
    }

    char today_md[8];
    snprintf(today_md, sizeof(today_md), "%02u/%02u",
             (unsigned)((tm.tm_mon + 1) % 100), (unsigned)(tm.tm_mday % 100));
    /* 「今日消费」只在消费日期就是今天时才显示；跨天后旧数据不再冒充今日 */
    bool spend_today = balance != NULL && balance->has_spend &&
                       strcmp(balance->spend_date, today_md) == 0;

    /* 余额更新时间文本（有账单记录时也会追加到底部行） */
    bool have_updated = false;
    bool updated_today = false;
    char upd[32] = "";
    char upd_short[16] = "";
    if (balance != NULL && balance->updated > 0) {
        struct tm ut;
        if (localtime_r(&balance->updated, &ut) != NULL) {
            have_updated = true;
            updated_today = ut.tm_year == tm.tm_year && ut.tm_mon == tm.tm_mon &&
                            ut.tm_mday == tm.tm_mday;
            snprintf(upd_short, sizeof(upd_short), "更新 %02d:%02d", ut.tm_hour, ut.tm_min);
            if (updated_today) {
                snprintf(upd, sizeof(upd), "%s", upd_short);
            } else {
                snprintf(upd, sizeof(upd), "更新 %02d/%02d %02d:%02d",
                         ut.tm_mon + 1, ut.tm_mday, ut.tm_hour, ut.tm_min);
            }
        }
    }

    if (balance != NULL && (spend_today || balance->has_last)) {
        buf[0] = '\0';
        size_t used = 0;
        if (spend_today) {
            used += (size_t)snprintf(buf + used, sizeof(buf) - used,
                                     "今日 ¥%.2f", balance->today_spent);
        }
        if (balance->has_last) {
            if (used > 0 && used < sizeof(buf)) {
                used += (size_t)snprintf(buf + used, sizeof(buf) - used, "  ·  ");
            }
            if (used < sizeof(buf)) {
                if (balance->last_date[0] && strcmp(balance->last_date, today_md) != 0) {
                    /* 最近一笔不是今天：带上日期，避免误以为是刚才消费的 */
                    snprintf(buf + used, sizeof(buf) - used, "最近 %s %s ¥%.2f",
                             balance->last_date, balance->last_time, balance->last_amount);
                } else {
                    snprintf(buf + used, sizeof(buf) - used, "最近 %s ¥%.2f",
                             balance->last_time, balance->last_amount);
                }
            }
        }
        /* 有账单记录也把更新时间带上；放不下时依次降级：
         * 宽松分隔 → 紧凑分隔 → 非当天时去掉更新日期（仍标红提示过期）→ 裁切 */
        if (have_updated) {
            char full[320];
            const ss_font_t *f17 = font_get(17);
            snprintf(full, sizeof(full), "%s  ·  %s", buf, upd);
            if (f17 != NULL && font_text_width(f17, full) > 440) {
                snprintf(full, sizeof(full), "%s · %s", buf, upd);
            }
            if (f17 != NULL && font_text_width(f17, full) > 440 && !updated_today) {
                snprintf(full, sizeof(full), "%s · %s", buf, upd_short);
            }
            if (f17 != NULL && font_text_width(f17, full) > 440) {
                fit_text(17, full, 440, buf, sizeof(buf));
            } else {
                /* full 能放下时其字节数远小于 buf 容量；用 fit_text 统一归一化，避免 %s 截断告警 */
                fit_text(17, full, 440, buf, sizeof(buf));
            }
        }
        add_text(24, 688, 17, (have_updated && !updated_today) ? COLOR_RED : COLOR_BLACK,
                 ALIGN_LEFT, buf, true);
    } else if (balance != NULL &&
               (balance->has_electricity || balance->has_meal) && have_updated) {
        add_text(24, 688, 17, updated_today ? COLOR_BLACK : COLOR_RED,
                 ALIGN_LEFT, upd, true);
    } else {
        add_text(24, 688, 17, COLOR_BLACK, ALIGN_LEFT, "余额未接入", true);
    }

    return scene_hash();
}

/* ================= 流式帧生成 ================= */

static bool glyph_for(const ss_font_t *font, uint32_t cp, int *index_out)
{
    int idx = font_glyph_index(font, cp);
    if (idx < 0) {
        idx = font_glyph_index(font, '?');
    }
    *index_out = idx;
    return idx >= 0;
}

static void draw_text_column(const ss_elem_t *e, int x)
{
    const ss_font_t *font = font_get(e->font_size);
    if (font == NULL) {
        return;
    }
    const char *text = s_scene.pool + e->text_off;
    const char *p = text;
    int pen_x = e->x0;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        uint8_t adv = font_advance(font, cp);
        int idx = -1;
        if (glyph_for(font, cp, &idx)) {
            if (x >= pen_x && x < pen_x + (int)font->cell_w) {
                int gx = x - pen_x;
                bool has_halo = e->halo_color != 0xFF;
                for (int gy = 0; gy < (int)font->cell_h; ++gy) {
                    int y = e->y0 + gy;
                    if (y < 0 || y >= FRAME_H) {
                        continue;
                    }
                    if (font_glyph_pixel(font, idx, gx, gy)) {
                        s_pixels[y] = e->color;
                    } else if (has_halo &&
                               (font_glyph_pixel(font, idx, gx - 1, gy) ||
                                font_glyph_pixel(font, idx, gx + 1, gy) ||
                                font_glyph_pixel(font, idx, gx, gy - 1) ||
                                font_glyph_pixel(font, idx, gx, gy + 1))) {
                        s_pixels[y] = e->halo_color;
                    }
                }
            }
        }
        pen_x += adv;
        if (pen_x >= FRAME_W) {
            break;
        }
    }
}

/* 点 (x,y) 是否在圆角矩形内：与 tools/preview_standalone.py 的 _inside 算法一致 */
/* 4×4 Bayer 有序抖动：返回 true 时取 color（红），false 取 color2（黄）；
 * 阈值 6 对应 10/16 = 62.5% 红（绝对屏幕坐标，与 tools/preview_standalone.py 一致） */
static bool orange_mask_red(int x, int y, int x0, int y0)
{
    (void)x0;
    (void)y0;
    static const uint8_t bayer[4][4] = {
        { 0, 8, 2, 10 },
        { 12, 4, 14, 6 },
        { 3, 11, 1, 9 },
        { 15, 7, 13, 5 },
    };
    return bayer[y & 3][x & 3] >= ORANGE_RED_THRESHOLD;
}

static bool in_round_rect(int x, int y, int x0, int y0, int x1, int y1, int r)
{
    if (x < x0 || x > x1 || y < y0 || y > y1) {
        return false;
    }
    if (r <= 0) {
        return true;
    }
    int cx = x < x0 + r ? x0 + r : (x > x1 - r ? x1 - r : x);
    int cy = y < y0 + r ? y0 + r : (y > y1 - r ? y1 - r : y);
    int dx = x - cx;
    int dy = y - cy;
    return dx * dx + dy * dy <= r * r;
}

/* 有效圆角半径：不超过矩形短边一半 */
static int elem_radius(const ss_elem_t *e)
{
    int r = e->radius;
    int hw = (e->x1 - e->x0 + 1) / 2;
    int hh = (e->y1 - e->y0 + 1) / 2;
    if (r > hw) {
        r = hw;
    }
    if (r > hh) {
        r = hh;
    }
    return r < 0 ? 0 : r;
}

static void render_column(int x)
{
    for (int y = 0; y < FRAME_H; ++y) {
        s_pixels[y] = COLOR_WHITE;
    }

    for (int i = 0; i < s_scene.count; ++i) {
        const ss_elem_t *e = &s_scene.elems[i];
        switch (e->type) {
        case ELEM_FILL:
            if (x >= e->x0 && x <= e->x1) {
                int y0 = e->y0 < 0 ? 0 : e->y0;
                int y1 = e->y1 > FRAME_H - 1 ? FRAME_H - 1 : e->y1;
                if (e->radius > 0) {
                    int r = elem_radius(e);
                    for (int y = y0; y <= y1; ++y) {
                        if (in_round_rect(x, y, e->x0, e->y0, e->x1, e->y1, r)) {
                            s_pixels[y] = e->color;
                        }
                    }
                } else {
                    for (int y = y0; y <= y1; ++y) {
                        s_pixels[y] = e->color;
                    }
                }
            }
            break;
        case ELEM_DITHER_FILL:
            if (x >= e->x0 && x <= e->x1) {
                int y0 = e->y0 < 0 ? 0 : e->y0;
                int y1 = e->y1 > FRAME_H - 1 ? FRAME_H - 1 : e->y1;
                if (e->radius > 0) {
                    int r = elem_radius(e);
                    for (int y = y0; y <= y1; ++y) {
                        if (in_round_rect(x, y, e->x0, e->y0, e->x1, e->y1, r)) {
                            s_pixels[y] = orange_mask_red(x, y, e->x0, e->y0)
                                              ? e->color : e->color2;
                        }
                    }
                } else {
                    for (int y = y0; y <= y1; ++y) {
                        s_pixels[y] = orange_mask_red(x, y, e->x0, e->y0)
                                          ? e->color : e->color2;
                    }
                }
            }
            break;
        case ELEM_OUTLINE:
            if (x >= e->x0 && x <= e->x1) {
                int t = e->thickness > 0 ? e->thickness : 1;
                int y0 = e->y0 < 0 ? 0 : e->y0;
                int y1 = e->y1 > FRAME_H - 1 ? FRAME_H - 1 : e->y1;
                if (e->radius > 0) {
                    int r = elem_radius(e);
                    int ir = r - t;
                    if (ir < 0) {
                        ir = 0;
                    }
                    for (int y = y0; y <= y1; ++y) {
                        if (in_round_rect(x, y, e->x0, e->y0, e->x1, e->y1, r) &&
                            !in_round_rect(x, y, e->x0 + t, e->y0 + t,
                                           e->x1 - t, e->y1 - t, ir)) {
                            s_pixels[y] = e->color;
                        }
                    }
                } else {
                    for (int k = 0; k < t; ++k) {
                        int top = e->y0 + k;
                        int bottom = e->y1 - k;
                        if (top >= 0 && top < FRAME_H) {
                            s_pixels[top] = e->color;
                        }
                        if (bottom >= 0 && bottom < FRAME_H) {
                            s_pixels[bottom] = e->color;
                        }
                    }
                    if (x < e->x0 + t || x > e->x1 - t) {
                        for (int y = y0; y <= y1; ++y) {
                            s_pixels[y] = e->color;
                        }
                    }
                }
            }
            break;
        case ELEM_LINE:
            if (x >= e->x0 && x <= e->x1) {
                int t = e->thickness > 0 ? e->thickness : 1;
                for (int k = 0; k < t; ++k) {
                    int y = e->y0 + k;
                    if (y >= 0 && y < FRAME_H) {
                        s_pixels[y] = e->color;
                    }
                }
            }
            break;
        case ELEM_TEXT:
            if (x >= e->x0 && x < FRAME_W) {
                draw_text_column(e, x);
            }
            break;
        default:
            break;
        }
    }

    if (show_trends) draw_trends(x);
    for (int i = 0; i < FRAME_COL_BYTES; ++i) {
        s_col[i] = (uint8_t)((s_pixels[i * 2] << 4) | s_pixels[i * 2 + 1]);
    }
}

typedef struct {
    int col;
    int col_off;
} frame_reader_t;

static esp_err_t frame_read_cb(void *ctx, uint8_t *buf, size_t cap, size_t *got)
{
    frame_reader_t *r = (frame_reader_t *)ctx;
    size_t n = 0;
    while (n < cap && r->col < FRAME_W) {
        if (r->col_off == 0) {
            /* 设备帧按 x=479→0 倒序输出（与官方 eink_pipeline.js makeFrame 一致），
             * 正序送入会让画面左右镜像。这里把帧列号映射回逻辑 x 坐标。 */
            render_column(FRAME_W - 1 - r->col);
        }
        size_t chunk = (size_t)(FRAME_COL_BYTES - r->col_off);
        if (chunk > cap - n) {
            chunk = cap - n;
        }
        memcpy(buf + n, s_col + r->col_off, chunk);
        n += chunk;
        r->col_off += (int)chunk;
        if (r->col_off == FRAME_COL_BYTES) {
            r->col_off = 0;
            r->col++;
        }
    }
    *got = n;
    if (n == 0 && r->col >= FRAME_W) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

bool scene_flush(void)
{
    static frame_reader_t reader;
    reader.col = 0;
    reader.col_off = 0;
    screen_rotation_lock();
    esp_err_t err = screen_driver_show_stream(frame_read_cb, &reader);
    screen_rotation_unlock();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "刷屏完成");
        return true;
    }
    ESP_LOGE(TAG, "刷屏失败: %s", esp_err_to_name(err));
    return false;
}
