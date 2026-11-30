#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define max_depth 64
#define max_values 200000

struct parser {
    const char*      begin;
    const char*      cursor;
    const char*      end;
    struct pkg_json* document;
    size_t           values;
    int              depth;
    char*            error;
    size_t           error_size;
};

static int fail_at(struct parser* parser, const char* text, const char* position) {
    if (parser->error != NULL && parser->error_size != 0)
        snprintf(parser->error, parser->error_size, "%s at offset %zu", text,
                 (size_t) (position - parser->begin));

    return -1;
}

static int fail(struct parser* parser, const char* text) {
    return fail_at(parser, text, parser->cursor);
}

static void skip_space(struct parser* parser) {
    while (parser->cursor < parser->end &&
           (*parser->cursor == ' ' || *parser->cursor == '\t' ||
            *parser->cursor == '\n' || *parser->cursor == '\r')) {
        ++parser->cursor;
    }
}

static struct pkg_json_value* allocate(struct parser* parser) {
    if (parser->values == max_values)
        return NULL;

    struct pkg_json_value* value = calloc(1, sizeof *value);
    if (value == NULL)
        return NULL;

    if (parser->document->first == NULL)
        parser->document->first = value;
    else
        parser->document->last->alloc_next = value;

    parser->document->last = value;

    ++parser->values;

    return value;
}

static int parse_value(struct parser* parser, struct pkg_json_value** out);

static int hex_digit(char value) {
    if (value >= '0' && value <= '9')
        return value - '0';

    if (value >= 'a' && value <= 'f')
        return value - 'a' + 10;

    if (value >= 'A' && value <= 'F')
        return value - 'A' + 10;

    return -1;
}

static int append_utf8(char* out, size_t* used, unsigned codepoint) {
    if (codepoint < 0x80) {
        out[(*used)++] = (char) codepoint;

        return 0;
    }

    if (codepoint < 0x800) {
        out[(*used)++] = (char) (0xc0 | (codepoint >> 6));
        out[(*used)++] = (char) (0x80 | (codepoint & 0x3f));

        return 0;
    }

    if (codepoint < 0x10000) {
        out[(*used)++] = (char) (0xe0 | (codepoint >> 12));
        out[(*used)++] = (char) (0x80 | ((codepoint >> 6) & 0x3f));
        out[(*used)++] = (char) (0x80 | (codepoint & 0x3f));

        return 0;
    }

    out[(*used)++] = (char) (0xf0 | (codepoint >> 18));
    out[(*used)++] = (char) (0x80 | ((codepoint >> 12) & 0x3f));
    out[(*used)++] = (char) (0x80 | ((codepoint >> 6) & 0x3f));
    out[(*used)++] = (char) (0x80 | (codepoint & 0x3f));

    return 0;
}

static int parse_string(struct parser* parser, char** out, size_t* out_length) {
    const char* start = parser->cursor;

    if (parser->cursor == parser->end || *parser->cursor != '"')
        return fail_at(parser, "expected a string", start);

    ++parser->cursor;

    // Worst case is one byte per input byte; escapes only shrink.
    size_t capacity = 0;

    const char* probe = parser->cursor;

    while (probe < parser->end && *probe != '"') {
        ++capacity;
        ++probe;
    }

    char* buffer = malloc(capacity + 1);

    size_t used = 0;

    if (buffer == NULL)
        return fail(parser, "out of memory");

    for (;;) {
        if (parser->cursor == parser->end) {
            free(buffer);

            return fail_at(parser, "unterminated string", start);
        }

        const char value = *parser->cursor++;
        if (value == '"')
            break;

        if ((unsigned char) value < 0x20) {
            free(buffer);

            return fail_at(parser, "control character in a string", start);
        }

        if (value != '\\') {
            buffer[used++] = value;

            continue;
        }

        if (parser->cursor == parser->end) {
            free(buffer);

            return fail_at(parser, "unterminated escape", start);
        }

        const char escape = *parser->cursor++;

        switch (escape) {
        case '"':
        case '\\':
        case '/':
            buffer[used++] = escape;

            break;
        case 'b':
            buffer[used++] = '\b';

            break;
        case 'f':
            buffer[used++] = '\f';

            break;
        case 'n':
            buffer[used++] = '\n';

            break;
        case 'r':
            buffer[used++] = '\r';

            break;
        case 't':
            buffer[used++] = '\t';

            break;
        case 'u': {
            unsigned codepoint = 0;

            for (int index = 0; index < 4; ++index) {
                if (parser->cursor == parser->end) {
                    free(buffer);

                    return fail_at(parser, "truncated \\u escape", start);
                }

                const int digit = hex_digit(*parser->cursor++);
                if (digit < 0) {
                    free(buffer);

                    return fail_at(parser, "invalid \\u escape", start);
                }

                codepoint = codepoint * 16 + (unsigned) digit;
            }

            if (codepoint >= 0xd800 && codepoint <= 0xdfff) {
                free(buffer);

                return fail_at(parser, "surrogate escapes are not supported", start);
            }

            append_utf8(buffer, &used, codepoint);

            break;
        }
        default:
            free(buffer);

            return fail_at(parser, "invalid escape", start);
        }
    }

    buffer[used] = '\0';

    *out        = buffer;
    *out_length = used;

    return 0;
}

