add_ztest_unit_test(body-body-checker-test body/body-checker-test.cc LIBRARIES driver)
add_ztest_unit_test(body-borrows-test body/body-borrows-test.cc LIBRARIES driver)
add_ztest_unit_test(body-closures-test body/body-closures-test.cc LIBRARIES driver)
add_ztest_unit_test(
  body-control-flow-admission-test body/control-flow-admission-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  body-dyn-method-dispatch-test body/body-dyn-method-dispatch-test.cc
  LIBRARIES driver)
add_ztest_unit_test(body-dyn-upcast-test body/body-dyn-upcast-test.cc LIBRARIES driver)
add_ztest_unit_test(
  body-existential-erasure-test body/body-existential-erasure-test.cc
  LIBRARIES driver)
add_ztest_unit_test(body-function-values-test body/body-function-values-test.cc LIBRARIES driver)
add_ztest_unit_test(
  body-generic-nominal-instantiation-test body/generic-nominal-instantiation-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  body-generic-method-call-test body/generic-method-call-test.cc
  LIBRARIES driver lir)
add_ztest_unit_test(body-marker-proof-test body/marker-proof-test.cc LIBRARIES driver)
add_ztest_unit_test(
  body-marker-existential-proof-test body/marker-existential-proof-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  body-primitive-binary-operation-test body/primitive-binary-operation-test.cc
  LIBRARIES driver)
target_sources(
  body-primitive-binary-operation-test PRIVATE
  body/primitive-binary-dyn-erasure-test.cc)
add_ztest_unit_test(
  body-primitive-binary-diagnostics-test body/primitive-binary-body-diagnostics-test.cc
  LIBRARIES driver)
add_ztest_unit_test(body-error-flow-test body/error-flow-test.cc LIBRARIES driver)
add_ztest_unit_test(borrow-borrow-interface-test borrow/borrow-interface-test.cc LIBRARIES driver)
add_ztest_unit_test(
  diagnostics-checker-diagnostic-id-test diagnostics/checker-diagnostic-id-test.cc
  LIBRARIES checker)
add_ztest_unit_test(
  diagnostics-checker-diagnostic-projector-test diagnostics/checker-diagnostic-projector-test.cc
  LIBRARIES checker)
add_ztest_unit_test(
  diagnostics-checker-source-diagnostic-projector-test diagnostics/checker-source-diagnostic-projector-test.cc
  LIBRARIES driver)
add_ztest_unit_test(
  facts-associated-projection-test facts/associated-projection-test.cc
  LIBRARIES driver lir)
add_ztest_unit_test(facts-cross-module-facts-test facts/cross-module-facts-test.cc LIBRARIES checker)
add_ztest_unit_test(facts-dispatch-facts-test facts/dispatch-facts-test.cc LIBRARIES driver)
add_ztest_unit_test(
  facts-constant-evaluation-test facts/constant-evaluation-test.cc
  LIBRARIES driver)
# The signature-facts suite links five ztest translation units into one binary.
# The shared SHARDS helper only partitions its primary source file, so assign
# every ZC_TEST case across all five files to four uniform CTest shards with
# exact line filters; each shard runs each assigned case exactly once.
set(FACTS_SIGNATURE_TEST_SOURCES
  facts/signature-facts-test.cc
  facts/signature-facts-codec-test.cc
  facts/signature-facts-source-test.cc
  facts/signature-facts-verifier-test.cc
  facts/signature-record-decoder-test.cc)
set(FACTS_SIGNATURE_TEST_SHARDS 4)

function(facts_signature_test_case_lines SOURCE OUT_VAR)
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" -I -c [=[
import re
import sys

lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
for index, line in enumerate(lines):
    match = re.match(r"[ \t]*ZC_TEST[ \t]*\(", line)
    if not match:
        continue
    depth = 0
    in_string = False
    escape = False
    row = index
    column = match.end() - 1
    closing_row = None
    while row < len(lines) and closing_row is None:
        text = lines[row]
        while column < len(text):
            character = text[column]
            if in_string:
                if escape:
                    escape = False
                elif character == "\\":
                    escape = True
                elif character == '"':
                    in_string = False
            elif character == '"':
                in_string = True
            elif character == "(":
                depth += 1
            elif character == ")":
                depth -= 1
                if depth == 0:
                    closing_row = row
                    break
            column += 1
        row += 1
        column = 0
    if closing_row is None:
        raise SystemExit(f"unterminated ZC_TEST at line {index + 1}")
    print(closing_row + 1)
]=] "${CMAKE_CURRENT_SOURCE_DIR}/${SOURCE}"
    OUTPUT_VARIABLE CASE_LINES
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE CASE_RESULT)
  if(NOT CASE_RESULT EQUAL 0)
    message(FATAL_ERROR "failed to enumerate ZC_TEST cases in ${SOURCE}")
  endif()
  string(REPLACE "\n" ";" CASE_LINES "${CASE_LINES}")
  set(${OUT_VAR} "${CASE_LINES}" PARENT_SCOPE)
