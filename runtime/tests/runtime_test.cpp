// Runtime ABI tests: formatting, input, GC, borrow, scheduler, and trap paths.
#include "nvc/runtime/ABI.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

extern "C" {
void nova_runtime_collect();
bool nova_runtime_is_live(void*);
std::size_t nova_runtime_live_allocations();
std::size_t nova_runtime_heap_bytes();
std::size_t nova_runtime_last_collection_freed_bytes();
std::size_t nova_runtime_collection_count();
std::uint64_t nova_runtime_last_gc_pause_us();
std::uint64_t nova_runtime_total_gc_pause_us();
void nova_runtime_set_gc_threshold(std::size_t);
void nova_runtime_reset();
}

namespace {
using nova::runtime::v1::Argument;
using nova::runtime::v1::Array;
using nova::runtime::v1::Borrow;
using nova::runtime::v1::Scope;
using nova::runtime::v1::Shape;
using nova::runtime::v1::String;
using nova::runtime::v1::Task;

int failures = 0;
void expect(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

Argument string_arg(const char* text) {
  Argument arg{};
  arg.kind = 5;
  arg.value.string = {text, static_cast<std::int64_t>(std::strlen(text))};
  return arg;
}

Argument string_arg(const char* data, std::int64_t length) {
  Argument arg{};
  arg.kind = 5;
  arg.value.string = {data, length};
  return arg;
}

Argument int_arg(std::int32_t value) {
  Argument arg{};
  arg.kind = 3;
  arg.value.integer = value;
  return arg;
}

Argument bool_arg(bool value) {
  Argument arg{};
  arg.kind = 1;
  arg.value.boolean = value;
  return arg;
}

Argument char_arg(char value) {
  Argument arg{};
  arg.kind = 2;
  arg.value.character = static_cast<std::uint8_t>(value);
  return arg;
}

Argument float_arg(double value) {
  Argument arg{};
  arg.kind = 4;
  arg.value.floating = value;
  return arg;
}

std::string as_string(String value) {
  return std::string(value.data ? value.data : "", static_cast<std::size_t>(value.length));
}

void set_env(const char* name, const char* value) {
#if defined(_WIN32)
  _putenv_s(name, value);
#else
  if (value && *value) setenv(name, value, 1);
  else unsetenv(name);
#endif
}

void test_format() {
  set_env("NOVA_FLOAT_FORMAT", "");
  Argument all[6] = {string_arg("{} {} {} {} {}"), int_arg(-5), bool_arg(false), char_arg('Z'),
                     float_arg(1.5), string_arg("ok")};
  expect(as_string(__nova_rt_v1_format(all, 6)) == "-5 false Z 1.500000 ok",
         "format all argument kinds");

  Argument escaped[2] = {string_arg("{{{}}}"), int_arg(42)};
  expect(as_string(__nova_rt_v1_format(escaped, 2)) == "{42}", "format brace escape");

  Argument float_arg_pair[2] = {string_arg("{}"), float_arg(1.5)};
  set_env("NOVA_FLOAT_FORMAT", "shortest");
  expect(as_string(__nova_rt_v1_format(float_arg_pair, 2)) == "1.5",
         "format float shortest policy");
  set_env("NOVA_FLOAT_FORMAT", "");

  const char bytes[] = {'a', '\0', 'b'};
  Argument nul[2] = {string_arg("{}"), string_arg(bytes, 3)};
  const auto nul_result = __nova_rt_v1_format(nul, 2);
  expect(nul_result.length == 3 && std::memcmp(nul_result.data, bytes, 3) == 0,
         "format preserves embedded NUL");

  std::string long_text(4096, 'x');
  Argument long_args[2] = {string_arg("{}"), string_arg(long_text.c_str())};
  expect(as_string(__nova_rt_v1_format(long_args, 2)) == long_text,
         "format long string");

  expect(as_string(__nova_rt_v1_format(nullptr, 0)).empty(), "format empty argument list");
}

void test_input() {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto path = std::filesystem::temp_directory_path() /
                    ("nova-runtime-input-" + std::to_string(stamp) + ".txt");
  const std::string name = path.string();
  FILE* input = std::fopen(name.c_str(), "w");
  expect(input != nullptr, "temp input file");
  if (!input) return;
  std::fputs("true A +123 -2.5 hello\n42 1.5 \"hello world\"\n", input);
  std::fclose(input);
  if (!std::freopen(name.c_str(), "r", stdin)) {
    expect(false, "redirect stdin");
    std::remove(name.c_str());
    return;
  }

  bool boolean = false;
  char character = 0;
  std::int32_t integer = 0;
  double floating = 0.0;
  String text{};
  __nova_rt_v1_input(1, &boolean);
  __nova_rt_v1_input(2, &character);
  __nova_rt_v1_input(3, &integer);
  __nova_rt_v1_input(4, &floating);
  __nova_rt_v1_input(5, &text);

  expect(boolean, "input bool");
  expect(character == 'A', "input char");
  expect(integer == 123, "input int with leading plus");
  expect(floating == -2.5, "input float");
  expect(as_string(text) == "hello", "input string");

  std::int32_t second_int = 0;
  double second_float = 0.0;
  String quoted{};
  __nova_rt_v1_input(3, &second_int);
  __nova_rt_v1_input(4, &second_float);
  __nova_rt_v1_input(5, &quoted);
  expect(second_int == 42, "input across line boundary");
  expect(second_float == 1.5, "input float across line boundary");
  expect(as_string(quoted) == "hello world", "input quoted string with spaces");

  // Keep stdin open: trap tests may freopen it in a child. The temp file is
  // removed best-effort; on Windows an open file cannot be removed.
  std::remove(name.c_str());
}

void test_gc_basic() {
  nova_runtime_reset();
  void* token = __nova_rt_v1_roots_enter();
  void* live = __nova_rt_v1_allocate(16, 8, nullptr, 0, 0, 1);
  void* root = live;
  __nova_rt_v1_root_slot(token, &root, 1);
  void* garbage = __nova_rt_v1_allocate(16, 8, nullptr, 0, 0, 1);
  const std::size_t before = nova_runtime_heap_bytes();
  const std::size_t collections = nova_runtime_collection_count();
  nova_runtime_collect();
  expect(nova_runtime_is_live(live), "GC keeps rooted allocation");
  expect(!nova_runtime_is_live(garbage), "GC frees unrooted allocation");
  expect(nova_runtime_heap_bytes() < before, "GC reduces heap bytes");
  expect(nova_runtime_last_collection_freed_bytes() >= 16, "GC reports freed bytes");
  expect(nova_runtime_collection_count() == collections + 1, "GC collection count");
  expect(nova_runtime_last_gc_pause_us() < 1000000, "GC pause metric is bounded");
  expect(nova_runtime_total_gc_pause_us() >= nova_runtime_last_gc_pause_us(),
         "GC total pause metric");
  __nova_rt_v1_roots_leave(token);
  nova_runtime_reset();
}

void test_gc_string_array_roots() {
  nova_runtime_reset();
  void* token = __nova_rt_v1_roots_enter();

  void* string_data = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  String string_root{static_cast<const char*>(string_data), 0};
  __nova_rt_v1_root_slot(token, &string_root, 2);

  void* shape_data = __nova_rt_v1_allocate(sizeof(Shape) + 2 * sizeof(std::int64_t), 8,
                                           nullptr, 0, 0, 1);
  void* shape_root = shape_data;
  __nova_rt_v1_root_slot(token, &shape_root, 1);

  void* array_data = __nova_rt_v1_allocate(16, 8, nullptr, 0, 0, 1);
  Array array_root{array_data, static_cast<const Shape*>(shape_data)};
  __nova_rt_v1_root_slot(token, &array_root, 3);

  void* garbage = __nova_rt_v1_allocate(16, 8, nullptr, 0, 0, 1);
  nova_runtime_collect();
  expect(nova_runtime_is_live(string_data), "GC keeps kind=2 String data");
  expect(nova_runtime_is_live(array_data), "GC keeps kind=3 Array data");
  expect(nova_runtime_is_live(shape_data), "GC keeps kind=3 Array shape");
  expect(!nova_runtime_is_live(garbage), "GC frees unrelated allocation");
  __nova_rt_v1_roots_leave(token);
  nova_runtime_reset();
}

void test_gc_pointer_map() {
  nova_runtime_reset();
  void* token = __nova_rt_v1_roots_enter();
  void* child = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  void* child_root = child;
  __nova_rt_v1_root_slot(token, &child_root, 1);
  const std::uint64_t offsets[] = {0};
  void* parent = __nova_rt_v1_allocate(8, 8, offsets, 1, 0, 1);
  std::memcpy(parent, &child, sizeof(child));
  void* root = parent;
  __nova_rt_v1_root_slot(token, &root, 1);
  void* garbage = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  nova_runtime_collect();
  expect(nova_runtime_is_live(parent), "GC keeps pointer-map owner");
  expect(nova_runtime_is_live(child), "GC marks pointer-map field");
  expect(!nova_runtime_is_live(garbage), "GC frees unrelated pointer-map object");
  __nova_rt_v1_roots_leave(token);

  nova_runtime_collect();
  expect(!nova_runtime_is_live(parent), "GC frees unreachable pointer-map owner");
  expect(!nova_runtime_is_live(child), "GC frees unreachable pointer-map child");
  nova_runtime_reset();
}

void test_gc_stride_roots() {
  nova_runtime_reset();
  void* token = __nova_rt_v1_roots_enter();
  void* children[3] = {};
  void* child_roots[3] = {};
  for (int i = 0; i < 3; ++i) {
    children[i] = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
    child_roots[i] = children[i];
    __nova_rt_v1_root_slot(token, &child_roots[i], 1);
  }
  const std::uint64_t offsets[] = {0};
  void* array = __nova_rt_v1_allocate(24, 8, offsets, 1, 8, 3);
  std::memcpy(array, children, sizeof(children));
  void* root = array;
  __nova_rt_v1_root_slot(token, &root, 1);
  nova_runtime_collect();
  for (void* child : children) expect(nova_runtime_is_live(child), "GC marks stride/repeat field");
  __nova_rt_v1_roots_leave(token);
  nova_runtime_reset();
}

void test_gc_nested_roots() {
  nova_runtime_reset();
  void* outer = __nova_rt_v1_roots_enter();
  void* first = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  __nova_rt_v1_root_slot(outer, &first, 1);
  void* inner = __nova_rt_v1_roots_enter();
  void* second = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  __nova_rt_v1_root_slot(inner, &second, 1);
  nova_runtime_collect();
  expect(nova_runtime_is_live(first), "GC keeps outer root token");
  expect(nova_runtime_is_live(second), "GC keeps inner root token");
  __nova_rt_v1_roots_leave(outer);
  nova_runtime_collect();
  expect(!nova_runtime_is_live(first), "GC releases outer token root");
  expect(nova_runtime_is_live(second), "GC keeps inner token root");
  __nova_rt_v1_roots_leave(inner);
  nova_runtime_reset();
}

void test_gc_task_and_borrow() {
  nova_runtime_reset();

  const std::uint64_t task_offsets[] = {0};
  Task* task = __nova_rt_v1_task_create(nullptr, 24, 16, 4, 0, task_offsets, 1);
  void* from_task = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  std::memcpy(__nova_rt_v1_task_frame(task), &from_task, sizeof(from_task));
  void* garbage = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  nova_runtime_collect();
  expect(nova_runtime_is_live(from_task), "GC marks task frame pointer map");
  expect(!nova_runtime_is_live(garbage), "GC frees unrelated task-frame garbage");
  nova_runtime_reset();

  void* borrow_token = __nova_rt_v1_roots_enter();
  void* borrowed = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  __nova_rt_v1_root_slot(borrow_token, &borrowed, 1);
  void* borrowed_child = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  std::memcpy(borrowed, &borrowed_child, sizeof(borrowed_child));
  Borrow* cell = __nova_rt_v1_borrow_create(borrowed, nullptr, 0, nullptr, 8, 1, 0, nullptr);
  expect(cell != nullptr, "borrow cell created");
  __nova_rt_v1_roots_leave(borrow_token);
  void* garbage2 = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  nova_runtime_collect();
  expect(nova_runtime_is_live(borrowed_child), "GC marks BorrowCell copy");
  expect(!nova_runtime_is_live(garbage2), "GC frees unrelated borrow garbage");
  nova_runtime_reset();

  // String view descriptor: only the data word is a pointer. A fake second
  // word must not be retained as if it were an array shape pointer.
  void* view_token = __nova_rt_v1_roots_enter();
  void* view_data = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  __nova_rt_v1_root_slot(view_token, &view_data, 1);
  void* fake_pointer = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  unsigned char view_descriptor[16]{};
  std::memcpy(view_descriptor, &view_data, sizeof(view_data));
  std::memcpy(view_descriptor + sizeof(view_data), &fake_pointer, sizeof(fake_pointer));
  Borrow* view_cell =
      __nova_rt_v1_borrow_create(view_descriptor, nullptr, 5, nullptr, 16, 1, 0, nullptr);
  expect(view_cell != nullptr, "string view borrow cell");
  __nova_rt_v1_roots_leave(view_token);
  nova_runtime_collect();
  expect(nova_runtime_is_live(view_data), "GC marks string view data");
  expect(!nova_runtime_is_live(fake_pointer), "GC does not mark string view length as pointer");
  nova_runtime_reset();

  // Precise result metadata: kind=2 (String) marks data, not the length word.
  Task* result_task = __nova_rt_v1_task_create(nullptr, 32, 16, 16, 0, nullptr, 0);
  __nova_rt_v1_task_set_result_kind(result_task, 2);
  void* from_result = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  auto* result_frame = static_cast<unsigned char*>(__nova_rt_v1_task_frame(result_task)) + 16;
  std::memcpy(result_frame, &from_result, sizeof(from_result));
  void* fake_length = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  std::memcpy(result_frame + sizeof(from_result), &fake_length, sizeof(fake_length));
  nova_runtime_collect();
  expect(nova_runtime_is_live(from_result), "GC marks task result data");
  expect(!nova_runtime_is_live(fake_length), "GC does not mark task string length word");
  nova_runtime_reset();

  // kind=0 (value/none) must not scan the result word as a pointer.
  Task* value_task = __nova_rt_v1_task_create(nullptr, 24, 16, 8, 0, nullptr, 0);
  __nova_rt_v1_task_set_result_kind(value_task, 0);
  void* fake_value_pointer = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  std::memcpy(static_cast<unsigned char*>(__nova_rt_v1_task_frame(value_task)) + 16,
              &fake_value_pointer, sizeof(fake_value_pointer));
  nova_runtime_collect();
  expect(!nova_runtime_is_live(fake_value_pointer), "GC does not scan value result as pointer");
  nova_runtime_reset();

  // kind=3 (Array) marks data and shape exactly.
  Task* array_task = __nova_rt_v1_task_create(nullptr, 32, 16, 16, 0, nullptr, 0);
  __nova_rt_v1_task_set_result_kind(array_task, 3);
  void* array_token = __nova_rt_v1_roots_enter();
  void* array_data = __nova_rt_v1_allocate(8, 8, nullptr, 0, 0, 1);
  __nova_rt_v1_root_slot(array_token, &array_data, 1);
  void* array_shape = __nova_rt_v1_allocate(16, 8, nullptr, 0, 0, 1);
  auto* array_frame = static_cast<unsigned char*>(__nova_rt_v1_task_frame(array_task)) + 16;
  std::memcpy(array_frame, &array_data, sizeof(array_data));
  std::memcpy(array_frame + sizeof(array_data), &array_shape, sizeof(array_shape));
  __nova_rt_v1_roots_leave(array_token);
  nova_runtime_collect();
  expect(nova_runtime_is_live(array_data), "GC marks task array data");
  expect(nova_runtime_is_live(array_shape), "GC marks task array shape");
  nova_runtime_reset();
}

void test_gc_bulk() {
  nova_runtime_reset();
  nova_runtime_set_gc_threshold(1u << 30);
  constexpr int count = 1000;
  for (int i = 0; i < count; ++i) {
    (void)__nova_rt_v1_allocate(64, 8, nullptr, 0, 0, 1);
  }
  const std::size_t before = nova_runtime_heap_bytes();
  expect(before >= static_cast<std::size_t>(count) * 64, "bulk heap accounting");
  nova_runtime_collect();
  expect(nova_runtime_heap_bytes() == 0, "bulk sweep releases all garbage");
  expect(nova_runtime_live_allocations() == 0, "bulk live allocations zero");
  expect(nova_runtime_last_collection_freed_bytes() >= static_cast<std::size_t>(count) * 64,
         "bulk freed bytes");
  expect(nova_runtime_last_gc_pause_us() < 1000000, "bulk GC pause under one second");
  nova_runtime_reset();
}

void test_gc_reclaim() {
  nova_runtime_reset();
  const std::size_t before = nova_runtime_heap_bytes();
  (void)__nova_rt_v1_allocate(128, 8, nullptr, 0, 0, 1);
  expect(nova_runtime_heap_bytes() >= before + 128, "heap accounting grows");
  nova_runtime_collect();
  expect(nova_runtime_heap_bytes() == 0, "heap accounting returns to zero");
  expect(nova_runtime_live_allocations() == 0, "no live allocations after sweep");
  nova_runtime_reset();
}

// ---------------------------------------------------------------------------
// Cooperative scheduler smoke tests.
// ---------------------------------------------------------------------------
Task* g_simple = nullptr;
void resume_simple(void* frame) {
  *reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(frame) + 16) = 42;
  __nova_rt_v1_task_complete(g_simple);
}

void test_scheduler_simple() {
  g_simple = __nova_rt_v1_task_create(resume_simple, 24, 16, 4, 0, nullptr, 0);
  expect(__nova_rt_v1_run_main(g_simple) == 42, "scheduler simple task result");
  g_simple = nullptr;
}

Task* g_await_a = nullptr;
Task* g_await_b = nullptr;
void resume_await_b(void* frame) {
  *reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(frame) + 16) = 7;
  __nova_rt_v1_task_complete(g_await_b);
}
void resume_await_a(void* frame) {
  if (!__nova_rt_v1_task_poll(g_await_b, frame)) return;
  const auto value = *reinterpret_cast<std::int32_t*>(__nova_rt_v1_task_result(g_await_b));
  *reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(frame) + 16) = value;
  __nova_rt_v1_task_complete(g_await_a);
}
void test_scheduler_await() {
  g_await_b = __nova_rt_v1_task_create(resume_await_b, 24, 16, 4, 0, nullptr, 0);
  g_await_a = __nova_rt_v1_task_create(resume_await_a, 24, 16, 4, 0, nullptr, 0);
  expect(__nova_rt_v1_run_main(g_await_a) == 7, "scheduler await result");
  g_await_a = nullptr;
  g_await_b = nullptr;
}

