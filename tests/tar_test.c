#include "tar.h"
#include "tar_blobs.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct recorded {
    char               path[PKG_TAR_PATH_MAX];
    enum pkg_tar_type  type;
    unsigned           mode;
    unsigned long long size;
    unsigned char      data[256];
    size_t             data_size;
    int                ended;
};

struct harness {
    struct recorded items[16];
    size_t          count;
    size_t          current;
    int             in_entry;
    int             overrun;
};

static int harness_entry(void* context, const struct pkg_tar_entry* entry) {
    struct harness* harness = context;

    if (harness->in_entry || harness->count == 16) {
        harness->overrun = 1;

        return -1;
    }

    struct recorded* item = &harness->items[harness->count++];

    memset(item, 0, sizeof *item);

    snprintf(item->path, sizeof item->path, "%s", entry->path);

    item->type        = entry->type;
    item->mode        = entry->mode;
    item->size        = entry->size;
    harness->in_entry = 1;

    return 0;
}

static int harness_data(void* context, const void* bytes, size_t length) {
    struct harness* harness = context;

    if (!harness->in_entry || harness->count == 0) {
        harness->overrun = 1;

        return -1;
    }

    struct recorded* item = &harness->items[harness->count - 1];

    if (length > sizeof item->data - item->data_size) {
        harness->overrun = 1;

        return -1;
    }

    memcpy(item->data + item->data_size, bytes, length);

    item->data_size += length;

    return 0;
}

static int harness_end(void* context) {
    struct harness* harness = context;

    if (!harness->in_entry) {
        harness->overrun = 1;

        return -1;
    }

    harness->items[harness->count - 1].ended = 1;
    harness->in_entry                        = 0;

    return 0;
}

/// Parse `data` in `chunk`-sized pieces (so header and payload boundaries land
/// in the middle of a feed) and require a clean end.
static void parse(const unsigned char* data, size_t length, size_t chunk,
                  struct harness* harness) {
    char error[256] = {0};

    struct pkg_tar tar;

    const struct pkg_tar_sink sink = {
        .context = harness,
        .entry   = harness_entry,
        .data    = harness_data,
        .end     = harness_end,
    };

    pkg_tar_init(&tar, &sink);

    for (size_t offset = 0; offset < length; offset += chunk) {
        const size_t piece = length - offset < chunk ? length - offset : chunk;

        if (pkg_tar_feed(&tar, data + offset, piece, error, sizeof error) != 0) {
            fprintf(stderr, "feed failed at %zu: %s\n", offset, error);

            abort();
        }
    }

    if (pkg_tar_finish(&tar, error, sizeof error) != 0) {
        fprintf(stderr, "finish failed: %s\n", error);

        abort();
    }

    assert(harness->overrun == 0);
}

static void expect_entry(const struct harness* harness, size_t index, const char* path,
                         enum pkg_tar_type type, unsigned mode, unsigned long long size,
                         const char* label) {
    const struct recorded* item = &harness->items[index];

    if (strcmp(item->path, path) != 0 || item->type != type || item->mode != mode ||
        item->size != size || !item->ended) {
        fprintf(stderr, "%s: unexpected entry %s type=%d mode=%o size=%llu ended=%d\n",
                label, item->path, (int) item->type, item->mode, item->size, item->ended);

        abort();
    }
}

static void expect_data(const struct harness* harness, size_t index, const void* data,
                        size_t length, const char* label) {
    const struct recorded* item = &harness->items[index];

    if (item->data_size != length || memcmp(item->data, data, length) != 0) {
        fprintf(stderr, "%s: data mismatch (%zu bytes)\n", label, item->data_size);

        abort();
    }
}

