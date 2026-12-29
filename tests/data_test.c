#include "index.h"
#include "json.h"
#include "manifest.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void expect_json_error(const char* text) {
    struct pkg_json document;

    char error[256] = {0};

    assert(pkg_json_parse(text, strlen(text), &document, error, sizeof error) != 0);
    assert(error[0] != '\0');
}

static void test_json() {
    const char* text =
        "{\"a\": [1, -2, true, false, null], \"b\": {\"c\": \"x\\u00e9\\n\"}}";

    struct pkg_json document;

    char error[256] = {0};

    assert(pkg_json_parse(text, strlen(text), &document, error, sizeof error) == 0);

    const struct pkg_json_value* root = document.root;

    assert(root != NULL && root->type == pkg_json_object);
    assert(pkg_json_count(root) == 2);

    const struct pkg_json_value* list = pkg_json_member(root, "a");

    assert(list != NULL && pkg_json_count(list) == 5);
    assert(pkg_json_at(list, 0)->integer == 1);
    assert(pkg_json_at(list, 1)->integer == -2);
    assert(pkg_json_at(list, 2)->type == pkg_json_boolean &&
           pkg_json_at(list, 2)->boolean);
    assert(pkg_json_at(list, 3)->type == pkg_json_boolean &&
           !pkg_json_at(list, 3)->boolean);
    assert(pkg_json_at(list, 4)->type == pkg_json_null);

    const char* escaped =
        pkg_json_as_string(pkg_json_member(pkg_json_member(root, "b"), "c"));

    assert(escaped != NULL && strcmp(escaped, "x\xc3\xa9\n") == 0);

    pkg_json_free(&document);

    expect_json_error("{\"a\": 1, \"a\": 2}");
    expect_json_error("{\"a\": 1} trailing");
    expect_json_error("[1,]");
    expect_json_error("{\"a\": 01}");
    expect_json_error("\"unterminated");
    expect_json_error("{\"a\": 1.5}");
}

static void test_manifest() {
    const char* text =
        "{\"format_schema\": 2, \"name\": \"hello\", \"version\": \"1.0.0\","
        " \"installed_size\": 4,"
        " \"dependencies\": [{\"name\": \"libc\", \"constraint\": \">=1.0.0, <2.0.0\"}],"
        " \"users\": [{\"name\": \"hellod\", \"system\": true}],"
        " \"files\": ["
        "  {\"path\": \"bin/hello\", \"type\": \"file\", \"mode\": 493, \"size\": 3,"
        "   \"sha256\": "
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"},"
        "  {\"path\": \"etc/hello.conf\", \"type\": \"file\", \"mode\": 420, \"size\": 1,"
        "   \"sha256\": "
        "\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\","
        "   \"config\": true}"
        " ]}";

    struct pkg_manifest manifest;

    char error[256] = {0};

    assert(pkg_manifest_parse(text, strlen(text), &manifest, error, sizeof error) == 0);

    assert(strcmp(manifest.name, "hello") == 0);
    assert(strcmp(manifest.version, "1.0.0") == 0);
    assert(manifest.file_count == 2);
    assert(manifest.files[1].is_config == 1);
    assert(manifest.dependency_count == 1);
    assert(strcmp(manifest.dependencies[0].name, "libc") == 0);
    assert(manifest.user_count == 1 && manifest.users[0].system);

    pkg_manifest_free(&manifest);

    const char* config_outside =
        "{\"format_schema\": 2, \"name\": \"x\", \"version\": \"1.0.0\", \"files\": ["
        " {\"path\": \"usr/x.conf\", \"type\": \"file\", \"mode\": 420, \"size\": 1,"
        "  \"sha256\": "
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
        "  \"config\": true}]}";

    assert(pkg_manifest_parse(config_outside, strlen(config_outside), &manifest, error,
                              sizeof error) != 0);

    const char* duplicate =
        "{\"format_schema\": 2, \"name\": \"x\", \"version\": \"1.0.0\", \"files\": ["
        " {\"path\": \"a\", \"type\": \"file\", \"mode\": 420, \"size\": 1,"
        "  \"sha256\": "
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"},"
        " {\"path\": \"a\", \"type\": \"file\", \"mode\": 420, \"size\": 1,"
        "  \"sha256\": "
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}]}";

    assert(pkg_manifest_parse(duplicate, strlen(duplicate), &manifest, error,
                              sizeof error) != 0);
}