Task* g_scope_parent = nullptr;
Task* g_scope_child = nullptr;
Scope* g_scope = nullptr;
void resume_scope_child(void* frame) {
  *reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(frame) + 16) = 5;
  __nova_rt_v1_task_complete(g_scope_child);
}
void resume_scope_parent(void* frame) {
  if (!__nova_rt_v1_scope_close(g_scope, frame)) return;
  *reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(frame) + 16) = 5;
  __nova_rt_v1_task_complete(g_scope_parent);
}
void test_scheduler_scope() {
  g_scope_parent = __nova_rt_v1_task_create(resume_scope_parent, 24, 16, 4, 0, nullptr, 0);
  g_scope = __nova_rt_v1_scope_enter(g_scope_parent);
  g_scope_child = __nova_rt_v1_task_create(resume_scope_child, 24, 16, 4, 0, nullptr, 0);
  __nova_rt_v1_scope_register(g_scope, g_scope_child, 0);
  expect(__nova_rt_v1_run_main(g_scope_parent) == 5, "scheduler structured scope result");
  g_scope_parent = nullptr;
  g_scope_child = nullptr;
  g_scope = nullptr;
}

Task* g_stream = nullptr;
Task* g_stream_consumer = nullptr;
int g_stream_calls = 0;
void resume_stream(void* frame) {
  if (g_stream_calls++ == 0) {
    *reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(frame) + 16) = 9;
    __nova_rt_v1_stream_publish(g_stream);
  } else {
    __nova_rt_v1_stream_complete(g_stream);
  }
}
void resume_stream_consumer(void* frame) {
  if (!__nova_rt_v1_stream_poll(g_stream, frame)) return;
  if (__nova_rt_v1_stream_has_value(g_stream)) {
    const auto value = *reinterpret_cast<std::int32_t*>(__nova_rt_v1_stream_value(g_stream));
    __nova_rt_v1_stream_consume(g_stream);
    *reinterpret_cast<std::int32_t*>(static_cast<unsigned char*>(frame) + 16) = value;
  }
  __nova_rt_v1_task_complete(g_stream_consumer);
}
void test_scheduler_stream() {
  g_stream_calls = 0;
  g_stream = __nova_rt_v1_task_create(resume_stream, 24, 16, 4, 1, nullptr, 0);
  g_stream_consumer =
      __nova_rt_v1_task_create(resume_stream_consumer, 24, 16, 4, 0, nullptr, 0);
  expect(__nova_rt_v1_run_main(g_stream_consumer) == 9, "scheduler stream result");
  g_stream = nullptr;
  g_stream_consumer = nullptr;
}

