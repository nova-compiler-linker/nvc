// Nova Runtime v1: non-moving mark-sweep GC, cooperative scheduler, borrow
// cells, and formatted I/O. This is the production-side implementation of the
// ABI declared in include/nvc/runtime/ABI.h. It is single-threaded by design.
#include "nvc/runtime/ABI.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#if defined(_MSC_VER)
#include <malloc.h>
#endif

namespace nova::runtime::v1 {
struct Borrow {
  void* address = nullptr;
  void* owner = nullptr;
  void* region = nullptr;
  Borrow* parent = nullptr;
  std::int32_t origin = 0;
  std::int32_t copy_flags = 0;
  std::int32_t copy_bytes = 0;
  std::vector<unsigned char> copy;
};

struct Scope {
  Task* owner = nullptr;
  std::vector<Task*> children;
  bool closing = false;
};

struct Task {
  Resume resume = nullptr;
  std::vector<unsigned char> frame;
  std::size_t result = 0;
  std::size_t result_size = 0;
  bool generator = false;
  bool done = false;
  bool buffered = false;
  bool abandoned = false;
  bool queued = false;
  bool started = false;
  Task* waiting_task = nullptr;
  Task* waiting_stream = nullptr;
  Scope* waiting_scope = nullptr;
  std::vector<std::uint64_t> gc_offsets;
  std::int32_t result_kind = -1; // -1: fallback shape scan; 0 value; 1 class; 2 string; 3 array
};
} // namespace nova::runtime::v1

using nova::runtime::v1::Argument;
using nova::runtime::v1::Array;
using nova::runtime::v1::Borrow;
using nova::runtime::v1::Resume;
using nova::runtime::v1::Scope;
using nova::runtime::v1::String;
using nova::runtime::v1::Task;

