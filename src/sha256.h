/* sha256.h - the SHA-256 hash, for the OSC 7577 signature check. The algorithm
 * is FIPS 180-4, long in the public domain; it is written here so the check is
 * a pure module: unit tested, fuzzed, and the same answer every time.
 *
 * Thread: any; no state of its own past the Sha256 it is given.
 * Locks: none.  Owns: nothing. */
#ifndef BERTH_SHA256_H
#define BERTH_SHA256_H

#include <stddef.h>
#include <stdint.h>

#define SHA256_BYTES 32 /* the digest */
#define SHA256_HEX 65  /* sha256_hex writes 64 digits and the terminator */

typedef struct {
  uint32_t h[8];
  uint64_t bytes;   /* hashed so far */
  uint8_t block[64];
  size_t at;        /* bytes of block already taken */
} Sha256;

void sha256_init(Sha256 *s);
void sha256_put(Sha256 *s, const void *data, size_t len);
void sha256_end(Sha256 *s, uint8_t out[SHA256_BYTES]);

/* One shot: the same as init, put, end. data may be NULL when len is 0. */
void sha256(const void *data, size_t len, uint8_t out[SHA256_BYTES]);

/* sha256 as 64 lowercase hexadecimal digits, terminated. */
void sha256_hex(const void *data, size_t len, char out[SHA256_HEX]);

#endif
