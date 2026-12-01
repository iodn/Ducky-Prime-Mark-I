/*
 * DuckyPrime — replace/recovery primitives for root files rewritten by the
 * firmware. The implementation is platform neutral; the ASF adapter lives in
 * platform/avr32-asf/platform_storage.c and the host tests use an in-memory
 * FAT model.
 *
 * ASF FAT cannot rename over an existing name and nav_file_rename() itself
 * creates the destination before deleting the source. This interface exposes
 * both an entry-only unlink (no cluster release) and a normal delete so the
 * recovery path can avoid freeing a chain that an interrupted rename may
 * still share with the surviving file.
 */
#ifndef DUCKYPRIME_STORAGE_ATOMIC_H
#define DUCKYPRIME_STORAGE_ATOMIC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DP_STORAGE_JOURNAL_SIZE 12u
#define DP_STORAGE_CHECKSUM_INIT 2166136261u

typedef enum {
    DP_STORAGE_MISSING = 0,
    DP_STORAGE_REGULAR,
    DP_STORAGE_DIRECTORY,
    DP_STORAGE_ERROR
} dp_storage_kind_t;

typedef struct {
    /* Query a root file without modifying it. DP_STORAGE_ERROR latches the
     * backend as unusable; a missing file is DP_STORAGE_MISSING. */
    dp_storage_kind_t (*query)(void *ctx, const char *name, uint32_t *size);
    /* Create or replace a root file with exactly len bytes and verify the
     * resulting size. */
    bool (*write_file)(void *ctx, const char *name, const uint8_t *buf,
                       uint16_t len);
    /* Read exactly len bytes from offset zero. */
    bool (*read_file)(void *ctx, const char *name, uint8_t *buf,
                      uint16_t len);
    /* True when the file is exactly len bytes and checksums to checksum. */
    bool (*verify_file)(void *ctx, const char *name, uint16_t len,
                        uint32_t checksum);
    /* Rename inside the root; the destination must not exist. Shaped like
     * nav_file_rename(): an interruption may leave either or both names. */
    bool (*rename_file)(void *ctx, const char *from, const char *to);
    /* Delete a file and release its FAT chain (normal success cleanup). */
    bool (*remove_file)(void *ctx, const char *name);
    /* Delete only the directory entry, leaving the FAT chain allocated. */
    bool (*unlink_file)(void *ctx, const char *name);
} dp_storage_io_t;

typedef struct {
    const char *target;   /* logical file, e.g. "A:\\inject.bin" */
    const char *temp;     /* temporary new copy */
    const char *backup;   /* previous target during the replace */
    const char *journal;  /* completion marker written after temp verify */
    /* Minimum valid target length. ASF's nav_file_rename() creates the
     * destination with size zero before copying the file information, so a
     * file shorter than this is an interrupted-rename artifact, not a valid
     * old copy. Payload slots use 2 (the loader's minimum); the seed slot
     * uses 0 because an empty seed file is legal. */
    uint16_t min_len;
} dp_storage_slot_t;

typedef struct {
    dp_storage_io_t io;
    void *ctx;
} dp_storage_t;

uint32_t dp_storage_checksum_update(uint32_t state, const uint8_t *data,
                                    uint16_t length);

/* Reconcile one slot after a failure or power loss. Returns true when the
 * slot was left in a consistent state (a target is present, or the slot was
 * empty and clean). */
bool dp_storage_recover_slot(dp_storage_t *storage,
                             const dp_storage_slot_t *slot);

/* Remove the interruptible-write artifacts (temp, backup, journal) of one
 * slot without touching the target, using entry-only unlink for temp/backup
 * and cluster release only for the independent journal. HIDE_PAYLOAD uses
 * this before deleting a target so a later boot recovery cannot replay a
 * stale RESTORE. Returns false if any artifact could not be removed (or is
 * an unexpected directory); missing artifacts are success. */
bool dp_storage_cancel_slot(dp_storage_t *storage,
                            const dp_storage_slot_t *slot);

/* Replace slot->target with buf/len through temp + journal + backup + rename.
 * Returns true only when the target verifies against the new bytes. len must
 * be at least slot->min_len. On a runtime failure the previous target is kept
 * when it existed; an unverified failure leaves the journal and copies for
 * the next recovery rather than discarding a good backup. */
bool dp_storage_write(dp_storage_t *storage,
                      const dp_storage_slot_t *slot,
                      const uint8_t *buf, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_STORAGE_ATOMIC_H */
