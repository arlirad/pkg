#include "index.h"

#include "json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(char* error, size_t size, const char* text) {
    if (error != NULL && size != 0)
        snprintf(error, size, "%s", text);

    return -1;
}

static int copy_text(char* destination, size_t capacity, const char* source) {
    const size_t length = strlen(source);
    if (length >= capacity)
        return -1;

    memcpy(destination, source, length + 1);

    return 0;
}

static int valid_sha256(const char* text) {
    if (text == NULL || strlen(text) != 64)
        return 0;

    for (size_t index = 0; index < 64; ++index) {
        const char value = text[index];

        if (!((value >= '0' && value <= '9') || (value >= 'a' && value <= 'f')))
            return 0;
    }

    return 1;
}

static int parse_dependencies(const struct pkg_json_value* list,
                              struct pkg_index_version* version, char* error,
                              size_t error_size) {
    if (list == NULL)
        return 0;

    if (list->type != pkg_json_array)
        return fail(error, error_size, "dependencies must be an array");

    for (const struct pkg_json_value* entry = list->first; entry != NULL;
         entry                              = entry->next) {
        if (entry->type != pkg_json_object)
            return fail(error, error_size, "each dependency must be an object");

        const char* name = pkg_json_as_string(pkg_json_member(entry, "name"));
        const char* text = pkg_json_as_string(pkg_json_member(entry, "constraint"));

        if (name == NULL || !pkg_valid_name(name))
            return fail(error, error_size, "invalid dependency name");

        struct pkg_dependency dependency = {0};

        if (copy_text(dependency.name, sizeof dependency.name, name) != 0)
            return fail(error, error_size, "dependency name is too long");

        // An empty constraint means "any version", same as omitting it.
        if (text != NULL && text[0] != '\0') {
            struct pkg_constraint parsed;

            if (!pkg_constraint_parse(text, &parsed))
                return fail(error, error_size, "invalid dependency constraint");

            if (copy_text(dependency.constraint, sizeof dependency.constraint, text) != 0)
                return fail(error, error_size, "dependency constraint is too long");
        }

        struct pkg_dependency* grown = realloc(
            version->dependencies, (version->dependency_count + 1) * sizeof *grown);
        if (grown == NULL)
            return fail(error, error_size, "out of memory");

        version->dependencies                              = grown;
        version->dependencies[version->dependency_count++] = dependency;
    }

    return 0;
}

static int parse_drive_uint(const struct pkg_json_value* value, unsigned long long maximum,
                             int width, char* out, size_t capacity, const char* field,
                             char* error, size_t error_size) {
    unsigned long long number = 0;

    if (value->type == pkg_json_integer) {
        if (value->integer < 0)
            return fail(error, error_size, "drive field must not be negative");

        number = (unsigned long long) value->integer;
    } else if (value->type == pkg_json_string) {
        if (value->text[0] == '\0' || value->text[0] == '-')
            return fail(error, error_size, "invalid drive field");

        char* end = NULL;

        errno = 0;
        number    = strtoull(value->text, &end, 0);

        if (errno != 0 || end == value->text || *end != '\0')
            return fail(error, error_size, "invalid drive field");
    } else {
        return fail(error, error_size, "drive field must be a string or integer");
    }

    if (number > maximum)
        return fail(error, error_size, "drive field out of range");

    char text[32];

    snprintf(text, sizeof text, width == 4 ? "0x%04llx" : "0x%02llx", number);

    if (copy_text(out, capacity, text) != 0)
        return fail(error, error_size, "drive field is too long");

    (void) field;

    return 0;
}

