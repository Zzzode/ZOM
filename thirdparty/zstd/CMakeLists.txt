set(vendor_sources
  lib/common/debug.c
  lib/common/entropy_common.c
  lib/common/error_private.c
  lib/common/fse_decompress.c
  lib/common/pool.c
  lib/common/threading.c
  lib/common/xxhash.c
  lib/common/zstd_common.c
  lib/decompress/huf_decompress.c
  lib/decompress/zstd_ddict.c
  lib/decompress/zstd_decompress.c
  lib/decompress/zstd_decompress_block.c)

add_library(zom_vendor_zstd STATIC ${vendor_sources})
set_target_properties(
  zom_vendor_zstd
  PROPERTIES C_STANDARD 11
             C_STANDARD_REQUIRED ON
             C_EXTENSIONS OFF)
target_compile_definitions(
  zom_vendor_zstd
  PRIVATE ZSTD_DISABLE_ASM=1 ZSTD_LEGACY_SUPPORT=0 ZSTD_MULTITHREAD=0)
target_include_directories(
  zom_vendor_zstd
  SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/lib
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/lib/common
          ${CMAKE_CURRENT_SOURCE_DIR}/lib/decompress)
