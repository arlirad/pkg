#include "manifest.h"

#include "constraint.h"
#include "json.h"
#include "path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static int valid_sha256(const char* text) {
    if (text == NULL || strlen(text) != 64)
        return 0;

    for (size_t index = 0; index < 64; ++index) {
        const char value = text[index];

        if (!((value >= '0' && value <= '9') || (value >= 'a' && value <= 'f')))
            return 0;
    }

    return 1;
}

static int append_file(struct pkg_manifest* manifest, struct pkg_manifest_file* file) {
    struct pkg_manifest_file* grown =
        realloc(manifest->files, (manifest->file_count + 1) * sizeof *grown);
    if (grown == NULL)
        return -1;

    manifest->files                         = grown;
    manifest->files[manifest->file_count++] = *file;

    return 0;
}

static int append_dependency(struct pkg_manifest*         manifest,
                             const struct pkg_dependency* dep) {
    struct pkg_dependency* grown =
        realloc(manifest->dependencies, (manifest->dependency_count + 1) * sizeof *grown);
    if (grown == NULL)
        return -1;

    manifest->dependencies                               = grown;
    manifest->dependencies[manifest->dependency_count++] = *dep;

    return 0;
}

static int parse_dependencies(const struct pkg_json_value* list,
                              struct pkg_manifest* manifest, char* error,
                              size_t error_size) {
    if (list == NULL)
        return 0;

    if (list->type != pkg_json_array)
        return fail(error, error_size, "dependencies must be an array");

    for (const struct pkg_json_value* entry = list->first; entry != NULL;
         entry                              = entry->next) {
        if (entry->type != pkg_json_object)
            return fail(error, error_size, "each dependency must be an object");

        const char* name = pkg_json_as_string(pkg_json_member(entry, "name"));

        if (name == NULL || strcmp(name, "") == 0)
            return fail(error, error_size, "dependency without a name");

        char message[128];

        if (!pkg_valid_name(name)) {
            snprintf(message, sizeof message, "invalid dependency name '%s'", name);

            return fail(error, error_size, message);
        }

        struct pkg_dependency dependency = {0};

        if (copy_text(dependency.name, sizeof dependency.name, name) != 0)
            return fail(error, error_size, "dependency name is too long");

        const struct pkg_json_value* constraint = pkg_json_member(entry, "constraint");
        if (constraint != NULL) {
            const char* text = pkg_json_as_string(constraint);
            if (text == NULL)
                return fail(error, error_size, "dependency constraint must be a string");

            struct pkg_constraint parsed;

            // An empty constraint means "any version", same as omitting it.
            if (text[0] != '\0' && !pkg_constraint_parse(text, &parsed))
                return fail(error, error_size, "invalid dependency constraint");

            if (copy_text(dependency.constraint, sizeof dependency.constraint, text) != 0)
                return fail(error, error_size, "dependency constraint is too long");
        }

        if (append_dependency(manifest, &dependency) != 0)
            return fail(error, error_size, "out of memory");
    }

    return 0;
}

static int parse_users(const struct pkg_json_value* list, struct pkg_manifest* manifest,
                       char* error, size_t error_size) {
    if (list == NULL)
        return 0;

    if (list->type != pkg_json_array)
        return fail(error, error_size, "users must be an array");

    for (const struct pkg_json_value* entry = list->first; entry != NULL;
         entry                              = entry->next) {
        if (entry->type != pkg_json_object)
            return fail(error, error_size, "each user must be an object");

        const char* name = pkg_json_as_string(pkg_json_member(entry, "name"));

        if (name == NULL || !pkg_valid_name(name))
            return fail(error, error_size, "invalid user name");

        struct pkg_manifest_user user = {0};

        if (copy_text(user.name, sizeof user.name, name) != 0)
            return fail(error, error_size, "user name is too long");

        const char* group = pkg_json_as_string(pkg_json_member(entry, "group"));

        if (group != NULL && copy_text(user.group, sizeof user.group, group) != 0)
            return fail(error, error_size, "user group is too long");

        const char* home = pkg_json_as_string(pkg_json_member(entry, "home"));

        if (home != NULL && copy_text(user.home, sizeof user.home, home) != 0)
            return fail(error, error_size, "user home is too long");

        const char* shell = pkg_json_as_string(pkg_json_member(entry, "shell"));

        if (shell != NULL && copy_text(user.shell, sizeof user.shell, shell) != 0)
            return fail(error, error_size, "user shell is too long");

        const struct pkg_json_value* system =
            pkg_json_as_boolean(pkg_json_member(entry, "system"));

        user.system = system != NULL && system->boolean;

        struct pkg_manifest_user* grown =
            realloc(manifest->users, (manifest->user_count + 1) * sizeof *grown);

        if (grown == NULL)
            return fail(error, error_size, "out of memory");

        manifest->users                         = grown;
        manifest->users[manifest->user_count++] = user;
    }

    return 0;
}

