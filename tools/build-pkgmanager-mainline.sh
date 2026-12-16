#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Tomasz Staniak <https://tomaszstaniak.com>
#
# Cross-build the apkg command and PkgManager for mainline AROS (ABIv1):
# x86_64 with the mainline GCC toolchain, or the Raspberry Pi (aarch64)
# with its clang wrapper. Build only: no system is started or changed.
#
#   AROS_V1_TC    directory of the x86_64-aros-gcc toolchain
#   AROS_V1_SDK   the Developer drawer of a mainline nightly (or the SDK of
#                 a nightly snapshot); programs built against an SDK from
#                 2026-11-24 or later need a nightly from that day or later
#                 (struct Process changed then)
#   AROS_CC, AROS_AR  another compiler and archiver instead, for instance
#                 the Pi's aarch64-aros-clang and aarch64-aros-ar
#   AROS_OBJCOPY  the objcopy that strips debug information (default: beside
#                 the archiver)
#   AROS_ABI      v1 (default), or v11 for a compile and link check
#   OUT           output directory (default build-aros/x86_64-aros-v1)
#
# The SDK is passed as the sysroot: the compiler's built-in sysroot may be
# an older system's, and the startup code linked in must match the headers.
# Implicit function declarations are errors.
set -eu
: "${AROS_V1_SDK:?set AROS_V1_SDK to a mainline Developer SDK}"
repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cc=${AROS_CC:-${AROS_V1_TC:?set AROS_V1_TC to the directory holding x86_64-aros-gcc}/x86_64-aros-gcc}
ar=${AROS_AR:-$AROS_V1_TC/x86_64-aros-ar}
sdk=$AROS_V1_SDK
out=${OUT:-$repo/build-aros/x86_64-aros-v1}
for need in "$cc" "$ar" "$sdk/lib/startup.o" "$sdk/lib/libz.static.a"; do
    [ -e "$need" ] || { echo "missing $need" >&2; exit 2; }
done
mkdir -p "$out"
cd "$repo"
sources=$(make -s print-apkg-sources)
warn="-Wall -Wextra -Werror=implicit-function-declaration -Werror=int-conversion -Werror=incompatible-pointer-types -Werror=return-type"
set -- -O2 -std=gnu11 --sysroot="$sdk" -DPKG_ABI=\"${AROS_ABI:-v1}\" -DPKG_RUNTIME=\"native\" -DPKG_BUILD_ID=\"$(git rev-parse --short HEAD)\" -Iinclude -Isrc/apkg