static void test_index() {
    const char* text =
        "{\"schema\": 2, \"arch\": \"x86_64\", \"repository\": {\"name\": \"astia\","
        " \"channel\": \"stable\"}, \"packages\": {"
        " \"hello\": {\"versions\": {"
        "   \"1.0.0\": {\"compression\": \"gzip\","
        "    \"sha256\": "
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
        "    \"size\": 10, \"dependencies\": [], \"drives\": ["
        "      {\"bus\": \"pci\", \"vendor\": \"0x8086\", \"device\": \"0x24fd\"},"
        "      {\"bus\": \"usb\", \"class\": 255}]},"
        "   \"1.1.0\": {\"compression\": \"gzip\","
        "    \"sha256\": "
        "\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\","
        "    \"size\": 11},"
        "   \"2.0.0-rc.1\": {\"compression\": \"gzip\","
        "    \"sha256\": "
        "\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\","
        "    \"size\": 12}}}}}";

    struct pkg_index index;

    char error[256] = {0};

    assert(pkg_index_parse(text, strlen(text), &index, error, sizeof error) == 0);

    assert(strcmp(index.arch, "x86_64") == 0);
    assert(index.package_count == 1);

    const struct pkg_index_package* package = pkg_index_find(&index, "hello");

    assert(package != NULL && package->version_count == 3);
    assert(pkg_index_find(&index, "absent") == NULL);

    struct pkg_constraint constraint;

    // A prerelease sorts before its release, so 2.0.0-rc.1 satisfies <2.0.0.
    assert(pkg_constraint_parse("<2.0.0", &constraint));
    assert(strcmp(pkg_index_best(package, &constraint)->version, "2.0.0-rc.1") == 0);

    assert(pkg_constraint_parse("<2.0.0-rc.1", &constraint));
    assert(strcmp(pkg_index_best(package, &constraint)->version, "1.1.0") == 0);

    assert(pkg_constraint_parse(">=1.0.0", &constraint));
    assert(strcmp(pkg_index_best(package, &constraint)->version, "2.0.0-rc.1") == 0);

    assert(pkg_constraint_parse(">=1.0.0, <2.0.0-rc.1", &constraint));
    assert(strcmp(pkg_index_best(package, &constraint)->version, "1.1.0") == 0);

    assert(pkg_index_best(package, NULL) != NULL);
    assert(strcmp(pkg_index_best(package, NULL)->version, "2.0.0-rc.1") == 0);

    const struct pkg_index_version* first = pkg_index_find_version(package, "1.0.0");

    assert(first != NULL && first->drive_count == 2);
    assert(strcmp(first->drives[0].bus, "pci") == 0);
    assert(strcmp(first->drives[0].vendor, "0x8086") == 0);
    assert(strcmp(first->drives[0].device, "0x24fd") == 0);
    assert(strcmp(first->drives[1].bus, "usb") == 0);
    assert(strcmp(first->drives[1].class_id, "0xff") == 0);

    const char* cache_path = "pkg_drives_test.tmp";

    assert(pkg_index_write(&index, cache_path, error, sizeof error) == 0);
    pkg_index_free(&index);

    FILE* cache_file = fopen(cache_path, "rb");

    assert(cache_file != NULL);

    char   cache[4096];
    size_t cache_length = fread(cache, 1, sizeof cache - 1, cache_file);

    cache[cache_length] = '\0';

    fclose(cache_file);
    remove(cache_path);

    assert(pkg_index_parse(cache, cache_length, &index, error, sizeof error) == 0);

    package = pkg_index_find(&index, "hello");
    first   = package == NULL ? NULL : pkg_index_find_version(package, "1.0.0");

    assert(first != NULL && first->drive_count == 2);
    assert(strcmp(first->drives[0].vendor, "0x8086") == 0);
    assert(strcmp(first->drives[1].class_id, "0xff") == 0);

    pkg_index_free(&index);

    const char* bad_compression =
        "{\"schema\": 2, \"arch\": \"x86_64\", \"packages\": {\"x\": {\"versions\": {"
        " \"1.0.0\": {\"compression\": \"zstd\","
        " \"sha256\": "
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
        " \"size\": 1}}}}}";

    assert(pkg_index_parse(bad_compression, strlen(bad_compression), &index, error,
                           sizeof error) != 0);

    const char* bad_schema = "{\"schema\": 1, \"arch\": \"x86_64\", \"packages\": {}}";

    assert(pkg_index_parse(bad_schema, strlen(bad_schema), &index, error, sizeof error) !=
           0);

    const char* bad_drive =
        "{\"schema\": 2, \"arch\": \"x86_64\", \"packages\": {\"x\": {\"versions\": {"
        "\"1.0.0\": {\"compression\": \"gzip\","
        "\"sha256\": "
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
        "\"size\": 1, \"drives\": [{\"bus\": \"platform\", \"vendor\": \"0x1\"}]}}}}}";

    assert(pkg_index_parse(bad_drive, strlen(bad_drive), &index, error, sizeof error) !=
           0);
}

