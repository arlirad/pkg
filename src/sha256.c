#include "sha256.h"

#include <string.h>

static const uint32_t round_constants[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

static uint32_t rotate_right(uint32_t value, unsigned count) {
    return (value >> count) | (value << (32 - count));
}

static uint32_t load_be32(const unsigned char* bytes) {
    return ((uint32_t) bytes[0] << 24) | ((uint32_t) bytes[1] << 16) |
           ((uint32_t) bytes[2] << 8) | (uint32_t) bytes[3];
}

static void store_be32(unsigned char* bytes, uint32_t value) {
    bytes[0] = (unsigned char) (value >> 24);
    bytes[1] = (unsigned char) (value >> 16);
    bytes[2] = (unsigned char) (value >> 8);
    bytes[3] = (unsigned char) value;
}

static void compress(struct pkg_sha256* context, const unsigned char* block) {
    uint32_t schedule[64];

    for (unsigned index = 0; index < 16; ++index) {
        schedule[index] = load_be32(block + index * 4);
    }

    for (unsigned index = 16; index < 64; ++index) {
        const uint32_t previous  = schedule[index - 15];
        const uint32_t previous2 = schedule[index - 2];

        const uint32_t sigma0 =
            rotate_right(previous, 7) ^ rotate_right(previous, 18) ^ (previous >> 3);
        const uint32_t sigma1 =
            rotate_right(previous2, 17) ^ rotate_right(previous2, 19) ^ (previous2 >> 10);

        schedule[index] = schedule[index - 16] + sigma0 + schedule[index - 7] + sigma1;
    }

    uint32_t a = context->state[0];
    uint32_t b = context->state[1];
    uint32_t c = context->state[2];
    uint32_t d = context->state[3];
    uint32_t e = context->state[4];
    uint32_t f = context->state[5];
    uint32_t g = context->state[6];
    uint32_t h = context->state[7];

    for (unsigned index = 0; index < 64; ++index) {
        const uint32_t sum1 =
            rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        const uint32_t choose = (e & f) ^ (~e & g);
        const uint32_t temp1 =
            h + sum1 + choose + round_constants[index] + schedule[index];

        const uint32_t sum0 =
            rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2    = sum0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    context->state[0] += a;
    context->state[1] += b;
    context->state[2] += c;
    context->state[3] += d;
    context->state[4] += e;
    context->state[5] += f;
    context->state[6] += g;
    context->state[7] += h;
}

void pkg_sha256_init(struct pkg_sha256* context) {
    context->state[0] = 0x6a09e667u;
    context->state[1] = 0xbb67ae85u;
    context->state[2] = 0x3c6ef372u;
    context->state[3] = 0xa54ff53au;
    context->state[4] = 0x510e527fu;
    context->state[5] = 0x9b05688cu;
    context->state[6] = 0x1f83d9abu;
    context->state[7] = 0x5be0cd19u;

    context->length   = 0;
    context->buffered = 0;
}

void pkg_sha256_update(struct pkg_sha256* context, const void* data, size_t length) {
    const unsigned char* bytes = data;

    context->length += length;

    if (context->buffered != 0) {
        const size_t missing = sizeof context->buffer - context->buffered;
        const size_t take    = length < missing ? length : missing;

        memcpy(context->buffer + context->buffered, bytes, take);

        context->buffered += take;
        bytes += take;
        length -= take;

        if (context->buffered < sizeof context->buffer)
            return;

        compress(context, context->buffer);

        context->buffered = 0;
    }

    while (length >= sizeof context->buffer) {
        compress(context, bytes);

        bytes += sizeof context->buffer;
        length -= sizeof context->buffer;
    }

    if (length != 0) {
        memcpy(context->buffer, bytes, length);

        context->buffered = length;
    }
}

void pkg_sha256_final(struct pkg_sha256* context,
                      unsigned char      digest[PKG_SHA256_DIGEST_SIZE]) {
    const uint64_t bits = context->length * 8;

    unsigned char padding[72] = {0x80};

    size_t padding_length =
        context->buffered < 56 ? 56 - context->buffered : 120 - context->buffered;

    pkg_sha256_update(context, padding, padding_length);

    unsigned char tail[8];

    for (unsigned index = 0; index < 8; ++index) {
        tail[index] = (unsigned char) (bits >> (56 - index * 8));
    }

    pkg_sha256_update(context, tail, sizeof tail);

    for (unsigned index = 0; index < 8; ++index) {
        store_be32(digest + index * 4, context->state[index]);
    }
}

void pkg_sha256_hex(const unsigned char digest[PKG_SHA256_DIGEST_SIZE],
                    char                out[PKG_SHA256_HEX_SIZE]) {
    static const char digits[] = "0123456789abcdef";

    for (unsigned index = 0; index < PKG_SHA256_DIGEST_SIZE; ++index) {
        out[index * 2]     = digits[digest[index] >> 4];
        out[index * 2 + 1] = digits[digest[index] & 0x0f];
    }

    out[PKG_SHA256_HEX_SIZE - 1] = '\0';
}
