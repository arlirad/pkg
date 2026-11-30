#pragma once

#include "version.h"

#include <stddef.h>

#define PKG_NAME_MAX 64
#define PKG_PATH_MAX 256
#define PKG_SHA256_MAX 65

struct pkg_manifest_file {
    char               path[PKG_PATH_MAX];
    int                is_dir;
    int                is_config;
    unsigned           mode;
    unsigned long long size;
    char               sha256[PKG_SHA256_MAX];
};

struct pkg_dependency {
    char name[PKG_NAME_MAX];
    char constraint[PKG_VERSION_TEXT_MAX];
};

struct pkg_manifest_user {
    char name[PKG_NAME_MAX];
    char group[PKG_NAME_MAX];
    char home[PKG_PATH_MAX];
    char shell[PKG_PATH_MAX];
    int  system;
};

struct pkg_manifest {
    int                       schema;
    char                      name[PKG_NAME_MAX];
    char                      version[PKG_VERSION_TEXT_MAX];
    char                      summary[256];
    char                      license[64];
    unsigned long long        installed_size;
    struct pkg_manifest_file* files;
    size_t                    file_count;
    struct pkg_dependency*    dependencies;
    size_t                    dependency_count;
    struct pkg_manifest_user* users;
    size_t                    user_count;
};

/// Parse and validate the `package.json` inside an archive.  `config` is only
/// allowed under `etc/`, modes are masked to 0777, paths are normalized, and
/// duplicate paths are rejected.  Returns 0 on success.
int pkg_manifest_parse(const char* text, size_t length, struct pkg_manifest* out,
                       char* error, size_t error_size);

void pkg_manifest_free(struct pkg_manifest* manifest);