namespace {

// ---------------------------------------------------------------------------
// Scheduler and runtime-owned objects.
// ---------------------------------------------------------------------------
std::vector<std::unique_ptr<Task>> tasks;
std::vector<std::unique_ptr<Scope>> scopes;
std::deque<Task*> ready;
struct Region {
  bool active = true;
};
std::vector<std::unique_ptr<Region>> regions;
std::vector<std::unique_ptr<Borrow>> borrows;
std::vector<std::pair<void*, Region*>> bindings;
std::string input_line;
std::size_t input_offset = 0;

// ---------------------------------------------------------------------------
// GC roots and heap metadata.
// ---------------------------------------------------------------------------
struct RootSlot {
  void* slot;
  std::int32_t kind;
};
struct RootToken {
  std::vector<RootSlot> slots;
};
std::vector<RootToken*> root_tokens;

struct Allocation {
  void* base = nullptr;
  std::size_t size = 0;
  std::size_t alignment = 8;
  std::vector<std::uint64_t> offsets;
  std::int64_t stride = 0;
  std::int64_t repeat = 0;
  bool marked = false;
};

std::map<std::uintptr_t, Allocation*> allocations;
std::size_t heap_bytes = 0;
std::size_t last_freed_bytes = 0;
std::size_t collection_count = 0;
std::uint64_t last_gc_pause_us = 0;
std::uint64_t total_gc_pause_us = 0;

void* aligned_allocate(std::size_t alignment, std::size_t size) {
#if defined(_MSC_VER)
  return _aligned_malloc(size, alignment);
#else
  void* pointer = nullptr;
  if (posix_memalign(&pointer, alignment, size) != 0) return nullptr;
  return pointer;
#endif
}

void aligned_free(void* pointer) {
#if defined(_MSC_VER)
  _aligned_free(pointer);
#else
  std::free(pointer);
#endif
}
std::vector<Allocation*> mark_work;
bool collecting = false;
int gc_pause_depth = 0;

std::size_t initial_threshold() {
  const char* value = std::getenv("NOVA_GC_THRESHOLD");
  if (value && *value) {
    char* end = nullptr;
    unsigned long long parsed = std::strtoull(value, &end, 10);
    if (end != value) return std::max<std::size_t>(1, static_cast<std::size_t>(parsed));
  }
  return 4u * 1024u * 1024u;
}
bool gc_threshold_override = std::getenv("NOVA_GC_THRESHOLD") != nullptr;
std::size_t gc_threshold = initial_threshold();

struct GcPause {
  GcPause() { ++gc_pause_depth; }
  ~GcPause() { --gc_pause_depth; }
  GcPause(const GcPause&) = delete;
  GcPause& operator=(const GcPause&) = delete;
};

[[noreturn]] void fail(const char* message) {
  std::fflush(stdout);
  std::fprintf(stderr, "nova runtime: %s\n", message);
  std::_Exit(134);
}

void mark_pointer(std::uintptr_t raw);
void mark_allocation(Allocation* allocation);

void drain_marks() {
  while (!mark_work.empty()) {
    Allocation* allocation = mark_work.back();
    mark_work.pop_back();
    for (std::uint64_t offset : allocation->offsets) {
      for (std::int64_t k = 0; k < allocation->repeat; ++k) {
        if (allocation->stride != 0 &&
            (k > 0 && (allocation->stride > 0
                           ? allocation->stride > (std::numeric_limits<std::int64_t>::max() / k)
                           : allocation->stride < (std::numeric_limits<std::int64_t>::min() / k))))
          continue;
        const std::int64_t position = static_cast<std::int64_t>(offset) + allocation->stride * k;
        if (position < 0 || static_cast<std::size_t>(position) + sizeof(void*) > allocation->size)
          continue;
        std::uintptr_t pointer = 0;
        std::memcpy(&pointer, static_cast<unsigned char*>(allocation->base) + position,
                    sizeof(pointer));
        mark_pointer(pointer);
      }
    }
  }
}

void mark_allocation(Allocation* allocation) {
  if (!allocation || allocation->marked) return;
  allocation->marked = true;
  mark_work.push_back(allocation);
}

void mark_pointer(std::uintptr_t raw) {
  if (raw == 0) return;
  auto it = allocations.upper_bound(raw);
  if (it == allocations.begin()) return;
  --it;
  Allocation* allocation = it->second;
  const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(allocation->base);
  if (raw < base || raw >= base + allocation->size) return;
  mark_allocation(allocation);
}

void mark_string(const String& value) {
  if (value.length < 0) fail("negative string length in GC root");
  if (value.length > 0 && value.data == nullptr) fail("null string data in GC root");
  mark_pointer(reinterpret_cast<std::uintptr_t>(value.data));
}

void mark_array(const Array& value) {
  mark_pointer(reinterpret_cast<std::uintptr_t>(value.data));
  mark_pointer(reinterpret_cast<std::uintptr_t>(value.shape));
}

void mark_slot(const RootSlot& root) {
  if (!root.slot) return;
  if (root.kind == 1) {
    void* pointer = nullptr;
    std::memcpy(&pointer, root.slot, sizeof(pointer));
    mark_pointer(reinterpret_cast<std::uintptr_t>(pointer));
  } else if (root.kind == 2) {
    String value;
    std::memcpy(&value, root.slot, sizeof(value));
    mark_string(value);
  } else if (root.kind == 3) {
    Array value;
    std::memcpy(&value, root.slot, sizeof(value));
    mark_array(value);
  }
}

void mark_tasks() {
  for (const auto& task : tasks) {
    if (!task) continue;
    const auto& frame = task->frame;
    for (std::uint64_t offset : task->gc_offsets) {
      if (offset + sizeof(void*) > frame.size()) continue;
      std::uintptr_t pointer = 0;
      std::memcpy(&pointer, frame.data() + offset, sizeof(pointer));
      mark_pointer(pointer);
    }
    // Result slots: with precise result_kind, scan exactly the handle words.
    // Without metadata, use shape/range-aware scanning for compatibility.
    if (task->result_size > 0 && task->result + task->result_size <= frame.size()) {
      const auto read_word = [&](std::size_t offset) {
        std::uintptr_t pointer = 0;
        if (offset + sizeof(pointer) <= frame.size())
          std::memcpy(&pointer, frame.data() + offset, sizeof(pointer));
        return pointer;
      };
      const std::size_t end = task->result + task->result_size;
      if (task->result_kind == 0) {
        // value/none: no pointer words
      } else if (task->result_kind == 1) {
        mark_pointer(read_word(task->result));
      } else if (task->result_kind == 2) {
        // String: {data,length}; only data is a pointer.
        mark_pointer(read_word(task->result));
      } else if (task->result_kind == 3) {
        // Array: {data,shape}; both words are pointers.
        mark_pointer(read_word(task->result));
        mark_pointer(read_word(task->result + sizeof(void*)));
      } else {
        for (std::size_t offset = task->result;
             offset + sizeof(void*) <= end; offset += sizeof(void*)) {
          mark_pointer(read_word(offset));
        }
      }
    }
  }
}

void mark_borrow_copy(const Borrow& cell) {
  // A string view copy is a {data,length} descriptor (copy_flags=1,
  // copy_bytes=16, origin=View). Only the data word is a pointer; treating
  // the byte length as a pointer can retain unrelated objects.
  if (cell.copy_flags == 1 && cell.copy_bytes == 16 && cell.origin == 5) {
    if (cell.copy.size() >= sizeof(void*)) {
      std::uintptr_t pointer = 0;
      std::memcpy(&pointer, cell.copy.data(), sizeof(pointer));
      mark_pointer(pointer);
    }
    return;
  }
  for (std::size_t offset = 0; offset + sizeof(void*) <= cell.copy.size();
       offset += sizeof(void*)) {
    std::uintptr_t pointer = 0;
    std::memcpy(&pointer, cell.copy.data() + offset, sizeof(pointer));
    mark_pointer(pointer);
  }
}

void mark_borrows() {
  for (const auto& cell : borrows) {
    if (!cell) continue;
    mark_pointer(reinterpret_cast<std::uintptr_t>(cell->address));
    mark_pointer(reinterpret_cast<std::uintptr_t>(cell->owner));
    mark_borrow_copy(*cell);
    std::vector<const Borrow*> seen;
    for (Borrow* parent = cell->parent; parent; parent = parent->parent) {
      if (std::find(seen.begin(), seen.end(), parent) != seen.end()) break;
      seen.push_back(parent);
      mark_pointer(reinterpret_cast<std::uintptr_t>(parent->address));
      mark_pointer(reinterpret_cast<std::uintptr_t>(parent->owner));
      mark_borrow_copy(*parent);
    }
  }
}

void collect() {
  if (collecting) return;
  const auto started = std::chrono::steady_clock::now();
  collecting = true;
  mark_work.clear();

  for (RootToken* token : root_tokens) {
    if (!token) continue;
    for (const RootSlot& slot : token->slots) mark_slot(slot);
  }
  mark_tasks();
  mark_borrows();
  drain_marks();

  std::size_t freed = 0;
  for (auto it = allocations.begin(); it != allocations.end();) {
    Allocation* allocation = it->second;
    if (allocation->marked) {
      allocation->marked = false;
      ++it;
      continue;
    }
    freed += allocation->size;
    heap_bytes -= allocation->size;
    aligned_free(allocation->base);
    delete allocation;
    it = allocations.erase(it);
  }

  collecting = false;
  last_freed_bytes = freed;
  ++collection_count;
  const auto finished = std::chrono::steady_clock::now();
  last_gc_pause_us = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(finished - started).count());
  total_gc_pause_us += last_gc_pause_us;
  gc_threshold = gc_threshold_override
                     ? std::max<std::size_t>(1, initial_threshold())
                     : std::max<std::size_t>(64u * 1024u, heap_bytes * 2);
}

