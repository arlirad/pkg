// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Arlirad

#include "accounts.h"

#include "store.h"
#include <sys/stat.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ACCOUNT_NAME_MAX 32
#define ACCOUNT_SYSTEM_ID_MIN 100
#define ACCOUNT_SYSTEM_ID_MAX 999
#define ACCOUNT_USER_ID_MIN 1000
#define ACCOUNT_USER_ID_MAX 60000

static int fail(char* error, size_t error_size, const char* message, const char* detail) {
    if (detail != NULL)
        snprintf(error, error_size, "%s: %s", message, detail);
    else
        snprintf(error, error_size, "%s", message);

    return -1;
}

static char* read_text(const char* path) {
    FILE* file = fopen(path, "r");
    if (file == NULL)
        return NULL;

    size_t capacity = 4096;
    size_t length   = 0;

    char* buffer = malloc(capacity);

    if (buffer == NULL) {
        fclose(file);

        return NULL;
    }

    for (;;) {
        if (length + 4096 + 1 > capacity) {
            capacity *= 2;

            char* grown = realloc(buffer, capacity);

            if (grown == NULL) {
                free(buffer);
                fclose(file);

                return NULL;
            }

            buffer = grown;
        }

        const size_t got = fread(buffer + length, 1, 4096, file);

        length += got;

        if (got == 0)
            break;
    }

    fclose(file);

    buffer[length] = '\0';

    return buffer;
}

/// Return the colon-separated field at `index` of `line`, or NULL when the
/// line ends first.  The returned span is not NUL terminated.
static int field_span(const char* line, const char* end, size_t index, const char** field,
                      size_t* length) {
    const char* cursor = line;

    for (size_t current = 0; current <= index; ++current) {
        const char* stop = cursor;

        while (stop < end && *stop != ':') {
            ++stop;
        }

        if (current == index) {
            *field  = cursor;
            *length = (size_t) (stop - cursor);

            return 1;
        }

        if (stop >= end)
            return 0;

        cursor = stop + 1;
    }

    return 0;
}

static int parse_unsigned(const char* field, size_t length, unsigned* value) {
    if (length == 0)
        return 0;

    unsigned parsed = 0;

    for (size_t index = 0; index < length; ++index) {
        const char character = field[index];

        if (character < '0' || character > '9')
            return 0;

        parsed = parsed * 10 + (unsigned) (character - '0');
        if (parsed > 65535)
            return 0;
    }

    *value = parsed;

    return 1;
}

/// Find `name` in a passwd/group file and copy the id at `id_field`.
static int find_id(const char* content, const char* name, size_t id_field, unsigned* id) {
    if (content == NULL)
        return 0;

    const size_t name_length = strlen(name);

    const char* line = content;

    while (*line != '\0') {
        const char* end = strchr(line, '\n');
        if (end == NULL)
            end = line + strlen(line);

        const char* field = NULL;

        size_t length = 0;

        if (field_span(line, end, 0, &field, &length) && length == name_length &&
            strncmp(field, name, length) == 0 &&
            field_span(line, end, id_field, &field, &length) &&
            parse_unsigned(field, length, id))
            return 1;

        line = *end == '\n' ? end + 1 : end;
    }

    return 0;
}

static void mark_ids(const char* content, size_t id_field, char* used) {
    if (content == NULL)
        return;

    const char* line = content;

    while (*line != '\0') {
        const char* end = strchr(line, '\n');
        if (end == NULL)
            end = line + strlen(line);

        const char* field = NULL;

        size_t   length = 0;
        unsigned id     = 0;

        if (field_span(line, end, id_field, &field, &length) &&
            parse_unsigned(field, length, &id))
            used[id] = 1;

        line = *end == '\n' ? end + 1 : end;
    }
}

static unsigned allocate_id(const char* used, unsigned minimum, unsigned maximum) {
    for (unsigned id = minimum; id <= maximum; ++id) {
        if (!used[id])
            return id;
    }

    return 0;
}

/// Rewrite `path` with `line` appended, keeping the file mode.  A missing file
/// is created with mode 0644.
static int append_line(const char* path, const char* line, char* error,
                       size_t error_size) {
    char* content = read_text(path);

    const char* existing = content != NULL ? content : "";

    const size_t length     = strlen(existing);
    const int    needs_line = length != 0 && existing[length - 1] != '\n';

    const size_t total = length + (needs_line ? 1 : 0) + strlen(line) + 2;

    char* updated = malloc(total);

    if (updated == NULL) {
        free(content);

        return fail(error, error_size, "out of memory", NULL);
    }

    snprintf(updated, total, "%s%s%s\n", existing, needs_line ? "\n" : "", line);

    char temporary[512];

    snprintf(temporary, sizeof temporary, "%s.pkg-new", path);

    FILE* output = fopen(temporary, "w");
    if (output == NULL) {
        free(updated);
        free(content);

        return fail(error, error_size, "cannot write", path);
    }

    const int written = fputs(updated, output);

    free(updated);
    free(content);

    if (written < 0 || fclose(output) != 0) {
        remove(temporary);

        return fail(error, error_size, "cannot write", path);
    }

    if (chmod(temporary, 0644) != 0 || rename(temporary, path) != 0) {
        remove(temporary);

        return fail(error, error_size, "cannot replace", path);
    }

    return 0;
}

