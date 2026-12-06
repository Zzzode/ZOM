set(ZC_TEST_DIR ${CMAKE_CURRENT_SOURCE_DIR})

check_include_prefixes(DIRECTORIES ${ZC_TEST_DIR} PREFIXES "zc")

file(
  GLOB TEST_SUBDIRS
  RELATIVE ${ZC_TEST_DIR}
  ${ZC_TEST_DIR}/*)
list(REMOVE_ITEM TEST_SUBDIRS "tls" "zip")

set(TEST_SOURCES ${ZC_TEST_DIR}/tls/readiness-io-test.cc)
foreach(SUBDIR ${TEST_SUBDIRS})
  file(GLOB_RECURSE SUBDIR_SOURCES "${ZC_TEST_DIR}/${SUBDIR}/*-test.cc")
  list(APPEND TEST_SOURCES ${SUBDIR_SOURCES})
endforeach()

if(ZC_HAS_OPENSSL)
  list(APPEND TEST_SOURCES ${ZC_TEST_DIR}/tls/tls-test.cc ${ZC_TEST_DIR}/tls/tls-win32-test.cc)
endif()
if(ZC_HAS_BROTLI)
  list(APPEND TEST_SOURCES ${ZC_TEST_DIR}/zip/brotli-test.cc)
endif()
if(ZC_HAS_ZLIB)
  list(APPEND TEST_SOURCES ${ZC_TEST_DIR}/zip/gzip-test.cc)
endif()

foreach(TEST_SOURCE ${TEST_SOURCES})
  get_filename_component(TEST_NAME ${TEST_SOURCE} NAME_WE)
  get_filename_component(TEST_DIR ${TEST_SOURCE} DIRECTORY)
  get_filename_component(TEST_DIR_NAME ${TEST_DIR} NAME)

  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(TEST_SOURCE MATCHES "core/filesystem-disk-generic-test.cc"
       OR TEST_SOURCE MATCHES "core/filesystem-disk-old-kernel-test.cc")
      message(STATUS "Skipping Linux-specific test: ${TEST_SOURCE}")
      continue()
    endif()
  endif()

  set(IS_PLATFORM_SPECIFIC FALSE)
  if(TEST_NAME MATCHES "win32")
    set(IS_PLATFORM_SPECIFIC TRUE)
    if(NOT WIN32)
      continue()
    endif()
  elseif(TEST_NAME MATCHES "unix")
    set(IS_PLATFORM_SPECIFIC TRUE)
    if(NOT UNIX)
      continue()
    endif()
  endif()

  set(UNIQUE_TEST_NAME "${TEST_DIR_NAME}-${TEST_NAME}")

  add_executable(${UNIQUE_TEST_NAME} ${TEST_SOURCE})
  target_link_libraries(${UNIQUE_TEST_NAME} PRIVATE ztest)
  target_include_directories(${UNIQUE_TEST_NAME} PRIVATE ${ZOM_ROOT}/libraries)

  target_compile_options(${UNIQUE_TEST_NAME} PRIVATE -Wno-global-constructors)

  add_test(NAME ${UNIQUE_TEST_NAME} COMMAND ${UNIQUE_TEST_NAME})
  set_tests_properties(${UNIQUE_TEST_NAME} PROPERTIES
    TIMEOUT 120
  )
  if (ZOM_ENABLE_COVERAGE)
    target_compile_definitions(${UNIQUE_TEST_NAME} PRIVATE ZC_HEADER_WARNINGS=1)
    add_coverage_to_test(${UNIQUE_TEST_NAME})
    add_test_to_coverage(${UNIQUE_TEST_NAME})
  endif()
endforeach()
