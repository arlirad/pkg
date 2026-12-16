#include "store.h"

#include "pkg.h"
#include <sys/stat.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fail(char* error, size_t size, const char* text) {
    if (error != NULL && size != 0)
        snprintf(error, size, "%s", text);

    return -1;
}

void pkg_store_join(const char* left, const char* right, char* out, size_t capacity) {
    const size_t left_length = strlen(left);

    if (right[0] == '/')
        snprintf(out, capacity, "%s", right);
    else if (left_length != 0 && left[left_length - 1] == '/')
        snprintf(out, capacity, "%s%s", left, right);
    else
        snprintf(out, capacity, "%s/%s", left, right);
}

void pkg_store_path(const struct pkg_store* store, const char* relative, char* out,
                    size_t capacity) {
    pkg_store_join(store->root, relative, out, capacity);
}

int pkg_store_mkdirs(const char* path, char* error, size_t error_size) {
    char   buffer[PKG_STORE_PATH_MAX];
    size_t length = strlen(path);

    if (length == 0 || length >= sizeof buffer)
        return fail(error, error_size, "path is too long");

    memcpy(buffer, path, length + 1);

    for (size_t index = 1; index < length; ++index) {
        if (buffer[index] != '/')
            continue;

        buffer[index] = '\0';

        if (mkdir(buffer, 0755) != 0 && errno != EEXIST) {
            buffer[index] = '/';

            return fail(error, error_size, "cannot create a directory");
        }

        buffer[index] = '/';
    }

    if (mkdir(buffer, 0755) != 0 && errno != EEXIST)
        return fail(error, error_size, "cannot create a directory");

    struct stat info;

    if (stat(buffer, &info) != 0 || !S_ISDIR(info.st_mode))
        return fail(error, error_size, "a component of the path is not a directory");

    return 0;
}

static int copy_file(const char* source, const char* destination,
                     pkg_progress_fn progress, void* progress_context, char* error,
                     size_t error_size) {
    FILE* input = fopen(source, "rb");
    if (input == NULL)
        return fail(error, error_size, "cannot open the repository file");

    FILE* output = fopen(destination, "wb");
    if (output == NULL) {
        fclose(input);

        return fail(error, error_size, "cannot create the downloaded file");
    }

    unsigned char buffer[16384];
    size_t        got;
    size_t        total  = 0;
    int           status = 0;

    while ((got = fread(buffer, 1, sizeof buffer, input)) != 0) {
        if (fwrite(buffer, 1, got, output) != got) {
            status = -1;

            break;
        }

        total += got;

        if (progress != NULL)
            progress(progress_context, total);
    }

    if (ferror(input))
        status = -1;

    if (fclose(output) != 0)
        status = -1;

    fclose(input);

    if (status != 0) {
        remove(destination);

        return fail(error, error_size, "cannot copy the repository file");
    }

    return 0;
}

int pkg_store_open(struct pkg_store* store, const char* root, char* error,
                   size_t error_size) {
    memset(store, 0, sizeof *store);

    if (root == NULL || root[0] == '\0')
        return fail(error, error_size, "empty package root");

    if (strlen(root) >= sizeof store->root)
        return fail(error, error_size, "package root is too long");

    snprintf(store->root, sizeof store->root, "%s", root);

    char state_dir[PKG_STORE_PATH_MAX];

    pkg_store_path(store, "var/pkg", state_dir, sizeof state_dir);

    if (pkg_store_mkdirs(state_dir, error, error_size) != 0)
        return -1;

    char temporary[PKG_STORE_PATH_MAX];

    pkg_store_path(store, "var/pkg/tmp", temporary, sizeof temporary);

    if (pkg_store_mkdirs(temporary, error, error_size) != 0)
        return -1;

    char state_dir_root[PKG_STORE_PATH_MAX];

    pkg_store_path(store, "var", state_dir_root, sizeof state_dir_root);

    if (pkg_store_mkdirs(state_dir_root, error, error_size) != 0)
        return -1;

    snprintf(store->pkg, sizeof store->pkg, "%s", state_dir);

    return 0;
}

int pkg_store_fetch(const char* url, const char* destination, pkg_progress_fn progress,
                    void* progress_context, char* error, size_t error_size) {
    if (strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0)
        return pkg_fetch(url, destination, progress, progress_context, error, error_size);

    const char* path = url;

    if (strncmp(path, "file://", 7) == 0)
        path += 7;

    return copy_file(path, destination, progress, progress_context, error, error_size);
}

void pkg_store_index_url(const char* repo, const char* arch, char* out, size_t capacity) {
    const size_t length = strlen(repo);

    if (length >= 11 && strcmp(repo + length - 11, "/index.json") == 0) {
        snprintf(out, capacity, "%s", repo);

        return;
    }

    char directory[PKG_STORE_PATH_MAX];

    if (length != 0 && repo[length - 1] == '/')
        snprintf(directory, sizeof directory, "%s", repo);
    else
        snprintf(directory, sizeof directory, "%s/", repo);

    snprintf(out, capacity, "%s%s/index.json", directory, arch);
}

void pkg_store_archive_url(const char* index_url, const char* name, const char* version,
                           char* out, size_t capacity) {
    char directory[PKG_STORE_PATH_MAX];

    snprintf(directory, sizeof directory, "%s", index_url);

    char* slash = strrchr(directory, '/');
    if (slash != NULL)
        *slash = '\0';

    snprintf(out, capacity, "%s/%s.%s.tar.gz", directory, name, version);
}
