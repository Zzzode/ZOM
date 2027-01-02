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

# ZomLang Compiler Test Suite
# This directory contains all tests for the ZomLang compiler

# Enable testing
enable_testing()

execute_process(
  COMMAND "${Python3_EXECUTABLE}" -c "import yaml"
  RESULT_VARIABLE ZOM_PYYAML_IMPORT_RESULT
  ERROR_VARIABLE ZOM_PYYAML_IMPORT_ERROR
  OUTPUT_QUIET
)
if(NOT ZOM_PYYAML_IMPORT_RESULT EQUAL 0)
  string(STRIP "${ZOM_PYYAML_IMPORT_ERROR}" ZOM_PYYAML_IMPORT_ERROR)
  message(FATAL_ERROR
    "The configured Python interpreter '${Python3_EXECUTABLE}' cannot import PyYAML: "
    "${ZOM_PYYAML_IMPORT_ERROR}\n"
    "Install PyYAML for this exact interpreter with:\n"
    "  \"${Python3_EXECUTABLE}\" -m pip install PyYAML"
  )
endif()

# Unit Tests - Low-level component tests
add_subdirectory(unittests)

set(ZOM_QUERY_RUNTIME_NEGATIVE_CASES
  identity-token-construction:QueryDatabaseIdentityToken
  request-result-copy:QueryRequestResult
  request-result-clone:clone
  memo-base-observer:memoBase
  memo-base-cast:memoAs
  capability-published-construction:CapabilityPublished
  request-decoder-bridge:QueryRuntimeTestAccess
  database-identity-constructor:QueryDatabase
  database-allocator-constructor:QueryDatabase
  database-gate-constructor:QueryDatabase
  database-callback-constructor:QueryDatabase
  database-verifier-constructor:QueryDatabase
  memo-kind-mutation:kind
  memo-database-mutation:database
  memo-revision-mutation:revision)

foreach(case_entry IN LISTS ZOM_QUERY_RUNTIME_NEGATIVE_CASES)
  string(REPLACE ":" ";" case_fields "${case_entry}")
  list(GET case_fields 0 case_name)
  list(GET case_fields 1 forbidden_symbol)
  add_test(
    NAME query-runtime-negative-compile-${case_name}
    COMMAND
      "${CMAKE_COMMAND}"
      "-S${CMAKE_CURRENT_SOURCE_DIR}/cmake/expect-compile-failure"
      "-B${CMAKE_CURRENT_BINARY_DIR}/negative-compile/query-runtime/${case_name}"
      "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
      "-DZOM_NEGATIVE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/compile-fail/query-runtime/${case_name}.cc"
      "-DZOM_FORBIDDEN_SYMBOL=${forbidden_symbol}"
      "-DZOM_SOURCE_ROOT=${CMAKE_SOURCE_DIR}"
      "-DZOM_BINARY_ROOT=${CMAKE_BINARY_DIR}")
  set_tests_properties(
    query-runtime-negative-compile-${case_name}
    PROPERTIES LABELS "unittest;query;architecture;compile-fail" TIMEOUT 180)
endforeach()

set(ZOM_OWNERSHIP_NEGATIVE_CASES
  lease-clone:VerifiedBorrowEvidenceLease
  capability-clone:BorrowEvidenceRepositoryCapability
  repository-lease-lookup:BorrowEvidenceRepository)

foreach(case_entry IN LISTS ZOM_OWNERSHIP_NEGATIVE_CASES)
  string(REPLACE ":" ";" case_fields "${case_entry}")
  list(GET case_fields 0 case_name)
  list(GET case_fields 1 forbidden_symbol)
  add_test(
    NAME ownership-negative-compile-${case_name}
    COMMAND
      "${CMAKE_COMMAND}"
      "-S${CMAKE_CURRENT_SOURCE_DIR}/cmake/expect-compile-failure"
      "-B${CMAKE_CURRENT_BINARY_DIR}/negative-compile/ownership/${case_name}"
      "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
      "-DZOM_NEGATIVE_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}/compile-fail/ownership/${case_name}.cc"
      "-DZOM_FORBIDDEN_SYMBOL=${forbidden_symbol}"
      "-DZOM_SOURCE_ROOT=${CMAKE_SOURCE_DIR}"
      "-DZOM_BINARY_ROOT=${CMAKE_BINARY_DIR}")
  set_tests_properties(
    ownership-negative-compile-${case_name}
    PROPERTIES LABELS "unittest;ownership;architecture;compile-fail" TIMEOUT 180)
endforeach()

# Conformance runner orchestration
add_subdirectory(conformance)

# Performance Tests - Benchmarks and performance regression tests
if(ZOM_ENABLE_PERFORMANCE_TESTS)
  add_subdirectory(performance)
endif()

add_test(
  NAME package-invocation-cli
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-package-invocation.py"
    --zomc
    "$<TARGET_FILE:zomc>")
set_tests_properties(package-invocation-cli
                     PROPERTIES LABELS "unittest;package;cli" TIMEOUT 120)

# RFC 0044 O6/KR6.2: `zomc fmt` / `zomc fmt --check` end-to-end contract over the
# real binary. Frontend-only; no LLVM backend required.
add_test(
  NAME format-cli
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-fmt-cli.py"
    --zomc
    "$<TARGET_FILE:zomc>")
set_tests_properties(format-cli PROPERTIES LABELS "unittest;format;cli" TIMEOUT 180)

add_test(
  NAME lsp-cli
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-lsp-cli.py"
    --zomc
    "$<TARGET_FILE:zomc>")
set_tests_properties(lsp-cli PROPERTIES LABELS "unittest;lsp;cli" TIMEOUT 120)

foreach(case_name IN ITEMS classify skip_and_stop labeled_loops compose_calls
                           unit_and_init aggregate_updates indexed_updates)
  add_test(
    NAME recursive-control-flow-${case_name}-cli
    COMMAND "$<TARGET_FILE:zomc>" compile --dump-mir
            --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml"
            --package recursive_control_flow --bin "${case_name}")
  set_tests_properties(recursive-control-flow-${case_name}-cli
                       PROPERTIES LABELS "unittest;cli;mir" TIMEOUT 120)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(recursive-control-flow-${case_name}-cli)
  endif()
endforeach()

