set(ZC_DIR ${CMAKE_CURRENT_SOURCE_DIR})

check_include_prefixes(DIRECTORIES ${ZC_DIR} PREFIXES "zc")

file(GLOB ZC_ASYNC_SRC ${ZC_DIR}/async/*.cc)
file(GLOB ZC_CORE_SRC ${ZC_DIR}/core/*.cc)
file(GLOB ZC_HTTP_SRC ${ZC_DIR}/http/*.cc)
file(GLOB ZC_PARSE_SRC ${ZC_DIR}/parse/*.cc)
file(GLOB ZC_TLS_SRC ${ZC_DIR}/tls/*.cc)
file(GLOB ZC_ZIP_SRC ${ZC_DIR}/zip/*.cc)
file(GLOB ZC_ZTEST_SRC ${ZC_DIR}/ztest/*.cc)

add_library(async STATIC ${ZC_ASYNC_SRC})
add_library(core STATIC ${ZC_CORE_SRC})
add_library(http STATIC ${ZC_HTTP_SRC})
add_library(parse STATIC ${ZC_PARSE_SRC})
add_library(tls STATIC ${ZC_TLS_SRC})
add_library(zip STATIC ${ZC_ZIP_SRC})
add_library(ztest STATIC ${ZC_ZTEST_SRC})

add_library(
  zc STATIC
  $<TARGET_OBJECTS:async>
  $<TARGET_OBJECTS:core>
  $<TARGET_OBJECTS:http>
  $<TARGET_OBJECTS:parse>
  $<TARGET_OBJECTS:tls>
  $<TARGET_OBJECTS:zip>)

target_link_libraries(ztest zc)

set_target_include_directories(${ZOM_ROOT}/libraries async core http parse tls zip ztest)

if(ZOM_ENABLE_COVERAGE)
  # Clang omits coverage mappings for code defined in system headers.
  foreach(target IN ITEMS async core http parse tls zip)
    target_compile_definitions(${target} PRIVATE ZC_HEADER_WARNINGS=1)
  endforeach()
endif()

find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
set(ZC_HAS_OPENSSL ${OpenSSL_FOUND})
if(ZC_HAS_OPENSSL)
  foreach(target IN ITEMS tls zc)
    target_compile_definitions(${target} PUBLIC ZC_HAS_OPENSSL=1)
    target_link_libraries(${target} PUBLIC OpenSSL::SSL OpenSSL::Crypto)
    if(WIN32)
      target_link_libraries(${target} PUBLIC crypt32)
    endif()
  endforeach()
endif()

find_package(ZLIB QUIET)
set(ZC_HAS_ZLIB ${ZLIB_FOUND})
if(ZC_HAS_ZLIB)
  foreach(target IN ITEMS zip http zc)
    target_compile_definitions(${target} PUBLIC ZC_HAS_ZLIB=1)
    target_link_libraries(${target} PUBLIC ZLIB::ZLIB)
  endforeach()
endif()

find_path(BROTLI_INCLUDE_DIR NAMES brotli/decode.h)
find_library(BROTLI_DEC_LIBRARY NAMES brotlidec)
find_library(BROTLI_ENC_LIBRARY NAMES brotlienc)
find_library(BROTLI_COMMON_LIBRARY NAMES brotlicommon)
set(ZC_HAS_BROTLI FALSE)
if(BROTLI_INCLUDE_DIR AND EXISTS "${BROTLI_INCLUDE_DIR}/brotli/encode.h"
   AND BROTLI_DEC_LIBRARY AND BROTLI_ENC_LIBRARY AND BROTLI_COMMON_LIBRARY)
  set(ZC_HAS_BROTLI TRUE)
  foreach(target IN ITEMS zip zc)
    target_compile_definitions(${target} PUBLIC ZC_HAS_BROTLI=1)
    target_include_directories(${target} SYSTEM PUBLIC "${BROTLI_INCLUDE_DIR}")
    target_link_libraries(${target} PUBLIC "${BROTLI_DEC_LIBRARY}" "${BROTLI_ENC_LIBRARY}"
                                          "${BROTLI_COMMON_LIBRARY}")
  endforeach()
endif()

add_subdirectory(unittests)
