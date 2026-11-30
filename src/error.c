#include "error.h"

#include <stdarg.h>
#include <stdio.h>

static void print(const char* format, va_list arguments) {
    fputs("pkg: error: ", stderr);

    vfprintf(stderr, format, arguments);

    fputc('\n', stderr);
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