static void test_groups() {
    const char* text =
        "{\"schema\": 2, \"arch\": \"x86_64\", \"repository\": {\"name\": \"astia\","
        " \"channel\": \"stable\"}, \"packages\": {"
        " \"hello\": {\"versions\": {\"1.0.0\": {\"compression\": \"gzip\","
        "  \"sha256\": "
        "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
        "  \"size\": 10}}},"
        " \"world\": {\"versions\": {\"1.0.0\": {\"compression\": \"gzip\","
        "  \"sha256\": "
        "\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\","
        "  \"size\": 11}}}},"
        " \"groups\": {\"base\": [\"hello\", \"world\"]}}";

    struct pkg_index index;

    char error[256] = {0};

    assert(pkg_index_parse(text, strlen(text), &index, error, sizeof error) == 0);
    assert(index.group_count == 1);

    const struct pkg_index_group* group = pkg_index_find_group(&index, "base");

    assert(group != NULL && group->member_count == 2);
    assert(strcmp(group->members[0], "hello") == 0);
    assert(strcmp(group->members[1], "world") == 0);

    // A group is not a package and vice versa.
    assert(pkg_index_find(&index, "base") == NULL);
    assert(pkg_index_find_group(&index, "hello") == NULL);

    // The writer round-trips groups, so a merged cache keeps them.
    const char* path = "pkg_groups_test.tmp";

    assert(pkg_index_write(&index, path, error, sizeof error) == 0);
    pkg_index_free(&index);

    FILE* file = fopen(path, "rb");

    assert(file != NULL);

    char   written[4096];
    size_t length = fread(written, 1, sizeof written - 1, file);

    written[length] = '\0';

    fclose(file);
    remove(path);

    assert(pkg_index_parse(written, length, &index, error, sizeof error) == 0);
    assert(index.group_count == 1);

    group = pkg_index_find_group(&index, "base");

    assert(group != NULL && group->member_count == 2);
    assert(strcmp(group->members[0], "hello") == 0);
    assert(strcmp(group->members[1], "world") == 0);

    pkg_index_free(&index);

    const char* empty_group = "{\"schema\": 2, \"arch\": \"x86_64\", \"packages\": {},"
                              " \"groups\": {\"base\": []}}";

    assert(pkg_index_parse(empty_group, strlen(empty_group), &index, error,
                           sizeof error) != 0);

    const char* bad_member = "{\"schema\": 2, \"arch\": \"x86_64\", \"packages\": {},"
                             " \"groups\": {\"base\": [\"not a name\"]}}";

    assert(pkg_index_parse(bad_member, strlen(bad_member), &index, error, sizeof error) !=
           0);

    const char* bad_groups = "{\"schema\": 2, \"arch\": \"x86_64\", \"packages\": {},"
                             " \"groups\": []}";

    assert(pkg_index_parse(bad_groups, strlen(bad_groups), &index, error, sizeof error) !=
           0);
}

int main() {
    test_json();
    test_manifest();
    test_index();
    test_groups();

    return 0;
}
