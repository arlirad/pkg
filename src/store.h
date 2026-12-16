#pragma once

#include "pkg.h"

#include <stddef.h>

#define PKG_STORE_PATH_MAX 1024

struct pkg_store {
    char root[PKG_STORE_PATH_MAX];
    char pkg[PKG_STORE_PATH_MAX];
};

/// Prepare `<root>/var/pkg` (state, cache, tmp) and record
/// the canonical root.
int pkg_store_open(struct pkg_store* store, const char* root, char* error,
                   size_t error_size);

/// Join the package root with a normalized relative path.
void pkg_store_path(const struct pkg_store* store, const char* relative, char* out,
                    size_t capacity);

/// Join two absolute-ish pieces (no normalization).
void pkg_store_join(const char* left, const char* right, char* out, size_t capacity);

/// Create every missing directory in an absolute path.
int pkg_store_mkdirs(const char* path, char* error, size_t error_size);

/// Fetch `url` to `destination`: http(s) through libcurl, anything else as a
/// filesystem path copy.
int pkg_store_fetch(const char* url, const char* destination, pkg_progress_fn progress,
                    void* progress_context, char* error, size_t error_size);

/// `<repo>/<arch>/index.json`, unless the repo already names an index file.
void pkg_store_index_url(const char* repo, const char* arch, char* out, size_t capacity);

/// Archive next to the index: `<index dir>/<name>.<version>.tar.gz`.
void pkg_store_archive_url(const char* index_url, const char* name, const char* version,
                           char* out, size_t capacity);
