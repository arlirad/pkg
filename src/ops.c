#include "ops.h"

#include "accounts.h"
#include "constraint.h"
#include "inflate.h"
#include "manifest.h"
#include "pkg.h"
#include "sha256.h"
#include "tar.h"
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define manifest_limit (1u << 20)

static int fail(char* error, size_t size, const char* format, ...)
    __attribute__((format(printf, 3, 4)));

static int fail(char* error, size_t size, const char* format, ...) {
    if (error != NULL && size != 0) {
        va_list arguments;

        va_start(arguments, format);
        vsnprintf(error, size, format, arguments);
        va_end(arguments);
    }

    return -1;
}

/// Refuse to replace a file when its filesystem cannot also hold the incoming
/// copy.  The backup keeps the old file alive until the transaction commits,
/// so both copies must fit at once.
static int require_space(const char* directory, unsigned long long needed, char* error,
                         size_t error_size) {
    struct statvfs info;

    if (statvfs(directory, &info) != 0)
        return fail(error, error_size, "cannot inspect free space at %s: %s", directory,
                    strerror(errno));

    const unsigned long long available =
        (unsigned long long) info.f_bavail * (unsigned long long) info.f_frsize;

    if (needed > available)
        return fail(error, error_size,
                    "not enough space at %s for %llu bytes: %llu available", directory,
                    needed, available);

    return 0;
}

/// rename() cannot cross filesystems.  Fall back to a faithful copy so the
/// transaction can still keep the old file before replacing it.
static int copy_backup(const char* source, const char* destination, char* error,
                       size_t error_size) {
    const int input = open(source, O_RDONLY);

    if (input < 0)
        return fail(error, error_size, "cannot open %s for backup: %s", source,
                    strerror(errno));

    struct stat info;

    if (fstat(input, &info) != 0) {
        const int saved = errno;

        close(input);

        return fail(error, error_size, "cannot inspect %s for backup: %s", source,
                    strerror(saved));
    }

    const int output =
        open(destination, O_WRONLY | O_CREAT | O_EXCL, info.st_mode & 07777);

    if (output < 0) {
        const int saved = errno;

        close(input);

        return fail(error, error_size, "cannot create %s for backup: %s", destination,
                    strerror(saved));
    }

    char buffer[16384];
    int  status = 0;
    int  saved  = 0;

    for (;;) {
        const ssize_t got = read(input, buffer, sizeof buffer);

        if (got < 0) {
            status = -1;
            saved  = errno;

            break;
        }

        if (got == 0)
            break;

        ssize_t done = 0;

        while (done < got) {
            const ssize_t wrote = write(output, buffer + done, (size_t) (got - done));

            if (wrote < 0) {
                status = -1;
                saved  = errno;

                break;
            }

            done += wrote;
        }

        if (status != 0)
            break;
    }

    if (status == 0 && fchmod(output, info.st_mode & 07777) != 0) {
        status = -1;
        saved  = errno;
    }

    if (status == 0 && fchown(output, info.st_uid, info.st_gid) != 0) {
        status = -1;
        saved  = errno;
    }

    if (status == 0 && fsync(output) != 0) {
        status = -1;
        saved  = errno;
    }

    if (close(output) != 0 && status == 0) {
        status = -1;
        saved  = errno;
    }

    close(input);

    if (status != 0) {
        remove(destination);

        return fail(error, error_size, "cannot copy %s to %s for backup: %s", source,
                    destination, strerror(saved));
    }

    return 0;
}

static int copy_text(char* destination, size_t capacity, const char* source) {
    const size_t length = strlen(source);
    if (length >= capacity)
        return -1;

    memcpy(destination, source, length + 1);

    return 0;
}

static int remove_tree(const char* path) {
    // Collect the whole directory first and delete it afterwards: a directory
    // iterator read while entries disappear can skip the next one (the tmpfs
    // iterates by slot), and rescanning after every deletion is quadratic on
    // a package-sized tree.
    DIR* directory = opendir(path);
    if (directory == NULL)
        return remove(path) == 0 || errno == ENOENT ? 0 : -1;

    size_t count    = 0;
    size_t capacity = 0;

    char(*names)[PKG_PATH_MAX] = NULL;

    int failed = 0;

    struct dirent* entry;

    while ((entry = readdir(directory)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;

        if (count == capacity) {
            const size_t next = capacity == 0 ? 64 : capacity * 2;

            char(*grown)[PKG_PATH_MAX] = realloc(names, next * sizeof *names);

            if (grown == NULL) {
                failed = 1;

                break;
            }

            names    = grown;
            capacity = next;
        }

        snprintf(names[count++], PKG_PATH_MAX, "%s/%s", path, entry->d_name);
    }

    closedir(directory);

    for (size_t index = 0; !failed && index < count; ++index) {
        // One syscall for the common file case; only a directory that is not
        // empty needs the recursive path.
        if (remove(names[index]) == 0 || errno == ENOENT)
            continue;

        struct stat info;

        if (lstat(names[index], &info) == 0 && S_ISDIR(info.st_mode)) {
            if (remove_tree(names[index]) != 0)
                failed = 1;
        }
        else {
            failed = 1;
        }
    }

    free(names);

    if (failed)
        return -1;

    return rmdir(path) == 0 || errno == ENOENT ? 0 : -1;
}

static int file_exists(const char* path) {
    struct stat info;

    return lstat(path, &info) == 0;
}

static int hash_file(const char* path, char hex[PKG_SHA256_HEX_SIZE], char* error,
                     size_t error_size) {
    FILE* file = fopen(path, "rb");
    if (file == NULL)
        return fail(error, error_size, "cannot read %s", path);

    struct pkg_sha256 context;

    unsigned char buffer[16384];
    size_t        got;

    pkg_sha256_init(&context);

    while ((got = fread(buffer, 1, sizeof buffer, file)) != 0) {
        pkg_sha256_update(&context, buffer, got);
    }

    const int failed = ferror(file) != 0;

    fclose(file);

    if (failed)
        return fail(error, error_size, "cannot read %s", path);

    unsigned char digest[PKG_SHA256_DIGEST_SIZE];

    pkg_sha256_final(&context, digest);
    pkg_sha256_hex(digest, hex);

    return 0;
}

static int read_text(const char* path, char** text, size_t* length, size_t limit,
                     char* error, size_t error_size) {
    FILE* file = fopen(path, "rb");
    if (file == NULL)
        return fail(error, error_size, "cannot open %s", path);

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);

        return fail(error, error_size, "cannot read %s", path);
    }

    const long size = ftell(file);

    if (size < 0 || (size_t) size > limit) {
        fclose(file);

        return fail(error, error_size, "%s is too large", path);
    }

    rewind(file);

    char* buffer = malloc((size_t) size + 1);
    if (buffer == NULL) {
        fclose(file);

        return fail(error, error_size, "out of memory");
    }

    if (size != 0 && fread(buffer, 1, (size_t) size, file) != (size_t) size) {
        free(buffer);
        fclose(file);

        return fail(error, error_size, "cannot read %s", path);
    }

    buffer[size] = '\0';

    fclose(file);

    *text   = buffer;
    *length = (size_t) size;

    return 0;
}

