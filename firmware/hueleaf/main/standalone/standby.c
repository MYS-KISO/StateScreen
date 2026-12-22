#include "standby.h"

#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "screen_driver.h"
#include "screen_rotation.h"

static const char *TAG = "standby";

#define STANDBY_MAGIC 0x53534259u /* 'SSBY' */
#define STANDBY_FORMAT 1u
#define STANDBY_HEADER_BYTES 16u
#define STANDBY_WRITE_CHUNK 4096u
#define STANDBY_SECTOR_BYTES 4096u

typedef struct {
    uint32_t magic;
    uint32_t format;
    uint32_t length;
    uint32_t checksum;
} standby_header_t;

typedef struct {
    bool active;
    const esp_partition_t *part;
    uint32_t accepted;   /* 已接收的帧字节数 */
    uint32_t flushed;    /* 已写入 Flash 的帧字节数 */
    uint32_t hash;       /* FNV-1a */
    uint32_t buffered;
    uint8_t buf[STANDBY_WRITE_CHUNK];
} standby_writer_t;

static standby_writer_t s_writer;
static bool s_checked;
static bool s_present;
static uint32_t s_version;

static const esp_partition_t *find_partition(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "standby");
}

static uint32_t fnv1a_update(uint32_t h, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

bool standby_image_present(void)
{
    if (s_writer.active) {
        return false; /* 正在写入新图：期间不要使用旧图 */
    }
    if (s_checked) {
        return s_present;
    }
    s_checked = true;
    s_present = false;

    const esp_partition_t *part = find_partition();
    if (part == NULL || part->size < STANDBY_HEADER_BYTES + SS_STANDBY_FRAME_BYTES) {
        return false;
    }
    standby_header_t header;
    if (esp_partition_read(part, 0, &header, sizeof(header)) != ESP_OK) {
        return false;
    }
    if (header.magic != STANDBY_MAGIC || header.format != STANDBY_FORMAT ||
        header.length != SS_STANDBY_FRAME_BYTES) {
        return false;
    }
    uint32_t hash = 2166136261u;
    uint8_t buf[1024];
    size_t off = 0;
    while (off < SS_STANDBY_FRAME_BYTES) {
        size_t n = SS_STANDBY_FRAME_BYTES - off;
        if (n > sizeof(buf)) {
            n = sizeof(buf);
        }
        if (esp_partition_read(part, STANDBY_HEADER_BYTES + off, buf, n) != ESP_OK) {
            return false;
        }
        hash = fnv1a_update(hash, buf, n);
        off += n;
    }
    s_present = (hash == header.checksum);
    if (!s_present) {
        ESP_LOGW(TAG, "待机图片校验失败（分区内容损坏）");
    }
    return s_present;
}

uint32_t standby_image_version(void)
{
    return __atomic_load_n(&s_version, __ATOMIC_ACQUIRE);
}

bool standby_update_active(void)
{
    return s_writer.active;
}

bool standby_writer_begin(void)
{
    if (s_writer.active) {
        return false;
    }
    const esp_partition_t *part = find_partition();
    if (part == NULL || part->size < STANDBY_HEADER_BYTES + SS_STANDBY_FRAME_BYTES) {
        ESP_LOGW(TAG, "standby 分区不可用（需要重新烧录分区表）");
        return false;
    }
    /* 与屏幕刷屏/待机刷图互斥：避免一边刷待机图一边擦写分区 */
    screen_rotation_lock();
    memset(&s_writer, 0, sizeof(s_writer));
    s_writer.part = part;
    s_writer.hash = 2166136261u;

    size_t erase = (STANDBY_HEADER_BYTES + SS_STANDBY_FRAME_BYTES + STANDBY_SECTOR_BYTES - 1u) &
                   ~(size_t)(STANDBY_SECTOR_BYTES - 1u);
    esp_err_t err = esp_partition_erase_range(part, 0, erase);
    if (err != ESP_OK) {
        screen_rotation_unlock();
        ESP_LOGE(TAG, "擦除 standby 分区失败: %s", esp_err_to_name(err));
        return false;
    }
    s_writer.active = true;
    s_checked = true;
    s_present = false;
    return true;
}

bool standby_writer_write(const uint8_t *data, size_t len)
{
    if (!s_writer.active || data == NULL) {
        return false;
    }
    if (len > (size_t)SS_STANDBY_FRAME_BYTES - s_writer.accepted) {
        ESP_LOGW(TAG, "待机图片数据超出 %u 字节", (unsigned)SS_STANDBY_FRAME_BYTES);
        return false;
    }
    s_writer.hash = fnv1a_update(s_writer.hash, data, len);
    s_writer.accepted += (uint32_t)len;

    size_t pos = 0;
    while (pos < len) {
        size_t room = STANDBY_WRITE_CHUNK - s_writer.buffered;
        size_t take = len - pos;
        if (take > room) {
            take = room;
        }
        memcpy(s_writer.buf + s_writer.buffered, data + pos, take);
        s_writer.buffered += (uint32_t)take;
        pos += take;
        if (s_writer.buffered == STANDBY_WRITE_CHUNK) {
            esp_err_t err = esp_partition_write(s_writer.part,
                                                STANDBY_HEADER_BYTES + s_writer.flushed,
                                                s_writer.buf, STANDBY_WRITE_CHUNK);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "写入待机图片失败: %s", esp_err_to_name(err));
                return false;
            }
            s_writer.flushed += STANDBY_WRITE_CHUNK;
            s_writer.buffered = 0;
        }
    }
    return true;
}

