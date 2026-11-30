#include "version.h"

#include "error.h"

#include <string.h>

static int is_digit(char value) {
    return value >= '0' && value <= '9';
}

static int is_alpha(char value) {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}

static int is_identifier_char(char value) {
    return is_digit(value) || is_alpha(value) || value == '-';
}

int pkg_valid_name(const char* value) {
    if (value == NULL || !(is_digit(value[0]) || is_alpha(value[0])))
        return pkg_reject("invalid package name: '%s'", value == NULL ? "" : value);

    for (const char* cursor = value + 1; *cursor != '\0'; ++cursor) {
        if (!is_identifier_char(*cursor) && *cursor != '+' && *cursor != '.' &&
            *cursor != '_')
            return pkg_reject("invalid package name: '%s'", value);
    }

    return 1;
}

/// One `0|[1-9][0-9]*` component; rejects a leading zero and overflow.
static int parse_number(const char** cursor, unsigned* out) {
    const char* value = *cursor;

    if (!is_digit(*value))
        return 0;

    unsigned long number = 0;

    if (*value == '0') {
        ++value;

        if (is_digit(*value))
            return 0;
    }
    else {
        while (is_digit(*value)) {
            number = number * 10 + (unsigned long) (*value - '0');
            if (number > 0xfffffffful)
                return 0;

            ++value;
        }
    }

    *out    = (unsigned) number;
    *cursor = value;

    return 1;
}

/// Validate one dot-separated identifier list (`prerelease` or `build
/// metadata`) and print the prototype's diagnostic for the first bad entry.
static int validate_identifiers(const char* version, const char* label, const char* text,
                                int allow_leading_zeros) {
    const char* cursor = text;

    for (;;) {
        const char* dot = strchr(cursor, '.');

        const size_t length = dot == NULL ? strlen(cursor) : (size_t) (dot - cursor);

        if (length == 0)
            return pkg_reject("invalid version '%s': empty %s identifier", version,
                              label);

        int numeric = 1;

        for (size_t index = 0; index < length; ++index) {
            if (!is_identifier_char(cursor[index]))
                return pkg_reject("invalid version '%s': invalid %s identifier '%.*s' "
                                  "(expected [0-9A-Za-z-]+)",
                                  version, label, (int) length, cursor);

            if (!is_digit(cursor[index]))
                numeric = 0;
        }

        if (numeric && !allow_leading_zeros && length > 1 && cursor[0] == '0')
            return pkg_reject(
                "invalid version '%s': numeric %s identifier '%.*s' must not have "
                "leading zeros",
                version, label, (int) length, cursor);

        if (dot == NULL)
            return 1;

        cursor = dot + 1;
    }
}

static int copy_identifier(char* destination, const char* start, const char* end) {
    const size_t length = (size_t) (end - start);
    if (length >= PKG_VERSION_TEXT_MAX)
        return 0;

    memcpy(destination, start, length);

    destination[length] = '\0';

    return 1;
}

int pkg_version_parse(const char* text, struct pkg_version* out) {
    if (text == NULL || strlen(text) >= PKG_VERSION_TEXT_MAX)
        return pkg_reject("invalid version: '%s'", text == NULL ? "" : text);

    const char* cursor = text;

    if (!parse_number(&cursor, &out->major) || *cursor != '.')
        return pkg_reject("invalid version: '%s'", text);

    ++cursor;

    if (!parse_number(&cursor, &out->minor) || *cursor != '.')
        return pkg_reject("invalid version: '%s'", text);

    ++cursor;

    if (!parse_number(&cursor, &out->patch))
        return pkg_reject("invalid version: '%s'", text);

    out->prerelease[0] = '\0';
    out->build[0]      = '\0';

    const char* prerelease = NULL;
    const char* build      = NULL;

    if (*cursor == '-') {
        prerelease = ++cursor;

        while (*cursor != '\0' && *cursor != '+') {
            ++cursor;
        }
    }

    if (*cursor == '+') {
        build = ++cursor;

        while (*cursor != '\0') {
            ++cursor;
        }
    }

    if (*cursor != '\0')
        return pkg_reject("invalid version: '%s'", text);

    if (prerelease != NULL) {
        const char* end = build != NULL ? build - 1 : cursor;

        char buffer[PKG_VERSION_TEXT_MAX];

        if (!copy_identifier(buffer, prerelease, end))
            return pkg_reject("invalid version: '%s'", text);

        if (!validate_identifiers(text, "prerelease", buffer, 0))
            return 0;

        memcpy(out->prerelease, buffer, strlen(buffer) + 1);
    }

    if (build != NULL) {
        if (!copy_identifier(out->build, build, cursor))
            return pkg_reject("invalid version: '%s'", text);

        if (!validate_identifiers(text, "build metadata", out->build, 1))
            return 0;
    }

    return 1;
}

static int compare_numeric_identifiers(const char* left, size_t left_length,
                                       const char* right, size_t right_length) {
    if (left_length != right_length)
        return left_length < right_length ? -1 : 1;

    const int order = memcmp(left, right, left_length);

    return order < 0 ? -1 : order > 0 ? 1 : 0;
}

/// SemVer 2.0.0 section 11 ordering of two prerelease strings.
static int compare_prerelease(const char* left, const char* right) {
    const char* left_cursor  = left;
    const char* right_cursor = right;

    for (;;) {
        const char* left_dot  = strchr(left_cursor, '.');
        const char* right_dot = strchr(right_cursor, '.');

        const size_t left_length =
            left_dot == NULL ? strlen(left_cursor) : (size_t) (left_dot - left_cursor);
        const size_t right_length = right_dot == NULL
                                        ? strlen(right_cursor)
                                        : (size_t) (right_dot - right_cursor);

        int left_value  = 1;
        int right_value = 1;

        for (size_t index = 0; index < left_length && left_value != 0; ++index) {
            left_value = is_digit(left_cursor[index]);
        }

        for (size_t index = 0; index < right_length && right_value != 0; ++index) {
            right_value = is_digit(right_cursor[index]);
        }

        if (left_value != right_value)
            return left_value ? -1 : 1; // numeric identifiers sort first

        int order;

        if (left_value) {
            order = compare_numeric_identifiers(left_cursor, left_length, right_cursor,
                                                right_length);
        }
        else {
            const size_t common = left_length < right_length ? left_length : right_length;

            order = memcmp(left_cursor, right_cursor, common);

            if (order == 0 && left_length != right_length)
                order = left_length < right_length ? -1 : 1;
            else if (order != 0)
                order = order < 0 ? -1 : 1;
        }

        if (order != 0)
            return order;

        if (left_dot == NULL || right_dot == NULL)
            return left_dot == NULL && right_dot == NULL ? 0 : left_dot == NULL ? -1 : 1;

        left_cursor  = left_dot + 1;
        right_cursor = right_dot + 1;
    }
}

int pkg_version_compare(const struct pkg_version* left, const struct pkg_version* right) {
    if (left->major != right->major)
        return left->major < right->major ? -1 : 1;

    if (left->minor != right->minor)
        return left->minor < right->minor ? -1 : 1;

    if (left->patch != right->patch)
        return left->patch < right->patch ? -1 : 1;

    const int left_has  = left->prerelease[0] != '\0';
    const int right_has = right->prerelease[0] != '\0';

    if (!left_has && !right_has)
        return 0;

    if (!left_has)
        return 1; // a release sorts after any prerelease

    if (!right_has)
        return -1;

    return compare_prerelease(left->prerelease, right->prerelease);
}
