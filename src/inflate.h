#pragma once

#include <stddef.h>
#include <stdio.h>

/// Receives decompressed bytes as the decoder produces them, so callers can
/// feed a parser (or a file) without ever holding the whole payload.
///
/// Returning -1 aborts the decode; the callback is expected to have already
/// recorded its reason in the caller's error buffer, which pkg_gunzip() leaves
/// untouched in that case.
struct pkg_gunzip_sink {
    void* context;
    int (*write)(void* context, const void* data, size_t length);
};

/// Decompress one gzip member from `in` into `sink`.
///
/// The decoder is streaming: it keeps a 32 KiB history window and hands the
/// payload to the sink in blocks, so memory stays bounded no matter how large
/// the archive is.  `max_output` caps the decompressed size (a gzip bomb must
/// fail, not fill the disk).  The CRC32 and ISIZE trailer are verified and
/// trailing bytes after the member are rejected.
///
/// Returns 0 on success; on failure returns -1 and writes a printable reason
/// into `error`.
int pkg_gunzip(FILE* in, const struct pkg_gunzip_sink* sink, size_t max_output,
               char* error, size_t error_size);
