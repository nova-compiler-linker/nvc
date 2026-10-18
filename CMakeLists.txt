cmake_minimum_required(VERSION 3.20)
project(nvc-frontend VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(NVC_ENABLE_WERROR "Treat warnings as errors" OFF)
option(NVC_BUILD_TESTS "Build unit and integration tests" ON)
option(NVC_ENABLE_SANITIZERS "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

add_compile_options(-Wall -Wextra -Wpedantic)
if(NVC_ENABLE_WERROR)
  add_compile_options(-Werror)
endif()
if(NVC_ENABLE_SANITIZERS)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# ---------------------------------------------------------------------------
# Core library: lexing, parsing, semantic analysis and contract emission.
# ---------------------------------------------------------------------------
add_library(nova_frontend STATIC
  src/Support/SourceManager.cpp
  src/Support/Diagnostic.cpp
  src/Lex/Lexer.cpp
  src/Ast/AstContext.cpp
  src/Ast/TypePool.cpp
  src/Parse/Parser.cpp
  src/Sema/Sema.cpp
  src/Sema/SemaExpr.cpp
  src/Sema/SemaCall.cpp
  src/Sema/SemaCheck.cpp
  src/Lower/Emitter.cpp
  src/Lower/EmitterWalk.cpp
  src/Lower/EmitterDecls.cpp
  src/Lower/ContractDump.cpp
  src/Frontend.cpp
)

target_include_directories(nova_frontend PUBLIC include)
target_compile_features(nova_frontend PUBLIC cxx_std_17)

# ---------------------------------------------------------------------------
# Driver executable.
# ---------------------------------------------------------------------------
add_executable(nvc-frontend src/tool/main.cpp)
target_link_libraries(nvc-frontend PRIVATE nova_frontend)

# ---------------------------------------------------------------------------
# Tests.
# ---------------------------------------------------------------------------
if(NVC_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
