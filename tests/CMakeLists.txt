foreach(suite IN ITEMS lexer parser sema contract frontend_robustness frontend_fuzz)
  add_executable(test_${suite} test_${suite}.cpp)
  target_link_libraries(test_${suite} PRIVATE nova_frontend)
  add_test(NAME ${suite} COMMAND test_${suite})
endforeach()

# ---------------------------------------------------------------------------
# Spec regression samples (规范附录 D 验收清单 + extended coverage).
# ---------------------------------------------------------------------------
set(NOVA_SAMPLES_DIR ${CMAKE_CURRENT_SOURCE_DIR}/nova)
add_executable(test_integration test_integration.cpp)
target_compile_definitions(test_integration PRIVATE
  NOVA_SAMPLES_DIR="${NOVA_SAMPLES_DIR}")
target_link_libraries(test_integration PRIVATE nova_frontend)
add_test(NAME integration COMMAND test_integration)