// ---------------------------------------------------------------------------
// Formatting and parsing helpers.
// ---------------------------------------------------------------------------
[[noreturn]] void format_error(const char* detail) {
  String file{nullptr, 0};
  const std::string text = std::string("NOVA-R-FORMAT: ") + detail;
  String message{text.data(), static_cast<std::int64_t>(text.size())};
  __nova_trap(2006, &file, 0, message);
}

[[noreturn]] void input_error(const char* detail) {
  String file{nullptr, 0};
  const std::string text = std::string("NOVA-R-INPUT: ") + detail;
  String message{text.data(), static_cast<std::int64_t>(text.size())};
  __nova_trap(2007, &file, 0, message);
}

std::string render_argument(const Argument& argument) {
  switch (argument.kind) {
    case 1:
      return argument.value.boolean ? "true" : "false";
    case 2:
      return std::string(1, static_cast<char>(argument.value.character));
    case 3:
      return std::to_string(argument.value.integer);
    case 4: {
      const char* policy = std::getenv("NOVA_FLOAT_FORMAT");
      if (policy && std::strcmp(policy, "shortest") == 0) {
        char buffer[64];
        const auto result =
            std::to_chars(buffer, buffer + sizeof(buffer), argument.value.floating);
        if (result.ec != std::errc()) format_error("cannot format float");
        return std::string(buffer, result.ptr);
      }
      char buffer[128];
      const int written = std::snprintf(buffer, sizeof(buffer), "%.6f", argument.value.floating);
      if (written < 0 || static_cast<std::size_t>(written) >= sizeof(buffer))
        format_error("cannot format float");
      return std::string(buffer, static_cast<std::size_t>(written));
    }
    case 5: {
      const String value = argument.value.string;
      if (value.length < 0) format_error("negative string length");
      if (value.length > 0 && value.data == nullptr) format_error("null string data");
      return std::string(value.data ? value.data : "", static_cast<std::size_t>(value.length));
    }
    default:
      format_error("unsupported argument kind");
  }
}

