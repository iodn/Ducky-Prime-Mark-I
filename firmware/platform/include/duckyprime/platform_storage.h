/*
 * DuckyPrime — platform storage interface.
 *
 * The AT32UC3B implementation uses the ASF SD/MMC-SPI driver, the ASF FAT
 * service and the ctrl_access LUN abstraction. The payload is read into RAM
 * before USB is started, matching the 2012 firmware's working sequence.
 */
#ifndef DUCKYPRIME_PLATFORM_STORAGE_H
#define DUCKYPRIME_PLATFORM_STORAGE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize the SD/MMC-SPI resources and verify that the card is ready. */
bool platform_storage_init(void);

/* True while the card is mounted and FAT operations are allowed. Cleared on
 * detection of an I/O failure and set again by platform_storage_probe(). */
bool platform_storage_ready(void);

/* One bounded main-context retry after boot without a card or after an I/O
 * failure. Returns true when the card is ready again. Never call from an
 * interrupt. */
bool platform_storage_probe(void);

/* Invalidate the cached readiness and retry the SD presence/init state
 * machine a bounded number of times. Called when the host releases the card
 * after an exported STORAGE/composite mode, and as a last chance before the
 * card is exported again with buffered loot, because the card may have been
 * removed or swapped while the host owned it or before the next export.
 * This does not recover a card removed while cached readiness was still true
 * during a HID phase: an append attempted in that state latches an error. */
void platform_storage_revalidate(void);

/* Compare a file's length and bytes against buf. Used to verify atomic
 * RESTORE_PAYLOAD writes. */
bool platform_storage_verify(const char *name, const uint8_t *buf,
                             uint16_t len);

/* Read an entire file from the SD root into buf. Returns true only when a
 * non-empty file fits and no byte remains after the buffer. Empty, missing,
 * oversized and short-read-with-more-data cases return false. ASF may report a
 * persistent I/O error like EOF; that residual is not distinguishable here.
 * On success out_len receives the byte count. */
bool platform_storage_load(const char *name, uint8_t *buf, uint16_t max_len,
                           uint16_t *out_len);

/* Snapshot one root file in a single navigation and report enough to
 * classify it: whether a regular file exists (out_present), its FAT
 * directory-entry size (out_size), and the whole file when it fits in
 * max_len (out_len/out-size bytes). Returns true only when the file exists,
 * fits and was read completely. out_present and out_size are set even when
 * the return is false (a missing/directory name reports not present); callers
 * use platform_storage_ready() to distinguish an absent file from an I/O
 * failure that latched the card. Used for seed.bin, replacing a separate
 * size query plus load that mounted and scanned the root directory twice. */
bool platform_storage_snapshot(const char *name, uint8_t *buf,
                               uint16_t max_len, uint16_t *out_len,
                               uint32_t *out_size, bool *out_present);

/* Read at most max_len bytes from the start of a file. Unlike
 * platform_storage_load(), a larger file is not an error; the prefix is
 * returned. Used for seed.bin. */
bool platform_storage_read_prefix(const char *name, uint8_t *buf,
                                  uint16_t max_len, uint16_t *out_len);

/* Append bytes to a root file, creating it when absent. Returns true only
 * when every byte was written and the resulting file size is exactly
 * old_size + len, so a silent FAT flush failure is reported as failure. */
bool platform_storage_append(const char *name, const uint8_t *buf,
                             uint16_t len);

/* Create or replace a root file with exactly len bytes. The root files the
 * firmware rewrites (inject.bin, inject.ds1, seed.bin) go through a verified
 * temporary copy, a small journal, a backup rename and a final verify so a
 * power loss during RESTORE does not destroy the previous copy. Other names
 * return false; there is no unsafe fallback. */
bool platform_storage_write(const char *name, const uint8_t *buf,
                            uint16_t len);

/* Reconcile interrupted platform_storage_write() slots after boot. Runs only
 * while the firmware owns the card. Returns false when a slot could not be
 * normalized; leftover data is preserved for the next attempt. */
bool platform_storage_recover(void);

/* Ensure the FAT volume label is `label` (the MK2 exposes DUCKY). Call only
 * while the firmware owns the card, never while it is exported over MSC.
 * A card with a different label is rewritten once; read-only cards keep their
 * label and return false. */
bool platform_storage_label_ensure(const char *label);

/* D62: when the card has no seed.bin, write the generated session seed as one
 * 32-bit little-endian value. Best effort; refused when seed_present or while
 * the card is exported. */
bool platform_storage_seed_ensure(uint32_t seed, bool seed_present,
                                  bool exported);

/* Remove the temp/backup/journal artifacts of a root file's atomic-write
 * slot without touching the target. HIDE_PAYLOAD calls this before deleting
 * a target so the next boot recovery cannot replay a stale RESTORE. Missing
 * artifacts are success; false means an artifact remains (or the card is not
 * writable), so HIDE must not claim the payload is hidden. */
bool platform_storage_cancel(const char *name);

/* Delete a root file. Returns false when it does not exist or cannot be
 * removed. */
bool platform_storage_remove(const char *name);

/* File size in bytes. */
bool platform_storage_size(const char *name, uint32_t *size);

bool platform_storage_exists(const char *name);

/* Forward-only byte stream over a root file, used for legacy payloads larger
 * than the resident buffer. The file stays open until close; do not use while
 * the card is exported over MSC. */
bool platform_storage_stream_open(const char *name);
bool platform_storage_stream_read_byte(uint8_t *out);
void platform_storage_stream_close(void);

/* Random-access read for a root file too large to hold in RAM. Re-selects and
 * reopens the file for every call, reads the FAT directory-entry size and
 * requires it to still equal expected_size, seeks with file_seek(FSSEEK_SET)
 * and reads exactly len bytes. Returns false on a size change, seek failure,
 * short read or I/O error; the caller must then stop using the file. Only use
 * while the firmware owns the card (OFF/HID), never while it is exported. */
bool platform_storage_range_read(const char *name, uint32_t expected_size,
                                 uint32_t offset, uint8_t *buf, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_PLATFORM_STORAGE_H */