static int parse_integer(struct parser* parser, long long* out) {
    const char* start = parser->cursor;

    int negative = 0;

    if (parser->cursor < parser->end && *parser->cursor == '-') {
        negative = 1;

        ++parser->cursor;
    }

    if (parser->cursor == parser->end || *parser->cursor < '0' || *parser->cursor > '9')
        return fail_at(parser, "expected a number", start);

    if (*parser->cursor == '0' && parser->cursor + 1 < parser->end &&
        parser->cursor[1] >= '0' && parser->cursor[1] <= '9')
        return fail_at(parser, "leading zero in a number", start);

    long long value = 0;

    while (parser->cursor < parser->end && *parser->cursor >= '0' &&
           *parser->cursor <= '9') {
        if (value > (long long) (~0ull >> 2))
            return fail_at(parser, "number out of range", start);

        value = value * 10 + (*parser->cursor - '0');

        ++parser->cursor;
    }

    if (parser->cursor < parser->end &&
        (*parser->cursor == '.' || *parser->cursor == 'e' || *parser->cursor == 'E'))
        return fail_at(parser, "fractional numbers are not supported", start);

    *out = negative ? -value : value;

    return 0;
}

static int parse_object(struct parser* parser, struct pkg_json_value* value) {
    if (++parser->depth > max_depth)
        return fail(parser, "document is nested too deeply");

    value->type = pkg_json_object;

    ++parser->cursor; // '{'
    skip_space(parser);

    if (parser->cursor < parser->end && *parser->cursor == '}') {
        ++parser->cursor;
        --parser->depth;

        return 0;
    }

    for (;;) {
        skip_space(parser);

        const char* key_start = parser->cursor;

        char* key = NULL;

        size_t key_length = 0;

        if (parse_string(parser, &key, &key_length) != 0)
            return -1;

        for (struct pkg_json_value* existing = value->first; existing != NULL;
             existing                        = existing->next) {
            if (strcmp(existing->key, key) == 0) {
                free(key);

                return fail_at(parser, "duplicate object key", key_start);
            }
        }

        skip_space(parser);

        if (parser->cursor == parser->end || *parser->cursor != ':') {
            free(key);

            return fail_at(parser, "expected ':'", key_start);
        }

        ++parser->cursor;

        struct pkg_json_value* member = NULL;

        if (parse_value(parser, &member) != 0) {
            free(key);

            return -1;
        }

        member->key = key;

        if (value->first == NULL) {
            value->first = member;
        }
        else {
            struct pkg_json_value* tail = value->first;

            while (tail->next != NULL) {
                tail = tail->next;
            }

            tail->next = member;
        }

        skip_space(parser);

        if (parser->cursor == parser->end)
            return fail_at(parser, "unterminated object", key_start);

        if (*parser->cursor == ',') {
            ++parser->cursor;

            continue;
        }

        if (*parser->cursor == '}') {
            ++parser->cursor;
            --parser->depth;

            return 0;
        }

        return fail_at(parser, "expected ',' or '}'", key_start);
    }
}

static int parse_array(struct parser* parser, struct pkg_json_value* value) {
    if (++parser->depth > max_depth)
        return fail(parser, "document is nested too deeply");

    value->type = pkg_json_array;

    ++parser->cursor; // '['
    skip_space(parser);

    if (parser->cursor < parser->end && *parser->cursor == ']') {
        ++parser->cursor;
        --parser->depth;

        return 0;
    }

    for (;;) {
        struct pkg_json_value* element = NULL;

        if (parse_value(parser, &element) != 0)
            return -1;

        if (value->first == NULL) {
            value->first = element;
        }
        else {
            struct pkg_json_value* tail = value->first;

            while (tail->next != NULL) {
                tail = tail->next;
            }

            tail->next = element;
        }

        skip_space(parser);

        if (parser->cursor == parser->end)
            return fail(parser, "unterminated array");

        if (*parser->cursor == ',') {
            ++parser->cursor;

            continue;
        }

        if (*parser->cursor == ']') {
            ++parser->cursor;
            --parser->depth;

            return 0;
        }

        return fail(parser, "expected ',' or ']'");
    }
}