std::string render(const Argument* args, std::int32_t count) {
  if (count <= 0) return {};
  if (!args) format_error("null argument array");
  if (args[0].kind != 5) format_error("first argument must be a format string");
  const String format = args[0].value.string;
  if (format.length < 0 || (format.length > 0 && format.data == nullptr))
    format_error("invalid format string");
  const std::string_view text(format.data ? format.data : "", static_cast<std::size_t>(format.length));

  std::string out;
  out.reserve(text.size());
  std::int32_t next = 1;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '{') {
      if (i + 1 < text.size() && text[i + 1] == '{') {
        out.push_back('{');
        ++i;
        continue;
      }
      if (i + 1 < text.size() && text[i + 1] == '}') {
        if (next >= count) format_error("too few arguments");
        out += render_argument(args[next++]);
        ++i;
        continue;
      }
      format_error("unmatched '{'");
    }
    if (c == '}') {
      if (i + 1 < text.size() && text[i + 1] == '}') {
        out.push_back('}');
        ++i;
        continue;
      }
      format_error("unmatched '}'");
    }
    out.push_back(c);
  }
  if (next != count) format_error("too many arguments");
  return out;
}

String make_string(const std::string& text) {
  auto* data = static_cast<char*>(__nova_rt_v1_allocate(
      static_cast<std::int64_t>(text.size()), 1, nullptr, 0, 0, 1));
  if (!text.empty()) std::memcpy(data, text.data(), text.size());
  return {data, static_cast<std::int64_t>(text.size())};
}

bool fill_input_line() {
  input_line.clear();
  input_offset = 0;
  int c = 0;
  bool any = false;
  while ((c = std::fgetc(stdin)) != EOF) {
    any = true;
    if (c == '\n') break;
    input_line.push_back(static_cast<char>(c));
  }
  return any;
}

void skip_input_space() {
  for (;;) {
    while (input_offset < input_line.size() &&
           std::isspace(static_cast<unsigned char>(input_line[input_offset])))
      ++input_offset;
    if (input_offset < input_line.size()) return;
    if (!fill_input_line()) input_error("unexpected end of input");
  }
}

std::string read_token() {
  skip_input_space();
  if (input_line[input_offset] == '"') {
    ++input_offset;
    std::string token;
    bool closed = false;
    while (input_offset < input_line.size()) {
      const char c = input_line[input_offset++];
      if (c == '\\' && input_offset < input_line.size()) {
        const char escaped = input_line[input_offset++];
        switch (escaped) {
          case 'n': token.push_back('\n'); break;
          case 'r': token.push_back('\r'); break;
          case 't': token.push_back('\t'); break;
          case '\\': token.push_back('\\'); break;
          case '"': token.push_back('"'); break;
          default: token.push_back(escaped); break;
        }
      } else if (c == '"') {
        closed = true;
        break;
      } else {
        token.push_back(c);
      }
    }
    if (!closed) input_error("unterminated quoted string");
    return token;
  }
  std::string token;
  while (input_offset < input_line.size() &&
         !std::isspace(static_cast<unsigned char>(input_line[input_offset])))
    token.push_back(input_line[input_offset++]);
  return token;
}

