/* Shared by tile_chain.cpp and chain_update.c. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define TILE_CHAIN_HDR 26u    /* bytes before the payload */
#define TILE_CHAIN_TAIL 8u    /* CRC-32, end marker */
#define TILE_UPD_CHUNK 512u   /* image bytes per chunk */
#define TILE_UPD_MAX_IMAGE 0xF0000u

#define TILE_UPD_CMD_BEGIN 0x44       /* u32 length, u32 CRC-32 */
#define TILE_UPD_CMD_BEGIN_REPLY 0x45 /* u8 TILE_UPD_READY or TILE_UPD_REFUSED_* */
#define TILE_UPD_CMD_CHUNK 0x46       /* u32 offset, data */
#define TILE_UPD_CMD_ACK 0x47         /* u32 next offset, u8 TILE_UPD_ACK_* */
#define TILE_UPD_CMD_END 0x48
#define TILE_UPD_CMD_KEEP 0x49        /* keep the running image */
#define TILE_UPD_CMD_KEEP_REPLY 0x4A  /* i8 result, 0 = kept */

enum {
    TILE_UPD_READY = 0,
    TILE_UPD_REFUSED_NO_SLOT = 1,     /* running slot unknown */
    TILE_UPD_REFUSED_NO_FALLBACK = 2, /* no valid image in the other slot */
    TILE_UPD_REFUSED_LENGTH = 3,
    TILE_UPD_REFUSED_NOT_KEPT = 4,    /* still on trial */
};

enum {
    TILE_UPD_ACK_OK = 0,
    TILE_UPD_ACK_WRONG_OFFSET = 1,
    TILE_UPD_ACK_FLASH_ERROR = 2,
    TILE_UPD_ACK_BAD_CHUNK = 3,    /* bad size or offset */
    TILE_UPD_ACK_INCOMPLETE = 4,   /* END too early */
    TILE_UPD_ACK_BAD_CRC = 5,      /* start again from 0 */
};

enum {
    TILE_UPD_ERR_ARGS = -10,
    TILE_UPD_ERR_FLASH = -11,
    TILE_UPD_ERR_TIMEOUT = -12,
};

typedef struct {
    uint32_t base;     /* address of the running slot */
    uint32_t len, crc; /* new image */
    uint8_t pos;       /* position in the chain */
    uint8_t mac[6], master[6];
} tile_upd_t;

/* Returns only if nothing was erased; otherwise resets. */
int tile_chain_update_run(const tile_upd_t *u);

#ifdef __cplusplus
}
#endif
