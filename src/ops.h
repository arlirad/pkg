#pragma once

#include "config.h"
#include "hooks.h"
#include "index.h"
#include "state.h"
#include "store.h"

#include <stddef.h>

struct pkg_context {
    struct pkg_store  store;
    struct pkg_config config;
    struct pkg_state  state;
    struct pkg_index  index;
    int               have_index;
    char              index_url[PKG_STORE_PATH_MAX];
    // Packages changed by this invocation, for the /etc/pkg/hooks runner.
    char   changed[PKG_HOOK_MAX][PKG_NAME_MAX];
    size_t changed_count;
    int    changed_upgrade;
    int    changed_overflow;
};

int  pkg_context_open(struct pkg_context* context, const char* root,
                      const char* config_path, char* error, size_t error_size);
void pkg_context_close(struct pkg_context* context);

int pkg_op_sync(struct pkg_context* context, const char* repo, const char* arch,
                char* error, size_t error_size);
int pkg_op_install(struct pkg_context* context, const char* name, const char* version,
                   char* error, size_t error_size);
int pkg_op_remove(struct pkg_context* context, const char* name, int purge, int keep_deps,
                  char* error, size_t error_size);
int pkg_op_upgrade(struct pkg_context* context, char* error, size_t error_size);
int pkg_op_list(struct pkg_context* context, char* error, size_t error_size);
int pkg_op_status(struct pkg_context* context, char* error, size_t error_size);
