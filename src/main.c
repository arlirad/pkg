#include "cli.h"
#include "ops.h"
#include <sys/utsname.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* detect_arch(char* buffer, size_t capacity) {
    struct utsname information;

    if (uname(&information) == 0 && information.machine[0] != '\0') {
        snprintf(buffer, capacity, "%s", information.machine);

        return buffer;
    }

    return NULL;
}

int main(int argc, char** argv) {
    struct pkg_command command = {0};

    if (pkg_parse_cli(argc, argv, &command) != 0)
        return 1;

    if (strcmp(command.operation, "help") == 0) {
        const int status = pkg_print_help();

        pkg_command_free(&command);

        return status;
    }

    if (strcmp(command.operation, "version") == 0) {
        const int status = pkg_print_version();

        pkg_command_free(&command);

        return status;
    }

    const char* config = command.config;
    if (config == NULL)
        config = getenv("PKG_CONFIG");

    if (config == NULL)
        config = "/etc/pkg.yaml";

    char arch_buffer[64];

    const char* arch = command.arch;

    if (arch == NULL)
        arch = detect_arch(arch_buffer, sizeof arch_buffer);

    struct pkg_context context;

    char error[512] = {0};

    if (pkg_context_open(&context, command.root, config, error, sizeof error) != 0) {
        fprintf(stderr, "pkg: error: %s\n", error);

        pkg_command_free(&command);

        return 1;
    }

    int status = 1;

    if (strcmp(command.operation, "sync") == 0) {
        status =
            pkg_op_sync(&context, command.repo, arch, error, sizeof error) == 0 ? 0 : 1;
    }
    else if (strcmp(command.operation, "install") == 0) {
        status = pkg_op_install(&context, command.operands[0],
                                command.operand_count > 1 ? command.operands[1] : NULL,
                                error, sizeof error) == 0
                     ? 0
                     : 1;
    }
    else if (strcmp(command.operation, "sync-install") == 0) {
        if (pkg_op_sync(&context, command.repo, arch, error, sizeof error) == 0)
            status =
                pkg_op_install(&context, command.operands[0],
                               command.operand_count > 1 ? command.operands[1] : NULL,
                               error, sizeof error) == 0
                    ? 0
                    : 1;
    }
    else if (strcmp(command.operation, "remove") == 0) {
        status = pkg_op_remove(&context, command.operands[0], command.purge,
                               command.keep_deps, error, sizeof error) == 0
                     ? 0
                     : 1;
    }
    else if (strcmp(command.operation, "upgrade") == 0) {
        status = pkg_op_upgrade(&context, error, sizeof error) == 0 ? 0 : 1;
    }
    else if (strcmp(command.operation, "sync-upgrade") == 0 ||
             strcmp(command.operation, "update-system") == 0) {
        if (pkg_op_sync(&context, command.repo, arch, error, sizeof error) == 0)
            status = pkg_op_upgrade(&context, error, sizeof error) == 0 ? 0 : 1;
    }
    else if (strcmp(command.operation, "list") == 0) {
        status = pkg_op_list(&context, error, sizeof error) == 0 ? 0 : 1;
    }
    else if (strcmp(command.operation, "status") == 0) {
        status = pkg_op_status(&context, error, sizeof error) == 0 ? 0 : 1;
    }
    else {
        fprintf(stderr, "pkg: error: %s is not implemented\n", command.operation);
    }

    const int installish = strcmp(command.operation, "install") == 0 ||
                           strcmp(command.operation, "sync-install") == 0 ||
                           strcmp(command.operation, "upgrade") == 0 ||
                           strcmp(command.operation, "sync-upgrade") == 0 ||
                           strcmp(command.operation, "update-system") == 0;

    if (status == 0 && installish && !command.no_hooks) {
        if (pkg_hooks_run(&context, context.changed_upgrade != 0 ? "upgrade" : "install",
                          error, sizeof error) != 0)
            status = 1;
    }

    if (status != 0 && error[0] != '\0')
        fprintf(stderr, "pkg: error: %s\n", error);

    pkg_context_close(&context);
    pkg_command_free(&command);

    return status;
}
