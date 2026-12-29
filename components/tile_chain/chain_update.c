/* Follower side of a cable update. It overwrites the running slot, so everything here must run
   from RAM or ROM: no flash code, strings or switch tables. */
#include <stdint.h>
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_rom_crc.h"
#include "esp_rom_spiflash.h"
#include "esp_rom_sys.h"
#include "esp_private/cache_utils.h"
#include "hal/uart_ll.h"
#include "hal/mwdt_ll.h"
#include "soc/uart_struct.h"
#include "soc/timer_group_struct.h"
#include "rtc_wdt.h"
#include "xtensa/xtruntime.h"
#include "chain_update.h"

#define U (&UART1)
#define HDR TILE_CHAIN_HDR
#define TAIL TILE_CHAIN_TAIL
#define CHUNK TILE_UPD_CHUNK
#define SECTOR 0x1000u
#define SLOT0 0x10000u
#define SLOT1 0x100000u
#define MODE_BY_POSITION 2
#define MODE_BY_MAC 3
#define WAIT_BEFORE_ERASE_MS 5000u /* nothing erased yet: give up */
#define WAIT_AFTER_ERASE_MS 10000u /* already erasing: reset */
#define HALF_FRAME_MS 5u           /* drop a half frame */

static uint8_t s_rx[1100];
static uint32_t s_blk[CHUNK / 4];
static uint32_t s_chk[CHUNK / 4];
static uint8_t s_tx[64];
static uint32_t s_per_us;
/* ms without a frame for this tile; frames for others do not reset it */
static uint32_t s_waited;

extern void tile_guard_full_reset(void);

static inline uint32_t IRAM_ATTR now(void) { return esp_cpu_get_cycle_count(); }

/* must be inlined, not in flash */
static inline __attribute__((always_inline)) uint32_t le32(const uint8_t *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24;
}

static void IRAM_ATTR wait_us(uint32_t us) {
    uint32_t t0 = now(), d = us * s_per_us;
    while (now() - t0 < d) {
    }
}

/* Returns the frame length, 0 on timeout. */
static uint32_t IRAM_ATTR rx_frame(uint32_t timeout_ms) {
    uint32_t n = 0, t0 = now(), last = t0;
    const uint32_t ms = 1000u * s_per_us;
    for (;;) {
        uint32_t have = uart_ll_get_rxfifo_len(U);
        if (!have) {
            uint32_t t = now();
            if (t - t0 >= ms) {
                t0 += ms;
                s_waited++;
            }
            if (s_waited >= timeout_ms) return 0;
            if (n && t - last > HALF_FRAME_MS * ms) n = 0;
            continue;
        }
        if (n + have > sizeof(s_rx)) n = 0;
        uart_ll_read_rxfifo(U, s_rx + n, have);
        n += have;
        last = now();
        for (;;) {
            uint32_t k = 0;
            while (k + 4 <= n &&
                   !(s_rx[k] == 0xdd && s_rx[k + 1] == 0xcc && s_rx[k + 2] == 0xbb && s_rx[k + 3] == 0xaa)) {
                k++;
            }
            if (k) {
                for (uint32_t i = k; i < n; i++) s_rx[i - k] = s_rx[i];
                n -= k;
            }
            if (n < 8) break;
            uint32_t l = s_rx[4] | s_rx[5] << 8, nl = s_rx[6] | s_rx[7] << 8;
            int plausible = ((~l) & 0xffff) == nl && l >= HDR + TAIL && l <= sizeof(s_rx);
            if (plausible) {
                if (n < l) break;
                if (le32(s_rx + l - TAIL) == esp_rom_crc32_le(0, s_rx, l - TAIL)) return l;
            }
            s_rx[0] = 0;
        }
    }
}

static void IRAM_ATTR tx_frame(uint8_t cmd, const uint8_t *dest, const uint8_t *src, const uint8_t *payload,
                               uint32_t n) {
    uint32_t len = HDR + n + TAIL;
    uint8_t *b = s_tx;
    for (uint32_t i = 0; i < HDR; i++) b[i] = 0;
    b[0] = 0xdd;
    b[1] = 0xcc;
    b[2] = 0xbb;
    b[3] = 0xaa;
    b[4] = len;
    b[5] = len >> 8;
    b[6] = ~len;
    b[7] = (~len) >> 8;
    b[8] = 1;
    b[12] = cmd;
    b[13] = MODE_BY_MAC;
    for (int i = 0; i < 6; i++) {
        b[14 + i] = dest[i];
        b[20 + i] = src[i];
    }
    for (uint32_t i = 0; i < n; i++) b[HDR + i] = payload[i];
    uint32_t c = esp_rom_crc32_le(0, b, len - TAIL);
    uint8_t *t = b + len - TAIL;
    t[0] = c;
    t[1] = c >> 8;
    t[2] = c >> 16;
    t[3] = c >> 24;
    t[4] = 0xef;
    t[5] = 0xbe;
    t[6] = 0xad;
    t[7] = 0xde;
    uart_ll_set_rts_active_level(U, 0); /* send */
    uart_ll_write_txfifo(U, b, len);
    wait_us(20);
    while (!uart_ll_is_tx_idle(U)) {
    }
    uart_ll_set_rts_active_level(U, 1); /* listen */
}

