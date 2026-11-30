#pragma once

#include <stddef.h>
#include <stdio.h>

/// Decompress one gzip member from `in` to `out`.
///
/// The decoder is one-shot: it keeps a 32 KiB history window and writes the
/// payload through as blocks are decoded, so memory stays bounded no matter how
/// large the archive is.  `max_output` caps the decompressed size (a gzip bomb
/// must fail, not fill the disk).  The CRC32 and ISIZE trailer are verified and
/// trailing bytes after the member are rejected.
///
/// Returns 0 on success; on failure returns -1 and writes a printable reason
/// into `error`.
int pkg_gunzip(FILE* in, FILE* out, size_t max_output, char* error, size_t error_size);
