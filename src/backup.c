#include "backup.h"

#include "store.h"
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int backup_fail(char* error, size_t size, const char* format, ...)
    __attribute__((format(printf, 3, 4)));

static int backup_fail(char* error, size_t size, const char* format, ...) {
    if (error != NULL && size != 0) {
        va_list arguments;

        va_start(arguments, format);
        vsnprintf(error, size, format, arguments);
        va_end(arguments);
    }

    return -1;
}

int pkg_backup_require_space(const char* directory, unsigned long long needed,
                             char* error, size_t error_size) {
    struct statvfs info;

    if (statvfs(directory, &info) != 0)
        return backup_fail(error, error_size, "cannot inspect free space at %s: %s",
                           directory, strerror(errno));

    const unsigned long long block     = info.f_frsize != 0
                                             ? (unsigned long long) info.f_frsize
                                             : (unsigned long long) info.f_bsize;
    const unsigned long long available = (unsigned long long) info.f_bavail * block;

    if (needed > available)
        return backup_fail(error, error_size,
                           "not enough space at %s for %llu bytes: %llu available",
                           directory, needed, available);

    return 0;
}

static void sync_parent(const char* path) {
    char directory[PKG_STORE_PATH_MAX];

    if (strlen(path) >= sizeof directory)
        return;

    snprintf(directory, sizeof directory, "%s", path);

    char* slash = strrchr(directory, '/');
    if (slash == NULL)
        return;

    if (slash == directory)
        slash[1] = '\0';
    else
        *slash = '\0';

    const int descriptor = open(directory, O_RDONLY | O_DIRECTORY);
    if (descriptor < 0)
        return;

    (void) fsync(descriptor);
    close(descriptor);
}

static int copy_regular(const char* source, const char* destination,
                        const struct stat* info, char* error, size_t error_size) {
    const int input = open(source, O_RDONLY | O_NOFOLLOW);
    if (input < 0)
        return backup_fail(error, error_size, "cannot open %s for backup: %s", source,
                           strerror(errno));

    const int output =
        open(destination, O_WRONLY | O_CREAT | O_EXCL, info->st_mode & 07777);
    if (output < 0) {
        const int saved = errno;

        close(input);

        return backup_fail(error, error_size, "cannot create %s for backup: %s",
                           destination, strerror(saved));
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
            if (wrote <= 0) {
                status = -1;
                saved  = wrote < 0 ? errno : EIO;

                break;
            }

            done += wrote;
        }

        if (status != 0)
            break;
    }

    if (status == 0 && fchown(output, info->st_uid, info->st_gid) != 0 &&
        errno != EPERM) {
        status = -1;
        saved  = errno;
    }

    if (status == 0 && fchmod(output, info->st_mode & 07777) != 0) {
        status = -1;
        saved  = errno;
    }

    const struct timespec times[2] = {info->st_atim, info->st_mtim};

    if (status == 0 && futimens(output, times) != 0) {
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

        return backup_fail(error, error_size, "cannot copy %s to %s for backup: %s",
                           source, destination, strerror(saved));
    }

    return 0;
}

static int copy_symlink(const char* source, const char* destination,
                        const struct stat* info, char* error, size_t error_size) {
    char target[4096];

    const ssize_t length = readlink(source, target, sizeof target - 1);

    if (length < 0)
        return backup_fail(error, error_size, "cannot read link %s for backup: %s",
                           source, strerror(errno));

    target[length] = '\0';

    if (symlink(target, destination) != 0)
        return backup_fail(error, error_size, "cannot create link %s for backup: %s",
                           destination, strerror(errno));

    const struct timespec times[2] = {info->st_atim, info->st_mtim};

    (void) utimensat(AT_FDCWD, destination, times, AT_SYMLINK_NOFOLLOW);

    return 0;
}

int pkg_backup_copy(const char* source, const char* destination, char* error,
                    size_t error_size) {
    struct stat info;

    if (lstat(source, &info) != 0)
        return backup_fail(error, error_size, "cannot inspect %s for backup: %s", source,
                           strerror(errno));

    int status;

    if (S_ISLNK(info.st_mode))
        status = copy_symlink(source, destination, &info, error, error_size);
    else if (S_ISREG(info.st_mode))
        status = copy_regular(source, destination, &info, error, error_size);
    else
        return backup_fail(error, error_size, "unsupported backup type for %s", source);

    if (status == 0)
        sync_parent(destination);

    return status;
}
