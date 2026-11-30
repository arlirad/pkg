#include "tar.h"

#include "path.h"

#include <string.h>

#define header_size 512u
#define pax_limit 8192u

static int fail(char* error, size_t size, const char* text) {
    if (error != NULL && size != 0)
        snprintf(error, size, "%s", text);

    return -1;
}

static size_t bounded_length(const char* text, size_t limit) {
    size_t length = 0;

    while (length < limit && text[length] != '\0') {
        ++length;
    }

    return length;
}

static int all_zero(const unsigned char* data, size_t length) {
    for (size_t index = 0; index < length; ++index) {
        if (data[index] != 0)
            return 0;
    }

    return 1;
}

static int parse_octal(const unsigned char* field, size_t length,
                       unsigned long long* out) {
    size_t index = 0;

    while (index < length && (field[index] == ' ' || field[index] == '\0')) {
        ++index;
    }

    unsigned long long value  = 0;
    int                digits = 0;

    while (index < length && field[index] >= '0' && field[index] <= '7') {
        if (value > (~0ull) / 8)
            return 0;

        value = value * 8 + (unsigned long long) (field[index] - '0');

        ++digits;
        ++index;
    }

    if (digits == 0) {
        // An all-blank field means zero (tar writers differ here).
        if (index == length) {
            *out = 0;

            return 1;
        }

        return 0;
    }

    while (index < length && (field[index] == ' ' || field[index] == '\0')) {
        ++index;
    }

    if (index != length)
        return 0;

    *out = value;

    return 1;
}

static int checksum_ok(const unsigned char* header) {
    unsigned long long computed = 0;
    unsigned long long stored   = 0;

    for (size_t index = 0; index < header_size; ++index) {
        computed += (index >= 148 && index < 156) ? ' ' : header[index];
    }

    if (!parse_octal(header + 148, 8, &stored))
        return 0;

    return computed == stored;
}

static int read_exact(FILE* file, void* buffer, size_t length) {
    return fread(buffer, 1, length, file) == length;
}

static int skip_bytes(FILE* file, unsigned long long length) {
    unsigned char scratch[512];

    while (length != 0) {
        const size_t chunk = length < sizeof scratch ? (size_t) length : sizeof scratch;

        if (!read_exact(file, scratch, chunk))
            return 0;

        length -= chunk;
    }

    return 1;
}

static int skip_payload(struct pkg_tar* tar) {
    if (!skip_bytes(tar->file, tar->remaining + tar->padding))
        return 0;

    tar->remaining = 0;
    tar->padding   = 0;

    return 1;
}

/// Apply one PAX extended header to the next entry.  Only `path` is honoured;
/// sparse files are refused because extraction would silently be wrong.
static int read_pax(FILE* file, unsigned long long size, char* path, size_t path_capacity,
                    char* error, size_t error_size) {
    if (size == 0 || size > pax_limit)
        return fail(error, error_size, "invalid PAX header size");

    char buffer[pax_limit + 1];

    if (!read_exact(file, buffer, (size_t) size))
        return fail(error, error_size, "truncated PAX header");

    buffer[size] = '\0';

    size_t offset = 0;

    while (offset < size) {
        unsigned long long record = 0;
        size_t             digits = 0;

        while (offset + digits < size && buffer[offset + digits] >= '0' &&
               buffer[offset + digits] <= '9') {
            record = record * 10 + (unsigned long long) (buffer[offset + digits] - '0');

            ++digits;
        }

        if (digits == 0 || record == 0 || offset + record > size)
            return fail(error, error_size, "malformed PAX record");

        const char* body = buffer + offset + digits;

        if (*body != ' ')
            return fail(error, error_size, "malformed PAX record");

        ++body;

        const char* newline = memchr(body, '\n', (size_t) record - digits - 1);
        if (newline == NULL)
            return fail(error, error_size, "malformed PAX record");

        const char* equal = memchr(body, '=', (size_t) (newline - body));
        if (equal == NULL)
            return fail(error, error_size, "malformed PAX record");

        const size_t key_length   = (size_t) (equal - body);
        const size_t value_length = (size_t) (newline - equal - 1);

        if (key_length >= 10 && memcmp(body, "GNU.sparse", 10) == 0)
            return fail(error, error_size, "sparse archive members are not supported");

        if (key_length == 4 && memcmp(body, "path", 4) == 0) {
            if (value_length == 0 || value_length >= path_capacity)
                return fail(error, error_size, "PAX path is too long");

            memcpy(path, equal + 1, value_length);

            path[value_length] = '\0';
        }

        offset += (size_t) record;
    }

    return 1;
}

