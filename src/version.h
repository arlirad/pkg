#pragma once

#include <stddef.h>

/// Release reported by `pkg --version`.
#define PKG_RELEASE "0.5.1"

/// Longest version string accepted.  The prototype has no explicit bound, but
/// every version ends up in file names and URLs, so a ceiling is a feature.
#define PKG_VERSION_TEXT_MAX 256

/// SemVer 2.0.0 with the build metadata kept as text (precedence ignores it).
struct pkg_version {
    unsigned major;
    unsigned minor;
    unsigned patch;
    char     prerelease[PKG_VERSION_TEXT_MAX]; // "" when absent
    char     build[PKG_VERSION_TEXT_MAX];      // "" when absent
};

/// Package names: `[A-Za-z0-9][A-Za-z0-9+_.-]*`.  Prints the prototype's
/// diagnostic and returns 0 on failure.
int pkg_valid_name(const char* value);

/// Parse a version string.  Diagnostics match the prototype, including the
/// identifier-specific ones.  Returns 0 on failure.
int pkg_version_parse(const char* text, struct pkg_version* out);

/// SemVer precedence (build metadata ignored): negative when `left` sorts
/// before `right`.
int pkg_version_compare(const struct pkg_version* left, const struct pkg_version* right);
