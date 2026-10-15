cmake_minimum_required(VERSION 3.20)
project(nova_llvm_backend VERSION 0.1.0 LANGUAGES CXX)

# Link LLVM's shared library. This avoids LLVM's optional static-library
# development dependencies being missing on minimal Linux installations.
find_program(LLVM_CONFIG_EXECUTABLE NAMES llvm-config-18 REQUIRED)
execute_process(COMMAND "${LLVM_CONFIG_EXECUTABLE}" --version
                OUTPUT_VARIABLE LLVM_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE
                COMMAND_ERROR_IS_FATAL ANY)
if(NOT LLVM_VERSION MATCHES "^18[.]")
  message(FATAL_ERROR "Nova backend v0.1 requires LLVM 18; found ${LLVM_VERSION}")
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

add_executable(nova-llvm-backend src/main.cpp)
target_compile_features(nova-llvm-backend PRIVATE cxx_std_17)
target_include_directories(nova-llvm-backend SYSTEM PRIVATE "${LLVM_INCLUDE_DIR}")
target_link_libraries(nova-llvm-backend PRIVATE "${LLVM_SHARED_LIBRARY}")

include(CTest)
if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME nova-backend-smoke
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_backend.py
            $<TARGET_FILE:nova-llvm-backend>)
  add_test(NAME nova-backend-upstream-llvm18
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_upstream_llvm18.py
            $<TARGET_FILE:nova-llvm-backend>)
  add_test(NAME nova-backend-executable-ir
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_programs.py
            $<TARGET_FILE:nova-llvm-backend>)
endif()
