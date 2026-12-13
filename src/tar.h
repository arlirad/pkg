#pragma once

#include <stddef.h>

/// Normalized package paths are bounded: they become file names under the
/// package root and keys in the installed state.
#define PKG_TAR_PATH_MAX 256

enum pkg_tar_type {
    pkg_tar_file,
    pkg_tar_dir,
};

struct pkg_tar_entry {
    char               path[PKG_TAR_PATH_MAX];
    enum pkg_tar_type  type;
    unsigned           mode;
    unsigned long long size;
};

/// Receives archive members as the stream is parsed.  For every member `entry`
/// is called first, then `data` zero or more times, then `end`.  Each callback
/// returns 0 to continue or -1 to abort (recording its own reason in the
/// caller's error buffer).
struct pkg_tar_sink {
    void* context;
    int (*entry)(void* context, const struct pkg_tar_entry* entry);
    int (*data)(void* context, const void* bytes, size_t length);
    int (*end)(void* context);
};

/// Streaming ustar/PAX reader.  The members are pushed through the sink as
/// bytes arrive, so the archive is never spooled anywhere.
///
/// Accepts ustar and PAX (`x`) extended headers for long paths; rejects
/// symlinks, hard links, devices, FIFOs, GNU long-name headers and paths that
/// are absolute, contain `.`/`..`/backslashes, or name the reserved `var/pkg`
/// namespace.
///
/// The fields are parser state; callers only use pkg_tar_init() and friends.
struct pkg_tar {
    struct pkg_tar_sink  sink;
    unsigned char        header[512];
    size_t               header_filled;
    unsigned long long   remaining;
    unsigned long long   padding;
    unsigned long long   pax_remaining;
    size_t               pax_filled;
    char                 pax[8192 + 1];
    char                 pax_path[PKG_TAR_PATH_MAX];
    struct pkg_tar_entry entry;
    int                  state;
    int                  ended;
    int                  failed;
};

/// Prepare `tar` to push members into `sink`.  `sink` is copied.
void pkg_tar_init(struct pkg_tar* tar, const struct pkg_tar_sink* sink);

/// Feed the next bytes of the archive.  Any chunking is fine.  Returns 0 while
/// the stream is still valid (including after the end-of-archive marker, when
/// the remaining bytes are ignored), -1 on a malformed archive with `error`
/// set.
int pkg_tar_feed(struct pkg_tar* tar, const void* bytes, size_t length, char* error,
                 size_t error_size);

/// Close the stream: returns 0 when the archive ended cleanly (an
/// end-of-archive marker or an exact header boundary), -1 when it is
/// truncated.
int pkg_tar_finish(struct pkg_tar* tar, char* error, size_t error_size);

/// True once the end-of-archive marker was seen.
int pkg_tar_ended(const struct pkg_tar* tar);