// ---------------------------------------------------------------------------
// Trap paths: run in a child so _Exit(134) can be observed.
// ---------------------------------------------------------------------------
#if !defined(_WIN32)
bool expect_exit(void (*body)(), int expected) {
  const pid_t pid = fork();
  if (pid == 0) {
    std::freopen("/dev/null", "w", stderr);
    body();
    std::_Exit(0);
  }
  if (pid < 0) return false;
  int status = 0;
  if (waitpid(pid, &status, 0) != pid) return false;
  return WIFEXITED(status) && WEXITSTATUS(status) == expected;
}

bool expect_trap(void (*body)()) { return expect_exit(body, 134); }

void trap_format_too_few() {
  Argument args[1] = {string_arg("{}")};
  __nova_rt_v1_format(args, 1);
}
void trap_format_too_many() {
  Argument args[2] = {string_arg("no placeholder"), int_arg(1)};
  __nova_rt_v1_format(args, 2);
}
void trap_format_unmatched() {
  Argument args[1] = {string_arg("{")};
  __nova_rt_v1_format(args, 1);
}
void trap_input_eof() {
  std::freopen("/dev/null", "r", stdin);
  std::int32_t value = 0;
  __nova_rt_v1_input(3, &value);
}
void trap_borrow_dangling() {
  std::int32_t value = 1;
  void* region = __nova_rt_v1_region_enter(nullptr);
  __nova_rt_v1_region_bind(region, &value);
  Borrow* cell = __nova_rt_v1_borrow_create(&value, &value, 0, region, 0, 0, 0, nullptr);
  __nova_rt_v1_region_leave(region);
  String file{};
  __nova_rt_v1_borrow_address(cell, file, 1, 1, 1, 1);
}
void trap_invalid_root_kind() {
  void* token = __nova_rt_v1_roots_enter();
  std::int32_t value = 0;
  __nova_rt_v1_root_slot(token, &value, 99);
}
void trap_format_bad_kind() {
  Argument args[2] = {string_arg("{}"), Argument{}};
  __nova_rt_v1_format(args, 2);
}
void trap_input_invalid() {
  FILE* file = std::tmpfile();
  if (!file) std::_Exit(0);
  std::fputs("abc", file);
  std::rewind(file);
  dup2(fileno(file), fileno(stdin));
  std::int32_t value = 0;
  __nova_rt_v1_input(3, &value);
}
void trap_exit_low8() { __nova_exit(300); }
void test_traps() {
  expect(expect_trap(trap_format_too_few), "trap: format too few arguments");
  expect(expect_trap(trap_format_too_many), "trap: format too many arguments");
  expect(expect_trap(trap_format_unmatched), "trap: format unmatched brace");
  expect(expect_trap(trap_format_bad_kind), "trap: format bad argument kind");
  expect(expect_trap(trap_input_eof), "trap: input EOF");
  expect(expect_trap(trap_input_invalid), "trap: invalid input");
  expect(expect_trap(trap_borrow_dangling), "trap: dangling borrow");
  expect(expect_trap(trap_invalid_root_kind), "trap: invalid GC root kind");
  expect(expect_exit(trap_exit_low8, 44), "exit: low 8 bits");
}
#else
void test_traps() { std::fprintf(stderr, "trap tests skipped on Windows\n"); }
#endif

} // namespace

int main() {
  test_format();
  test_input();
  test_gc_basic();
  test_gc_string_array_roots();
  test_gc_pointer_map();
  test_gc_stride_roots();
  test_gc_nested_roots();
  test_gc_task_and_borrow();
  test_gc_bulk();
  test_gc_reclaim();
  test_scheduler_simple();
  test_scheduler_await();
  test_scheduler_scope();
  test_scheduler_stream();
  test_traps();
  nova_runtime_reset();
  if (failures) {
    std::fprintf(stderr, "%d runtime test(s) failed\n", failures);
    return 1;
  }
  std::printf("runtime tests passed\n");
  return 0;
}
