#include "state.h"

#include "path.h"

#include <fcntl.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PKG_STATE_SCHEMA 3

static int fail(char* error, size_t size, const char* text) {
    if (error != NULL && size != 0)
        snprintf(error, size, "%s", text);

    return -1;
}

static int copy_text(char* destination, size_t capacity, const char* source) {
    if (source == NULL)
        return -1;

    const size_t length = strlen(source);
    if (length >= capacity)
        return -1;

    memcpy(destination, source, length + 1);

    return 0;
}

int pkg_state_load_json(const char* path, struct pkg_state* state, char* error,
                        size_t error_size);

void pkg_state_free(struct pkg_state* state) {
    free(state->packages);
    free(state->files);

    memset(state, 0, sizeof *state);
}

struct pkg_state_package* pkg_state_find(struct pkg_state* state, const char* name) {
    for (size_t index = 0; index < state->package_count; ++index) {
        if (strcmp(state->packages[index].name, name) == 0)
            return &state->packages[index];
    }

    return NULL;
}

const struct pkg_state_file* pkg_state_find_file(const struct pkg_state* state,
                                                 const char*             path) {
    for (size_t index = 0; index < state->file_count; ++index) {
        if (strcmp(state->files[index].path, path) == 0)
            return &state->files[index];
    }

    return NULL;
}

static int exec_sql(sqlite3* database, const char* sql, char* error, size_t error_size) {
    char* message = NULL;

    if (sqlite3_exec(database, sql, NULL, NULL, &message) != SQLITE_OK) {
        snprintf(error, error_size, "cannot prepare the installed state: %s",
                 message != NULL ? message : sqlite3_errmsg(database));
        sqlite3_free(message);

        return -1;
    }

    return 0;
}

static int read_meta(sqlite3* database, const char* key, char* destination,
                     size_t capacity) {
    sqlite3_stmt* statement = NULL;

    if (sqlite3_prepare_v2(database, "SELECT value FROM meta WHERE key = ?", -1,
                           &statement, NULL) != SQLITE_OK)
        return -1;

    sqlite3_bind_text(statement, 1, key, -1, SQLITE_STATIC);

    int status = 0;

    if (sqlite3_step(statement) == SQLITE_ROW) {
        const unsigned char* value = sqlite3_column_text(statement, 0);

        if (copy_text(destination, capacity, (const char*) value) != 0)
            status = -1;
    }

    sqlite3_finalize(statement);

    return status;
}

static int read_packages(sqlite3* database, struct pkg_state* state, char* error,
                         size_t error_size) {
    sqlite3_stmt* statement = NULL;

    if (sqlite3_prepare_v2(database,
                           "SELECT name, version, explicit FROM packages ORDER BY name",
                           -1, &statement, NULL) != SQLITE_OK)
        return fail(error, error_size, "malformed installed state");

    for (;;) {
        const int step = sqlite3_step(statement);
        if (step == SQLITE_DONE)
            break;

        if (step != SQLITE_ROW) {
            sqlite3_finalize(statement);

            return fail(error, error_size, "malformed installed state");
        }

        const unsigned char* name    = sqlite3_column_text(statement, 0);
        const unsigned char* version = sqlite3_column_text(statement, 1);

        struct pkg_state_package* grown =
            realloc(state->packages, (state->package_count + 1) * sizeof *grown);

        if (grown == NULL) {
            sqlite3_finalize(statement);

            return fail(error, error_size, "out of memory");
        }

        state->packages = grown;

        struct pkg_state_package* package = &state->packages[state->package_count];

        memset(package, 0, sizeof *package);

        if (copy_text(package->name, sizeof package->name, (const char*) name) != 0 ||
            copy_text(package->version, sizeof package->version, (const char*) version) !=
                0) {
            sqlite3_finalize(statement);

            return fail(error, error_size,
                        "malformed package entry in the installed state");
        }

        package->explicit = sqlite3_column_int(statement, 2) != 0;

        ++state->package_count;
    }

    sqlite3_finalize(statement);

    if (sqlite3_prepare_v2(
            database, "SELECT package, user FROM package_users ORDER BY package, user",
            -1, &statement, NULL) != SQLITE_OK)
        return fail(error, error_size, "malformed installed state");

    for (;;) {
        const int step = sqlite3_step(statement);
        if (step == SQLITE_DONE)
            break;

        if (step != SQLITE_ROW) {
            sqlite3_finalize(statement);

            return fail(error, error_size, "malformed installed state");
        }

        const unsigned char* package = sqlite3_column_text(statement, 0);
        const unsigned char* user    = sqlite3_column_text(statement, 1);

        struct pkg_state_package* owner =
            pkg_state_find(state, package != NULL ? (const char*) package : "");

        if (owner == NULL || owner->user_count == 8)
            continue;

        if (copy_text(owner->users[owner->user_count], PKG_NAME_MAX,
                      (const char*) user) == 0)
            ++owner->user_count;
    }

    sqlite3_finalize(statement);

    return 0;
}

