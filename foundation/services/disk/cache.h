#ifndef FOUNDATION_DISK_CACHE_H
#define FOUNDATION_DISK_CACHE_H
#include <stdint.h>

/* LRU windows of 64 KiB, private to the single-threaded disk service.
 * Returned bytes remain valid until the next cache operation. Eight windows
 * (512 KiB) hold what one create/remove touches (superblock, bitmap, inodes,
 * the directory and the file's blocks) plus the executables: with four, the
 * regions evicted each other and every operation reread 64 KiB windows at
 * 10 ms of access latency each. Tang Console (a RAM disk without seek
 * latency) builds with four (boot/build.py). */
#ifndef DISK_CACHE_WINDOWS
#define DISK_CACHE_WINDOWS 8u
#endif
#define DISK_CACHE_SECTORS 128u
#define DISK_CACHE_ALL 0xFFFFFFFFu
typedef int32_t (*disk_read_fn)(uint32_t drive, uint32_t lba, uint32_t count, void *buf);

int32_t disk_cache_read(uint32_t drive, uint32_t lba, uint32_t count, uint32_t capacity,
                        disk_read_fn read, const uint8_t **out);
void disk_cache_drop(uint32_t drive);
/* Call after a successful write: copies the written sectors (4-byte aligned)
 * into every overlapping window. After a failed write the media is unknown:
 * drop with disk_cache_drop(DISK_CACHE_ALL) instead. */
void disk_cache_write(uint32_t drive, uint32_t lba, uint32_t count, const uint8_t *data);
#endif
