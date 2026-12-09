#define _POSIX_C_SOURCE 200809L

#include "hooks.h"

#include "ops.h"
#include "store.h"
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PKG_HOOK_LINE_MAX = 1280 };

static int fail(char* error, size_t error_size, const char* format, ...) {
    va_list arguments;

    if (error != NULL && error_size != 0) {
        va_start(arguments, format);
        vsnprintf(error, error_size, format, arguments);
        va_end(arguments);
    }

    return -1;
}

static char* trim(char* text) {
    while (*text == ' ' || *text == '\t') {
        ++text;
    }

    size_t length = strlen(text);

    while (length > 0 && (text[length - 1] == ' ' || text[length - 1] == '\t' ||
                          text[length - 1] == '\r' || text[length - 1] == '\n')) {
        text[--length] = '\0';
    }

    return text;
}

/// Remove a '#' comment that starts the line or follows a blank, outside of a
/// quoted scalar.
static void strip_comment(char* line) {
    int quote = 0;

    for (char* cursor = line; *cursor != '\0'; ++cursor) {
        if (quote != 0) {
            if (*cursor == quote)
                quote = 0;

            continue;
        }

        if (*cursor == '\'' || *cursor == '"') {
            quote = *cursor;

            continue;
        }

        if (*cursor == '#' &&
            (cursor == line || cursor[-1] == ' ' || cursor[-1] == '\t')) {
            *cursor = '\0';

            return;
        }
    }
}

static void unquote(char* value) {
    const size_t length = strlen(value);
    if (length < 2)
        return;

    const char quote = value[0];

    if ((quote != '\'' && quote != '"') || value[length - 1] != quote)
        return;

    char* write = value;

    for (size_t read = 1; read + 1 < length; ++read) {
        if (quote == '"' && value[read] == '\\' && read + 2 < length)
            ++read;

        *write++ = value[read];
    }

    *write = '\0';
}

static int copy_text(char* destination, size_t capacity, const char* source) {
    const size_t length = strlen(source);

    if (length + 1 > capacity)
        return -1;

    memcpy(destination, source, length + 1);

    return 0;
}

int pkg_hook_parse(const char* path, struct pkg_hook* hook, char* error,
                   size_t error_size) {
    if (path == NULL || hook == NULL)
        return fail(error, error_size, "missing hook path");

    memset(hook, 0, sizeof *hook);

    const char* slash = strrchr(path, '/');

    if (copy_text(hook->name, sizeof hook->name, slash == NULL ? path : slash + 1) != 0)
        return fail(error, error_size, "hook file name is too long");

    FILE* file = fopen(path, "r");
    if (file == NULL)
        return fail(error, error_size, "cannot read %s: %s", path, strerror(errno));

    char line[PKG_HOOK_LINE_MAX];
    char list_key[16] = {0};
    int  line_number  = 0;
    int  status       = 0;

    while (fgets(line, sizeof line, file) != NULL) {
        ++line_number;

        strip_comment(line);

        char* text = trim(line);

        if (*text == '\0')
            continue;

        if (text[0] == '-' && (text[1] == ' ' || text[1] == '\t' || text[1] == '\0')) {
            if (strcmp(list_key, "on") != 0) {
                status = fail(error, error_size, "%s:%d: list item outside 'on'", path,
                              line_number);

                break;
            }

            char* value = trim(text + 1);

            unquote(value);

            if (*value == '\0' || hook->on_count == PKG_HOOK_ON_MAX ||
                copy_text(hook->on[hook->on_count], sizeof hook->on[0], value) != 0) {
                status = fail(error, error_size, "%s:%d: invalid 'on' item", path,
                              line_number);

                break;
            }

            ++hook->on_count;

            continue;
        }

        char* colon = strchr(text, ':');
        if (colon == NULL) {
            status = fail(error, error_size, "%s:%d: expected 'key: value'", path,
                          line_number);

            break;
        }

        *colon = '\0';

        char* key   = trim(text);
        char* value = trim(colon + 1);

        unquote(value);

        if (copy_text(list_key, sizeof list_key, key) != 0) {
            status = fail(error, error_size, "%s:%d: unknown key '%s'", path, line_number,
                          key);

            break;
        }

        if (strcmp(key, "description") == 0) {
            if (copy_text(hook->description, sizeof hook->description, value) != 0) {
                status = fail(error, error_size, "%s:%d: description is too long", path,
                              line_number);

                break;
            }
        }
        else if (strcmp(key, "command") == 0) {
            if (copy_text(hook->command, sizeof hook->command, value) != 0) {
                status = fail(error, error_size, "%s:%d: command is too long", path,
                              line_number);

                break;
            }
        }
        else if (strcmp(key, "on") == 0) {
            if (*value == '\0')
                continue;

            if (hook->on_count == PKG_HOOK_ON_MAX ||
                copy_text(hook->on[hook->on_count], sizeof hook->on[0], value) != 0) {
                status = fail(error, error_size, "%s:%d: invalid 'on' item", path,
                              line_number);

                break;
            }

            ++hook->on_count;
        }
        else {
            status = fail(error, error_size, "%s:%d: unknown key '%s'", path, line_number,
                          key);

            break;
        }
    }

    if (status == 0 && ferror(file) != 0)
        status = fail(error, error_size, "%s: read failed: %s", path, strerror(errno));

    fclose(file);

    if (status == 0 && hook->command[0] == '\0')
        status = fail(error, error_size, "%s: missing 'command'", path);

    if (status == 0 && hook->on_count == 0)
        status = fail(error, error_size, "%s: missing 'on'", path);

    return status;
}