static int write_text(const char* path, const char* text, size_t length, char* error,
                      size_t error_size) {
    char temporary[PKG_STORE_PATH_MAX];

    snprintf(temporary, sizeof temporary, "%s.tmp", path);

    FILE* file = fopen(temporary, "wb");
    if (file == NULL)
        return fail(error, error_size, "cannot write %s", path);

    const int ok = fwrite(text, 1, length, file) == length && fflush(file) == 0 &&
                   fsync(fileno(file)) == 0;

    if (fclose(file) != 0 || !ok) {
        remove(temporary);

        return fail(error, error_size, "cannot write %s", path);
    }

    if (rename(temporary, path) != 0) {
        remove(temporary);

        return fail(error, error_size, "cannot replace %s", path);
    }

    return 0;
}

static void state_path(const struct pkg_context* context, char* out, size_t capacity) {
    pkg_store_path(&context->store, "var/pkg/db.db", out, capacity);
}

static void legacy_state_path(const struct pkg_context* context, char* out,
                              size_t capacity) {
    pkg_store_path(&context->store, "var/pkg/state.json", out, capacity);
}

static void index_cache_path(const struct pkg_context* context, char* out,
                             size_t capacity) {
    pkg_store_path(&context->store, "var/pkg/index.json", out, capacity);
}

static void index_repo_path(const struct pkg_context* context, char* out,
                            size_t capacity) {
    pkg_store_path(&context->store, "var/pkg/index.repo", out, capacity);
}

static int load_index(struct pkg_context* context, char* error, size_t error_size) {
    if (context->have_index)
        return 0;

    char path[PKG_STORE_PATH_MAX];

    index_cache_path(context, path, sizeof path);

    if (!file_exists(path))
        return fail(error, error_size, "no cached index: run pkg -s first");

    char* text = NULL;

    size_t length = 0;

    if (read_text(path, &text, &length, 16u << 20, error, error_size) != 0)
        return -1;

    const int status = pkg_index_parse(text, length, &context->index, error, error_size);

    free(text);

    if (status != 0)
        return -1;

    char repo_path[PKG_STORE_PATH_MAX];

    index_repo_path(context, repo_path, sizeof repo_path);

    if (read_text(repo_path, &text, &length, PKG_CONFIG_MAX_REPOS * PKG_URL_MAX, error,
                  error_size) == 0) {
        // One index URL per synced repository; the first one is the fallback
        // for entries that carry no provenance.
        size_t end = 0;

        while (end < length && text[end] != '\n' && text[end] != '\r') {
            ++end;
        }

        text[end] = '\0';

        copy_text(context->index_url, sizeof context->index_url, text);
        free(text);
    }

    // The cached index is authoritative for the root's architecture and
    // repository, so a root that only ever installed keeps reporting them.
    if (context->state.arch[0] == '\0' && context->index.arch[0] != '\0')
        copy_text(context->state.arch, sizeof context->state.arch, context->index.arch);

    if (context->state.repo[0] == '\0' && context->index_url[0] != '\0')
        copy_text(context->state.repo, sizeof context->state.repo, context->index_url);

    context->have_index = 1;

    return 0;
}

int pkg_context_open(struct pkg_context* context, const char* root,
                     const char* config_path, char* error, size_t error_size) {
    memset(context, 0, sizeof *context);

    if (pkg_store_open(&context->store, root, error, error_size) != 0)
        return -1;

    if (config_path != NULL &&
        pkg_config_load(config_path, &context->config, error, error_size) != 0)
        return -1;

    char path[PKG_STORE_PATH_MAX];
    char legacy[PKG_STORE_PATH_MAX];

    state_path(context, path, sizeof path);
    legacy_state_path(context, legacy, sizeof legacy);

    if (pkg_state_load(path, legacy, &context->state, error, error_size) != 0)
        return -1;

    return 0;
}

void pkg_context_close(struct pkg_context* context) {
    pkg_state_free(&context->state);
    pkg_index_free(&context->index);
}

/// Move the versions of `source` that `target` does not have yet.  Package
/// names and version strings are the merge keys: the first repository in the
/// configuration wins, so later duplicates are dropped.
static int merge_index(struct pkg_index* target, struct pkg_index* source, char* error,
                       size_t error_size) {
    for (size_t index = 0; index < source->package_count; ++index) {
        struct pkg_index_package* incoming = &source->packages[index];
        struct pkg_index_package* present  = NULL;

        for (size_t position = 0; position < target->package_count; ++position) {
            if (strcmp(target->packages[position].name, incoming->name) == 0)
                present = &target->packages[position];
        }

        if (present == NULL) {
            struct pkg_index_package* grown =
                realloc(target->packages, (target->package_count + 1) * sizeof *grown);
            if (grown == NULL)
                return fail(error, error_size, "out of memory");

            target->packages                          = grown;
            target->packages[target->package_count++] = *incoming;

            // Ownership of the versions moved into the target.
            incoming->versions      = NULL;
            incoming->version_count = 0;

            continue;
        }

        for (size_t version = 0; version < incoming->version_count; ++version) {
            struct pkg_index_version* candidate = &incoming->versions[version];

            if (pkg_index_find_version(present, candidate->version) != NULL)
                continue;

            struct pkg_index_version* grown =
                realloc(present->versions, (present->version_count + 1) * sizeof *grown);
            if (grown == NULL)
                return fail(error, error_size, "out of memory");

            present->versions                           = grown;
            present->versions[present->version_count++] = *candidate;

            candidate->dependencies     = NULL;
            candidate->dependency_count = 0;
        }
    }

    for (size_t group = 0; group < source->group_count; ++group) {
        const struct pkg_index_group* incoming = &source->groups[group];

        struct pkg_index_group* present = NULL;

        for (size_t position = 0; position < target->group_count; ++position) {
            if (strcmp(target->groups[position].name, incoming->name) == 0)
                present = &target->groups[position];
        }

        if (present == NULL) {
            if (target->group_count == PKG_MAX_GROUPS)
                return fail(error, error_size, "too many groups");

            struct pkg_index_group* grown =
                realloc(target->groups, (target->group_count + 1) * sizeof *grown);
            if (grown == NULL)
                return fail(error, error_size, "out of memory");

            target->groups                        = grown;
            target->groups[target->group_count++] = *incoming;

            continue;
        }

        for (size_t member = 0; member < incoming->member_count; ++member) {
            int known = 0;

            for (size_t have = 0; have < present->member_count; ++have) {
                if (strcmp(present->members[have], incoming->members[member]) == 0)
                    known = 1;
            }

            if (known)
                continue;

            if (present->member_count == PKG_GROUP_MEMBERS_MAX)
                return fail(error, error_size, "group %s has too many members",
                            present->name);

            memcpy(present->members[present->member_count], incoming->members[member],
                   PKG_NAME_MAX);
            ++present->member_count;
        }
    }

    return 0;
}

