option(NVC_ENABLE_WERROR "Treat warnings as errors" OFF)
option(NVC_BUILD_TESTS "Build unit and integration tests" ON)
option(NVC_ENABLE_SANITIZERS "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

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

if(MSVC)
  target_compile_options(nova_frontend PRIVATE /W4)
  if(NVC_ENABLE_WERROR)
    target_compile_options(nova_frontend PRIVATE /WX)
  endif()
else()
  target_compile_options(nova_frontend PRIVATE -Wall -Wextra -Wpedantic)
  if(NVC_ENABLE_WERROR)
    target_compile_options(nova_frontend PRIVATE -Werror)
  endif()
endif()
if(NVC_ENABLE_SANITIZERS)
  target_compile_options(nova_frontend PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(nova_frontend PUBLIC -fsanitize=address,undefined)
endif()

# ---------------------------------------------------------------------------
# Driver executable.
# ---------------------------------------------------------------------------
add_executable(nvc-frontend src/tool/main.cpp)
target_link_libraries(nvc-frontend PRIVATE nova_frontend)

# ---------------------------------------------------------------------------
# Tests.
# ---------------------------------------------------------------------------
if(BUILD_TESTING AND NVC_BUILD_TESTS)
  add_subdirectory(tests)
endif()