int pkg_manifest_parse(const char* text, size_t length, struct pkg_manifest* out,
                       char* error, size_t error_size) {
    memset(out, 0, sizeof *out);

    struct pkg_json document;

    if (pkg_json_parse(text, length, &document, error, error_size) != 0)
        return -1;

    const struct pkg_json_value* root = document.root;

    if (root == NULL || root->type != pkg_json_object) {
        pkg_json_free(&document);

        return fail(error, error_size, "manifest root must be an object");
    }

    const struct pkg_json_value* schema =
        pkg_json_as_integer(pkg_json_member(root, "schema"));
    const struct pkg_json_value* schema2 =
        pkg_json_as_integer(pkg_json_member(root, "format_schema"));

    const struct pkg_json_value* chosen = schema2 != NULL ? schema2 : schema;

    if (chosen == NULL || chosen->integer != 2) {
        pkg_json_free(&document);

        return fail(error, error_size, "unsupported manifest schema (expected 2)");
    }

    out->schema = 2;

    const char* name = pkg_json_as_string(pkg_json_member(root, "name"));

    if (name == NULL || !pkg_valid_name(name)) {
        pkg_json_free(&document);

        return fail(error, error_size, "invalid or missing package name");
    }

    if (copy_text(out->name, sizeof out->name, name) != 0) {
        pkg_json_free(&document);

        return fail(error, error_size, "package name is too long");
    }

    const char* version = pkg_json_as_string(pkg_json_member(root, "version"));

    struct pkg_version parsed_version;

    if (version == NULL || !pkg_version_parse(version, &parsed_version)) {
        pkg_json_free(&document);

        return fail(error, error_size, "invalid or missing package version");
    }

    if (copy_text(out->version, sizeof out->version, version) != 0) {
        pkg_json_free(&document);

        return fail(error, error_size, "package version is too long");
    }

    const char* summary = pkg_json_as_string(pkg_json_member(root, "summary"));
    if (summary != NULL)
        copy_text(out->summary, sizeof out->summary, summary);

    const char* license = pkg_json_as_string(pkg_json_member(root, "license"));
    if (license != NULL)
        copy_text(out->license, sizeof out->license, license);

    const struct pkg_json_value* installed =
        pkg_json_as_integer(pkg_json_member(root, "installed_size"));

    if (installed != NULL && installed->integer >= 0)
        out->installed_size = (unsigned long long) installed->integer;

    const struct pkg_json_value* files = pkg_json_member(root, "files");

    if (files == NULL || files->type != pkg_json_array) {
        pkg_json_free(&document);

        return fail(error, error_size, "manifest without a files array");
    }

    for (const struct pkg_json_value* entry = files->first; entry != NULL;
         entry                              = entry->next) {
        if (entry->type != pkg_json_object) {
            pkg_json_free(&document);
            pkg_manifest_free(out);

            return fail(error, error_size, "each file entry must be an object");
        }

        const char* path   = pkg_json_as_string(pkg_json_member(entry, "path"));
        const char* kind   = pkg_json_as_string(pkg_json_member(entry, "type"));
        const char* digest = pkg_json_as_string(pkg_json_member(entry, "sha256"));
        const struct pkg_json_value* mode =
            pkg_json_as_integer(pkg_json_member(entry, "mode"));
        const struct pkg_json_value* size =
            pkg_json_as_integer(pkg_json_member(entry, "size"));
        const struct pkg_json_value* config =
            pkg_json_as_boolean(pkg_json_member(entry, "config"));

        if (path == NULL || kind == NULL || digest == NULL || mode == NULL ||
            size == NULL) {
            pkg_json_free(&document);
            pkg_manifest_free(out);

            return fail(error, error_size, "incomplete file entry");
        }

        struct pkg_manifest_file file = {0};

        if (pkg_path_normalize(path, file.path, sizeof file.path, error, error_size) !=
            0) {
            pkg_json_free(&document);
            pkg_manifest_free(out);

            return -1;
        }

        if (strcmp(kind, "file") == 0) {
            file.is_dir = 0;
        }
        else if (strcmp(kind, "dir") == 0) {
            file.is_dir = 1;
        }
        else {
            pkg_json_free(&document);
            pkg_manifest_free(out);

            return fail(error, error_size, "file type must be 'file' or 'dir'");
        }

        if (mode->integer < 0 || mode->integer > 0777) {
            pkg_json_free(&document);
            pkg_manifest_free(out);

            return fail(error, error_size, "file mode must be 0..0777");
        }

        file.mode = (unsigned) mode->integer;

        if (size->integer < 0) {
            pkg_json_free(&document);
            pkg_manifest_free(out);

            return fail(error, error_size, "file size must not be negative");
        }

        file.size = (unsigned long long) size->integer;

        if (file.is_dir && file.size != 0) {
            pkg_json_free(&document);
            pkg_manifest_free(out);

            return fail(error, error_size, "directory entries have no payload");
        }

        if (!valid_sha256(digest)) {
            pkg_json_free(&document);
            pkg_manifest_free(out);

            return fail(error, error_size,
                        "file digest must be 64 lowercase hex characters");
        }

        memcpy(file.sha256, digest, sizeof file.sha256);

        if (config != NULL && config->boolean) {
            if (strncmp(file.path, "etc/", 4) != 0) {
                pkg_json_free(&document);
                pkg_manifest_free(out);

                return fail(error, error_size,
                            "only paths under etc/ may be configuration files");
            }

            file.is_config = 1;
        }

        for (size_t index = 0; index < out->file_count; ++index) {
            if (strcmp(out->files[index].path, file.path) == 0) {
                pkg_json_free(&document);
                pkg_manifest_free(out);

                return fail(error, error_size, "duplicate path in the manifest");
            }
        }

        if (append_file(out, &file) != 0) {
            pkg_json_free(&document);
            pkg_manifest_free(out);

            return fail(error, error_size, "out of memory");
        }
    }

    const int status =
        parse_dependencies(pkg_json_member(root, "dependencies"), out, error,
                           error_size) == 0
            ? parse_users(pkg_json_member(root, "users"), out, error, error_size)
            : -1;

    pkg_json_free(&document);

    if (status != 0) {
        pkg_manifest_free(out);

        return -1;
    }

    return 0;
}

void pkg_manifest_free(struct pkg_manifest* manifest) {
    free(manifest->files);
    free(manifest->dependencies);
    free(manifest->users);

    manifest->files            = NULL;
    manifest->file_count       = 0;
    manifest->dependencies     = NULL;
    manifest->dependency_count = 0;
    manifest->users            = NULL;
    manifest->user_count       = 0;
}