/// Fetch one repository index, stamp every version with the index it came
/// from, and merge it into `merged`.
static int sync_one(struct pkg_context* context, const char* repository, const char* arch,
                    struct pkg_index* merged, char* error, size_t error_size) {
    char url[PKG_STORE_PATH_MAX];

    pkg_store_index_url(repository, arch, url, sizeof url);

    char temporary[PKG_STORE_PATH_MAX];

    pkg_store_path(&context->store, "var/pkg/tmp/index.json.new", temporary,
                   sizeof temporary);

    if (pkg_store_fetch(url, temporary, NULL, NULL, error, error_size) != 0)
        return -1;

    char* text = NULL;

    size_t length = 0;

    if (read_text(temporary, &text, &length, 16u << 20, error, error_size) != 0) {
        remove(temporary);

        return -1;
    }

    struct pkg_index parsed;

    if (pkg_index_parse(text, length, &parsed, error, error_size) != 0) {
        free(text);
        remove(temporary);

        return -1;
    }

    free(text);
    remove(temporary);

    if (strcmp(parsed.arch, arch) != 0) {
        pkg_index_free(&parsed);

        return fail(error, error_size, "index is for %s, not %s", parsed.arch, arch);
    }

    for (size_t package = 0; package < parsed.package_count; ++package) {
        for (size_t version = 0; version < parsed.packages[package].version_count;
             ++version) {
            copy_text(parsed.packages[package].versions[version].index_url,
                      sizeof parsed.packages[package].versions[version].index_url, url);
        }
    }

    const size_t count = parsed.package_count;

    if (merge_index(merged, &parsed, error, error_size) != 0) {
        pkg_index_free(&parsed);

        return -1;
    }

    pkg_index_free(&parsed);

    printf("synced %s (%zu package(s))\n", url, count);

    return 0;
}

/// Write the repository list the cache came from, one index URL per line.
static int record_repositories(const struct pkg_context* context, const char* const* urls,
                               size_t count, char* error, size_t error_size) {
    char path[PKG_STORE_PATH_MAX];

    index_repo_path(context, path, sizeof path);

    char record[PKG_CONFIG_MAX_REPOS * PKG_URL_MAX];

    size_t used = 0;

    for (size_t index = 0; index < count; ++index) {
        const int written =
            snprintf(record + used, sizeof record - used, "%s\n", urls[index]);

        if (written < 0 || (size_t) written >= sizeof record - used)
            return fail(error, error_size, "too many repositories");

        used += (size_t) written;
    }

    return write_text(path, record, used, error, error_size);
}

int pkg_op_sync(struct pkg_context* context, const char* repo, const char* arch,
                char* error, size_t error_size) {
    if (arch == NULL || arch[0] == '\0')
        return fail(error, error_size, "no target architecture");

    // Explicitly named repository (URL, directory or configured name) wins;
    // otherwise every configured repository is synced.
    const char* selected[PKG_CONFIG_MAX_REPOS];

    size_t count = 0;

    if (repo != NULL) {
        const char* resolved = pkg_config_repo(&context->config, repo);

        if (resolved == NULL || resolved[0] == '\0')
            return fail(error, error_size,
                        "no repository: pass --repo or configure "
                        "/etc/pkg.yaml");

        selected[count++] = resolved;
    }
    else {
        for (size_t index = 0; index < context->config.repo_count; ++index) {
            if (context->config.repos[index].url[0] != '\0')
                selected[count++] = context->config.repos[index].url;
        }

        if (count == 0)
            return fail(error, error_size,
                        "no repository: pass --repo or configure "
                        "/etc/pkg.yaml");
    }

    char index_urls[PKG_CONFIG_MAX_REPOS][PKG_STORE_PATH_MAX];

    struct pkg_index merged = {0};

    merged.schema = 2;

    copy_text(merged.arch, sizeof merged.arch, arch);

    for (size_t index = 0; index < count; ++index) {
        pkg_store_index_url(selected[index], arch, index_urls[index],
                            sizeof index_urls[index]);

        if (sync_one(context, selected[index], arch, &merged, error, error_size) != 0) {
            pkg_index_free(&merged);

            return -1;
        }
    }

    const char* urls[PKG_CONFIG_MAX_REPOS];

    for (size_t index = 0; index < count; ++index) {
        urls[index] = index_urls[index];
    }

    char cache[PKG_STORE_PATH_MAX];

    index_cache_path(context, cache, sizeof cache);

    char temporary[PKG_STORE_PATH_MAX];

    pkg_store_path(&context->store, "var/pkg/tmp/index.json.new", temporary,
                   sizeof temporary);

    if (pkg_index_write(&merged, temporary, error, error_size) != 0) {
        pkg_index_free(&merged);

        return -1;
    }

    if (rename(temporary, cache) != 0) {
        pkg_index_free(&merged);
        remove(temporary);

        return fail(error, error_size, "cannot install the cached index");
    }

    if (record_repositories(context, urls, count, error, error_size) != 0) {
        pkg_index_free(&merged);

        return -1;
    }

    pkg_index_free(&context->index);

    context->index      = merged;
    context->have_index = 1;

    copy_text(context->index_url, sizeof context->index_url, index_urls[0]);

    if (context->state.arch[0] == '\0')
        copy_text(context->state.arch, sizeof context->state.arch, arch);
    else if (strcmp(context->state.arch, arch) != 0)
        return fail(error, error_size, "root is for %s, not %s", context->state.arch,
                    arch);

    copy_text(context->state.repo, sizeof context->state.repo, index_urls[0]);

    return 0;
}

/* ---- install --------------------------------------------------------- */

struct plan_entry {
    const struct pkg_index_package* package;
    const struct pkg_index_version* version;
    int explicit;
};

struct plan {
    struct plan_entry entries[64];
    size_t            count;
};

static struct plan_entry* plan_find(struct plan* plan, const char* name) {
    for (size_t index = 0; index < plan->count; ++index) {
        if (strcmp(plan->entries[index].package->name, name) == 0)
            return &plan->entries[index];
    }

    return NULL;
}

static int plan_add(struct pkg_context* context, struct plan* plan, const char* name,
                    const struct pkg_constraint* constraint, int explicit, int depth,
                    char* error, size_t error_size) {
    if (depth > 32)
        return fail(error, error_size, "dependency graph is too deep");

    struct plan_entry* existing = plan_find(plan, name);
    if (existing != NULL) {
        if (explicit)
            existing->explicit = 1;

        if (constraint != NULL) {
            struct pkg_version version;

            pkg_version_parse(existing->version->version, &version);

            if (!pkg_constraint_satisfied(constraint, &version))
                return fail(error, error_size, "conflicting constraints on %s", name);
        }

        return 0;
    }

    const struct pkg_index_package* package = pkg_index_find(&context->index, name);
    if (package == NULL)
        return fail(error, error_size, "package %s is not in the index", name);

    const struct pkg_index_version* version = pkg_index_best(package, constraint);
    if (version == NULL)
        return fail(error, error_size, "no version of %s satisfies the constraint", name);

    if (plan->count == sizeof plan->entries / sizeof plan->entries[0])
        return fail(error, error_size, "too many packages to install");

    plan->entries[plan->count++] = (struct plan_entry){package, version, explicit};

    for (size_t index = 0; index < version->dependency_count; ++index) {
        const struct pkg_dependency* dependency = &version->dependencies[index];

        struct pkg_constraint parsed;

        if (dependency->constraint[0] != '\0' &&
            !pkg_constraint_parse(dependency->constraint, &parsed))
            return fail(error, error_size, "invalid constraint for %s", dependency->name);

        const struct pkg_constraint* pointer =
            dependency->constraint[0] != '\0' ? &parsed : NULL;

        if (plan_add(context, plan, dependency->name, pointer, 0, depth + 1, error,
                     error_size) != 0)
            return -1;
    }

    return 0;
}

