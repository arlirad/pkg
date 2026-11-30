#pragma once

#include <stddef.h>
#include <stdint.h>

#define PKG_SHA256_DIGEST_SIZE 32
#define PKG_SHA256_HEX_SIZE 65

/// Streaming SHA-256 (FIPS 180-4).  Used for package digests, index pins and
/// the manifest's per-file hashes.
struct pkg_sha256 {
    uint32_t      state[8];
    uint64_t      length;
    unsigned char buffer[64];
    size_t        buffered;
};

void pkg_sha256_init(struct pkg_sha256* context);
void pkg_sha256_update(struct pkg_sha256* context, const void* data, size_t length);
void pkg_sha256_final(struct pkg_sha256* context,
                      unsigned char      digest[PKG_SHA256_DIGEST_SIZE]);

/// Lowercase hex, NUL-terminated.
void pkg_sha256_hex(const unsigned char digest[PKG_SHA256_DIGEST_SIZE],
                    char                out[PKG_SHA256_HEX_SIZE]);
