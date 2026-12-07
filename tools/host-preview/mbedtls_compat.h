// Sporegram host preview — mbedtls 2.x names on an mbedtls 3.x host.
//
// devkitPro's portlibs ship mbedtls 2.x, where the hash entry points carry a
// `_ret` suffix; 3.x dropped the suffix and kept the signatures. Force-included
// (-include) so the sources compile unchanged against Alpine's mbedtls.
#pragma once

#if __has_include(<mbedtls/build_info.h>)
#include <mbedtls/build_info.h>
#endif

#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 3
#define mbedtls_md5_starts_ret mbedtls_md5_starts
#define mbedtls_md5_update_ret mbedtls_md5_update
#define mbedtls_md5_finish_ret mbedtls_md5_finish
#define mbedtls_md5_ret mbedtls_md5
#define mbedtls_sha1_starts_ret mbedtls_sha1_starts
#define mbedtls_sha1_update_ret mbedtls_sha1_update
#define mbedtls_sha1_finish_ret mbedtls_sha1_finish
#define mbedtls_sha1_ret mbedtls_sha1
#define mbedtls_sha256_starts_ret mbedtls_sha256_starts
#define mbedtls_sha256_update_ret mbedtls_sha256_update
#define mbedtls_sha256_finish_ret mbedtls_sha256_finish
#define mbedtls_sha256_ret mbedtls_sha256
#endif