struct transaction {
    struct pkg_context* context;
    char                staging[PKG_STORE_PATH_MAX];
    char                archive[PKG_STORE_PATH_MAX];
    char (*moved)[PKG_PATH_MAX];
    size_t moved_count;
    char (*backed)[PKG_PATH_MAX];
    size_t backed_count;
    char (*digests)[PKG_SHA256_HEX_SIZE];
    unsigned(*modes);
    int(*configs);
    size_t file_count;
};

static int report_width(void) {
    if (!isatty(STDOUT_FILENO))
        return 0;

    struct winsize window;

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &window) == 0 && window.ws_col != 0)
        return window.ws_col;

    return 80;
}

/// Columns kept free after the closing bracket for a percentage.
static const size_t install_progress_percent_reserve = 5;

struct install_progress {
    const char* name;
    const char* version;
    size_t      total;
    size_t      done;
    size_t      last_filled;
    size_t      label_width;
    size_t      width;
    int         active;
};

static void install_progress_draw(struct install_progress* progress) {
    if (!progress->active)
        return;

    size_t filled = progress->total != 0
                        ? (progress->done * progress->width) / progress->total
                        : progress->width;

    if (filled > progress->width)
        filled = progress->width;

    if (filled == progress->last_filled)
        return;

    progress->last_filled = filled;

    const size_t label = strlen(progress->name) + 1 + strlen(progress->version);

    printf("\r%s-%s", progress->name, progress->version);

    for (size_t index = label; index < progress->label_width; ++index) {
        putchar(' ');
    }

    putchar('[');

    for (size_t index = 0; index < progress->width; ++index) {
        putchar(index < filled ? '#' : '-');
    }

    putchar(']');
    fflush(stdout);
}

static void install_progress_start(struct install_progress* progress, const char* name,
                                   const char* version, size_t label_width,
                                   size_t total) {
    const size_t terminal = (size_t) report_width();

    progress->name        = name;
    progress->version     = version;
    progress->total       = total;
    progress->done        = 0;
    progress->last_filled = (size_t) -1;
    progress->label_width = label_width;
    progress->width       = terminal > label_width + 2 + install_progress_percent_reserve
                                ? terminal - label_width - 2 - install_progress_percent_reserve
                                : 1;
    progress->active      = isatty(STDOUT_FILENO) != 0;

    install_progress_draw(progress);
}

static void install_progress_advance(struct install_progress* progress) {
    ++progress->done;

    install_progress_draw(progress);
}

static void install_progress_stop(struct install_progress* progress) {
    if (!progress->active)
        return;

    putchar('\n');
    fflush(stdout);

    progress->active = 0;
}

static void install_progress_download(void* context, size_t done) {
    struct install_progress* progress = context;

    progress->done = done;

    install_progress_draw(progress);
}

static void install_progress_complete(struct install_progress* progress) {
    if (!progress->active)
        return;

    progress->done = progress->total;

    install_progress_draw(progress);
    install_progress_stop(progress);
}

struct install_sink {
    struct transaction*             transaction;
    const struct plan_entry*        plan;
    char*                           error;
    size_t                          error_size;
    size_t                          label_width;
    int                             status;
    int                             have_manifest;
    char*                           json;
    size_t                          json_size;
    size_t                          json_used;
    struct pkg_manifest             manifest;
    size_t                          file_index;
    const struct pkg_manifest_file* current;
    FILE*                           output;
    struct pkg_sha256               digest;
    struct pkg_tar                  tar;
    struct install_progress         progress;
};

static int validate_state_directories(const char* root, char* error, size_t error_size);
static int create_staging(struct transaction* transaction, const char* root, char* error,
                          size_t error_size);

static int sink_abort(struct install_sink* sink) {
    // The failing helper already wrote the reason.
    sink->status = -1;

    return -1;
}

static int sink_fail(struct install_sink* sink, const char* format, ...) {
    sink->status = -1;

    if (sink->error == NULL || sink->error_size == 0)
        return -1;

    va_list arguments;

    va_start(arguments, format);
    vsnprintf(sink->error, sink->error_size, format, arguments);
    va_end(arguments);

    return -1;
}

static int sink_entry(void* context, const struct pkg_tar_entry* entry) {
    struct install_sink* sink = context;

    if (sink->status != 0)
        return -1;

    if (!sink->have_manifest) {
        if (strcmp(entry->path, "package.json") != 0 || entry->type != pkg_tar_file)
            return sink_fail(sink, "archive does not start with package.json");

        if (entry->size > manifest_limit)
            return sink_fail(sink, "package.json is too large");

        sink->json_size = (size_t) entry->size;
        sink->json      = malloc(sink->json_size + 1);

        if (sink->json == NULL)
            return sink_fail(sink, "out of memory");

        return 0;
    }

    if (sink->file_index >= sink->manifest.file_count)
        return sink_fail(sink, "archive has entries beyond the manifest");

    const struct pkg_manifest_file* file = &sink->manifest.files[sink->file_index];

    if (strcmp(entry->path, file->path) != 0 ||
        entry->type != (file->is_dir ? pkg_tar_dir : pkg_tar_file) ||
        entry->size != file->size)
        return sink_fail(sink, "archive entry %s does not match the manifest",
                         entry->path);

    char target[PKG_STORE_PATH_MAX];

    pkg_store_join(sink->transaction->staging, file->path, target, sizeof target);

    if (file->is_dir) {
        if (pkg_store_mkdirs(target, sink->error, sink->error_size) != 0)
            return sink_abort(sink);

        sink->current = file;

        return 0;
    }

    char parent[PKG_STORE_PATH_MAX];

    snprintf(parent, sizeof parent, "%s", target);

    char* slash = strrchr(parent, '/');
    if (slash != NULL) {
        *slash = '\0';

        if (pkg_store_mkdirs(parent, sink->error, sink->error_size) != 0)
            return sink_abort(sink);
    }

    sink->current = file;
    sink->output  = fopen(target, "wb");

    if (sink->output == NULL)
        return sink_fail(sink, "cannot create %s", file->path);

    pkg_sha256_init(&sink->digest);

    return 0;
}

static int sink_data(void* context, const void* bytes, size_t length) {
    struct install_sink* sink = context;

    if (sink->status != 0)
        return -1;

    if (!sink->have_manifest) {
        if (sink->json_used > sink->json_size ||
            length > sink->json_size - sink->json_used)
            return sink_fail(sink, "package.json is larger than announced");

        memcpy(sink->json + sink->json_used, bytes, length);

        sink->json_used += length;

        return 0;
    }

    if (sink->output == NULL || sink->current == NULL)
        return sink_fail(sink, "archive data outside a member");

    pkg_sha256_update(&sink->digest, bytes, length);

    if (fwrite(bytes, 1, length, sink->output) != length)
        return sink_fail(sink, "cannot write %s", sink->current->path);

    return 0;
}

