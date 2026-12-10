// Private lowering implementation, included inside the implementation namespace.
std::size_t Lowerer::sizeOf(const Type& t) {
  if (t.isVoid()) return 0;
  if (t.isInteger()) return (t.bits()+7)/8;
  if (t.kind() == TypeKind::Pointer || t.kind() == TypeKind::Double) return 8;
  if (t.kind() == TypeKind::Structure) {
    std::size_t n = 0, alignment = 1;
    for (std::size_t i = 0; i < t.elementCount(); ++i) {
      auto s = sizeOf(t.elementType(i)); auto a = std::min<std::size_t>(s, 8);
      n = (n+a-1)/a*a + s; alignment = std::max(alignment, a);
    }
    return (n+alignment-1)/alignment*alignment;
  }
  if (t.kind() == TypeKind::Array) return sizeOf(t.elementType(0))*t.elementCount();
  fail("lowering_invalid_ast", "type has no storage size");
}
std::size_t Lowerer::valueSize(ast::TypeId id) { return sizeOf(type(id)); }
std::size_t Lowerer::valueAlign(ast::TypeId id) {
  if (const auto* array = std::get_if<ast::FixedArrayType>(&semanticType(id))) return valueAlign(array->element);
  return std::max<std::size_t>(1, std::min<std::size_t>(8, valueSize(id)));
}
Value& Lowerer::rt(const std::string& name, const Type& result, const std::vector<Value*>& args) {
  std::vector<const Type*> parameters; for (auto* value : args) parameters.push_back(&value->type());
  auto& target = runtime(options_.runtime.managed_prefix + name, result, parameters,
    "nova-runtime-v1:" + name, "nova-runtime-v1 operation " + name);
  return mark(builder().call(target, args));
}
Value& Lowerer::offset(Value& address, std::size_t bytes) {
  return builder().pointerOffset(address, context().intType(8), integer(64, static_cast<std::int64_t>(bytes)));
}
Value& Lowerer::readAt(Value& address, std::size_t bytes, const Type& type) {
  auto& pointer = offset(address, bytes); return mark(builder().load(type, pointer));
}
void Lowerer::writeAt(Value& address, std::size_t bytes, Value& value) {
  auto& pointer = offset(address, bytes); mark(builder().store(value, pointer));
}
void Lowerer::rootsEnter() {
  roots_ = nullptr;
  if (managed_needed_ && function_managed_ && !async_) roots_ = &rt("roots_enter", context().pointerType(), {});
}
void Lowerer::rootsLeave() {
  if (roots_) (void)rt("roots_leave", context().voidType(), {roots_});
}
void Lowerer::rootValue(Value& value) {
  if (!roots_ || async_ || (value.type().kind() != TypeKind::Pointer && !value.type().isAggregate())) return;
  if (stackAddress(value)) return;
  auto& address = slot(value.type()); builder().store(value, address);
  auto kind = value.type().kind() == TypeKind::Pointer ? 1 : &value.type() == &arrayType() ? 3 : 2;
  (void)rt("root_slot", context().voidType(), {roots_, &address, &integer(32, kind)});
}
Value& Lowerer::heap(std::size_t bytes, std::size_t alignment, const std::vector<std::size_t>& pointers, std::size_t stride, std::size_t repeat) {
  std::string map;
  for (auto offset : pointers) for (unsigned i = 0; i < 8; ++i) map += static_cast<char>((offset >> (i*8)) & 255);
  auto& descriptor = module().addData(".nova.gc." + std::to_string(data_count_++), std::move(map));
  auto& value = rt("allocate", context().pointerType(), {&integer(64, static_cast<std::int64_t>(bytes)), &integer(32, static_cast<std::int64_t>(alignment)),
    &descriptor, &integer(32, static_cast<std::int64_t>(pointers.size())), &integer(64, static_cast<std::int64_t>(stride)), &integer(64, static_cast<std::int64_t>(repeat))});
  rootValue(value); return value;
}
Lowerer::ClassLayout& Lowerer::classLayout(ast::DeclId id) {
  auto known = classes_.find(id.value); if (known != classes_.end()) return known->second;
  if (!building_classes_.insert(id.value).second) fail("lowering_invalid_ast", "inheritance layout cycle");
  const auto* c = std::get_if<ast::ClassDecl>(&declaration(id).payload);
  if (!c) fail("lowering_invalid_ast", "class type does not name a class");
  ClassLayout layout;
  if (c->base) layout = classLayout(c->base->declaration);
  for (auto member : c->members) {
    const auto& d = declaration(member);
    if (!d.owner_class || d.owner_class->value != id.value) fail("lowering_invalid_ast", "class member owner mismatch");
    if (const auto* v = std::get_if<ast::VariableDecl>(&d.payload); v && v->storage == ast::Storage::InstanceField) {
      if (v->binding != ast::BindingMode::Value) fail("lowering_invalid_ast", "instance fields cannot be references");
      auto size = valueSize(v->type); auto align = valueAlign(v->type);
      layout.end = (layout.end + align - 1)/align*align;
      if (layout.end > std::numeric_limits<std::uint32_t>::max() - size) fail("lowering_capacity", "class object exceeds 32-bit language object size");
      layout.fields[member.value] = layout.end;
      if (type(v->type).kind() == TypeKind::Pointer || type(v->type).isAggregate()) layout.pointers.push_back(layout.end);
      if (&type(v->type) == &arrayType()) layout.pointers.push_back(layout.end+8);
      layout.end += size; layout.alignment = std::max(layout.alignment, align);
    }
    if (const auto* f = std::get_if<ast::FunctionDecl>(&d.payload); f && !f->is_static && !f->is_constructor && d.visibility != ast::Visibility::Private) {
      if (f->overrides) {
        auto found = std::find(layout.methods.begin(), layout.methods.end(), f->overrides->value);
        if (found == layout.methods.end()) fail("lowering_invalid_ast", "override does not reuse a base vtable slot");
        *found = member.value;
      } else layout.methods.push_back(member.value);
    }
  }
  layout.size = (layout.end+layout.alignment-1)/layout.alignment*layout.alignment;
  building_classes_.erase(id.value); return classes_.emplace(id.value, std::move(layout)).first->second;
}
void Lowerer::installVtable(Value& object, ast::DeclId id) {
  auto& layout = classLayout(id);
  auto found = vtables_.find(id.value);
  if (found == vtables_.end()) {
    // A vtable is immutable module data: its name and method pointers never
    // change.  Use static data with symbol relocations instead of a heap table
    // allocated for every constructed object.
    std::string bytes(24 + layout.methods.size()*8, '\0');
    auto write = [&](std::size_t at, std::uint64_t bits) {
      for (unsigned b = 0; b < 8; ++b) bytes[at+b] = static_cast<char>((bits >> (b*8)) & 255);
    };
    std::vector<DataRelocation> relocations;
    auto& name = stringGlobal(declaration(id).name);
    if (const auto* nameBytes = name.stringInitializer()) relocations.push_back({0, nameBytes});
    write(8, name.stringLength());
    Value* hook = &context().nullPointer();
    for (auto method : layout.methods) if (declaration({method}).name == "__to_string__") {
      const auto& f = function({method});
      if (!f.parameters.empty() || !builtin(f.result.type, ast::BuiltinKind::String) || f.execution != ast::ExecutionKind::Sync) fail("lowering_invalid_ast", "invalid __to_string__ hook signature");
      hook = functions_.at(method);
    }
    if (hook->kind() == ValueKind::Function) relocations.push_back({16, hook});
    for (std::size_t i = 0; i < layout.methods.size(); ++i)
      relocations.push_back({24+i*8, functions_.at(layout.methods[i])});
    auto& table = module().addData(".nova.vtable." + std::to_string(id.value), std::move(bytes),
                                   std::move(relocations), true);
    found = vtables_.emplace(id.value, &table).first;
  }
  writeAt(object, 0, *found->second);
}
Value& Lowerer::objectValue(ast::ExprId id) {
  auto* value = emit(id);
  if (block_->terminated()) fail("lowering_invalid_ast", "non-completing receiver in object operation");
  if (expression(id).info.category == ast::Category::Value) return requireValue(value);
  if(expression(id).info.category==ast::Category::Borrow)value=&borrowAddress(requireValue(value));
  return mark(builder().load(context().pointerType(), requireValue(value)));
}
void Lowerer::initializeFields(ast::DeclId id) {
  const auto& c = std::get<ast::ClassDecl>(declaration(id).payload);
  const auto& f = function({function_id_});
  if (!f.self_parameter) fail("lowering_invalid_ast", "constructor missing self parameter");
  auto& self = builder().load(context().pointerType(), *slots_.at(f.self_parameter->value));
  installVtable(self, id);
  if (c.initializer_self) slots_[c.initializer_self->value] = slots_.at(f.self_parameter->value);
  for (auto member : c.members) {
    const auto* v = std::get_if<ast::VariableDecl>(&declaration(member).payload);
    if (!v || v->storage != ast::Storage::InstanceField || !v->initializer) continue;
    auto* initial = emit(*v->initializer); if (block_->terminated()) return;
    writeAt(self, classLayout(id).fields.at(member.value), requireValue(initial));
  }
}
Value* Lowerer::construct(const ast::ConstructExpr& n, ast::ExprId id) {
  const auto& f = function(n.constructor);
  if (!f.is_constructor || !f.self_parameter || n.arguments.size() != f.parameters.size()) fail("lowering_invalid_ast", "invalid constructor identity/arguments");
  const auto& d = declaration(n.constructor);
  if (!d.owner_class || d.owner_class->value != n.class_decl.value) fail("lowering_invalid_ast", "constructor owner mismatch");
  std::vector<Value*> arguments;
  for (std::size_t i = 0; i < n.arguments.size(); ++i) {
    const auto& parameter = variable(f.parameters[i]); const auto& a = n.arguments[i];
    if (a.binding != parameter.binding || !sameType(parameter.type, expression(a.expression).info.type)) fail("lowering_invalid_ast", "constructor argument binding mismatch");
    arguments.push_back(emit(a.expression)); if (block_->terminated()) return nullptr;
  }
  noteAbiUse(n.class_decl,"allocation");
  auto& layout = classLayout(n.class_decl);
  Value* object = nullptr;
  if (stack_expressions_.count(id.value)) {
    // A constructor whose result never escapes and whose fields contain no
    // managed pointer can use a stable entry-block slot.  The constructor writes
    // every field and the vtable, so no uninitialized GC-owned storage escapes.
    auto& storage = slot(context().arrayType(context().intType(8), layout.size));
    object = &storage;
  } else {
    object = &heap(layout.size, layout.alignment, layout.pointers);
  }
  installVtable(*object, n.class_decl);
  arguments.insert(arguments.begin(), object);
  mark(builder().call(*functions_.at(n.constructor.value), arguments)); return object;
}
Value& Lowerer::assembleArray(Value& data, Value& shape) {
  auto& temporary = slot(arrayType());
  auto& p = builder().addressElement(temporary, arrayType(), {0}); builder().store(data, p);
  auto& s = builder().addressElement(temporary, arrayType(), {1}); builder().store(shape, s);
  return builder().load(arrayType(), temporary);
}
Value& Lowerer::arrayPart(Value& value, unsigned index) {
  auto found = aggregate_slots_.find(&value);
  Value* temporary = nullptr;
  if (found == aggregate_slots_.end()) {
    auto& created = slot(arrayType());
    aggregate_slots_[&value] = &created;
    temporary = &created;
  } else temporary = found->second;
  builder().store(value, *temporary);
  auto& address = builder().addressElement(*temporary, arrayType(), {index}); return builder().load(context().pointerType(), address);
}
Value& Lowerer::shapeValue(Value& shape, std::size_t index) { return readAt(shape, index*8, context().intType(64)); }
Value* Lowerer::arrayLiteral(const ast::ArrayLiteral& n, ast::TypeId id, ast::ExprId expression_id) {
  const auto* fixed = std::get_if<ast::FixedArrayType>(&semanticType(id));
  if (!fixed || fixed->dimensions.empty()) fail("lowering_invalid_ast", "array literal requires a fixed shape");
  if (std::holds_alternative<ast::FixedArrayType>(semanticType(fixed->element)) || std::holds_alternative<ast::ArrayParameterType>(semanticType(fixed->element))) fail("lowering_invalid_ast", "array element cannot itself be an array");
  std::uint64_t count = 1;
  for (auto dimension : fixed->dimensions) {
    if (!dimension || dimension > std::numeric_limits<std::int32_t>::max() || count > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())/dimension) fail("lowering_capacity", "array dimension/product exceeds supported size");
    count *= dimension;
  }
  if (count != n.elements.size()) fail("lowering_invalid_ast", "array literal shape/count mismatch");
  std::vector<Value*> values;
  for (auto id : n.elements) { values.push_back(emit(id)); if (block_->terminated()) return nullptr; }
  auto stride = valueSize(fixed->element);
  if (count > std::numeric_limits<std::uint32_t>::max()/stride) fail("lowering_capacity", "array storage exceeds 32-bit object capacity");
  std::vector<std::size_t> pointers;
  if (type(fixed->element).kind() == TypeKind::Pointer || type(fixed->element).isAggregate()) pointers.push_back(0);
  Value* data = nullptr;
  if (stack_expressions_.count(expression_id.value)) {
    // Non-escaping fixed arrays with scalar elements do not need GC storage.
    // Reuse one entry-block slot for the whole function.
    auto& storage = slot(context().arrayType(context().intType(8), count*stride));
    data = &storage;
  } else {
    data = &heap(count*stride, valueAlign(fixed->element), pointers, stride, count);
  }
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (!sameType(expression(n.elements[i]).info.type, fixed->element)) fail("lowering_invalid_ast", "array element requires explicit conversion");
    writeAt(*data, i*stride, requireValue(values[i]));
  }
  // Shape is immutable module storage: rank, total count, then dimensions.
  std::string bytes;
  auto append = [&](std::uint64_t value) { for (unsigned b = 0; b < 8; ++b) bytes += static_cast<char>((value >> (b*8)) & 255); };
  append(fixed->dimensions.size()); append(count); for (auto dimension : fixed->dimensions) append(dimension);
  auto& shape = module().addData(".nova.shape." + std::to_string(data_count_++), std::move(bytes));
  return &assembleArray(*data, shape);
}
Value* Lowerer::arrayIndex(const ast::IndexExpr& n) {
  const auto& semantic = semanticType(expression(n.object).info.type);
  std::optional<ast::TypeId> element;
  if (auto* fixed = std::get_if<ast::FixedArrayType>(&semantic)) element = fixed->element;
  if (auto* parameter = std::get_if<ast::ArrayParameterType>(&semantic)) element = parameter->element;
  if (!element) fail("lowering_invalid_ast", "erased array parameters cannot be indexed");
  auto* object = emit(n.object); if (block_->terminated()) return nullptr;
  if (expression(n.object).info.category != ast::Category::Value) {if(expression(n.object).info.category==ast::Category::Borrow)object=&borrowAddress(requireValue(object));object=&builder().load(arrayType(),requireValue(object));}
  auto& data = arrayPart(requireValue(object), 0);
  std::vector<std::uint64_t> fixed_dimensions;
  if (const auto* fixed = std::get_if<ast::FixedArrayType>(&semantic)) fixed_dimensions = fixed->dimensions;
  Value* shape = nullptr;
  if (fixed_dimensions.empty()) {
    shape = &arrayPart(requireValue(object), 1);
    auto& rank = shapeValue(*shape, 0);
    auto& wrong_rank = builder().compare(Predicate::NE, rank, integer(64, static_cast<std::int64_t>(n.indices.size())));
    guard(wrong_rank, "NOVA-R-BOUNDS", options_.runtime.bounds_code);
  } else if (fixed_dimensions.size() != n.indices.size()) {
    fail("lowering_invalid_ast", "fixed array rank/index count mismatch");
  }
  Value* linear = &integer(64, 0);
  for (std::size_t i = 0; i < n.indices.size(); ++i) {
    auto* value = emit(n.indices[i]); if (block_->terminated()) return nullptr;
    if (!builtin(expression(n.indices[i]).info.type, ast::BuiltinKind::Int)) fail("lowering_invalid_ast", "array index must be int");
    Value* dimension = fixed_dimensions.empty() ? &shapeValue(*shape, i+2) : &integer(64, static_cast<std::int64_t>(fixed_dimensions[i]));
    auto& index = builder().cast(Opcode::SExt, requireValue(value), context().intType(64));
    bool proven = false;
    if (!fixed_dimensions.empty()) {
      const ast::Expr* index_expr = &expression(n.indices[i]);
      while (const auto* read = std::get_if<ast::ReadExpr>(&index_expr->payload)) index_expr = &expression(read->place);
      if (const auto* literal = std::get_if<ast::IntLiteral>(&index_expr->payload))
        proven = literal->value >= 0 && static_cast<std::uint64_t>(literal->value) < fixed_dimensions[i];
      else if (const auto* ref = std::get_if<ast::DeclRefExpr>(&index_expr->payload)) {
        auto found = loop_bounds_.find(ref->declaration.value);
        if (found != loop_bounds_.end())
          proven = found->second.first >= 0 && static_cast<std::uint64_t>(found->second.second) < fixed_dimensions[i];
      }
    }
    if (!proven) {
      auto& outside = builder().compare(Predicate::UGE, index, *dimension); guard(outside, "NOVA-R-BOUNDS", options_.runtime.bounds_code);
    }
    auto& row = builder().mul(*linear, *dimension); linear = &builder().add(row, index);
  }
  auto& bytes = builder().mul(*linear, integer(64, static_cast<std::int64_t>(valueSize(*element))));
  return &mark(builder().pointerOffset(data, context().intType(8), bytes));
}

