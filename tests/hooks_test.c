#define _POSIX_C_SOURCE 200809L

#include "ops.h"
#include <sys/stat.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* hooks.c references the store join in the guarded wrapper only; the test
 * drives the directory runner directly. */
void pkg_store_path(const struct pkg_store* store, const char* relative, char* out,
                    size_t capacity) {
    (void) store;
    snprintf(out, capacity, "/tmp/%s", relative);
}

static void write_text(const char* path, const char* text) {
    FILE* file = fopen(path, "w");
    if (file == NULL) {
        perror("fopen");
        exit(2);
    }

    fputs(text, file);
    fclose(file);
}

static void read_text(const char* path, char* out, size_t capacity) {
    out[0] = '\0';

    FILE* file = fopen(path, "r");

    if (file == NULL)
        return;

    size_t used = fread(out, 1, capacity - 1, file);

    out[used] = '\0';

    fclose(file);
}

static void test_parse(void) {
    char path[256];

    snprintf(path, sizeof path, "/tmp/pkg-hooks-parse-%d.yaml", (int) getpid());

    write_text(path, "# comment\n"
                     "description: \"Rebuild the initrd\"\n"
                     "command: 'echo hi'   # trailing\n"
                     "on:\n"
                     "  - kernel\n"
                     "  - \"path:/mod\"\n");

    struct pkg_hook hook;

    char error[256] = {0};

    CHECK(pkg_hook_parse(path, &hook, error, sizeof error) == 0);
    CHECK(strcmp(hook.description, "Rebuild the initrd") == 0);
    CHECK(strcmp(hook.command, "echo hi") == 0);
    CHECK(hook.on_count == 2);
    CHECK(strcmp(hook.on[0], "kernel") == 0);
    CHECK(strcmp(hook.on[1], "path:/mod") == 0);

    write_text(path, "command: 'x'\n");
    CHECK(pkg_hook_parse(path, &hook, error, sizeof error) == -1);
    CHECK(strstr(error, "missing 'on'") != NULL);

    write_text(path, "on:\n  - kernel\n");
    CHECK(pkg_hook_parse(path, &hook, error, sizeof error) == -1);
    CHECK(strstr(error, "missing 'command'") != NULL);

    write_text(path, "command: 'x'\non:\n  - kernel\nbogus: 1\n");
    CHECK(pkg_hook_parse(path, &hook, error, sizeof error) == -1);
    CHECK(strstr(error, "unknown key") != NULL);

    unlink(path);
}

static void test_match(void) {
    struct pkg_state_file files[2] = {0};

    snprintf(files[0].path, sizeof files[0].path, "mod/usb.km");
    snprintf(files[0].package, sizeof files[0].package, "usb");
    snprintf(files[1].path, sizeof files[1].path, "bin/sh");
    snprintf(files[1].package, sizeof files[1].package, "dash");

    struct pkg_state state = {0};

    state.files      = files;
    state.file_count = 2;

    struct pkg_hook hook = {0};

    snprintf(hook.on[0], sizeof hook.on[0], "kernel");
    snprintf(hook.on[1], sizeof hook.on[1], "path:/mod");

    hook.on_count = 2;

    const char* changed[] = {"usb", "dash"};

    char names[4][PKG_NAME_MAX];

    const size_t matched = pkg_hook_match(&hook, &state, changed, 2, names, 4);

    CHECK(matched == 1);
    CHECK(strcmp(names[0], "usb") == 0);

    const char* other[] = {"bash"};

    CHECK(pkg_hook_match(&hook, &state, other, 1, names, 4) == 0);
}

static void test_run_directory(void) {
    char directory[] = "/tmp/pkg-hooks-run-XXXXXX";

    if (mkdtemp(directory) == NULL) {
        perror("mkdtemp");
        exit(2);
    }

    char hooks[300];

    snprintf(hooks, sizeof hooks, "%s/hooks", directory);
    mkdir(hooks, 0755);

    char marker[300];

    snprintf(marker, sizeof marker, "%s/marker", directory);

    char hook_path[512];

    snprintf(hook_path, sizeof hook_path, "%s/10.test.yaml", hooks);

    char text[600];

    snprintf(
        text, sizeof text,
        "description: 'record the matched packages'\n"
        "command: 'printf '%%s %%s' \"$PKG_HOOK_PACKAGES\" \"$PKG_HOOK_ACTION\" > %s'\n"
        "on:\n"
        "  - kernel\n"
        "  - 'path:/mod'\n",
        marker);
    write_text(hook_path, text);

    struct pkg_state_file files[1] = {0};

    snprintf(files[0].path, sizeof files[0].path, "mod/usb.km");
    snprintf(files[0].package, sizeof files[0].package, "usb");

    struct pkg_context context = {0};

    context.state.files      = files;
    context.state.file_count = 1;

    snprintf(context.store.root, sizeof context.store.root, "/");

    pkg_hooks_record(&context, "usb", 0);

    char error[256] = {0};

    CHECK(pkg_hooks_run_directory(&context, hooks, "install", error, sizeof error) == 0);

    char recorded[128];

    read_text(marker, recorded, sizeof recorded);
    CHECK(strcmp(recorded, "usb install") == 0);

    // A changed package that matches nothing leaves the hook alone.
    unlink(marker);

    context.changed_count = 0;

    pkg_hooks_record(&context, "bash", 0);
    CHECK(pkg_hooks_run_directory(&context, hooks, "upgrade", error, sizeof error) == 0);

    char absent[8];

    read_text(marker, absent, sizeof absent);
    CHECK(absent[0] == '\0');

    // A failing command is reported and stops the run.
    unlink(marker);
    snprintf(hook_path, sizeof hook_path, "%s/20.fail.yaml", hooks);
    write_text(hook_path, "command: 'exit 3'\non:\n  - usb\n");

    context.changed_count = 0;

    pkg_hooks_record(&context, "usb", 1);

    CHECK(pkg_hooks_run_directory(&context, hooks, "upgrade", error, sizeof error) == -1);
    CHECK(strstr(error, "20.fail.yaml") != NULL);

    char cleanup[320];

    snprintf(cleanup, sizeof cleanup, "rm -rf %s", directory);
    (void) system(cleanup);
}

int main(void) {
    test_parse();
    test_match();
    test_run_directory();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);

        return 1;
    }

    printf("pkg hooks tests ok\n");

    return 0;
}
