#include "duckyprime/platform_storage.h"

#include <stddef.h>
#include <string.h>

#include "duckyprime/platform_board.h"
#include "duckyprime/storage_atomic.h"
#include "duckyprime/storage_policy.h"

#include "board.h"
#include "compiler.h"
#include "conf_access.h"
#include "conf_sd_mmc_spi.h"
#include "ctrl_access.h"
#include "fat.h"
#include "file.h"
#include "fs_com.h"
#include "gpio.h"
#include "navigation.h"
#include "sd_mmc_spi.h"
#include "spi.h"
#if defined(DP_TIMEBASE_48MHZ) || defined(DP_TIMEBASE_48P1)
#include "sysclk.h"
#endif

static bool s_storage_ready;

/* Shared sector window for the legacy stream reader and for verifying an
 * atomic write. Aligned so file_read_buf() can use the direct DMA path. */
static uint8_t s_stream_buf[512] __attribute__((aligned(4)));
static uint16_t s_stream_len;
static uint16_t s_stream_pos;
static uint32_t s_stream_remaining;
static bool s_stream_open;

static void storage_failed(void);

/* Failures that mean the card/FAT is unusable, as opposed to a missing file
 * or a read-only attribute. */
static bool storage_io_error(void)
{
    return fs_g_status == FS_ERR_HW ||
           fs_g_status == FS_ERR_HW_NO_PRESENT ||
           fs_g_status == FS_ERR_FS ||
           fs_g_status == FS_ERR_NO_MOUNT ||
           fs_g_status == FS_ERR_BAD_SIZE_FAT;
}

/* Latch a lost card so later operations fail fast instead of spinning on
 * every SPI access. The main loop reprobes once per second. */
static void storage_failed(void)
{
    if (!storage_io_error()) {
        return;
    }
    if (s_stream_open) {
        file_close();
        s_stream_open = false;
    }
    nav_reset();
    s_storage_ready = false;
}

bool platform_storage_ready(void)
{
    return s_storage_ready;
}

bool platform_storage_probe(void)
{
    Ctrl_status status;

    if (s_storage_ready) {
        return true;
    }
    /* One bounded attempt per call; the main loop paces the retries. */
    status = mem_test_unit_ready(LUN_ID_SD_MMC_SPI_MEM);
    if (status != CTRL_GOOD) {
        return false;
    }
    nav_reset();
    fat_cache_reset();
    s_storage_ready = true;
    return true;
}

void platform_storage_revalidate(void)
{
    uint8_t tries;

    /* The host owned the card while it was exported; it may have been
     * removed or replaced. Do not trust the cached ready state. The ASF
     * presence state machine can need several calls to walk REMOVING ->
     * REMOVED -> INSERTED -> BUSY -> GOOD after a physical swap, so a single
     * probe is not a reinitialization. */
    if (s_stream_open) {
        file_close();
        s_stream_open = false;
    }
    nav_reset();
    fat_cache_reset();
    s_storage_ready = false;
    for (tries = 0u; tries < 5u; tries++) {
        if (platform_storage_probe()) {
            return;
        }
        platform_delay_ms(10u);
    }
}

/* Mirrors the 2012 Ducky_HID SD resource initialization on the same board:
 * EVK1101-compatible SPI pins, 12 MHz SPI clock, SD/MMC-SPI driver. */
