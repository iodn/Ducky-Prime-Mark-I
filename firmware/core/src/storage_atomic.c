/*
 * DuckyPrime — power-loss-safe replace for the small set of root files the
 * firmware rewrites (inject.bin, inject.ds1 and seed.bin).
 *
 * The ASF FAT layer has no atomic replace or overwrite-rename: nav_file_rename()
 * creates the new directory entry, copies the file information, and only then
 * deletes the old entry. A plain delete-then-rename (the previous behaviour)
 * therefore has a window in which the only copy is an unlisted DPREST.TMP.
 *
 * This module keeps a verified temporary copy, records completion in a tiny
 * journal file, moves any previous target to a backup name, renames the
 * temporary file into place, and verifies the result. A later boot can
 * reconcile every interrupted state from the journal, the temporary file and
 * the backup. Cleanup of recovery leftovers uses the entry-only unlink
 * callback: after an interrupted ASF rename two names can still reference one
 * FAT chain, and deleting either with cluster release could free the surviving
 * file's data. Recovery therefore leaves such chains allocated (fsck-reclaimable)
 * rather than risk corruption.
 */
#include "duckyprime/storage_atomic.h"

#include <stddef.h>
#include <string.h>

#define DP_JOURNAL_MAGIC_0 'D'
#define DP_JOURNAL_MAGIC_1 'P'
#define DP_JOURNAL_MAGIC_2 'J'
#define DP_JOURNAL_MAGIC_3 '1'

#define DP_JOURNAL_OFF_LEN 4u
#define DP_JOURNAL_OFF_FLAGS 6u
#define DP_JOURNAL_OFF_CRC 8u

#define DP_JOURNAL_FLAG_TARGET_EXISTED 0x0001u
#define DP_JOURNAL_KNOWN_FLAGS 0x0001u

static uint32_t storage_checksum(const uint8_t *data, uint16_t length)
{
    return dp_storage_checksum_update(DP_STORAGE_CHECKSUM_INIT, data, length);
}

static void journal_encode(uint8_t out[DP_STORAGE_JOURNAL_SIZE], uint16_t len,
                           uint16_t flags, uint32_t checksum)
{
    out[0] = (uint8_t)DP_JOURNAL_MAGIC_0;
    out[1] = (uint8_t)DP_JOURNAL_MAGIC_1;
    out[2] = (uint8_t)DP_JOURNAL_MAGIC_2;
    out[3] = (uint8_t)DP_JOURNAL_MAGIC_3;
    out[DP_JOURNAL_OFF_LEN] = (uint8_t)(len & 0xFFu);
    out[DP_JOURNAL_OFF_LEN + 1u] = (uint8_t)((len >> 8) & 0xFFu);
    out[DP_JOURNAL_OFF_FLAGS] = (uint8_t)(flags & 0xFFu);
    out[DP_JOURNAL_OFF_FLAGS + 1u] = (uint8_t)((flags >> 8) & 0xFFu);
    out[DP_JOURNAL_OFF_CRC] = (uint8_t)(checksum & 0xFFu);
    out[DP_JOURNAL_OFF_CRC + 1u] = (uint8_t)((checksum >> 8) & 0xFFu);
    out[DP_JOURNAL_OFF_CRC + 2u] = (uint8_t)((checksum >> 16) & 0xFFu);
    out[DP_JOURNAL_OFF_CRC + 3u] = (uint8_t)((checksum >> 24) & 0xFFu);
}

static bool journal_parse(const uint8_t raw[DP_STORAGE_JOURNAL_SIZE],
                          uint16_t *len, uint16_t *flags, uint32_t *checksum)
{
    if (raw[0] != (uint8_t)DP_JOURNAL_MAGIC_0 ||
        raw[1] != (uint8_t)DP_JOURNAL_MAGIC_1 ||
        raw[2] != (uint8_t)DP_JOURNAL_MAGIC_2 ||
        raw[3] != (uint8_t)DP_JOURNAL_MAGIC_3) {
        return false;
    }
    *len = (uint16_t)((uint16_t)raw[DP_JOURNAL_OFF_LEN] |
                      ((uint16_t)raw[DP_JOURNAL_OFF_LEN + 1u] << 8));
    *flags = (uint16_t)((uint16_t)raw[DP_JOURNAL_OFF_FLAGS] |
                        ((uint16_t)raw[DP_JOURNAL_OFF_FLAGS + 1u] << 8));
    *checksum = (uint32_t)raw[DP_JOURNAL_OFF_CRC] |
                ((uint32_t)raw[DP_JOURNAL_OFF_CRC + 1u] << 8) |
                ((uint32_t)raw[DP_JOURNAL_OFF_CRC + 2u] << 16) |
                ((uint32_t)raw[DP_JOURNAL_OFF_CRC + 3u] << 24);
    if ((*flags & (uint16_t)~DP_JOURNAL_KNOWN_FLAGS) != 0u) {
        return false;
    }
    return true;
}