static int parse_value(struct parser* parser, struct pkg_json_value** out) {
    skip_space(parser);

    const char* start = parser->cursor;

    if (parser->cursor == parser->end)
        return fail_at(parser, "unexpected end of document", start);

    struct pkg_json_value* value = allocate(parser);
    if (value == NULL)
        return fail(parser, "out of memory");

    *out = value;

    switch (*parser->cursor) {
    case '{':
        return parse_object(parser, value);
    case '[':
        return parse_array(parser, value);
    case '"':
        value->type = pkg_json_string;

        return parse_string(parser, &value->text, &value->text_length);
    case 't':
        if ((size_t) (parser->end - parser->cursor) >= 4 &&
            memcmp(parser->cursor, "true", 4) == 0) {
            parser->cursor += 4;
            value->type    = pkg_json_boolean;
            value->boolean = 1;

            return 0;
        }

        return fail_at(parser, "invalid literal", start);
    case 'f':
        if ((size_t) (parser->end - parser->cursor) >= 5 &&
            memcmp(parser->cursor, "false", 5) == 0) {
            parser->cursor += 5;
            value->type = pkg_json_boolean;

            return 0;
        }

        return fail_at(parser, "invalid literal", start);
    case 'n':
        if ((size_t) (parser->end - parser->cursor) >= 4 &&
            memcmp(parser->cursor, "null", 4) == 0) {
            parser->cursor += 4;
            value->type = pkg_json_null;

            return 0;
        }

        return fail_at(parser, "invalid literal", start);
    default:
        value->type = pkg_json_integer;

        return parse_integer(parser, &value->integer);
    }
}

int pkg_json_parse(const char* text, size_t length, struct pkg_json* document,
                   char* error, size_t error_size) {
    struct parser parser = {0};

    parser.begin      = text;
    parser.cursor     = text;
    parser.end        = text + length;
    parser.document   = document;
    parser.error      = error;
    parser.error_size = error_size;

    document->root  = NULL;
    document->first = NULL;
    document->last  = NULL;

    if (parse_value(&parser, &document->root) != 0) {
        pkg_json_free(document);

        return -1;
    }

    skip_space(&parser);

    if (parser.cursor != parser.end) {
        fail(&parser, "trailing data after the document");
        pkg_json_free(document);

        return -1;
    }

    return 0;
}

void pkg_json_free(struct pkg_json* document) {
    struct pkg_json_value* value = document->first;

    while (value != NULL) {
        struct pkg_json_value* next = value->alloc_next;

        free(value->text);
        free(value->key);
        free(value);

        value = next;
    }

    document->root  = NULL;
    document->first = NULL;
    document->last  = NULL;
}

const struct pkg_json_value* pkg_json_member(const struct pkg_json_value* object,
                                             const char*                  key) {
    if (object == NULL || object->type != pkg_json_object)
        return NULL;

    for (const struct pkg_json_value* member = object->first; member != NULL;
         member                              = member->next) {
        if (member->key != NULL && strcmp(member->key, key) == 0)
            return member;
    }

    return NULL;
}

const struct pkg_json_value* pkg_json_at(const struct pkg_json_value* array,
                                         size_t                       index) {
    if (array == NULL || array->type != pkg_json_array)
        return NULL;

    const struct pkg_json_value* element = array->first;

    while (element != NULL && index != 0) {
        element = element->next;

        --index;
    }

    return element;
}

size_t pkg_json_count(const struct pkg_json_value* value) {
    if (value == NULL ||
        (value->type != pkg_json_array && value->type != pkg_json_object))
        return 0;

    size_t count = 0;

    for (const struct pkg_json_value* member = value->first; member != NULL;
         member                              = member->next) {
        ++count;
    }

    return count;
}

const char* pkg_json_as_string(const struct pkg_json_value* value) {
    return value != NULL && value->type == pkg_json_string ? value->text : NULL;
}

const struct pkg_json_value* pkg_json_as_boolean(const struct pkg_json_value* value) {
    return value != NULL && value->type == pkg_json_boolean ? value : NULL;
}

const struct pkg_json_value* pkg_json_as_integer(const struct pkg_json_value* value) {
    return value != NULL && value->type == pkg_json_integer ? value : NULL;
}
