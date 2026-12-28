#include "cli.h"

#include <astia/utils/args.h>
#include <astia/utils/help.h>

#include "error.h"
#include "version.h"

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    PKG_OPT_ROOT = 1000,
    PKG_OPT_REPO,
    PKG_OPT_ARCH,
    PKG_OPT_CONFIG,
    PKG_OPT_PURGE,
    PKG_OPT_KEEP_DEPS,
    PKG_OPT_NO_HOOKS,
};

enum {
    PKG_ACTION_SYNC          = 1u << 0,
    PKG_ACTION_INSTALL       = 1u << 1,
    PKG_ACTION_REMOVE        = 1u << 2,
    PKG_ACTION_UPGRADE       = 1u << 3,
    PKG_ACTION_LIST          = 1u << 4,
    PKG_ACTION_STATUS        = 1u << 5,
    PKG_ACTION_UPDATE_SYSTEM = 1u << 6,
};

static const char option_string[] = ":sirulqUhV";

static const struct option long_options[] = {
    {"root", required_argument, NULL, PKG_OPT_ROOT},
    {"repo", required_argument, NULL, PKG_OPT_REPO},
    {"arch", required_argument, NULL, PKG_OPT_ARCH},
    {"config", required_argument, NULL, PKG_OPT_CONFIG},
    {"purge", no_argument, NULL, PKG_OPT_PURGE},
    {"keep-deps", no_argument, NULL, PKG_OPT_KEEP_DEPS},
    {"no-hooks", no_argument, NULL, PKG_OPT_NO_HOOKS},
    {"help", no_argument, NULL, 'h'},
    {"version", no_argument, NULL, 'V'},
    {NULL, 0, NULL, 0},
};

static const cu_option help_options[] = {
    {'s', NULL, NULL, "sync every configured repository"},
    {'i', NULL, "NAME [VERSION]", "install a package or group"},
    {'r', NULL, "NAME", "remove an installed package"},
    {'u', NULL, NULL, "upgrade installed packages"},
    {'U', NULL, NULL, "sync repositories and upgrade all installed packages"},
    {'l', NULL, NULL, "list installed packages"},
    {'q', NULL, NULL, "show the package root status"},
    {0, "root", "DIR", "package root (default: /)"},
    {0, "repo", "URL|DIR", "repository (default: the first /etc/pkg.yaml entry)"},
    {0, "arch", "ARCH", "target CPU architecture"},
    {0, "config", "FILE", "configuration file (default: /etc/pkg.yaml)"},
    {0, "purge", NULL, "remove configuration files too (with -r)"},
    {0, "keep-deps", NULL, "keep now-unused dependencies (with -r)"},
    {0, "no-hooks", NULL, "do not run /etc/pkg/hooks after install or upgrade"},
    {'h', "help", NULL, "print this help"},
    {'V', "version", NULL, "print the version"},
};

static const char usage_details[] =
    "OPERATION is one of -s, -i, -r, -u, -U, -l or -q; -s combines with -i or -u\n"
    "as -si and -su.  -U syncs every configured repository and then upgrades all\n"
    "installed packages.  Options and operands may appear in any order;\n"
    "everything after '--' is an operand verbatim.\n"
    "\n"
    "  pkg -s --repo ./repository\n"
    "  pkg -i hello 1.2.3\n"
    "  pkg -U --repo ./repository\n"
    "  pkg -l";

int pkg_print_help(void) {
    return cu_help_options("pkg", "[OPTION]... OPERATION [OPERAND]...", usage_details,
                           help_options, sizeof help_options / sizeof help_options[0]);
}

int pkg_print_version(void) {
    return cu_version("pkg", "Astia pkg", PKG_RELEASE);
}

static const char* operation_flag(const char* operation) {
    if (strcmp(operation, "sync") == 0)
        return "-s";

    if (strcmp(operation, "install") == 0)
        return "-i";

    if (strcmp(operation, "remove") == 0)
        return "-r";

    if (strcmp(operation, "upgrade") == 0)
        return "-u";

    if (strcmp(operation, "update-system") == 0)
        return "-U";

    if (strcmp(operation, "list") == 0)
        return "-l";

    if (strcmp(operation, "status") == 0)
        return "-q";

    if (strcmp(operation, "sync-install") == 0)
        return "-si";

    if (strcmp(operation, "sync-upgrade") == 0)
        return "-su";

    return operation;
}

static const char* normalize_actions(unsigned mask) {
    static const char order[] = "sirulqU";

    char   text[sizeof order] = {0};
    size_t used               = 0;

    if (mask == 0)
        return NULL;

    for (size_t index = 0; order[index] != '\0'; ++index) {
        if ((mask & (1u << index)) != 0)
            text[used++] = order[index];
    }

    // Every operation is standalone except that -s may prefix -i or -u.
    switch (mask) {
    case PKG_ACTION_SYNC:
        return "sync";
    case PKG_ACTION_INSTALL:
        return "install";
    case PKG_ACTION_REMOVE:
        return "remove";
    case PKG_ACTION_UPGRADE:
        return "upgrade";
    case PKG_ACTION_LIST:
        return "list";
    case PKG_ACTION_STATUS:
        return "status";
    case PKG_ACTION_UPDATE_SYSTEM:
        return "update-system";
    case PKG_ACTION_SYNC | PKG_ACTION_INSTALL:
        return "sync-install";
    case PKG_ACTION_SYNC | PKG_ACTION_UPGRADE:
        return "sync-upgrade";
    default:
        pkg_fail("conflicting short flags: -%s", text);

        return NULL;
    }
}

