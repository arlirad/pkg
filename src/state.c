#include "state.h"

#include "json.h"
#include "path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fail(char* error, size_t size, const char* text) {
    if (error != NULL && size != 0)
        snprintf(error, size, "%s", text);

    return -1;
}

static int copy_text(char* destination, size_t capacity, const char* source) {
    const size_t length = strlen(source);
    if (length >= capacity)
        return -1;

    memcpy(destination, source, length + 1);

    return 0;
}

void pkg_state_free(struct pkg_state* state) {
    free(state->packages);
    free(state->files);

    memset(state, 0, sizeof *state);
}

struct pkg_state_package* pkg_state_find(struct pkg_state* state, const char* name) {
    for (size_t index = 0; index < state->package_count; ++index) {
        if (strcmp(state->packages[index].name, name) == 0)
            return &state->packages[index];
    }

    return NULL;
}

const struct pkg_state_file* pkg_state_find_file(const struct pkg_state* state,
                                                 const char*             path) {
    for (size_t index = 0; index < state->file_count; ++index) {
        if (strcmp(state->files[index].path, path) == 0)
            return &state->files[index];
    }

    return NULL;
}

int pkg_state_load(const char* path, struct pkg_state* state, char* error,
                   size_t error_size) {
    memset(state, 0, sizeof *state);

    state->schema = 2;

    FILE* file = fopen(path, "rb");
    if (file == NULL)
        return 0; // no state yet

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);

        return fail(error, error_size, "cannot read the installed state");
    }

    const long length = ftell(file);

    if (length < 0 || length > (8 << 20)) {
        fclose(file);

        return fail(error, error_size, "installed state is too large");
    }

    rewind(file);

    char* text = malloc((size_t) length + 1);
    if (text == NULL) {
        fclose(file);

        return fail(error, error_size, "out of memory");
    }

    if (fread(text, 1, (size_t) length, file) != (size_t) length) {
        free(text);
        fclose(file);

        return fail(error, error_size, "cannot read the installed state");
    }

    text[length] = '\0';

    fclose(file);

    struct pkg_json document;

    if (pkg_json_parse(text, (size_t) length, &document, error, error_size) != 0) {
        free(text);

        return -1;
    }

    free(text);

    const struct pkg_json_value* root = document.root;
    const struct pkg_json_value* schema =
        pkg_json_as_integer(pkg_json_member(root, "schema"));

    if (root == NULL || root->type != pkg_json_object || schema == NULL ||
        schema->integer != 2) {
        pkg_json_free(&document);

        return fail(error, error_size, "unsupported installed state schema (expected 2)");
    }

    const char* arch = pkg_json_as_string(pkg_json_member(root, "arch"));
    const char* repo = pkg_json_as_string(pkg_json_member(root, "repo"));

    if (arch != NULL)
        copy_text(state->arch, sizeof state->arch, arch);

    if (repo != NULL)
        copy_text(state->repo, sizeof state->repo, repo);

    const struct pkg_json_value* packages = pkg_json_member(root, "packages");

    if (packages != NULL && packages->type == pkg_json_object) {
        for (const struct pkg_json_value* entry = packages->first; entry != NULL;
             entry                              = entry->next) {
            if (entry->type != pkg_json_object || entry->key == NULL) {
                pkg_json_free(&document);
                pkg_state_free(state);

                return fail(error, error_size,
                            "invalid package entry in the installed state");
            }

            struct pkg_state_package package = {0};

            if (copy_text(package.name, sizeof package.name, entry->key) != 0) {
                pkg_json_free(&document);
                pkg_state_free(state);

                return fail(error, error_size, "package name in the state is too long");
            }

            const char* version = pkg_json_as_string(pkg_json_member(entry, "version"));

            if (version == NULL ||
                copy_text(package.version, sizeof package.version, version) != 0) {
                pkg_json_free(&document);
                pkg_state_free(state);

                return fail(error, error_size, "invalid version in the installed state");
            }

            const struct pkg_json_value* explicit =
                pkg_json_as_boolean(pkg_json_member(entry, "explicit"));

            package.explicit = explicit != NULL && explicit->boolean;

            const struct pkg_json_value* users = pkg_json_member(entry, "users");

            if (users != NULL && users->type == pkg_json_array) {
                for (const struct pkg_json_value* user = users->first; user != NULL;
                     user                              = user->next) {
                    const char* name = pkg_json_as_string(user);

                    if (name == NULL || package.user_count == 8)
                        continue;

                    copy_text(package.users[package.user_count++], PKG_NAME_MAX, name);
                }
            }

            struct pkg_state_package* grown =
                realloc(state->packages, (state->package_count + 1) * sizeof *grown);
            if (grown == NULL) {
                pkg_json_free(&document);
                pkg_state_free(state);

                return fail(error, error_size, "out of memory");
            }

            state->packages                         = grown;
            state->packages[state->package_count++] = package;
        }
    }

    const struct pkg_json_value* files = pkg_json_member(root, "files");

    if (files != NULL && files->type == pkg_json_object) {
        for (const struct pkg_json_value* entry = files->first; entry != NULL;
             entry                              = entry->next) {
            if (entry->type != pkg_json_object || entry->key == NULL) {
                pkg_json_free(&document);
                pkg_state_free(state);

                return fail(error, error_size,
                            "invalid file entry in the installed state");
            }

            struct pkg_state_file record = {0};

            if (pkg_path_normalize(entry->key, record.path, sizeof record.path, error,
                                   error_size) != 0) {
                pkg_json_free(&document);
                pkg_state_free(state);

                return -1;
            }

            const char* package = pkg_json_as_string(pkg_json_member(entry, "package"));
            const char* digest  = pkg_json_as_string(pkg_json_member(entry, "sha256"));
            const struct pkg_json_value* mode =
                pkg_json_as_integer(pkg_json_member(entry, "mode"));

            if (package == NULL || digest == NULL || mode == NULL) {
                pkg_json_free(&document);
                pkg_state_free(state);

                return fail(error, error_size,
                            "incomplete file entry in the installed state");
            }

            copy_text(record.package, sizeof record.package, package);
            copy_text(record.sha256, sizeof record.sha256, digest);

            record.mode = (unsigned) mode->integer;

            const struct pkg_json_value* config =
                pkg_json_as_boolean(pkg_json_member(entry, "config"));

            record.config = config != NULL && config->boolean;

            struct pkg_state_file* grown =
                realloc(state->files, (state->file_count + 1) * sizeof *grown);

            if (grown == NULL) {
                pkg_json_free(&document);
                pkg_state_free(state);

                return fail(error, error_size, "out of memory");
            }

            state->files                      = grown;
            state->files[state->file_count++] = record;
        }
    }

    pkg_json_free(&document);

    return 0;
}

