#pragma once

#include <stddef.h>

/// One parsed invocation.  Strings point into `argv` except `root`, which is
/// allocated when the caller did not pass `--root` and must be freed with
/// pkg_command_free().
struct pkg_command {
    const char*  operation;
    char*        root;
    const char*  repo;
    const char*  arch;
    const char*  config;
    int          purge;
    int          keep_deps;
    int          no_hooks;
    int          operand_count;
    char* const* operands;
};

const char* pkg_usage(void);

/// Parse the prototype's grammar.  Returns 0 on success; on failure prints the
/// diagnostic to stderr and returns 1, leaving `out` in an unspecified state.
int pkg_parse_cli(int argc, char** argv, struct pkg_command* out);

void pkg_command_free(struct pkg_command* command);