static int read_files(sqlite3* database, struct pkg_state* state, char* error,
                      size_t error_size) {
    sqlite3_stmt* statement = NULL;

    if (sqlite3_prepare_v2(
            database,
            "SELECT path, package, sha256, mode, config FROM files ORDER BY path", -1,
            &statement, NULL) != SQLITE_OK)
        return fail(error, error_size, "malformed installed state");

    for (;;) {
        const int step = sqlite3_step(statement);
        if (step == SQLITE_DONE)
            break;

        if (step != SQLITE_ROW) {
            sqlite3_finalize(statement);

            return fail(error, error_size, "malformed installed state");
        }

        const unsigned char* path    = sqlite3_column_text(statement, 0);
        const unsigned char* package = sqlite3_column_text(statement, 1);
        const unsigned char* digest  = sqlite3_column_text(statement, 2);

        char normalized[PKG_PATH_MAX];

        if (pkg_path_normalize((const char*) path, normalized, sizeof normalized, error,
                               error_size) != 0) {
            sqlite3_finalize(statement);

            return -1;
        }

        struct pkg_state_file* grown =
            realloc(state->files, (state->file_count + 1) * sizeof *grown);
        if (grown == NULL) {
            sqlite3_finalize(statement);

            return fail(error, error_size, "out of memory");
        }

        state->files = grown;

        struct pkg_state_file* record = &state->files[state->file_count];

        memset(record, 0, sizeof *record);

        if (copy_text(record->path, sizeof record->path, normalized) != 0 ||
            copy_text(record->package, sizeof record->package, (const char*) package) !=
                0 ||
            copy_text(record->sha256, sizeof record->sha256, (const char*) digest) != 0) {
            sqlite3_finalize(statement);

            return fail(error, error_size, "malformed file entry in the installed state");
        }

        record->mode   = (unsigned) sqlite3_column_int64(statement, 3);
        record->config = sqlite3_column_int(statement, 4) != 0;

        ++state->file_count;
    }

    sqlite3_finalize(statement);

    return 0;
}