static int path_matches(const char* prefix, const char* path) {
    const size_t length = strlen(prefix);

    if (strncmp(prefix, path, length) != 0)
        return 0;

    return path[length] == '\0' || path[length] == '/';
}

static int already_listed(char names[][PKG_NAME_MAX], size_t count, const char* name) {
    for (size_t index = 0; index < count; ++index) {
        if (strcmp(names[index], name) == 0)
            return 1;
    }

    return 0;
}

size_t pkg_hook_match(const struct pkg_hook* hook, const struct pkg_state* state,
                      const char* const* changed, size_t changed_count,
                      char names[][PKG_NAME_MAX], size_t capacity) {
    size_t matched = 0;

    if (hook == NULL || state == NULL || changed == NULL)
        return 0;

    for (size_t item = 0; item < hook->on_count; ++item) {
        const char* trigger = hook->on[item];

        if (strncmp(trigger, "path:", 5) == 0) {
            const char* prefix = trigger + 5;

            while (*prefix == '/') {
                ++prefix;
            }

            if (*prefix == '\0')
                continue;

            for (size_t file = 0; file < state->file_count; ++file) {
                const struct pkg_state_file* record = &state->files[file];

                if (!path_matches(prefix, record->path))
                    continue;

                int is_changed = 0;

                for (size_t index = 0; index < changed_count; ++index) {
                    if (strcmp(changed[index], record->package) == 0)
                        is_changed = 1;
                }

                if (is_changed && matched < capacity &&
                    !already_listed(names, matched, record->package)) {
                    snprintf(names[matched], PKG_NAME_MAX, "%s", record->package);
                    ++matched;
                }
            }

            continue;
        }

        for (size_t index = 0; index < changed_count; ++index) {
            if (strcmp(changed[index], trigger) != 0)
                continue;

            if (matched < capacity && !already_listed(names, matched, changed[index])) {
                snprintf(names[matched], PKG_NAME_MAX, "%s", changed[index]);
                ++matched;
            }
        }
    }

    return matched;
}

static int run_hook(const struct pkg_hook* hook, const char* action,
                    char names[][PKG_NAME_MAX], size_t count, char* error,
                    size_t error_size) {
    char packages[PKG_HOOK_MAX * (PKG_NAME_MAX + 1)] = {0};

    size_t at = 0;

    for (size_t index = 0; index < count; ++index) {
        const int written = snprintf(packages + at, sizeof packages - at, "%s%s",
                                     index == 0 ? "" : " ", names[index]);

        if (written < 0 || (size_t) written >= sizeof packages - at)
            break;

        at += (size_t) written;
    }

    setenv("PKG_HOOK_PACKAGES", packages, 1);
    setenv("PKG_HOOK_ACTION", action, 1);
    // A hook must not re-enter the hook runner through a nested pkg call.
    setenv("PKG_HOOKS", "0", 1);

    if (hook->description[0] != '\0')
        fprintf(stderr, "pkg: hook %s: %s\n", hook->name, hook->description);
    else
        fprintf(stderr, "pkg: hook %s: %s\n", hook->name, hook->command);

    const int status = system(hook->command);

    unsetenv("PKG_HOOKS");

    if (status == -1)
        return fail(error, error_size, "hook %s: cannot run: %s", hook->name,
                    strerror(errno));

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return fail(error, error_size,
                    "hook %s failed (status %d); packages are installed", hook->name,
                    WIFEXITED(status) ? WEXITSTATUS(status) : -1);

    return 0;
}