set(ZOM_PHASE_B_CLOSEOUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/integration/phase-b-closeout")
set(ZOM_PHASE_B_CLOSEOUT_MANIFEST "${ZOM_PHASE_B_CLOSEOUT_DIR}/Zom.toml")
set(ZOM_PHASE_B_CLOSEOUT_NATIVE_ARGS)
foreach(case_entry IN ITEMS empty_bodies:41 empty_control:43 implicit_unit:124 nested_control:44
                            discarded_values:246 lexical_cleanup:45 recursive_calls:46)
  string(REPLACE ":" ";" case_fields "${case_entry}")
  list(GET case_fields 0 case_name)
  list(GET case_fields 1 expected_exit)
  add_test(
    NAME phase-b-closeout-${case_name}-mir
    COMMAND "$<TARGET_FILE:zomc>" compile --dump-mir
            --manifest-path "${ZOM_PHASE_B_CLOSEOUT_MANIFEST}"
            --package phase_b_closeout --bin "${case_name}")
  set_tests_properties(phase-b-closeout-${case_name}-mir
                       PROPERTIES LABELS "unittest;cli;mir" TIMEOUT 120)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(phase-b-closeout-${case_name}-mir)
  endif()
  list(APPEND ZOM_PHASE_B_CLOSEOUT_NATIVE_ARGS --run-case
       "${ZOM_PHASE_B_CLOSEOUT_MANIFEST}::phase_b_closeout::${case_name}::${expected_exit}")
endforeach()
add_test(
  NAME phase-b-closeout-diagnostics
  COMMAND ${Python3_EXECUTABLE} "${ZOM_PHASE_B_CLOSEOUT_DIR}/check-diagnostics.py"
          "$<TARGET_FILE:zomc>" "${ZOM_PHASE_B_CLOSEOUT_MANIFEST}")
set_tests_properties(phase-b-closeout-diagnostics
                     PROPERTIES LABELS "unittest;cli;diagnostics" TIMEOUT 300)
if(ZOM_ENABLE_COVERAGE)
  add_coverage_to_test(phase-b-closeout-diagnostics)
endif()
if(ZOM_ENABLE_LLVM_BACKEND)
  if(TARGET zom-runtime-assets AND NOT CMAKE_CROSSCOMPILING)
    add_test(
      NAME error-panic
      COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-error-panic.py"
              "$<TARGET_FILE:zomc>" "${CMAKE_CURRENT_SOURCE_DIR}/integration/error-panic/Zom.toml"
              "${CMAKE_C_COMPILER}" "$<TARGET_FILE:runtime>")
    set_tests_properties(error-panic PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 120)
    if(ZOM_ENABLE_COVERAGE)
      add_coverage_to_test(error-panic)
    endif()
    add_test(
      NAME abort-no-cleanup
      COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-abort-no-cleanup.py"
              "$<TARGET_FILE:zomc>"
              "${CMAKE_CURRENT_SOURCE_DIR}/integration/abort-no-cleanup/Zom.toml"
              "${CMAKE_C_COMPILER}" "$<TARGET_FILE:runtime>")
    set_tests_properties(abort-no-cleanup PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 120)
    if(ZOM_ENABLE_COVERAGE)
      add_coverage_to_test(abort-no-cleanup)
    endif()
  endif()
  add_test(
    NAME phase-b-closeout-native
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-native-run.py"
            --zomc "$<TARGET_FILE:zomc>" ${ZOM_PHASE_B_CLOSEOUT_NATIVE_ARGS}
            --reject-case "${ZOM_PHASE_B_CLOSEOUT_MANIFEST}::phase_b_closeout::discarded_drop")
  set_tests_properties(phase-b-closeout-native
                       PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 300)
  add_test(
    NAME phase-b-closeout-native-drop
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-native-drop.py"
            "$<TARGET_FILE:zomc>" "${ZOM_PHASE_B_CLOSEOUT_MANIFEST}" "${CMAKE_C_COMPILER}"
            --package phase_b_closeout --bin discarded_drop --functions 3)
  set_tests_properties(phase-b-closeout-native-drop
                       PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 120)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(phase-b-closeout-native)
    add_coverage_to_test(phase-b-closeout-native-drop)
  endif()
endif()

set(ZOM_CFG_DROP_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/integration/cfg-drop/Zom.toml")
foreach(case_entry IN ITEMS locals:16 composites:12 owners:12)
  string(REPLACE ":" ";" case_fields "${case_entry}")
  list(GET case_fields 0 case_name)
  list(GET case_fields 1 function_count)
  add_test(
    NAME cfg-drop-${case_name}-mir
    COMMAND "$<TARGET_FILE:zomc>" compile --dump-mir --manifest-path "${ZOM_CFG_DROP_MANIFEST}"
            --package cfg_drop --bin "${case_name}")
  set_tests_properties(cfg-drop-${case_name}-mir PROPERTIES LABELS "unittest;cli;mir" TIMEOUT 120)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(cfg-drop-${case_name}-mir)
  endif()
  if(ZOM_ENABLE_LLVM_BACKEND)
    add_test(
      NAME cfg-drop-${case_name}-native
      COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-native-drop.py"
              "$<TARGET_FILE:zomc>" "${ZOM_CFG_DROP_MANIFEST}" "${CMAKE_C_COMPILER}"
              --package cfg_drop --bin "${case_name}" --functions "${function_count}" --count-drops)
    set_tests_properties(cfg-drop-${case_name}-native
                         PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 120)
    if(ZOM_ENABLE_COVERAGE)
      add_coverage_to_test(cfg-drop-${case_name}-native)
    endif()
  endif()
endforeach()

set(ZOM_COMPOSITE_RVALUES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/integration/composite-rvalues")
set(ZOM_COMPOSITE_RVALUES_MANIFEST "${ZOM_COMPOSITE_RVALUES_DIR}/Zom.toml")
foreach(case_name IN ITEMS nested_tuples runtime_enum enum_evaluation_order function_values combined)
  add_test(
    NAME composite-rvalues-${case_name}-cli
    COMMAND "$<TARGET_FILE:zomc>" compile --dump-mir
            --manifest-path "${ZOM_COMPOSITE_RVALUES_MANIFEST}"
            --package composite_rvalues --bin "${case_name}")
  set_tests_properties(composite-rvalues-${case_name}-cli
                       PROPERTIES LABELS "unittest;cli;mir" TIMEOUT 120)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(composite-rvalues-${case_name}-cli)
  endif()
endforeach()
add_test(
  NAME composite-rvalues-diagnostics-cli
  COMMAND ${Python3_EXECUTABLE} "${ZOM_COMPOSITE_RVALUES_DIR}/check-diagnostics.py"
          "$<TARGET_FILE:zomc>" "${ZOM_COMPOSITE_RVALUES_MANIFEST}")
set_tests_properties(composite-rvalues-diagnostics-cli
                     PROPERTIES LABELS "unittest;cli;diagnostics" TIMEOUT 300)
if(ZOM_ENABLE_COVERAGE)
  add_coverage_to_test(composite-rvalues-diagnostics-cli)
endif()

set(ZOM_MATCH_AND_ARRAYS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/integration/match-and-arrays")
set(ZOM_MATCH_AND_ARRAYS_MANIFEST "${ZOM_MATCH_AND_ARRAYS_DIR}/Zom.toml")
set(ZOM_CLOSURES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/integration/closures-and-captures")
set(ZOM_CLOSURES_MANIFEST "${ZOM_CLOSURES_DIR}/Zom.toml")

foreach(case_name IN ITEMS escaping_capture immutable_capture use_after_capture call_twice
                           bad_arity bad_type generic_closure raising_closure unannotated_closure
                           conflicting_capture)
  add_test(
    NAME closures-and-captures-diagnostics-${case_name}
    COMMAND ${Python3_EXECUTABLE} "${ZOM_CLOSURES_DIR}/check-diagnostics.py"
            "$<TARGET_FILE:zomc>" "${ZOM_CLOSURES_MANIFEST}" "${case_name}")
  set_tests_properties(closures-and-captures-diagnostics-${case_name}
                       PROPERTIES LABELS "cli" TIMEOUT 120)
endforeach()

foreach(case_name IN ITEMS enum_arms guarded_patterns binding_ownership runtime_array array_loops
                           combined)
  add_test(
    NAME match-and-arrays-${case_name}-cli
    COMMAND "$<TARGET_FILE:zomc>" compile --dump-mir
            --manifest-path "${ZOM_MATCH_AND_ARRAYS_MANIFEST}"
            --package match_and_arrays --bin "${case_name}")
  set_tests_properties(match-and-arrays-${case_name}-cli
                       PROPERTIES LABELS "unittest;cli;mir" TIMEOUT 120)
  add_test(
    NAME match-and-arrays-${case_name}-hir-cli
    COMMAND "$<TARGET_FILE:zomc>" compile --dump-hir
            --manifest-path "${ZOM_MATCH_AND_ARRAYS_MANIFEST}"
            --package match_and_arrays --bin "${case_name}")
  set_tests_properties(match-and-arrays-${case_name}-hir-cli
                       PROPERTIES LABELS "unittest;cli;hir" TIMEOUT 120)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(match-and-arrays-${case_name}-cli)
    add_coverage_to_test(match-and-arrays-${case_name}-hir-cli)
  endif()
endforeach()
add_test(
  NAME match-and-arrays-diagnostics-cli
  COMMAND ${Python3_EXECUTABLE} "${ZOM_MATCH_AND_ARRAYS_DIR}/check-diagnostics.py"
          "$<TARGET_FILE:zomc>" "${ZOM_MATCH_AND_ARRAYS_MANIFEST}")
set_tests_properties(match-and-arrays-diagnostics-cli
                     PROPERTIES LABELS "unittest;cli;diagnostics" TIMEOUT 300)
if(ZOM_ENABLE_COVERAGE)
  add_coverage_to_test(match-and-arrays-diagnostics-cli)
endif()

set(ZOM_UNSAFE_AND_BORROWS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/integration/unsafe-and-borrows")
set(ZOM_UNSAFE_AND_BORROWS_MANIFEST "${ZOM_UNSAFE_AND_BORROWS_DIR}/Zom.toml")
foreach(case_name IN ITEMS local_borrows reference_arguments reborrows_and_fields
                           raw_pointer_control_flow reference_returns)
  add_test(
    NAME unsafe-and-borrows-${case_name}-cli
    COMMAND "$<TARGET_FILE:zomc>" compile --dump-mir
            --manifest-path "${ZOM_UNSAFE_AND_BORROWS_MANIFEST}"
            --package unsafe_and_borrows --bin "${case_name}")
  set_tests_properties(unsafe-and-borrows-${case_name}-cli
                       PROPERTIES LABELS "unittest;cli;mir" TIMEOUT 120)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(unsafe-and-borrows-${case_name}-cli)
  endif()
endforeach()

add_test(
  NAME unsafe-and-borrows-raw-dereference-rejected
  COMMAND ${Python3_EXECUTABLE} "${ZOM_UNSAFE_AND_BORROWS_DIR}/check-raw-pointer.py"
          --zomc "$<TARGET_FILE:zomc>" --manifest "${ZOM_UNSAFE_AND_BORROWS_MANIFEST}")
set_tests_properties(unsafe-and-borrows-raw-dereference-rejected
                     PROPERTIES LABELS "unittest;cli" TIMEOUT 120)
if(ZOM_ENABLE_COVERAGE)
  add_coverage_to_test(unsafe-and-borrows-raw-dereference-rejected)
endif()

# RFC 0021 O5/KR5.1: with the LLVM backend built, binary emission is available
# (`zomc compile --emit=binary` writes an object), so the native-execution
# check runs the full compile-link-inspect-publish-execute path via
# --binary-available. Frontend-only builds keep the fail-closed assertions.
if(ZOM_ENABLE_LLVM_BACKEND)
  set(ZOM_NATIVE_EXECUTION_EXTRA_ARGS --binary-available)
else()
  set(ZOM_NATIVE_EXECUTION_EXTRA_ARGS)
endif()
add_test(
  NAME native-execution-cli
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-native-execution.py"
    --zomc
    "$<TARGET_FILE:zomc>"
    --manifest
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/installed-consumer/Zom.toml"
    ${ZOM_NATIVE_EXECUTION_EXTRA_ARGS})
set_tests_properties(native-execution-cli PROPERTIES LABELS "unittest;cli" TIMEOUT 120)

# RFC 0071 Layer 3a Stage 2a: `zomc compile --emit=llvm-ir` exposes the
# translator's textual LLVM IR. The backend-on build validates -O0 through -O3
# file and stdout emission, determinism, target selection, LLVM parseability,
# and the unchanged binary emission path. The backend-off build asserts the
# fail-closed llvm-ir-emission-unavailable diagnostic and no artifact leak.
if(ZOM_ENABLE_LLVM_BACKEND)
  set(ZOM_LLVM_IR_EXTRA_ARGS
    --backend-available
    --llvm-as "${ZOM_RESOLVED_LLVM_TOOLS_BINARY_DIR}/llvm-as"
    --opt "${ZOM_RESOLVED_LLVM_TOOLS_BINARY_DIR}/opt")
else()
  set(ZOM_LLVM_IR_EXTRA_ARGS)
endif()
add_test(
  NAME llvm-ir-emission-cli
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-llvm-ir-emission.py"
    --zomc
    "$<TARGET_FILE:zomc>"
    --manifest
    "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/conditional-consumer/Zom.toml"
    --package
    conditional_consumer
    --bin
    conditional_consumer
    ${ZOM_LLVM_IR_EXTRA_ARGS})
set_tests_properties(llvm-ir-emission-cli PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 180)

# With the backend built, `zomc compile --emit=binary` emits one native object
# per checked MIR module, links every module object with the hosted entry and
# runtime archive, and executes the multi-module diamond fixture.
if(ZOM_ENABLE_LLVM_BACKEND)
  add_test(
    NAME multi-module-native-cli
    COMMAND
      ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-multi-module-native.py"
      --zomc
      "$<TARGET_FILE:zomc>"
      --llvm-nm
      "${ZOM_RESOLVED_LLVM_TOOLS_BINARY_DIR}/llvm-nm"
      --llvm-objdump
      "${ZOM_RESOLVED_LLVM_TOOLS_BINARY_DIR}/llvm-objdump")
  set_tests_properties(multi-module-native-cli PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 300)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(multi-module-native-cli)
  endif()

  add_test(
    NAME module-initialization-cli
    COMMAND
      ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-module-initialization.py"
      --zomc
      "$<TARGET_FILE:zomc>"
      --llvm-nm
      "${ZOM_RESOLVED_LLVM_TOOLS_BINARY_DIR}/llvm-nm"
      --llvm-objdump
      "${ZOM_RESOLVED_LLVM_TOOLS_BINARY_DIR}/llvm-objdump")
  set_tests_properties(module-initialization-cli PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 300)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(module-initialization-cli)
  endif()
endif()

# With the backend built, `zomc compile --emit=binary` writes a native ELF
# object for the scalar module-initializer fixture, the KR5.2 C1
# boolean-conditional diamond fixture, the KR5.2 C2 reducible while-loop fixture,
# the KR5.2 C3 comparison-driven conditional fixture, the KR5.2 C4 same-module
# direct-call fixture, the KR5.2 C5 single-argument direct-call fixture, the
# gap#2 aggregate field-return fixture, the shared-receiver method fixtures, the
# mutating-receiver call fixture, the receiver field-arithmetic fixture, and
# the discarded unit-receiver-call fixture. Gated on the backend so the
# frontend-only lane never requires LLVM.
if(ZOM_ENABLE_LLVM_BACKEND)
  add_test(
    NAME object-emission-cli
    COMMAND
      ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-object-emission.py"
      --zomc
      "$<TARGET_FILE:zomc>"
      --llvm-objcopy
      "${ZOM_RESOLVED_LLVM_TOOLS_BINARY_DIR}/llvm-objcopy"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/installed-consumer/Zom.toml::installed_consumer::installed_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mut-late-init-consumer/Zom.toml::mut_late_init_consumer::mut_late_init_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mut-late-init-overwrite-consumer/Zom.toml::mut_late_init_overwrite_consumer::mut_late_init_overwrite_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mut-late-init-param-consumer/Zom.toml::mut_late_init_param_consumer::mut_late_init_param_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/definite-assignment-conditional-consumer/Zom.toml::definite_assignment_conditional_consumer::definite_assignment_conditional_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/early-return-consumer/Zom.toml::early_return_consumer::early_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/early-return-local-consumer/Zom.toml::early_return_local_consumer::early_return_local_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-binary-consumer/Zom.toml::nested_binary_consumer::nested_binary_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/leading-binding-write-consumer/Zom.toml::leading_binding_write_consumer::leading_binding_write_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/trailing-write-local-consumer/Zom.toml::trailing_write_local_consumer::trailing_write_local_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/logical-not-bool-consumer/Zom.toml::logical_not_bool_consumer::logical_not_bool_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/identity-cast-local-consumer/Zom.toml::identity_cast_local_consumer::identity_cast_local_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dead-binding-literal-return-consumer/Zom.toml::dead_binding_literal_return_consumer::dead_binding_literal_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/write-binary-return-consumer/Zom.toml::write_binary_return_consumer::write_binary_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-block-return-consumer/Zom.toml::nested_block_return_consumer::nested_block_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/definite-assignment-conditional-param-consumer/Zom.toml::definite_assignment_conditional_param_consumer::definite_assignment_conditional_param_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/let-late-init-consumer/Zom.toml::let_late_init_consumer::let_late_init_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/conditional-consumer/Zom.toml::conditional_consumer::conditional_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-bool-consumer/Zom.toml::match_bool_consumer::match_bool_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-expr-consumer/Zom.toml::match_expr_consumer::match_expr_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-expr-multi-arm-consumer/Zom.toml::match_expr_multi_arm_consumer::match_expr_multi_arm_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-default-consumer/Zom.toml::match_default_consumer::match_default_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/int-patterns-2arm-consumer/Zom.toml::int_patterns_2arm_consumer::int_patterns_2arm_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-int-3arm-consumer/Zom.toml::match_int_3arm_consumer::match_int_3arm_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-guards-consumer/Zom.toml::match_guards_consumer::match_guards_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/loop-consumer/Zom.toml::loop_consumer::loop_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/do-while-consumer/Zom.toml::do_while_consumer::do_while_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/while-comparison-consumer/Zom.toml::while_comparison_consumer::while_comparison_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/equality-consumer/Zom.toml::equality_consumer::equality_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-consumer/Zom.toml::call_consumer::call_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/callarg-consumer/Zom.toml::callarg_consumer::callarg_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-identity-consumer/Zom.toml::generic_identity_consumer::generic_identity_consumer"
      --deterministic-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-identity-consumer/Zom.toml::generic_identity_consumer::generic_identity_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-initializer-consumer/Zom.toml::generic_initializer_consumer::generic_initializer_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-i64-consumer/Zom.toml::generic_i64_consumer::generic_i64_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-multi-instance-consumer/Zom.toml::generic_multi_instance_consumer::generic_multi_instance_consumer"
      --deterministic-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-multi-instance-consumer/Zom.toml::generic_multi_instance_consumer::generic_multi_instance_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-binary-consumer/Zom.toml::generic_binary_consumer::generic_binary_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call2arg-consumer/Zom.toml::call2arg_consumer::call2arg_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-leaf-consumer/Zom.toml::call_leaf_consumer::call_leaf_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-function-call-chain-consumer/Zom.toml::three_function_call_chain_consumer::three_function_call_chain_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-function-argument-chain-consumer/Zom.toml::three_function_argument_chain_consumer::three_function_argument_chain_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-function-arithmetic-leaf-consumer/Zom.toml::three_function_arithmetic_leaf_consumer::three_function_arithmetic_leaf_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/aggregate-consumer/Zom.toml::aggregate_consumer::aggregate_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multifield-aggregate-consumer/Zom.toml::multifield_aggregate_consumer::multifield_aggregate_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/scalar-local-call-consumer/Zom.toml::scalar_local_call_consumer::scalar_local_call_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/leading-local-comparison-consumer/Zom.toml::leading_local_comparison_consumer::leading_local_comparison_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multi-binding-conditional-consumer/Zom.toml::multi_binding_conditional_consumer::multi_binding_conditional_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/literal-comparison-conditional-consumer/Zom.toml::literal_comparison_conditional_consumer::literal_comparison_conditional_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/conditional-arm-binding-consumer/Zom.toml::conditional_arm_binding_consumer::conditional_arm_binding_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-inference-consumer/Zom.toml::binary_inference_consumer::binary_inference_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/comparison-inference-consumer/Zom.toml::comparison_inference_consumer::comparison_inference_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-consumer/Zom.toml::receiver_consumer::receiver_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-field-consumer/Zom.toml::receiver_field_consumer::receiver_field_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/impl-receiver-field-consumer/Zom.toml::impl_receiver_field_consumer::impl_receiver_field_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-then-local-arithmetic-consumer/Zom.toml::call_then_local_arithmetic_consumer::call_then_local_arithmetic_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-local-operand-consumer/Zom.toml::call_local_operand_consumer::call_local_operand_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-then-local-arithmetic-two-local-consumer/Zom.toml::call_then_local_arithmetic_two_local_consumer::call_then_local_arithmetic_two_local_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-arg-consumer/Zom.toml::receiver_arg_consumer::receiver_arg_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-mut-consumer/Zom.toml::receiver_mut_consumer::receiver_mut_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-mut-fieldwrite-consumer/Zom.toml::receiver_mut_fieldwrite_consumer::receiver_mut_fieldwrite_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-mut-fieldread-consumer/Zom.toml::receiver_mut_fieldread_consumer::receiver_mut_fieldread_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-local-consumer/Zom.toml::receiver_local_consumer::receiver_local_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-conditional-consumer/Zom.toml::receiver_conditional_consumer::receiver_conditional_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-conditional-comp-consumer/Zom.toml::receiver_conditional_comp_consumer::receiver_conditional_comp_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-selfcall-consumer/Zom.toml::receiver_selfcall_consumer::receiver_selfcall_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/arithmetic-consumer/Zom.toml::arithmetic_consumer::arithmetic_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/method-arithmetic-consumer/Zom.toml::method_arithmetic_consumer::method_arithmetic_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-field-arithmetic-consumer/Zom.toml::receiver_field_arithmetic_consumer::receiver_field_arithmetic_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-void-call-consumer/Zom.toml::receiver_void_call_consumer::receiver_void_call_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-write-local-consumer/Zom.toml::binary_write_local_consumer::binary_write_local_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-write-reversed-consumer/Zom.toml::binary_write_reversed_consumer::binary_write_reversed_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-write-subtraction-consumer/Zom.toml::binary_write_subtraction_consumer::binary_write_subtraction_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-write-multiply-consumer/Zom.toml::binary_write_multiply_consumer::binary_write_multiply_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-binary-write-consumer/Zom.toml::nested_binary_write_consumer::nested_binary_write_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multi-compound-assign-consumer/Zom.toml::multi_compound_assign_consumer::multi_compound_assign_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-increment-consumer/Zom.toml::postfix_increment_consumer::postfix_increment_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-decrement-consumer/Zom.toml::postfix_decrement_consumer::postfix_decrement_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-increment-consumer/Zom.toml::prefix_increment_consumer::prefix_increment_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-decrement-consumer/Zom.toml::prefix_decrement_consumer::prefix_decrement_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-return-increment-consumer/Zom.toml::prefix_return_increment_consumer::prefix_return_increment_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-return-decrement-consumer/Zom.toml::prefix_return_decrement_consumer::prefix_return_decrement_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-let-increment-consumer/Zom.toml::prefix_let_increment_consumer::prefix_let_increment_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-let-decrement-consumer/Zom.toml::prefix_let_decrement_consumer::prefix_let_decrement_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-return-increment-consumer/Zom.toml::postfix_return_increment_consumer::postfix_return_increment_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-return-decrement-consumer/Zom.toml::postfix_return_decrement_consumer::postfix_return_decrement_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-let-increment-consumer/Zom.toml::postfix_let_increment_consumer::postfix_let_increment_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-let-decrement-consumer/Zom.toml::postfix_let_decrement_consumer::postfix_let_decrement_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/primitive-unary-logical-not-consumer/Zom.toml::primitive_unary_logical_not_consumer::primitive_unary_logical_not_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/primitive-unary-unary-plus-consumer/Zom.toml::primitive_unary_unary_plus_consumer::primitive_unary_unary_plus_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/primitive-unary-neg-consumer/Zom.toml::primitive_unary_neg_consumer::primitive_unary_neg_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/primitive-unary-bit-not-consumer/Zom.toml::primitive_unary_bit_not_consumer::primitive_unary_bit_not_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-binary-add-consumer/Zom.toml::return_binary_add_consumer::return_binary_add_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-binary-mul-consumer/Zom.toml::return_binary_mul_consumer::return_binary_mul_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-binary-commuted-consumer/Zom.toml::return_binary_commuted_consumer::return_binary_commuted_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-binary-same-local-consumer/Zom.toml::return_binary_same_local_consumer::return_binary_same_local_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/sequential-local-binary-return-consumer/Zom.toml::sequential_local_binary_return_consumer::sequential_local_binary_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/sequential-local-comparison-return-consumer/Zom.toml::sequential_local_comparison_return_consumer::sequential_local_comparison_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-binary-return-consumer/Zom.toml::nested_binary_return_consumer::nested_binary_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/struct-field-binary-return-consumer/Zom.toml::struct_field_binary_return_consumer::struct_field_binary_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/boolean-literal-return-consumer/Zom.toml::boolean_literal_return_consumer::boolean_literal_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-folded-add-consumer/Zom.toml::return_folded_add_consumer::return_folded_add_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/unannotated-literal-fold-consumer/Zom.toml::unannotated_literal_fold_consumer::unannotated_literal_fold_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/negative-literal-fold-consumer/Zom.toml::negative_literal_fold_consumer::negative_literal_fold_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-folded-negative-consumer/Zom.toml::return_folded_negative_consumer::return_folded_negative_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mut-diamond-overwrite-consumer/Zom.toml::mut_diamond_overwrite_consumer::mut_diamond_overwrite_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mut-diamond-overwrite-local-condition-consumer/Zom.toml::mut_diamond_overwrite_local_condition_consumer::mut_diamond_overwrite_local_condition_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-call-passthrough-consumer/Zom.toml::float_call_passthrough_consumer::float_call_passthrough_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-call-constant-consumer/Zom.toml::float_call_constant_consumer::float_call_constant_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-call-arithmetic-callee-consumer/Zom.toml::float_call_arithmetic_callee_consumer::float_call_arithmetic_callee_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-arithmetic-callee-consumer/Zom.toml::two_parameter_arithmetic_callee_consumer::two_parameter_arithmetic_callee_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/let-bound-arithmetic-call-consumer/Zom.toml::let_bound_arithmetic_call_consumer::let_bound_arithmetic_call_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-erase-consumer/Zom.toml::dyn_erase_consumer::dyn_erase_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-value-consumer/Zom.toml::enum_value_consumer::enum_value_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-discriminants-consumer/Zom.toml::enum_discriminants_consumer::enum_discriminants_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-explicit-match-consumer/Zom.toml::enum_explicit_match_consumer::enum_explicit_match_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/imported-enum-value-consumer/Zom.toml::imported_enum_value_consumer::imported_enum_value_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/imported-enum-match-consumer/Zom.toml::imported_enum_match_consumer::imported_enum_match_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-tuple-variants-consumer/Zom.toml::enum_tuple_variants_consumer::enum_tuple_variants_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-direct-return-consumer/Zom.toml::enum_direct_return_consumer::enum_direct_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/raising-function-consumer/Zom.toml::raising_function_consumer::raising_function_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/error-unwrap-consumer/Zom.toml::error_unwrap_consumer::error_unwrap_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/error-unwrap-argument-consumer/Zom.toml::error_unwrap_argument_consumer::error_unwrap_argument_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-match-2variant-consumer/Zom.toml::enum_match_2variant_consumer::enum_match_2variant_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-match-3arm-consumer/Zom.toml::enum_match_3arm_consumer::enum_match_3arm_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-match-tuple-destructure-consumer/Zom.toml::enum_match_tuple_destructure_consumer::enum_match_tuple_destructure_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/devirtualization-consumer/Zom.toml::devirtualization_consumer::devirtualization_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/devirt-two-impl-consumer/Zom.toml::devirt_two_impl_consumer::devirt_two_impl_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/devirt-multi-call-consumer/Zom.toml::devirt_multi_call_consumer::devirt_multi_call_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/concrete-impl-call-consumer/Zom.toml::concrete_impl_call_consumer::concrete_impl_call_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/concrete-impl-precedence-consumer/Zom.toml::concrete_impl_precedence_consumer::concrete_impl_precedence_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-methods-consumer/Zom.toml::enum_methods_consumer::enum_methods_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-ops-consumer/Zom.toml::string_ops_consumer::string_ops_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-ops-consumer/Zom.toml::float_ops_consumer::float_ops_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-compare-consumer/Zom.toml::float_compare_consumer::float_compare_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-arith-cond-consumer/Zom.toml::float_arith_cond_consumer::float_arith_cond_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/conditional-arith-arm-consumer/Zom.toml::conditional_arith_arm_consumer::conditional_arith_arm_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/conditional-local-arm-consumer/Zom.toml::conditional_local_arm_consumer::conditional_local_arm_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-concat-consumer/Zom.toml::string_concat_consumer::string_concat_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-concat-let-consumer/Zom.toml::string_concat_let_consumer::string_concat_let_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-unsafe-consumer/Zom.toml::nested_unsafe_consumer::nested_unsafe_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-live-erase-consumer/Zom.toml::dyn_live_erase_consumer::dyn_live_erase_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-stored-erase-consumer/Zom.toml::dyn_stored_erase_consumer::dyn_stored_erase_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/existential-return-consumer/Zom.toml::existential_return_consumer::existential_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-struct-field-consumer/Zom.toml::dyn_struct_field_consumer::dyn_struct_field_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/existential-call-result-consumer/Zom.toml::existential_call_result_consumer::existential_call_result_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_markers"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_associated"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_generic_narrow"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_generic_wide"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_inherited"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_derived"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_same_principal"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_local"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_chain"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_generic"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_polymorphic"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_reassign"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_conditional"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_identity_return"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_extended"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_upcast"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/fourfn-standalone-consumer/Zom.toml::fourfn_standalone_consumer::fourfn_standalone_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/raw-deref-consumer/Zom.toml::raw_deref_consumer::raw_deref_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/pointer-assignment-consumer/Zom.toml::pointer_assignment_consumer::pointer_assignment_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/logical-ops-let-consumer/Zom.toml::logical_ops_let_consumer::logical_ops_let_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/bool-local-conditional-consumer/Zom.toml::bool_local_conditional_consumer::bool_local_conditional_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/bool-local-ref-conditional-consumer/Zom.toml::bool_local_ref_conditional_consumer::bool_local_ref_conditional_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/logical-and-return-consumer/Zom.toml::logical_and_return_consumer::logical_and_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/logical-or-return-consumer/Zom.toml::logical_or_return_consumer::logical_or_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/type-alias-return-consumer/Zom.toml::type_alias_return_consumer::type_alias_return_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/array-literal-index/Zom.toml::array_literal_index::array_literal_index"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/array-element-write-consumer/Zom.toml::array_element_write_consumer::array_element_write_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/tuple-destructure-consumer/Zom.toml::tuple_destructure_consumer::tuple_destructure_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/array-length-consumer/Zom.toml::array_length_consumer::array_length_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-length-consumer/Zom.toml::string_length_consumer::string_length_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-two-identifier-closure-consumer/Zom.toml::three_parameter_two_identifier_closure_consumer::three_parameter_two_identifier_closure_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-nested-binary-closure-consumer/Zom.toml::three_parameter_nested_binary_closure_consumer::three_parameter_nested_binary_closure_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-block-fn-nested-closure-consumer/Zom.toml::three_parameter_block_fn_nested_closure_consumer::three_parameter_block_fn_nested_closure_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-block-lambda-nested-closure-consumer/Zom.toml::three_parameter_block_lambda_nested_closure_consumer::three_parameter_block_lambda_nested_closure_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-block-fn-sequential-local-closure-consumer/Zom.toml::three_parameter_block_fn_sequential_local_closure_consumer::three_parameter_block_fn_sequential_local_closure_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-param-fn-three-stmt-seq-consumer/Zom.toml::three_param_fn_three_stmt_seq_consumer::three_param_fn_three_stmt_seq_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-twocaller-consumer/Zom.toml::reject_twocaller_consumer::reject_twocaller_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-nonleaf-consumer/Zom.toml::reject_nonleaf_consumer::reject_nonleaf_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-arithmetic-pow-consumer/Zom.toml::reject_arithmetic_pow_consumer::reject_arithmetic_pow_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-erase-read-consumer/Zom.toml::dyn_erase_read_consumer::dyn_erase_read_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-match-tuple-destructure-3arm-consumer/Zom.toml::enum_match_tuple_destructure_3arm_consumer::enum_match_tuple_destructure_3arm_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-match-nonexhaustive-consumer/Zom.toml::enum_match_nonexhaustive_consumer::enum_match_nonexhaustive_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/bool-match-nonexhaustive-consumer/Zom.toml::bool_match_nonexhaustive_consumer::bool_match_nonexhaustive_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-literal-conditional-consumer/Zom.toml::reject_literal_conditional_consumer::reject_literal_conditional_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-match-pattern-consumer/Zom.toml::reject_match_pattern_consumer::reject_match_pattern_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-number-dot-consumer/Zom.toml::reject_number_dot_consumer::reject_number_dot_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-struct-update-consumer/Zom.toml::reject_struct_update_consumer::reject_struct_update_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-for-break-only-consumer/Zom.toml::reject_for_break_only_consumer::reject_for_break_only_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-unsafe-block-consumer/Zom.toml::reject_unsafe_block_consumer::reject_unsafe_block_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::reject_for_in"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::reject_unsafe_statements"
      --reject-case
      "${ZOM_UNSAFE_AND_BORROWS_MANIFEST}::unsafe_and_borrows::reject_unacknowledged_raw_dereference"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-closure-consumer/Zom.toml::reject_closure_consumer::reject_closure_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-ffi-extern-consumer/Zom.toml::reject_ffi_extern_consumer::reject_ffi_extern_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-spawn-consumer/Zom.toml::reject_spawn_consumer::reject_spawn_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-dynamic-array-consumer/Zom.toml::reject_dynamic_array_consumer::reject_dynamic_array_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/constant-pow-consumer/Zom.toml::constant_pow_consumer::constant_pow_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/unit-zst-value-consumer/Zom.toml::unit_zst_value_consumer::unit_zst_value_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/unit-raising-entry-consumer/Zom.toml::unit_raising_entry_consumer::unit_raising_entry_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/empty-error-union-entry-consumer/Zom.toml::empty_error_union_entry_consumer::empty_error_union_entry_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multi-variant-enum-consumer/Zom.toml::multi_variant_enum_consumer::multi_variant_enum_consumer"
      --case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multi-variant-enum-drop-consumer/Zom.toml::multi_variant_enum_drop_consumer::multi_variant_enum_drop_consumer"
      --incident-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/installed-consumer/Zom.toml::installed_consumer::installed_consumer"
      --instance-incident-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-identity-consumer/Zom.toml::generic_identity_consumer::generic_identity_consumer"
      --string-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-return-consumer/Zom.toml::string_return_consumer::string_return_consumer::hello"
      --string-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-concat-consumer/Zom.toml::string_concat_consumer::string_concat_consumer::hello world"
      --string-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-concat-let-consumer/Zom.toml::string_concat_let_consumer::string_concat_let_consumer::hello world")
  # These CLI drivers compile, link, and run dozens of native packages, and each
  # program now also links the freestanding task object. Under the default test
  # preset's 16-way parallelism they contend for CPU and run far slower than in
  # isolation (native-run-cli is ~500s alone); the timeout gives headroom for
  # that contention rather than papering over a failure.
  set_tests_properties(object-emission-cli PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 1200)
endif()

# RFC 0043 O5/KR5.4: with the LLVM backend built, `zomc run` executes an
# entry-compatible native program end to end. The aggregate field-return fixture
# folds to the reserved no-argument i32 zom.module_init entry and exits 42; the
# boolean-conditional diamond fixture keeps a parameterized symbol and is
# object-only, so run rejects it before linking. Gated on the backend so the
# frontend-only lane never registers a native-run test.
if(ZOM_ENABLE_LLVM_BACKEND)
  foreach(case_name IN ITEMS roundtrip scalars)
    add_test(
      NAME extern-c-${case_name}-native
      COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/integration/extern-c/check-native.py"
              "$<TARGET_FILE:zomc>" "${CMAKE_C_COMPILER}" "${case_name}")
    set_tests_properties(extern-c-${case_name}-native PROPERTIES LABELS "llvm;cli" TIMEOUT 120)
  endforeach()
  add_test(
    NAME native-hosted-cli
    COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/integration/native-hosted/check-native-hosted.py"
            --zomc "$<TARGET_FILE:zomc>")
  set_tests_properties(native-hosted-cli PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 600)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(native-hosted-cli)
  endif()
  add_test(
    NAME unsafe-and-borrows-raw-pointer-native
    COMMAND ${Python3_EXECUTABLE} "${ZOM_UNSAFE_AND_BORROWS_DIR}/check-raw-pointer.py"
            --zomc "$<TARGET_FILE:zomc>" --manifest "${ZOM_UNSAFE_AND_BORROWS_MANIFEST}"
            --cc "${CMAKE_C_COMPILER}")
  set_tests_properties(unsafe-and-borrows-raw-pointer-native
                       PROPERTIES LABELS "llvm;cli" TIMEOUT 120)
  add_test(
    NAME native-run-cli
    COMMAND
      ${Python3_EXECUTABLE}
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-native-run.py"
      --zomc
      "$<TARGET_FILE:zomc>"
      --run-case
      "${ZOM_CLOSURES_MANIFEST}::closures_and_captures::function_values::42"
      --run-case
      "${ZOM_CLOSURES_MANIFEST}::closures_and_captures::copy_captures::42"
      --run-case
      "${ZOM_CLOSURES_MANIFEST}::closures_and_captures::mutable_captures::42"
      --run-case
      "${ZOM_CLOSURES_MANIFEST}::closures_and_captures::shared_capture::42"
      --run-case
      "${ZOM_CLOSURES_MANIFEST}::closures_and_captures::move_capture::42"
      --run-case
      "${ZOM_CLOSURES_MANIFEST}::closures_and_captures::nested_closures::42"
      --run-case
      "${ZOM_CLOSURES_MANIFEST}::closures_and_captures::conditional_drop::42"
      --run-case
      "${ZOM_UNSAFE_AND_BORROWS_MANIFEST}::unsafe_and_borrows::local_borrows::42"
      --run-case
      "${ZOM_UNSAFE_AND_BORROWS_MANIFEST}::unsafe_and_borrows::reference_arguments::11"
      --run-case
      "${ZOM_UNSAFE_AND_BORROWS_MANIFEST}::unsafe_and_borrows::reborrows_and_fields::42"
      --run-case
      "${ZOM_UNSAFE_AND_BORROWS_MANIFEST}::unsafe_and_borrows::reference_returns::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/aggregate-consumer/Zom.toml::aggregate_consumer::aggregate_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-i64-aggregate-consumer/Zom.toml::generic_i64_aggregate_consumer::generic_i64_aggregate_consumer::7"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multifield-aggregate-consumer/Zom.toml::multifield_aggregate_consumer::multifield_aggregate_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/scalar-local-call-consumer/Zom.toml::scalar_local_call_consumer::scalar_local_call_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/capturing-closure-consumer/Zom.toml::capturing_closure_consumer::capturing_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-capturing-closure-consumer/Zom.toml::two_capturing_closure_consumer::two_capturing_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/captured-copied-closure-value-consumer/Zom.toml::captured_copied_closure_value_consumer::captured_copied_closure_value_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-capturing-copied-closure-consumer/Zom.toml::two_capturing_copied_closure_consumer::two_capturing_copied_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mixed-captured-parameter-closure-consumer/Zom.toml::mixed_captured_parameter_closure_consumer::mixed_captured_parameter_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mixed-captured-parameter-direct-closure-consumer/Zom.toml::mixed_captured_parameter_direct_closure_consumer::mixed_captured_parameter_direct_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/captured-literal-arithmetic-closure-consumer/Zom.toml::captured_literal_arithmetic_closure_consumer::captured_literal_arithmetic_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/captured-expression-body-closure-consumer/Zom.toml::captured_expression_body_closure_consumer::captured_expression_body_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/parameterized-closure-consumer/Zom.toml::parameterized_closure_consumer::parameterized_closure_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/copied-closure-value-consumer/Zom.toml::copied_closure_value_consumer::copied_closure_value_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-closure-consumer/Zom.toml::two_parameter_closure_consumer::two_parameter_closure_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-copied-closure-value-consumer/Zom.toml::two_parameter_copied_closure_value_consumer::two_parameter_copied_closure_value_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-closure-consumer/Zom.toml::three_parameter_closure_consumer::three_parameter_closure_consumer::3"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-unary-closure-consumer/Zom.toml::three_parameter_unary_closure_consumer::three_parameter_unary_closure_consumer::235"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-literal-arithmetic-closure-consumer/Zom.toml::three_parameter_literal_arithmetic_closure_consumer::three_parameter_literal_arithmetic_closure_consumer::22"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-two-identifier-closure-consumer/Zom.toml::three_parameter_two_identifier_closure_consumer::three_parameter_two_identifier_closure_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-nested-binary-closure-consumer/Zom.toml::three_parameter_nested_binary_closure_consumer::three_parameter_nested_binary_closure_consumer::60"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-nested-subtraction-closure-consumer/Zom.toml::three_parameter_nested_subtraction_closure_consumer::three_parameter_nested_subtraction_closure_consumer::216"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-block-fn-nested-closure-consumer/Zom.toml::three_parameter_block_fn_nested_closure_consumer::three_parameter_block_fn_nested_closure_consumer::60"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-block-lambda-nested-closure-consumer/Zom.toml::three_parameter_block_lambda_nested_closure_consumer::three_parameter_block_lambda_nested_closure_consumer::60"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-block-nested-subtraction-closure-consumer/Zom.toml::three_parameter_block_nested_subtraction_closure_consumer::three_parameter_block_nested_subtraction_closure_consumer::216"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-block-fn-sequential-local-closure-consumer/Zom.toml::three_parameter_block_fn_sequential_local_closure_consumer::three_parameter_block_fn_sequential_local_closure_consumer::60"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-block-lambda-sequential-local-closure-consumer/Zom.toml::three_parameter_block_lambda_sequential_local_closure_consumer::three_parameter_block_lambda_sequential_local_closure_consumer::60"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-param-fn-three-stmt-seq-consumer/Zom.toml::three_param_fn_three_stmt_seq_consumer::three_param_fn_three_stmt_seq_consumer::61"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-param-lambda-three-stmt-seq-consumer/Zom.toml::three_param_lambda_three_stmt_seq_consumer::three_param_lambda_three_stmt_seq_consumer::61"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-param-fn-four-stmt-seq-consumer/Zom.toml::three_param_fn_four_stmt_seq_consumer::three_param_fn_four_stmt_seq_consumer::71"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-parameter-sequential-local-subtraction-closure-consumer/Zom.toml::three_parameter_sequential_local_subtraction_closure_consumer::three_parameter_sequential_local_subtraction_closure_consumer::216"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/expression-body-closure-consumer/Zom.toml::expression_body_closure_consumer::expression_body_closure_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-expression-body-copied-closure-consumer/Zom.toml::two_parameter_expression_body_copied_closure_consumer::two_parameter_expression_body_copied_closure_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-arithmetic-closure-consumer/Zom.toml::two_parameter_arithmetic_closure_consumer::two_parameter_arithmetic_closure_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-comparison-closure-consumer/Zom.toml::two_parameter_comparison_closure_consumer::two_parameter_comparison_closure_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/one-parameter-unary-closure-consumer/Zom.toml::one_parameter_unary_closure_consumer::one_parameter_unary_closure_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-nested-binary-closure-consumer/Zom.toml::two_parameter_nested_binary_closure_consumer::two_parameter_nested_binary_closure_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-nested-binary-inner-on-right-closure-consumer/Zom.toml::two_parameter_nested_binary_inner_on_right_closure_consumer::two_parameter_nested_binary_inner_on_right_closure_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-repeated-operand-closure-consumer/Zom.toml::two_parameter_repeated_operand_closure_consumer::two_parameter_repeated_operand_closure_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-repeated-operand-comparison-closure-consumer/Zom.toml::two_parameter_repeated_operand_comparison_closure_consumer::two_parameter_repeated_operand_comparison_closure_consumer::0"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/one-parameter-repeated-operand-closure-consumer/Zom.toml::one_parameter_repeated_operand_closure_consumer::one_parameter_repeated_operand_closure_consumer::84"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/one-parameter-repeated-operand-block-closure-consumer/Zom.toml::one_parameter_repeated_operand_block_closure_consumer::one_parameter_repeated_operand_block_closure_consumer::82"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-sequential-local-block-closure-consumer/Zom.toml::two_parameter_sequential_local_block_closure_consumer::two_parameter_sequential_local_block_closure_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/one-parameter-literal-arithmetic-closure-consumer/Zom.toml::one_parameter_literal_arithmetic_closure_consumer::one_parameter_literal_arithmetic_closure_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-unused-second-literal-closure-consumer/Zom.toml::two_parameter_unused_second_literal_closure_consumer::two_parameter_unused_second_literal_closure_consumer::21"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-unused-second-literal-block-closure-consumer/Zom.toml::two_parameter_unused_second_literal_block_closure_consumer::two_parameter_unused_second_literal_block_closure_consumer::21"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-second-position-literal-closure-consumer/Zom.toml::two_parameter_second_position_literal_closure_consumer::two_parameter_second_position_literal_closure_consumer::22"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-second-position-literal-block-closure-consumer/Zom.toml::two_parameter_second_position_literal_block_closure_consumer::two_parameter_second_position_literal_block_closure_consumer::22"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-unused-second-unary-closure-consumer/Zom.toml::two_parameter_unused_second_unary_closure_consumer::two_parameter_unused_second_unary_closure_consumer::236"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-unused-second-unary-block-closure-consumer/Zom.toml::two_parameter_unused_second_unary_block_closure_consumer::two_parameter_unused_second_unary_block_closure_consumer::236"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-second-position-unary-closure-consumer/Zom.toml::two_parameter_second_position_unary_closure_consumer::two_parameter_second_position_unary_closure_consumer::235"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-second-position-unary-block-closure-consumer/Zom.toml::two_parameter_second_position_unary_block_closure_consumer::two_parameter_second_position_unary_block_closure_consumer::235"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/zero-argument-copied-closure-consumer/Zom.toml::zero_argument_copied_closure_consumer::zero_argument_copied_closure_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-captured-expression-body-closure-consumer/Zom.toml::two_captured_expression_body_closure_consumer::two_captured_expression_body_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mixed-captured-parameter-expression-body-closure-consumer/Zom.toml::mixed_captured_parameter_expression_body_closure_consumer::mixed_captured_parameter_expression_body_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/captured-literal-arithmetic-expression-body-closure-consumer/Zom.toml::captured_literal_arithmetic_expression_body_closure_consumer::captured_literal_arithmetic_expression_body_closure_consumer::42::--experimental-captures"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-consumer/Zom.toml::call_consumer::call_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/callarg-consumer/Zom.toml::callarg_consumer::callarg_consumer::7"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-identity-consumer/Zom.toml::generic_identity_consumer::generic_identity_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-initializer-consumer/Zom.toml::generic_initializer_consumer::generic_initializer_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-i64-consumer/Zom.toml::generic_i64_consumer::generic_i64_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-multi-instance-consumer/Zom.toml::generic_multi_instance_consumer::generic_multi_instance_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-method-consumer/Zom.toml::generic_method_consumer::generic_method_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/generic-binary-consumer/Zom.toml::generic_binary_consumer::generic_binary_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call2arg-consumer/Zom.toml::call2arg_consumer::call2arg_consumer::3"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/two-parameter-arithmetic-callee-consumer/Zom.toml::two_parameter_arithmetic_callee_consumer::two_parameter_arithmetic_callee_consumer::43"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/let-bound-arithmetic-call-consumer/Zom.toml::let_bound_arithmetic_call_consumer::let_bound_arithmetic_call_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-leaf-consumer/Zom.toml::call_leaf_consumer::call_leaf_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-function-call-chain-consumer/Zom.toml::three_function_call_chain_consumer::three_function_call_chain_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-function-argument-chain-consumer/Zom.toml::three_function_argument_chain_consumer::three_function_argument_chain_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/three-function-arithmetic-leaf-consumer/Zom.toml::three_function_arithmetic_leaf_consumer::three_function_arithmetic_leaf_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/leading-local-comparison-consumer/Zom.toml::leading_local_comparison_consumer::leading_local_comparison_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multi-binding-conditional-consumer/Zom.toml::multi_binding_conditional_consumer::multi_binding_conditional_consumer::43"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/literal-comparison-conditional-consumer/Zom.toml::literal_comparison_conditional_consumer::literal_comparison_conditional_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/conditional-arm-binding-consumer/Zom.toml::conditional_arm_binding_consumer::conditional_arm_binding_consumer::7"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-inference-consumer/Zom.toml::binary_inference_consumer::binary_inference_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/comparison-inference-consumer/Zom.toml::comparison_inference_consumer::comparison_inference_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-consumer/Zom.toml::receiver_consumer::receiver_consumer::7"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-field-consumer/Zom.toml::receiver_field_consumer::receiver_field_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/impl-receiver-field-consumer/Zom.toml::impl_receiver_field_consumer::impl_receiver_field_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-then-local-arithmetic-consumer/Zom.toml::call_then_local_arithmetic_consumer::call_then_local_arithmetic_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-local-operand-consumer/Zom.toml::call_local_operand_consumer::call_local_operand_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-then-local-arithmetic-two-local-consumer/Zom.toml::call_then_local_arithmetic_two_local_consumer::call_then_local_arithmetic_two_local_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-arg-consumer/Zom.toml::receiver_arg_consumer::receiver_arg_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-mut-consumer/Zom.toml::receiver_mut_consumer::receiver_mut_consumer::7"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-mut-fieldwrite-consumer/Zom.toml::receiver_mut_fieldwrite_consumer::receiver_mut_fieldwrite_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-mut-fieldread-consumer/Zom.toml::receiver_mut_fieldread_consumer::receiver_mut_fieldread_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-mut-fieldarith-consumer/Zom.toml::receiver_mut_fieldarith_consumer::receiver_mut_fieldarith_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-local-consumer/Zom.toml::receiver_local_consumer::receiver_local_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-conditional-consumer/Zom.toml::receiver_conditional_consumer::receiver_conditional_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-conditional-comp-consumer/Zom.toml::receiver_conditional_comp_consumer::receiver_conditional_comp_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-selfcall-consumer/Zom.toml::receiver_selfcall_consumer::receiver_selfcall_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/arithmetic-consumer/Zom.toml::arithmetic_consumer::arithmetic_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/method-arithmetic-consumer/Zom.toml::method_arithmetic_consumer::method_arithmetic_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-field-arithmetic-consumer/Zom.toml::receiver_field_arithmetic_consumer::receiver_field_arithmetic_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/receiver-void-call-consumer/Zom.toml::receiver_void_call_consumer::receiver_void_call_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-write-local-consumer/Zom.toml::binary_write_local_consumer::binary_write_local_consumer::2"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-write-reversed-consumer/Zom.toml::binary_write_reversed_consumer::binary_write_reversed_consumer::2"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-write-subtraction-consumer/Zom.toml::binary_write_subtraction_consumer::binary_write_subtraction_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/binary-write-multiply-consumer/Zom.toml::binary_write_multiply_consumer::binary_write_multiply_consumer::9"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-binary-write-consumer/Zom.toml::nested_binary_write_consumer::nested_binary_write_consumer::4"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multi-compound-assign-consumer/Zom.toml::multi_compound_assign_consumer::multi_compound_assign_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-increment-consumer/Zom.toml::postfix_increment_consumer::postfix_increment_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-decrement-consumer/Zom.toml::postfix_decrement_consumer::postfix_decrement_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-increment-consumer/Zom.toml::prefix_increment_consumer::prefix_increment_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-decrement-consumer/Zom.toml::prefix_decrement_consumer::prefix_decrement_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-return-increment-consumer/Zom.toml::prefix_return_increment_consumer::prefix_return_increment_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-return-decrement-consumer/Zom.toml::prefix_return_decrement_consumer::prefix_return_decrement_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-let-increment-consumer/Zom.toml::prefix_let_increment_consumer::prefix_let_increment_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/prefix-let-decrement-consumer/Zom.toml::prefix_let_decrement_consumer::prefix_let_decrement_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-return-increment-consumer/Zom.toml::postfix_return_increment_consumer::postfix_return_increment_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-return-decrement-consumer/Zom.toml::postfix_return_decrement_consumer::postfix_return_decrement_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-let-increment-consumer/Zom.toml::postfix_let_increment_consumer::postfix_let_increment_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/postfix-let-decrement-consumer/Zom.toml::postfix_let_decrement_consumer::postfix_let_decrement_consumer::40"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/primitive-unary-logical-not-consumer/Zom.toml::primitive_unary_logical_not_consumer::primitive_unary_logical_not_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/primitive-unary-unary-plus-consumer/Zom.toml::primitive_unary_unary_plus_consumer::primitive_unary_unary_plus_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/primitive-unary-neg-consumer/Zom.toml::primitive_unary_neg_consumer::primitive_unary_neg_consumer::215"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/primitive-unary-bit-not-consumer/Zom.toml::primitive_unary_bit_not_consumer::primitive_unary_bit_not_consumer::214"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-binary-add-consumer/Zom.toml::return_binary_add_consumer::return_binary_add_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-binary-mul-consumer/Zom.toml::return_binary_mul_consumer::return_binary_mul_consumer::80"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-binary-commuted-consumer/Zom.toml::return_binary_commuted_consumer::return_binary_commuted_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-binary-same-local-consumer/Zom.toml::return_binary_same_local_consumer::return_binary_same_local_consumer::10"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/sequential-local-binary-return-consumer/Zom.toml::sequential_local_binary_return_consumer::sequential_local_binary_return_consumer::43"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/sequential-local-comparison-return-consumer/Zom.toml::sequential_local_comparison_return_consumer::sequential_local_comparison_return_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-binary-return-consumer/Zom.toml::nested_binary_return_consumer::nested_binary_return_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/struct-field-binary-return-consumer/Zom.toml::struct_field_binary_return_consumer::struct_field_binary_return_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/boolean-literal-return-consumer/Zom.toml::boolean_literal_return_consumer::boolean_literal_return_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-folded-add-consumer/Zom.toml::return_folded_add_consumer::return_folded_add_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/unannotated-literal-fold-consumer/Zom.toml::unannotated_literal_fold_consumer::unannotated_literal_fold_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/negative-literal-fold-consumer/Zom.toml::negative_literal_fold_consumer::negative_literal_fold_consumer::255"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/return-folded-negative-consumer/Zom.toml::return_folded_negative_consumer::return_folded_negative_consumer::216"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mut-diamond-overwrite-consumer/Zom.toml::mut_diamond_overwrite_consumer::mut_diamond_overwrite_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mut-diamond-overwrite-local-condition-consumer/Zom.toml::mut_diamond_overwrite_local_condition_consumer::mut_diamond_overwrite_local_condition_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-return-consumer/Zom.toml::string_return_consumer::string_return_consumer::0"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/for-loop-consumer/Zom.toml::for_loop_consumer::for_loop_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/do-while-consumer/Zom.toml::do_while_consumer::do_while_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/while-comparison-consumer/Zom.toml::while_comparison_consumer::while_comparison_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/for-loop-accumulator-consumer/Zom.toml::for_loop_accumulator_consumer::for_loop_accumulator_consumer::45"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/if-guarded-break-consumer/Zom.toml::if_guarded_break_consumer::if_guarded_break_consumer::10"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/for-loop-multi-write-consumer/Zom.toml::for_loop_multi_write_consumer::for_loop_multi_write_consumer::10"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/for-loop-break-consumer/Zom.toml::for_loop_break_consumer::for_loop_break_consumer::0"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/for-loop-continue-consumer/Zom.toml::for_loop_continue_consumer::for_loop_continue_consumer::45"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/for-in-loop-accumulator-consumer/Zom.toml::for_in_loop_accumulator_consumer::for_in_loop_accumulator_consumer::6"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-loops-consumer/Zom.toml::nested_loops_consumer::nested_loops_consumer::9"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/labeled-break-consumer/Zom.toml::labeled_break_consumer::labeled_break_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/labeled-continue-consumer/Zom.toml::labeled_continue_consumer::labeled_continue_consumer::3"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-erase-consumer/Zom.toml::dyn_erase_consumer::dyn_erase_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-drop-consumer/Zom.toml::dyn_drop_consumer::dyn_drop_consumer::48"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-live-erase-consumer/Zom.toml::dyn_live_erase_consumer::dyn_live_erase_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-stored-erase-consumer/Zom.toml::dyn_stored_erase_consumer::dyn_stored_erase_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/existential-call-result-consumer/Zom.toml::existential_call_result_consumer::existential_call_result_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-field-access-consumer/Zom.toml::dyn_field_access_consumer::dyn_field_access_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_markers::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_associated::53"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_generic_narrow::17"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_generic_wide::29"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_inherited::67"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/extended-dyn-consumer/Zom.toml::extended_dyn_consumer::extended_dyn_derived::73"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_same_principal::31"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_local::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_chain::43"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_generic::17"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-upcast-consumer/Zom.toml::dyn_upcast_consumer::dyn_upcast_polymorphic::47"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_reassign::29"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_conditional::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_identity_return::37"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_extended::53"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dyn-mutable-consumer/Zom.toml::dyn_mutable_consumer::dyn_mutable_upcast::59"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-bool-consumer/Zom.toml::match_bool_consumer::match_bool_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-expr-consumer/Zom.toml::match_expr_consumer::match_expr_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-expr-multi-arm-consumer/Zom.toml::match_expr_multi_arm_consumer::match_expr_multi_arm_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-default-consumer/Zom.toml::match_default_consumer::match_default_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/int-patterns-2arm-consumer/Zom.toml::int_patterns_2arm_consumer::int_patterns_2arm_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-int-3arm-consumer/Zom.toml::match_int_3arm_consumer::match_int_3arm_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/match-guards-consumer/Zom.toml::match_guards_consumer::match_guards_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-value-consumer/Zom.toml::enum_value_consumer::enum_value_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-discriminants-consumer/Zom.toml::enum_discriminants_consumer::enum_discriminants_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-explicit-match-consumer/Zom.toml::enum_explicit_match_consumer::enum_explicit_match_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/imported-enum-value-consumer/Zom.toml::imported_enum_value_consumer::imported_enum_value_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/imported-enum-match-consumer/Zom.toml::imported_enum_match_consumer::imported_enum_match_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-match-tuple-destructure-3arm-consumer/Zom.toml::enum_match_tuple_destructure_3arm_consumer::enum_match_tuple_destructure_3arm_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-tuple-variants-consumer/Zom.toml::enum_tuple_variants_consumer::enum_tuple_variants_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-match-2variant-consumer/Zom.toml::enum_match_2variant_consumer::enum_match_2variant_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-match-3arm-consumer/Zom.toml::enum_match_3arm_consumer::enum_match_3arm_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/devirtualization-consumer/Zom.toml::devirtualization_consumer::devirtualization_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/devirt-two-impl-consumer/Zom.toml::devirt_two_impl_consumer::devirt_two_impl_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/devirt-multi-call-consumer/Zom.toml::devirt_multi_call_consumer::devirt_multi_call_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/concrete-impl-call-consumer/Zom.toml::concrete_impl_call_consumer::concrete_impl_call_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/concrete-impl-precedence-consumer/Zom.toml::concrete_impl_precedence_consumer::concrete_impl_precedence_consumer::7"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/enum-methods-consumer/Zom.toml::enum_methods_consumer::enum_methods_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-ops-consumer/Zom.toml::string_ops_consumer::string_ops_consumer::5"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-ops-consumer/Zom.toml::float_ops_consumer::float_ops_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-compare-consumer/Zom.toml::float_compare_consumer::float_compare_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-nan-inequality-consumer/Zom.toml::float_nan_inequality_consumer::float_nan_inequality_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/unsigned-integer-ops-consumer/Zom.toml::unsigned_integer_ops_consumer::unsigned_compare::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/unsigned-integer-ops-consumer/Zom.toml::unsigned_integer_ops_consumer::unsigned_division::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/unsigned-integer-ops-consumer/Zom.toml::unsigned_integer_ops_consumer::unsigned_remainder::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-arith-cond-consumer/Zom.toml::float_arith_cond_consumer::float_arith_cond_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/float-cast-fold-consumer/Zom.toml::float_cast_fold_consumer::float_cast_fold_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-concat-consumer/Zom.toml::string_concat_consumer::string_concat_consumer::0"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-concat-let-consumer/Zom.toml::string_concat_let_consumer::string_concat_let_consumer::0"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/conditional-local-arm-consumer/Zom.toml::conditional_local_arm_consumer::conditional_local_arm_consumer::5"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-unsafe-consumer/Zom.toml::nested_unsafe_consumer::nested_unsafe_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/error-unwrap-consumer/Zom.toml::error_unwrap_consumer::error_unwrap_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/error-unwrap-argument-consumer/Zom.toml::error_unwrap_argument_consumer::error_unwrap_argument_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/destructor-empty-consumer/Zom.toml::destructor_empty_consumer::destructor_empty_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/destructor-void-let-body-consumer/Zom.toml::destructor_void_let_body_consumer::destructor_void_let_body_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/destructor-multi-let-body-consumer/Zom.toml::destructor_multi_let_body_consumer::destructor_multi_let_body_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/destructor-field-write-consumer/Zom.toml::destructor_field_write_consumer::destructor_field_write_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/destructor-method-call-consumer/Zom.toml::destructor_method_call_consumer::destructor_method_call_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/logical-ops-let-consumer/Zom.toml::logical_ops_let_consumer::logical_ops_let_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/bool-local-conditional-consumer/Zom.toml::bool_local_conditional_consumer::bool_local_conditional_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/bool-local-ref-conditional-consumer/Zom.toml::bool_local_ref_conditional_consumer::bool_local_ref_conditional_consumer::7"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/logical-and-return-consumer/Zom.toml::logical_and_return_consumer::logical_and_return_consumer::0"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/logical-or-return-consumer/Zom.toml::logical_or_return_consumer::logical_or_return_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/type-alias-return-consumer/Zom.toml::type_alias_return_consumer::type_alias_return_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/array-literal-index/Zom.toml::array_literal_index::array_literal_index::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/array-element-write-consumer/Zom.toml::array_element_write_consumer::array_element_write_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-unsigned-divide-consumer/Zom.toml::composed_unsigned_divide_consumer::composed_unsigned_divide_consumer::2"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-unsigned-divide-consumer/Zom.toml::composed_unsigned_divide_consumer::composed_unsigned_remainder::3"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-unsigned-divide-consumer/Zom.toml::composed_unsigned_divide_consumer::composed_unsigned_comparison::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-array-loop-consumer/Zom.toml::composed_array_loop_consumer::composed_array_loop_consumer::3"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-array-loop-consumer/Zom.toml::composed_array_loop_consumer::composed_array_loop_entered::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-array-loop-consumer/Zom.toml::composed_array_loop_consumer::composed_array_do_while::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-loop-condition-consumer/Zom.toml::composed_loop_condition_consumer::composed_loop_condition_consumer::3"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-loop-condition-consumer/Zom.toml::composed_loop_condition_consumer::composed_loop_right_operand::4"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-nan-comparison-consumer/Zom.toml::composed_nan_comparison_consumer::composed_nan_comparison_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-value-conditional-consumer/Zom.toml::composed_value_conditional_consumer::composed_value_conditional_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-literal-conditional-consumer/Zom.toml::reject_literal_conditional_consumer::reject_literal_conditional_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-nonleaf-consumer/Zom.toml::reject_nonleaf_consumer::reject_nonleaf_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/reject-twocaller-consumer/Zom.toml::reject_twocaller_consumer::reject_twocaller_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/composed-array-branch-consumer/Zom.toml::composed_array_branch_consumer::composed_array_branch_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/tuple-destructure-consumer/Zom.toml::tuple_destructure_consumer::tuple_destructure_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/array-length-consumer/Zom.toml::array_length_consumer::array_length_consumer::3"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/string-length-consumer/Zom.toml::string_length_consumer::string_length_consumer::5"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/call-in-condition-consumer/Zom.toml::call_in_condition_consumer::call_in_condition_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mut-late-init-consumer/Zom.toml::mut_late_init_consumer::mut_late_init_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/mut-late-init-overwrite-consumer/Zom.toml::mut_late_init_overwrite_consumer::mut_late_init_overwrite_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/let-late-init-consumer/Zom.toml::let_late_init_consumer::let_late_init_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/definite-assignment-conditional-consumer/Zom.toml::definite_assignment_conditional_consumer::definite_assignment_conditional_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/early-return-consumer/Zom.toml::early_return_consumer::early_return_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/early-return-local-consumer/Zom.toml::early_return_local_consumer::early_return_local_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-binary-consumer/Zom.toml::nested_binary_consumer::nested_binary_consumer::23"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/leading-binding-write-consumer/Zom.toml::leading_binding_write_consumer::leading_binding_write_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/trailing-write-local-consumer/Zom.toml::trailing_write_local_consumer::trailing_write_local_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/logical-not-bool-consumer/Zom.toml::logical_not_bool_consumer::logical_not_bool_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/identity-cast-local-consumer/Zom.toml::identity_cast_local_consumer::identity_cast_local_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/dead-binding-literal-return-consumer/Zom.toml::dead_binding_literal_return_consumer::dead_binding_literal_return_consumer::2"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/write-binary-return-consumer/Zom.toml::write_binary_return_consumer::write_binary_return_consumer::5"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/nested-block-return-consumer/Zom.toml::nested_block_return_consumer::nested_block_return_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/task-spawn-consumer/Zom.toml::task_spawn_consumer::task_spawn_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/task-spawn-literal-consumer/Zom.toml::task_spawn_literal_consumer::task_spawn_literal_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/task-spawn-method-consumer/Zom.toml::task_spawn_method_consumer::task_spawn_method_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/scope-value-consumer/Zom.toml::scope_value_consumer::scope_value_consumer::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/scope-computed-value-consumer/Zom.toml::scope_computed_value_consumer::scope_computed_value_consumer::3"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/scope-call-initializer-consumer/Zom.toml::scope_call_initializer_consumer::scope_call_initializer_consumer::6"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/scope-statement-effect-consumer/Zom.toml::scope_statement_effect_consumer::scope_statement_effect_consumer::6"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/scope-nested-statement-consumer/Zom.toml::scope_nested_statement_consumer::scope_nested_statement_consumer::4"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/scope-mixed-position-consumer/Zom.toml::scope_mixed_position_consumer::scope_mixed_position_consumer::3"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/imported-type-import-consumer/Zom.toml::imported_type_import_consumer::imported_type_import_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::classify::22"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::skip_and_stop::24"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::labeled_loops::46"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::compose_calls::19"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::unit_and_init::23"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::aggregate_updates::26"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::indexed_updates::63"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/bounded-generics/Zom.toml::bounded_generics::infer_bound::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/bounded-generics/Zom.toml::bounded_generics::explicit_bound::7"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/bounded-generics/Zom.toml::bounded_generics::marker_bound::44"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/bounded-generics/Zom.toml::bounded_generics::mixed_bound::45"
      --run-case
      "${ZOM_COMPOSITE_RVALUES_MANIFEST}::composite_rvalues::nested_tuples::43"
      --run-case
      "${ZOM_COMPOSITE_RVALUES_MANIFEST}::composite_rvalues::runtime_enum::47"
      --run-case
      "${ZOM_COMPOSITE_RVALUES_MANIFEST}::composite_rvalues::enum_evaluation_order::27"
      --run-case
      "${ZOM_COMPOSITE_RVALUES_MANIFEST}::composite_rvalues::function_values::42"
      --run-case
      "${ZOM_COMPOSITE_RVALUES_MANIFEST}::composite_rvalues::combined::61"
      --run-case
      "${ZOM_MATCH_AND_ARRAYS_MANIFEST}::match_and_arrays::enum_arms::39"
      --run-case
      "${ZOM_MATCH_AND_ARRAYS_MANIFEST}::match_and_arrays::guarded_patterns::43"
      --run-case
      "${ZOM_MATCH_AND_ARRAYS_MANIFEST}::match_and_arrays::binding_ownership::42"
      --run-case
      "${ZOM_MATCH_AND_ARRAYS_MANIFEST}::match_and_arrays::runtime_array::73"
      --run-case
      "${ZOM_MATCH_AND_ARRAYS_MANIFEST}::match_and_arrays::array_loops::40"
      --run-case
      "${ZOM_MATCH_AND_ARRAYS_MANIFEST}::match_and_arrays::combined::49"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/recursive-control-flow/Zom.toml::recursive_control_flow::reject_for_in::1"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/constant-pow-consumer/Zom.toml::constant_pow_consumer::constant_pow_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/unit-zst-value-consumer/Zom.toml::unit_zst_value_consumer::unit_zst_value_consumer::41"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/unit-raising-entry-consumer/Zom.toml::unit_raising_entry_consumer::unit_raising_entry_consumer::0"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/empty-error-union-entry-consumer/Zom.toml::empty_error_union_entry_consumer::empty_error_union_entry_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multi-variant-enum-consumer/Zom.toml::multi_variant_enum_consumer::multi_variant_enum_consumer::42"
      --run-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/multi-variant-enum-drop-consumer/Zom.toml::multi_variant_enum_drop_consumer::multi_variant_enum_drop_consumer::42"
      --panic-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/error-panic/Zom.toml::error_panic::error_panic::main.zom"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/conditional-consumer/Zom.toml::conditional_consumer::conditional_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/definite-assignment-conditional-param-consumer/Zom.toml::definite_assignment_conditional_param_consumer::definite_assignment_conditional_param_consumer"
      --reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/conditional-arith-arm-consumer/Zom.toml::conditional_arith_arm_consumer::conditional_arith_arm_consumer"
      --target-reject-case
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/aggregate-consumer/Zom.toml::aggregate_consumer::aggregate_consumer"
      --signal-run)
  set_tests_properties(native-run-cli PROPERTIES LABELS "unittest;cli;llvm" TIMEOUT 1200)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(object-emission-cli)
    add_coverage_to_test(native-run-cli)
  endif()
endif()
if(ZOM_ENABLE_LLVM_BACKEND AND TARGET zom-runtime-assets)
  add_executable(native-backend-cli-test integration/native/backend-cli-test.cc)
  set_target_include_directories("${INCLUDE_DIRS}" native-backend-cli-test)
  target_link_libraries(native-backend-cli-test PRIVATE zc)
  add_test(
    NAME native-backend-cli
    COMMAND
      native-backend-cli-test
      "$<TARGET_FILE:zomc>"
      "${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/task-spawn-consumer/Zom.toml"
      "${CMAKE_COMMAND}" "${CMAKE_BINARY_DIR}" "${CMAKE_INSTALL_BINDIR}"
      "${CMAKE_INSTALL_LIBDIR}" "$<TARGET_FILE_NAME:zomc>"
      "${ZOM_RESOLVED_LLVM_TOOLS_BINARY_DIR}/llvm-readobj")
  set_tests_properties(native-backend-cli PROPERTIES LABELS "integration;cli;llvm;install" TIMEOUT 180)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(native-backend-cli)
  endif()
endif()
add_test(
  NAME milestone3a-diagnostics-cli
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-milestone3a-diagnostics.py"
    --zomc
    "$<TARGET_FILE:zomc>"
    --jobs
    2)
set_tests_properties(milestone3a-diagnostics-cli
                     PROPERTIES LABELS "unittest;cli" PROCESSORS 2 TIMEOUT 300)
if(ZOM_ENABLE_COVERAGE)
  add_coverage_to_test(milestone3a-diagnostics-cli)
endif()

add_test(
  NAME milestone3b-diagnostics-cli
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-milestone3b-diagnostics.py"
    --zomc
    "$<TARGET_FILE:zomc>"
    --jobs
    2)
set_tests_properties(milestone3b-diagnostics-cli
                     PROPERTIES LABELS "unittest;cli" PROCESSORS 2 TIMEOUT 300)
if(ZOM_ENABLE_COVERAGE)
  add_coverage_to_test(milestone3b-diagnostics-cli)
endif()

add_test(
  NAME milestone4a-diagnostics-cli
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-milestone4a-diagnostics.py"
    --zomc
    "$<TARGET_FILE:zomc>"
    --jobs
    2)
set_tests_properties(milestone4a-diagnostics-cli
                     PROPERTIES LABELS "unittest;cli" PROCESSORS 2 TIMEOUT 600)
if(ZOM_ENABLE_COVERAGE)
  add_coverage_to_test(milestone4a-diagnostics-cli)
endif()

add_test(
  NAME package-workspace-build
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-package-compile.py"
    --zomc
    "$<TARGET_FILE:zomc>")
set_tests_properties(package-workspace-build
                     PROPERTIES LABELS "integration;package;cli" TIMEOUT 300)

add_test(
  NAME debugger-helper-syntax
  COMMAND
    ${Python3_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-debugger-helpers.py")
set_tests_properties(debugger-helper-syntax PROPERTIES LABELS "unittest;debugger" TIMEOUT 120)

find_program(ZOM_GDB_EXECUTABLE NAMES gdb)
if(ZOM_GDB_EXECUTABLE)
  add_test(
    NAME gdb-helper
    COMMAND
      "${ZOM_GDB_EXECUTABLE}"
      --batch
      -ex "source ${CMAKE_SOURCE_DIR}/tools/debuggers/gdb/zomlang_gdb.py"
      -ex "help zomkind"
      -ex "help zominfo")
  set_tests_properties(gdb-helper PROPERTIES LABELS "unittest;debugger;gdb" TIMEOUT 120)
endif()

find_program(ZOM_LLDB_EXECUTABLE NAMES lldb)
if(ZOM_LLDB_EXECUTABLE)
  add_test(
    NAME lldb-helper
    COMMAND
      "${ZOM_LLDB_EXECUTABLE}"
      --batch
      -o "command script import ${CMAKE_SOURCE_DIR}/tools/debuggers/lldb/zomlang_lldb.py"
      -o "help zomkind"
      -o "help zominfo")
  set_tests_properties(lldb-helper PROPERTIES LABELS "unittest;debugger;lldb" TIMEOUT 120)
endif()

add_test(
  NAME core-source-install-layout
  COMMAND
    "${CMAKE_COMMAND}"
    "-DZOM_BINARY_DIR=${CMAKE_BINARY_DIR}"
    "-DZOM_PYTHON=${Python3_EXECUTABLE}"
    "-DZOM_SOURCE_ROOT=${CMAKE_SOURCE_DIR}"
    "-DZOM_TEST_PREFIX=${CMAKE_BINARY_DIR}/test-prefixes/core-source-install-layout"
    "-DZOMC_FILE_NAME=$<TARGET_FILE_NAME:zomc>"
    "-DZOM_INSTALL_BINDIR=${CMAKE_INSTALL_BINDIR}"
    "-DZOM_INSTALL_LIBDIR=${CMAKE_INSTALL_LIBDIR}"
    "-DZOM_EXPECT_RUNTIME_ENTRY=$<TARGET_EXISTS:zom-runtime-entry>"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/verify-core-source-install.cmake")
set_tests_properties(
  core-source-install-layout
  PROPERTIES LABELS "integration;core;install" RUN_SERIAL TRUE TIMEOUT 120)
add_test(
  NAME core-library-install-consumer
  COMMAND
    "${CMAKE_COMMAND}"
    "-DZOM_BINARY_DIR=${CMAKE_BINARY_DIR}"
    "-DZOM_SOURCE_ROOT=${CMAKE_SOURCE_DIR}"
    "-DZOM_TEST_PREFIX=${CMAKE_BINARY_DIR}/test-prefixes/core-library-install-consumer"
    "-DZOMC_FILE_NAME=$<TARGET_FILE_NAME:zomc>"
    "-DZOM_CONSUMER_MANIFEST=${CMAKE_CURRENT_SOURCE_DIR}/integration/core-library/installed-consumer/Zom.toml"
    -P
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/verify-core-library-install-consumer.cmake")
set_tests_properties(
  core-library-install-consumer
  PROPERTIES LABELS "integration;core;install" RUN_SERIAL TRUE TIMEOUT 120)
if(ZOM_ENABLE_COVERAGE)
  add_coverage_to_test(package-invocation-cli)
  add_coverage_to_test(format-cli)
  add_coverage_to_test(lsp-cli)
  add_coverage_to_test(native-execution-cli)
  add_coverage_to_test(package-workspace-build)
  add_coverage_to_test(core-library-install-consumer)
endif()

# RFC 0016 -- LLVM discovery-gate configure fixtures. Drives the real gate
# module (cmake/utils/llvm.cmake) through an isolated harness for the positive
# and every configure-negative case, asserting the stable repository-owned
# failure identifiers. The negative cases synthesize self-contained fake LLVM
# installs and need only cmake + python; the positive/ambient cases require the
# provisioned LLVM, forwarded only when ZOM_ENABLE_LLVM_BACKEND is ON.
if(ZOM_ENABLE_LLVM_BACKEND AND DEFINED LLVM_DIR AND NOT "${LLVM_DIR}" STREQUAL "")
  set(ZOM_LLVM_GATE_REAL_DIR_ARG "--real-llvm-dir" "${LLVM_DIR}")
else()
  set(ZOM_LLVM_GATE_REAL_DIR_ARG "")
endif()
add_test(
  NAME llvm-discovery-gate
  COMMAND
    "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-llvm-discovery-gate.py"
    "--harness-dir"
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/llvm-discovery-gate"
    "--gate-module"
    "${CMAKE_SOURCE_DIR}/cmake/utils/llvm.cmake"
    ${ZOM_LLVM_GATE_REAL_DIR_ARG})
set_tests_properties(
  llvm-discovery-gate
  PROPERTIES LABELS "integration;llvm;rfc0016" RUN_SERIAL TRUE TIMEOUT 300)

# Benchmarks - Frontend micro-benchmarks
add_subdirectory(benchmarks)

# Fuzzing - LibFuzzer targets for lexer and parser
add_subdirectory(fuzzing)

# Regression Tests - Tests for previously fixed bugs
add_subdirectory(regression)

# Custom test targets
add_custom_target(check-unit
  COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure -R "unit-"
  COMMENT "Running unit tests"
)

add_custom_target(check-integration
  COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure -R "integration-"
  COMMENT "Running integration tests"
)

add_custom_target(check-regression
  COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure -R "regression-"
  COMMENT "Running regression tests"
)

add_custom_target(check-all
  COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
  COMMENT "Running all tests"
)

# Add dependencies
add_dependencies(check-unit zomc)
add_dependencies(check-integration zomc)
add_dependencies(check-regression zomc)
add_dependencies(check-all zomc)