int pkg_state_load(const char* path, const char* legacy_path, struct pkg_state* state,
                   char* error, size_t error_size) {
    memset(state, 0, sizeof *state);

    state->schema = PKG_STATE_SCHEMA;

    if (access(path, F_OK) != 0) {
        // A root installed before the SQLite state still has the JSON file;
        // read it and let the next save convert it.
        if (legacy_path != NULL && access(legacy_path, F_OK) == 0) {
            if (pkg_state_load_json(legacy_path, state, error, error_size) != 0) {
                pkg_state_free(state);

                return -1;
            }

            state->schema = PKG_STATE_SCHEMA;
        }

        return 0;
    }

    sqlite3* database = NULL;

    if (sqlite3_open_v2(path, &database, SQLITE_OPEN_READONLY, "unix-none") !=
        SQLITE_OK) {
        if (database != NULL)
            sqlite3_close(database);

        return fail(error, error_size, "malformed installed state");
    }

    sqlite3_stmt* version = NULL;

    if (sqlite3_prepare_v2(database, "PRAGMA user_version", -1, &version, NULL) !=
            SQLITE_OK ||
        sqlite3_step(version) != SQLITE_ROW) {
        sqlite3_finalize(version);
        sqlite3_close(database);

        return fail(error, error_size, "malformed installed state");
    }

    const int schema = sqlite3_column_int(version, 0);

    sqlite3_finalize(version);

    if (schema != PKG_STATE_SCHEMA) {
        sqlite3_close(database);

        return fail(error, error_size, "unsupported installed state schema (expected 3)");
    }

    if (read_meta(database, "arch", state->arch, sizeof state->arch) != 0 ||
        read_meta(database, "repo", state->repo, sizeof state->repo) != 0 ||
        read_packages(database, state, error, error_size) != 0 ||
        read_files(database, state, error, error_size) != 0) {
        sqlite3_close(database);
        pkg_state_free(state);

        return -1;
    }

    sqlite3_close(database);

    return 0;
}

static int write_meta(sqlite3_stmt* statement, const char* key, const char* value) {
    sqlite3_reset(statement);
    sqlite3_clear_bindings(statement);
    sqlite3_bind_text(statement, 1, key, -1, SQLITE_STATIC);
    sqlite3_bind_text(statement, 2, value, -1, SQLITE_STATIC);

    return sqlite3_step(statement) == SQLITE_DONE ? 0 : -1;
}