uint32_t dp_storage_checksum_update(uint32_t state, const uint8_t *data,
                                    uint16_t length)
{
    uint16_t i;

    if (data == NULL) {
        return state;
    }
    for (i = 0u; i < length; i++) {
        state ^= data[i];
        state *= 16777619u;
    }
    return state;
}

static dp_storage_kind_t storage_query(dp_storage_t *storage, const char *name,
                                       uint32_t *size)
{
    if (size != NULL) {
        *size = 0u;
    }
    return storage->io.query(storage->ctx, name, size);
}

/* Remove a leftover entry without releasing its FAT chain. */
static bool storage_drop(dp_storage_t *storage, const char *name)
{
    return storage->io.unlink_file(storage->ctx, name);
}

/* Remove an independent file (the journal) and release its chain. */
static bool storage_erase(dp_storage_t *storage, const char *name)
{
    return storage->io.remove_file(storage->ctx, name);
}

/* A failed nav_file_rename() can report a flush error after the card already
 * committed the destination entry. True when the destination now holds the
 * journal's new bytes. */
static bool storage_target_matches(dp_storage_t *storage, const char *name,
                                   uint16_t len, uint32_t checksum)
{
    uint32_t size = 0u;

    if (storage_query(storage, name, &size) != DP_STORAGE_REGULAR) {
        return false;
    }
    return storage->io.verify_file(storage->ctx, name, len, checksum);
}

/* Rename the verified temporary copy over the slot target and verify it.
 * ASF rename can report a flush error after committing the destination, so a
 * failed rename is followed by one re-verification of the destination name.
 * On success the old backup and the journal are removed. */
static bool storage_complete_from_temp(dp_storage_t *storage,
                                       const dp_storage_slot_t *slot,
                                       uint16_t len, uint32_t checksum,
                                       dp_storage_kind_t kind_backup)
{
    if (storage->io.rename_file(storage->ctx, slot->temp, slot->target) &&
        storage->io.verify_file(storage->ctx, slot->target, len, checksum)) {
        if (kind_backup == DP_STORAGE_REGULAR) {
            (void)storage_drop(storage, slot->backup);
        }
        (void)storage_erase(storage, slot->journal);
        return true;
    }
    if (storage_target_matches(storage, slot->target, len, checksum)) {
        /* The rename committed despite the reported error. */
        if (kind_backup == DP_STORAGE_REGULAR) {
            (void)storage_drop(storage, slot->backup);
        }
        (void)storage_erase(storage, slot->journal);
        return true;
    }
    return false;
}

/* Restore the backup after a failed or interrupted replace. The destination
 * can still be an interrupted-create artifact or a committed-but-unverified
 * copy, so a failed rename is followed by the journal-destination check.
 * require_min is false only for the target-missing journal path, where any
 * destination that exists after the rename is accepted. */
static bool storage_restore_backup(dp_storage_t *storage,
                                   const dp_storage_slot_t *slot,
                                   dp_storage_kind_t kind_temp,
                                   dp_storage_kind_t kind_journal,
                                   bool require_min)
{
    bool backup_present;
    dp_storage_kind_t kind_after;
    uint32_t target_size = 0u;

    if (storage->io.rename_file(storage->ctx, slot->backup, slot->target)) {
        if (kind_temp == DP_STORAGE_REGULAR) {
            (void)storage_drop(storage, slot->temp);
        }
        if (kind_journal == DP_STORAGE_REGULAR) {
            (void)storage_erase(storage, slot->journal);
        }
        return true;
    }
    backup_present =
        storage_query(storage, slot->backup, &target_size) ==
        DP_STORAGE_REGULAR;
    kind_after = storage_query(storage, slot->target, &target_size);
    if (!backup_present && kind_after == DP_STORAGE_REGULAR &&
        (!require_min || target_size >= (uint32_t)slot->min_len)) {
        /* The restore committed despite the reported error. */
        if (kind_temp == DP_STORAGE_REGULAR) {
            (void)storage_drop(storage, slot->temp);
        }
        if (kind_journal == DP_STORAGE_REGULAR) {
            (void)storage_erase(storage, slot->journal);
        }
        return true;
    }
    if (kind_after == DP_STORAGE_REGULAR && backup_present) {
        (void)storage_drop(storage, slot->target);
    }
    return false;
}

