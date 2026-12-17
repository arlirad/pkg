#pragma once

#include <stddef.h>

/// Refuse to copy when `directory` cannot hold `needed` more bytes.
int pkg_backup_require_space(const char* directory, unsigned long long needed,
                             char* error, size_t error_size);

/// Copy `source` to `destination` without following a final symlink.
/// Used when rename() cannot cross filesystems.
int pkg_backup_copy(const char* source, const char* destination, char* error,
                    size_t error_size);
