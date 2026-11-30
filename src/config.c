#include "config.h"

#include <stdio.h>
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

static const char* skip_space(const char* text) {
    while (*text == ' ' || *text == '\t') {
        ++text;
    }

    return text;
}

static void trim_end(char* text) {
    size_t length = strlen(text);

    while (length > 0 && (text[length - 1] == ' ' || text[length - 1] == '\t' ||
                          text[length - 1] == '\r' || text[length - 1] == '\n')) {
        text[--length] = '\0';
    }
}

/// Value after `key:` on one line, with surrounding whitespace removed.
static int take_value(const char* line, const char* key, char* out, size_t capacity) {
    const size_t key_length = strlen(key);

    const char* value = skip_space(line + key_length);

    if (*value != ':')
        return -1;

    ++value;

    value = skip_space(value);

    size_t length = strlen(value);

    while (length > 0 && (value[length - 1] == ' ' || value[length - 1] == '\t')) {
        --length;
    }

    if (length == 0 || length >= capacity)
        return -1;

    memcpy(out, value, length);

    out[length] = '\0';

    return 0;
}

int pkg_config_load(const char* path, struct pkg_config* config, char* error,
                    size_t error_size) {
    memset(config, 0, sizeof *config);

    FILE* file = fopen(path, "rb");
    if (file == NULL)
        return 0; // no configuration: no default repository

    char line[PKG_URL_MAX + 128];
    int  in_repos = 0;

    while (fgets(line, sizeof line, file) != NULL) {
        trim_end(line);

        const char* content = skip_space(line);

        if (*content == '\0' || *content == '#')
            continue;

        if (!in_repos) {
            if (strncmp(content, "repos:", 6) != 0 ||
                (content[6] != '\0' && content[6] != ' ')) {
                fclose(file);

                return fail(error, error_size, "pkg.yaml: expected a repos: list");
            }

            in_repos = 1;

            continue;
        }

        if (strncmp(content, "-", 1) == 0) {
            if (config->repo_count == PKG_CONFIG_MAX_REPOS) {
                fclose(file);

                return fail(error, error_size, "pkg.yaml: too many repositories");
            }

            struct pkg_repo* repo = &config->repos[config->repo_count];

            memset(repo, 0, sizeof *repo);
            ++config->repo_count;

            content = skip_space(content + 1);

            const char* name = skip_space(content);

            if (strncmp(name, "name", 4) == 0) {
                if (take_value(name, "name", repo->name, sizeof repo->name) != 0) {
                    fclose(file);

                    return fail(error, error_size, "pkg.yaml: invalid repository name");
                }
            }

            continue;
        }

        if (config->repo_count == 0) {
            fclose(file);

            return fail(error, error_size, "pkg.yaml: entry outside a repository");
        }

        struct pkg_repo* repo = &config->repos[config->repo_count - 1];

        if (strncmp(content, "url", 3) == 0) {
            if (take_value(content, "url", repo->url, sizeof repo->url) != 0) {
                fclose(file);

                return fail(error, error_size, "pkg.yaml: invalid repository url");
            }

            continue;
        }

        if (strncmp(content, "name", 4) == 0) {
            if (take_value(content, "name", repo->name, sizeof repo->name) != 0) {
                fclose(file);

                return fail(error, error_size, "pkg.yaml: invalid repository name");
            }

            continue;
        }

        fclose(file);

        return fail(error, error_size, "pkg.yaml: unknown key");
    }

    fclose(file);

    for (size_t index = 0; index < config->repo_count; ++index) {
        if (config->repos[index].url[0] == '\0')
            return fail(error, error_size, "pkg.yaml: repository without a url");
    }

    return 0;
}

const char* pkg_config_repo(const struct pkg_config* config, const char* requested) {
    static char selected[PKG_URL_MAX];

    if (requested != NULL) {
        for (size_t index = 0; index < config->repo_count; ++index) {
            if (strcmp(config->repos[index].name, requested) == 0)
                return config->repos[index].url;
        }

        return requested;
    }

    if (config->repo_count == 0)
        return NULL;

    copy_text(selected, sizeof selected, config->repos[0].url);

    return selected;
}