static int valid_name(const char* name) {
    const size_t length = strlen(name);

    if (length == 0 || length >= ACCOUNT_NAME_MAX)
        return 0;

    if (!(name[0] >= 'a' && name[0] <= 'z') && name[0] != '_')
        return 0;

    for (size_t index = 1; index < length; ++index) {
        const char character = name[index];

        const int allowed = (character >= 'a' && character <= 'z') ||
                            (character >= '0' && character <= '9') || character == '_' ||
                            character == '-';

        if (!allowed)
            return 0;
    }

    return 1;
}

static int valid_path(const char* path) {
    if (path[0] != '/')
        return 0;

    return strchr(path, ':') == NULL && strchr(path, '\n') == NULL;
}

static int ensure_group(const char* root, const char* name, const char* content,
                        unsigned* gid, char* error, size_t error_size) {
    if (find_id(content, name, 2, gid))
        return 0;

    char used[65536] = {0};

    mark_ids(content, 2, used);

    const unsigned allocated =
        allocate_id(used, ACCOUNT_SYSTEM_ID_MIN, ACCOUNT_SYSTEM_ID_MAX);
    if (allocated == 0)
        return fail(error, error_size, "no free system group id for", name);

    char path[512];
    char line[128];

    snprintf(path, sizeof path, "%s/etc/group", root);
    snprintf(line, sizeof line, "%s:x:%u:", name, allocated);

    if (append_line(path, line, error, error_size) != 0)
        return -1;

    *gid = allocated;

    return 0;
}

static int ensure_user(const char* root, const struct pkg_manifest_user* user,
                       unsigned gid, const char* content, char* error,
                       size_t error_size) {
    unsigned existing = 0;

    if (find_id(content, user->name, 2, &existing))
        return 0;

    char used[65536] = {0};

    mark_ids(content, 2, used);

    const unsigned minimum = user->system ? ACCOUNT_SYSTEM_ID_MIN : ACCOUNT_USER_ID_MIN;
    const unsigned maximum = user->system ? ACCOUNT_SYSTEM_ID_MAX : ACCOUNT_USER_ID_MAX;

    const unsigned allocated = allocate_id(used, minimum, maximum);

    if (allocated == 0)
        return fail(error, error_size, "no free user id for", user->name);

    char path[512];
    char line[512];

    snprintf(path, sizeof path, "%s/etc/passwd", root);
    snprintf(line, sizeof line, "%s:x:%u:%u:%s:%s:%s", user->name, allocated, gid,
             user->name, user->home, user->shell);

    if (append_line(path, line, error, error_size) != 0)
        return -1;

    // sshd refuses a home it cannot own and wants /var/empty to exist, so the
    // account contract includes creating the directory.
    if (user->home[0] == '/' && strcmp(user->home, "/") != 0) {
        char home[512];

        snprintf(home, sizeof home, "%s%s", root, user->home);

        if (pkg_store_mkdirs(home, error, error_size) != 0)
            return -1;
    }

    return 0;
}

int pkg_accounts_apply(const char* root, const struct pkg_manifest* manifest, char* error,
                       size_t error_size) {
    if (manifest->user_count == 0)
        return 0;

    for (size_t index = 0; index < manifest->user_count; ++index) {
        const struct pkg_manifest_user* user = &manifest->users[index];

        if (!valid_name(user->name) || !valid_name(user->group))
            return fail(error, error_size, "invalid account name", user->name);

        if (!valid_path(user->home) || !valid_path(user->shell))
            return fail(error, error_size, "account paths must be absolute", user->name);

        char group_path[512];
        char passwd_path[512];

        snprintf(group_path, sizeof group_path, "%s/etc/group", root);
        snprintf(passwd_path, sizeof passwd_path, "%s/etc/passwd", root);

        char* group_content = read_text(group_path);

        unsigned gid = 0;

        const int group_status =
            ensure_group(root, user->group, group_content, &gid, error, error_size);

        free(group_content);

        if (group_status != 0)
            return -1;

        char* passwd_content = read_text(passwd_path);

        const int user_status =
            ensure_user(root, user, gid, passwd_content, error, error_size);

        free(passwd_content);

        if (user_status != 0)
            return -1;
    }

    return 0;
}