static void test_ustar() {
    struct harness harness = {0};

    parse(blob_ustar, blob_ustar_size, 97, &harness);

    assert(harness.count == 3);

    expect_entry(&harness, 0, "bin/hello", pkg_tar_file, 0755, 18, "hello");
    expect_data(&harness, 0, "#!/bin/sh\necho hi\n", 18, "hello");

    expect_entry(&harness, 1, "share/hello", pkg_tar_dir, 0755, 0, "dir");
    expect_data(&harness, 1, "", 0, "dir");

    expect_entry(&harness, 2, "etc/hello.conf", pkg_tar_file, 0644, 7, "conf");
    expect_data(&harness, 2, "conf=1\n", 7, "conf");
}

static void test_pax_long_path() {
    struct harness harness = {0};

    parse(blob_pax, blob_pax_size, 512, &harness);

    char   expected[256] = {0};
    size_t used          = 0;

    used += (size_t) snprintf(expected, sizeof expected, "deep");

    for (int index = 0; index < 12; ++index) {
        used += (size_t) snprintf(expected + used, sizeof expected - used, "/segment%02d",
                                  index);
    }

    snprintf(expected + used, sizeof expected - used, "/payload.txt");

    assert(harness.count == 1);

    expect_entry(&harness, 0, expected, pkg_tar_file, 0644, 4, "pax");
    expect_data(&harness, 0, "data", 4, "pax");
}

static void expect_rejected(const unsigned char* data, size_t length, const char* label) {
    char error[256] = {0};

    struct harness harness = {0};
    struct pkg_tar tar;

    const struct pkg_tar_sink sink = {
        .context = &harness,
        .entry   = harness_entry,
        .data    = harness_data,
        .end     = harness_end,
    };

    pkg_tar_init(&tar, &sink);

    int status = pkg_tar_feed(&tar, data, length, error, sizeof error);
    if (status == 0)
        status = pkg_tar_finish(&tar, error, sizeof error);

    if (status != -1) {
        fprintf(stderr, "%s: expected rejection, got %d\n", label, status);

        abort();
    }

    assert(error[0] != '\0');
}

static void put_octal(unsigned char* field, size_t width, unsigned long long value) {
    char text[32];

    snprintf(text, sizeof text, "%0*llo", (int) (width - 1), value);
    memcpy(field, text, width - 1);

    field[width - 1] = '\0';
}

static void build_pax_header(unsigned char header[512], unsigned long long size) {
    memset(header, 0, 512);
    memcpy(header, "pax", 3);

    put_octal(header + 100, 8, 0644);
    put_octal(header + 124, 12, size);

    header[156] = 'x';

    memcpy(header + 257, "ustar\0", 6);

    header[263] = '0';
    header[264] = '0';

    memset(header + 148, ' ', 8);

    unsigned long long sum = 0;

    for (size_t index = 0; index < 512; ++index) {
        sum += header[index];
    }

    char checksum[8];

    snprintf(checksum, sizeof checksum, "%06llo", sum);
    memcpy(header + 148, checksum, 6);

    header[154] = '\0';
    header[155] = ' ';
}

static void test_pax_short_record() {
    unsigned char archive[1024];

    memset(archive, 0, sizeof archive);

    build_pax_header(archive, 3);

    archive[512] = '1';
    archive[513] = ' ';
    archive[514] = 'x';

    expect_rejected(archive, sizeof archive, "short PAX record");
}

int main() {
    test_ustar();
    test_pax_long_path();
    test_pax_short_record();

    expect_rejected(blob_symlink, blob_symlink_size, "symlink");
    expect_rejected(blob_hardlink, blob_hardlink_size, "hardlink");
    expect_rejected(blob_absolute, blob_absolute_size, "absolute");
    expect_rejected(blob_dotdot, blob_dotdot_size, "dotdot");
    expect_rejected(blob_setuid, blob_setuid_size, "setuid");
    expect_rejected(blob_gnu, blob_gnu_size, "gnu longname");
    expect_rejected(blob_bad_checksum, blob_bad_checksum_size, "bad checksum");
    expect_rejected(blob_truncated, blob_truncated_size, "truncated");

    return 0;
}
