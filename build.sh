#!/bin/sh
# Cross-build the native Astia package manager against the Astia sysroot.
#
# The binary links libc and libcurl dynamically: the image ships libc.so,
# libcurl.so and the three mbedTLS DSOs in /lib, and Astia's loader resolves a
# DT_NEEDED name as /lib/<name>.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sysroot=${ASTIA_SYSROOT:-/tmp/astia-zsh-build/sysroot}
crt0=${ASTIA_CRT0:-/tmp/astia-zsh-build/astia/image/crt0.o}
clang=${CLANG:-clang}
arch=${ASTIA_ARCH:-x86_64}
case "$arch" in
    x86_64)
        target=${ASTIA_TARGET:-x86_64-unknown-elf}
        arch_flags=-mno-red-zone
        builtins_glob=libclang_rt.builtins-x86_64.a
        link_flags=
        ;;
    aarch64)
        target=${ASTIA_TARGET:-aarch64-unknown-elf}
        arch_flags="-mno-outline-atomics -mstrict-align"
        builtins_glob=libclang_rt.builtins-aarch64.a
        link_flags=-fuse-ld=lld
        ;;
    *) echo "pkg: unknown ASTIA_ARCH '$arch'" >&2; exit 1 ;;
esac
out=${PKG_BUILD:-$root/build}
jobs=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)}

if [ ! -f "$sysroot/lib/libastia_libc.a" ]; then
    echo "pkg: Astia sysroot missing: $sysroot/lib/libastia_libc.a" >&2
    exit 1
fi
if [ ! -f "$sysroot/lib/libcurl.so" ]; then
    echo "pkg: libcurl.so missing from the sysroot: $sysroot/lib" >&2
    exit 1
fi
if [ ! -f "$sysroot/lib/libsqlite3.a" ]; then
    echo "pkg: libsqlite3.a missing from the sysroot: $sysroot/lib" >&2
    exit 1
fi
if [ ! -f "$sysroot/lib/libastiautils.so.1" ]; then
    echo "pkg: libastiautils.so.1 missing from the sysroot: $sysroot/lib" >&2
    exit 1
fi
if [ ! -f "$crt0" ]; then
    echo "pkg: Astia crt0 missing: $crt0" >&2
    exit 1
fi

resource_dir=$("$clang" --target="$target" -print-resource-dir)
builtins=$(find "$resource_dir" -name "$builtins_glob" -print -quit 2>/dev/null || true)
if [ -z "$builtins" ] && [ "$arch" = aarch64 ]; then
    builtins=$(aarch64-linux-gnu-gcc -print-libgcc-file-name)
fi
if [ -z "$builtins" ]; then
    echo "pkg: compiler builtins not found" >&2
    exit 1
fi

mkdir -p "$out/obj" "$out/bin"

objects=
for source in "$root"/src/*.c; do
    name=$(basename "$source" .c)

    # The helper has its own main(); the image ships only pkg.
    if [ "$name" = "cli_helper_main" ]; then
        continue
    fi

    "$clang" --target="$target" -ffreestanding -fno-builtin -fPIE \
        -DPKG_DEFAULT_ROOT='"/"' -DPKG_ASTIAUTILS=1 \
        -fno-stack-protector -fno-asynchronous-unwind-tables $arch_flags \
        -ftls-model=initial-exec -nostdinc -isystem "$resource_dir/include" \
        -isystem "$sysroot/lib/include" -isystem "$sysroot/include" -I"$root/src" \
        -Wall -Wextra -Werror -c "$source" -o "$out/obj/$name.o"

    objects="$objects $out/obj/$name.o"
done

# shellcheck disable=SC2086
"$clang" $link_flags --target="$target" -nostdlib -Wl,-Bdynamic -Wl,-pie -Wl,-e,_start \
    -Wl,--dynamic-linker=/lib/ld.astia.so -Wl,-rpath-link,"$sysroot/lib" \
    -o "$out/bin/pkg" "$crt0" $objects "$sysroot/lib/libsqlite3.a" \
    "$sysroot/lib/libastiautils.so.1" "$sysroot/lib/libc.so" \
    -L"$sysroot/lib" -lcurl "$sysroot/lib/libmbedtls.so" \
    "$sysroot/lib/libmbedx509.so" "$sysroot/lib/libmbedcrypto.so" "$builtins"

echo "pkg: built $out/bin/pkg"
