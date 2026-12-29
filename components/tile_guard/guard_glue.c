/* Early boot hook, full reset, flash access and private NVS. */
#include <string.h>
#include "sdkconfig.h"
#include "esp_private/startup_internal.h"
#include "esp_system.h"
#include "esp_flash.h"
#include "esp_flash_chips/esp_flash_types.h"
#include "hal/spi_flash_types.h"
#include "spi_flash_mmap.h"
#include "esp_image_format.h"
#include "esp_app_desc.h"
#include "esp_partition.h"
#include "esp_rom_sys.h"
#include "esp_cpu.h"
#include "esp_attr.h"
#include "rtc_wdt.h"
#include "esp32/rom/rtc.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "guard_core.h"

/* Every restart is a full reset by the RTC watchdog. */
#define RESET_WDT_MS 50
#define RESET_WAIT_US 2000000          /* then the ordinary restart */

void __real_esp_restart_noos(void);

static void IRAM_ATTR full_reset(void) {
    esp_cpu_intr_disable(0xFFFFFFFF);
    rtc_wdt_protect_off();
    rtc_wdt_disable();
    rtc_wdt_set_length_of_reset_signal(RTC_WDT_SYS_RESET_SIG, RTC_WDT_LENGTH_3_2us);
    rtc_wdt_set_stage(RTC_WDT_STAGE0, RTC_WDT_STAGE_ACTION_RESET_RTC);
    rtc_wdt_set_time(RTC_WDT_STAGE0, RESET_WDT_MS);
    rtc_wdt_enable();
    rtc_wdt_protect_on();
    esp_rom_delay_us(RESET_WAIT_US);
    __real_esp_restart_noos();
    for (;;) { }
}

void IRAM_ATTR __wrap_esp_restart_noos(void) {
    full_reset();
}

void IRAM_ATTR __wrap_esp_restart_noos_dig(void) {
    full_reset();
}

void IRAM_ATTR tile_guard_full_reset(void) {
    full_reset();
}

#define FLASH_CMD_WRITE_ENABLE 0x06
#define FLASH_CMD_UNLOCK 0x2B          /* after a write-enable */
#define FLASH_CMD_READ_LOCKS 0x2F

static int h_read(void *c, uint32_t a, void *d, uint32_t n) {
    (void)c;
    return esp_flash_read(NULL, d, a, n) == ESP_OK ? 0 : -1;
}

static int h_prog(void *c, uint32_t a, const void *s, uint32_t n) {
    (void)c;
    return esp_flash_write(NULL, s, a, n) == ESP_OK ? 0 : -1;
}

static int h_erase(void *c, uint32_t a) {
    (void)c;
    return esp_flash_erase_region(NULL, a, G_SECTOR) == ESP_OK ? 0 : -1;
}

/* IRAM: the flash cache is off here. */
static int IRAM_ATTR h_unlock(void *c) {
    (void)c;
    esp_flash_t *chip = esp_flash_default_chip;
    if (!chip || !chip->host || !chip->host->driver || !chip->host->driver->common_command) return -1;
    if (chip->os_func && chip->os_func->start && chip->os_func->start(chip->os_func_data, 0) != ESP_OK) return -1;
    spi_flash_trans_t wren = { .command = FLASH_CMD_WRITE_ENABLE };
    spi_flash_trans_t ulk = { .command = FLASH_CMD_UNLOCK, .address_bitlen = 24, .address = 0 };
    esp_err_t e = chip->host->driver->common_command(chip->host, &wren);
    if (e == ESP_OK) e = chip->host->driver->common_command(chip->host, &ulk);
    if (chip->os_func && chip->os_func->end) chip->os_func->end(chip->os_func_data);
    return e == ESP_OK ? 0 : -1;
}

/* 1 = valid */
static int image_verify(int slot, unsigned *len) {
    esp_partition_pos_t pos = { .offset = guard_slot_addr(slot), .size = G_SLOT_SIZE };
    esp_image_metadata_t md;
    if (esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &md) != ESP_OK) return 0;
    if (len) *len = md.image_len;
    return 1;
}