void parse_bool(const std::string& token, void* destination) {
  bool value = false;
  if (token == "true" || token == "1") value = true;
  else if (token == "false" || token == "0") value = false;
  else input_error("expected true/false");
  const auto byte = static_cast<unsigned char>(value ? 1 : 0);
  std::memcpy(destination, &byte, 1);
}

void parse_char(const std::string& token, void* destination) {
  if (token.size() != 1) input_error("expected one character");
  const auto byte = static_cast<unsigned char>(token[0]);
  std::memcpy(destination, &byte, 1);
}

void parse_int(const std::string& token, void* destination) {
  std::int32_t value = 0;
  const char* begin = token.data();
  const char* end = token.data() + token.size();
  if (begin != end && *begin == '+') ++begin;
  if (begin == end) input_error("expected int");
  const auto result = std::from_chars(begin, end, value);
  if (result.ec != std::errc() || result.ptr != token.data() + token.size())
    input_error("expected int");
  std::memcpy(destination, &value, sizeof(value));
}

void parse_float(const std::string& token, void* destination) {
  char* end = nullptr;
  const double value = std::strtod(token.c_str(), &end);
  if (end != token.c_str() + token.size()) input_error("expected float");
  std::memcpy(destination, &value, sizeof(value));
}

void parse_string(const std::string& token, void* destination) {
  GcPause pause;
  const String value = make_string(token);
  std::memcpy(destination, &value, sizeof(value));
}

Task* task_for(void* frame) {
  for (auto& task : tasks) {
    if (task && task->frame.data() == frame) return task.get();
  }
  fail("resume frame does not belong to a runtime task");
}

bool scope_closed(Scope* scope) {
  if (!scope) return true;
  return std::all_of(scope->children.begin(), scope->children.end(),
                     [](Task* task) { return !task || task->done; });
}

void queue(Task* task) {
  if (!task || task->done || task->queued) return;
  task->queued = true;
  task->started = true;
  ready.push_back(task);
}

void abandon(Task* task) {
  if (!task || task->done) return;
  task->abandoned = true;
  task->buffered = false;
  task->waiting_task = nullptr;
  task->waiting_stream = nullptr;
  task->waiting_scope = nullptr;
  queue(task);
}

void prepare_scope(Scope* scope) {
  if (!scope) return;
  scope->closing = true;
  for (Task* task : scope->children) {
    if (!task) continue;
    if (task->generator) abandon(task);
    else if (!task->started) queue(task);
  }
}

void wake_waiters() {
  for (auto& candidate : tasks) {
    Task& task = *candidate;
    if (task.waiting_task && task.waiting_task->done) {
      task.waiting_task = nullptr;
      queue(&task);
    }
    if (task.waiting_stream && (task.waiting_stream->done || task.waiting_stream->buffered)) {
      task.waiting_stream = nullptr;
      queue(&task);
    }
    if (task.waiting_scope && scope_closed(task.waiting_scope)) {
      task.waiting_scope = nullptr;
      queue(&task);
    }
  }
}

void clear_runtime() {
  for (RootToken* token : root_tokens) delete token;
  root_tokens.clear();
  ready.clear();
  tasks.clear();
  scopes.clear();
  borrows.clear();
  regions.clear();
  bindings.clear();
  for (auto& entry : allocations) {
    aligned_free(entry.second->base);
    delete entry.second;
  }
  allocations.clear();
  mark_work.clear();
  collecting = false;
  heap_bytes = 0;
  last_freed_bytes = 0;
  collection_count = 0;
  last_gc_pause_us = 0;
  total_gc_pause_us = 0;
  input_line.clear();
  input_offset = 0;
  gc_threshold = initial_threshold();
}

} // namespace