static int sink_end(void* context) {
    struct install_sink* sink = context;

    if (sink->status != 0)
        return -1;

    if (!sink->have_manifest) {
        if (sink->json_used != sink->json_size)
            return sink_fail(sink, "truncated package.json");

        if (pkg_manifest_parse(sink->json, sink->json_used, &sink->manifest, sink->error,
                               sink->error_size) != 0)
            return sink_abort(sink);

        if (strcmp(sink->manifest.name, sink->plan->package->name) != 0 ||
            strcmp(sink->manifest.version, sink->plan->version->version) != 0)
            return sink_fail(sink, "manifest identity does not match the index");

        if (create_staging(sink->transaction, sink->transaction->context->store.root,
                           sink->error, sink->error_size) != 0)
            return sink_abort(sink);

        sink->have_manifest = 1;

        install_progress_start(&sink->progress, sink->plan->package->name,
                               sink->plan->version->version, sink->label_width,
                               sink->manifest.file_count);

        return 0;
    }

    const struct pkg_manifest_file* file = sink->current;
    if (file == NULL)
        return sink_fail(sink, "archive member without a header");

    if (!file->is_dir) {
        if (sink->output == NULL)
            return sink_fail(sink, "archive data outside a member");

        FILE* output = sink->output;

        sink->output = NULL;

        if (fclose(output) != 0)
            return sink_fail(sink, "cannot write %s", file->path);

        unsigned char raw[PKG_SHA256_DIGEST_SIZE];
        char          text[PKG_SHA256_HEX_SIZE];

        pkg_sha256_final(&sink->digest, raw);
        pkg_sha256_hex(raw, text);

        if (strcmp(text, file->sha256) != 0)
            return sink_fail(sink, "digest mismatch for %s", file->path);
    }

    sink->current = NULL;

    ++sink->file_index;

    install_progress_advance(&sink->progress);

    return 0;
}

/// The gzip decoder's sink: every decompressed chunk runs through the tar
/// parser, which in turn dispatches members to the install sink above.  The
/// archive is therefore never spooled back to disk.
static int install_feed(void* context, const void* bytes, size_t length) {
    struct install_sink* sink = context;

    return pkg_tar_feed(&sink->tar, bytes, length, sink->error, sink->error_size);
}

static void rollback(struct transaction* transaction) {
    for (size_t index = 0; index < transaction->moved_count; ++index) {
        char target[PKG_STORE_PATH_MAX];

        pkg_store_path(&transaction->context->store, transaction->moved[index], target,
                       sizeof target);

        remove(target);
    }

    for (size_t index = 0; index < transaction->backed_count; ++index) {
        char source[PKG_STORE_PATH_MAX];
        char backup_root[PKG_STORE_PATH_MAX];
        char target[PKG_STORE_PATH_MAX];

        pkg_store_join(transaction->staging, "backup", backup_root, sizeof backup_root);
        pkg_store_join(backup_root, transaction->backed[index], source, sizeof source);
        pkg_store_path(&transaction->context->store, transaction->backed[index], target,
                       sizeof target);

        if (rename(source, target) != 0 && errno == EXDEV) {
            remove(target);

            if (copy_backup(source, target, NULL, 0) == 0)
                unlink(source);
        }
    }
}

static int commit(struct transaction* transaction, const struct pkg_manifest* manifest,
                  const char* explicit_name, char* error, size_t error_size) {
    struct pkg_state* state = &transaction->context->state;

    for (size_t index = 0; index < manifest->file_count; ++index) {
        const struct pkg_manifest_file* file = &manifest->files[index];

        char target[PKG_STORE_PATH_MAX];

        pkg_store_path(&transaction->context->store, file->path, target, sizeof target);

        const struct pkg_state_file* owner = pkg_state_find_file(state, file->path);

        if (owner != NULL && strcmp(owner->package, manifest->name) != 0)
            return fail(error, error_size, "%s is owned by %s", file->path,
                        owner->package);

        if (file->is_dir) {
            if (pkg_store_mkdirs(target, error, error_size) != 0)
                return -1;

            continue;
        }

        char parent[PKG_STORE_PATH_MAX];

        snprintf(parent, sizeof parent, "%s", target);

        char* slash = strrchr(parent, '/');
        if (slash != NULL) {
            *slash = '\0';

            if (pkg_store_mkdirs(parent, error, error_size) != 0)
                return -1;
        }

        const int exists = file_exists(target);

        // A configuration file left behind by an earlier remove (or written by
        // the user before the package was installed) is adopted, never
        // clobbered; everything else must be unmanaged to be replaced.
        if (exists && owner == NULL && !file->is_config)
            return fail(error, error_size, "%s exists and is not managed by pkg",
                        file->path);

        char staged[PKG_STORE_PATH_MAX];

        pkg_store_join(transaction->staging, file->path, staged, sizeof staged);

        if (exists && file->is_config) {
            char current[PKG_SHA256_HEX_SIZE];

            if (hash_file(target, current, error, error_size) != 0)
                return -1;

            const char* reference = owner != NULL ? owner->sha256 : NULL;

            const int untouched = reference != NULL && strcmp(current, reference) == 0;
            const int already   = strcmp(current, file->sha256) == 0;

            if (!untouched) {
                if (!already) {
                    char keep[PKG_STORE_PATH_MAX];

                    snprintf(keep, sizeof keep, "%s.pkg-new", target);

                    remove(keep);

                    if (rename(staged, keep) != 0)
                        return fail(error, error_size,
                                    "cannot keep the new default for %s", file->path);
                }

                continue;
            }
        }

        if (exists) {
            char backup_root[PKG_STORE_PATH_MAX];
            char backup[PKG_STORE_PATH_MAX];

            // Backups live in their own subtree: the staging path still holds
            // the new file, so using it as the backup name would restore the
            // old file over the new one.
            pkg_store_join(transaction->staging, "backup", backup_root,
                           sizeof backup_root);
            pkg_store_join(backup_root, file->path, backup, sizeof backup);

            char backup_dir[PKG_STORE_PATH_MAX];

            snprintf(backup_dir, sizeof backup_dir, "%s", backup);

            char* cut = strrchr(backup_dir, '/');
            if (cut != NULL) {
                *cut = '\0';

                if (pkg_store_mkdirs(backup_dir, error, error_size) != 0)
                    return -1;
            }

            struct stat staged_info;

            if (stat(staged, &staged_info) != 0)
                return fail(error, error_size, "cannot inspect %s: %s", staged,
                            strerror(errno));

            if (require_space(backup_root, (unsigned long long) staged_info.st_size,
                              error, error_size) != 0)
                return -1;

            if (rename(target, backup) != 0) {
                const int saved = errno;

                if (saved == EXDEV) {
                    if (copy_backup(target, backup, error, error_size) != 0)
                        return -1;

                    if (unlink(target) != 0)
                        return fail(error, error_size,
                                    "cannot remove %s after copying it to %s: %s", target,
                                    backup, strerror(errno));
                }
                else {
                    return fail(error, error_size, "cannot back up %s to %s: %s", target,
                                backup, strerror(saved));
                }
            }

            char(*grown)[PKG_PATH_MAX] = realloc(
                transaction->backed, (transaction->backed_count + 1) * sizeof *grown);

            if (grown == NULL)
                return fail(error, error_size, "out of memory");

            transaction->backed = grown;

            snprintf(transaction->backed[transaction->backed_count++], PKG_PATH_MAX, "%s",
                     file->path);
        }

        if (rename(staged, target) != 0)
            return fail(error, error_size, "cannot install %s", file->path);

        char(*grown)[PKG_PATH_MAX] =
            realloc(transaction->moved, (transaction->moved_count + 1) * sizeof *grown);

        if (grown == NULL)
            return fail(error, error_size, "out of memory");

        transaction->moved = grown;

        snprintf(transaction->moved[transaction->moved_count++], PKG_PATH_MAX, "%s",
                 file->path);

        chmod(target, file->mode);
    }

    // Accounts are created after the files are in place: sshd and friends
    // expect the home directory to exist, and a failure here is reported with
    // the accounts already made (the files are installed by then too).
    if (pkg_accounts_apply(transaction->context->store.root, manifest, error,
                           error_size) != 0)
        return -1;

    // Replace the package's file records with the new ones.
    size_t kept = 0;

    for (size_t index = 0; index < state->file_count; ++index) {
        if (strcmp(state->files[index].package, manifest->name) == 0)
            continue;

        state->files[kept++] = state->files[index];
    }

    state->file_count = kept;

    for (size_t index = 0; index < manifest->file_count; ++index) {
        const struct pkg_manifest_file* file = &manifest->files[index];

        if (file->is_dir)
            continue;

        struct pkg_state_file* grown =
            realloc(state->files, (state->file_count + 1) * sizeof *grown);
        if (grown == NULL)
            return fail(error, error_size, "out of memory");

        state->files = grown;

        struct pkg_state_file* record = &state->files[state->file_count++];

        memset(record, 0, sizeof *record);
        snprintf(record->path, sizeof record->path, "%s", file->path);
        snprintf(record->package, sizeof record->package, "%s", manifest->name);
        snprintf(record->sha256, sizeof record->sha256, "%s", file->sha256);

        record->mode   = file->mode;
        record->config = file->is_config;
    }

    struct pkg_state_package* package = pkg_state_find(state, manifest->name);
    if (package == NULL) {
        struct pkg_state_package* grown =
            realloc(state->packages, (state->package_count + 1) * sizeof *grown);
        if (grown == NULL)
            return fail(error, error_size, "out of memory");

        state->packages = grown;
        package         = &state->packages[state->package_count++];

        memset(package, 0, sizeof *package);
        snprintf(package->name, sizeof package->name, "%s", manifest->name);

        package->explicit = explicit_name != NULL || package->explicit;
    }

    snprintf(package->version, sizeof package->version, "%s", manifest->version);

    if (explicit_name != NULL && strcmp(explicit_name, manifest->name) == 0)
        package->explicit = 1;

    return 0;
}

