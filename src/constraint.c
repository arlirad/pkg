#include "constraint.h"

#include "error.h"

#include <string.h>

static int is_space(char value) {
    return value == ' ' || value == '\t';
}

static int parse_range(const char* text, const char* start, const char* end,
                       struct pkg_range* out) {
    while (start < end && is_space(*start)) {
        ++start;
    }

    while (end > start && is_space(end[-1])) {
        --end;
    }

    if (start == end)
        return pkg_reject("empty range in '%s'", text);

    enum pkg_operator op = pkg_operator_equal;

    if (end - start >= 2 && start[0] == '>' && start[1] == '=') {
        op = pkg_operator_greater_equal;
        start += 2;
    }
    else if (end - start >= 2 && start[0] == '<' && start[1] == '=') {
        op = pkg_operator_less_equal;
        start += 2;
    }
    else if (start[0] == '>') {
        op = pkg_operator_greater;

        ++start;
    }
    else if (start[0] == '<') {
        op = pkg_operator_less;

        ++start;
    }
    else if (start[0] == '=') {
        op = pkg_operator_equal;

        ++start;
    }
    else if (start[0] < '0' || start[0] > '9') {
        return pkg_reject("invalid constraint operator in '%s'", text);
    }

    while (start < end && is_space(*start)) {
        ++start;
    }

    while (end > start && is_space(end[-1])) {
        --end;
    }

    char version[PKG_VERSION_TEXT_MAX];

    const size_t length = (size_t) (end - start);

    if (length == 0 || length >= sizeof version)
        return pkg_reject("invalid constraint: '%s'", text);

    memcpy(version, start, length);

    version[length] = '\0';

    if (!pkg_version_parse(version, &out->version))
        return 0;

    out->op = op;

    return 1;
}

int pkg_constraint_parse(const char* text, struct pkg_constraint* out) {
    out->count = 0;

    if (text == NULL || text[0] == '\0')
        return pkg_reject("invalid constraint: ''");

    const char* cursor = text;

    for (;;) {
        const char* comma = strchr(cursor, ',');
        const char* end   = comma != NULL ? comma : cursor + strlen(cursor);

        if (out->count == PKG_CONSTRAINT_MAX_RANGES)
            return pkg_reject("constraint has more than %d ranges: '%s'",
                              PKG_CONSTRAINT_MAX_RANGES, text);

        if (!parse_range(text, cursor, end, &out->ranges[out->count]))
            return 0;

        ++out->count;

        if (comma == NULL)
            return 1;

        cursor = comma + 1;
    }
}

int pkg_constraint_satisfied(const struct pkg_constraint* constraint,
                             const struct pkg_version*    version) {
    for (int index = 0; index < constraint->count; ++index) {
        const struct pkg_range* range = &constraint->ranges[index];

        const int order = pkg_version_compare(version, &range->version);

        int satisfied;

        switch (range->op) {
        case pkg_operator_equal:
            satisfied = order == 0;

            break;
        case pkg_operator_greater:
            satisfied = order > 0;

            break;
        case pkg_operator_greater_equal:
            satisfied = order >= 0;

            break;
        case pkg_operator_less:
            satisfied = order < 0;

            break;
        case pkg_operator_less_equal:
            satisfied = order <= 0;

            break;
        default:
            satisfied = 0;

            break;
        }

        if (!satisfied)
            return 0;
    }

    return 1;
}