static void platform_sd_resources_init(uint32_t pba_hz)
{
    static const gpio_map_t sd_spi_gpio_map = {
        { SD_MMC_SPI_SCK_PIN,  SD_MMC_SPI_SCK_FUNCTION  },
        { SD_MMC_SPI_MISO_PIN, SD_MMC_SPI_MISO_FUNCTION },
        { SD_MMC_SPI_MOSI_PIN, SD_MMC_SPI_MOSI_FUNCTION },
        { SD_MMC_SPI_NPCS_PIN, SD_MMC_SPI_NPCS_FUNCTION }
    };
    spi_options_t spi_options = {
        .reg         = SD_MMC_SPI_NPCS,
        .baudrate    = SD_MMC_SPI_MASTER_SPEED,
        .bits        = SD_MMC_SPI_BITS,
        .spck_delay  = 0,
        .trans_delay = 0,
        .stay_act    = 1,
        .spi_mode    = 0,
        .modfdis     = 1
    };

    gpio_enable_module(sd_spi_gpio_map,
                       sizeof(sd_spi_gpio_map) / sizeof(sd_spi_gpio_map[0]));
    /* No external pull-up on the v1 card socket: a floating MISO can read
     * 0x01 (a phantom card) and drive the ASF presence/init poll. Hold it
     * high so an empty socket answers 0xFF and fails fast. */
    gpio_enable_pin_pull_up(SD_MMC_SPI_MISO_PIN);
    spi_initMaster(SD_MMC_SPI, &spi_options);
    spi_selectionMode(SD_MMC_SPI, 0, 0, 0);
    spi_enable(SD_MMC_SPI);
    /* sysclk reports a uint32_t; the pinned SD driver takes unsigned int
     * (same 32-bit width on AVR32). Make the intended conversion explicit. */
    sd_mmc_spi_init(spi_options, (unsigned int)pba_hz);
}

bool platform_storage_init(void)
{
    Ctrl_status status = CTRL_BUSY;
    uint8_t tries;

#if defined(DP_TIMEBASE_48MHZ) || defined(DP_TIMEBASE_48P1)
    /* The optional timebase raises PBA to 48 MHz; use the real bus clock so
     * the SD-SPI divider is computed against the clock driving the block. */
    platform_sd_resources_init(sysclk_get_pba_hz());
#else
    platform_sd_resources_init(FOSC0);
#endif

    /* The first probe can return CTRL_BUSY while the card initializes, but a
     * missing/mis-seated card must not delay USB enumeration: bound the
     * retries to three probe attempts. */
    for (tries = 0u; tries < 3u; tries++) {
        status = mem_test_unit_ready(LUN_ID_SD_MMC_SPI_MEM);
        if (status == CTRL_GOOD || status == CTRL_NO_PRESENT) {
            break;
        }
        platform_delay_ms(10u);
    }
    if (status != CTRL_GOOD) {
        s_storage_ready = false;
        return false;
    }

    nav_reset();
    s_storage_ready = true;
    return true;
}

bool platform_storage_load(const char *name, uint8_t *buf, uint16_t max_len,
                           uint16_t *out_len)
{
    uint32_t size;
    uint16_t count;

    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (!s_storage_ready || name == NULL || buf == NULL || max_len == 0u) {
        return false;
    }

    nav_reset();
    if (!nav_setcwd((FS_STRING)name, false, false) || nav_file_isdir()) {
        storage_failed();
        return false;
    }
    if (!file_open(FOPEN_MODE_R)) {
        storage_failed();
        return false;
    }

    /* Read exactly the directory-entry size. A short read is an I/O failure,
     * not EOF, and must not yield a truncated payload. */
    size = nav_file_lgt();
    if (size == 0u || size > max_len) {
        file_close();
        return false;
    }
    file_bof();
    count = file_read_buf((uint8_t _MEM_TYPE_SLOW_ *)buf, (uint16_t)size);
    file_close();
    if (count != (uint16_t)size) {
        storage_failed();
        return false;
    }

    if (out_len != NULL) {
        *out_len = count;
    }
    return count > 0u;
}