static void IRAM_ATTR ack(const tile_upd_t *u, uint32_t next, uint8_t status) {
    uint8_t p[5] = {next, next >> 8, next >> 16, next >> 24, status};
    tx_frame(TILE_UPD_CMD_ACK, u->master, u->mac, p, 5);
}

static uint32_t IRAM_ATTR image_crc(const tile_upd_t *u) {
    uint32_t c = 0;
    for (uint32_t off = 0; off < u->len; off += CHUNK) {
        uint32_t n = u->len - off < CHUNK ? u->len - off : CHUNK;
        if (esp_rom_spiflash_read(u->base + off, s_chk, (n + 3) & ~3u) != ESP_ROM_SPIFLASH_RESULT_OK) return ~u->crc;
        c = esp_rom_crc32_le(c, (const uint8_t *) s_chk, n);
    }
    return c;
}

int IRAM_ATTR tile_chain_update_run(const tile_upd_t *u) {
    /* app slots only */
    if ((u->base != SLOT0 && u->base != SLOT1) || u->len == 0 || u->len > TILE_UPD_MAX_IMAGE) return TILE_UPD_ERR_ARGS;
    s_per_us = esp_rom_get_cpu_ticks_per_us();
    mwdt_ll_write_protect_disable(&TIMERG0);
    mwdt_ll_disable(&TIMERG0);
    mwdt_ll_write_protect_enable(&TIMERG0);
    mwdt_ll_write_protect_disable(&TIMERG1);
    mwdt_ll_disable(&TIMERG1);
    mwdt_ll_write_protect_enable(&TIMERG1);
    rtc_wdt_protect_off();
    rtc_wdt_disable();
    rtc_wdt_protect_on();
    uart_ll_disable_intr_mask(U, 0xFFFFFFFF);
    spi_flash_disable_interrupts_caches_and_other_cpu();
    uint32_t ps = XTOS_SET_INTLEVEL(XCHAL_EXCM_LEVEL);
    /* RAM and ROM only from here */
    int rc = 0, erased = 0;
    uint32_t next = 0;
    /* test read: images start with 0xE9 */
    if (esp_rom_spiflash_read(u->base, s_chk, 4) != ESP_ROM_SPIFLASH_RESULT_OK || (s_chk[0] & 0xff) != 0xE9) {
        rc = TILE_UPD_ERR_FLASH;
        goto out;
    }
    s_waited = 0;
    for (;;) {
        uint32_t l = rx_frame(erased ? WAIT_AFTER_ERASE_MS : WAIT_BEFORE_ERASE_MS);
        if (!l) {
            rc = TILE_UPD_ERR_TIMEOUT;
            goto out;
        }
        const uint8_t *f = s_rx;
        if (f[8] != 1 || f[13] != MODE_BY_POSITION || f[19] != u->pos) continue; /* not for this tile */
        const uint8_t *p = f + HDR;
        uint32_t n = l - HDR - TAIL;
        if (f[12] == TILE_UPD_CMD_CHUNK && n > 4) {
            s_waited = 0;
            uint32_t off = le32(p);
            n -= 4;
            if (n > CHUNK || (off & (CHUNK - 1)) || off + n > u->len || (n != CHUNK && off + n != u->len)) {
                ack(u, next, TILE_UPD_ACK_BAD_CHUNK);
                continue;
            }
            if (off == 0) next = 0; /* restart from the beginning */
            if (off < next) { /* already written */
                ack(u, next, TILE_UPD_ACK_OK);
                continue;
            }
            if (off != next) {
                ack(u, next, TILE_UPD_ACK_WRONG_OFFSET);
                continue;
            }
            uint8_t *d = (uint8_t *) s_blk;
            uint32_t n4 = (n + 3) & ~3u;
            for (uint32_t i = 0; i < n4; i++) d[i] = i < n ? p[4 + i] : 0xff;
            int bad = 0;
            if (((u->base + off) & (SECTOR - 1)) == 0) {
                erased = 1;
                bad |= esp_rom_spiflash_erase_sector((u->base + off) / SECTOR) != ESP_ROM_SPIFLASH_RESULT_OK;
            }
            bad |= esp_rom_spiflash_write(u->base + off, s_blk, n4) != ESP_ROM_SPIFLASH_RESULT_OK;
            bad |= esp_rom_spiflash_read(u->base + off, s_chk, n4) != ESP_ROM_SPIFLASH_RESULT_OK;
            for (uint32_t i = 0; i < n4 / 4; i++) bad |= s_chk[i] != s_blk[i];
            if (bad) {
                ack(u, next, TILE_UPD_ACK_FLASH_ERROR);
                continue;
            }
            next = off + n;
            ack(u, next, TILE_UPD_ACK_OK);
        } else if (f[12] == TILE_UPD_CMD_END) {
            s_waited = 0;
            if (next != u->len) {
                ack(u, next, TILE_UPD_ACK_INCOMPLETE);
                continue;
            }
            if (image_crc(u) != u->crc) {
                ack(u, next, TILE_UPD_ACK_BAD_CRC);
                next = 0;
                continue;
            }
            ack(u, next, TILE_UPD_ACK_OK);
            wait_us(20000);
            tile_guard_full_reset();
        }
    }
out:
    if (erased) tile_guard_full_reset(); /* slot is broken: the other one boots */
    XTOS_RESTORE_INTLEVEL(ps);
    spi_flash_enable_interrupts_caches_and_other_cpu();
    return rc;
}
