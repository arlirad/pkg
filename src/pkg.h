#pragma once

#include <stddef.h>

/// Called with the running byte count of a transfer.
typedef void (*pkg_progress_fn)(void* context, size_t done);

/// Fetch `url` into `path` (created or truncated).  Only http and https are
/// allowed, redirects may not leave those schemes, and an HTTP status outside
/// 2xx is a failure.  Returns 0 on success; on failure returns -1, removes the
/// partial file, and writes a printable reason into `error`.
int pkg_fetch(const char* url, const char* path, pkg_progress_fn progress,
              void* progress_context, char* error, size_t error_size);
