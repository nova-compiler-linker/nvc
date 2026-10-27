#pragma once
// Nova Runtime v1 bridge for the explicitly selected 64-bit little-endian ABI.
// This header is shared with Runtime implementers; no compiler/LLVM dependency.
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace nova::runtime::v1 {
inline constexpr std::uint32_t abi_version=1;
struct String { const char* data; std::int64_t length; };
struct Shape { std::int64_t rank, total; }; // followed by rank i64 dimensions
struct Array { void* data; const Shape* shape; };
struct Task;
struct Scope;
struct Borrow;
using Resume=void(*)(void* frame);
struct FrameHeader { std::uint32_t state, reserved; Task* task; };
struct VTableHeader { String class_name; String(*to_string)(void* self); };
union ArgumentValue { std::uint64_t words[2]; bool boolean; std::uint8_t character; std::int32_t integer; double floating; String string; void* object; };
struct Argument { std::int32_t kind, flags; ArgumentValue value; };
// Argument kind: void=0 (invalid argument), bool=1, char=2, int=3, float=4,
// string=5. Class hooks/fallback names are resolved by the middle-end first.
static_assert(sizeof(void*)==8 && sizeof(String)==16 && sizeof(Array)==16);
static_assert(sizeof(FrameHeader)==16 && offsetof(FrameHeader,task)==8);
static_assert(sizeof(VTableHeader)==24 && offsetof(VTableHeader,to_string)==16);
static_assert(sizeof(Argument)==24 && offsetof(Argument,value)==8);
static_assert(std::is_standard_layout<String>::value && std::is_standard_layout<Argument>::value);
}

#ifndef NOVA_RUNTIME_NAME
#define NOVA_RUNTIME_NAME(name) __nova_rt_v1_##name
#endif
extern "C" {
// Fifth-chapter symbol bridge. Message includes semantic NOVA-R code, full
// source coordinates and function. Neither trap nor exit may return or unwind.
[[noreturn]] void __nova_trap(std::int32_t code,const nova::runtime::v1::String* file,
                             std::int32_t line,nova::runtime::v1::String message);
[[noreturn]] void __nova_exit(std::int32_t status);
void* NOVA_RUNTIME_NAME(roots_enter)();
void NOVA_RUNTIME_NAME(roots_leave)(void* token);
// kind 1=pointer/interior pointer, 2=String, 3=Array. Slot stays valid until leave.
void NOVA_RUNTIME_NAME(root_slot)(void* token,void* slot,std::int32_t kind);
// Zero-filled, non-moving storage. Offsets are little-endian u64 byte offsets
// of pointer fields, repeated at stride*k for k in [0,repeat).
void* NOVA_RUNTIME_NAME(allocate)(std::int64_t size,std::int32_t alignment,const void* offsets,
                                 std::int32_t offset_count,std::int64_t stride,std::int64_t repeat);
void* NOVA_RUNTIME_NAME(region_enter)(void* parent);
void NOVA_RUNTIME_NAME(region_bind)(void* region,void* slot);
void NOVA_RUNTIME_NAME(region_leave)(void* region);
nova::runtime::v1::Borrow* NOVA_RUNTIME_NAME(borrow_create)(void* address,void* owner,
    std::int32_t origin,void* region,std::int32_t copy_bytes,std::int32_t copy_flags,
    std::int32_t referent_kind,nova::runtime::v1::Borrow* parent);
void* NOVA_RUNTIME_NAME(borrow_address)(nova::runtime::v1::Borrow* borrow,nova::runtime::v1::String file,
    std::int32_t line,std::int32_t column,std::int32_t end_line,std::int32_t end_column);
nova::runtime::v1::Task* NOVA_RUNTIME_NAME(task_create)(nova::runtime::v1::Resume resume,
    std::int64_t frame_size,std::int64_t result_offset,std::int32_t result_size,
    std::int32_t generator,const void* gc_offsets,std::int32_t gc_count);
void* NOVA_RUNTIME_NAME(task_frame)(nova::runtime::v1::Task* task);
// Optional precise result metadata. kind: 0=value/none, 1=class handle,
// 2=string, 3=array. Without a call the runtime uses shape/range-aware
// scanning of the result slot for compatibility with older lowering.
void NOVA_RUNTIME_NAME(task_set_result_kind)(nova::runtime::v1::Task* task,std::int32_t kind);
void NOVA_RUNTIME_NAME(task_start)(nova::runtime::v1::Task* task);
bool NOVA_RUNTIME_NAME(task_poll)(nova::runtime::v1::Task* task,void* waiting_frame);
void* NOVA_RUNTIME_NAME(task_result)(nova::runtime::v1::Task* task);
void NOVA_RUNTIME_NAME(task_complete)(nova::runtime::v1::Task* task);
nova::runtime::v1::Scope* NOVA_RUNTIME_NAME(scope_enter)(nova::runtime::v1::Task* owner);
void NOVA_RUNTIME_NAME(scope_register)(nova::runtime::v1::Scope* scope,nova::runtime::v1::Task* task,std::int32_t generator);
void NOVA_RUNTIME_NAME(scope_prepare_close)(nova::runtime::v1::Scope* scope);
bool NOVA_RUNTIME_NAME(scope_close)(nova::runtime::v1::Scope* scope,void* waiting_frame);
void NOVA_RUNTIME_NAME(stream_publish)(nova::runtime::v1::Task* stream);
void NOVA_RUNTIME_NAME(stream_complete)(nova::runtime::v1::Task* stream);
bool NOVA_RUNTIME_NAME(stream_abandoned)(nova::runtime::v1::Task* stream);
bool NOVA_RUNTIME_NAME(stream_poll)(nova::runtime::v1::Task* stream,void* waiting_frame);
bool NOVA_RUNTIME_NAME(stream_has_value)(nova::runtime::v1::Task* stream);
void* NOVA_RUNTIME_NAME(stream_value)(nova::runtime::v1::Task* stream);
void NOVA_RUNTIME_NAME(stream_consume)(nova::runtime::v1::Task* stream);
bool NOVA_RUNTIME_NAME(stream_abandon)(nova::runtime::v1::Task* stream,void* waiting_frame);
std::int32_t NOVA_RUNTIME_NAME(run_main)(nova::runtime::v1::Task* main);
nova::runtime::v1::String NOVA_RUNTIME_NAME(format)(const nova::runtime::v1::Argument* args,std::int32_t count);
void NOVA_RUNTIME_NAME(write)(const nova::runtime::v1::Argument* args,std::int32_t count,std::int32_t newline);
void NOVA_RUNTIME_NAME(input)(std::int32_t kind,void* destination);
}
