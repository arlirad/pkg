#include "tar.h"

#include "path.h"

#include <stdio.h>
#include <string.h>

#define header_size 512u
#define pax_limit 8192u

enum tar_state {
    tar_header,
    tar_data,
    tar_skip,
    tar_pax,
    tar_padding,
    tar_done,
};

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

static unsigned long long padding_for(unsigned long long size) {
    return (size % header_size) == 0 ? 0 : header_size - (size % header_size);
}

/// Apply one PAX extended header to the next entry.  Only `path` is honoured;
/// sparse files are refused because extraction would silently be wrong.
static int parse_pax(const char* buffer, size_t size, char* path, size_t path_capacity,
                     char* error, size_t error_size) {
    if (size == 0 || size > pax_limit)
        return fail(error, error_size, "invalid PAX header size");

    size_t offset = 0;

    while (offset < size) {
        unsigned long long record = 0;
        size_t             digits = 0;

        while (offset + digits < size && buffer[offset + digits] >= '0' &&
               buffer[offset + digits] <= '9') {
            record = record * 10 + (unsigned long long) (buffer[offset + digits] - '0');

            ++digits;
        }

        if (digits == 0 || record == 0 || record > size - offset)
            return fail(error, error_size, "malformed PAX record");

        const char* body = buffer + offset + digits;

        if (*body != ' ')
            return fail(error, error_size, "malformed PAX record");

        ++body;

        // The record must also hold the space, at least one byte of payload
        // and the newline.  Without this the subtraction below wraps.
        if (record <= digits + 2)
            return fail(error, error_size, "malformed PAX record");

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

    return 0;
}

static int emit_entry(struct pkg_tar* tar) {
    if (tar->sink.entry != NULL && tar->sink.entry(tar->sink.context, &tar->entry) != 0)
        return -1;

    if (tar->entry.size == 0) {
        if (tar->sink.end != NULL && tar->sink.end(tar->sink.context) != 0)
            return -1;
    }

    return 0;
}

/// Interpret one complete header block.  Returns 1 when the parser should keep
/// reading headers, 0 at the end-of-archive marker, -1 on a malformed member.
static int parse_header(struct pkg_tar* tar, char* error, size_t error_size) {
    const unsigned char* header = tar->header;

    // A PAX path only applies to the member directly after it.
    char pax_path[PKG_TAR_PATH_MAX];

    memcpy(pax_path, tar->pax_path, sizeof pax_path);

    tar->pax_path[0] = '\0';

    if (all_zero(header, header_size))
        return 0;

    if (!checksum_ok(header))
        return fail(error, error_size, "archive header checksum mismatch");

    unsigned long long size = 0;

    if (!parse_octal(header + 124, 12, &size))
        return fail(error, error_size, "invalid member size");

    const char type = (char) header[156];

    if (type == 'x' || type == 'g') {
        if (type == 'x' && (size == 0 || size > pax_limit))
            return fail(error, error_size, "invalid PAX header size");

        tar->state         = type == 'x' ? tar_pax : tar_skip;
        tar->remaining     = size;
        tar->pax_remaining = size;
        tar->pax_filled    = 0;
        tar->padding       = padding_for(size);

        if (size == 0)
            tar->state = tar->padding == 0 ? tar_header : tar_padding;

        return 1;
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

        if (pkg_path_normalize(combined, tar->entry.path, sizeof tar->entry.path, error,
                               error_size) != 0)
            return -1;
    }
    else {
        if (pkg_path_normalize(pax_path, tar->entry.path, sizeof tar->entry.path, error,
                               error_size) != 0)
            return -1;
    }

    switch (type) {
    case '0':
    case '\0':
        tar->entry.type = pkg_tar_file;

        break;
    case '5':
        tar->entry.type = pkg_tar_dir;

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

    tar->entry.mode = (unsigned) (mode & 0777ull);
    tar->entry.size = size;

    if (emit_entry(tar) != 0)
        return -1;

    tar->state     = size == 0 ? tar_header : tar_data;
    tar->remaining = size;
    tar->padding   = padding_for(size);

    return 1;
}

void pkg_tar_init(struct pkg_tar* tar, const struct pkg_tar_sink* sink) {
    memset(tar, 0, sizeof *tar);

    tar->state = tar_header;

    if (sink != NULL)
        tar->sink = *sink;
}

int pkg_tar_feed(struct pkg_tar* tar, const void* bytes, size_t length, char* error,
                 size_t error_size) {
    const unsigned char* data = bytes;

    if (tar->failed)
        return -1;

    while (length != 0) {
        switch ((enum tar_state) tar->state) {
        case tar_header: {
            size_t wanted = header_size - tar->header_filled;
            if (wanted > length)
                wanted = length;

            memcpy(tar->header + tar->header_filled, data, wanted);

            tar->header_filled += wanted;
            data += wanted;
            length -= wanted;

            if (tar->header_filled != header_size)
                break;

            tar->header_filled = 0;

            const int status = parse_header(tar, error, error_size);

            if (status < 0) {
                tar->failed = 1;

                return -1;
            }

            if (status == 0) {
                tar->state = tar_done;
                tar->ended = 1;
            }

            break;
        }
        case tar_data: {
            size_t chunk = length;

            if ((unsigned long long) chunk > tar->remaining)
                chunk = (size_t) tar->remaining;

            if (chunk != 0) {
                if (tar->sink.data != NULL &&
                    tar->sink.data(tar->sink.context, data, chunk) != 0) {
                    tar->failed = 1;

                    return -1;
                }

                data += chunk;
                length -= chunk;
                tar->remaining -= chunk;
            }

            if (tar->remaining == 0) {
                if (tar->sink.end != NULL && tar->sink.end(tar->sink.context) != 0) {
                    tar->failed = 1;

                    return -1;
                }

                tar->state = tar->padding == 0 ? tar_header : tar_padding;
            }

            break;
        }
        case tar_skip: {
            size_t chunk = length;

            if ((unsigned long long) chunk > tar->remaining)
                chunk = (size_t) tar->remaining;

            data += chunk;
            length -= chunk;
            tar->remaining -= chunk;

            if (tar->remaining == 0)
                tar->state = tar->padding == 0 ? tar_header : tar_padding;

            break;
        }
        case tar_pax: {
            size_t chunk = length;

            if ((unsigned long long) chunk > tar->pax_remaining)
                chunk = (size_t) tar->pax_remaining;

            memcpy(tar->pax + tar->pax_filled, data, chunk);

            tar->pax_filled += chunk;
            data += chunk;
            length -= chunk;
            tar->pax_remaining -= chunk;

            if (tar->pax_remaining == 0) {
                tar->pax[tar->pax_filled] = '\0';

                if (parse_pax(tar->pax, tar->pax_filled, tar->pax_path,
                              sizeof tar->pax_path, error, error_size) != 0) {
                    tar->failed = 1;

                    return -1;
                }

                tar->state = tar->padding == 0 ? tar_header : tar_padding;
            }

            break;
        }
        case tar_padding: {
            size_t chunk = length;

            if ((unsigned long long) chunk > tar->padding)
                chunk = (size_t) tar->padding;

            data += chunk;
            length -= chunk;
            tar->padding -= chunk;

            if (tar->padding == 0)
                tar->state = tar_header;

            break;
        }
        case tar_done:
            // Trailing bytes after the end-of-archive marker carry nothing.
            return 0;
        }
    }

    return 0;
}

int pkg_tar_finish(struct pkg_tar* tar, char* error, size_t error_size) {
    if (tar->failed)
        return fail(error, error_size, "archive parsing failed");

    if (tar->state == tar_done)
        return 0;

    if (tar->state == tar_header && tar->header_filled == 0) {
        tar->ended = 1;

        return 0;
    }

    return fail(error, error_size, "truncated archive");
}

int pkg_tar_ended(const struct pkg_tar* tar) {
    return tar->ended;
}