bool platform_storage_snapshot(const char *name, uint8_t *buf,
                               uint16_t max_len, uint16_t *out_len,
                               uint32_t *out_size, bool *out_present)
{
    uint32_t size;
    uint16_t count;

    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (out_size != NULL) {
        *out_size = 0u;
    }
    if (out_present != NULL) {
        *out_present = false;
    }
    if (!s_storage_ready || name == NULL || buf == NULL || max_len == 0u) {
        return false;
    }

    /* One mount and directory lookup. The file is opened only when its
     * directory-entry size fits the caller's buffer, so an oversized file
     * costs no data transfer. */
    nav_reset();
    if (!nav_setcwd((FS_STRING)name, false, false) || nav_file_isdir()) {
        storage_failed();
        return false;
    }
    size = nav_file_lgt();
    if (out_size != NULL) {
        *out_size = size;
    }
    if (out_present != NULL) {
        *out_present = true;
    }
    if (size == 0u || size > max_len) {
        return false;
    }
    if (!file_open(FOPEN_MODE_R)) {
        storage_failed();
        return false;
    }
    file_bof();
    count = file_read_buf((uint8_t _MEM_TYPE_SLOW_ *)buf, (uint16_t)size);
    file_close();
    if (count != (uint16_t)size) {
        storage_failed();
        return false;
    }
    if (out_len != NULL) {
        *out_len = count;
    }
    return true;
}

/* Select a root file, optionally creating it. Resetting the navigator and
 * the FAT sector cache before every operation makes host MSC writes visible
 * to the firmware and keeps the two storage users from sharing stale state. */
static bool storage_select(const char *name, bool create)
{
    bool found;

    if (!s_storage_ready || name == NULL) {
        return false;
    }
    nav_reset();
    fat_cache_reset();
    found = nav_setcwd((FS_STRING)name, false, create);
    if (!found) {
        storage_failed();
    }
    return found;
}

bool platform_storage_read_prefix(const char *name, uint8_t *buf,
                                  uint16_t max_len, uint16_t *out_len)
{
    uint32_t size;
    uint16_t want;
    uint16_t count;

    if (out_len != NULL) {
        *out_len = 0u;
    }
    if (buf == NULL || max_len == 0u || !storage_select(name, false) ||
        nav_file_isdir() || !file_open(FOPEN_MODE_R)) {
        storage_failed();
        return false;
    }
    size = nav_file_lgt();
    if (size == 0u) {
        file_close();
        return false;
    }
    want = size > max_len ? max_len : (uint16_t)size;
    file_bof();
    count = file_read_buf((uint8_t _MEM_TYPE_SLOW_ *)buf, want);
    file_close();
    if (count != want) {
        storage_failed();
        return false;
    }
    if (out_len != NULL) {
        *out_len = count;
    }
    return true;
}

bool platform_storage_append(const char *name, const uint8_t *buf,
                             uint16_t len)
{
    uint32_t before;
    uint32_t after;
    uint16_t written;

    if (len == 0u) {
        return true;
    }
    if (buf == NULL || !storage_select(name, true) || nav_file_isdir() ||
        nav_file_isreadonly()) {
        return false;
    }
    before = nav_file_lgt();
    if (!file_open(FOPEN_MODE_APPEND)) {
        storage_failed();
        return false;
    }
    written = file_write_buf((uint8_t _MEM_TYPE_SLOW_ *)buf, len);
    file_close();
    if (written != len) {
        storage_failed();
        return false;
    }
    /* file_close() swallows flush errors; re-read the directory entry so a
     * failed write is reported instead of silently claimed. */
    if (!platform_storage_size(name, &after)) {
        storage_failed();
        return false;
    }
    if (after != before + (uint32_t)len) {
        storage_failed();
        return false;
    }
    return true;
}

/* Power-loss-safe replace slots. The target names must match APP_PAYLOAD_GENERIC,
 * APP_PAYLOAD_LEGACY and APP_SEED_NAME in firmware/app/app.c. The names are
 * the only root files the firmware rewrites atomically; a name outside this
 * table is rejected rather than falling back to the old delete-then-rename
 * sequence. */
#define DP_SEED_PATH "A:\\seed.bin"

static const dp_storage_slot_t s_atomic_slots[] = {
    { "A:\\inject.bin", "A:\\INJ.TMP",  "A:\\INJ.BAK",  "A:\\INJ.JNL",  2u },
    { "A:\\inject.ds1", "A:\\DS1.TMP",  "A:\\DS1.BAK",  "A:\\DS1.JNL",  2u },
    { DP_SEED_PATH,     "A:\\SEED.TMP", "A:\\SEED.BAK", "A:\\SEED.JNL", 0u },
};