static int h_image_valid(void *c, int slot) {
    (void)c;
    return image_verify(slot, NULL);
}

static const guard_hal_t HAL = { NULL, h_read, h_prog, h_erase, h_unlock, h_image_valid };

#define ID_IF_NO_HASH 0x4755415244ull  /* "GUARD": for a blank ELF hash */

static guard_result_t s_result;
static int s_slot = -1;
static uint64_t s_id;

const char *tile_guard_result_name(void) {
    switch (s_result) {
    case G_TRIAL: return "TRIAL";
    case G_KEPT: return "KEPT";
    case G_ESCAPED: return "ESCAPED";
    case G_STUCK: return "STUCK";
    case G_NO_FALLBACK: return "NO_FALLBACK";
    default: return "?";
    }
}

int tile_guard_slot(void) {
    return s_slot;
}

int tile_guard_next_slot(void) {
    return guard_boot_slot(&HAL);
}

int tile_guard_is_trial(void) {
    return s_result == G_TRIAL;
}

int tile_guard_escaped(void) {
    return s_result == G_ESCAPED;
}

int tile_guard_stuck(void) {
    return s_result == G_STUCK;
}

int tile_guard_reset_reason(void) {
    return (int)rtc_get_reset_reason(0);
}

/* slot of the running code, -1 = unknown */
static int my_slot(void) {
    size_t phys = spi_flash_cache2phys((const void *)&my_slot);
    if (phys == SPI_FLASH_CACHE2PHYS_FAIL) return -1;
    if (phys >= G_SLOT0 && phys < G_SLOT0 + G_SLOT_SIZE) return 0;
    if (phys >= G_SLOT1 && phys < G_SLOT1 + G_SLOT_SIZE) return 1;
    return -1;
}

static void early(void) {
    const esp_app_desc_t *d = esp_app_get_description();
    memcpy(&s_id, d->app_elf_sha256, 8);
    if (s_id == 0 || s_id == ~0ull) s_id = ID_IF_NO_HASH;   /* reserved ids */
    s_slot = my_slot();
    if (s_slot < 0) {
        esp_rom_printf("GUARD early: unknown running slot, guard inactive\n");
        s_result = G_STUCK;
        return;
    }
    s_result = guard_early(&HAL, s_slot, s_id);
    esp_rom_printf("GUARD early: slot ota_%d id %08x%08x result %s next-boot ota_%d\n", s_slot,
                   (unsigned)(s_id >> 32), (unsigned)s_id, tile_guard_result_name(), guard_boot_slot(&HAL));
}

/* after flash set-up, before everything else */
#define EARLY_INIT_PRIORITY 131
ESP_SYSTEM_INIT_FN(tile_guard_early, CORE, BIT(0), EARLY_INIT_PRIORITY) {
    early();
    return ESP_OK;
}

int tile_guard_keep(void) {                         /* 0 = kept */
    if (s_slot < 0 || (s_result != G_TRIAL && s_result != G_KEPT)) return -2;
    int rc = guard_keep(&HAL, s_slot, s_id);
    if (rc == 0) s_result = G_KEPT;
    return rc;
}

/* 0 = done, restart */
int tile_guard_go_previous(void) {
    if (s_slot < 0) return -2;
    return guard_go_previous(&HAL, s_slot, s_id);
}

void tile_guard_survived(void) {
    if (s_result == G_KEPT) guard_survived(&HAL);
}

int tile_guard_is_kept(void) {
    return s_slot >= 0 && guard_is_kept(&HAL, s_id);
}

int tile_guard_counter_ok(void) {
    return guard_counter_ok(&HAL);
}

int tile_guard_retry(void) {                        /* 1 = no longer stuck */
    if (s_slot < 0) return 0;
    s_result = guard_early(&HAL, s_slot, s_id);
    return s_result != G_STUCK;
}

