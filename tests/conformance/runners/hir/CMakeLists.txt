# Copyright (c) 2025 Zode.Z. All rights reserved
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
# License for the specific language governing permissions and limitations under
# the License.

set(HIR_EXPECTATION_ROOT
  ${CMAKE_SOURCE_DIR}/tests/conformance/expectations/hir
)

set(HIR_TEST_ENV "CMAKE_BINARY_DIR=${CMAKE_BINARY_DIR}")
if(ZOM_ENABLE_COVERAGE)
  string(APPEND HIR_TEST_ENV ";ZOM_ENABLE_COVERAGE=ON")
endif()

set(HIR_TEST_TIMEOUT 900)
set(HIR_CASE_TIMEOUT 90)
set(HIR_TEST_WORKERS 8)
if(ZOM_ENABLE_ADDRESS_SANITIZER OR ZOM_ENABLE_UNDEFINED_SANITIZER)
  set(HIR_TEST_TIMEOUT 1500)
  set(HIR_CASE_TIMEOUT 180)
  if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    # Match the four slots available in the Ubuntu sanitizer workflow.
    set(HIR_TEST_WORKERS 4)
  endif()
  include(ProcessorCount)
  ProcessorCount(HIR_AVAILABLE_PROCESSORS)
  if(HIR_AVAILABLE_PROCESSORS GREATER 0 AND HIR_AVAILABLE_PROCESSORS LESS HIR_TEST_WORKERS)
    set(HIR_TEST_WORKERS ${HIR_AVAILABLE_PROCESSORS})
  endif()
  message(STATUS "HIR sanitizer conformance uses ${HIR_TEST_WORKERS} lit workers")
endif()

add_test(
  NAME conformance-hir
  COMMAND ${ZOM_LIT_COMMAND} -v -j ${HIR_TEST_WORKERS} --timeout=${HIR_CASE_TIMEOUT} ${HIR_EXPECTATION_ROOT}
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/tests
)

set_tests_properties(conformance-hir PROPERTIES
  LABELS "conformance;conformance-hir;hir;lit;filecheck;specification"
  TIMEOUT ${HIR_TEST_TIMEOUT}
  PROCESSORS ${HIR_TEST_WORKERS}
  ENVIRONMENT "${HIR_TEST_ENV}"
)