bool dp_storage_recover_slot(dp_storage_t *storage,
                             const dp_storage_slot_t *slot)
{
    dp_storage_kind_t kind_target;
    dp_storage_kind_t kind_temp;
    dp_storage_kind_t kind_backup;
    dp_storage_kind_t kind_journal;
    uint32_t target_size = 0u;
    uint32_t temp_size = 0u;
    uint32_t backup_size = 0u;
    uint32_t journal_size = 0u;
    uint16_t journal_len = 0u;
    uint16_t journal_flags = 0u;
    uint32_t journal_crc = 0u;
    bool journal_valid = false;
    bool backup_trusted;
    bool temp_matches;
    bool ok = true;

    if (storage == NULL || slot == NULL || slot->target == NULL ||
        slot->temp == NULL || slot->backup == NULL || slot->journal == NULL) {
        return false;
    }

    kind_target = storage_query(storage, slot->target, &target_size);
    if (kind_target == DP_STORAGE_ERROR ||
        kind_target == DP_STORAGE_DIRECTORY) {
        return false;
    }
    kind_temp = storage_query(storage, slot->temp, &temp_size);
    if (kind_temp == DP_STORAGE_ERROR ||
        kind_temp == DP_STORAGE_DIRECTORY) {
        return false;
    }
    kind_backup = storage_query(storage, slot->backup, &backup_size);
    if (kind_backup == DP_STORAGE_ERROR ||
        kind_backup == DP_STORAGE_DIRECTORY) {
        return false;
    }
    kind_journal = storage_query(storage, slot->journal, &journal_size);
    if (kind_journal == DP_STORAGE_ERROR) {
        return false;
    }
    if (kind_journal == DP_STORAGE_REGULAR &&
        journal_size == (uint32_t)DP_STORAGE_JOURNAL_SIZE) {
        uint8_t raw[DP_STORAGE_JOURNAL_SIZE];

        if (storage->io.read_file(storage->ctx, slot->journal, raw,
                                  (uint16_t)sizeof(raw)) &&
            journal_parse(raw, &journal_len, &journal_flags, &journal_crc)) {
            journal_valid = true;
        }
    }
    backup_trusted = kind_backup == DP_STORAGE_REGULAR &&
                     backup_size >= (uint32_t)slot->min_len;

    /* A destination shorter than the slot minimum is an interrupted ASF
     * rename artifact (the destination name is created with size zero before
     * the file information is copied). Make it look missing so the normal
     * recovery rules can restore or complete the slot. */
    if (kind_target == DP_STORAGE_REGULAR &&
        target_size < (uint32_t)slot->min_len) {
        if (!storage_drop(storage, slot->target)) {
            return false;
        }
        kind_target = DP_STORAGE_MISSING;
        target_size = 0u;
    }

    if (kind_target == DP_STORAGE_REGULAR) {
        if (!journal_valid) {
            /* No completion marker: the current target is the only complete
             * copy known. Keep it and drop the leftovers. */
            if (kind_temp == DP_STORAGE_REGULAR) {
                ok = storage_drop(storage, slot->temp) && ok;
            }
            if (kind_backup == DP_STORAGE_REGULAR) {
                ok = storage_drop(storage, slot->backup) && ok;
            }
            if (kind_journal == DP_STORAGE_REGULAR) {
                ok = storage_erase(storage, slot->journal) && ok;
            }
            return ok;
        }

        if (storage->io.verify_file(storage->ctx, slot->target, journal_len,
                                    journal_crc)) {
            /* The intended new copy is in place. Any backup is the old file
             * and any temp is a leftover duplicate. Report a cleanup failure
             * so callers do not treat a still-dirty slot as clean; HIDE's
             * cancel pass can retry the entry-only unlink. */
            bool clean = true;

            if (kind_temp == DP_STORAGE_REGULAR) {
                clean = storage_drop(storage, slot->temp) && clean;
            }
            if (kind_backup == DP_STORAGE_REGULAR) {
                clean = storage_drop(storage, slot->backup) && clean;
            }
            if (kind_journal == DP_STORAGE_REGULAR) {
                clean = storage_erase(storage, slot->journal) && clean;
            }
            return clean;
        }

        temp_matches =
            kind_temp == DP_STORAGE_REGULAR &&
            storage->io.verify_file(storage->ctx, slot->temp, journal_len,
                                    journal_crc);
        if (temp_matches &&
            (backup_trusted ||
             (journal_flags & DP_JOURNAL_FLAG_TARGET_EXISTED) == 0u)) {
            /* The target cannot be the completed new file. Either the
             * target did not exist before (so this is an incomplete new
             * entry) or the backup rename was interrupted. Replace it with
             * the verified temporary copy. */
            if (!storage_drop(storage, slot->target)) {
                return false;
            }
            if (storage_complete_from_temp(storage, slot, journal_len,
                                           journal_crc, kind_backup)) {
                return true;
            }
            /* Remove the destination only when it is an interrupted-create
             * artifact or a complete backup exists to fall back on. A
             * committed-but-unverified destination is kept. */
            if (!(kind_backup == DP_STORAGE_REGULAR ||
                  (storage_query(storage, slot->target, &target_size) ==
                       DP_STORAGE_REGULAR &&
                   target_size < (uint32_t)slot->min_len))) {
                return false;
            }
            (void)storage_drop(storage, slot->target);
            if (backup_trusted &&
                storage_restore_backup(storage, slot, kind_temp,
                                       kind_journal, true)) {
                return true;
            }
            /* Keep the verified temp, journal and backup for a retry. */
            return false;
        }

        if (temp_matches) {
            /* The target existed before and no complete backup was made: it
             * is the old file that the interrupted write never replaced. */
            (void)storage_drop(storage, slot->temp);
            if (kind_backup == DP_STORAGE_REGULAR) {
                (void)storage_drop(storage, slot->backup);
            }
            (void)storage_erase(storage, slot->journal);
            return true;
        }

        if (backup_trusted) {
            /* The new copy is unusable; put the previous target back. The
             * target is dropped only because a complete backup exists. */
            if (!storage_drop(storage, slot->target)) {
                return false;
            }
            if (storage_restore_backup(storage, slot, kind_temp,
                                       kind_journal, true)) {
                return true;
            }
            /* Keep the backup and journal for a later attempt. */
            return false;
        }

        /* No verified copy. Keep a trusted old target; a target that did not
         * exist before the interrupted write and does not match the journal
         * checksum is a partial new file and must not survive. */
        if (kind_temp == DP_STORAGE_REGULAR) {
            (void)storage_drop(storage, slot->temp);
        }
        if (kind_backup == DP_STORAGE_REGULAR) {
            (void)storage_drop(storage, slot->backup);
        }
        (void)storage_erase(storage, slot->journal);
        if ((journal_flags & DP_JOURNAL_FLAG_TARGET_EXISTED) == 0u) {
            (void)storage_drop(storage, slot->target);
            return false;
        }
        return true;
    }

    /* Target missing: an interrupted replace can still be completed from the
     * verified temporary copy, or rolled back from the backup. */
    if (journal_valid) {
        temp_matches =
            kind_temp == DP_STORAGE_REGULAR &&
            storage->io.verify_file(storage->ctx, slot->temp, journal_len,
                                    journal_crc);
        if (temp_matches) {
            if (storage_complete_from_temp(storage, slot, journal_len,
                                           journal_crc, kind_backup)) {
                return true;
            }
            /* A failed rename may have created an incomplete entry. Drop it
             * only when it is an artifact or the backup still exists; keep
             * the verified temp and journal for the next attempt. */
            if (kind_backup == DP_STORAGE_REGULAR ||
                (storage_query(storage, slot->target, &target_size) ==
                     DP_STORAGE_REGULAR &&
                 target_size < (uint32_t)slot->min_len)) {
                (void)storage_drop(storage, slot->target);
            }
            return false;
        }
        if (backup_trusted) {
            if (storage_restore_backup(storage, slot, kind_temp,
                                       kind_journal, false)) {
                return true;
            }
            /* Keep the temp, backup and journal for a later attempt. */
            return false;
        }
        /* Neither the verified temp nor a complete backup is available.
         * Clean the artifacts (entry-only for temp/backup) so a future write
         * is not blocked by an unrecoverable journal. */
        if (kind_backup == DP_STORAGE_REGULAR) {
            (void)storage_drop(storage, slot->backup);
        }
        if (kind_temp == DP_STORAGE_REGULAR) {
            (void)storage_drop(storage, slot->temp);
        }
        (void)storage_erase(storage, slot->journal);
        return true;
    }

    if (backup_trusted) {
        if (storage_restore_backup(storage, slot, kind_temp, kind_journal,
                                   true)) {
            return true;
        }
        if (kind_temp == DP_STORAGE_REGULAR) {
            (void)storage_drop(storage, slot->temp);
        }
        if (kind_journal == DP_STORAGE_REGULAR) {
            (void)storage_erase(storage, slot->journal);
        }
        return false;
    }
    if (kind_backup == DP_STORAGE_REGULAR) {
        (void)storage_drop(storage, slot->backup);
    }
    if (kind_temp == DP_STORAGE_REGULAR) {
        (void)storage_drop(storage, slot->temp);
    }
    if (kind_journal == DP_STORAGE_REGULAR) {
        (void)storage_erase(storage, slot->journal);
    }
    return true;
}