static int valid_drive_modalias(const char* text) {
    for (const char* at = text; *at != '\0'; ++at) {
        const char value = *at;
        const int allowed =
            (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
            (value >= '0' && value <= '9') || value == '.' || value == '_' ||
            value == ':' || value == '*' || value == '?' || value == '[' ||
            value == ']' || value == '!' || value == '+' || value == '/' ||
            value == '-';

        if (!allowed)
            return 0;
    }

    return 1;
}

static int parse_one_drive(const struct pkg_json_value* entry, struct pkg_drive* drive,
                           char* error, size_t error_size) {
    if (entry->type != pkg_json_object)
        return fail(error, error_size, "each drive entry must be an object");

    for (const struct pkg_json_value* member = entry->first; member != NULL;
         member                              = member->next) {
        const char* key = member->key;

        const int known =
            key != NULL &&
            (strcmp(key, "bus") == 0 || strcmp(key, "vendor") == 0 ||
             strcmp(key, "device") == 0 || strcmp(key, "class") == 0 ||
             strcmp(key, "subclass") == 0 || strcmp(key, "prog-if") == 0 ||
             strcmp(key, "modalias") == 0);

        if (!known)
            return fail(error, error_size, "unknown key in drive entry");
    }

    const struct pkg_json_value* modalias = pkg_json_member(entry, "modalias");
    if (modalias != NULL) {
        const char* text = pkg_json_as_string(modalias);

        if (text == NULL || text[0] == '\0' || !valid_drive_modalias(text) ||
            copy_text(drive->modalias, sizeof drive->modalias, text) != 0)
            return fail(error, error_size, "invalid drive modalias");

        if (pkg_json_count(entry) != 1)
            return fail(error, error_size,
                        "drive modalias cannot be combined with other keys");

        return 0;
    }

    const struct pkg_json_value* bus = pkg_json_member(entry, "bus");
    const char*                  bus_text = pkg_json_as_string(bus);

    if (bus_text == NULL ||
        (strcmp(bus_text, "pci") != 0 && strcmp(bus_text, "usb") != 0 &&
         strcmp(bus_text, "platform") != 0))
        return fail(error, error_size, "invalid drive bus");

    if (copy_text(drive->bus, sizeof drive->bus, bus_text) != 0)
        return fail(error, error_size, "drive bus is too long");

    if (strcmp(bus_text, "platform") == 0 && pkg_json_count(entry) != 1)
        return fail(error, error_size, "only bus is supported for platform drives");

    const struct pkg_json_value* vendor = pkg_json_member(entry, "vendor");
    const struct pkg_json_value* device = pkg_json_member(entry, "device");
    const struct pkg_json_value* class_id = pkg_json_member(entry, "class");
    const struct pkg_json_value* subclass = pkg_json_member(entry, "subclass");
    const struct pkg_json_value* prog_if = pkg_json_member(entry, "prog-if");

    if (vendor != NULL &&
        parse_drive_uint(vendor, 0xFFFF, 4, drive->vendor, sizeof drive->vendor,
                         "vendor", error, error_size) != 0)
        return -1;

    if (device != NULL &&
        parse_drive_uint(device, 0xFFFF, 4, drive->device, sizeof drive->device,
                         "device", error, error_size) != 0)
        return -1;

    if (class_id != NULL &&
        parse_drive_uint(class_id, 0xFF, 2, drive->class_id, sizeof drive->class_id,
                         "class", error, error_size) != 0)
        return -1;

    if (subclass != NULL &&
        parse_drive_uint(subclass, 0xFF, 2, drive->subclass, sizeof drive->subclass,
                         "subclass", error, error_size) != 0)
        return -1;

    if (prog_if != NULL &&
        parse_drive_uint(prog_if, 0xFF, 2, drive->prog_if, sizeof drive->prog_if,
                         "prog-if", error, error_size) != 0)
        return -1;

    return 0;
}

static int same_drive(const struct pkg_drive* left, const struct pkg_drive* right) {
    return strcmp(left->bus, right->bus) == 0 &&
           strcmp(left->vendor, right->vendor) == 0 &&
           strcmp(left->device, right->device) == 0 &&
           strcmp(left->class_id, right->class_id) == 0 &&
           strcmp(left->subclass, right->subclass) == 0 &&
           strcmp(left->prog_if, right->prog_if) == 0 &&
           strcmp(left->modalias, right->modalias) == 0;
}

static int parse_drives(const struct pkg_json_value* list,
                        struct pkg_index_version* version, char* error,
                        size_t error_size) {
    if (list == NULL)
        return 0;

    if (list->type != pkg_json_array)
        return fail(error, error_size, "drives must be an array");

    for (const struct pkg_json_value* entry = list->first; entry != NULL;
         entry                              = entry->next) {
        struct pkg_drive drive = {0};

        if (parse_one_drive(entry, &drive, error, error_size) != 0)
            return -1;

        for (size_t index = 0; index < version->drive_count; ++index) {
            if (same_drive(&version->drives[index], &drive))
                return fail(error, error_size, "duplicate drive entry");
        }

        struct pkg_drive* grown =
            realloc(version->drives, (version->drive_count + 1) * sizeof *grown);
        if (grown == NULL)
            return fail(error, error_size, "out of memory");

        version->drives                        = grown;
        version->drives[version->drive_count++] = drive;
    }

    return 0;
}

void pkg_index_free(struct pkg_index* index) {
    for (size_t package = 0; package < index->package_count; ++package) {
        for (size_t version = 0; version < index->packages[package].version_count;
             ++version) {
            free(index->packages[package].versions[version].dependencies);
            free(index->packages[package].versions[version].drives);
        }

        free(index->packages[package].versions);
    }

    free(index->packages);
    free(index->groups);

    index->packages      = NULL;
    index->package_count = 0;
    index->groups        = NULL;
    index->group_count   = 0;
}

int pkg_index_parse(const char* text, size_t length, struct pkg_index* out, char* error,
                    size_t error_size) {
    memset(out, 0, sizeof *out);

    struct pkg_json document;

    if (pkg_json_parse(text, length, &document, error, error_size) != 0)
        return -1;

    const struct pkg_json_value* root = document.root;

    if (root == NULL || root->type != pkg_json_object) {
        pkg_json_free(&document);

        return fail(error, error_size, "index root must be an object");
    }

    const struct pkg_json_value* schema =
        pkg_json_as_integer(pkg_json_member(root, "schema"));

    if (schema == NULL || schema->integer != 2) {
        pkg_json_free(&document);

        return fail(error, error_size, "unsupported index schema (expected 2)");
    }

    out->schema = 2;

    const char* arch = pkg_json_as_string(pkg_json_member(root, "arch"));

    if (arch == NULL || copy_text(out->arch, sizeof out->arch, arch) != 0) {
        pkg_json_free(&document);

        return fail(error, error_size, "index without a valid arch");
    }

    const struct pkg_json_value* repository = pkg_json_member(root, "repository");

    if (repository != NULL && repository->type == pkg_json_object) {
        const char* name    = pkg_json_as_string(pkg_json_member(repository, "name"));
        const char* channel = pkg_json_as_string(pkg_json_member(repository, "channel"));

        if (name != NULL)
            copy_text(out->repository, sizeof out->repository, name);

        if (channel != NULL)
            copy_text(out->channel, sizeof out->channel, channel);
    }

    const struct pkg_json_value* packages = pkg_json_member(root, "packages");

    if (packages == NULL || packages->type != pkg_json_object) {
        pkg_json_free(&document);

        return fail(error, error_size, "index without a packages object");
    }

    for (const struct pkg_json_value* entry = packages->first; entry != NULL;
         entry                              = entry->next) {
        if (entry->type != pkg_json_object || entry->key == NULL ||
            !pkg_valid_name(entry->key)) {
            pkg_json_free(&document);
            pkg_index_free(out);

            return fail(error, error_size, "invalid package name in the index");
        }

        struct pkg_index_package package = {0};

        if (copy_text(package.name, sizeof package.name, entry->key) != 0) {
            pkg_json_free(&document);
            pkg_index_free(out);

            return fail(error, error_size, "package name is too long");
        }

        const struct pkg_json_value* versions = pkg_json_member(entry, "versions");

        if (versions == NULL || versions->type != pkg_json_object) {
            pkg_json_free(&document);
            pkg_index_free(out);

            return fail(error, error_size, "package without a versions object");
        }

        for (const struct pkg_json_value* version = versions->first; version != NULL;
             version                              = version->next) {
            if (version->type != pkg_json_object || version->key == NULL) {
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size, "invalid version entry");
            }

            struct pkg_version parsed_version;

            if (!pkg_version_parse(version->key, &parsed_version)) {
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size, "invalid version in the index");
            }

            struct pkg_index_version record = {0};

            if (copy_text(record.version, sizeof record.version, version->key) != 0) {
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size, "version string is too long");
            }

            const char* compression =
                pkg_json_as_string(pkg_json_member(version, "compression"));
            const char* digest = pkg_json_as_string(pkg_json_member(version, "sha256"));
            const struct pkg_json_value* size =
                pkg_json_as_integer(pkg_json_member(version, "size"));

            if (compression == NULL || strcmp(compression, "gzip") != 0) {
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size, "unsupported archive compression");
            }

            if (copy_text(record.compression, sizeof record.compression, compression) !=
                0) {
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size, "compression name is too long");
            }

            if (!valid_sha256(digest)) {
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size, "archive digest must be 64 lowercase hex");
            }

            memcpy(record.sha256, digest, sizeof record.sha256);

            if (size == NULL || size->integer < 0) {
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size,
                            "archive size must be a non-negative integer");
            }

            record.size = (unsigned long long) size->integer;

            // Cache-only provenance; a published index may carry it, but the
            // sync overwrites it with the index it actually came from.
            const char* source = pkg_json_as_string(pkg_json_member(version, "index"));

            if (source != NULL &&
                copy_text(record.index_url, sizeof record.index_url, source) != 0) {
                free(record.dependencies);
                free(record.drives);
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size, "version index url is too long");
            }

            if (parse_dependencies(pkg_json_member(version, "dependencies"), &record,
                                   error, error_size) != 0) {
                free(record.dependencies);
                free(record.drives);
                pkg_json_free(&document);
                pkg_index_free(out);

                return -1;
            }

            if (parse_drives(pkg_json_member(version, "drives"), &record, error,
                             error_size) != 0) {
                free(record.dependencies);
                free(record.drives);
                pkg_json_free(&document);
                pkg_index_free(out);

                return -1;
            }

            struct pkg_index_version* grown =
                realloc(package.versions, (package.version_count + 1) * sizeof *grown);
            if (grown == NULL) {
                free(record.dependencies);
                free(record.drives);
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size, "out of memory");
            }

            package.versions                          = grown;
            package.versions[package.version_count++] = record;
        }

        struct pkg_index_package* grown =
            realloc(out->packages, (out->package_count + 1) * sizeof *grown);
        if (grown == NULL) {
            free(package.versions);
            pkg_json_free(&document);
            pkg_index_free(out);

            return fail(error, error_size, "out of memory");
        }

        out->packages                       = grown;
        out->packages[out->package_count++] = package;
    }

    const struct pkg_json_value* groups = pkg_json_member(root, "groups");
    if (groups != NULL) {
        if (groups->type != pkg_json_object) {
            pkg_json_free(&document);
            pkg_index_free(out);

            return fail(error, error_size, "the index groups must be an object");
        }

        size_t group_count = 0;

        for (const struct pkg_json_value* entry = groups->first; entry != NULL;
             entry                              = entry->next) {
            ++group_count;
        }

        if (group_count > PKG_MAX_GROUPS) {
            pkg_json_free(&document);
            pkg_index_free(out);

            return fail(error, error_size, "the index has too many groups");
        }

        if (group_count != 0) {
            out->groups = calloc(group_count, sizeof *out->groups);

            if (out->groups == NULL) {
                pkg_json_free(&document);
                pkg_index_free(out);

                return fail(error, error_size, "out of memory");
            }

            for (const struct pkg_json_value* entry = groups->first; entry != NULL;
                 entry                              = entry->next) {
                if (entry->type != pkg_json_array || entry->key == NULL ||
                    !pkg_valid_name(entry->key) ||
                    copy_text(out->groups[out->group_count].name,
                              sizeof out->groups[out->group_count].name,
                              entry->key) != 0) {
                    pkg_json_free(&document);
                    pkg_index_free(out);

                    return fail(error, error_size, "invalid group name in the index");
                }

                struct pkg_index_group* group = &out->groups[out->group_count];

                if (entry->first == NULL) {
                    pkg_json_free(&document);
                    pkg_index_free(out);

                    char message[96];

                    snprintf(message, sizeof message, "group %s has no members",
                             group->name);

                    return fail(error, error_size, message);
                }

                for (const struct pkg_json_value* member = entry->first; member != NULL;
                     member                              = member->next) {
                    const char* name = pkg_json_as_string(member);

                    if (name == NULL || !pkg_valid_name(name) ||
                        group->member_count == PKG_GROUP_MEMBERS_MAX ||
                        copy_text(group->members[group->member_count],
                                  sizeof group->members[group->member_count],
                                  name) != 0) {
                        pkg_json_free(&document);
                        pkg_index_free(out);

                        char message[96];

                        snprintf(message, sizeof message, "invalid member in group %s",
                                 group->name);

                        return fail(error, error_size, message);
                    }

                    ++group->member_count;
                }

                ++out->group_count;
            }
        }
    }

    pkg_json_free(&document);

    return 0;
}

