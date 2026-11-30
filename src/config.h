#pragma once

#include <stddef.h>

#define PKG_CONFIG_MAX_REPOS 16
#define PKG_URL_MAX          1024

struct pkg_repo {
    char name[64];
    char url[PKG_URL_MAX];
};

struct pkg_config {
    struct pkg_repo repos[PKG_CONFIG_MAX_REPOS];
    size_t          repo_count;
};

/// Parse `/etc/pkg.yaml`: a `repos:` list of `- name: ...` / `url: ...`
/// entries.  A missing file is an empty configuration; an unknown key or a
/// malformed entry is an error.
int pkg_config_load(const char* path, struct pkg_config* config, char* error,
                    size_t error_size);

/// Resolve `--repo`: an exact configured name, otherwise the value verbatim
/// (URL or directory).  Returns NULL when no default exists.
const char* pkg_config_repo(const struct pkg_config* config, const char* requested);
