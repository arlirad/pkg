#pragma once

#include "config.h"
#include "constraint.h"
#include "manifest.h"

#include <stddef.h>

struct pkg_index_version {
    char version[PKG_VERSION_TEXT_MAX];
    /// Index URL this version came from.  Written into the cached merged index
    /// so an install can fetch the archive from the repository that served the
    /// entry; a published index may not set it.
    char                   index_url[PKG_URL_MAX];
    char                   compression[16];
    char                   sha256[PKG_SHA256_MAX];
    unsigned long long     size;
    struct pkg_dependency* dependencies;
    size_t                 dependency_count;
};

struct pkg_index_package {
    char                      name[PKG_NAME_MAX];
    struct pkg_index_version* versions;
    size_t                    version_count;
};

struct pkg_index {
    int                       schema;
    char                      arch[32];
    char                      repository[PKG_NAME_MAX];
    char                      channel[32];
    struct pkg_index_package* packages;
    size_t                    package_count;
};

/// Parse a schema-2 index.  Only the `gzip` compression is accepted; archive
/// names are derived, so no archive path is stored.
int pkg_index_parse(const char* text, size_t length, struct pkg_index* out, char* error,
                    size_t error_size);

/// Serialize the (merged) index as the cached document, including each
/// version's source index.  Returns 0 on success.
int pkg_index_write(const struct pkg_index* index, const char* path, char* error,
                    size_t error_size);

void pkg_index_free(struct pkg_index* index);

const struct pkg_index_package* pkg_index_find(const struct pkg_index* index,
                                               const char*             name);

const struct pkg_index_version*
pkg_index_find_version(const struct pkg_index_package* package, const char* version);

/// Newest version satisfying `constraint` (NULL for no constraint).
const struct pkg_index_version* pkg_index_best(const struct pkg_index_package* package,
                                               const struct pkg_constraint* constraint);
