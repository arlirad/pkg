#include "cli.h"

#include <stdio.h>

/// NUL-separated dump of a parsed command line.  The prototype's Python driver
/// consumes it (PKG_GETOPT_HELPER); the native pkg calls pkg_parse_cli()
/// directly.
int main(int argc, char** argv) {
    struct pkg_command command;

    if (pkg_parse_cli(argc, argv, &command) != 0)
        return 1;

    const char* fields[4] = {command.operation, command.root, command.repo, command.arch};

    for (int index = 0; index < 4; ++index) {
        fputs(fields[index] != NULL ? fields[index] : "", stdout);
        fputc('\0', stdout);
    }

    for (int index = 0; index < command.operand_count; ++index) {
        fputs(command.operands[index], stdout);
        fputc('\0', stdout);
    }

    const int status = fflush(stdout) == 0 ? 0 : 1;

    pkg_command_free(&command);

    return status;
}
