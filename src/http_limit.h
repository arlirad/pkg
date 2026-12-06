#pragma once

/// The format documents a 256 MiB cap on an archive download.  The HTTP
/// body writer enforces it incrementally so a misconfigured or malicious
/// index cannot fill the filesystem before the later size/hash check.
#define PKG_HTTP_ARCHIVE_LIMIT (256ull * 1024ull * 1024ull)

/// True when appending `bytes` more to `received` keeps the download inside
/// the documented limit.  Kept separate so the boundary is unit-tested.
static inline int pkg_http_accept_body(unsigned long long received,
                                       unsigned long long bytes) {
    return received <= PKG_HTTP_ARCHIVE_LIMIT &&
           bytes <= PKG_HTTP_ARCHIVE_LIMIT - received;
}
