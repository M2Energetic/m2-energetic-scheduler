#!/usr/bin/env bash
#
# Builds the third-party libraries the native scheduler links into a fully
# static, musl-based executable: OpenSSL (TLS + SHA-256 based MySQL auth
# plugins), MariaDB Connector/C (MySQL client) and zlib (deflate/inflate for
# PHP session decompression and MySQL packet compression).
#
# Everything is pinned by version and SHA-256. Output goes to
# $(M2ENERGETIC_STATIC_DEPS_DIR), default: .cache/static-deps/<target>.
#
# Usage: scripts/build_static_deps.sh [--force]
#
# Requires: zig (cross compiler, `zig cc`), cmake, make, curl, tar, perl.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MODULE_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
FORCE=0
if [ "${1:-}" = "--force" ]; then
    FORCE=1
fi

TARGET="${M2ENERGETIC_STATIC_TARGET:-x86_64-linux-musl}"
DEPS_DIR="${M2ENERGETIC_STATIC_DEPS_DIR:-${MODULE_DIR}/.cache/static-deps/${TARGET}}"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}"

case "${TARGET}" in
    x86_64-linux-musl)
        OPENSSL_TARGET="linux-x86_64"
        CMAKE_PROCESSOR="x86_64"
        ;;
    aarch64-linux-musl)
        OPENSSL_TARGET="linux-aarch64"
        CMAKE_PROCESSOR="aarch64"
        ;;
    *)
        printf '[static-deps] unsupported static target: %s\n' "${TARGET}" >&2
        exit 1
        ;;
esac

OPENSSL_VERSION="3.5.10"
OPENSSL_SHA256="809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03"
OPENSSL_URL="https://github.com/openssl/openssl/releases/download/openssl-${OPENSSL_VERSION}/openssl-${OPENSSL_VERSION}.tar.gz"

MARIADB_VERSION="3.1.20"
MARIADB_SHA256="b73c2cb37968c6a60f00df815ce0ee892ed2484aa07c835c11414fc29ab2f4a5"
MARIADB_URL="https://codeload.github.com/mariadb-corporation/mariadb-connector-c/tar.gz/refs/tags/v${MARIADB_VERSION}"

ZLIB_VERSION="1.2.12"

CC_BIN="${CC_BIN:-zig cc -target ${TARGET}}"
CXX_BIN="${CXX_BIN:-zig c++ -target ${TARGET}}"
AR_BIN="${AR_BIN:-zig ar}"
RANLIB_BIN="${RANLIB_BIN:-zig ranlib}"

export CC="${CC_BIN}"
export CXX="${CXX_BIN}"
export AR="${AR_BIN}"
export RANLIB="${RANLIB_BIN}"

log() {
    printf '[static-deps] %s\n' "$*" >&2
}

fetch() {
    local url="$1"
    local destination="$2"
    local checksum="$3"
    if [ -f "${destination}" ] && [ "${FORCE}" -eq 0 ]; then
        if printf '%s  %s\n' "${checksum}" "${destination}" | sha256sum --check --status -; then
            return 0
        fi
        log "checksum mismatch for ${destination}, re-downloading"
    fi
    log "downloading ${url}"
    curl -fsSL --retry 3 -o "${destination}.tmp" "${url}"
    if ! printf '%s  %s\n' "${checksum}" "${destination}.tmp" | sha256sum --check --status -; then
        rm -f "${destination}.tmp"
        log "checksum mismatch for ${url} (expected ${checksum})"
        exit 1
    fi
    mv -f "${destination}.tmp" "${destination}"
}

mkdir -p "${DEPS_DIR}/downloads" "${DEPS_DIR}/prefix"

if [ ! -f "${DEPS_DIR}/prefix/lib/libcrypto.a" ] || [ "${FORCE}" -eq 1 ]; then
    fetch "${OPENSSL_URL}" "${DEPS_DIR}/downloads/openssl-${OPENSSL_VERSION}.tar.gz" "${OPENSSL_SHA256}"
    rm -rf "${DEPS_DIR}/openssl-${OPENSSL_VERSION}"
    tar xzf "${DEPS_DIR}/downloads/openssl-${OPENSSL_VERSION}.tar.gz" -C "${DEPS_DIR}"
    log "building OpenSSL ${OPENSSL_VERSION} (${OPENSSL_TARGET})"
    (
        cd "${DEPS_DIR}/openssl-${OPENSSL_VERSION}"
        ./Configure "${OPENSSL_TARGET}" no-shared no-tests no-asm no-module \
            --libdir=lib --prefix="${DEPS_DIR}/prefix" --openssldir=/etc/ssl >/dev/null
        make -j"${JOBS}" build_libs >/dev/null
        make install_sw >/dev/null
    )
fi

