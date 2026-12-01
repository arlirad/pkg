#include "inflate.h"
#include "inflate_blobs.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fill_payload_b(unsigned char* data, size_t length) {
    for (size_t index = 0; index < length; ++index) {
        data[index] =
            (unsigned char) ((('a' + (index % 26)) ^ ((index / 4096) & 0xff)) & 0xff);
    }
}

static FILE* seed(const unsigned char* data, size_t length) {
    FILE* file = tmpfile();

    assert(file != NULL);
    assert(fwrite(data, 1, length, file) == length);
    rewind(file);

    return file;
}

static size_t drain(FILE* file, unsigned char** out) {
    size_t capacity = 1 << 16;
    size_t used     = 0;

    unsigned char* buffer = malloc(capacity);

    assert(buffer != NULL);

    rewind(file);

    for (;;) {
        if (used == capacity) {
            capacity *= 2;
            buffer = realloc(buffer, capacity);

            assert(buffer != NULL);
        }

        const size_t got = fread(buffer + used, 1, capacity - used, file);

        used += got;

        if (got == 0)
            break;
    }

    *out = buffer;

    return used;
}

struct collector {
    FILE* file;
};

static int collector_write(void* context, const void* bytes, size_t length) {
    struct collector* collector = context;

    if (fwrite(bytes, 1, length, collector->file) != length)
        return -1;

    return 0;
}

static int decompress(const unsigned char* data, size_t length, size_t limit,
                      unsigned char** out, size_t* out_size, char* error,
                      size_t error_size) {
    FILE* input  = seed(data, length);
    FILE* output = tmpfile();

    assert(output != NULL);

    struct collector collector = {output};

    const struct pkg_gunzip_sink sink = {
        .context = &collector,
        .write   = collector_write,
    };

    const int status = pkg_gunzip(input, &sink, limit, error, error_size);

    *out_size = 0;

    if (status == 0)
        *out_size = drain(output, out);

    fclose(input);
    fclose(output);

    return status;
}

static void expect_ok(const unsigned char* data, size_t length,
                      const unsigned char* payload, size_t payload_size,
                      const char* label) {
    char error[256] = {0};

    unsigned char* out = NULL;

    size_t out_size = 0;

    const int status = decompress(data, length, 0, &out, &out_size, error, sizeof error);

    if (status != 0) {
        fprintf(stderr, "%s: unexpected failure: %s\n", label, error);

        abort();
    }

    if (out_size != payload_size) {
        fprintf(stderr, "%s: size %zu != %zu\n", label, out_size, payload_size);

        abort();
    }

    if (memcmp(out, payload, payload_size) != 0) {
        fprintf(stderr, "%s: payload differs\n", label);

        abort();
    }

    free(out);
}

static void expect_failure(const unsigned char* data, size_t length, size_t limit,
                           const char* label) {
    char error[256] = {0};

    unsigned char* out = NULL;

    size_t out_size = 0;

    const int status =
        decompress(data, length, limit, &out, &out_size, error, sizeof error);

    if (status == 0) {
        fprintf(stderr, "%s: unexpectedly succeeded\n", label);

        abort();
    }

    assert(error[0] != '\0');
}

static void test_streams() {
    const char* text = "hello world\n";

    expect_ok(blob_dynamic, blob_dynamic_size, (const unsigned char*) text, strlen(text),
              "dynamic");

    const char* named_text = "named member\n";

    expect_ok(blob_named, blob_named_size, (const unsigned char*) named_text,
              strlen(named_text), "named");

    const char* stored_text = "stored block payload\n";

    expect_ok(blob_stored, blob_stored_size, (const unsigned char*) stored_text,
              strlen(stored_text), "stored");

    unsigned char* literals = malloc(256 * 100);

    assert(literals != NULL);

    for (size_t index = 0; index < 256 * 100; ++index) {
        literals[index] = (unsigned char) (index % 256);
    }

    expect_ok(blob_literals, blob_literals_size, literals, 256 * 100, "literals");

    free(literals);

    unsigned char* large = malloc(200000);

    assert(large != NULL);
    fill_payload_b(large, 200000);

    expect_ok(blob_large, blob_large_size, large, 200000, "large");

    free(large);
}

static void test_rejects() {
    expect_failure(blob_corrupt_crc, blob_corrupt_crc_size, 0, "corrupt crc");
    expect_failure(blob_truncated, blob_truncated_size, 0, "truncated");
    expect_failure(blob_large, blob_large_size, 1000, "output limit");
}

int main() {
    test_streams();
    test_rejects();

    return 0;
}