bool standby_writer_finish(uint32_t expected_hash, bool has_expected)
{
    if (!s_writer.active || s_writer.accepted != SS_STANDBY_FRAME_BYTES) {
        standby_writer_abort();
        return false;
    }
    if (s_writer.buffered > 0) {
        if ((s_writer.buffered & 3u) != 0) {
            ESP_LOGW(TAG, "待机图片尾部未按 4 字节对齐 (%u)", (unsigned)s_writer.buffered);
            standby_writer_abort();
            return false;
        }
        esp_err_t err = esp_partition_write(s_writer.part,
                                            STANDBY_HEADER_BYTES + s_writer.flushed,
                                            s_writer.buf, s_writer.buffered);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "写入待机图片尾部失败: %s", esp_err_to_name(err));
            standby_writer_abort();
            return false;
        }
        s_writer.flushed += s_writer.buffered;
        s_writer.buffered = 0;
    }
    if (s_writer.flushed != SS_STANDBY_FRAME_BYTES) {
        ESP_LOGW(TAG, "待机图片长度不符: %u", (unsigned)s_writer.flushed);
        standby_writer_abort();
        return false;
    }
    if (has_expected && expected_hash != s_writer.hash) {
        ESP_LOGW(TAG, "待机图片校验不一致: 期望 %08x 实际 %08x",
                 (unsigned)expected_hash, (unsigned)s_writer.hash);
        standby_writer_abort();
        return false;
    }
    standby_header_t header = {
        .magic = STANDBY_MAGIC,
        .format = STANDBY_FORMAT,
        .length = SS_STANDBY_FRAME_BYTES,
        .checksum = s_writer.hash,
    };
    esp_err_t err = esp_partition_write(s_writer.part, 0, &header, sizeof(header));
    s_writer.active = false;
    screen_rotation_unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "写入待机图片头失败: %s", esp_err_to_name(err));
        s_checked = false;
        return false;
    }
    s_checked = true;
    s_present = true;
    __atomic_add_fetch(&s_version, 1, __ATOMIC_ACQ_REL);
    ESP_LOGI(TAG, "待机图片已保存: %u 字节, 校验 %08x",
             (unsigned)SS_STANDBY_FRAME_BYTES, (unsigned)s_writer.hash);
    return true;
}

void standby_writer_abort(void)
{
    if (s_writer.active) {
        s_writer.active = false;
        screen_rotation_unlock();
    }
    s_checked = false;
    s_present = false;
}

typedef struct {
    const esp_partition_t *part;
    size_t off;
} standby_reader_t;

static esp_err_t standby_read_cb(void *ctx, uint8_t *buf, size_t cap, size_t *got)
{
    standby_reader_t *r = (standby_reader_t *)ctx;
    *got = 0;
    if (r->off >= SS_STANDBY_FRAME_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t n = SS_STANDBY_FRAME_BYTES - r->off;
    if (n > cap) {
        n = cap;
    }
    esp_err_t err = esp_partition_read(r->part, STANDBY_HEADER_BYTES + r->off, buf, n);
    if (err != ESP_OK) {
        return err;
    }
    r->off += n;
    *got = n;
    return ESP_OK;
}

bool standby_flush(void)
{
    const esp_partition_t *part = find_partition();
    if (part == NULL || !standby_image_present()) {
        return false;
    }
    standby_reader_t reader = { .part = part, .off = 0 };
    screen_rotation_lock();
    esp_err_t err = screen_driver_show_stream(standby_read_cb, &reader);
    screen_rotation_unlock();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "待机图片刷屏失败: %s", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "待机图片已刷屏");
    return true;
}
