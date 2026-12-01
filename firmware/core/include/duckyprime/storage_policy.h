/*
 * DuckyPrime — storage format policy helpers.
 *
 * These are the parts of the seed.bin and volume-label behaviour that do not
 * touch the card: byte encoding, the FNV-1a fold that the loader applies, and
 * the FAT volume-label comparison. Keeping them here lets the host tests
 * cover the format decisions without the ASF FAT stack.
 */
#ifndef DUCKYPRIME_STORAGE_POLICY_H
#define DUCKYPRIME_STORAGE_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Upstream does not document seed.bin's width or encoding. DuckyPrime follows
 * docs/parity/architecture-plan.md: a missing seed file is created as one
 * 32-bit little-endian value. The existing loader still folds up to the first
 * eight bytes with FNV-1a (D60), so the file seeds the next boot
 * deterministically but does not necessarily round-trip to the same 32-bit
 * value. */
#define DP_SEEDFILE_LEN 4u

void dp_seedfile_encode(uint32_t seed, uint8_t out[DP_SEEDFILE_LEN]);

/* D62 gate: create the seed file only when the card is usable, no seed.bin
 * exists, and the host does not own the FAT (exported modes). */
bool dp_seedfile_should_store(bool seed_present, bool storage_ready,
                              bool exported);

/* FNV-1a 32 over the supplied bytes. Byte-for-byte the fold used before this
 * module existed (D60); callers pass at most the first eight seed.bin bytes. */
uint32_t dp_seedfile_fold(const uint8_t *data, uint16_t length);

/* Compare a FAT volume label as returned by the ASF read helper (11-char
 * field, trailing spaces trimmed, NUL terminated) with the wanted label.
 * ASCII case is ignored and trailing space padding on the current label is
 * accepted; the wanted label must not itself be padded. */
bool dp_volume_label_matches(const char *current, const char *wanted);

#ifdef __cplusplus
}
#endif

#endif /* DUCKYPRIME_STORAGE_POLICY_H */