void pkg_hooks_record(struct pkg_context* context, const char* name, int upgrade) {
    if (context == NULL || name == NULL)
        return;

    if (upgrade)
        context->changed_upgrade = 1;

    if (already_listed(context->changed, context->changed_count, name))
        return;

    if (context->changed_count == PKG_HOOK_MAX) {
        context->changed_overflow = 1;

        return;
    }

    snprintf(context->changed[context->changed_count], PKG_NAME_MAX, "%s", name);
    ++context->changed_count;
}

static int collect(DIR* directory, char names[][PKG_HOOK_NAME_MAX], size_t* count,
                   char* error, size_t error_size) {
    struct dirent* item = NULL;

    while ((item = readdir(directory)) != NULL) {
        const size_t length = strlen(item->d_name);

        if (length <= 5 || strcmp(item->d_name + length - 5, ".yaml") != 0)
            continue;

        if (*count == PKG_HOOK_MAX)
            return fail(error, error_size, "too many hooks in /etc/pkg/hooks");

        if (copy_text(names[*count], PKG_HOOK_NAME_MAX, item->d_name) != 0)
            return fail(error, error_size, "hook file name is too long");

        ++*count;
    }

    return 0;
}

static int compare_names(const void* left, const void* right) {
    return strcmp((const char*) left, (const char*) right);
}

int pkg_hooks_run_directory(struct pkg_context* context, const char* directory,
                            const char* action, char* error, size_t error_size) {
    if (context == NULL || directory == NULL || action == NULL ||
        context->changed_count == 0)
        return 0;

    if (context->changed_overflow != 0)
        fprintf(stderr, "pkg: hook: too many changed packages, hooks see the first %d\n",
                PKG_HOOK_MAX);

    DIR* dir = opendir(directory);
    if (dir == NULL) {
        if (errno == ENOENT)
            return 0;

        return fail(error, error_size, "cannot read %s: %s", directory, strerror(errno));
    }

    char   names[PKG_HOOK_MAX][PKG_HOOK_NAME_MAX];
    size_t count = 0;

    const int collected = collect(dir, names, &count, error, error_size);

    closedir(dir);

    if (collected != 0)
        return -1;

    qsort(names, count, PKG_HOOK_NAME_MAX, compare_names);

    const char* changed[PKG_HOOK_MAX];

    for (size_t index = 0; index < context->changed_count; ++index) {
        changed[index] = context->changed[index];
    }

    for (size_t index = 0; index < count; ++index) {
        char path[PKG_STORE_PATH_MAX];

        if (snprintf(path, sizeof path, "%s/%s", directory, names[index]) >=
            (int) sizeof path)
            return fail(error, error_size, "hook path is too long");

        struct pkg_hook hook;

        char reason[256] = {0};

        if (pkg_hook_parse(path, &hook, reason, sizeof reason) != 0)
            return fail(error, error_size, "%s", reason);

        char         matched[PKG_HOOK_MAX][PKG_NAME_MAX];
        const size_t matched_count =
            pkg_hook_match(&hook, &context->state, changed, context->changed_count,
                           matched, PKG_HOOK_MAX);

        if (matched_count == 0)
            continue;

        if (run_hook(&hook, action, matched, matched_count, error, error_size) != 0)
            return -1;
    }

    return 0;
}

int pkg_hooks_run(struct pkg_context* context, const char* action, char* error,
                  size_t error_size) {
    if (context == NULL || action == NULL || context->changed_count == 0)
        return 0;

    // Hooks are policy of the running system.  Installing into an image root
    // (the initrd build) must not rebuild the image it is building.
    if (strcmp(context->store.root, "/") != 0)
        return 0;

    const char* guard = getenv("PKG_HOOKS");

    if (guard != NULL && strcmp(guard, "0") == 0)
        return 0;

    char directory[PKG_STORE_PATH_MAX];

    pkg_store_path(&context->store, "etc/pkg/hooks", directory, sizeof directory);

    return pkg_hooks_run_directory(context, directory, action, error, error_size);
}
