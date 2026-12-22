#ifndef STANDALONE_STANDBY_H
#define STANDALONE_STANDBY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * 待机图片：存放在单独的 standby 数据分区
 * 布局 = 16 字节头 + 172800 字节六色设备帧（与 /api/frame 上传的 body 字节序一致）。
 * 头字段（小端）：magic('SSBY')、format(1)、length(172800)、FNV-1a 校验。
 */
#define SS_STANDBY_FRAME_BYTES 172800u

/* 是否有可用的待机图片（校验头与 FNV；第一次调用会读一遍，结果缓存） */
bool standby_image_present(void);

/* 待机图片版本号：每次保存成功 +1，主循环据此判断待机画面是否要重刷 */
uint32_t standby_image_version(void);

/* 是否有正在进行的待机图片写入（HTTP 上传中） */
bool standby_update_active(void);

/* 流式保存（HTTP 上传用）：begin → write 任意分块 → finish(true) 或 abort。
 * finish 校验总长度与可选的期望哈希（与前端 X-Eink-Checksum 一致）。 */
bool standby_writer_begin(void);
bool standby_writer_write(const uint8_t *data, size_t len);
bool standby_writer_finish(uint32_t expected_hash, bool has_expected);
void standby_writer_abort(void);

/* 把待机图片流式刷到屏幕（内部持旋转锁），成功返回 true */
bool standby_flush(void);

#endif /* STANDALONE_STANDBY_H */
