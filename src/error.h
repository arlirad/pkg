#pragma once

/// Print "pkg: error: <message>" to stderr and return 1.  For parsers whose
/// contract is "1 means failure".
int pkg_fail(const char* format, ...) __attribute__((format(printf, 1, 2)));

/// Same diagnostic, returning 0: for validators whose contract is "1 means
/// success", so a call site reads `return pkg_reject(...)`.
int pkg_reject(const char* format, ...) __attribute__((format(printf, 1, 2)));
