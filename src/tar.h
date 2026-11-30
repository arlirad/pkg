#pragma once

#include <stddef.h>
#include <stdio.h>

/// Normalized package paths are bounded: they become file names under the
/// package root and keys in the installed state.
#define PKG_TAR_PATH_MAX 256

enum pkg_tar_type {
    pkg_tar_file,
    pkg_tar_dir,
};

struct pkg_tar_entry {
    char                path[PKG_TAR_PATH_MAX];
    enum pkg_tar_type   type;
    unsigned            mode;
    unsigned long long  size;
};

struct pkg_tar {
    FILE*              file;
    unsigned long long remaining;
    unsigned long long padding;
    int                ended;
};

/// Read the next member.  Returns 1 when `entry` was filled, 0 at the end of
/// the archive, -1 on a malformed archive (with `error` set).
///
/// Accepts ustar and PAX (`x`) extended headers for long paths; rejects
/// symlinks, hard links, devices, FIFOs, GNU long-name headers and paths that
/// are absolute, contain `.`/`..`/backslashes, or name the reserved `.pkg`
/// namespace.
int pkg_tar_next(struct pkg_tar* tar, struct pkg_tar_entry* entry, char* error,
                 size_t error_size);

/// Read up to `capacity` bytes of the current member's data.  Returns the
/// number of bytes read (0 once the member is exhausted); the caller must
/// consume exactly `entry.size` bytes before the next pkg_tar_next().
size_t pkg_tar_read(struct pkg_tar* tar, void* buffer, size_t capacity);