bool dp_storage_cancel_slot(dp_storage_t *storage,
                            const dp_storage_slot_t *slot)
{
    dp_storage_kind_t kind;
    uint32_t size = 0u;
    bool ok = true;

    if (storage == NULL || slot == NULL || slot->target == NULL ||
        slot->temp == NULL || slot->backup == NULL || slot->journal == NULL) {
        return false;
    }
    kind = storage_query(storage, slot->temp, &size);
    if (kind == DP_STORAGE_ERROR || kind == DP_STORAGE_DIRECTORY) {
        return false;
    }
    if (kind == DP_STORAGE_REGULAR) {
        ok = storage_drop(storage, slot->temp) && ok;
        /* Re-query only an artifact that existed: the firmware owns the FAT
         * for the whole call (single main context), so a name observed
         * missing cannot appear before the end of this function. The lookup
         * skipped here is a full mount plus root-directory scan. */
        if (storage_query(storage, slot->temp, &size) != DP_STORAGE_MISSING) {
            ok = false;
        }
    }
    kind = storage_query(storage, slot->backup, &size);
    if (kind == DP_STORAGE_ERROR || kind == DP_STORAGE_DIRECTORY) {
        return false;
    }
    if (kind == DP_STORAGE_REGULAR) {
        ok = storage_drop(storage, slot->backup) && ok;
        if (storage_query(storage, slot->backup, &size) != DP_STORAGE_MISSING) {
            ok = false;
        }
    }
    kind = storage_query(storage, slot->journal, &size);
    if (kind == DP_STORAGE_ERROR || kind == DP_STORAGE_DIRECTORY) {
        return false;
    }
    if (kind == DP_STORAGE_REGULAR) {
        ok = storage_erase(storage, slot->journal) && ok;
        if (storage_query(storage, slot->journal, &size) !=
            DP_STORAGE_MISSING) {
            ok = false;
        }
    }
    /* HIDE must fail closed: a leftover that survives this call could be
     * replayed by the next boot recovery after the target is deleted. Every
     * artifact that was present above has been re-checked; one that was
     * missing was never touched. */
    return ok;
}

