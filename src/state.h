#pragma once

#include "manifest.h"

#include <stddef.h>

#define PKG_REPO_MAX 1024

struct pkg_state_package {
    char name[PKG_NAME_MAX];
    char version[PKG_VERSION_TEXT_MAX];
    int explicit;
    int  user_count;
    char users[8][PKG_NAME_MAX];
};

struct pkg_state_file {
    char     path[PKG_PATH_MAX];
    char     package[PKG_NAME_MAX];
    char     sha256[PKG_SHA256_MAX];
    unsigned mode;
    int      config;
};

struct pkg_state {
    int                       schema;
    char                      arch[32];
    char                      repo[PKG_REPO_MAX];
    struct pkg_state_package* packages;
    size_t                    package_count;
    struct pkg_state_file*    files;
    size_t                    file_count;
};

/// Load the installed state.  A missing file is an empty state, not an error;
/// a legacy JSON state at `legacy_path` is read when the database does not
/// exist yet and converted by the next save.
int pkg_state_load(const char* path, const char* legacy_path, struct pkg_state* state,
                   char* error, size_t error_size);

/// Write the state atomically: build `<path>.tmp` as a fresh SQLite database,
/// sync it, then rename over `path`.
int pkg_state_save(const char* path, const struct pkg_state* state, char* error,
                   size_t error_size);

void pkg_state_free(struct pkg_state* state);

struct pkg_state_package*    pkg_state_find(struct pkg_state* state, const char* name);
const struct pkg_state_file* pkg_state_find_file(const struct pkg_state* state,
                                                 const char*             path);