int pkg_tar_next(struct pkg_tar* tar, struct pkg_tar_entry* entry, char* error,
                 size_t error_size) {
    if (tar->ended)
        return 0;

    if (!skip_payload(tar))
        return fail(error, error_size, "truncated archive payload");

    char pax_path[PKG_TAR_PATH_MAX] = {0};

    for (;;) {
        unsigned char header[header_size];

        const size_t got = fread(header, 1, sizeof header, tar->file);

        if (got == 0 && ferror(tar->file))
            return fail(error, error_size, "read error in the archive");

        if (got == 0) {
            tar->ended = 1;

            return 0;
        }

        if (got != sizeof header)
            return fail(error, error_size, "truncated archive header");

        if (all_zero(header, sizeof header)) {
            tar->ended = 1;

            return 0;
        }

        if (!checksum_ok(header))
            return fail(error, error_size, "archive header checksum mismatch");

        unsigned long long size = 0;

        if (!parse_octal(header + 124, 12, &size))
            return fail(error, error_size, "invalid member size");

        const char type = (char) header[156];
        if (type == 'x') {
            if (!read_pax(tar->file, size, pax_path, sizeof pax_path, error, error_size))
                return -1;

            if (!skip_bytes(tar->file, (size % header_size) == 0
                                           ? 0
                                           : header_size - (size % header_size)))
                return fail(error, error_size, "truncated PAX header");

            continue;
        }

        if (type == 'g') {
            if (!skip_bytes(tar->file, size + ((size % header_size) == 0
                                                   ? 0
                                                   : header_size - (size % header_size))))
                return fail(error, error_size, "truncated PAX header");

            continue;
        }

        if (type == 'L' || type == 'K')
            return fail(error, error_size, "GNU long names are not supported");

        if (pax_path[0] == '\0') {
            char combined[PKG_TAR_PATH_MAX * 2];

            const char* prefix = (const char*) header + 345;
            const char* name   = (const char*) header;

            const size_t prefix_length = bounded_length(prefix, 155);
            const size_t name_length   = bounded_length(name, 100);

            if (prefix_length != 0) {
                if (prefix_length + 1 + name_length >= sizeof combined)
                    return fail(error, error_size, "archive path is too long");

                memcpy(combined, prefix, prefix_length);

                combined[prefix_length] = '/';

                memcpy(combined + prefix_length + 1, name, name_length);

                combined[prefix_length + 1 + name_length] = '\0';
            }
            else {
                if (name_length >= sizeof combined)
                    return fail(error, error_size, "archive path is too long");

                memcpy(combined, name, name_length);

                combined[name_length] = '\0';
            }

            if (pkg_path_normalize(combined, entry->path, sizeof entry->path, error,
                                   error_size) != 0)
                return -1;
        }
        else {
            if (pkg_path_normalize(pax_path, entry->path, sizeof entry->path, error,
                                   error_size) != 0)
                return -1;
        }

        switch (type) {
        case '0':
        case '\0':
            entry->type = pkg_tar_file;

            break;
        case '5':
            entry->type = pkg_tar_dir;

            if (size != 0)
                return fail(error, error_size, "directory member with a payload");

            break;
        case '1':
            return fail(error, error_size, "hard links are not supported");
        case '2':
            return fail(error, error_size, "symlinks are not supported");
        case '3':
        case '4':
            return fail(error, error_size, "device nodes are not supported");
        case '6':
            return fail(error, error_size, "FIFOs are not supported");
        default:
            return fail(error, error_size, "unsupported member type");
        }

        unsigned long long mode = 0;

        if (!parse_octal(header + 100, 8, &mode))
            return fail(error, error_size, "invalid member mode");

        if ((mode & 07000ull) != 0)
            return fail(error, error_size, "setuid/setgid/sticky modes are not allowed");

        entry->mode = (unsigned) (mode & 0777ull);
        entry->size = size;

        tar->remaining = size;
        tar->padding = (size % header_size) == 0 ? 0 : header_size - (size % header_size);

        return 1;
    }
}

size_t pkg_tar_read(struct pkg_tar* tar, void* buffer, size_t capacity) {
    size_t wanted = capacity;

    if ((unsigned long long) wanted > tar->remaining)
        wanted = (size_t) tar->remaining;

    if (wanted == 0)
        return 0;

    const size_t got = fread(buffer, 1, wanted, tar->file);

    tar->remaining -= got;

    return got;
}
