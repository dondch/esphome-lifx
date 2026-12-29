/* Boot guard logic, no framework needed. See devices/tile/README.md, "Boot guard". */
#ifndef GUARD_CORE_H
#define GUARD_CORE_H
#include <stdint.h>

#define G_OTADATA      0x00D000u      /* two sectors */
#define G_SLOT0        0x010000u
#define G_SLOT1        0x100000u
#define G_SLOT_SIZE    0xF0000u
#define G_STATE        0x1F9000u      /* keep records */
#define G_COUNTER      0x1FA000u      /* boot counter */
#define G_SECTOR       0x1000u
#define G_IMAGE_MAGIC  0xE9u
#define G_ESCAPE_BOOTS 5              /* short boots before letting go */

static inline uint32_t guard_slot_addr(int slot) {
    return slot ? G_SLOT1 : G_SLOT0;
}

typedef struct {
    void *ctx;
    int (*read)(void *ctx, uint32_t addr, void *dst, uint32_t len);          /* 0 = ok */
    int (*prog)(void *ctx, uint32_t addr, const void *src, uint32_t len);    /* only clears bits */
    int (*erase)(void *ctx, uint32_t sector_addr);                           /* one sector */
    int (*unlock)(void *ctx);            /* may be NULL */
    int (*image_valid)(void *ctx, int slot);   /* 1 = valid; may be NULL */
} guard_hal_t;

typedef enum {
    G_TRIAL = 1,         /* not kept: the other slot starts next */
    G_KEPT = 2,          /* call guard_survived() later */
    G_ESCAPED = 3,       /* restart now, the other slot starts */
    G_STUCK = 4,         /* other slot not selectable: stay reachable, retry */
    G_NO_FALLBACK = 5    /* no image in the other slot */
} guard_result_t;

typedef struct {
    uint32_t seq, crc;
    int valid;
} guard_entry_t;

uint32_t guard_crc(uint32_t seq);
int  guard_read_entries(const guard_hal_t *h, guard_entry_t e[2]);       /* 0 = ok */
int  guard_pick(const guard_entry_t e[2]);                 /* slot by otadata */
int  guard_boot_slot(const guard_hal_t *h);                /* same, skips an invalid image; -1 = read error */
int  guard_point_at(const guard_hal_t *h, int slot);       /* 0 = verified */

guard_result_t guard_early(const guard_hal_t *h, int my_slot, uint64_t my_id);
int  guard_keep(const guard_hal_t *h, int my_slot, uint64_t my_id);      /* 0 = kept */
/* 0 = done, restart; refused without a whole image in the other slot */
int  guard_go_previous(const guard_hal_t *h, int my_slot, uint64_t my_id);
void guard_survived(const guard_hal_t *h);
int  guard_is_kept(const guard_hal_t *h, uint64_t my_id);
/* 1 = this boot is recorded */
int  guard_counter_ok(const guard_hal_t *h);
#endif
