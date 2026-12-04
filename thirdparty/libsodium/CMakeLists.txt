# This is the portable link closure reached by sodium_init(), SHA-256, and
# Ed25519 verification. The generic signing facade, key generation, signing,
# every other public primitive, assembly, and architecture-tuned dispatch are
# intentionally absent.
set(vendor_sources
  libsodium/crypto_aead/aegis128l/aead_aegis128l.c
  libsodium/crypto_aead/aegis128l/aegis128l_soft.c
  libsodium/crypto_aead/aegis256/aead_aegis256.c
  libsodium/crypto_aead/aegis256/aegis256_soft.c
  libsodium/crypto_core/ed25519/ref10/ed25519_ref10.c
  libsodium/crypto_core/salsa/ref/core_salsa_ref.c
  libsodium/crypto_core/softaes/softaes.c
  libsodium/crypto_generichash/blake2b/ref/blake2b-compress-ref.c
  libsodium/crypto_generichash/blake2b/ref/blake2b-ref.c
  libsodium/crypto_generichash/blake2b/ref/generichash_blake2b.c
  libsodium/crypto_hash/sha256/cp/hash_sha256_cp.c
  libsodium/crypto_hash/sha512/cp/hash_sha512_cp.c
  libsodium/crypto_onetimeauth/poly1305/donna/poly1305_donna.c
  libsodium/crypto_onetimeauth/poly1305/onetimeauth_poly1305.c
  libsodium/crypto_pwhash/argon2/argon2-core.c
  libsodium/crypto_pwhash/argon2/argon2-fill-block-neon.c
  libsodium/crypto_pwhash/argon2/argon2-fill-block-ref.c
  libsodium/crypto_pwhash/argon2/blake2b-long.c
  libsodium/crypto_scalarmult/curve25519/ref10/x25519_ref10.c
  libsodium/crypto_scalarmult/curve25519/scalarmult_curve25519.c
  libsodium/crypto_sign/ed25519/ref10/open.c
  libsodium/crypto_sign/ed25519/ref10/sign.c
  libsodium/crypto_stream/chacha20/ref/chacha20_ref.c
  libsodium/crypto_stream/chacha20/stream_chacha20.c
  libsodium/crypto_stream/salsa20/ref/salsa20_ref.c
  libsodium/crypto_stream/salsa20/stream_salsa20.c
  libsodium/crypto_verify/verify.c
  libsodium/randombytes/randombytes.c
  libsodium/randombytes/sysrandom/randombytes_sysrandom.c
  libsodium/sodium/core.c
  libsodium/sodium/runtime.c
  libsodium/sodium/utils.c)

add_library(zom_vendor_sodium STATIC ${vendor_sources})
set_target_properties(
  zom_vendor_sodium
  PROPERTIES C_STANDARD 11
             C_STANDARD_REQUIRED ON
             C_EXTENSIONS OFF
             C_VISIBILITY_PRESET hidden)
target_compile_definitions(
  zom_vendor_sodium
  PRIVATE CONFIGURED=1 MINIMAL=1 SODIUM_LIBRARY_MINIMAL=1 SODIUM_STATIC=1)
target_include_directories(
  zom_vendor_sodium
  SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/libsodium/include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/libsodium/include/sodium)

if(UNIX)
  target_compile_definitions(
    zom_vendor_sodium
    PRIVATE HAVE_POSIX_MEMALIGN=1 HAVE_PTHREAD=1 HAVE_SYSCONF=1)
  target_compile_options(zom_vendor_sodium PRIVATE -pthread)
  target_link_options(zom_vendor_sodium INTERFACE -pthread)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_compile_definitions(
    zom_vendor_sodium PRIVATE _GNU_SOURCE=1 _POSIX_C_SOURCE=200809L)
endif()

if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  # Match the upstream configured portable build: 64-bit field arithmetic is
  # selected when the compiler provides __int128, and upstream Argon2 sources
  # intentionally carry MSVC-only warning pragmas.
  target_compile_definitions(zom_vendor_sodium PRIVATE HAVE_TI_MODE=1)
  target_compile_options(
    zom_vendor_sodium
    PRIVATE -Wno-unknown-pragmas -Wno-unused-function)
endif()
