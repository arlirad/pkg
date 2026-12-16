#include "http_limit.h"
#include "pkg.h"
#include <curl/curl.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

struct sink {
    FILE*              file;
    unsigned long long received;
    pkg_progress_fn    progress;
    void*              progress_context;
    int                failed;
    int                too_large;
};

static size_t write_body(char* data, size_t size, size_t count, void* context) {
    struct sink* sink = context;

    size_t bytes;
    size_t written;

    bytes = size * count;

    if (sink->failed || bytes == 0)
        return 0;

    if (!pkg_http_accept_body(sink->received, bytes)) {
        sink->failed    = 1;
        sink->too_large = 1;

        return 0;
    }

    sink->received += bytes;

    written = fwrite(data, 1, bytes, sink->file);
    if (written != bytes) {
        sink->failed = 1;

        return 0;
    }

    if (sink->progress != NULL)
        sink->progress(sink->progress_context, (size_t) sink->received);

    return bytes;
}

static void set_error(char* error, size_t size, const char* text) {
    if (error != NULL && size != 0)
        snprintf(error, size, "%s", text);
}

static int ensure_curl(void) {
    static int initialized;

    if (!initialized && curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK)
        initialized = 1;

    return initialized;
}

int pkg_fetch(const char* url, const char* path, pkg_progress_fn progress,
              void* progress_context, char* error, size_t error_size) {
    FILE*       file;
    CURL*       curl;
    CURLcode    result;
    struct sink sink;

    char curl_error[CURL_ERROR_SIZE] = {0};
    int  closed;

    if (url == NULL || path == NULL) {
        set_error(error, error_size, "missing URL or path");

        return -1;
    }

    if (!ensure_curl()) {
        set_error(error, error_size, "curl initialisation failed");

        return -1;
    }

    file = fopen(path, "wb");
    if (file == NULL) {
        set_error(error, error_size, strerror(errno));

        return -1;
    }

    curl = curl_easy_init();
    if (curl == NULL) {
        fclose(file);
        remove(path);

        set_error(error, error_size, "curl handle allocation failed");

        return -1;
    }

    sink.file             = file;
    sink.received         = 0;
    sink.progress         = progress;
    sink.progress_context = progress_context;
    sink.failed           = 0;
    sink.too_large        = 0;

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, curl_error);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "astia-pkg/0");
    curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE,
                     (curl_off_t) PKG_HTTP_ARCHIVE_LIMIT);

    result = curl_easy_perform(curl);

    curl_easy_cleanup(curl);

    closed = fclose(file);

    if (result != CURLE_OK) {
        remove(path);

        set_error(error, error_size,
                  curl_error[0] != '\0' ? curl_error : curl_easy_strerror(result));

        return -1;
    }

    if (sink.failed) {
        remove(path);

        set_error(error, error_size,
                  sink.too_large ? "archive exceeds the 256 MiB download limit"
                                 : "failed to write the downloaded body");

        return -1;
    }

    if (closed != 0) {
        remove(path);

        set_error(error, error_size, "failed to close the downloaded body");

        return -1;
    }

    return 0;
}