# Mbed TLS of the engine (third_party/mbedtls) for the command; compiled for
# size, once. MBEDTLS_TEST_SW_INET_PTON: posixc has no inet_pton.
sh tools/ca-bundle-c.sh third_party/cacert/cacert.pem > "$out/pkg_cabundle.c"
mkdir -p "$out/tls"
for source in third_party/mbedtls/library/*.c; do
    object=$out/tls/$(basename "$source" .c).o
    [ "$object" -nt "$source" ] && [ "$object" -nt third_party/mbedtls/pkg_mbedtls_config.h ] && continue
    "$cc" "$@" -Os -w -DMBEDTLS_CONFIG_FILE='"pkg_mbedtls_config.h"' -DMBEDTLS_TEST_SW_INET_PTON \
        -Ithird_party/mbedtls -Ithird_party/mbedtls/include -Ithird_party/mbedtls/library -c "$source" -o "$object"
done
rm -f "$out/libpkgtls.a"; "$ar" rcs "$out/libpkgtls.a" "$out"/tls/*.o

# Randomness: mainline AROS answers getentropy() from entropy.resource.
# ABIv11 has no getentropy(), so its build takes the jitterentropy collector
# of the inherited client (-O0 is upstream's requirement) for both the
# engine's random bytes and Mbed TLS, never a weaker fallback.
entropy=components/arospkg/src/tls/entropy_getentropy.c
jent=
if [ "${AROS_ABI:-v1}" = v11 ]; then
    je=components/arospkg/third_party/jitterentropy
    mkdir -p "$out/jent"
    for source in "$je"/src/*.c; do
        "$cc" -O0 -std=gnu99 -fwrapv -w --sysroot="$sdk" -Icomponents/arospkg/src/tls/jent-aros -I"$je" -I"$je/src" \
            -c "$source" -o "$out/jent/$(basename "$source" .c).o"
    done
    rm -f "$out/libjent.a"; "$ar" rcs "$out/libjent.a" "$out"/jent/*.o
    entropy=components/arospkg/src/tls/entropy_jent.c
    jent="-DPKG_ENTROPY_JENT -Icomponents/arospkg/src/tls/jent-aros -I$je $entropy $out/libjent.a"
fi

# shellcheck disable=SC2086
"$cc" "$@" $warn -DMBEDTLS_CONFIG_FILE='"pkg_mbedtls_config.h"' -isystem third_party/mbedtls -isystem third_party/mbedtls/include \
    -DAPKG_UNPACK src/apkg/main.c $sources $(make -s print-apkg-unpack-sources) \
    src/pkg_tls_aros.c "$out/pkg_cabundle.c" $jent "$out/libpkgtls.a" "$sdk/lib/libz.static.a" -L"$sdk/lib" -lpthread -o "$out/apkg" \
    2> "$out/apkg.log" || { cat "$out/apkg.log" >&2; exit 1; }
cat "$out/apkg.log" >&2

# The inherited client's Mbed TLS (components/arospkg/third_party/mbedtls)
# for PkgManager's own downloads, with its configuration and entropy.
mb=components/arospkg/third_party/mbedtls
config=components/arospkg/src/tls/mbedtls_config.h
mkdir -p "$out/mbedtls"
for source in "$mb"/library/*.c; do
    object=$out/mbedtls/$(basename "$source" .c).o
    [ "$object" -nt "$source" ] && [ "$object" -nt "$config" ] && continue
    "$cc" "$@" -Os -w -DMBEDTLS_CONFIG_FILE='<mbedtls_config.h>' -DMBEDTLS_TEST_SW_INET_PTON \
        -Icomponents/arospkg/src/tls -I"$mb/include" -I"$mb/library" -c "$source" -o "$object"
done
rm -f "$out/libmbedtls.a"; "$ar" rcs "$out/libmbedtls.a" "$out"/mbedtls/*.o
# Both TLS glues define mbedtls_hardware_poll and mbedtls_ms_time, and
# SocketBase is in the client's net.c and in src/pkg_fs_posix.c: the link
# accepts those duplicates, as tools/build-apkg-aros.sh does.
# shellcheck disable=SC2086
"$cc" "$@" $warn -Wl,--allow-multiple-definition -DAPKG_FUSION -DMBEDTLS_CONFIG_FILE='<mbedtls_config.h>' \
    -Icomponents/arospkg/src/tls -I"$mb/include" -DLINKTEXT_EMBEDDED -Icomponents/arospkg/third_party/zunekit \
    components/arospkg/src/libpkg/*.c components/arospkg/src/pkgmanager/*.c components/arospkg/third_party/zunekit/*.c src/apkg/unpack.c \
    components/arospkg/src/tls/mbedtls.c components/arospkg/src/tls/platform_aros.c \
    $sources src/pkg_tls_aros.c "$out/pkg_cabundle.c" ${jent:-$entropy} "$out/libmbedtls.a" "$sdk/lib/libz.static.a" -L"$sdk/lib" -lpthread -o "$out/PkgManager" \
    2> "$out/PkgManager.log" || { cat "$out/PkgManager.log" >&2; exit 1; }
cat "$out/PkgManager.log" >&2
# Without debug information: it names the build machine's directories (the
# toolchain's own libgcc has them too), which do not belong in a system.
objcopy=${AROS_OBJCOPY:-${ar%ar}objcopy}
"$objcopy" --strip-debug "$out/apkg"
"$objcopy" --strip-debug "$out/PkgManager"
ls -l "$out/apkg" "$out/PkgManager"
