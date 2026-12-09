#include "cli.h"

#include "error.h"
#include "version.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char usage_text[] =
    "usage: pkg [OPTIONS] OPERATION [--] [OPERAND...]\n"
    "\n"
    "Operations:\n"
    "  sync                     sync every configured repository\n"
    "  install NAME [VERSION]   install a package or group\n"
    "  remove NAME              remove an installed package\n"
    "  list                     list installed packages\n"
    "  status                   show package root status\n"
    "  upgrade                  upgrade installed packages\n"
    "  -s, -i, -r, -u           short operation flags; -si and -su combine sync\n"
    "                           with install and upgrade\n"
    "\n"
    "Options:\n"
    "  --root DIR               package root (default: /)\n  --no-hooks               do "
    "not run /etc/pkg/hooks after install/upgrade\n"
    "  --repo URL|DIR           repository (default: the first /etc/pkg.yaml "
    "entry)\n"
    "  --arch ARCH              target CPU architecture\n"
    "  --help                   print this help\n"
    "\n"
    "The operation is the first positional argument before '--'. A positional\n"
    "argument after the operation that spells an operation name is ambiguous and is\n"
    "rejected with an error. Use '--' to pass a package name that matches an\n"
    "operation:\n"
    "\n"
    "  pkg install -- install\n"
    "  pkg remove -- remove\n"
    "\n"
    "Everything after '--' is an operand verbatim, and '--' must be followed by at\n"
    "least one operand.\n";

const char* pkg_usage(void) {
    return usage_text;
}

static int is_long_operation(const char* value) {
    return strcmp(value, "sync") == 0 || strcmp(value, "install") == 0 ||
           strcmp(value, "remove") == 0 || strcmp(value, "list") == 0 ||
           strcmp(value, "status") == 0 || strcmp(value, "upgrade") == 0;
}

static const char* normalize_actions(unsigned mask) {
    static const char order[] = "siur";

    if (mask == 0)
        return NULL;

    char   text[sizeof order] = {0};
    size_t used               = 0;

    for (size_t index = 0; order[index] != '\0'; ++index) {
        const unsigned bit = index == 0 ? 1u : index == 1 ? 2u : index == 2 ? 4u : 8u;

        if ((mask & bit) != 0)
            text[used++] = order[index];
    }

    if ((mask & 8) != 0 && mask != 8) {
        pkg_fail("conflicting short flags: -%s", text);

        return NULL;
    }

    if ((mask & 2) != 0 && (mask & 4) != 0) {
        pkg_fail("conflicting short flags: -%s", text);

        return NULL;
    }

    switch (mask) {
    case 1:
        return "sync";
    case 2:
        return "install";
    case 8:
        return "remove";
    case 3:
        return "sync-install";
    case 4:
        return "upgrade";
    case 5:
        return "sync-upgrade";
    default:
        pkg_fail("invalid short flag combination: -%s", text);

        return NULL;
    }
}

static int validate_operands(const char* operation, int count, char* const* operands) {
    if (strcmp(operation, "install") == 0 || strcmp(operation, "sync-install") == 0) {
        if (count < 1 || count > 2)
            return pkg_fail("%s requires NAME and optionally VERSION",
                            strcmp(operation, "sync-install") == 0 ? "-si"
                                                                   : "-i/install");

        if (!pkg_valid_name(operands[0]))
            return 1;

        if (count == 2) {
            struct pkg_version version;

            if (!pkg_version_parse(operands[1], &version))
                return 1;
        }

        return 0;
    }

    if (strcmp(operation, "remove") == 0) {
        if (count != 1)
            return pkg_fail("-r/remove requires NAME");

        return pkg_valid_name(operands[0]) ? 0 : 1;
    }

    if (count == 0)
        return 0;

    if (strcmp(operation, "sync-upgrade") == 0)
        return pkg_fail("-su does not take package names");

    if (strcmp(operation, "upgrade") == 0)
        return pkg_fail("-u/upgrade does not take package names");

    if (strcmp(operation, "sync") == 0)
        return pkg_fail("-s/sync does not take package names");

    return pkg_fail("%s does not take arguments", operation);
}

static char* default_root(void) {
#ifdef PKG_DEFAULT_ROOT
    // The image build installs into the system root; a host build keeps the
    // working-directory sandbox so running it can never touch the host.
    return strdup(PKG_DEFAULT_ROOT);
#else
    char directory[4096];

    if (getcwd(directory, sizeof directory) == NULL)
        return strdup("build/tmp/pkg-root");

    const size_t length = strlen(directory);

    char* value = malloc(length + sizeof "/build/tmp/pkg-root");

    if (value == NULL)
        return NULL;

    memcpy(value, directory, length);
    memcpy(value + length, "/build/tmp/pkg-root", sizeof "/build/tmp/pkg-root");

    return value;
#endif
}

void pkg_command_free(struct pkg_command* command) {
    if (command == NULL)
        return;

    // `operands` is the array the parser allocated; the strings inside it
    // point into argv and must not be freed.
    free(command->root);
    free((void*) command->operands);

    command->root          = NULL;
    command->operands      = NULL;
    command->operand_count = 0;
}

