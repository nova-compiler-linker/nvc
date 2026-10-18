# Select upstream Clang ahead of the Apple compiler shim on macOS.
# NVC_LLVM_ROOT can point to a different LLVM installation on any host.
set(_nvc_llvm_hints)
if(DEFINED ENV{NVC_LLVM_ROOT} AND NOT "$ENV{NVC_LLVM_ROOT}" STREQUAL "")
  list(APPEND _nvc_llvm_hints "$ENV{NVC_LLVM_ROOT}/bin")
endif()
list(APPEND _nvc_llvm_hints /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin)
find_program(NVC_CLANGXX NAMES clang++ HINTS ${_nvc_llvm_hints} REQUIRED)
set(CMAKE_CXX_COMPILER "${NVC_CLANGXX}" CACHE FILEPATH "Clang C++ compiler")
mark_as_advanced(NVC_CLANGXX)
