cmake_minimum_required(VERSION 3.25.0)

# Let CMake omit repeated libraries when the linker can rescan archives.
if(POLICY CMP0156)
  cmake_policy(SET CMP0156 NEW)
endif()
if(POLICY CMP0179)
  cmake_policy(SET CMP0179 NEW)
endif()

project("ZOM" C CXX)

# Assembly is used by the freestanding runtime entry and task trampoline on
# Linux. Enable it at the top level for the runtime and native test targets.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|aarch64|arm64)$")
  enable_language(ASM)
endif()

include(GNUInstallDirs)

find_package(Python3 COMPONENTS Interpreter REQUIRED)

set(VERSION 0.0.1-dev)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_INCLUDE_DIRECTORIES_PROJECT_BEFORE ON)

set(ZOM_ROOT ${CMAKE_CURRENT_SOURCE_DIR})
set(ZOM_CMAKE_DIR ${ZOM_ROOT}/cmake)
set(INCLUDE_DIRS ${ZOM_ROOT} ${ZOM_ROOT}/libraries)

include(${ZOM_CMAKE_DIR}/utils/options.cmake)

# Directory-scoped compiler flags apply only to the ZOM targets below.
add_subdirectory(thirdparty)

include(${ZOM_CMAKE_DIR}/utils/common.cmake)
include(${ZOM_CMAKE_DIR}/utils/checks.cmake)
include(${ZOM_CMAKE_DIR}/utils/functions.cmake)
include(${ZOM_CMAKE_DIR}/utils/unittests.cmake)

if(ZOM_ENABLE_COVERAGE)
  include(${ZOM_CMAKE_DIR}/utils/coverage.cmake)
endif()

if(ZOM_ENABLE_LLVM_BACKEND)
  include(${ZOM_CMAKE_DIR}/utils/llvm.cmake)
endif()

add_subdirectory(libraries)
include(${ZOM_CMAKE_DIR}/utils/core-library.cmake)
add_subdirectory(compiler)
add_subdirectory(runtime)
add_subdirectory(tools)
add_subdirectory(tests)
add_subdirectory(examples)

if(ZOM_ENABLE_COVERAGE)
  get_property(ALL_TESTS_GLOBAL GLOBAL PROPERTY ALL_TESTS_GLOBAL)
  create_coverage_target(
    NAME coverage
    TARGETS ${ALL_TESTS_GLOBAL}
    EXTRA_OBJECTS zomc
    EXCLUDES "(^|/)build-[^/]+/" "(^|/)tests/" "(^|/)thirdparty/"
             "(^|/)libraries/zc/unittests/" "(^|/)libraries/zc/ztest/")
endif()
