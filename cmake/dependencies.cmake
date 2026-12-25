# Pinned by commit and SHA-256 (docs/adr/0001-dependencies.md). Each project's own CMake is skipped
# (SOURCE_SUBDIR points nowhere) and we declare the targets, so their options and warnings stay out of ours.
include(FetchContent)

function(aether_fetch name repo commit sha256)
  FetchContent_Declare(${name}
    URL https://github.com/${repo}/archive/${commit}.tar.gz
    URL_HASH SHA256=${sha256}
    DOWNLOAD_DIR ${PROJECT_SOURCE_DIR}/.cache/downloads
    DOWNLOAD_NAME ${name}-${commit}.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP OFF
    SOURCE_SUBDIR aether-does-not-add-this
    ${ARGN})
  FetchContent_MakeAvailable(${name})
  set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

# EnTT 4.0.0, MIT
aether_fetch(entt skypjack/entt 85c6bba014049b5de8fad49d25424df2f1f6a8c1
  1160aaa50e9f28dc0e250079d6bc507e1566a9ee6db5f4f968a29d357ef17a00)
add_library(aether_entt INTERFACE)
target_include_directories(aether_entt SYSTEM INTERFACE ${entt_SOURCE_DIR}/single_include)

# yyjson 0.13.0, MIT
aether_fetch(yyjson ibireme/yyjson 6447536015f3d600f3d65323b10976103b337ca7
  13d53411c9d818836a2dc0b3f4be40c34ee4e0fcd21ff903e0aebbfd52e9e08d)
add_library(aether_yyjson STATIC ${yyjson_SOURCE_DIR}/src/yyjson.c)
target_include_directories(aether_yyjson SYSTEM PUBLIC ${yyjson_SOURCE_DIR}/src)

# doctest 2.5.3, MIT (tests only)
aether_fetch(doctest doctest/doctest 2d0a9359a60c51affe2a9bebb1be1dca47868151
  e64542c4ea68e9f381ccf6eae924cfdd652567c87c142d76fe92644fb4608149)
add_library(aether_doctest INTERFACE)
target_include_directories(aether_doctest SYSTEM INTERFACE ${doctest_SOURCE_DIR})
if(WIN32)  # what doctest does by itself with the library and the compiler of macOS; else two checks in one line share a name
  target_compile_definitions(aether_doctest INTERFACE DOCTEST_CONFIG_USE_STD_HEADERS DOCTEST_COUNTER=__COUNTER__)
endif()

# libsodium 1.0.23, ISC: the primitives under Noise, which encrypts network play (engine/net). Of the release archive only
# what those primitives and sodium_init refer to is built, listed here.
FetchContent_Declare(sodium
  URL https://github.com/jedisct1/libsodium/releases/download/1.0.23-RELEASE/libsodium-1.0.23.tar.gz
  URL_HASH SHA256=7a43b97568d3a6b6dbfe1ccef8f13a7a0a04d8ec06499c0353014d5bfe47adf4
  DOWNLOAD_DIR ${PROJECT_SOURCE_DIR}/.cache/downloads
  DOWNLOAD_NAME libsodium-1.0.23.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP OFF
  SOURCE_SUBDIR aether-does-not-add-this)
FetchContent_MakeAvailable(sodium)
set(VERSION 1.0.23)
set(SODIUM_LIBRARY_VERSION_MAJOR 26)
set(SODIUM_LIBRARY_VERSION_MINOR 5)
set(SODIUM_LIBRARY_MINIMAL_DEF "")
configure_file(${sodium_SOURCE_DIR}/src/libsodium/include/sodium/version.h.in ${CMAKE_BINARY_DIR}/sodium/sodium/version.h @ONLY)
configure_file(${sodium_SOURCE_DIR}/src/libsodium/include/sodium/export.h ${CMAKE_BINARY_DIR}/sodium/sodium/export.h COPYONLY)
unset(VERSION)
set(sodium_files
  # of the whole library
  sodium/core.c sodium/runtime.c sodium/utils.c sodium/codecs.c randombytes/randombytes.c randombytes/sysrandom/randombytes_sysrandom.c
  # X25519, ChaCha20-Poly1305, SHA-256 and HMAC
  crypto_scalarmult/curve25519/scalarmult_curve25519.c crypto_scalarmult/curve25519/ref10/x25519_ref10.c crypto_core/ed25519/ref10/ed25519_ref10.c
  crypto_aead/chacha20poly1305/aead_chacha20poly1305.c crypto_stream/chacha20/stream_chacha20.c crypto_stream/chacha20/ref/chacha20_ref.c
  crypto_onetimeauth/poly1305/onetimeauth_poly1305.c crypto_onetimeauth/poly1305/donna/poly1305_donna.c crypto_verify/verify.c
  crypto_hash/sha256/hash_sha256.c crypto_hash/sha256/cp/hash_sha256_cp.c crypto_auth/hmacsha256/auth_hmacsha256.c
  # not used, but sodium_init chooses an implementation of each
  crypto_aead/aegis128l/aead_aegis128l.c crypto_aead/aegis128l/aegis128l_soft.c crypto_aead/aegis256/aead_aegis256.c
  crypto_aead/aegis256/aegis256_soft.c crypto_core/softaes/softaes.c crypto_generichash/blake2b/ref/blake2b-compress-ref.c
  crypto_generichash/blake2b/ref/blake2b-ref.c crypto_generichash/blake2b/ref/generichash_blake2b.c crypto_ipcrypt/crypto_ipcrypt.c
  crypto_ipcrypt/ipcrypt_soft.c crypto_pwhash/argon2/argon2-core.c crypto_pwhash/argon2/argon2.c crypto_pwhash/argon2/argon2-encoding.c
  crypto_pwhash/argon2/argon2-fill-block-ref.c crypto_pwhash/argon2/argon2-fill-block-neon.c crypto_pwhash/argon2/blake2b-long.c
  crypto_core/salsa/ref/core_salsa_ref.c crypto_stream/salsa20/stream_salsa20.c
  crypto_stream/salsa20/ref/salsa20_ref.c)
list(TRANSFORM sodium_files PREPEND ${sodium_SOURCE_DIR}/src/libsodium/)
add_library(aether_sodium STATIC ${sodium_files})
target_include_directories(aether_sodium SYSTEM PUBLIC ${sodium_SOURCE_DIR}/src/libsodium/include ${CMAKE_BINARY_DIR}/sodium
  PRIVATE ${CMAKE_BINARY_DIR}/sodium/sodium ${sodium_SOURCE_DIR}/src/libsodium/include/sodium ${sodium_SOURCE_DIR}/src/libsodium/include/sodium/private)
target_compile_definitions(aether_sodium PUBLIC SODIUM_STATIC PRIVATE CONFIGURED=1 NATIVE_LITTLE_ENDIAN=1)
if(NOT MSVC)
  target_compile_definitions(aether_sodium PRIVATE HAVE_TI_MODE=1)
endif()
target_compile_options(aether_sodium PRIVATE -w)
