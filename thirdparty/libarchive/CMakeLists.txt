set(vendor_sources
  libarchive/archive_acl.c
  libarchive/archive_check_magic.c
  libarchive/archive_entry.c
  libarchive/archive_entry_copy_stat.c
  libarchive/archive_entry_link_resolver.c
  libarchive/archive_entry_sparse.c
  libarchive/archive_entry_stat.c
  libarchive/archive_entry_strmode.c
  libarchive/archive_entry_xattr.c
  libarchive/archive_options.c
  libarchive/archive_pack_dev.c
  libarchive/archive_pathmatch.c
  libarchive/archive_random.c
  libarchive/archive_read.c
  libarchive/archive_read_support_filter_none.c
  libarchive/archive_read_support_format_tar.c
  libarchive/archive_string.c
  libarchive/archive_string_sprintf.c
  libarchive/archive_time.c
  libarchive/archive_util.c
  libarchive/archive_virtual.c)

add_library(zom_vendor_archive STATIC ${vendor_sources})
set_target_properties(
  zom_vendor_archive
  PROPERTIES C_STANDARD 11
             C_STANDARD_REQUIRED ON
             C_EXTENSIONS OFF
             C_VISIBILITY_PRESET hidden)
target_compile_definitions(
  zom_vendor_archive
  PRIVATE PLATFORM_CONFIG_H="libarchive-config.h")
target_include_directories(
  zom_vendor_archive
  SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/libarchive
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
