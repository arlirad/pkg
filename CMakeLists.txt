# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Arlirad

if(ASTIA_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    find_package(CURL QUIET)
    find_package(SQLite3 REQUIRED)
    enable_language(C)

    # Shared userspace plumbing (argument permutation, help rendering, I/O).
    # The integration tree carries it as the utils/astiautils submodule; the
    # cross build links the sysroot's libastiautils instead.
    set(ASTIAUTILS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../utils/astiautils)

    if(NOT EXISTS ${ASTIAUTILS_DIR}/include/astia/utils/help.h)
        message(FATAL_ERROR
            "pkg: libastiautils is missing at ${ASTIAUTILS_DIR}; "
            "run toolchain/init-submodules.sh")
    endif()

    add_library(pkg_astiautils STATIC
        ${ASTIAUTILS_DIR}/src/args.c
        ${ASTIAUTILS_DIR}/src/help.c
        ${ASTIAUTILS_DIR}/src/io.c
        ${ASTIAUTILS_DIR}/src/line.c
        ${ASTIAUTILS_DIR}/src/mode.c
        ${ASTIAUTILS_DIR}/src/stack.c)
    target_include_directories(pkg_astiautils PUBLIC ${ASTIAUTILS_DIR}/include)
    astia_apply_host_sanitizers(pkg_astiautils)
    link_libraries(pkg_astiautils)

    # The prototype's Python driver consumes this helper through
    # PKG_GETOPT_HELPER; it shares pkg_parse_cli() with the native binary.
    set(PKG_CORE_SOURCES src/error.c src/version.c src/constraint.c src/sha256.c
            src/inflate.c src/tar.c src/path.c src/json.c src/manifest.c
            src/index.c src/state.c src/state_json.c src/config.c)

    set(PKG_BINARY_SOURCES src/main.c src/cli.c src/http.c src/store.c src/ops.c
        src/hooks.c src/accounts.c src/backup.c)

    add_executable(pkg_core_test tests/core_test.c ${PKG_CORE_SOURCES})
    target_include_directories(pkg_core_test PRIVATE src)
    target_link_libraries(pkg_core_test PRIVATE SQLite::SQLite3)
    astia_apply_host_sanitizers(pkg_core_test)
    add_test(NAME pkg_core_test COMMAND pkg_core_test)
    astia_add_test_label(pkg_core_test "pkg;host;deterministic")

    add_executable(pkg_sha256_test tests/sha256_test.c ${PKG_CORE_SOURCES})
    target_include_directories(pkg_sha256_test PRIVATE src)
    target_link_libraries(pkg_sha256_test PRIVATE SQLite::SQLite3)
    astia_apply_host_sanitizers(pkg_sha256_test)
    add_test(NAME pkg_sha256_test COMMAND pkg_sha256_test)
    astia_add_test_label(pkg_sha256_test "pkg;host;deterministic")

    add_executable(pkg_inflate_test tests/inflate_test.c ${PKG_CORE_SOURCES})
    target_include_directories(pkg_inflate_test PRIVATE src)
    target_link_libraries(pkg_inflate_test PRIVATE SQLite::SQLite3)
    astia_apply_host_sanitizers(pkg_inflate_test)
    add_test(NAME pkg_inflate_test COMMAND pkg_inflate_test)
    astia_add_test_label(pkg_inflate_test "pkg;host;deterministic")

    add_executable(pkg_tar_test tests/tar_test.c ${PKG_CORE_SOURCES})
    target_include_directories(pkg_tar_test PRIVATE src)
    target_link_libraries(pkg_tar_test PRIVATE SQLite::SQLite3)
    astia_apply_host_sanitizers(pkg_tar_test)
    add_test(NAME pkg_tar_test COMMAND pkg_tar_test)
    astia_add_test_label(pkg_tar_test "pkg;host;deterministic")

    add_executable(pkg_hooks_test tests/hooks_test.c ${PKG_CORE_SOURCES} src/hooks.c)
    target_include_directories(pkg_hooks_test PRIVATE src)
    target_link_libraries(pkg_hooks_test PRIVATE SQLite::SQLite3)
    astia_apply_host_sanitizers(pkg_hooks_test)
    add_test(NAME pkg_hooks_test COMMAND pkg_hooks_test)
    astia_add_test_label(pkg_hooks_test "pkg;host;deterministic")

    add_executable(pkg_data_test tests/data_test.c ${PKG_CORE_SOURCES})
    target_include_directories(pkg_data_test PRIVATE src)
    target_link_libraries(pkg_data_test PRIVATE SQLite::SQLite3)
    astia_apply_host_sanitizers(pkg_data_test)
    add_test(NAME pkg_data_test COMMAND pkg_data_test)
    astia_add_test_label(pkg_data_test "pkg;host;deterministic")

    add_executable(pkg_backup_test tests/backup_test.c src/backup.c)
    target_include_directories(pkg_backup_test PRIVATE src)
    astia_apply_host_sanitizers(pkg_backup_test)
    add_test(NAME pkg_backup_test COMMAND pkg_backup_test)
    astia_add_test_label(pkg_backup_test "pkg;host;deterministic")
    astia_add_test_label(pkg_backup_test "sanitizer-host")
    # The CI target lists are fixed; build the backup test with the core test so
    # ctest never sees a registered-but-missing executable.
    add_dependencies(pkg_core_test pkg_backup_test)

    add_executable(pkg_cli_parser src/cli.c src/cli_helper_main.c ${PKG_CORE_SOURCES})
    target_include_directories(pkg_cli_parser PRIVATE src)
    target_link_libraries(pkg_cli_parser PRIVATE SQLite::SQLite3)
    astia_apply_host_sanitizers(pkg_cli_parser)

    # The native implementation, built for the host so the suites can exercise
    # it before it ships inside the image.  Requires a host libcurl; without
    # one the core tests still run and the binary is simply skipped.
    if(CURL_FOUND)
        add_executable(pkg_host ${PKG_BINARY_SOURCES} ${PKG_CORE_SOURCES})
        target_include_directories(pkg_host PRIVATE src)
        target_link_libraries(pkg_host PRIVATE CURL::libcurl SQLite::SQLite3)
        astia_apply_host_sanitizers(pkg_host)
    else()
        message(STATUS "pkg: host libcurl not found; pkg_host and its e2e test are skipped")
    endif()

    if(CURL_FOUND)
        add_test(NAME pkg_native_e2e
                COMMAND ${CMAKE_COMMAND} -E env
                        PKG_BINARY=$<TARGET_FILE:pkg_host>
                        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e_native.py)
        set_tests_properties(pkg_native_e2e PROPERTIES
                LABELS "pkg;host;deterministic"
                TIMEOUT 120)
        astia_add_test_label(pkg_native_e2e "sanitizer-host")
    endif()

    add_test(NAME pkg_host_tests
            COMMAND ${CMAKE_COMMAND} -E env
                    PKG_GETOPT_HELPER=$<TARGET_FILE:pkg_cli_parser>
                    ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_pkg.py
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)
    set_tests_properties(pkg_host_tests PROPERTIES
            LABELS "pkg;host;deterministic"
            TIMEOUT 60)
    astia_add_test_label(pkg_host_tests "sanitizer-host")
endif()
