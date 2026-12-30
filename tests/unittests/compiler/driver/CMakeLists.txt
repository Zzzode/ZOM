add_ztest_unit_test(
  session-compiler-session-package-test session/compiler-session-package-test.cc
  LIBRARIES driver lir
  SHARDS 4)
add_ztest_unit_test(
  session-interface-alias-test session/interface-alias-test.cc
  LIBRARIES driver)

# Each session shard selects one complete translation unit by filename. The
# single-source line-range helper would skip cases in the other source files.
set(SESSION_TEST_SOURCES
    session/compiler-session-test.cc
    session/compiler-session-checker-test.cc
    session/compiler-session-closure-test.cc
    session/compiler-session-ownership-test.cc)
add_executable(session-compiler-session-test ${SESSION_TEST_SOURCES})
target_link_libraries(session-compiler-session-test PRIVATE ztest driver)
target_include_directories(session-compiler-session-test PRIVATE ${ZOM_ROOT}/libraries ${ZOM_ROOT})
target_compile_options(session-compiler-session-test PRIVATE -Wno-global-constructors)
if(ZOM_ENABLE_COVERAGE)
  add_test_to_coverage(session-compiler-session-test)
endif()

foreach(ZTEST_SHARD_INDEX RANGE 0 3)
  set_tests_properties(session-compiler-session-package-test-shard${ZTEST_SHARD_INDEX}
                       PROPERTIES TIMEOUT 600)
  list(GET SESSION_TEST_SOURCES ${ZTEST_SHARD_INDEX} SESSION_TEST_SOURCE)
  get_filename_component(SESSION_TEST_FILE "${SESSION_TEST_SOURCE}" NAME)
  set(SESSION_SHARD session-compiler-session-test-shard${ZTEST_SHARD_INDEX})
  add_test(NAME ${SESSION_SHARD} COMMAND session-compiler-session-test -f "${SESSION_TEST_FILE}")
  set_tests_properties(${SESSION_SHARD} PROPERTIES LABELS "unittest;session" TIMEOUT 900)
  if(ZOM_ENABLE_COVERAGE)
    add_coverage_to_test(${SESSION_SHARD})
  endif()
endforeach()