bool dp_storage_write(dp_storage_t *storage,
                      const dp_storage_slot_t *slot,
                      const uint8_t *buf, uint16_t len)
{
    dp_storage_kind_t kind;
    uint32_t size = 0u;
    uint8_t journal[DP_STORAGE_JOURNAL_SIZE];
    uint8_t check[DP_STORAGE_JOURNAL_SIZE];
    uint16_t flags;
    uint32_t checksum;
    bool existed;

    if (storage == NULL || slot == NULL || slot->target == NULL ||
        slot->temp == NULL || slot->backup == NULL || slot->journal == NULL ||
        (buf == NULL && len != 0u) || len < slot->min_len) {
        return false;
    }

    /* Normalize anything an earlier failure left behind. */
    if (!dp_storage_recover_slot(storage, slot)) {
        return false;
    }
    if (storage_query(storage, slot->temp, &size) != DP_STORAGE_MISSING) {
        if (!storage_drop(storage, slot->temp)) {
            return false;
        }
    }
    if (storage_query(storage, slot->backup, &size) != DP_STORAGE_MISSING) {
        if (!storage_drop(storage, slot->backup)) {
            return false;
        }
    }
    if (storage_query(storage, slot->journal, &size) != DP_STORAGE_MISSING) {
        if (!storage_erase(storage, slot->journal)) {
            return false;
        }
    }

    checksum = storage_checksum(buf, len);

    /* Write and verify the new copy while the current target is untouched. */
    if (!storage->io.write_file(storage->ctx, slot->temp, buf, len)) {
        (void)storage_drop(storage, slot->temp);
        return false;
    }
    if (!storage->io.verify_file(storage->ctx, slot->temp, len, checksum)) {
        (void)storage_drop(storage, slot->temp);
        return false;
    }

    kind = storage_query(storage, slot->target, &size);
    if (kind == DP_STORAGE_ERROR || kind == DP_STORAGE_DIRECTORY) {
        (void)storage_drop(storage, slot->temp);
        return false;
    }
    existed = kind == DP_STORAGE_REGULAR &&
              size >= (uint32_t)slot->min_len;
    if (kind == DP_STORAGE_REGULAR && !existed) {
        /* A too-short target is an interrupted-rename artifact, not an old
         * copy worth backing up. Remove it so the destination name is free. */
        if (!storage_drop(storage, slot->target)) {
            (void)storage_drop(storage, slot->temp);
            return false;
        }
    }

    /* The journal is written only after the temporary copy is verified, so a
     * valid journal always means the new bytes are complete. */
    flags = existed ? (uint16_t)DP_JOURNAL_FLAG_TARGET_EXISTED : 0u;
    journal_encode(journal, len, flags, checksum);
    if (!storage->io.write_file(storage->ctx, slot->journal, journal,
                                (uint16_t)sizeof(journal))) {
        (void)storage_drop(storage, slot->temp);
        (void)storage_erase(storage, slot->journal);
        return false;
    }
    if (!storage->io.read_file(storage->ctx, slot->journal, check,
                               (uint16_t)sizeof(check)) ||
        memcmp(check, journal, sizeof(journal)) != 0) {
        (void)storage_drop(storage, slot->temp);
        (void)storage_erase(storage, slot->journal);
        return false;
    }

    if (existed &&
        !storage->io.rename_file(storage->ctx, slot->target, slot->backup)) {
        /* Do not discard the verified temp or the journal: the failed
         * rename may have moved the old target to the backup name, and the
         * next recovery (or the next write) can finish or roll back from
         * the complete copies. Erasing the journal here used to let a later
         * "no journal" pass drop the backup under a partial target. */
        return false;
    }

    if (!storage->io.rename_file(storage->ctx, slot->temp, slot->target)) {
        /* Roll back at runtime only when the old target was completely
         * restored; otherwise leave the temp/journal/backup for recovery. */
        if (existed &&
            storage_query(storage, slot->target, &size) ==
                DP_STORAGE_MISSING &&
            storage_query(storage, slot->backup, &size) ==
                DP_STORAGE_REGULAR &&
            storage->io.rename_file(storage->ctx, slot->backup,
                                    slot->target)) {
            (void)storage_drop(storage, slot->temp);
            (void)storage_erase(storage, slot->journal);
        }
        return false;
    }

    if (!storage->io.verify_file(storage->ctx, slot->target, len, checksum)) {
        bool recovered = dp_storage_recover_slot(storage, slot);

        return recovered &&
               storage->io.verify_file(storage->ctx, slot->target, len,
                                       checksum);
    }

    /* The target is correct. Cleanup is best effort, but a failed
     * cluster-free delete falls back to the entry-only unlink so a later
     * cancel/recovery does not see a live backup under the verified target.
     * The write itself still succeeded. */
    if (existed) {
        if (!storage_erase(storage, slot->backup)) {
            (void)storage_drop(storage, slot->backup);
        }
    }
    if (!storage_erase(storage, slot->journal)) {
        (void)storage_drop(storage, slot->journal);
    }
    return true;
}