static int write_escaped(FILE* file, const char* text) {
    for (const unsigned char* at = (const unsigned char*) text; *at != '\0'; ++at) {
        switch (*at) {
        case '"':
            fputs("\\\"", file);

            break;
        case '\\':
            fputs("\\\\", file);

            break;
        case '\n':
            fputs("\\n", file);

            break;
        case '\r':
            fputs("\\r", file);

            break;
        case '\t':
            fputs("\\t", file);

            break;
        default:
            if (*at < 0x20)
                fprintf(file, "\\u%04x", *at);
            else
                fputc(*at, file);

            break;
        }

        if (ferror(file))
            return -1;
    }

    return 0;
}

int pkg_index_write(const struct pkg_index* index, const char* path, char* error,
                    size_t error_size) {
    FILE* file = fopen(path, "wb");
    if (file == NULL)
        return fail(error, error_size, "cannot write the cached index");

    int failed = 0;

    fputs("{\n  \"schema\": 2,\n  \"arch\": \"", file);

    failed = write_escaped(file, index->arch) != 0;

    fputs("\",\n  \"packages\": {", file);

    for (size_t package_index = 0; !failed && package_index < index->package_count;
         ++package_index) {
        const struct pkg_index_package* package = &index->packages[package_index];

        fputs(package_index == 0 ? "\n" : ",\n", file);
        fputs("    \"", file);

        failed = write_escaped(file, package->name) != 0;

        fputs("\": {\n      \"versions\": {", file);

        for (size_t version_index = 0; !failed && version_index < package->version_count;
             ++version_index) {
            const struct pkg_index_version* version = &package->versions[version_index];

            fputs(version_index == 0 ? "\n" : ",\n", file);
            fputs("        \"", file);

            failed = write_escaped(file, version->version) != 0;

            fputs("\": {\n          \"compression\": \"", file);

            failed = failed || write_escaped(file, version->compression) != 0;

            fputs("\",\n          \"sha256\": \"", file);

            failed = failed || write_escaped(file, version->sha256) != 0;

            fprintf(file, "\",\n          \"size\": %llu,\n          \"index\": \"",
                    version->size);

            failed = failed || write_escaped(file, version->index_url) != 0;

            fputs("\",\n          \"dependencies\": [", file);

            for (size_t dependency = 0; !failed && dependency < version->dependency_count;
                 ++dependency) {
                fputs(dependency == 0 ? "\n" : ",\n", file);
                fputs("            {\"name\": \"", file);

                failed = write_escaped(file, version->dependencies[dependency].name) != 0;

                fputs("\", \"constraint\": \"", file);

                failed = failed ||
                         write_escaped(file,
                                       version->dependencies[dependency].constraint) != 0;

                fputs("\"}", file);
            }

            if (!failed && version->dependency_count != 0)
                fputs("\n          ", file);

            fputs("]", file);

            if (!failed && version->drive_count != 0) {
                fputs(",\n          \"drives\": [", file);

                for (size_t drive_index = 0;
                     !failed && drive_index < version->drive_count; ++drive_index) {
                    const struct pkg_drive* drive = &version->drives[drive_index];

                    fputs(drive_index == 0 ? "\n            {" : ",\n            {",
                          file);

                    if (drive->modalias[0] != '\0') {
                        fputs("\"modalias\": \"", file);

                        failed = write_escaped(file, drive->modalias) != 0;

                        fputs("\"}", file);
                        continue;
                    }

                    fputs("\"bus\": \"", file);

                    failed = write_escaped(file, drive->bus) != 0;

                    fputs("\"", file);

#define WRITE_DRIVE_FIELD(name, field)                                             \
    if (!failed && drive->field[0] != '\0') {                                      \
        fputs(", \"" name "\": \"", file);                                      \
        failed = write_escaped(file, drive->field) != 0;                           \
        fputs("\"", file);                                                        \
    }

                    WRITE_DRIVE_FIELD("vendor", vendor)
                    WRITE_DRIVE_FIELD("device", device)
                    WRITE_DRIVE_FIELD("class", class_id)
                    WRITE_DRIVE_FIELD("subclass", subclass)
                    WRITE_DRIVE_FIELD("prog-if", prog_if)

#undef WRITE_DRIVE_FIELD

                    fputs("}", file);
                }

                if (!failed)
                    fputs("\n          ", file);

                fputs("]", file);
            }

            fputs("\n        }", file);
        }

        if (!failed && package->version_count != 0)
            fputs("\n      ", file);

        fputs("}\n    }", file);
    }

    if (!failed && index->package_count != 0)
        fputs("\n  ", file);

    fputs("}", file);

    if (!failed && index->group_count != 0) {
        fputs(",\n  \"groups\": {", file);

        for (size_t group_index = 0; group_index < index->group_count; ++group_index) {
            const struct pkg_index_group* group = &index->groups[group_index];

            fputs(group_index == 0 ? "\n" : ",\n", file);
            fputs("    \"", file);

            failed = write_escaped(file, group->name) != 0;

            fputs("\": [", file);

            for (size_t member = 0; member < group->member_count; ++member) {
                fputs(member == 0 ? "\n" : ",\n", file);
                fputs("      \"", file);

                failed = failed || write_escaped(file, group->members[member]) != 0;

                fputs("\"", file);
            }

            if (!failed && group->member_count != 0)
                fputs("\n    ", file);

            fputs("]", file);
        }

        if (!failed)
            fputs("\n  ", file);

        fputs("}", file);
    }

    fputs("\n}\n", file);

    if (ferror(file))
        failed = 1;

    if (fclose(file) != 0)
        failed = 1;

    if (failed) {
        remove(path);

        return fail(error, error_size, "cannot write the cached index");
    }

    return 0;
}

