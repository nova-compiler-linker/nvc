// Test-only protocol fixture. This is not the Nova production Runtime or GC.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>
#include "nvc/runtime/ABI.h"

namespace nova::runtime::v1 {
struct Borrow {
  void* address; void* owner; void* region; Borrow* parent;
  std::vector<unsigned char> copy;
};
struct Scope { Task* owner; std::vector<Task*> children; bool closing = false; };
struct Task {
  void (*resume)(void*);
  std::vector<unsigned char> frame;
  std::size_t result;
  bool generator, done = false, buffered = false, abandoned = false, queued = false, started = false;
  Task* waiting_task = nullptr;
  Task* waiting_stream = nullptr;
  Scope* waiting_scope = nullptr;
};
}
using nova::runtime::v1::String;
using nova::runtime::v1::Task;
using nova::runtime::v1::Scope;
using nova::runtime::v1::Argument;
using nova::runtime::v1::Borrow;
namespace {
std::vector<std::unique_ptr<Task>> tasks;
std::vector<std::unique_ptr<Scope>> scopes;
std::vector<void*> heaps;
std::deque<Task*> ready;
struct Region { bool active=true; };
std::vector<std::unique_ptr<Region>> regions;
std::vector<std::unique_ptr<Borrow>> borrows;
std::vector<std::pair<void*,Region*>> bindings;
Task* taskFor(void* frame) {
  for (auto& task : tasks) if (task->frame.data() == frame) return task.get();
  std::abort();
}
bool closed(Scope* scope) {
  return !scope || std::all_of(scope->children.begin(), scope->children.end(), [](Task* t) { return t->done; });
}
void queue(Task* task) {
  if (!task->done && !task->queued) { task->queued = true; task->started = true; ready.push_back(task); }
}
void abandon(Task* task) {
  if (!task || task->done) return;
  task->abandoned = true; task->buffered = false;
  task->waiting_task = nullptr; task->waiting_stream = nullptr; task->waiting_scope = nullptr; queue(task);
}
void prepare(Scope* scope) {
  if (!scope) return;
  scope->closing = true;
  for (auto* task : scope->children) {
    if (task->generator) abandon(task);
    else if (!task->started) queue(task);
  }
}
void wake() {
  for (auto& candidate : tasks) {
    auto& task = *candidate;
    if (task.waiting_task && task.waiting_task->done) { task.waiting_task = nullptr; queue(&task); }
    if (task.waiting_stream && (task.waiting_stream->done || task.waiting_stream->buffered)) { task.waiting_stream = nullptr; queue(&task); }
    if (task.waiting_scope && closed(task.waiting_scope)) { task.waiting_scope = nullptr; queue(&task); }
  }
}
std::string format(const void* raw, int count) {
  auto* bytes = static_cast<const unsigned char*>(raw);
  std::string out;
  for (int i = 0; i < count; ++i) {
    std::int32_t tag; std::memcpy(&tag, bytes+i*24, 4);
    const auto* value = bytes+i*24+8;
    if (tag == 5) { String s; std::memcpy(&s,value,16); out.append(s.data, static_cast<std::size_t>(s.length)); }
    else if (tag == 3) { std::int32_t n; std::memcpy(&n,value,4); out += std::to_string(n); }
    else if (tag == 2) out += static_cast<char>(*value);
    else if (tag == 1) out += *value ? "true" : "false";
    else if (tag == 4) { double n; std::memcpy(&n,value,8); out += std::to_string(n); }
    else std::abort();
  }
  return out;
}
}
extern "C" {
[[noreturn]] void __nova_trap(std::int32_t, const String* file, std::int32_t line, String message) {
  std::fflush(stdout);
  std::fprintf(stderr,"trap: %.*s at %.*s:%d\n",static_cast<int>(message.length),message.data,static_cast<int>(file->length),file->data,line);
  std::_Exit(134);
}
[[noreturn]] void __nova_exit(std::int32_t code) { std::_Exit(code & 255); }
void* __nova_rt_v1_roots_enter() { return std::malloc(1); }
void __nova_rt_v1_roots_leave(void* token) { std::free(token); }
void __nova_rt_v1_root_slot(void*, void*, std::int32_t) {}
void* __nova_rt_v1_allocate(std::int64_t bytes, std::int32_t, const void*, std::int32_t, std::int64_t, std::int64_t) {
  void* pointer=std::calloc(static_cast<std::size_t>(std::max<std::int64_t>(1,bytes)),1);
  if(!pointer)std::abort(); heaps.push_back(pointer); return pointer;
}
void* __nova_rt_v1_region_enter(void*) {
  auto region=std::make_unique<Region>();auto* pointer=region.get();regions.push_back(std::move(region));return pointer;
}
void __nova_rt_v1_region_bind(void* region,void* slot) {
  bindings.erase(std::remove_if(bindings.begin(),bindings.end(),[&](const auto& b){return b.first==slot;}),bindings.end());
  bindings.push_back({slot,static_cast<Region*>(region)});
}
void __nova_rt_v1_region_leave(void* region) {if(region)static_cast<Region*>(region)->active=false;}
Borrow* __nova_rt_v1_borrow_create(void* address,void* owner,std::int32_t,void* region,std::int32_t size,std::int32_t flags,std::int32_t,Borrow* parent) {
  auto cell=std::make_unique<Borrow>();cell->address=address;cell->owner=owner;cell->region=region;cell->parent=parent;
  if(parent)cell->region=nullptr;
  else for(const auto& binding:bindings)if(binding.first==owner)cell->region=binding.second;
  if(size){cell->copy.resize(static_cast<std::size_t>(size));std::memcpy(cell->copy.data(),address,static_cast<std::size_t>(size));cell->address=cell->copy.data();if(flags==2)cell->region=nullptr;}
  auto* pointer=cell.get();borrows.push_back(std::move(cell));return pointer;
}
void* __nova_rt_v1_borrow_address(Borrow* cell,String file,std::int32_t line,std::int32_t,std::int32_t,std::int32_t) {
  for(auto* value=cell;value;value=value->parent)if(value->region&&!static_cast<Region*>(value->region)->active){
    const char* message="NOVA-R-DANGLING-REFERENCE";__nova_trap(2005,&file,line,{message,static_cast<std::int64_t>(std::strlen(message))});
  }
  return cell->address;
}
Task* __nova_rt_v1_task_create(void(*resume)(void*),std::int64_t size,std::int64_t result,std::int32_t,std::int32_t generator,const void*,std::int32_t) {
  auto task=std::make_unique<Task>(); task->resume=resume; task->frame.resize(static_cast<std::size_t>(size));
  task->result=static_cast<std::size_t>(result); task->generator=generator!=0; auto* pointer=task.get(); tasks.push_back(std::move(task)); return pointer;
}
void* __nova_rt_v1_task_frame(Task* task) { return task->frame.data(); }
void __nova_rt_v1_task_start(Task* task) { queue(task); }
Scope* __nova_rt_v1_scope_enter(Task* task) {
  auto scope=std::make_unique<Scope>(); scope->owner=task; auto* pointer=scope.get(); scopes.push_back(std::move(scope)); return pointer;
}
void __nova_rt_v1_scope_register(Scope* scope,Task* task,std::int32_t) {
  if(task->started||scope->closing) std::abort(); scope->children.push_back(task);
}
void __nova_rt_v1_scope_prepare_close(Scope* scope) { prepare(scope); }
bool __nova_rt_v1_scope_close(Scope* scope,void* frame) {
  prepare(scope); if(closed(scope)) return true; taskFor(frame)->waiting_scope=scope; return false;
}
bool __nova_rt_v1_task_poll(Task* task,void* frame) {
  if(task->done)return true;
  taskFor(frame)->waiting_task=task; if(!task->started)queue(task); return false;
}
void* __nova_rt_v1_task_result(Task* task) { if(!task->done)std::abort(); return task->frame.data()+task->result; }
void __nova_rt_v1_task_complete(Task* task) { task->done=true; }
void __nova_rt_v1_stream_publish(Task* task) { task->buffered=true; }
void __nova_rt_v1_stream_complete(Task* task) { task->done=true; task->buffered=false; }
bool __nova_rt_v1_stream_abandoned(Task* task) { return task->abandoned; }
bool __nova_rt_v1_stream_poll(Task* task,void* frame) {
  if(task->done||task->buffered)return true;
  taskFor(frame)->waiting_stream=task; queue(task); return false;
}
bool __nova_rt_v1_stream_has_value(Task* task) { return task->buffered; }
void* __nova_rt_v1_stream_value(Task* task) { if(!task->buffered)std::abort(); return task->frame.data()+task->result; }
void __nova_rt_v1_stream_consume(Task* task) { task->buffered=false; }
bool __nova_rt_v1_stream_abandon(Task* task,void* frame) {
  if(!task||task->done)return true;
  abandon(task); taskFor(frame)->waiting_task=task; return false;
}
String __nova_rt_v1_format(const Argument* args,std::int32_t count) {
  auto text=format(args,count);
  auto* data=static_cast<char*>(__nova_rt_v1_allocate(static_cast<std::int64_t>(text.size()),1,nullptr,0,0,1));
  std::memcpy(data,text.data(),text.size()); return {data,static_cast<std::int64_t>(text.size())};
}
void __nova_rt_v1_write(const Argument* args,std::int32_t count,std::int32_t newline) {
  auto text=format(args,count); std::fwrite(text.data(),1,text.size(),stdout); if(newline)std::fputc('\n',stdout);
}
void __nova_rt_v1_input(std::int32_t kind,void* destination) {
  if(kind!=3)std::abort();const std::int32_t value=42;std::memcpy(destination,&value,4);
} // Protocol-only test input, no parsing or production I/O.
std::int32_t nvc_test_run(Task* task) {
  queue(task);
  for(std::size_t steps=0;!task->done && steps<100000;++steps) {
    wake(); if(ready.empty()) { std::fprintf(stderr,"test scheduler deadlock\n"); std::abort(); }
    auto* next=ready.front(); ready.pop_front(); next->queued=false;
    if(!next->done) next->resume(next->frame.data());
  }
  if(!task->done)std::abort();
  std::int32_t result; std::memcpy(&result,task->frame.data()+task->result,4);
  for(void* pointer:heaps)std::free(pointer); heaps.clear(); scopes.clear(); tasks.clear(); ready.clear();borrows.clear();regions.clear();bindings.clear();
  return result;
}
std::int32_t __nova_rt_v1_run_main(Task* task) { return nvc_test_run(task); }
}
