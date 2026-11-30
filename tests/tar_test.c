#include "tar.h"

#include "tar_blobs.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE* seed(const unsigned char* data, size_t length) {
    FILE* file = tmpfile();

    assert(file != NULL);
    assert(fwrite(data, 1, length, file) == length);
    rewind(file);

    return file;
}

static void expect_entry(struct pkg_tar* tar, const char* path, enum pkg_tar_type type,
                         unsigned mode, unsigned long long size, const char* label) {
    struct pkg_tar_entry entry;
    char                 error[256] = {0};

    const int status = pkg_tar_next(tar, &entry, error, sizeof error);

    if (status != 1) {
        fprintf(stderr, "%s: expected entry, got %d (%s)\n", label, status, error);

        abort();
    }

    if (strcmp(entry.path, path) != 0 || entry.type != type || entry.mode != mode ||
        entry.size != size) {
        fprintf(stderr, "%s: unexpected entry %s type=%d mode=%o size=%llu\n", label,
                entry.path, (int) entry.type, entry.mode, entry.size);

        abort();
    }
}

static void expect_data(struct pkg_tar* tar, const void* data, size_t length,
                        const char* label) {
    unsigned char buffer[256];

    assert(length <= sizeof buffer);

    const size_t got = pkg_tar_read(tar, buffer, sizeof buffer);

    if (got != length || memcmp(buffer, data, length) != 0) {
        fprintf(stderr, "%s: data mismatch (%zu bytes)\n", label, got);

        abort();
    }
}

static void test_ustar() {
    FILE* file = seed(blob_ustar, blob_ustar_size);

    struct pkg_tar tar = {0};

    tar.file = file;

    expect_entry(&tar, "bin/hello", pkg_tar_file, 0755, 18, "hello");
    expect_data(&tar, "#!/bin/sh\necho hi\n", 18, "hello");

    expect_entry(&tar, "share/hello", pkg_tar_dir, 0755, 0, "dir");
    expect_entry(&tar, "etc/hello.conf", pkg_tar_file, 0644, 7, "conf");
    expect_data(&tar, "conf=1\n", 7, "conf");

    struct pkg_tar_entry entry;
    char                 error[256] = {0};

    assert(pkg_tar_next(&tar, &entry, error, sizeof error) == 0);

    fclose(file);
}

static void test_pax_long_path() {
    FILE* file = seed(blob_pax, blob_pax_size);

    struct pkg_tar tar = {0};

    tar.file = file;

    char expected[256] = {0};
    size_t used        = 0;

    used += (size_t) snprintf(expected, sizeof expected, "deep");

    for (int index = 0; index < 12; ++index)
        used += (size_t) snprintf(expected + used, sizeof expected - used, "/segment%02d", index);

    snprintf(expected + used, sizeof expected - used, "/payload.txt");

    expect_entry(&tar, expected, pkg_tar_file, 0644, 4, "pax");
    expect_data(&tar, "data", 4, "pax");

    struct pkg_tar_entry entry;
    char                 error[256] = {0};

    assert(pkg_tar_next(&tar, &entry, error, sizeof error) == 0);

    fclose(file);
}

static void expect_rejected(const unsigned char* data, size_t length, const char* label) {
    FILE* file = seed(data, length);

    struct pkg_tar       tar = {0};
    struct pkg_tar_entry entry;
    char                 error[256] = {0};

    tar.file = file;

    int status = 1;

    while (status == 1)
        status = pkg_tar_next(&tar, &entry, error, sizeof error);

    if (status != -1) {
        fprintf(stderr, "%s: expected rejection, got %d\n", label, status);

        abort();
    }

    fclose(file);
}

int main() {
    test_ustar();
    test_pax_long_path();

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