int pkg_parse_cli(int argc, char** argv, struct pkg_command* out) {
    const char* root   = NULL;
    const char* repo   = NULL;
    const char* arch   = NULL;
    const char* config = NULL;

    int      purge      = 0;
    int      keep_deps  = 0;
    int      no_hooks   = 0;
    unsigned actions    = 0;
    int      ends       = 0;
    int      help       = 0;
    int      positional = 0;

    const char* operation = NULL;
    const char* ambiguous = NULL;

    char** operands = calloc((size_t) argc + 1, sizeof *operands);

    if (operands == NULL)
        return pkg_fail("out of memory");

    int operand_count = 0;

    for (int index = 1; index < argc; ++index) {
        const char* value = argv[index];

        if (!ends && strcmp(value, "--help") == 0) {
            help = 1;

            break;
        }

        if (!ends && strcmp(value, "--") == 0) {
            if (index + 1 >= argc) {
                free(operands);

                return pkg_fail("-- must be followed by at least one operand");
            }

            ends = 1;

            continue;
        }

        if (!ends && strncmp(value, "--", 2) == 0) {
            const char* name  = value + 2;
            const char* equal = strchr(name, '=');

            const size_t name_length =
                equal == NULL ? strlen(name) : (size_t) (equal - name);

            if (equal == NULL && strcmp(value, "--purge") == 0) {
                purge = 1;

                continue;
            }

            if (equal == NULL && strcmp(value, "--keep-deps") == 0) {
                keep_deps = 1;

                continue;
            }

            if (equal == NULL && strcmp(value, "--no-hooks") == 0) {
                no_hooks = 1;

                continue;
            }

            const int is_root   = name_length == 4 && strncmp(name, "root", 4) == 0;
            const int is_repo   = name_length == 4 && strncmp(name, "repo", 4) == 0;
            const int is_arch   = name_length == 4 && strncmp(name, "arch", 4) == 0;
            const int is_config = name_length == 6 && strncmp(name, "config", 6) == 0;

            if (!is_root && !is_repo && !is_arch && !is_config) {
                free(operands);

                return pkg_fail("unknown option: %s", value);
            }

            const char* argument = equal != NULL ? equal + 1 : NULL;
            if (argument == NULL) {
                if (index + 1 >= argc) {
                    free(operands);

                    return pkg_fail("%s requires a value", value);
                }

                argument = argv[++index];
            }

            if (equal != NULL && argument[0] == '\0') {
                free(operands);

                return pkg_fail("--%.*s requires a value", (int) name_length, name);
            }

            if (is_root)
                root = argument;
            else if (is_repo)
                repo = argument;
            else if (is_arch)
                arch = argument;
            else
                config = argument;

            continue;
        }

        if (!ends && value[0] == '-' && value[1] == '\0') {
            free(operands);

            return pkg_fail("invalid short flag: -");
        }

        if (!ends && value[0] == '-' && value[1] != '\0') {
            for (const char* flag = value + 1; *flag != '\0'; ++flag) {
                if (strchr("siur", *flag) == NULL) {
                    free(operands);

                    return pkg_fail("unknown short flag: -%c", *flag);
                }

                if (*flag == 's')
                    actions |= 1;
                else if (*flag == 'i')
                    actions |= 2;
                else if (*flag == 'u')
                    actions |= 4;
                else
                    actions |= 8;
            }

            continue;
        }

        if (!ends && is_long_operation(value)) {
            if (operation != NULL || actions != 0 || positional != 0) {
                if (ambiguous == NULL)
                    ambiguous = value;
            }
            else {
                operation = value;
            }

            ++positional;

            continue;
        }

        operands[operand_count++] = argv[index];

        ++positional;
    }

    if (help) {
        free(operands);

        out->operation     = "help";
        out->root          = NULL;
        out->repo          = NULL;
        out->arch          = NULL;
        out->config        = NULL;
        out->purge         = 0;
        out->keep_deps     = 0;
        out->no_hooks      = 0;
        out->operand_count = 0;
        out->operands      = NULL;

        return 0;
    }

    if (ambiguous != NULL) {
        free(operands);

        return pkg_fail("ambiguous operand '%s': names an operation; use '--' before a "
                        "package name that matches an operation",
                        ambiguous);
    }

    if (operation == NULL)
        operation = normalize_actions(actions);

    if (operation == NULL) {
        free(operands);

        if (actions != 0)
            return 1;

        return pkg_fail("an operation is required (use -s, -i, -r, -si, or -su)");
    }

    if ((purge || keep_deps) && strcmp(operation, "remove") != 0) {
        free(operands);

        return pkg_fail("--purge and --keep-deps are only valid with remove");
    }

    if (validate_operands(operation, operand_count, operands) != 0) {
        free(operands);

        return 1;
    }

    out->operation     = operation;
    out->root          = root != NULL ? strdup(root) : default_root();
    out->repo          = repo;
    out->arch          = arch;
    out->config        = config;
    out->purge         = purge;
    out->keep_deps     = keep_deps;
    out->no_hooks      = no_hooks;
    out->operand_count = operand_count;
    out->operands      = operands;

    if (out->root == NULL) {
        free(operands);

        return pkg_fail("out of memory");
    }

    return 0;
}