int pkg_state_save(const char* path, const struct pkg_state* state, char* error,
                   size_t error_size) {
    char temporary[PKG_PATH_MAX * 4];

    const int length = snprintf(temporary, sizeof temporary, "%s.tmp", path);

    if (length < 0 || (size_t) length >= sizeof temporary)
        return fail(error, error_size, "state path is too long");

    remove(temporary);

    sqlite3* database = NULL;

    if (sqlite3_open_v2(temporary, &database, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                        "unix-none") != SQLITE_OK) {
        if (database != NULL)
            sqlite3_close(database);

        return fail(error, error_size, "cannot create the installed state");
    }

    // The new database is built next to the old one and renamed into place,
    // so a crash leaves the previous state untouched.  The rollback journal
    // would only add work for a file that is discarded on failure.  Astia has
    // no POSIX file locks yet, so both sides use SQLite's lock-free VFS.
    if (exec_sql(database,
                 "PRAGMA journal_mode=OFF;"
                 "PRAGMA synchronous=FULL;"
                 "CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT NOT NULL);"
                 "CREATE TABLE packages(name TEXT PRIMARY KEY, version TEXT NOT NULL,"
                 " explicit INTEGER NOT NULL);"
                 "CREATE TABLE package_users(package TEXT NOT NULL, user TEXT NOT NULL,"
                 " PRIMARY KEY(package, user));"
                 "CREATE TABLE files(path TEXT PRIMARY KEY, package TEXT NOT NULL,"
                 " sha256 TEXT NOT NULL, mode INTEGER NOT NULL, config INTEGER NOT NULL);"
                 "PRAGMA user_version=3;"
                 "BEGIN IMMEDIATE;",
                 error, error_size) != 0) {
        sqlite3_close(database);
        remove(temporary);

        return -1;
    }

    sqlite3_stmt* meta = NULL;

    if (sqlite3_prepare_v2(database, "INSERT INTO meta(key, value) VALUES(?, ?)", -1,
                           &meta, NULL) != SQLITE_OK) {
        sqlite3_close(database);
        remove(temporary);

        return fail(error, error_size, "cannot write the installed state");
    }

    const int meta_status = write_meta(meta, "arch", state->arch) == 0 &&
                                    write_meta(meta, "repo", state->repo) == 0
                                ? 0
                                : -1;

    sqlite3_finalize(meta);

    if (meta_status != 0) {
        sqlite3_close(database);
        remove(temporary);

        return fail(error, error_size, "cannot write the installed state");
    }

    sqlite3_stmt* package_statement = NULL;
    sqlite3_stmt* user_statement    = NULL;
    sqlite3_stmt* file_statement    = NULL;

    const int prepared =
        sqlite3_prepare_v2(
            database, "INSERT INTO packages(name, version, explicit) VALUES(?, ?, ?)", -1,
            &package_statement, NULL) == SQLITE_OK &&
        sqlite3_prepare_v2(database,
                           "INSERT INTO package_users(package, user) VALUES(?, ?)", -1,
                           &user_statement, NULL) == SQLITE_OK &&
        sqlite3_prepare_v2(database,
                           "INSERT INTO files(path, package, sha256, mode, config) "
                           "VALUES(?, ?, ?, ?, ?)",
                           -1, &file_statement, NULL) == SQLITE_OK;

    int status = prepared ? 0 : -1;

    for (size_t index = 0; status == 0 && index < state->package_count; ++index) {
        const struct pkg_state_package* package = &state->packages[index];

        sqlite3_reset(package_statement);
        sqlite3_bind_text(package_statement, 1, package->name, -1, SQLITE_STATIC);
        sqlite3_bind_text(package_statement, 2, package->version, -1, SQLITE_STATIC);
        sqlite3_bind_int(package_statement, 3, package->explicit != 0);

        if (sqlite3_step(package_statement) != SQLITE_DONE) {
            status = -1;

            break;
        }

        for (int user = 0; user < package->user_count; ++user) {
            sqlite3_reset(user_statement);
            sqlite3_bind_text(user_statement, 1, package->name, -1, SQLITE_STATIC);
            sqlite3_bind_text(user_statement, 2, package->users[user], -1, SQLITE_STATIC);

            if (sqlite3_step(user_statement) != SQLITE_DONE) {
                status = -1;

                break;
            }
        }
    }

    for (size_t index = 0; status == 0 && index < state->file_count; ++index) {
        const struct pkg_state_file* record = &state->files[index];

        sqlite3_reset(file_statement);
        sqlite3_bind_text(file_statement, 1, record->path, -1, SQLITE_STATIC);
        sqlite3_bind_text(file_statement, 2, record->package, -1, SQLITE_STATIC);
        sqlite3_bind_text(file_statement, 3, record->sha256, -1, SQLITE_STATIC);
        sqlite3_bind_int64(file_statement, 4, (sqlite3_int64) record->mode);
        sqlite3_bind_int(file_statement, 5, record->config != 0);

        if (sqlite3_step(file_statement) != SQLITE_DONE)
            status = -1;
    }

    sqlite3_finalize(package_statement);
    sqlite3_finalize(user_statement);
    sqlite3_finalize(file_statement);

    if (status == 0 && exec_sql(database, "COMMIT", error, error_size) != 0)
        status = -1;

    if (status != 0 && error != NULL && error_size != 0 && error[0] == '\0')
        snprintf(error, error_size, "cannot write the installed state: %s",
                 sqlite3_errmsg(database));

    if (sqlite3_close(database) != SQLITE_OK)
        status = -1;

    if (status != 0) {
        remove(temporary);

        if (error != NULL && error_size != 0 && error[0] == '\0')
            snprintf(error, error_size, "cannot write the installed state");

        return -1;
    }

    const int descriptor = open(temporary, O_RDONLY);

    if (descriptor < 0 || fsync(descriptor) != 0) {
        if (descriptor >= 0)
            close(descriptor);

        remove(temporary);

        return fail(error, error_size, "cannot sync the installed state");
    }

    close(descriptor);

    if (rename(temporary, path) != 0) {
        remove(temporary);

        return fail(error, error_size, "cannot commit the installed state");
    }

    return 0;
}