/// Tear down an unfinished install: close the open member, drop the manifest,
/// the archive and whatever reached the staging tree.
static void finish_install(struct install_sink* sink, struct transaction* transaction) {
    if (sink->output != NULL)
        fclose(sink->output);

    sink->output = NULL;

    free(sink->json);

    sink->json = NULL;

    if (sink->have_manifest)
        pkg_manifest_free(&sink->manifest);

    sink->have_manifest = 0;

    free(transaction->moved);
    free(transaction->backed);

    transaction->moved  = NULL;
    transaction->backed = NULL;

    remove(transaction->archive);
    (void) remove_tree(transaction->staging);
}

/// Reject a pre-created staging parent that is a symlink (or anything that is
/// not a directory).  pkg_store_mkdirs() accepts EEXIST for every component,
/// so without this an attacker could redirect package writes outside the root.
static int validate_state_directories(const char* root, char* error, size_t error_size) {
    char state[PKG_STORE_PATH_MAX];
    char temporary[PKG_STORE_PATH_MAX];

    if (snprintf(state, sizeof state, "%s/var/pkg", root) >= (int) sizeof state ||
        snprintf(temporary, sizeof temporary, "%s/var/pkg/tmp", root) >=
            (int) sizeof temporary)
        return fail(error, error_size, "state directory path is too long");

    if (mkdir(state, 0755) != 0 && errno != EEXIST)
        return fail(error, error_size, "cannot create the state directory");

    struct stat info;

    if (lstat(state, &info) != 0 || !S_ISDIR(info.st_mode))
        return fail(error, error_size, "the state directory is not a directory");

    if (mkdir(temporary, 0755) != 0 && errno != EEXIST)
        return fail(error, error_size, "cannot create the temporary directory");

    if (lstat(temporary, &info) != 0 || !S_ISDIR(info.st_mode))
        return fail(error, error_size, "the temporary directory is not a directory");

    return 0;
}

/// Create an unpredictable staging directory under the verified temporary
/// parent.  mkdtemp() fails instead of following a pre-created entry.
static int create_staging(struct transaction* transaction, const char* root, char* error,
                          size_t error_size) {
    char pattern[PKG_STORE_PATH_MAX];

    if (snprintf(pattern, sizeof pattern, "%s/var/pkg/tmp/stage-XXXXXX", root) >=
        (int) sizeof pattern)
        return fail(error, error_size, "state directory path is too long");

    char* created = mkdtemp(pattern);
    if (created == NULL)
        return fail(error, error_size, "cannot create the staging directory");

    snprintf(transaction->staging, sizeof transaction->staging, "%s", created);

    return 0;
}

static int install_one(struct pkg_context* context, const struct plan_entry* entry,
                       int explicit, size_t label_width, char* error, size_t error_size) {
    char archive_url[PKG_STORE_PATH_MAX];

    const char* source = entry->version->index_url[0] != '\0' ? entry->version->index_url
                                                              : context->index_url;

    pkg_store_archive_url(source, entry->package->name, entry->version->version,
                          archive_url, sizeof archive_url);

    struct transaction  transaction = {0};
    struct install_sink sink        = {0};

    const int was_installed =
        pkg_state_find(&context->state, entry->package->name) != NULL;

    transaction.context = context;

    snprintf(transaction.archive, sizeof transaction.archive,
             "%s/var/pkg/tmp/%s-%s.tar.gz", context->store.root, entry->package->name,
             entry->version->version);

    if (validate_state_directories(context->store.root, error, error_size) != 0)
        return -1;

    struct install_progress download = {0};

    const int download_bar = entry->version->size != 0;

    if (download_bar)
        install_progress_start(&download, entry->package->name, entry->version->version,
                               label_width, (size_t) entry->version->size);

    if (pkg_store_fetch(archive_url, transaction.archive,
                        download_bar ? install_progress_download : NULL,
                        download_bar ? &download : NULL, error, error_size) != 0) {
        install_progress_stop(&download);

        return -1;
    }

    if (download_bar)
        install_progress_complete(&download);

    char digest[PKG_SHA256_HEX_SIZE];

    if (hash_file(transaction.archive, digest, error, error_size) != 0)
        goto finished;

    if (strcmp(digest, entry->version->sha256) != 0) {
        fail(error, error_size, "archive digest mismatch for %s", entry->package->name);

        goto finished;
    }

    struct stat info;

    if (stat(transaction.archive, &info) != 0 ||
        (unsigned long long) info.st_size != entry->version->size) {
        fail(error, error_size, "archive size mismatch for %s", entry->package->name);

        goto finished;
    }

    FILE* compressed = fopen(transaction.archive, "rb");
    if (compressed == NULL) {
        fail(error, error_size, "cannot read the archive");

        goto finished;
    }

    sink.transaction = &transaction;
    sink.plan        = entry;
    sink.error       = error;
    sink.error_size  = error_size;
    sink.label_width = label_width;

    const struct pkg_tar_sink tar_sink = {
        .context = &sink,
        .entry   = sink_entry,
        .data    = sink_data,
        .end     = sink_end,
    };

    pkg_tar_init(&sink.tar, &tar_sink);

    const struct pkg_gunzip_sink gunzip_sink = {
        .context = &sink,
        .write   = install_feed,
    };

    const int gunzip =
        pkg_gunzip(compressed, &gunzip_sink, 256u << 20, error, error_size);

    fclose(compressed);

    if (gunzip != 0 || sink.status != 0) {
        if (error != NULL && error_size != 0 && error[0] == '\0')
            snprintf(error, error_size, "cannot read the archive");

        goto finished;
    }

    if (pkg_tar_finish(&sink.tar, error, error_size) != 0)
        goto finished;

    if (!sink.have_manifest) {
        fail(error, error_size, "archive does not start with package.json");

        goto finished;
    }

    if (sink.file_index != sink.manifest.file_count) {
        fail(error, error_size, "archive is missing %s",
             sink.manifest.files[sink.file_index].path);

        goto finished;
    }

    if (commit(&transaction, &sink.manifest, explicit ? sink.manifest.name : NULL, error,
               error_size) != 0)
        goto rollback;

    char state_file[PKG_STORE_PATH_MAX];

    state_path(context, state_file, sizeof state_file);

    if (pkg_state_save(state_file, &context->state, error, error_size) != 0)
        goto rollback;

    finish_install(&sink, &transaction);
    pkg_hooks_record(context, entry->package->name, was_installed);

    install_progress_complete(&sink.progress);

    return 0;

rollback:
    rollback(&transaction);

finished:
    install_progress_stop(&sink.progress);

    finish_install(&sink, &transaction);

    return -1;
}

