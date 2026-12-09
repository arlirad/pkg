#pragma once

#include "state.h"

#include <stddef.h>

/// One /etc/pkg/hooks/*.yaml entry.
#define PKG_HOOK_MAX 64
#define PKG_HOOK_ON_MAX 32
#define PKG_HOOK_NAME_MAX 128
#define PKG_HOOK_COMMAND_MAX 1024
#define PKG_HOOK_TRIGGER_MAX 256

struct pkg_hook {
    char   name[PKG_HOOK_NAME_MAX];
    char   description[PKG_HOOK_NAME_MAX];
    char   command[PKG_HOOK_COMMAND_MAX];
    char   on[PKG_HOOK_ON_MAX][PKG_HOOK_TRIGGER_MAX];
    size_t on_count;
};

struct pkg_context;

/// Parse one hook file.  `hook->name` becomes the file's base name.  Returns 0
/// on success; on failure returns -1 and writes the reason into `error`.
int pkg_hook_parse(const char* path, struct pkg_hook* hook, char* error,
                   size_t error_size);

/// Names of the changed packages that a hook matches, either directly or
/// through an installed file under a `path:` trigger.  Returns the number of
/// names written (deduplicated, bounded by `capacity`).
size_t pkg_hook_match(const struct pkg_hook* hook, const struct pkg_state* state,
                      const char* const* changed, size_t changed_count,
                      char names[][PKG_NAME_MAX], size_t capacity);

/// Remember that an operation changed `name`.  Called by the install path once
/// the transaction is committed.
void pkg_hooks_record(struct pkg_context* context, const char* name, int upgrade);

/// The runner behind pkg_hooks_run(): reads hooks from an explicit directory.
/// Exposed so the host test can exercise parsing, matching and execution
/// without a native root.
int pkg_hooks_run_directory(struct pkg_context* context, const char* directory,
                            const char* action, char* error, size_t error_size);

/// Run every matching hook from <root>/etc/pkg/hooks in file-name order.
/// Hooks only run for a native root and when PKG_HOOKS is not "0".  Stops at
/// the first failing command.  Returns 0 when nothing matched or all matched
/// hooks succeeded.
int pkg_hooks_run(struct pkg_context* context, const char* action, char* error,
                  size_t error_size);
