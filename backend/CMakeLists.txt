cmake_minimum_required(VERSION 3.20)
project(nova_llvm_backend VERSION 0.2.0 LANGUAGES CXX)

# Shared LLVM-18 linking avoids optional static LLVM development dependencies.
find_program(LLVM_CONFIG_EXECUTABLE NAMES llvm-config-18 REQUIRED)
execute_process(COMMAND "${LLVM_CONFIG_EXECUTABLE}" --version
                OUTPUT_VARIABLE LLVM_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY)
if(NOT LLVM_VERSION MATCHES "^18[.]")
  message(FATAL_ERROR "Nova backend requires LLVM 18; found ${LLVM_VERSION}")
endif()
execute_process(COMMAND "${LLVM_CONFIG_EXECUTABLE}" --targets-built
                OUTPUT_VARIABLE LLVM_BUILT_TARGETS OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY)
if(NOT " ${LLVM_BUILT_TARGETS} " MATCHES " X86 ")
  message(FATAL_ERROR "Nova backend requires an LLVM 18 build containing X86")
endif()
execute_process(COMMAND "${LLVM_CONFIG_EXECUTABLE}" --includedir
                OUTPUT_VARIABLE LLVM_INCLUDE_DIR OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${LLVM_CONFIG_EXECUTABLE}" --libdir
                OUTPUT_VARIABLE LLVM_LIBRARY_DIR OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY)
find_library(LLVM_SHARED_LIBRARY NAMES LLVM-18 LLVM
             HINTS "${LLVM_LIBRARY_DIR}" REQUIRED)
message(STATUS "LLVM ${LLVM_VERSION}: ${LLVM_SHARED_LIBRARY}")

# The reusable in-process API is independent of CLI parsing.
add_library(nova_backend_codegen STATIC
  src/CodeGen.cpp
  src/native/Native.cpp
  src/native/MachineIR.cpp
  src/native/RegisterAllocator.cpp
  src/native/FrameLayout.cpp)
target_compile_features(nova_backend_codegen PUBLIC cxx_std_17)
target_include_directories(nova_backend_codegen
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(nova_backend_codegen SYSTEM PUBLIC "${LLVM_INCLUDE_DIR}")
target_link_libraries(nova_backend_codegen PUBLIC "${LLVM_SHARED_LIBRARY}")

add_executable(nova-llvm-backend src/main.cpp)
target_link_libraries(nova-llvm-backend PRIVATE nova_backend_codegen)
add_executable(nova-native-backend src/main.cpp)
target_compile_definitions(nova-native-backend PRIVATE NOVA_DEFAULT_NATIVE)
target_link_libraries(nova-native-backend PRIVATE nova_backend_codegen)

include(CTest)
if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME nova-backend-native
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native.py
            $<TARGET_FILE:nova-native-backend> $<TARGET_FILE:nova-llvm-backend>)
  add_test(NAME nova-backend-handoff
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_handoff.py"
            $<TARGET_FILE:nova-native-backend> $<TARGET_FILE:nova-llvm-backend>)
  set_tests_properties(nova-backend-handoff PROPERTIES TIMEOUT 90)
  set(NVC_NATIVE_TEST_RUNTIME "" CACHE FILEPATH
      "Path to a real nova_runtime archive for standalone backend GC tests")
  if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" AND
      CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    foreach(_native_suite IN ITEMS contract differential pressure)
      add_test(NAME nova-backend-native-${_native_suite}
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_${_native_suite}.py"
                $<TARGET_FILE:nova-native-backend> $<TARGET_FILE:nova-llvm-backend>)
      set_tests_properties(nova-backend-native-${_native_suite}
        PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
    endforeach()
    add_test(NAME nova-backend-native-elf
      COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_elf.py"
              $<TARGET_FILE:nova-native-backend> "${CMAKE_CXX_COMPILER}")
    set_tests_properties(nova-backend-native-elf PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    if(TARGET nova_runtime)
      set(_native_test_runtime $<TARGET_FILE:nova_runtime>)
    elseif(NVC_NATIVE_TEST_RUNTIME)
      set(_native_test_runtime "${NVC_NATIVE_TEST_RUNTIME}")
    endif()
    if(_native_test_runtime)
      add_test(NAME nova-backend-native-gc
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_gc.py
                $<TARGET_FILE:nova-native-backend> $<TARGET_FILE:nova-llvm-backend>
                "${CMAKE_CXX_COMPILER}" "${_native_test_runtime}")
      set_tests_properties(nova-backend-native-gc PROPERTIES SKIP_RETURN_CODE 77)
    endif()
  endif()
  add_test(NAME nova-backend-smoke
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_backend.py
            $<TARGET_FILE:nova-llvm-backend>)
  add_test(NAME nova-backend-upstream-llvm18
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_upstream_llvm18.py
            $<TARGET_FILE:nova-llvm-backend>)
  add_test(NAME nova-backend-executable-ir
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_programs.py
            $<TARGET_FILE:nova-llvm-backend>)

  add_test(NAME nova-backend-llc-differential
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_llc_differential.py
            $<TARGET_FILE:nova-llvm-backend>)

  add_executable(nova-backend-inprocess-example examples/inprocess.cpp)
  target_link_libraries(nova-backend-inprocess-example PRIVATE nova_backend_codegen)
  add_test(NAME nova-backend-inprocess-api
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_inprocess.py
            $<TARGET_FILE:nova-backend-inprocess-example>)
endif()