endfunction()

function(facts_signature_test_shard_filter SOURCE SHARD SHARD_COUNT OUT_VAR)
  facts_signature_test_case_lines("${SOURCE}" CASE_LINES)
  get_filename_component(BASENAME "${SOURCE}" NAME)
  set(FILTER_ARGS "")
  set(CASE_INDEX 0)
  foreach(CASE_LINE IN LISTS CASE_LINES)
    math(EXPR CASE_SHARD "${CASE_INDEX} % ${SHARD_COUNT}")
    if(CASE_SHARD EQUAL SHARD)
      list(APPEND FILTER_ARGS "-f" "${BASENAME}:${CASE_LINE}")
    endif()
    math(EXPR CASE_INDEX "${CASE_INDEX} + 1")
  endforeach()
  set(${OUT_VAR} "${FILTER_ARGS}" PARENT_SCOPE)
endfunction()

add_executable(facts-signature-facts-test ${FACTS_SIGNATURE_TEST_SOURCES})
target_link_libraries(facts-signature-facts-test PRIVATE ztest driver)
target_include_directories(facts-signature-facts-test PRIVATE
  ${ZOM_ROOT}/libraries
  ${ZOM_ROOT}
)
target_compile_options(facts-signature-facts-test PRIVATE -Wno-global-constructors)
if(ZOM_ENABLE_COVERAGE)
  add_test_to_coverage(facts-signature-facts-test)
endif()
math(EXPR FACTS_SIGNATURE_TEST_LAST_SHARD "${FACTS_SIGNATURE_TEST_SHARDS} - 1")
foreach(FACTS_SIGNATURE_TEST_SHARD RANGE 0 ${FACTS_SIGNATURE_TEST_LAST_SHARD})
  set(FACTS_SIGNATURE_TEST_FILTERS "")
  foreach(FACTS_SIGNATURE_TEST_SOURCE IN LISTS FACTS_SIGNATURE_TEST_SOURCES)
    facts_signature_test_shard_filter(
      "${FACTS_SIGNATURE_TEST_SOURCE}"
      ${FACTS_SIGNATURE_TEST_SHARD}
      ${FACTS_SIGNATURE_TEST_SHARDS}
      FACTS_SIGNATURE_TEST_FILTER)
    list(APPEND FACTS_SIGNATURE_TEST_FILTERS ${FACTS_SIGNATURE_TEST_FILTER})
  endforeach()
  set(FACTS_SIGNATURE_TEST_CTEST_NAME
      facts-signature-facts-test-shard${FACTS_SIGNATURE_TEST_SHARD})
  add_test(NAME ${FACTS_SIGNATURE_TEST_CTEST_NAME}
           COMMAND $<TARGET_FILE:facts-signature-facts-test>
                   ${FACTS_SIGNATURE_TEST_FILTERS})
  set_tests_properties(${FACTS_SIGNATURE_TEST_CTEST_NAME}
                       PROPERTIES LABELS "unittest;facts" TIMEOUT 900)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(${FACTS_SIGNATURE_TEST_CTEST_NAME})
  endif()
endforeach()
add_ztest_unit_test(
  facts-union-canonicalization-test facts/union-canonicalization-test.cc
  LIBRARIES driver)
add_ztest_unit_test(inference-checked-facts-test inference/checked-facts-test.cc LIBRARIES driver)
add_ztest_unit_test(
  inference-inference-recovery-context-test inference/inference-recovery-context-test.cc
  LIBRARIES driver)
add_ztest_unit_test(operator-kind-test operator-kind-test.cc LIBRARIES checker)
add_ztest_unit_test(semantic-type-data-test semantic-type-data-test.cc LIBRARIES type)
add_ztest_unit_test(semantic-type-key-test semantic-type-key-test.cc LIBRARIES type)
add_ztest_unit_test(semantic-type-store-test semantic-type-store-test.cc LIBRARIES type)

set_tests_properties(body-body-checker-test PROPERTIES TIMEOUT 180)
set_tests_properties(body-borrows-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-control-flow-admission-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-dyn-method-dispatch-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-dyn-upcast-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-existential-erasure-test PROPERTIES TIMEOUT 600)
set_tests_properties(inference-checked-facts-test PROPERTIES TIMEOUT 180)
set_tests_properties(facts-associated-projection-test PROPERTIES TIMEOUT 600)
set_tests_properties(facts-dispatch-facts-test PROPERTIES TIMEOUT 180)
set_tests_properties(facts-constant-evaluation-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-marker-proof-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-marker-existential-proof-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-primitive-binary-operation-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-primitive-binary-diagnostics-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-generic-nominal-instantiation-test PROPERTIES TIMEOUT 600)
set_tests_properties(body-generic-method-call-test PROPERTIES TIMEOUT 600)
