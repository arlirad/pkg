#include "path.h"

#include <stdio.h>
#include <string.h>

static int fail(char* error, size_t error_size, const char* text) {
    if (error != NULL && error_size != 0)
        snprintf(error, error_size, "%s", text);

    return -1;
}

int pkg_path_normalize(const char* input, char* out, size_t capacity, char* error,
                       size_t error_size) {
    size_t length = strlen(input);

    while (length > 0 && input[length - 1] == '/') {
        --length;
    }

    if (length == 0)
        return fail(error, error_size, "empty path");

    if (input[0] == '/')
        return fail(error, error_size, "absolute path");

    size_t used = 0;

    for (size_t index = 0; index < length;) {
        size_t end = index;

        while (end < length && input[end] != '/') {
            ++end;
        }

        const size_t segment = end - index;
        if (segment == 0) {
            index = end + 1;

            continue;
        }

        if ((segment == 1 && input[index] == '.') ||
            (segment == 2 && input[index] == '.' && input[index + 1] == '.'))
            return fail(error, error_size, "'.' or '..' path segment");

        for (size_t offset = index; offset < end; ++offset) {
            const unsigned char value = (unsigned char) input[offset];

            if (value == '\\' || value < 0x20 || value == 0x7f)
                return fail(error, error_size, "invalid character in a path");
        }

        if (used != 0) {
            if (used + 1 >= capacity)
                return fail(error, error_size, "path is too long");

            out[used++] = '/';
        }

        if (used + segment >= capacity)
            return fail(error, error_size, "path is too long");

        memcpy(out + used, input + index, segment);

        used += segment;
        index = end + 1;
    }

    out[used] = '\0';

    if (used == 0)
        return fail(error, error_size, "empty path");

    if (strncmp(out, ".pkg", 4) == 0 && (out[4] == '\0' || out[4] == '/'))
        return fail(error, error_size, "the .pkg namespace is reserved");

    if (strncmp(out, "var/pkg.db", 10) == 0 && (out[10] == '\0' || out[10] == '.'))
        return fail(error, error_size, "the package state path is reserved");

    return 0;
}