static int validate_operands(const char* operation, int count, char* const* operands) {
    if (strcmp(operation, "install") == 0 || strcmp(operation, "sync-install") == 0) {
        const char* flag = operation_flag(operation);

        if (count < 1 || count > 2)
            return pkg_fail("%s requires NAME and optionally VERSION", flag);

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
            return pkg_fail("-r requires NAME");

        return pkg_valid_name(operands[0]) ? 0 : 1;
    }

    if (count == 0)
        return 0;

    if (strcmp(operation, "sync-upgrade") == 0)
        return pkg_fail("-su does not take package names");

    if (strcmp(operation, "upgrade") == 0)
        return pkg_fail("-u does not take package names");

    if (strcmp(operation, "update-system") == 0)
        return pkg_fail("-U does not take package names");

    if (strcmp(operation, "sync") == 0)
        return pkg_fail("-s does not take package names");

    if (strcmp(operation, "list") == 0)
        return pkg_fail("-l does not take package names");

    if (strcmp(operation, "status") == 0)
        return pkg_fail("-q does not take package names");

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

static const char* long_option_name(int value) {
    for (int index = 0; long_options[index].name != NULL; ++index) {
        if (long_options[index].val == value)
            return long_options[index].name;
    }

    return NULL;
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

    int      purge     = 0;
    int      keep_deps = 0;
    int      no_hooks  = 0;
    int      help      = 0;
    int      version   = 0;
    unsigned actions   = 0;

    // The Astia getopt stops at the first operand; GNU tools permute so
    // options may follow operands.
    cu_permute_arguments(argc, argv, option_string, long_options);

    opterr = 0;
    optind = 1;

    int option;

    while ((option = getopt_long(argc, argv, option_string, long_options, NULL)) != -1) {
        switch (option) {
        case 's':
            actions |= PKG_ACTION_SYNC;

            break;
        case 'i':
            actions |= PKG_ACTION_INSTALL;

            break;
        case 'r':
            actions |= PKG_ACTION_REMOVE;

            break;
        case 'u':
            actions |= PKG_ACTION_UPGRADE;

            break;
        case 'l':
            actions |= PKG_ACTION_LIST;

            break;
        case 'q':
            actions |= PKG_ACTION_STATUS;

            break;
        case 'U':
            actions |= PKG_ACTION_UPDATE_SYSTEM;

            break;
        case 'h':
            help = 1;

            break;
        case 'V':
            version = 1;

            break;
        case PKG_OPT_ROOT:
            root = optarg;

            break;
        case PKG_OPT_REPO:
            repo = optarg;

            break;
        case PKG_OPT_ARCH:
            arch = optarg;

            break;
        case PKG_OPT_CONFIG:
            config = optarg;

            break;
        case PKG_OPT_PURGE:
            purge = 1;

            break;
        case PKG_OPT_KEEP_DEPS:
            keep_deps = 1;

            break;
        case PKG_OPT_NO_HOOKS:
            no_hooks = 1;

            break;
        case ':': {
            const char* name = long_option_name(optopt);
            if (name != NULL)
                return pkg_fail("option '--%s' requires an argument", name);

            return pkg_fail("option requires an argument -- '%c'",
                            optopt != 0 ? optopt : '?');
        }
        case '?': {
            if (optopt != 0)
                return pkg_fail("invalid option -- '%c'", optopt);

            const char* value = optind > 0 && optind <= argc ? argv[optind - 1] : "";

            return pkg_fail("unrecognized option '%s'", value);
        }
        default:
            return pkg_fail("invalid option");
        }
    }

    const int operand_count = argc - optind;

    char** operands = calloc((size_t) operand_count + 1, sizeof *operands);

    if (operands == NULL)
        return pkg_fail("out of memory");

    for (int index = 0; index < operand_count; ++index) {
        operands[index] = argv[optind + index];
    }

    if (help || version) {
        free(operands);

        out->operation     = help ? "help" : "version";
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

    const char* operation = normalize_actions(actions);
    if (operation == NULL) {
        free(operands);

        if (actions != 0)
            return 1;

        pkg_fail("an operation is required (use -s, -i, -r, -u, -U, -l, or -q)");
        cu_try_help("pkg");

        return 1;
    }

    if ((purge || keep_deps) && strcmp(operation, "remove") != 0) {
        free(operands);

        return pkg_fail("--purge and --keep-deps are only valid with -r");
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
