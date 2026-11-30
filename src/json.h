#pragma once

#include <stddef.h>

enum pkg_json_type {
    pkg_json_null,
    pkg_json_boolean,
    pkg_json_integer,
    pkg_json_string,
    pkg_json_array,
    pkg_json_object,
};

struct pkg_json_value {
    enum pkg_json_type     type;
    int                    boolean;
    long long              integer;
    char*                  text; // string payload, NUL-terminated
    size_t                 text_length;
    struct pkg_json_value* first;      // array element / object member
    struct pkg_json_value* next;       // sibling
    struct pkg_json_value* alloc_next; // the document's allocation list
    char*                  key;        // member name when the parent is an object
};

struct pkg_json {
    struct pkg_json_value* root;
    struct pkg_json_value* first; // allocation list
    struct pkg_json_value* last;
};

/// Parse a document.  Duplicate object keys are an error (the prototype's
/// indexes and manifests must not be ambiguous), as are trailing bytes.
/// Returns 0 on success; on failure returns -1 with `error` set.
int pkg_json_parse(const char* text, size_t length, struct pkg_json* document,
                   char* error, size_t error_size);

void pkg_json_free(struct pkg_json* document);

/// Object member by name, or NULL.
const struct pkg_json_value* pkg_json_member(const struct pkg_json_value* object,
                                             const char*                  key);

/// Array element by position, or NULL.
const struct pkg_json_value* pkg_json_at(const struct pkg_json_value* array,
                                         size_t                       index);

size_t pkg_json_count(const struct pkg_json_value* array_or_object);

/// Type-checked accessors: NULL when the value has another type.
const char*                  pkg_json_as_string(const struct pkg_json_value* value);
const struct pkg_json_value* pkg_json_as_boolean(const struct pkg_json_value* value);
const struct pkg_json_value* pkg_json_as_integer(const struct pkg_json_value* value);