/* ---- install --------------------------------------------------------- */

struct report_entry {
    const char* name;
    const char* version;
};

static size_t report_entry_width(const struct report_entry* entry) {
    return strlen(entry->name) + 1 + strlen(entry->version);
}

static int compare_report_entries(const void* left, const void* right) {
    const struct report_entry* a = left;
    const struct report_entry* b = right;

    const int order = strcmp(a->name, b->name);

    return order != 0 ? order : strcmp(a->version, b->version);
}

// ls-style columns: fill each column top to bottom, pad to the widest entry of
// the column.  A non-terminal (or a pipe) gets one entry per line, like ls.
static void print_package_columns(const struct report_entry* entries, size_t count) {
    if (count == 0)
        return;

    size_t longest = 0;

    for (size_t index = 0; index < count; ++index) {
        const size_t length = report_entry_width(&entries[index]);
        if (length > longest)
            longest = length;
    }

    const int width = report_width();

    size_t columns = 1;

    if (width > 0 && longest > 0 && (size_t) width > longest)
        columns = ((size_t) width + 2) / (longest + 2);

    if (columns > count)
        columns = count;

    if (columns <= 1) {
        for (size_t index = 0; index < count; ++index) {
            printf("%s-%s\n", entries[index].name, entries[index].version);
        }

        return;
    }

    const size_t rows = (count + columns - 1) / columns;

    for (size_t row = 0; row < rows; ++row) {
        for (size_t column = 0; column < columns; ++column) {
            const size_t index = row + column * rows;
            if (index >= count)
                break;

            printf("%s-%s", entries[index].name, entries[index].version);

            if (row + (column + 1) * rows >= count)
                continue;

            size_t       column_width = 0;
            const size_t end =
                column * rows + rows < count ? column * rows + rows : count;

            for (size_t member = column * rows; member < end; ++member) {
                const size_t length = report_entry_width(&entries[member]);
                if (length > column_width)
                    column_width = length;
            }

            const size_t length  = report_entry_width(&entries[index]);
            const size_t padding = column_width > length ? column_width - length : 0;

            for (size_t space = 0; space < padding + 2; ++space) {
                putchar(' ');
            }
        }

        putchar('\n');
    }
}

int pkg_op_install(struct pkg_context* context, const char* name, const char* version,
                   char* error, size_t error_size) {
    if (load_index(context, error, error_size) != 0)
        return -1;

    struct plan plan = {0};

    // A bare name may name a group; every member is installed explicitly, so
    // `pkg -i <group>` gives the same system as listing them all.
    const struct pkg_index_group* group =
        version == NULL ? pkg_index_find_group(&context->index, name) : NULL;

    if (group != NULL) {
        for (size_t member = 0; member < group->member_count; ++member) {
            if (plan_add(context, &plan, group->members[member], NULL, 1, 0, error,
                         error_size) != 0)
                return -1;
        }
    }
    else {
        const struct pkg_index_package* package = pkg_index_find(&context->index, name);
        if (package == NULL)
            return fail(error, error_size, "package %s is not in the index", name);

        if (version != NULL) {
            const struct pkg_index_version* exact =
                pkg_index_find_version(package, version);
            if (exact == NULL)
                return fail(error, error_size, "package %s has no version %s", name,
                            version);

            if (plan.count == sizeof plan.entries / sizeof plan.entries[0])
                return fail(error, error_size, "too many packages to install");

            plan.entries[plan.count++] = (struct plan_entry){package, exact, 1};

            for (size_t index = 0; index < exact->dependency_count; ++index) {
                const struct pkg_dependency* dependency = &exact->dependencies[index];

                struct pkg_constraint parsed;

                if (dependency->constraint[0] != '\0' &&
                    !pkg_constraint_parse(dependency->constraint, &parsed))
                    return fail(error, error_size, "invalid constraint for %s",
                                dependency->name);

                if (plan_add(context, &plan, dependency->name,
                             dependency->constraint[0] != '\0' ? &parsed : NULL, 0, 1,
                             error, error_size) != 0)
                    return -1;
            }
        }
        else if (plan_add(context, &plan, name, NULL, 1, 0, error, error_size) != 0) {
            return -1;
        }
    }

    struct report_entry* entries =
        plan.count != 0 ? malloc(plan.count * sizeof *entries) : NULL;

    if (plan.count != 0 && entries == NULL)
        return fail(error, error_size, "out of memory");

    size_t entry_count = 0;
    size_t label_width = 0;

    for (size_t index = 0; index < plan.count; ++index) {
        const struct plan_entry* entry = &plan.entries[index];

        const struct pkg_state_package* installed =
            pkg_state_find(&context->state, entry->package->name);

        if (installed != NULL && strcmp(installed->version, entry->version->version) == 0)
            continue;

        entries[entry_count++] =
            (struct report_entry){entry->package->name, entry->version->version};

        const size_t label =
            strlen(entry->package->name) + 1 + strlen(entry->version->version) + 2;

        if (label > label_width)
            label_width = label;
    }

    if (entry_count > 1)
        qsort(entries, entry_count, sizeof *entries, compare_report_entries);

    if (entry_count != 0) {
        printf("Installing packages:\n");
        print_package_columns(entries, entry_count);
    }

    free(entries);

    for (size_t index = 0; index < plan.count; ++index) {
        const struct plan_entry* entry = &plan.entries[index];

        struct pkg_state_package* installed =
            pkg_state_find(&context->state, entry->package->name);

        if (installed != NULL &&
            strcmp(installed->version, entry->version->version) == 0) {
            if (entry->explicit) {
                installed->explicit = 1;

                char state_file[PKG_STORE_PATH_MAX];

                state_path(context, state_file, sizeof state_file);

                if (pkg_state_save(state_file, &context->state, error, error_size) != 0)
                    return -1;
            }

            continue;
        }

        if (install_one(context, entry, entry->explicit, label_width, error,
                        error_size) != 0)
            return -1;
    }

    return 0;
}