/* nav_file_create()/nav_file_rename() take a name in the current directory,
 * not a drive path. */
static const char *storage_basename(const char *name)
{
    const char *base = name;

    while (*name != '\0') {
        if (*name == '\\' || *name == '/' || *name == ':') {
            base = name + 1;
        }
        name++;
    }
    return base;
}

static char storage_upper_char(char c)
{
    if (c >= 'a' && c <= 'z') {
        return (char)(c - ('a' - 'A'));
    }
    return c;
}

static bool storage_name_equal(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (storage_upper_char(*a) != storage_upper_char(*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static const dp_storage_slot_t *storage_slot_find(const char *name)
{
    size_t i;

    if (name == NULL) {
        return NULL;
    }
    for (i = 0u; i < sizeof(s_atomic_slots) / sizeof(s_atomic_slots[0]);
         i++) {
        if (storage_name_equal(s_atomic_slots[i].target, name)) {
            return &s_atomic_slots[i];
        }
    }
    return NULL;
}

/* dp_storage_io_t adapters. Every operation re-resets the navigator and FAT
 * cache so a host MSC write or a previous failure cannot leave the firmware
 * selecting a stale directory sector. */

static dp_storage_kind_t storage_query(void *ctx, const char *name,
                                       uint32_t *size)
{
    (void)ctx;
    if (size != NULL) {
        *size = 0u;
    }
    if (!s_storage_ready || name == NULL) {
        return DP_STORAGE_ERROR;
    }
    nav_reset();
    fat_cache_reset();
    if (!nav_setcwd((FS_STRING)name, false, false)) {
        if (storage_io_error()) {
            storage_failed();
            return DP_STORAGE_ERROR;
        }
        return DP_STORAGE_MISSING;
    }
    if (nav_file_isdir()) {
        return DP_STORAGE_DIRECTORY;
    }
    if (size != NULL) {
        *size = nav_file_lgt();
    }
    return DP_STORAGE_REGULAR;
}

static bool storage_read_raw(void *ctx, const char *name, uint8_t *buf,
                             uint16_t len)
{
    uint16_t got;

    (void)ctx;
    if (!s_storage_ready || name == NULL || buf == NULL ||
        !storage_select(name, false) || nav_file_isdir() ||
        nav_file_lgt() != (uint32_t)len || !file_open(FOPEN_MODE_R)) {
        return false;
    }
    file_bof();
    got = len == 0u
              ? 0u
              : file_read_buf((uint8_t _MEM_TYPE_SLOW_ *)buf, len);
    file_close();
    if (got != len) {
        storage_failed();
        return false;
    }
    return true;
}

static bool storage_verify_raw(void *ctx, const char *name, uint16_t len,
                               uint32_t checksum)
{
    uint32_t state = DP_STORAGE_CHECKSUM_INIT;
    uint16_t done = 0u;

    (void)ctx;
    if (!s_storage_ready || name == NULL || s_stream_open ||
        !storage_select(name, false) || nav_file_isdir() ||
        nav_file_lgt() != (uint32_t)len || !file_open(FOPEN_MODE_R)) {
        return false;
    }
    if (len == 0u) {
        file_close();
        return checksum == DP_STORAGE_CHECKSUM_INIT;
    }
    file_bof();
    while (done < len) {
        uint16_t want = (uint16_t)(len - done);
        uint16_t got;

        if (want > (uint16_t)sizeof(s_stream_buf)) {
            want = (uint16_t)sizeof(s_stream_buf);
        }
        got = file_read_buf((uint8_t _MEM_TYPE_SLOW_ *)s_stream_buf, want);
        if (got != want) {
            file_close();
            storage_failed();
            return false;
        }
        state = dp_storage_checksum_update(state, s_stream_buf, want);
        done = (uint16_t)(done + want);
    }
    file_close();
    return state == checksum;
}

static bool storage_write_raw(void *ctx, const char *name,
                              const uint8_t *buf, uint16_t len)
{
    uint32_t after;
    uint16_t written;

    (void)ctx;
    if (!s_storage_ready || name == NULL || (buf == NULL && len != 0u)) {
        return false;
    }

    /* The slot controller has already removed the name; replace defensively
     * when an entry survived a failed cleanup. */
    nav_reset();
    fat_cache_reset();
    if (nav_setcwd((FS_STRING)name, false, false)) {
        if (nav_file_isdir() || nav_file_isreadonly() ||
            !nav_file_del(false)) {
            storage_failed();
            return false;
        }
    } else if (storage_io_error()) {
        storage_failed();
        return false;
    }
    if (!s_storage_ready) {
        return false;
    }

    nav_reset();
    fat_cache_reset();
    if (!nav_setcwd((FS_STRING)name, false, true)) {
        storage_failed();
        return false;
    }
    if (nav_file_isdir() || nav_file_isreadonly() ||
        !file_open(FOPEN_MODE_W)) {
        (void)platform_storage_remove(name);
        storage_failed();
        return false;
    }
    written = len == 0u
                  ? 0u
                  : file_write_buf((uint8_t _MEM_TYPE_SLOW_ *)buf, len);
    file_close();
    if (written != len ||
        !platform_storage_size(name, &after) ||
        after != (uint32_t)len) {
        (void)platform_storage_remove(name);
        storage_failed();
        return false;
    }
    return true;
}

static bool storage_rename_raw(void *ctx, const char *from, const char *to)
{
    (void)ctx;
    if (!s_storage_ready || from == NULL || to == NULL ||
        !storage_select(from, false) || nav_file_isdir() ||
        nav_file_isreadonly()) {
        return false;
    }
    if (!nav_file_rename((FS_STRING)storage_basename(to))) {
        storage_failed();
        return false;
    }
    return true;
}

static bool storage_remove_raw(void *ctx, const char *name)
{
    (void)ctx;
    return platform_storage_remove(name);
}

/* Entry-only unlink: after an interrupted ASF rename two names may reference
 * the same chain, so recovery must not release clusters here. */
static bool storage_unlink_raw(void *ctx, const char *name)
{
    (void)ctx;
    if (!s_storage_ready || name == NULL ||
        !storage_select(name, false) || nav_file_isdir() ||
        nav_file_isreadonly()) {
        return false;
    }
    if (!fat_delete_file(false)) {
        storage_failed();
        return false;
    }
    if (!fat_cache_flush()) {
        storage_failed();
        return false;
    }
    return true;
}

static void storage_atomic_init(dp_storage_t *storage)
{
    storage->io.query = storage_query;
    storage->io.write_file = storage_write_raw;
    storage->io.read_file = storage_read_raw;
    storage->io.verify_file = storage_verify_raw;
    storage->io.rename_file = storage_rename_raw;
    storage->io.remove_file = storage_remove_raw;
    storage->io.unlink_file = storage_unlink_raw;
    storage->ctx = NULL;
}

bool platform_storage_write(const char *name, const uint8_t *buf,
                            uint16_t len)
{
    const dp_storage_slot_t *slot = storage_slot_find(name);
    dp_storage_t storage;

    if (slot == NULL || !s_storage_ready || (buf == NULL && len != 0u)) {
        return false;
    }
    storage_atomic_init(&storage);
    return dp_storage_write(&storage, slot, buf, len);
}

bool platform_storage_recover(void)
{
    dp_storage_t storage;
    bool ok = true;
    size_t i;

    if (!s_storage_ready || s_stream_open) {
        return false;
    }
    storage_atomic_init(&storage);
    for (i = 0u; i < sizeof(s_atomic_slots) / sizeof(s_atomic_slots[0]);
         i++) {
        if (!dp_storage_recover_slot(&storage, &s_atomic_slots[i])) {
            ok = false;
        }
        if (!s_storage_ready) {
            return false;
        }
    }
    return ok;
}

/* nav_reset() leaves no drive selected (fs_g_nav.u8_lun = 0xFF) and
 * nav_partition_label() does not select one: it silently reports success when
 * nav_dir_root() fails. Mount drive A and leave the root selected first. */
static bool storage_mount_root(void)
{
    /* Identical to selecting drive A's root (reset, cache reset, mount, and
     * the same failure latch); reuse the one selection primitive. */
    return storage_select("A:\\", false);
}

/* The MK2 presents its card as DUCKY in arming mode. Write the label only
 * while the firmware owns the card (boot, before USB) and only when the
 * current label differs, so a normal boot does not rewrite the volume. */
bool platform_storage_label_ensure(const char *label)
{
    char current[12];
    const char *p;

    if (!s_storage_ready || label == NULL || label[0] == '\0' ||
        strlen(label) > 11u || s_stream_open) {
        return false;
    }
    /* fat_entry_label() stops at 0x20 (space padding); a space inside the
     * wanted label would write a truncated, unverifiable volume name. */
    for (p = label; *p != '\0'; p++) {
        if (*p == ' ') {
            return false;
        }
    }
    current[0] = '\0';
    if (!storage_mount_root()) {
        return false;
    }
    if (!nav_partition_label(FS_LABEL_READ, current)) {
        storage_failed();
        return false;
    }
    if (dp_volume_label_matches(current, label)) {
        return true;
    }
    if (!storage_mount_root()) {
        return false;
    }
    if (!nav_partition_label(FS_LABEL_WRITE, (FS_STRING)label)) {
        storage_failed();
        return false;
    }
    current[0] = '\0';
    if (!storage_mount_root()) {
        return false;
    }
    if (!nav_partition_label(FS_LABEL_READ, current)) {
        storage_failed();
        return false;
    }
    return dp_volume_label_matches(current, label);
}

/* D62: create seed.bin when the card has none and the firmware owns the FAT.
 * Best effort; a read-only or failing card still uses the in-RAM session seed
 * and the payload continues. */
bool platform_storage_seed_ensure(uint32_t seed, bool seed_present,
                                  bool exported)
{
    uint8_t bytes[DP_SEEDFILE_LEN];

    if (!dp_seedfile_should_store(seed_present, s_storage_ready, exported)) {
        return false;
    }
    dp_seedfile_encode(seed, bytes);
    return platform_storage_write(DP_SEED_PATH, bytes, DP_SEEDFILE_LEN);
}

/* Remove the artifacts of a slot without touching its target, so HIDE cannot
 * be undone by the next boot recovery. */
bool platform_storage_cancel(const char *name)
{
    const dp_storage_slot_t *slot = storage_slot_find(name);
    dp_storage_t storage;

    if (slot == NULL || !s_storage_ready || s_stream_open) {
        return false;
    }
    storage_atomic_init(&storage);
    return dp_storage_cancel_slot(&storage, slot);
}

bool platform_storage_verify(const char *name, const uint8_t *buf,
                             uint16_t len)
{
    uint16_t done = 0u;

    if (!s_storage_ready || name == NULL || buf == NULL || s_stream_open ||
        !storage_select(name, false) || nav_file_isdir() ||
        nav_file_lgt() != (uint32_t)len || !file_open(FOPEN_MODE_R)) {
        return false;
    }
    if (len == 0u) {
        file_close();
        return true;
    }
    file_bof();
    while (done < len) {
        uint16_t want = (uint16_t)(len - done);
        uint16_t got;

        if (want > (uint16_t)sizeof(s_stream_buf)) {
            want = (uint16_t)sizeof(s_stream_buf);
        }
        got = file_read_buf((uint8_t _MEM_TYPE_SLOW_ *)s_stream_buf, want);
        if (got != want ||
            memcmp(s_stream_buf, &buf[done], (size_t)want) != 0) {
            file_close();
            storage_failed();
            return false;
        }
        done = (uint16_t)(done + want);
    }
    file_close();
    return true;
}

bool platform_storage_remove(const char *name)
{
    if (!storage_select(name, false) || nav_file_isdir() ||
        nav_file_isreadonly()) {
        return false;
    }
    if (!nav_file_del(false)) {
        storage_failed();
        return false;
    }
    return true;
}

bool platform_storage_size(const char *name, uint32_t *size)
{
    if (size == NULL || !storage_select(name, false) || nav_file_isdir()) {
        return false;
    }
    *size = nav_file_lgt();
    return true;
}

bool platform_storage_exists(const char *name)
{
    return storage_select(name, false);
}

/* The 2012 firmware reads the payload from the card as it injects. This
 * windowed reader keeps that property for legacy payloads that do not fit in
 * RAM. The buffer is sector-aligned so file_read_buf uses the direct path. */

bool platform_storage_stream_open(const char *name)
{
    if (!storage_select(name, false) || nav_file_isdir() ||
        !file_open(FOPEN_MODE_R)) {
        storage_failed();
        return false;
    }
    s_stream_len = 0u;
    s_stream_pos = 0u;
    s_stream_remaining = nav_file_lgt();
    s_stream_open = true;
    return true;
}

bool platform_storage_stream_read_byte(uint8_t *out)
{
    if (!s_stream_open || out == NULL) {
        return false;
    }
    if (s_stream_pos >= s_stream_len) {
        uint16_t want;

        if (s_stream_remaining == 0u) {
            return false;               /* clean EOF */
        }
        want = s_stream_remaining > sizeof(s_stream_buf)
                   ? (uint16_t)sizeof(s_stream_buf)
                   : (uint16_t)s_stream_remaining;
        s_stream_len = file_read_buf((uint8_t _MEM_TYPE_SLOW_ *)s_stream_buf,
                                     want);
        s_stream_pos = 0u;
        if (s_stream_len != want) {
            /* A short read before EOF means the card failed, not that the
             * payload ended: abort so a truncated payload is not executed. */
            storage_failed();
            platform_storage_stream_close();
            return false;
        }
        s_stream_remaining -= s_stream_len;
    }
    *out = s_stream_buf[s_stream_pos];
    s_stream_pos++;
    return true;
}

void platform_storage_stream_close(void)
{
    if (s_stream_open) {
        file_close();
        s_stream_open = false;
    }
    s_stream_len = 0u;
    s_stream_pos = 0u;
    s_stream_remaining = 0u;
}

bool platform_storage_range_read(const char *name, uint32_t expected_size,
                                 uint32_t offset, uint8_t *buf, uint16_t len)
{
    uint32_t size;
    uint16_t got;

    if (!s_storage_ready || name == NULL || (buf == NULL && len != 0u)) {
        return false;
    }
    if ((uint32_t)offset + (uint32_t)len > expected_size) {
        return false;
    }
    if (len == 0u) {
        return true;
    }

    /* Re-select and reopen for every refill: a host-side write or a card swap
     * must not leave a stale directory entry or cluster chain selected. */
    nav_reset();
    fat_cache_reset();
    if (!nav_setcwd((FS_STRING)name, false, false) || nav_file_isdir()) {
        storage_failed();
        return false;
    }
    size = nav_file_lgt();
    if (size != expected_size) {
        /* The file changed between refills. Stop; this is not a card I/O
         * failure, so do not latch the storage layer. */
        return false;
    }
    if (!file_open(FOPEN_MODE_R)) {
        storage_failed();
        return false;
    }
    if (!file_seek(offset, FS_SEEK_SET)) {
        file_close();
        storage_failed();
        return false;
    }
    got = file_read_buf((uint8_t _MEM_TYPE_SLOW_ *)buf, len);
    file_close();
    if (got != len) {
        /* A short read means the card failed or the chain ended early; never
         * let the caller continue with a partial buffer. */
        storage_failed();
        return false;
    }
    return true;
}