if [ ! -f "${DEPS_DIR}/prefix/lib/libmariadbclient.a" ] || [ "${FORCE}" -eq 1 ]; then
    fetch "${MARIADB_URL}" "${DEPS_DIR}/downloads/mariadb-connector-c-${MARIADB_VERSION}.tar.gz" "${MARIADB_SHA256}"
    rm -rf "${DEPS_DIR}/mariadb-connector-c-${MARIADB_VERSION}"
    tar xzf "${DEPS_DIR}/downloads/mariadb-connector-c-${MARIADB_VERSION}.tar.gz" -C "${DEPS_DIR}"
    log "building MariaDB Connector/C ${MARIADB_VERSION} (${TARGET})"
    (
        cd "${DEPS_DIR}/mariadb-connector-c-${MARIADB_VERSION}"
        # GSSAPI/Kerberos authentication is not used by Magento and the host
        # krb5 libraries are not available for a musl static link.
        sed -i 's/IF(GSSAPI_FOUND)/IF(FALSE)/' plugins/auth/CMakeLists.txt

        # CMake requires full paths for its toolchain entries, so the multi-word
        # zig commands are wrapped in small scripts.
        TOOLCHAIN_DIR="${DEPS_DIR}/toolchain"
        mkdir -p "${TOOLCHAIN_DIR}"
        printf '#!/bin/sh\nexec %s "$@"\n' "${CC_BIN}" > "${TOOLCHAIN_DIR}/cc.sh"
        printf '#!/bin/sh\nexec %s "$@"\n' "${CXX_BIN}" > "${TOOLCHAIN_DIR}/cxx.sh"
        printf '#!/bin/sh\nexec %s "$@"\n' "${AR_BIN}" > "${TOOLCHAIN_DIR}/ar.sh"
        printf '#!/bin/sh\nexec %s "$@"\n' "${RANLIB_BIN}" > "${TOOLCHAIN_DIR}/ranlib.sh"
        chmod +x "${TOOLCHAIN_DIR}"/*.sh

        CMAKE_EXTRA=()
        if [ "${CMAKE_PROCESSOR}" != "$(uname -m)" ]; then
            CMAKE_EXTRA+=(
                "-DCMAKE_SYSTEM_NAME=Linux"
                "-DCMAKE_SYSTEM_PROCESSOR=${CMAKE_PROCESSOR}"
            )
        fi

        mkdir -p build
        cd build
        cmake .. -DCMAKE_BUILD_TYPE=Release \
            "${CMAKE_EXTRA[@]}" \
            -DCMAKE_C_COMPILER="${TOOLCHAIN_DIR}/cc.sh" \
            -DCMAKE_CXX_COMPILER="${TOOLCHAIN_DIR}/cxx.sh" \
            -DCMAKE_AR="${TOOLCHAIN_DIR}/ar.sh" \
            -DCMAKE_RANLIB="${TOOLCHAIN_DIR}/ranlib.sh" \
            -DWITH_SSL=OPENSSL \
            -DWITH_CURL=OFF \
            -DWITH_UNIT_TESTS=OFF \
            -DWITH_MYSQLCOMPAT=ON \
            -DWITH_EXTERNAL_ZLIB=OFF \
            -DWITH_ICONV=OFF \
            -DCLIENT_PLUGIN_CACHING_SHA2_PASSWORD=STATIC \
            -DCLIENT_PLUGIN_SHA256_PASSWORD=STATIC \
            -DCLIENT_PLUGIN_CLIENT_ED25519=STATIC \
            -DCLIENT_PLUGIN_DIALOG=STATIC \
            -DCLIENT_PLUGIN_MYSQL_CLEAR_PASSWORD=STATIC \
            -DOPENSSL_ROOT_DIR="${DEPS_DIR}/prefix" \
            -DOPENSSL_INCLUDE_DIR="${DEPS_DIR}/prefix/include" \
            -DOPENSSL_SSL_LIBRARY="${DEPS_DIR}/prefix/lib/libssl.a" \
            -DOPENSSL_CRYPTO_LIBRARY="${DEPS_DIR}/prefix/lib/libcrypto.a" \
            -DCMAKE_C_FLAGS="-D_GNU_SOURCE -include unistd.h -include sys/types.h" \
            -DCMAKE_INSTALL_PREFIX="${DEPS_DIR}/prefix" \
            -DINSTALL_LIBDIR=lib -DINSTALL_HEADERDIR=include/mariadb >/dev/null
        make -j"${JOBS}" mariadbclient >/dev/null
        make install >/dev/null
        cp libmariadb/libmariadbclient.a "${DEPS_DIR}/prefix/lib/libmariadb.a"
    )
fi

if [ ! -f "${DEPS_DIR}/prefix/lib/libz.a" ] || [ "${FORCE}" -eq 1 ]; then
    log "building zlib ${ZLIB_VERSION} (bundled with MariaDB Connector/C sources)"
    ZLIB_DIR="${DEPS_DIR}/mariadb-connector-c-${MARIADB_VERSION}/zlib"
    mkdir -p "${DEPS_DIR}/zlib-build"
    for source in adler32 compress crc32 deflate inffast inflate inftrees trees uncompr zutil; do
        zig cc -target "${TARGET}" -O2 -c -I"${ZLIB_DIR}" "${ZLIB_DIR}/${source}.c" \
            -o "${DEPS_DIR}/zlib-build/${source}.o" >/dev/null 2>&1
    done
    zig ar rcs "${DEPS_DIR}/prefix/lib/libz.a" "${DEPS_DIR}/zlib-build"/*.o
    mkdir -p "${DEPS_DIR}/prefix/include"
    cp "${ZLIB_DIR}/zlib.h" "${ZLIB_DIR}/zconf.h" "${DEPS_DIR}/prefix/include/"
fi

log "static dependencies ready in ${DEPS_DIR}/prefix"