extern "C" {

[[noreturn]] void __nova_trap(std::int32_t code, const String* file, std::int32_t line,
                             String message) {
  std::fflush(stdout);
  const char* file_data = file && file->data ? file->data : "";
  const int file_length = file && file->length > 0 ? static_cast<int>(file->length) : 0;
  const char* message_data = message.data ? message.data : "";
  const int message_length = message.length > 0 ? static_cast<int>(message.length) : 0;
  std::fprintf(stderr, "trap[%d]: %.*s at %.*s:%d\n", code, message_length, message_data,
               file_length, file_data, line);
  std::_Exit(134);
}

[[noreturn]] void __nova_exit(std::int32_t status) { std::_Exit(status & 255); }

void* __nova_rt_v1_roots_enter() {
  auto* token = new RootToken();
  root_tokens.push_back(token);
  return token;
}

void __nova_rt_v1_roots_leave(void* raw_token) {
  if (!raw_token) return;
  auto* token = static_cast<RootToken*>(raw_token);
  auto it = std::find(root_tokens.begin(), root_tokens.end(), token);
  if (it != root_tokens.end()) root_tokens.erase(it);
  delete token;
}

void __nova_rt_v1_root_slot(void* raw_token, void* slot, std::int32_t kind) {
  if (!raw_token || !slot) return;
  if (kind < 1 || kind > 3) fail("invalid GC root kind");
  static_cast<RootToken*>(raw_token)->slots.push_back({slot, kind});
}

void* __nova_rt_v1_allocate(std::int64_t bytes, std::int32_t alignment, const void* raw_offsets,
                           std::int32_t offset_count, std::int64_t stride,
                           std::int64_t repeat) {
  if (gc_pause_depth == 0 && heap_bytes >= gc_threshold) collect();

  const std::size_t size = static_cast<std::size_t>(std::max<std::int64_t>(1, bytes));
  std::size_t align = alignment > 0 ? static_cast<std::size_t>(alignment) : 8;
  if (align < sizeof(void*)) align = sizeof(void*);
  std::size_t power = sizeof(void*);
  while (power < align) {
    if (power > (std::numeric_limits<std::size_t>::max() / 2)) fail("allocation alignment overflow");
    power <<= 1;
  }
  align = power;
  const std::size_t rounded = ((size + align - 1) / align) * align;

  void* base = aligned_allocate(align, rounded);
  if (!base) fail("allocation failed");
  std::memset(base, 0, rounded);

  auto* allocation = new Allocation();
  allocation->base = base;
  allocation->size = size;
  allocation->alignment = align;
  allocation->stride = stride;
  allocation->repeat = std::max<std::int64_t>(0, repeat);
  if (raw_offsets && offset_count > 0) {
    const auto* offsets = static_cast<const std::uint64_t*>(raw_offsets);
    allocation->offsets.assign(offsets, offsets + offset_count);
  }
  allocations[reinterpret_cast<std::uintptr_t>(base)] = allocation;
  heap_bytes += size;
  return base;
}

void* __nova_rt_v1_region_enter(void*) {
  auto region = std::make_unique<Region>();
  Region* pointer = region.get();
  regions.push_back(std::move(region));
  return pointer;
}

void __nova_rt_v1_region_bind(void* raw_region, void* slot) {
  bindings.erase(std::remove_if(bindings.begin(), bindings.end(),
                                [&](const auto& binding) { return binding.first == slot; }),
                 bindings.end());
  bindings.push_back({slot, static_cast<Region*>(raw_region)});
}

void __nova_rt_v1_region_leave(void* raw_region) {
  if (raw_region) static_cast<Region*>(raw_region)->active = false;
}

Borrow* __nova_rt_v1_borrow_create(void* address, void* owner, std::int32_t origin,
                                  void* raw_region, std::int32_t copy_bytes,
                                  std::int32_t copy_flags, std::int32_t referent_kind,
                                  Borrow* parent) {
  auto cell = std::make_unique<Borrow>();
  cell->address = address;
  cell->owner = owner;
  cell->region = raw_region;
  cell->parent = parent;
  cell->origin = origin;
  cell->copy_flags = copy_flags;
  cell->copy_bytes = copy_bytes;
  (void)referent_kind;
  if (parent) {
    cell->region = nullptr;
  } else {
    for (const auto& binding : bindings) {
      if (binding.first == owner) cell->region = binding.second;
    }
  }
  if (copy_bytes > 0) {
    cell->copy.resize(static_cast<std::size_t>(copy_bytes));
    if (address) std::memcpy(cell->copy.data(), address, static_cast<std::size_t>(copy_bytes));
    cell->address = cell->copy.data();
    if (copy_flags == 2) cell->region = nullptr;
  }
  Borrow* pointer = cell.get();
  borrows.push_back(std::move(cell));
  return pointer;
}

void* __nova_rt_v1_borrow_address(Borrow* cell, String file, std::int32_t line, std::int32_t,
                                 std::int32_t, std::int32_t) {
  for (Borrow* value = cell; value; value = value->parent) {
    if (value->region && !static_cast<Region*>(value->region)->active) {
      const char* text = "NOVA-R-DANGLING-REFERENCE";
      __nova_trap(2005, &file, line, {text, static_cast<std::int64_t>(std::strlen(text))});
    }
  }
  return cell ? cell->address : nullptr;
}

Task* __nova_rt_v1_task_create(Resume resume, std::int64_t size, std::int64_t result,
                              std::int32_t result_size, std::int32_t generator,
                              const void* raw_gc_offsets, std::int32_t gc_count) {
  auto task = std::make_unique<Task>();
  task->resume = resume;
  task->frame.assign(static_cast<std::size_t>(std::max<std::int64_t>(0, size)), 0);
  task->result = static_cast<std::size_t>(std::max<std::int64_t>(0, result));
  task->result_size = static_cast<std::size_t>(std::max<std::int32_t>(0, result_size));
  task->generator = generator != 0;
  if (raw_gc_offsets && gc_count > 0) {
    const auto* offsets = static_cast<const std::uint64_t*>(raw_gc_offsets);
    task->gc_offsets.assign(offsets, offsets + gc_count);
  }
  Task* pointer = task.get();
  tasks.push_back(std::move(task));
  return pointer;
}

void* __nova_rt_v1_task_frame(Task* task) { return task ? task->frame.data() : nullptr; }

void __nova_rt_v1_task_set_result_kind(Task* task, std::int32_t kind) {
  if (!task) fail("result kind set on null task");
  if (kind < 0 || kind > 3) fail("invalid task result kind");
  task->result_kind = kind;
}

void __nova_rt_v1_task_start(Task* task) { queue(task); }

Scope* __nova_rt_v1_scope_enter(Task* task) {
  auto scope = std::make_unique<Scope>();
  scope->owner = task;
  Scope* pointer = scope.get();
  scopes.push_back(std::move(scope));
  return pointer;
}

void __nova_rt_v1_scope_register(Scope* scope, Task* task, std::int32_t) {
  if (!scope || !task || task->started || scope->closing) fail("invalid scope registration");
  scope->children.push_back(task);
}

void __nova_rt_v1_scope_prepare_close(Scope* scope) { prepare_scope(scope); }

bool __nova_rt_v1_scope_close(Scope* scope, void* waiting_frame) {
  prepare_scope(scope);
  if (scope_closed(scope)) return true;
  task_for(waiting_frame)->waiting_scope = scope;
  return false;
}

bool __nova_rt_v1_task_poll(Task* task, void* waiting_frame) {
  if (!task) return true;
  if (task->done) return true;
  task_for(waiting_frame)->waiting_task = task;
  if (!task->started) queue(task);
  return false;
}

void* __nova_rt_v1_task_result(Task* task) {
  if (!task || !task->done) fail("task result requested before completion");
  if (task->result > task->frame.size() || task->result_size > task->frame.size() - task->result)
    fail("task result slot outside frame");
  return task->frame.data() + task->result;
}

void __nova_rt_v1_task_complete(Task* task) {
  if (task) task->done = true;
}

void __nova_rt_v1_stream_publish(Task* task) {
  if (task) task->buffered = true;
}

void __nova_rt_v1_stream_complete(Task* task) {
  if (task) {
    task->done = true;
    task->buffered = false;
  }
}

bool __nova_rt_v1_stream_abandoned(Task* task) { return task && task->abandoned; }

bool __nova_rt_v1_stream_poll(Task* task, void* waiting_frame) {
  if (!task) return true;
  if (task->done || task->buffered) return true;
  task_for(waiting_frame)->waiting_stream = task;
  queue(task);
  return false;
}

bool __nova_rt_v1_stream_has_value(Task* task) { return task && task->buffered; }

void* __nova_rt_v1_stream_value(Task* task) {
  if (!task || !task->buffered) fail("stream value requested without a buffered element");
  if (task->result > task->frame.size() || task->result_size > task->frame.size() - task->result)
    fail("stream result slot outside frame");
  return task->frame.data() + task->result;
}

void __nova_rt_v1_stream_consume(Task* task) {
  if (task) task->buffered = false;
}

bool __nova_rt_v1_stream_abandon(Task* task, void* waiting_frame) {
  if (!task || task->done) return true;
  abandon(task);
  task_for(waiting_frame)->waiting_task = task;
  return false;
}

String __nova_rt_v1_format(const Argument* args, std::int32_t count) {
  GcPause pause;
  return make_string(render(args, count));
}

void __nova_rt_v1_write(const Argument* args, std::int32_t count, std::int32_t newline) {
  GcPause pause;
  const std::string text = render(args, count);
  if (!text.empty()) std::fwrite(text.data(), 1, text.size(), stdout);
  if (newline) std::fputc('\n', stdout);
  if (newline) std::fflush(stdout);
}

void __nova_rt_v1_input(std::int32_t kind, void* destination) {
  if (!destination) input_error("null destination");
  GcPause pause;
  const std::string token = read_token();
  switch (kind) {
    case 1: parse_bool(token, destination); break;
    case 2: parse_char(token, destination); break;
    case 3: parse_int(token, destination); break;
    case 4: parse_float(token, destination); break;
    case 5: parse_string(token, destination); break;
    default: input_error("unsupported input kind");
  }
}

std::int32_t __nova_rt_v1_run_main(Task* task) {
  if (!task) fail("run_main received a null task");
  queue(task);
  std::size_t steps = 0;
  while (!task->done) {
    wake_waiters();
    if (ready.empty()) fail("scheduler deadlock");
    Task* next = ready.front();
    ready.pop_front();
    if (!next) continue;
    next->queued = false;
    if (!next->done && next->resume) next->resume(next->frame.data());
    if (++steps > 10000000u) fail("scheduler step limit exceeded");
  }

  std::int32_t result = 0;
  if (task->result_size >= sizeof(result) && task->result + sizeof(result) <= task->frame.size())
    std::memcpy(&result, task->frame.data() + task->result, sizeof(result));
  clear_runtime();
  return result;
}

// Test/diagnostic API; not part of the Nova ABI.
void nova_runtime_collect() { collect(); }
std::size_t nova_runtime_live_allocations() { return allocations.size(); }
std::size_t nova_runtime_heap_bytes() { return heap_bytes; }
std::size_t nova_runtime_last_collection_freed_bytes() { return last_freed_bytes; }
std::size_t nova_runtime_collection_count() { return collection_count; }
std::uint64_t nova_runtime_last_gc_pause_us() { return last_gc_pause_us; }
std::uint64_t nova_runtime_total_gc_pause_us() { return total_gc_pause_us; }
void nova_runtime_set_gc_threshold(std::size_t threshold) {
  gc_threshold = std::max<std::size_t>(1, threshold);
}
void nova_runtime_reset() { clear_runtime(); }
bool nova_runtime_is_live(void* pointer) {
  if (!pointer) return false;
  auto it = allocations.upper_bound(reinterpret_cast<std::uintptr_t>(pointer));
  if (it == allocations.begin()) return false;
  --it;
  const Allocation* allocation = it->second;
  const auto base = reinterpret_cast<std::uintptr_t>(allocation->base);
  return reinterpret_cast<std::uintptr_t>(pointer) >= base &&
         reinterpret_cast<std::uintptr_t>(pointer) < base + allocation->size;
}

} // extern "C"
