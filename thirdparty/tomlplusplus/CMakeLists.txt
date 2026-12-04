add_library(zom_vendor_tomlplusplus INTERFACE)
target_compile_definitions(zom_vendor_tomlplusplus INTERFACE TOML_EXCEPTIONS=0)
target_include_directories(
  zom_vendor_tomlplusplus
  SYSTEM INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
