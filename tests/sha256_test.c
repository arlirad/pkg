#include "sha256.h"

#include <assert.h>
#include <string.h>

static void hex_of(const void* data, size_t length, char out[PKG_SHA256_HEX_SIZE]) {
    struct pkg_sha256 context;
    unsigned char     digest[PKG_SHA256_DIGEST_SIZE];

    pkg_sha256_init(&context);
    pkg_sha256_update(&context, data, length);
    pkg_sha256_final(&context, digest);
    pkg_sha256_hex(digest, out);
}

static void expect(const void* data, size_t length, const char* digest) {
    char text[PKG_SHA256_HEX_SIZE];

    hex_of(data, length, text);

    assert(strcmp(text, digest) == 0);
}

static void test_fips_vectors() {
    expect("", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    expect("abc", 3,
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    expect("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56,
           "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    expect("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
           "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
           112,
           "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
}

static void test_million_a() {
    struct pkg_sha256 context;
    unsigned char     digest[PKG_SHA256_DIGEST_SIZE];
    char              text[PKG_SHA256_HEX_SIZE];
    char              chunk[1000];

    memset(chunk, 'a', sizeof chunk);

    pkg_sha256_init(&context);

    for (unsigned index = 0; index < 1000; ++index)
        pkg_sha256_update(&context, chunk, sizeof chunk);

    pkg_sha256_final(&context, digest);
    pkg_sha256_hex(digest, text);

    assert(strcmp(text,
                  "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0);
}

static void test_chunking_is_transparent() {
    const char* payload =
        "the quick brown fox jumps over the lazy dog, repeatedly and at length, "
        "so that the streaming interface crosses several block boundaries";
    const size_t length = strlen(payload);

    char reference[PKG_SHA256_HEX_SIZE];

    hex_of(payload, length, reference);

    const size_t sizes[] = {1, 3, 7, 55, 56, 63, 64, 65, 127, 128};

    for (size_t index = 0; index < sizeof sizes / sizeof sizes[0]; ++index) {
        struct pkg_sha256 context;
        unsigned char     digest[PKG_SHA256_DIGEST_SIZE];
        char              text[PKG_SHA256_HEX_SIZE];

        pkg_sha256_init(&context);

        size_t offset = 0;

        while (offset < length) {
            size_t take = sizes[index] < length - offset ? sizes[index] : length - offset;

            pkg_sha256_update(&context, payload + offset, take);

            offset += take;
        }

        pkg_sha256_final(&context, digest);
        pkg_sha256_hex(digest, text);

        assert(strcmp(text, reference) == 0);
    }
}

int main() {
    test_fips_vectors();
    test_million_a();
    test_chunking_is_transparent();

    return 0;
}
