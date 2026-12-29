#pragma once

#include "config.h"
#include "constraint.h"
#include "manifest.h"

#include <stddef.h>

#define PKG_DRIVE_MODALIAS_MAX 128

/// One hardware match advertised by a driver package.  Entries are
/// alternatives; fields inside an entry are ANDed.  `modalias` is exclusive
/// with the structured fields.
struct pkg_drive {
    char bus[16];
    char vendor[16];
    char device[16];
    char class_id[16];
    char subclass[16];
    char prog_if[16];
    char modalias[PKG_DRIVE_MODALIAS_MAX];
};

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
    struct pkg_drive*      drives;
    size_t                 drive_count;
};

struct pkg_index_package {
    char                      name[PKG_NAME_MAX];
    struct pkg_index_version* versions;
    size_t                    version_count;
};

#define PKG_MAX_GROUPS 16
#define PKG_GROUP_NAME_MAX 32
#define PKG_GROUP_MEMBERS_MAX 64

/// A named set of packages, installed explicitly by `pkg -i <group>`.
struct pkg_index_group {
    char   name[PKG_GROUP_NAME_MAX];
    char   members[PKG_GROUP_MEMBERS_MAX][PKG_NAME_MAX];
    size_t member_count;
};

struct pkg_index {
    int                       schema;
    char                      arch[32];
    char                      repository[PKG_NAME_MAX];
    char                      channel[32];
    struct pkg_index_package* packages;
    size_t                    package_count;
    struct pkg_index_group*   groups;
    size_t                    group_count;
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

/// Named group, or NULL.  `install` treats a name that is not a package as a
/// group.
const struct pkg_index_group* pkg_index_find_group(const struct pkg_index* index,
                                                   const char*             name);

const struct pkg_index_version*
pkg_index_find_version(const struct pkg_index_package* package, const char* version);

/// Newest version satisfying `constraint` (NULL for no constraint).
const struct pkg_index_version* pkg_index_best(const struct pkg_index_package* package,
                                               const struct pkg_constraint* constraint);
