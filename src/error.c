#include "error.h"

#include <stdarg.h>
#include <stdio.h>

#if defined(PKG_ASTIAUTILS)
#include <astia/utils/io.h>
#endif

static void print(const char* format, va_list arguments) {
#if defined(PKG_ASTIAUTILS)
    char message[512];
    int  used = snprintf(message, sizeof message, "error: ");

    if (used < 0 || (size_t) used >= sizeof message)
        used = 0;

    vsnprintf(message + used, sizeof message - (size_t) used, format, arguments);

    (void) cu_error("pkg", message);
#else
    fputs("pkg: error: ", stderr);

    vfprintf(stderr, format, arguments);

    fputc('\n', stderr);
#endif
}

int pkg_fail(const char* format, ...) {
    va_list arguments;

    va_start(arguments, format);

    print(format, arguments);

    va_end(arguments);

    return 1;
}

int pkg_reject(const char* format, ...) {
    va_list arguments;

    va_start(arguments, format);

    print(format, arguments);

    va_end(arguments);

    return 0;
}
