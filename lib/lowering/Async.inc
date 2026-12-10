// Private state-machine lowering. No coroutine intrinsics reach the backend.
std::size_t Lowerer::reserveFrame(const Type& type) {
  frame_bytes_ = (frame_bytes_+7)/8*8;
  auto result = frame_bytes_;
  if (frame_bytes_ > std::numeric_limits<std::uint32_t>::max() - sizeOf(type)) fail("lowering_capacity", "task frame exceeds 32-bit object capacity");
  frame_bytes_ += sizeOf(type); return result;
}
void Lowerer::suspendOn(Value& ready) {
  if (!async_) fail("lowering_invalid_ast", "suspension outside async function");
  const auto state = static_cast<unsigned>(states_.size()+1);
  auto& suspended = function_->addBlock(); auto& resumed = function_->addBlock(); states_.push_back({state, &resumed});
  writeAt(*frame_, 0, integer(32, state));
  builder().conditionalBranch(ready, resumed, suspended);
  block_ = &suspended; builder().retVoid(); block_ = &resumed;
}
void Lowerer::exitScopes(std::size_t depth) {
  if (!async_) return;
  for (std::size_t i = scope_stack_.size(); i > depth; --i) (void)rt("scope_prepare_close", context().voidType(), {scope_stack_[i-1].handle});
  for (std::size_t i = scope_stack_.size(); i > depth; --i) {
    auto& ready = rt("scope_close", context().intType(1), {scope_stack_[i-1].handle, frame_});
    suspendOn(ready);
  }
}
Value* Lowerer::awaitTask(const ast::AwaitExpr& n, ast::TypeId result) {
  if (!async_ || !std::holds_alternative<ast::TaskType>(semanticType(expression(n.task).info.type))) fail("lowering_invalid_ast", "await requires a task in an async function");
  const auto& task_type = std::get<ast::TaskType>(semanticType(expression(n.task).info.type));
  if (!sameType(task_type.result, result)) fail("lowering_invalid_ast", "await result type mismatch");
  auto* task = emit(n.task); if (block_->terminated()) return nullptr;
  auto& ready = rt("task_poll", context().intType(1), {&requireValue(task), frame_}); suspendOn(ready);
  if (type(result).isVoid()) return nullptr;
  auto& address = rt("task_result", context().pointerType(), {task});
  if (function(task_type.function).result.mode != ast::ResultMode::Value) {auto& handle=mark(builder().load(context().pointerType(),address));borrow_handles_.insert(&handle);return &handle;}
  return &mark(builder().load(type(result), address));
}
void Lowerer::finishTask(Value* result) {
  if (result) writeAt(*frame_, result_offset_, *result);
  exitScopes(0); leaveRegions(0);
  auto& task = readAt(*frame_, 8, context().pointerType());
  (void)rt(generator_ ? "stream_complete" : "task_complete", context().voidType(), {&task});
  builder().retVoid();
}
void Lowerer::spillFrame(Function& function, std::vector<std::size_t>& pointers) {
  std::vector<Instruction*> original, allocas;
  std::map<const Instruction*, std::size_t> slots;
  std::map<const Instruction*, Instruction*> following;
  std::set<const Instruction*> forced;
  // Scope/region/stream handles are consumed by the cancellation dispatcher
  // that is appended after spilling, so they must exist in the frame even if
  // their current use sites are local.
  auto force = [&](Value* value) {
    if (value && value->kind() == ValueKind::Instruction) forced.insert(static_cast<Instruction*>(value));
  };
  for (const auto& entry : scope_handles_) force(entry.second);
  for (const auto& entry : all_regions_) force(entry.second);
  for (const auto& entry : loop_streams_) force(entry.second);
  for (auto* value : regions_) force(value);
  auto record = [&](const Type& type, std::size_t at) {
    if (type.kind() == TypeKind::Pointer || type.isAggregate()) pointers.push_back(at);
    if (&type == &arrayType()) pointers.push_back(at+8);
  };
  spill_offsets_.clear();
  for (const auto& block : function.blocks()) {
    Instruction* first_non_phi = nullptr;
    for (const auto& value : block->instructions()) if (value->opcode() != Opcode::Phi) { first_non_phi = value.get(); break; }
    for (std::size_t i = 0; i < block->instructions().size(); ++i) {
      auto* value = block->instructions()[i].get(); original.push_back(value);
      if (value->opcode() == Opcode::Alloca) {
        auto at = reserveFrame(*value->memoryType()); slots[value] = at; record(*value->memoryType(), at); allocas.push_back(value);
      } else if (!value->type().isVoid()) {
        auto at = reserveFrame(value->type()); spill_offsets_[value] = at; record(value->type(), at);
        following[value] = value->opcode() == Opcode::Phi ? first_non_phi : block->instructions().at(i+1).get();
      }
    }
  }
  // Scalar SSA values that are only read in their defining block never need a
  // frame slot. Pointers and aggregates stay spilled (the frame descriptor is
  // also the GC root map), but arithmetic, comparisons and casts do not.
  std::map<const Instruction*, std::set<const BasicBlock*>> uses;
  for (const auto& block : function.blocks()) {
    for (const auto& instruction : block->instructions()) {
      for (std::size_t i = 0; i < instruction->operandCount(); ++i) {
        auto& operand = instruction->operand(i);
        if (operand.kind() != ValueKind::Instruction) continue;
        const BasicBlock* use_block = &instruction->block();
        if (instruction->opcode() == Opcode::Phi) use_block = &static_cast<BasicBlock&>(instruction->operand(i+1));
        uses[static_cast<const Instruction*>(&operand)].insert(use_block);
      }
    }
  }
  for (auto it = spill_offsets_.begin(); it != spill_offsets_.end();) {
    auto* value = it->first;
    const auto* definition = static_cast<const Instruction*>(value);
    if (definition->type().kind() == TypeKind::Pointer || definition->type().isAggregate() ||
        forced.count(const_cast<Instruction*>(definition))) {
      ++it;
      continue;
    }
    auto found = uses.find(definition);
    bool external = false;
    if (found != uses.end()) for (const auto* block : found->second) if (block != &definition->block()) { external = true; break; }
    if (external) {
      ++it;
    } else {
      following.erase(definition);
      it = spill_offsets_.erase(it);
    }
  }
  auto address = [&](Builder& b, std::size_t at) -> Value& {
    return b.pointerOffset(function.argument(0), context().intType(8), integer(64, static_cast<std::int64_t>(at)));
  };
  auto reload = [&](Value& input, Builder& b) -> Value& {
    if (input.kind() != ValueKind::Instruction) return input;
    auto& definition = static_cast<Instruction&>(input);
    auto local = slots.find(&definition);
    if (local != slots.end()) return address(b, local->second);
    auto stored = spill_offsets_.find(&definition);
    if (stored == spill_offsets_.end()) return input;
    auto& pointer = address(b, stored->second); auto& value = b.load(definition.type(), pointer); value.setAlignment(1); return value;
  };
  for (auto* value : original) {
    if (value->opcode() == Opcode::Alloca) continue;
    for (std::size_t i = 0; i < value->operandCount(); ++i) {
      if (value->operand(i).kind() != ValueKind::Instruction) continue;
      if (value->opcode() == Opcode::Phi) {
        auto& predecessor = static_cast<BasicBlock&>(value->operand(i+1));
        Builder b(predecessor); b.setInsertBefore(*predecessor.instructions().back());
        value->setOperand(i, reload(value->operand(i), b));
      } else {
        Builder b(value->block()); b.setInsertBefore(*value); value->setOperand(i, reload(value->operand(i), b));
      }
    }
    if (!value->type().isVoid() && spill_offsets_.find(value) != spill_offsets_.end()) {
      Builder b(value->block()); b.setInsertBefore(*following.at(value));
      auto& pointer = address(b, spill_offsets_.at(value)); auto& store = b.store(*value, pointer); store.setAlignment(1);
    }
  }
  function.eraseInstructions(allocas);
}
void Lowerer::lowerAsync(ast::DeclId id) {
  const auto& f = function(id);
  if (!f.body || f.is_constructor || f.linkage == ast::Linkage::ImportedNative) fail("lowering_invalid_ast", "invalid async definition");
  auto* ramp = functions_.at(id.value);
  auto& resume = module().addFunction(ramp->name()+".resume", context().voidType(), {&context().pointerType()}, false, ir::Linkage::Internal);
  function_ = &resume; function_id_ = id.value; block_ = &resume.addBlock();
  async_ = true; generator_ = f.execution == ast::ExecutionKind::Generator; function_managed_ = true; function_borrowing_ = true; frame_ = &resume.argument(0); roots_ = nullptr;
  borrow_handles_.clear();borrow_values_.clear();regions_.clear();all_regions_.clear();loop_region_depths_.clear();
  evaluated_.clear(); slots_.clear(); values_.clear(); loops_.clear(); loop_depths_.clear(); loop_streams_.clear(); scope_stack_.clear(); scope_handles_.clear(); parameter_offsets_.clear(); states_.clear(); frame_bytes_ = 16;
  const auto& result_type = f.result.mode == ast::ResultMode::Value ? type(f.result.type) : context().pointerType();
  if(borrowing_needed_){auto& region=rt("region_enter",context().pointerType(),{&context().nullPointer()});regions_.push_back(&region);all_regions_[f.function_scope.value]=&region;}
  result_offset_ = reserveFrame(result_type);
  std::vector<std::size_t> pointer_map{8};
  if (result_type.kind() == TypeKind::Pointer || result_type.isAggregate()) pointer_map.push_back(result_offset_);
  if (&result_type == &arrayType()) pointer_map.push_back(result_offset_+8);
  std::vector<ast::DeclId> parameters = f.parameters;
  if (f.self_parameter) parameters.insert(parameters.begin(), *f.self_parameter);
  for (auto p : parameters) {
    const auto& v = variable(p); const auto& physical = v.binding == ast::BindingMode::Value ? type(v.type) : context().pointerType();
    auto at = reserveFrame(physical); parameter_offsets_[p.value] = at;
    if (physical.kind() == TypeKind::Pointer || physical.isAggregate()) pointer_map.push_back(at);
    if (&physical == &arrayType()) pointer_map.push_back(at+8);
    auto& value = readAt(*frame_, at, physical);
    if (v.binding == ast::BindingMode::Value) { auto& address = slot(physical); builder().store(value, address); slots_[p.value] = &address; if(!regions_.empty())(void)rt("region_bind",context().voidType(),{regions_.back(),&address}); }
    else {slots_[p.value]=&value;borrow_handles_.insert(&value);}
  }
  (void)emit(*f.body);
  if (!block_->terminated()) {
    if (!generator_ && !type(f.result.type).isVoid()) fail("lowering_invalid_ast", "async result has reachable fallthrough");
    finishTask(nullptr);
  }
  spillFrame(resume, pointer_map);
  auto* initial = resume.blocks().front().get();
  auto& entry = resume.addEntryBlock(); block_ = &entry;
  auto& state = readAt(*frame_, 0, context().intType(32));
  BasicBlock* cancel = nullptr;
  if (generator_) {
    cancel = &resume.addBlock(); auto& dispatch = resume.addBlock();
    auto& task = readAt(*frame_, 8, context().pointerType()); auto& abandoned = rt("stream_abandoned", context().intType(1), {&task});
    builder().conditionalBranch(abandoned, *cancel, dispatch); block_ = &dispatch;
  }
  auto states = states_; // cancellation uses idempotent close and restarts safely
  for (const auto& item : states) {
    auto& next = resume.addBlock(); auto& match = builder().compare(Predicate::EQ, state, integer(32, item.first));
    builder().conditionalBranch(match, *item.second, next); block_ = &next;
  }
  auto& begin = builder().compare(Predicate::EQ, state, integer(32, 0)); auto& invalid = resume.addBlock();
  builder().conditionalBranch(begin, *initial, invalid); block_ = &invalid;
  trap("NOVA-R-INVALID-TASK-STATE", options_.runtime.conversion_code);
  if (cancel) {
    block_ = cancel;
    // Each close operation is idempotent; null means the scope was not entered.
    // On repeated abandonment resumes, closed scopes finish immediately.
    for (auto it = scope_handles_.rbegin(); it != scope_handles_.rend(); ++it) {
      auto& handle = readAt(*frame_, spill_offsets_.at(it->second), context().pointerType());
      (void)rt("scope_prepare_close", context().voidType(), {&handle});
    }
    for (auto it = scope_handles_.rbegin(); it != scope_handles_.rend(); ++it) {
      auto& handle = readAt(*frame_, spill_offsets_.at(it->second), context().pointerType());
      auto& ready = rt("scope_close", context().intType(1), {&handle, frame_});
      auto& done = resume.addBlock(); auto& wait = resume.addBlock(); builder().conditionalBranch(ready, done, wait);
      block_ = &wait; builder().retVoid(); block_ = &done;
    }
    for(const auto& region:all_regions_){auto& handle=readAt(*frame_,spill_offsets_.at(region.second),context().pointerType());(void)rt("region_leave",context().voidType(),{&handle});}
    auto& task = readAt(*frame_, 8, context().pointerType()); (void)rt("stream_complete", context().voidType(), {&task}); builder().retVoid();
  }
  frame_bytes_ = (frame_bytes_+7)/8*8;
  std::string map;
  std::sort(pointer_map.begin(), pointer_map.end()); pointer_map.erase(std::unique(pointer_map.begin(), pointer_map.end()), pointer_map.end());
  for (auto at : pointer_map) for (unsigned b = 0; b < 8; ++b) map += static_cast<char>((at >> (b*8)) & 255);
  auto& descriptor = module().addData(".nova.frame.gc."+std::to_string(data_count_++), std::move(map));
  function_ = ramp; block_ = &ramp->addBlock(); frame_ = nullptr;
  auto& task = rt("task_create", context().pointerType(), {&resume, &integer(64, static_cast<std::int64_t>(frame_bytes_)), &integer(64, static_cast<std::int64_t>(result_offset_)),
      &integer(32, static_cast<std::int64_t>(sizeOf(result_type))), &integer(32, generator_), &descriptor, &integer(32, static_cast<std::int64_t>(pointer_map.size()))});
  auto& payload = rt("task_frame", context().pointerType(), {&task}); writeAt(payload, 8, task);
  for (std::size_t i = 0; i < parameters.size(); ++i) writeAt(payload, parameter_offsets_.at(parameters[i].value), ramp->argument(i));
  builder().ret(task);
  function_ = nullptr; function_id_ = 0; block_ = nullptr; async_ = false; generator_ = false; frame_ = nullptr; roots_ = nullptr;
}
