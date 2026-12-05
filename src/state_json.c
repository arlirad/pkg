#include "json.h"
#include "path.h"
#include "state.h"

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

int pkg_state_load_json(const char* path, struct pkg_state* state, char* error,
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