unsigned long long tile_guard_id(void) {
    return s_id;
}

unsigned tile_guard_slot_base(int slot) {
    return guard_slot_addr(slot);
}

unsigned tile_guard_image_len(int slot) {            /* 0 = no valid image */
    unsigned len = 0;
    return image_verify(slot, &len) ? len : 0;
}

#define MISC1_BASE G_STATE
#define MISC1_SIZE (7 * G_SECTOR)
#define TNVS_BASE (G_STATE + 2 * G_SECTOR)
#define TNVS_SIZE (5 * G_SECTOR)
#define TNVS_LABEL "tnvs"

/* Erase guard records and settings when handing over to another firmware. */
#define APP_DESC_OFFSET 0x20
#define APP_DESC_MAGIC 0xABCD5432u

static int next_is_other_kind(void) {
    int next = guard_boot_slot(&HAL);
    if (next < 0 || next == s_slot || !image_verify(next, NULL)) return 0;
    uint32_t magic = 0;
    if (esp_flash_read(NULL, &magic, guard_slot_addr(next) + APP_DESC_OFFSET, 4) != ESP_OK) return 0;
    return magic != APP_DESC_MAGIC;
}

static void erase_when_replaced_handler(void) {
    if (!next_is_other_kind()) return;
    nvs_flash_deinit_partition(TNVS_LABEL);
    esp_flash_erase_region(NULL, MISC1_BASE, MISC1_SIZE);
}

void tile_guard_erase_when_replaced(void) {
    esp_register_shutdown_handler(erase_when_replaced_handler);
}

/* Bit set = unlocked. IRAM: the flash cache is off here. */
int IRAM_ATTR tile_guard_lockmap(uint32_t *words, int n) {
    esp_flash_t *chip = esp_flash_default_chip;
    if (!chip || !chip->host || !chip->host->driver || !chip->host->driver->common_command) return -1;
    if (chip->os_func && chip->os_func->start && chip->os_func->start(chip->os_func_data, 0) != ESP_OK) return -1;
    esp_err_t e = ESP_OK;
    for (int i = 0; i < n && e == ESP_OK; i++) {
        uint32_t w = 0xFFFFFFFFu;
        spi_flash_trans_t t = { .command = FLASH_CMD_READ_LOCKS, .address_bitlen = 32,
                                .address = (uint32_t)(i * 4) << 8,
                                .miso_len = 4, .miso_data = (uint8_t *) &w };
        e = chip->host->driver->common_command(chip->host, &t);
        words[i] = w;
    }
    if (chip->os_func && chip->os_func->end) chip->os_func->end(chip->os_func_data);
    return e == ESP_OK ? 0 : -1;
}

/* NVS lives in misc1; the table's nvs partition stays untouched. */
static esp_partition_t s_tnvs;

unsigned tile_guard_nvs_base(void) {
    return TNVS_BASE;
}

static const esp_partition_t *tnvs(void) {
    if (!s_tnvs.size) {
        s_tnvs.flash_chip = esp_flash_default_chip;
        s_tnvs.type = ESP_PARTITION_TYPE_DATA;
        s_tnvs.subtype = ESP_PARTITION_SUBTYPE_DATA_NVS;
        s_tnvs.address = TNVS_BASE;
        s_tnvs.erase_size = G_SECTOR;
        strcpy(s_tnvs.label, TNVS_LABEL);
        s_tnvs.size = TNVS_SIZE;
    }
    return &s_tnvs;
}

esp_err_t __wrap_nvs_flash_init(void) {
    return nvs_flash_init_partition_ptr(tnvs());
}

esp_err_t __wrap_nvs_flash_deinit(void) {
    return nvs_flash_deinit_partition(TNVS_LABEL);
}

esp_err_t __wrap_nvs_flash_erase(void) {
    return nvs_flash_erase_partition_ptr(tnvs());
}

esp_err_t __wrap_nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out) {
    return nvs_open_from_partition(TNVS_LABEL, ns, mode, out);
}