bool Lowerer::sameType(ast::TypeId a, ast::TypeId b) {
  if (a.value == b.value) { semanticType(a); return true; }
  const auto& left = semanticType(a); const auto& right = semanticType(b);
  if (left.index() != right.index()) return false;
  if (auto* l = std::get_if<ast::BuiltinType>(&left)) return l->kind == std::get<ast::BuiltinType>(right).kind;
  if (auto* l = std::get_if<ast::ClassType>(&left)) return l->declaration.value == std::get<ast::ClassType>(right).declaration.value;
  if (auto* l = std::get_if<ast::FixedArrayType>(&left)) {
    const auto& r = std::get<ast::FixedArrayType>(right);
    return l->dimensions == r.dimensions && l->element.value == r.element.value;
  }
  if (auto* l = std::get_if<ast::ArrayParameterType>(&left)) {
    const auto& r = std::get<ast::ArrayParameterType>(right);
    return (!l->element && !r.element) || (l->element && r.element && l->element->value == r.element->value);
  }
  if (auto* l = std::get_if<ast::TaskType>(&left)) { const auto& r = std::get<ast::TaskType>(right); return l->function.value == r.function.value && l->result.value == r.result.value; }
  const auto& l = std::get<ast::StreamType>(left); const auto& r = std::get<ast::StreamType>(right);
  return l.function.value == r.function.value && l.element.value == r.element.value;
}
bool Lowerer::parameterType(ast::TypeId argument, ast::TypeId parameter) {
  if (sameType(argument, parameter)) return true;
  const auto* erased = std::get_if<ast::ArrayParameterType>(&semanticType(parameter)); if (!erased) return false;
  if (const auto* fixed = std::get_if<ast::FixedArrayType>(&semanticType(argument))) return !erased->element || sameType(*erased->element, fixed->element);
  if (const auto* actual = std::get_if<ast::ArrayParameterType>(&semanticType(argument))) return !erased->element || (actual->element && sameType(*erased->element, *actual->element));
  return false;
}
bool Lowerer::expressionContains(ast::ExprId id, ast::DeclId declaration, std::set<std::uint32_t>& seen) {
  if (!seen.insert(id.value).second) return false;
  const auto& e = expression(id);
  if (const auto* ref = std::get_if<ast::DeclRefExpr>(&e.payload))
    return ref->declaration.value == declaration.value;
  bool found = false;
  auto visit = [&](ast::ExprId child) { if (!found) found = expressionContains(child, declaration, seen); };
  std::visit(Visit{
    [&](const ast::BoolLiteral&) {}, [&](const ast::CharLiteral&) {},
    [&](const ast::IntLiteral&) {}, [&](const ast::FloatLiteral&) {},
    [&](const ast::StringLiteral&) {}, [&](const ast::NoneLiteral&) {},
    [&](const ast::DeclRefExpr&) {},
    [&](const ast::ArrayLiteral& n) { for (auto v : n.elements) visit(v); },
    [&](const ast::ReadExpr& n) { visit(n.place); },
    [&](const ast::UnaryExpr& n) { visit(n.operand); },
    [&](const ast::BinaryExpr& n) { visit(n.left); visit(n.right); },
    [&](const ast::ConvertExpr& n) { visit(n.operand); },
    [&](const ast::MaterializeTemporaryExpr& n) { visit(n.value); },
    [&](const ast::BindReferenceExpr& n) { visit(n.place); },
    [&](const ast::AssignExpr& n) { visit(n.target); visit(n.value); },
    [&](const ast::MultiAssignExpr& n) { for (auto v : n.targets) visit(v); for (auto v : n.values) visit(v); },
    [&](const ast::CallExpr& n) {
      if (n.receiver) visit(*n.receiver);
      for (const auto& argument : n.arguments) visit(argument.expression);
    },
    [&](const ast::ConstructExpr& n) { for (const auto& argument : n.arguments) visit(argument.expression); },
    [&](const ast::FieldExpr& n) { visit(n.object); },
    [&](const ast::IndexExpr& n) { visit(n.object); for (auto v : n.indices) visit(v); },
    [&](const ast::StringSliceExpr& n) { visit(n.string); visit(n.begin); visit(n.end); },
    [&](const ast::BlockExpr&) { /* statement roots are checked separately */ },
    [&](const ast::IfExpr& n) { visit(n.condition); visit(n.then_block); if (n.else_branch) visit(*n.else_branch); },
    [&](const ast::MatchExpr& n) {
      visit(n.subject);
      for (const auto& arm : n.arms) {
        std::visit(Visit{
          [&](const ast::ValuePattern& p) { visit(p.value); },
          [&](const ast::PredicatePattern& p) { visit(p.condition); }
        }, arm.pattern);
        visit(arm.body);
      }
      if (n.else_block) visit(*n.else_block);
    },
    [&](const ast::AwaitExpr& n) { visit(n.task); }
  }, e.payload);
  return found;
}
bool Lowerer::localVariableHasSafeUses(ast::DeclId variable) {
  auto contains = [&](ast::ExprId id) {
    std::set<std::uint32_t> seen;
    return expressionContains(id, variable, seen);
  };
  std::function<bool(ast::ExprId)> safeValue;
  std::function<bool(ast::ExprId)> safeObject;
  safeObject = [&](ast::ExprId id) -> bool {
    if (!contains(id)) return true;
    const auto& e = expression(id);
    if (const auto* ref = std::get_if<ast::DeclRefExpr>(&e.payload)) return ref->declaration.value == variable.value;
    if (const auto* read = std::get_if<ast::ReadExpr>(&e.payload)) return safeObject(read->place);
    if (const auto* field = std::get_if<ast::FieldExpr>(&e.payload)) return safeObject(field->object);
    if (const auto* index = std::get_if<ast::IndexExpr>(&e.payload)) {
      if (!safeObject(index->object)) return false;
      for (auto child : index->indices) if (!safeValue(child)) return false;
      return true;
    }
    if (const auto* call = std::get_if<ast::CallExpr>(&e.payload)) {
      if (!call->receiver || !safeObject(*call->receiver)) return false;
      for (const auto& argument : call->arguments) if (!safeValue(argument.expression)) return false;
      return true;
    }
    return false;
  };
  safeValue = [&](ast::ExprId id) -> bool {
    if (!contains(id)) return true;
    const auto& e = expression(id);
    if (std::holds_alternative<ast::DeclRefExpr>(e.payload)) return false;
    if (const auto* index = std::get_if<ast::IndexExpr>(&e.payload)) {
      if (!safeObject(index->object)) return false;
      for (auto child : index->indices) if (!safeValue(child)) return false;
      return true;
    }
    if (const auto* field = std::get_if<ast::FieldExpr>(&e.payload)) return safeObject(field->object);
    if (const auto* call = std::get_if<ast::CallExpr>(&e.payload)) {
      if (!call->receiver || !safeObject(*call->receiver)) return false;
      for (const auto& argument : call->arguments) if (!safeValue(argument.expression)) return false;
      return true;
    }
    if (const auto* read = std::get_if<ast::ReadExpr>(&e.payload)) {
      if (!contains(read->place)) return true;
      if (std::holds_alternative<ast::DeclRefExpr>(expression(read->place).payload)) return false;
      return safeObject(read->place);
    }
    if (const auto* binary = std::get_if<ast::BinaryExpr>(&e.payload)) return safeValue(binary->left) && safeValue(binary->right);
    if (const auto* unary = std::get_if<ast::UnaryExpr>(&e.payload)) return safeValue(unary->operand);
    if (const auto* convert = std::get_if<ast::ConvertExpr>(&e.payload)) return safeValue(convert->operand);
    if (const auto* materialize = std::get_if<ast::MaterializeTemporaryExpr>(&e.payload)) return safeValue(materialize->value);
    if (const auto* assign = std::get_if<ast::AssignExpr>(&e.payload)) {
      if (contains(assign->target)) return false;
      return safeValue(assign->value);
    }
    if (const auto* multi = std::get_if<ast::MultiAssignExpr>(&e.payload)) {
      for (auto target : multi->targets) if (contains(target)) return false;
      for (auto value : multi->values) if (!safeValue(value)) return false;
      return true;
    }
    if (const auto* block = std::get_if<ast::BlockExpr>(&e.payload)) {
      for (auto statement_id : block->statements) {
        if (!std::visit(Visit{
              [&](const ast::ExprStmt& n) { return safeValue(n.expression); },
              [&](const ast::DeclStmt& n) {
                const auto& d = declaration(n.declaration);
                const auto* v = std::get_if<ast::VariableDecl>(&d.payload);
                return !v || !v->initializer || safeValue(*v->initializer);
              },
              [&](const ast::ReturnStmt& n) { return !n.value || safeValue(*n.value); },
              [&](const ast::IfExpr&) { return true; },
              [&](const auto&) { return true; }
            }, statement(statement_id).payload)) return false;
      }
      return !block->tail || safeValue(*block->tail);
    }
    if (const auto* if_expr = std::get_if<ast::IfExpr>(&e.payload)) {
      return safeValue(if_expr->condition) && safeValue(if_expr->then_block) &&
             (!if_expr->else_branch || safeValue(*if_expr->else_branch));
    }
    if (const auto* await = std::get_if<ast::AwaitExpr>(&e.payload)) return safeValue(await->task);
    return false;
  };
  for (const auto& s : unit_.statements) {
    const bool safe = std::visit(Visit{
          [&](const ast::ExprStmt& n) { return safeValue(n.expression); },
          [&](const ast::DeclStmt& n) {
            const auto& d = declaration(n.declaration);
            const auto* v = std::get_if<ast::VariableDecl>(&d.payload);
            return !v || !v->initializer || safeValue(*v->initializer);
          },
          [&](const ast::WhileStmt& n) { return safeValue(n.condition) && safeValue(n.body); },
          [&](const ast::ForRangeStmt& n) {
            return safeValue(n.start) && safeValue(n.stop) && safeValue(n.step) && safeValue(n.body);
          },
          [&](const ast::ForEachStmt& n) { return safeObject(n.iterable) && safeValue(n.body); },
          [&](const ast::ReturnStmt& n) { return !n.value || safeValue(*n.value); },
          [&](const ast::YieldStmt& n) { return safeValue(n.value); },
          [&](const auto&) { return true; }
        }, s.payload);
    if (!safe) return false;
  }
  return true;
}
bool Lowerer::stackClassSafe(ast::DeclId id) {
  const auto* c = std::get_if<ast::ClassDecl>(&declaration(id).payload);
  if (!c) return false;
  if (c->base && !stackClassSafe(c->base->declaration)) return false;
  for (auto member : c->members) {
    const auto& d = declaration(member);
    const auto* v = std::get_if<ast::VariableDecl>(&d.payload);
    if (!v || v->storage != ast::Storage::InstanceField) continue;
    const auto& t = semanticType(v->type);
    const auto* builtin = std::get_if<ast::BuiltinType>(&t);
    if (!builtin || static_cast<unsigned>(builtin->kind) > static_cast<unsigned>(ast::BuiltinKind::Float)) return false;
  }
  return true;
}
bool Lowerer::stackValue(ast::ExprId id) {
  if (stack_expressions_.count(id.value)) return true;
  const auto& e = expression(id);
  if (const auto* ref = std::get_if<ast::DeclRefExpr>(&e.payload))
    return stack_variables_.count(ref->declaration.value) != 0;
  if (const auto* read = std::get_if<ast::ReadExpr>(&e.payload)) return stackValue(read->place);
  if (const auto* field = std::get_if<ast::FieldExpr>(&e.payload)) return stackValue(field->object);
  if (const auto* index = std::get_if<ast::IndexExpr>(&e.payload)) return stackValue(index->object);
  if (const auto* materialize = std::get_if<ast::MaterializeTemporaryExpr>(&e.payload)) return stackValue(materialize->value);
  if (const auto* convert = std::get_if<ast::ConvertExpr>(&e.payload)) return stackValue(convert->operand);
  return false;
}
bool Lowerer::stackArraySafe(ast::TypeId id) {
  const auto* fixed = std::get_if<ast::FixedArrayType>(&semanticType(id));
  if (!fixed || fixed->dimensions.empty()) return false;
  const auto* element = std::get_if<ast::BuiltinType>(&semanticType(fixed->element));
  if (!element || static_cast<unsigned>(element->kind) > static_cast<unsigned>(ast::BuiltinKind::Float)) return false;
  std::uint64_t count = 1;
  for (auto dimension : fixed->dimensions) {
    if (!dimension || count > (1ULL << 20) / dimension) return false;
    count *= dimension;
  }
  return count <= (1ULL << 20);
}
void Lowerer::collectStackAllocations() {
  for (std::uint32_t i = 1; i <= unit_.declarations.size(); ++i) {
    const auto& d = unit_.declarations[i-1];
    const auto* v = std::get_if<ast::VariableDecl>(&d.payload);
    if (!v || v->storage != ast::Storage::Local || v->binding != ast::BindingMode::Value ||
        !v->initializer || borrowed_slots_.count(i)) continue;
    const auto& initializer = expression(*v->initializer);
    if (!localVariableHasSafeUses({i})) continue;
    ast::ExprId allocation = *v->initializer;
    // Strip value-preserving wrappers around the actual allocation.
    for (int depth = 0; depth < 2; ++depth) {
      const auto& current = expression(allocation);
      if (const auto* convert = std::get_if<ast::ConvertExpr>(&current.payload)) allocation = convert->operand;
      else if (const auto* materialize = std::get_if<ast::MaterializeTemporaryExpr>(&current.payload)) allocation = materialize->value;
      else break;
    }
    const auto& allocated = expression(allocation);
    if (std::holds_alternative<ast::ArrayLiteral>(allocated.payload) && stackArraySafe(v->type)) {
      stack_variables_.insert(i); stack_expressions_.insert(allocation.value);
    } else if (std::holds_alternative<ast::StringLiteral>(allocated.payload) && builtin(v->type, ast::BuiltinKind::String)) {
      stack_variables_.insert(i); stack_expressions_.insert(allocation.value);
    } else if (const auto* object = std::get_if<ast::ConstructExpr>(&allocated.payload);
               object && stackClassSafe(object->class_decl)) {
      stack_variables_.insert(i); stack_expressions_.insert(allocation.value);
    }
  }
  for (std::uint32_t i = 1; i <= unit_.expressions.size(); ++i) {
    const auto* object = std::get_if<ast::ConstructExpr>(&unit_.expressions[i-1].payload);
    if (!object) continue;
    ++class_constructs_[object->class_decl.value];
    if (stack_expressions_.count(i)) ++class_stack_constructs_[object->class_decl.value];
  }
  for (const auto& entry : class_constructs_) {
    if (entry.second == class_stack_constructs_[entry.first] && stackClassSafe({entry.first}))
      stack_classes_.insert(entry.first);
  }
}
bool Lowerer::parameterEscapes(ast::DeclId parameter) {
  auto contains = [&](ast::ExprId id) {
    std::set<std::uint32_t> seen;
    return expressionContains(id, parameter, seen);
  };
  for (std::uint32_t i = 1; i <= unit_.expressions.size(); ++i) {
    const auto& e = unit_.expressions[i-1];
    if (!contains({i})) continue;
    if (const auto* call = std::get_if<ast::CallExpr>(&e.payload)) {
      if (call->receiver && contains(*call->receiver)) return true;
      for (const auto& argument : call->arguments) if (contains(argument.expression)) return true;
    }
    if (const auto* bind = std::get_if<ast::BindReferenceExpr>(&e.payload); bind && contains(bind->place)) return true;
    if (const auto* object = std::get_if<ast::ConstructExpr>(&e.payload)) {
      for (const auto& argument : object->arguments) if (contains(argument.expression)) return true;
    }
  }
  for (const auto& s : unit_.statements) {
    if (const auto* ret = std::get_if<ast::ReturnStmt>(&s.payload); ret && ret->value &&
        expression(*ret->value).info.category != ast::Category::Value && contains(*ret->value)) return true;
  }
  return false;
}
void Lowerer::collectRawReferences() {
  auto scalar = [&](ast::TypeId id) {
    const auto* builtin = std::get_if<ast::BuiltinType>(&semanticType(id));
    return builtin && static_cast<unsigned>(builtin->kind) <= static_cast<unsigned>(ast::BuiltinKind::Float);
  };
  struct State { bool seen = false; bool unsafe = false; };
  std::map<std::uint32_t, State> states;
  for (std::uint32_t i = 1; i <= unit_.expressions.size(); ++i) {
    const auto* call = std::get_if<ast::CallExpr>(&unit_.expressions[i-1].payload);
    if (!call || call->dispatch == ast::DispatchKind::Virtual) continue;
    const auto& callee = function(call->callee);
    if (callee.linkage != ast::Linkage::Internal || callee.execution != ast::ExecutionKind::Sync) continue;
    for (std::size_t j = 0; j < callee.parameters.size(); ++j) {
      const auto& parameter = variable(callee.parameters[j]);
      if (parameter.binding == ast::BindingMode::Value || !scalar(parameter.type)) continue;
      auto& state = states[callee.parameters[j].value]; state.seen = true;
      if (j >= call->arguments.size()) { state.unsafe = true; continue; }
      const auto& argument = call->arguments[j];
      const auto& input = expression(argument.expression);
      if (input.info.category != ast::Category::Borrow) { state.unsafe = true; continue; }
      const auto* bind = std::get_if<ast::BindReferenceExpr>(&input.payload);
      if (!bind) { state.unsafe = true; continue; }
      const auto* ref = std::get_if<ast::DeclRefExpr>(&expression(bind->place).payload);
      if (!ref) { state.unsafe = true; continue; }
      const auto& variable_decl = variable(ref->declaration);
      if (variable_decl.storage != ast::Storage::Local || variable_decl.binding != ast::BindingMode::Value ||
          !scalar(variable_decl.type)) { state.unsafe = true; continue; }
    }
  }
  for (const auto& entry : states)
    if (entry.second.seen && !entry.second.unsafe && !parameterEscapes({entry.first}))
      raw_reference_params_.insert(entry.first);
}
void Lowerer::initializeRootSlot(Value& address, const Type& type, bool register_root) {
  if (type.kind() != TypeKind::Pointer && !type.isAggregate()) return;
  // This only initializes the GC bookkeeping representation. It does not mark a
  // Nova binding initialized or authorize a source-level read.
  if (type.kind() == TypeKind::Pointer) builder().store(context().nullPointer(), address);
  else {
    auto& first = builder().addressElement(address, type, {0}); builder().store(context().nullPointer(), first);
    auto& second = builder().addressElement(address, type, {1});
    if (&type == &arrayType()) builder().store(context().nullPointer(), second);
    else builder().store(integer(64, 0), second);
  }
  if (register_root && roots_ && !async_)
    (void)rt("root_slot", context().voidType(), {roots_, &address, &integer(32, type.kind() == TypeKind::Pointer ? 1 : &type == &arrayType() ? 3 : 2)});
}
bool Lowerer::managedType(ast::TypeId id) {
  const auto& t = semanticType(id);
  if (const auto* value = std::get_if<ast::BuiltinType>(&t))
    return value->kind == ast::BuiltinKind::String;
  // Classes, tasks, streams and arrays own or reference GC-managed storage.
  return true;
}
void Lowerer::scanManagedType(ast::TypeId id) {
  if (managedType(id)) scan_managed_ = true;
}
void Lowerer::scanManagedDecl(ast::DeclId id) {
  const auto& d = declaration(id);
  if (const auto* v = std::get_if<ast::VariableDecl>(&d.payload)) {
    if (!stack_variables_.count(id.value)) scanManagedType(v->type);
    if (v->binding != ast::BindingMode::Value && managedType(v->type)) { scan_managed_ = true; scan_borrowing_ = true; }
    if (v->initializer) scanManagedExpr(*v->initializer);
  }
}
void Lowerer::scanManagedExpr(ast::ExprId id) {
  if (!scan_expr_.insert(id.value).second) return;
  const auto& e = expression(id);
  const bool stack_allocation = stack_expressions_.count(id.value) != 0;
  if (e.info.category == ast::Category::Borrow && managedType(e.info.type)) scan_borrowing_ = true;
  if (e.info.category == ast::Category::Borrow && managedType(e.info.type)) scan_managed_ = true;
  if (!stack_allocation && !stackValue(id)) scanManagedType(e.info.type);
  std::visit(Visit{
    [&](const ast::BoolLiteral&) {},
    [&](const ast::CharLiteral&) {},
    [&](const ast::IntLiteral&) {},
    [&](const ast::FloatLiteral&) {},
    [&](const ast::StringLiteral&) { if (!stack_allocation) scan_managed_ = true; },
    [&](const ast::NoneLiteral&) {},
    [&](const ast::ArrayLiteral& n) { if (!stack_allocation) scan_managed_ = true; for (auto v : n.elements) scanManagedExpr(v); },
    [&](const ast::DeclRefExpr& n) { scanManagedDecl(n.declaration); },
    [&](const ast::ReadExpr& n) { scanManagedExpr(n.place); },
    [&](const ast::UnaryExpr& n) { scanManagedExpr(n.operand); },
    [&](const ast::BinaryExpr& n) { scanManagedExpr(n.left); scanManagedExpr(n.right); },
    [&](const ast::ConvertExpr& n) { scanManagedExpr(n.operand); },
    [&](const ast::MaterializeTemporaryExpr& n) { scanManagedExpr(n.value); },
    [&](const ast::BindReferenceExpr& n) { if (managedType(e.info.type)) { scan_borrowing_ = true; scan_managed_ = true; } scanManagedExpr(n.place); },
    [&](const ast::AssignExpr& n) {
      if (const auto* ref = std::get_if<ast::DeclRefExpr>(&expression(n.target).payload)) assigned_.insert(ref->declaration.value);
      scanManagedExpr(n.target); scanManagedExpr(n.value);
    },
    [&](const ast::MultiAssignExpr& n) {
      for (auto v : n.targets) {
        if (const auto* ref = std::get_if<ast::DeclRefExpr>(&expression(v).payload)) assigned_.insert(ref->declaration.value);
        scanManagedExpr(v);
      }
      for (auto v : n.values) scanManagedExpr(v);
    },
    [&](const ast::CallExpr& n) {
      if (n.receiver) scanManagedExpr(*n.receiver);
      for (const auto& argument : n.arguments) scanManagedExpr(argument.expression);
    },
    [&](const ast::ConstructExpr& n) {
      if (!stack_allocation) scan_managed_ = true;
      for (const auto& argument : n.arguments) scanManagedExpr(argument.expression);
    },
    [&](const ast::FieldExpr& n) { scanManagedExpr(n.object); scanManagedDecl(n.field); },
    [&](const ast::IndexExpr& n) { scanManagedExpr(n.object); for (auto v : n.indices) scanManagedExpr(v); },
    [&](const ast::StringSliceExpr& n) { scan_managed_ = true; scanManagedExpr(n.string); scanManagedExpr(n.begin); scanManagedExpr(n.end); },
    [&](const ast::BlockExpr& n) {
      for (auto s : n.statements) scanManagedStmt(s);
      if (n.tail) scanManagedExpr(*n.tail);
    },
    [&](const ast::IfExpr& n) {
      scanManagedExpr(n.condition); scanManagedExpr(n.then_block);
      if (n.else_branch) scanManagedExpr(*n.else_branch);
    },
    [&](const ast::MatchExpr& n) {
      scanManagedExpr(n.subject);
      for (const auto& arm : n.arms) {
        std::visit(Visit{
          [&](const ast::ValuePattern& p) { scanManagedExpr(p.value); },
          [&](const ast::PredicatePattern& p) { scanManagedExpr(p.condition); }
        }, arm.pattern);
        scanManagedExpr(arm.body);
      }
      if (n.else_block) scanManagedExpr(*n.else_block);
    },
    [&](const ast::AwaitExpr& n) { scan_managed_ = true; scanManagedExpr(n.task); }
  }, e.payload);
}
void Lowerer::scanManagedStmt(ast::StmtId id) {
  if (!scan_stmt_.insert(id.value).second) return;
  std::visit(Visit{
    [&](const ast::ExprStmt& n) { scanManagedExpr(n.expression); },
    [&](const ast::DeclStmt& n) { scanManagedDecl(n.declaration); },
    [&](const ast::WhileStmt& n) { scanManagedExpr(n.condition); scanManagedExpr(n.body); },
    [&](const ast::ForRangeStmt& n) {
      scanManagedDecl(n.variable); scanManagedExpr(n.start); scanManagedExpr(n.stop);
      scanManagedExpr(n.step); scanManagedExpr(n.body);
    },
    [&](const ast::ForEachStmt& n) {
      scanManagedDecl(n.variable);
      if (n.kind == ast::IterableKind::Stream) scan_managed_ = true;
      scanManagedExpr(n.iterable); scanManagedExpr(n.body);
    },
    [&](const ast::ReturnStmt& n) { if (n.value) scanManagedExpr(*n.value); },
    [&](const ast::BreakStmt&) {},
    [&](const ast::ContinueStmt&) {},
    [&](const ast::YieldStmt& n) { scan_managed_ = true; scanManagedExpr(n.value); }
  }, statement(id).payload);
}
bool Lowerer::functionNeedsManaged(ast::DeclId id) {
  scan_expr_.clear(); scan_stmt_.clear(); assigned_.clear(); scan_managed_ = false; scan_borrowing_ = false;
  const auto& f = function(id);
  const auto& declaration_node = declaration(id);
  const bool stack_constructor = f.is_constructor && declaration_node.owner_class &&
                                 stack_classes_.count(declaration_node.owner_class->value) != 0;
  bool needs = f.execution != ast::ExecutionKind::Sync || (f.is_constructor && !stack_constructor);
  scanManagedType(f.result.type);
  for (auto p : f.parameters) {
    // A self pointer is already owned/rooted by its caller. A method that only
    // reads scalar fields does not need a fresh root token or region; managed
    // expressions in the body are still discovered by scanManagedExpr.
    if (f.self_parameter && p.value == f.self_parameter->value) continue;
    const auto& v = variable(p);
    scanManagedType(v.type);
    if (v.binding != ast::BindingMode::Value && managedType(v.type)) { scan_managed_ = true; scan_borrowing_ = true; }
    if (v.initializer) scanManagedExpr(*v.initializer);
  }
  if (f.body) scanManagedExpr(*f.body);
  return needs || scan_managed_;
}
bool Lowerer::functionNeedsBorrowing(ast::DeclId id) {
  scan_expr_.clear(); scan_stmt_.clear(); assigned_.clear(); scan_managed_ = false; scan_borrowing_ = false;
  const auto& f = function(id);
  for (auto p : f.parameters) {
    if (f.self_parameter && p.value == f.self_parameter->value) continue;
    const auto& v = variable(p);
    if (v.binding != ast::BindingMode::Value && managedType(v.type)) scan_borrowing_ = true;
    if (v.initializer) scanManagedExpr(*v.initializer);
  }
  if (f.body) scanManagedExpr(*f.body);
  return scan_borrowing_;
}
void Lowerer::entrypoint() {
  std::optional<ast::DeclId> main;
  for(std::uint32_t i=1;i<=unit_.declarations.size();++i) {
    const auto& d=unit_.declarations[i-1]; const auto* f=std::get_if<ast::FunctionDecl>(&d.payload);
    if(!f || !primary_.count(d.module.value) || d.owner_class || d.name!="main")continue;
    if(main)fail("lowering_invalid_ast","executable must have exactly one Nova main");
    if(!f->parameters.empty()||!builtin(f->result.type,ast::BuiltinKind::Int)||f->result.mode!=ast::ResultMode::Value||f->execution==ast::ExecutionKind::Generator)fail("lowering_invalid_ast","main must have no parameters and return int");
    main=ast::DeclId{i};
  }
  if(!main)fail("lowering_invalid_ast","executable has no Nova main");
  auto* target=functions_.at(main->value);
  if(options_.abi_record) {
    target->setLinkage(ir::Linkage::External);
    bool listed=false;for(const auto& symbol:output_.exports)listed|=symbol.declaration==main->value && symbol.symbol==target->name();
    if(!listed)output_.exports.push_back({main->value,target->name(),signature(*target)});
  }
  if(target->name()=="main")fail("lowering_invalid_ast","Nova main symbol collides with the C entry adapter");
  auto& entry=module().addFunction("main",context().intType(32),{});function_=&entry;block_=&entry.addBlock();roots_=nullptr;
  auto& value=builder().call(*target,{});Value* status=&value;
  if(function(*main).execution==ast::ExecutionKind::Async) status=&rt("run_main",context().intType(32),{&value});
  auto& exit=builder().binary(Opcode::And,*status,integer(32,255));builder().ret(exit);
  output_.exports.push_back({main->value,"main","i32()"});function_=nullptr;block_=nullptr;
}
std::string Lowerer::semanticName(ast::TypeId id) {
  const auto& t=semanticType(id);
  if(auto* b=std::get_if<ast::BuiltinType>(&t)) {
    static const char* names[]={"void","bool","char","int","float","string"}; return names[static_cast<unsigned>(b->kind)];
  }
  if(auto* c=std::get_if<ast::ClassType>(&t)) {
    const auto& d=declaration(c->declaration); const auto& m=lookup(unit_.modules,d.module,"class module");return m.package_name+"::"+m.module_name+"::"+d.name;
  }
  if(auto* a=std::get_if<ast::FixedArrayType>(&t)) {
    std::string name="array["+semanticName(a->element)+"|";
    for(std::size_t i=0;i<a->dimensions.size();++i){if(i)name+=',';name+=std::to_string(a->dimensions[i]);}return name+']';
  }
  if(auto* a=std::get_if<ast::ArrayParameterType>(&t))return a->element?"array["+semanticName(*a->element)+"]":"array";
  return std::holds_alternative<ast::TaskType>(t)?"task":"stream";
}
