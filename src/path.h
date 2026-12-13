#pragma once

#include <stddef.h>

/// Normalize an archive or manifest path.
///
/// Accepts relative POSIX paths with `/` separators; collapses `//` and a
/// trailing `/`.  Rejects absolute paths, `.`/`..` segments, backslashes,
/// control characters, empty paths, the reserved `var/pkg` namespace, and anything
/// that does not fit `capacity` including the terminator.
///
/// Returns 0 on success; on failure returns -1 with `error` set.
int pkg_path_normalize(const char* input, char* out, size_t capacity, char* error,
                       size_t error_size);