const struct pkg_index_package* pkg_index_find(const struct pkg_index* index,
                                               const char*             name) {
    for (size_t position = 0; position < index->package_count; ++position) {
        if (strcmp(index->packages[position].name, name) == 0)
            return &index->packages[position];
    }

    return NULL;
}

const struct pkg_index_group* pkg_index_find_group(const struct pkg_index* index,
                                                   const char*             name) {
    if (index == NULL || name == NULL)
        return NULL;

    for (size_t group = 0; group < index->group_count; ++group) {
        if (strcmp(index->groups[group].name, name) == 0)
            return &index->groups[group];
    }

    return NULL;
}

const struct pkg_index_version*
pkg_index_find_version(const struct pkg_index_package* package, const char* version) {
    for (size_t position = 0; position < package->version_count; ++position) {
        if (strcmp(package->versions[position].version, version) == 0)
            return &package->versions[position];
    }

    return NULL;
}

const struct pkg_index_version* pkg_index_best(const struct pkg_index_package* package,
                                               const struct pkg_constraint* constraint) {
    const struct pkg_index_version* best = NULL;
    struct pkg_version              best_parsed;

    for (size_t position = 0; position < package->version_count; ++position) {
        struct pkg_version parsed;

        if (!pkg_version_parse(package->versions[position].version, &parsed))
            continue;

        if (constraint != NULL && !pkg_constraint_satisfied(constraint, &parsed))
            continue;

        if (best == NULL || pkg_version_compare(&parsed, &best_parsed) > 0) {
            best        = &package->versions[position];
            best_parsed = parsed;
        }
    }

    return best;
}