static int write_string(FILE* file, const char* text) {
    if (fputc('"', file) == EOF)
        return -1;

    for (const char* cursor = text; *cursor != '\0'; ++cursor) {
        const unsigned char value = (unsigned char) *cursor;

        if (value == '"' || value == '\\') {
            if (fputc('\\', file) == EOF || fputc(value, file) == EOF)
                return -1;
        }
        else if (value < 0x20) {
            if (fprintf(file, "\\u%04x", value) < 0)
                return -1;
        }
        else if (fputc(value, file) == EOF) {
            return -1;
        }
    }

    return fputc('"', file) == EOF ? -1 : 0;
}

int pkg_state_save(const char* path, const struct pkg_state* state, char* error,
                   size_t error_size) {
    char temporary[PKG_PATH_MAX * 4];

    const int length = snprintf(temporary, sizeof temporary, "%s.tmp", path);

    if (length < 0 || (size_t) length >= sizeof temporary)
        return fail(error, error_size, "state path is too long");

    FILE* file = fopen(temporary, "wb");
    if (file == NULL)
        return fail(error, error_size, "cannot create the installed state");

    int status = 0;

    fputs("{\n  \"schema\": 2,\n", file);

    fputs("  \"arch\": ", file);

    if (write_string(file, state->arch) != 0)
        status = -1;

    fputs(",\n  \"repo\": ", file);

    if (write_string(file, state->repo) != 0)
        status = -1;

    fputs(",\n", file);

    fputs("  \"packages\": {", file);

    for (size_t index = 0; index < state->package_count; ++index) {
        const struct pkg_state_package* package = &state->packages[index];

        fputs(index == 0 ? "\n" : ",\n", file);
        fputs("    ", file);

        if (write_string(file, package->name) != 0)
            status = -1;

        fputs(": {\"version\": ", file);

        if (write_string(file, package->version) != 0)
            status = -1;

        fputs(", \"explicit\": ", file);
        fputs(package->explicit ? "true" : "false", file);

        fputs(", \"users\": [", file);

        for (int user = 0; user < package->user_count; ++user) {
            if (user != 0)
                fputs(", ", file);

            if (write_string(file, package->users[user]) != 0)
                status = -1;
        }

        fputs("]}", file);
    }

    fputs(state->package_count == 0 ? "},\n" : "\n  },\n", file);

    fputs("  \"files\": {", file);

    for (size_t index = 0; index < state->file_count; ++index) {
        const struct pkg_state_file* record = &state->files[index];

        fputs(index == 0 ? "\n" : ",\n", file);
        fputs("    ", file);

        if (write_string(file, record->path) != 0)
            status = -1;

        fputs(": {\"package\": ", file);

        if (write_string(file, record->package) != 0)
            status = -1;

        fputs(", \"sha256\": ", file);

        if (write_string(file, record->sha256) != 0)
            status = -1;

        if (fprintf(file, ", \"mode\": %u, \"config\": %s}", record->mode,
                    record->config ? "true" : "false") < 0)
            status = -1;
    }

    fputs(state->file_count == 0 ? "}\n" : "\n  }\n", file);
    fputs("}\n", file);

    if (status != 0 || fflush(file) != 0) {
        fclose(file);
        remove(temporary);

        return fail(error, error_size, "cannot write the installed state");
    }

    if (fsync(fileno(file)) != 0) {
        fclose(file);
        remove(temporary);

        return fail(error, error_size, "cannot sync the installed state");
    }

    if (fclose(file) != 0) {
        remove(temporary);

        return fail(error, error_size, "cannot close the installed state");
    }

    if (rename(temporary, path) != 0) {
        remove(temporary);

        return fail(error, error_size, "cannot commit the installed state");
    }

    return 0;
}
