#define _POSIX_C_SOURCE 200809L

#include "backup.h"
#include <sys/stat.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int failures = 0;

#define CHECK(condition)                                                     \
    do {                                                                     \
        if (!(condition)) {                                                  \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, \
                    #condition);                                             \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

static void write_file(const char* path, const char* text, mode_t mode) {
    const int descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (descriptor < 0) {
        perror(path);
        exit(2);
    }

    const size_t length = strlen(text);

    if (write(descriptor, text, length) != (ssize_t) length) {
        perror("write");
        exit(2);
    }

    close(descriptor);
}

static void read_text(const char* path, char* buffer, size_t capacity) {
    FILE* file = fopen(path, "r");
    if (file == NULL) {
        perror(path);
        exit(2);
    }

    if (fgets(buffer, (int) capacity, file) == NULL)
        buffer[0] = '\0';

    fclose(file);
}

int main(void) {
    char root[] = "pkg-backup-test-XXXXXX";

    if (mkdtemp(root) == NULL) {
        perror("mkdtemp");

        return 2;
    }

    char source[1024];
    char destination[1024];
    char link_source[1024];
    char link_destination[1024];
    char error[256] = "";

    snprintf(source, sizeof source, "%s/source", root);
    snprintf(destination, sizeof destination, "%s/destination", root);
    snprintf(link_source, sizeof link_source, "%s/link-source", root);
    snprintf(link_destination, sizeof link_destination, "%s/link-destination", root);

    write_file(source, "backup fidelity\n", 0640);

    const struct timespec times[2] = {{1234567890, 0}, {1234567891, 0}};

    CHECK(utimensat(AT_FDCWD, source, times, 0) == 0);
    CHECK(pkg_backup_copy(source, destination, error, sizeof error) == 0);

    char text[64] = "";

    struct stat source_info;
    struct stat destination_info;

    read_text(destination, text, sizeof text);
    CHECK(strcmp(text, "backup fidelity\n") == 0);
    CHECK(stat(source, &source_info) == 0);
    CHECK(stat(destination, &destination_info) == 0);
    CHECK((destination_info.st_mode & 07777) == (source_info.st_mode & 07777));
    CHECK(destination_info.st_mtim.tv_sec == source_info.st_mtim.tv_sec);

    CHECK(symlink("some/target", link_source) == 0);
    CHECK(pkg_backup_copy(link_source, link_destination, error, sizeof error) == 0);

    struct stat link_info;

    CHECK(lstat(link_destination, &link_info) == 0);
    CHECK(S_ISLNK(link_info.st_mode));

    char          target[256] = "";
    const ssize_t length      = readlink(link_destination, target, sizeof target - 1);

    CHECK(length > 0);

    if (length > 0) {
        target[length] = '\0';

        CHECK(strcmp(target, "some/target") == 0);
    }

    CHECK(pkg_backup_require_space(root, 0, error, sizeof error) == 0);
    CHECK(pkg_backup_require_space(root, ~0ULL, error, sizeof error) != 0);
    CHECK(strstr(error, "not enough space") != NULL);

    remove(destination);
    remove(source);
    remove(link_destination);
    remove(link_source);
    rmdir(root);

    return failures != 0;
}
