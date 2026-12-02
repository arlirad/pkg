#pragma once

#include "manifest.h"

#include <stddef.h>

/// Create the system accounts a package declares.  Groups and users are added
/// to `<root>/etc/group` and `<root>/etc/passwd` when they are missing; an
/// account that already exists is kept as it is.  System accounts take the
/// first free id in 100..999, ordinary accounts the first free id in
/// 1000..60000, so the result is stable when nothing else changes.
///
/// Returns 0 on success.  Nothing is rolled back: accounts are created after
/// the package files are in place, and a failure leaves the earlier accounts
/// behind (like the files themselves).
int pkg_accounts_apply(const char* root, const struct pkg_manifest* manifest, char* error,
                       size_t error_size);
