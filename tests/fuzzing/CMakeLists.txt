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

if(ZOM_ENABLE_FUZZING)
  function(add_zom_fuzzer target source library)
    add_executable(${target} ${source})
    target_include_directories(${target} PRIVATE ${INCLUDE_DIRS})
    target_link_libraries(${target} PRIVATE ${library})
    target_link_options(${target} PRIVATE -fsanitize=fuzzer)
  endfunction()

  add_zom_fuzzer(zom-lexer-fuzzer lexer-fuzzer.cc lexer)
  add_zom_fuzzer(zom-parser-fuzzer parser-fuzzer.cc parser)
  add_zom_fuzzer(zom-formatter-fuzzer formatter-fuzzer.cc format)
  add_zom_fuzzer(zom-manifest-fuzzer manifest-fuzzer.cc driver_package)
endif()
