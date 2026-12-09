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
  auto& table = heap(24 + layout.methods.size()*8, 8, {});
  auto& name = stringLiteral(declaration(id).name); writeAt(table, 0, name);
  Value* hook = &context().nullPointer();
  for (auto method : layout.methods) if (declaration({method}).name == "__to_string__") {
    const auto& f = function({method});
    if (!f.parameters.empty() || !builtin(f.result.type, ast::BuiltinKind::String) || f.execution != ast::ExecutionKind::Sync) fail("lowering_invalid_ast", "invalid __to_string__ hook signature");
    hook = functions_.at(method);
  }
  writeAt(table, 16, *hook);
  for (std::size_t i = 0; i < layout.methods.size(); ++i) writeAt(table, 24+i*8, *functions_.at(layout.methods[i]));
  writeAt(object, 0, table);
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
Value* Lowerer::construct(const ast::ConstructExpr& n) {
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
  auto& object = heap(layout.size, layout.alignment, layout.pointers);
  installVtable(object, n.class_decl);
  arguments.insert(arguments.begin(), &object);
  mark(builder().call(*functions_.at(n.constructor.value), arguments)); return &object;
}
Value& Lowerer::assembleArray(Value& data, Value& shape) {
  auto& temporary = slot(arrayType());
  auto& p = builder().addressElement(temporary, arrayType(), {0}); builder().store(data, p);
  auto& s = builder().addressElement(temporary, arrayType(), {1}); builder().store(shape, s);
  return builder().load(arrayType(), temporary);
}
Value& Lowerer::arrayPart(Value& value, unsigned index) {
  auto& temporary = slot(arrayType()); builder().store(value, temporary);
  auto& address = builder().addressElement(temporary, arrayType(), {index}); return builder().load(context().pointerType(), address);
}
Value& Lowerer::shapeValue(Value& shape, std::size_t index) { return readAt(shape, index*8, context().intType(64)); }
Value* Lowerer::arrayLiteral(const ast::ArrayLiteral& n, ast::TypeId id) {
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
  auto& data = heap(count*stride, valueAlign(fixed->element), pointers, stride, count);
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (!sameType(expression(n.elements[i]).info.type, fixed->element)) fail("lowering_invalid_ast", "array element requires explicit conversion");
    writeAt(data, i*stride, requireValue(values[i]));
  }
  // Shape is immutable module storage: rank, total count, then dimensions.
  std::string bytes;
  auto append = [&](std::uint64_t value) { for (unsigned b = 0; b < 8; ++b) bytes += static_cast<char>((value >> (b*8)) & 255); };
  append(fixed->dimensions.size()); append(count); for (auto dimension : fixed->dimensions) append(dimension);
  auto& shape = module().addData(".nova.shape." + std::to_string(data_count_++), std::move(bytes));
  return &assembleArray(data, shape);
}
Value* Lowerer::arrayIndex(const ast::IndexExpr& n) {
  const auto& semantic = semanticType(expression(n.object).info.type);
  std::optional<ast::TypeId> element;
  if (auto* fixed = std::get_if<ast::FixedArrayType>(&semantic)) element = fixed->element;
  if (auto* parameter = std::get_if<ast::ArrayParameterType>(&semantic)) element = parameter->element;
  if (!element) fail("lowering_invalid_ast", "erased array parameters cannot be indexed");
  auto* object = emit(n.object); if (block_->terminated()) return nullptr;
  if (expression(n.object).info.category != ast::Category::Value) {if(expression(n.object).info.category==ast::Category::Borrow)object=&borrowAddress(requireValue(object));object=&builder().load(arrayType(),requireValue(object));}
  auto& data = arrayPart(requireValue(object), 0); auto& shape = arrayPart(requireValue(object), 1);
  auto& rank = shapeValue(shape, 0); auto& wrong_rank = builder().compare(Predicate::NE, rank, integer(64, static_cast<std::int64_t>(n.indices.size())));
  guard(wrong_rank, "NOVA-R-BOUNDS", options_.runtime.bounds_code);
  Value* linear = &integer(64, 0);
  for (std::size_t i = 0; i < n.indices.size(); ++i) {
    auto* value = emit(n.indices[i]); if (block_->terminated()) return nullptr;
    if (!builtin(expression(n.indices[i]).info.type, ast::BuiltinKind::Int)) fail("lowering_invalid_ast", "array index must be int");
    auto& dimension = shapeValue(shape, i+2); auto& index = builder().cast(Opcode::SExt, requireValue(value), context().intType(64));
    auto& outside = builder().compare(Predicate::UGE, index, dimension); guard(outside, "NOVA-R-BOUNDS", options_.runtime.bounds_code);
    auto& row = builder().mul(*linear, dimension); linear = &builder().add(row, index);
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
void Lowerer::initializeRootSlot(Value& address, const Type& type) {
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
  if (roots_ && !async_) (void)rt("root_slot", context().voidType(), {roots_, &address, &integer(32, type.kind() == TypeKind::Pointer ? 1 : &type == &arrayType() ? 3 : 2)});
}
void Lowerer::scanManagedType(ast::TypeId id) {
  const auto& t = type(id);
  if (t.kind() == TypeKind::Pointer || t.isAggregate()) scan_managed_ = true;
}
void Lowerer::scanManagedDecl(ast::DeclId id) {
  const auto& d = declaration(id);
  if (const auto* v = std::get_if<ast::VariableDecl>(&d.payload)) {
    scanManagedType(v->type);
    if (v->binding != ast::BindingMode::Value) scan_managed_ = true;
    if (v->initializer) scanManagedExpr(*v->initializer);
  }
}
void Lowerer::scanManagedExpr(ast::ExprId id) {
  if (!scan_expr_.insert(id.value).second) return;
  const auto& e = expression(id);
  if (e.info.category == ast::Category::Borrow) scan_managed_ = true;
  scanManagedType(e.info.type);
  std::visit(Visit{
    [&](const ast::BoolLiteral&) {},
    [&](const ast::CharLiteral&) {},
    [&](const ast::IntLiteral&) {},
    [&](const ast::FloatLiteral&) {},
    [&](const ast::StringLiteral&) { scan_managed_ = true; },
    [&](const ast::NoneLiteral&) {},
    [&](const ast::ArrayLiteral& n) { scan_managed_ = true; for (auto v : n.elements) scanManagedExpr(v); },
    [&](const ast::DeclRefExpr& n) { scanManagedDecl(n.declaration); },
    [&](const ast::ReadExpr& n) { scanManagedExpr(n.place); },
    [&](const ast::UnaryExpr& n) { scanManagedExpr(n.operand); },
    [&](const ast::BinaryExpr& n) { scanManagedExpr(n.left); scanManagedExpr(n.right); },
    [&](const ast::ConvertExpr& n) { scanManagedExpr(n.operand); },
    [&](const ast::MaterializeTemporaryExpr& n) { scanManagedExpr(n.value); },
    [&](const ast::BindReferenceExpr& n) { scan_managed_ = true; scanManagedExpr(n.place); },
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
      scan_managed_ = true;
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
  scan_expr_.clear(); scan_stmt_.clear(); assigned_.clear(); scan_managed_ = false;
  const auto& f = function(id);
  bool needs = f.execution != ast::ExecutionKind::Sync || f.is_constructor || f.self_parameter.has_value();
  scanManagedType(f.result.type);
  for (auto p : f.parameters) {
    const auto& v = variable(p);
    scanManagedType(v.type);
    if (v.binding != ast::BindingMode::Value) scan_managed_ = true;
    if (v.initializer) scanManagedExpr(*v.initializer);
  }
  if (f.body) scanManagedExpr(*f.body);
  return needs || scan_managed_;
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