/* ---- remove ---------------------------------------------------------- */

static int remove_files(struct pkg_context* context, const char* name,
                        const char* version, int purge, size_t label_width, char* error,
                        size_t error_size) {
    struct pkg_state* state = &context->state;

    size_t total = 0;

    for (size_t index = 0; index < state->file_count; ++index) {
        const struct pkg_state_file* record = &state->files[index];

        if (strcmp(record->package, name) == 0 && !(record->config && !purge))
            ++total;
    }

    struct install_progress progress = {0};

    if (total != 0)
        install_progress_start(&progress, name, version, label_width, total);

    size_t kept = 0;

    for (size_t index = 0; index < state->file_count; ++index) {
        struct pkg_state_file* record = &state->files[index];

        if (strcmp(record->package, name) != 0) {
            state->files[kept++] = *record;

            continue;
        }

        if (record->config && !purge)
            continue;

        char target[PKG_STORE_PATH_MAX];

        pkg_store_path(&context->store, record->path, target, sizeof target);

        if (remove(target) != 0 && errno != ENOENT) {
            install_progress_stop(&progress);

            return fail(error, error_size, "cannot remove %s: %s", record->path,
                        strerror(errno));
        }

        install_progress_advance(&progress);
    }

    state->file_count = kept;

    install_progress_complete(&progress);

    return 0;
}

static int remove_package(struct pkg_context* context, const char* name, int purge,
                          size_t label_width, char* error, size_t error_size) {
    struct pkg_state* state = &context->state;

    struct pkg_state_package* package = pkg_state_find(state, name);

    if (package == NULL)
        return fail(error, error_size, "%s is not installed", name);

    char version[PKG_VERSION_TEXT_MAX];

    snprintf(version, sizeof version, "%s", package->version);

    if (remove_files(context, name, version, purge, label_width, error, error_size) != 0)
        return -1;

    size_t kept = 0;

    for (size_t index = 0; index < state->package_count; ++index) {
        if (strcmp(state->packages[index].name, name) == 0)
            continue;

        state->packages[kept++] = state->packages[index];
    }

    state->package_count = kept;

    char state_file[PKG_STORE_PATH_MAX];

    state_path(context, state_file, sizeof state_file);

    if (pkg_state_save(state_file, &context->state, error, error_size) != 0)
        return -1;

    printf("removed %s %s%s\n", name, version, purge ? " (purged)" : "");

    return 0;
}

static int autoremove(struct pkg_context* context, size_t label_width, char* error,
                      size_t error_size) {
    struct pkg_state* state = &context->state;

    int progress = 1;

    while (progress) {
        progress = 0;

        for (size_t index = 0; index < state->package_count; ++index) {
            struct pkg_state_package* package = &state->packages[index];

            if (package->explicit)
                continue;

            // Keep a dependency while any installed package requires it.
            int needed = 0;

            for (size_t other = 0; other < state->package_count && !needed; ++other) {
                if (strcmp(state->packages[other].name, package->name) == 0)
                    continue;

                const struct pkg_index_package* indexed =
                    pkg_index_find(&context->index, state->packages[other].name);
                if (indexed == NULL)
                    continue;

                const struct pkg_index_version* version =
                    pkg_index_find_version(indexed, state->packages[other].version);
                if (version == NULL)
                    continue;

                for (size_t dependency = 0; dependency < version->dependency_count;
                     ++dependency) {
                    if (strcmp(version->dependencies[dependency].name, package->name) ==
                        0) {
                        needed = 1;

                        break;
                    }
                }
            }

            if (needed)
                continue;

            char name[PKG_NAME_MAX];

            snprintf(name, sizeof name, "%s", package->name);

            if (remove_package(context, name, 0, label_width, error, error_size) != 0)
                return -1;

            progress = 1;

            break;
        }
    }

    return 0;
}

int pkg_op_remove(struct pkg_context* context, const char* name, int purge, int keep_deps,
                  char* error, size_t error_size) {
    size_t label_width = 0;

    for (size_t index = 0; index < context->state.package_count; ++index) {
        const struct pkg_state_package* package = &context->state.packages[index];

        const size_t label = strlen(package->name) + 1 + strlen(package->version) + 2;

        if (label > label_width)
            label_width = label;
    }

    if (remove_package(context, name, purge, label_width, error, error_size) != 0)
        return -1;

    if (!keep_deps) {
        if (load_index(context, error, error_size) == 0)
            return autoremove(context, label_width, error, error_size);
    }

    return 0;
}

/* ---- upgrade --------------------------------------------------------- */

int pkg_op_upgrade(struct pkg_context* context, char* error, size_t error_size) {
    if (load_index(context, error, error_size) != 0)
        return -1;

    size_t label_width = 0;

    for (size_t index = 0; index < context->state.package_count; ++index) {
        const struct pkg_state_package* package = &context->state.packages[index];

        const size_t label = strlen(package->name) + 1 + strlen(package->version) + 2;

        if (label > label_width)
            label_width = label;
    }

    for (;;) {
        struct pkg_state_package* target = NULL;

        for (size_t index = 0; index < context->state.package_count; ++index) {
            struct pkg_state_package* package = &context->state.packages[index];

            const struct pkg_index_package* indexed =
                pkg_index_find(&context->index, package->name);

            if (indexed == NULL)
                continue;

            const struct pkg_index_version* best = pkg_index_best(indexed, NULL);
            if (best == NULL)
                continue;

            struct pkg_version installed_version;
            struct pkg_version best_version;

            if (!pkg_version_parse(package->version, &installed_version) ||
                !pkg_version_parse(best->version, &best_version))
                continue;

            if (pkg_version_compare(&best_version, &installed_version) > 0) {
                target = package;

                break;
            }
        }

        if (target == NULL)
            return 0;

        struct plan_entry entry = {
            pkg_index_find(&context->index, target->name),
            pkg_index_best(pkg_index_find(&context->index, target->name), NULL),
            target->explicit};

        if (entry.package == NULL || entry.version == NULL)
            return fail(error, error_size, "cannot resolve an upgrade for %s",
                        target->name);

        if (install_one(context, &entry, entry.explicit, label_width, error,
                        error_size) != 0)
            return -1;

        printf("upgraded %s to %s\n", entry.package->name, entry.version->version);
    }
}

/* ---- list / status --------------------------------------------------- */

int pkg_op_list(struct pkg_context* context, char* error, size_t error_size) {
    (void) error;
    (void) error_size;

    for (size_t index = 0; index < context->state.package_count; ++index) {
        const struct pkg_state_package* package = &context->state.packages[index];

        printf("%s %s%s\n", package->name, package->version,
               package->explicit ? "" : " (dependency)");
    }

    return 0;
}

int pkg_op_status(struct pkg_context* context, char* error, size_t error_size) {
    (void) error;
    (void) error_size;

    printf("root: %s\n", context->store.root);
    printf("arch: %s\n",
           context->state.arch[0] != '\0' ? context->state.arch : "(unknown)");
    printf("repo: %s\n", context->state.repo[0] != '\0' ? context->state.repo : "(none)");
    printf("packages: %zu\n", context->state.package_count);
    printf("files: %zu\n", context->state.file_count);

    return 0;
}
