cmake_minimum_required(VERSION 3.21)
project(nvc LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_compile_options("$<$<CONFIG:Debug>:-fno-omit-frame-pointer>")
elseif(CMAKE_TOOLCHAIN_FILE MATCHES "clang.cmake$")
  message(FATAL_ERROR "The Clang toolchain requires a Clang C++ compiler")
endif()

option(NVC_BUILD_FRONTEND "Build the Nova frontend" ON)
option(NVC_BUILD_MIDDLE "Build the independent Nova middle-end" ON)
option(NVC_BUILD_BACKEND "Build the LLVM 18 backend" OFF)
include(CTest)
if(NVC_BUILD_FRONTEND)
  include(cmake/frontend.cmake)
endif()

if(NVC_BUILD_MIDDLE)
add_library(nvc_ir STATIC lib/ir/IR.cpp lib/ir/Verifier.cpp lib/ir/Printer.cpp)
target_include_directories(nvc_ir PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(nvc_ir PUBLIC cxx_std_17)
set_target_properties(nvc_ir PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(nvc_ir PRIVATE /W4)
else()
  target_compile_options(nvc_ir PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(nvc-ir-demo tools/ir_demo.cpp)
target_link_libraries(nvc-ir-demo PRIVATE nvc_ir)

add_library(nvc_middle STATIC
  lib/middle/Dominators.cpp lib/middle/Mem2Reg.cpp lib/middle/PassManager.cpp
  lib/middle/DeadCode.cpp lib/middle/MemoryAnalysis.cpp lib/middle/MemoryOptimization.cpp
  lib/middle/PostDominators.cpp lib/middle/Loops.cpp lib/middle/LoopOptimization.cpp
  lib/middle/ScalarEvolution.cpp lib/middle/DependenceAnalysis.cpp lib/middle/ScalarOptimization.cpp
  lib/middle/CFGOptimization.cpp lib/middle/SCCP.cpp lib/middle/GVN.cpp lib/middle/CallGraph.cpp
  lib/middle/Interprocedural.cpp lib/middle/GlobalOptimization.cpp lib/middle/Utilities.cpp)
target_link_libraries(nvc_middle PUBLIC nvc_ir)
set_target_properties(nvc_middle PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(nvc_middle PRIVATE /W4)
else()
  target_compile_options(nvc_middle PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(nvc-mem2reg-demo tools/mem2reg_demo.cpp)
target_link_libraries(nvc-mem2reg-demo PRIVATE nvc_middle)
add_executable(nvc-pass-demo tools/pass_demo.cpp)
target_link_libraries(nvc-pass-demo PRIVATE nvc_middle)

add_subdirectory(diagnostics)
add_library(nvc_lowering STATIC lib/lowering/Lowering.cpp lib/lowering/Backend.cpp lib/lowering/Pipeline.cpp)
target_link_libraries(nvc_lowering PUBLIC nvc_middle nvc::diagnostics)
target_compile_features(nvc_lowering PUBLIC cxx_std_17)
if(NOT MSVC)
  target_compile_options(nvc_lowering PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_executable(nvc-lower-demo tools/lower_demo.cpp)
target_link_libraries(nvc-lower-demo PRIVATE nvc_lowering)

add_executable(nvc-middle-bench benchmarks/middle_bench.cpp)
target_link_libraries(nvc-middle-bench PRIVATE nvc_lowering)

option(NVC_ENABLE_DELIVERY_TESTS "Run external LLVM assembly, x86 codegen, and host behavior checks" OFF)
set(NVC_BACKEND_EXECUTABLE "" CACHE FILEPATH "Optional built LLVM-18 backend for delivery tests")
if(BUILD_TESTING)
  find_package(Python3 QUIET COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME middle.contract COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/lowering/check_contract.py" --demo $<TARGET_FILE:nvc-lower-demo>)
    set_tests_properties(middle.contract PROPERTIES TIMEOUT 30)
  endif()
  if(NVC_ENABLE_DELIVERY_TESTS)
    if(NOT Python3_Interpreter_FOUND)
      message(FATAL_ERROR "Delivery checks require Python 3")
    endif()
    get_filename_component(_nvc_compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(NVC_LLVM_AS NAMES llvm-as llvm-as-18 HINTS "${_nvc_compiler_bin}" REQUIRED)
    set(_nvc_backend_args)
    if(NVC_BACKEND_EXECUTABLE)
      list(APPEND _nvc_backend_args --backend "${NVC_BACKEND_EXECUTABLE}")
    endif()
    add_test(NAME middle.delivery COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/lowering/check_delivery.py"
      --generator $<TARGET_FILE:nvc-lowering-tests> --clang "${CMAKE_CXX_COMPILER}" --llvm-as "${NVC_LLVM_AS}" ${_nvc_backend_args})
    set_tests_properties(middle.delivery PROPERTIES TIMEOUT 240)
  endif()
  add_test(NAME middle.lower-demo COMMAND nvc-lower-demo)
  add_executable(nvc-lowering-tests tests/lowering/lowering_test.cpp)
  target_link_libraries(nvc-lowering-tests PRIVATE nvc_lowering nvc_middle)
  add_test(NAME middle.lowering COMMAND nvc-lowering-tests)
  set_tests_properties(middle.lowering PROPERTIES TIMEOUT 30)
  add_executable(nvc-ir-tests tests/middle/ir_test.cpp)
  target_link_libraries(nvc-ir-tests PRIVATE nvc_ir)
  add_test(NAME middle.ir COMMAND nvc-ir-tests)
  add_executable(nvc-pass-tests tests/middle/pass_test.cpp)
  target_link_libraries(nvc-pass-tests PRIVATE nvc_middle)
  add_test(NAME middle.passes COMMAND nvc-pass-tests)
  add_executable(nvc-optimization-tests tests/middle/optimization_test.cpp)
  target_link_libraries(nvc-optimization-tests PRIVATE nvc_middle)
  add_test(NAME middle.optimizations COMMAND nvc-optimization-tests)
  add_test(NAME middle.pipeline-demo COMMAND nvc-pass-demo)
  set_tests_properties(middle.ir middle.passes middle.optimizations middle.pipeline-demo PROPERTIES TIMEOUT 30)
  add_custom_target(check
    COMMAND "${CMAKE_CTEST_COMMAND}" --output-on-failure
    DEPENDS nvc-ir-tests nvc-pass-tests nvc-optimization-tests nvc-pass-demo
            nvc-diagnostics-tests nvc-diagnostics-middle-tests nvc-lowering-tests nvc-lower-demo
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    USES_TERMINAL)
endif()
endif() # NVC_BUILD_MIDDLE

set(NVC_BACKEND_SOURCE_DIR "" CACHE PATH "Optional unchanged checkout of the LLVM-18 backend directory")
if(NVC_BUILD_BACKEND AND NOT NVC_BACKEND_SOURCE_DIR)
  set(NVC_BACKEND_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/backend")
endif()
if(NVC_BUILD_BACKEND OR NVC_BACKEND_SOURCE_DIR)
  if(NOT EXISTS "${NVC_BACKEND_SOURCE_DIR}/include/nova/backend/CodeGen.h")
    message(FATAL_ERROR "NVC_BACKEND_SOURCE_DIR must point to the backend directory")
  endif()
  add_subdirectory("${NVC_BACKEND_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/backend")
endif()


if(TARGET check AND NVC_BUILD_FRONTEND AND BUILD_TESTING AND NVC_BUILD_TESTS)
  add_dependencies(check test_lexer test_parser test_sema test_contract
    test_frontend_robustness test_frontend_fuzz test_integration)
endif()
