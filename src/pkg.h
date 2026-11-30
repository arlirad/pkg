#pragma once

#include <stddef.h>

/// Fetch `url` into `path` (created or truncated).  Only http and https are
/// allowed, redirects may not leave those schemes, and an HTTP status outside
/// 2xx is a failure.  Returns 0 on success; on failure returns -1, removes the
/// partial file, and writes a printable reason into `error`.
int pkg_fetch(const char* url, const char* path, char* error, size_t error_size);
