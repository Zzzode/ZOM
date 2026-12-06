set(BASIC_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/incident/compiler-incident.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/thread-pool.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/io-utils.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/string-escape.cc
  ${CMAKE_CURRENT_SOURCE_DIR}/string-pool.cc)

add_library(basic STATIC ${BASIC_SRC})
target_link_libraries(basic PUBLIC zc)

add_library(compiler_sha256 STATIC crypto/sha256.cc)
target_link_libraries(compiler_sha256 PUBLIC zc)
