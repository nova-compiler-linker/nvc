// Behavioral cases beyond the scalar/control-flow smoke tests.
ast::ExprId bind(Fixture& f, ast::ExprId p, ast::BindingMode mode=ast::BindingMode::MutableAlias) {
  return f.expr(f.unit.expressions[p.value-1].info.type,ast::BindReferenceExpr{p,mode},ast::Category::Borrow,mode==ast::BindingMode::MutableAlias);
}
void references() {
  Fixture f; auto callee=f.function("increment"); auto p=f.parameter(callee,"p",f.int_t,ast::BindingMode::MutableAlias);
  f.body(callee,{f.stmt(ast::ExprStmt{f.assign(p,f.binary(ast::BinaryOp::Add,f.read(p),f.number(1)))}),f.ret(callee,f.read(p))});
  auto entry=f.function();auto x=f.variable("x",f.int_t,f.number(41));
  f.body(entry,{f.stmt(ast::DeclStmt{x}),f.ret(entry,f.call(callee,{bind(f,f.place(x))}))});
  auto reference_text=emit(f,"reference_call");
  CHECK(reference_text.find("__nova_rt_v1_roots_enter")==std::string::npos);
  CHECK(reference_text.find("__nova_rt_v1_region_enter")==std::string::npos);

  Fixture r;auto identity=r.function("identity"); r.fn(identity).result.mode=ast::ResultMode::MutableBorrow;
  auto param=r.parameter(identity,"p",r.int_t,ast::BindingMode::MutableAlias);
  auto result=bind(r,r.place(param));r.unit.borrows.push_back({ast::BorrowOriginKind::ParameterBorrow,param,std::nullopt,r.fn(identity).function_scope,{},ast::LifetimeCheck::RequiresRuntimeValidation});
  r.unit.expressions[result.value-1].info.borrow=ast::BorrowId{1};r.body(identity,{r.ret(identity,result)});
  auto main=r.function();auto local=r.variable("x",r.int_t,r.number(42));auto call=r.call(identity,{bind(r,r.place(local))});
  r.unit.expressions[call.value-1].info.category=ast::Category::Borrow;
  auto alias=r.variable("alias",r.int_t,call,ast::Storage::Local,ast::BindingMode::MutableAlias);
  r.body(main,{r.stmt(ast::DeclStmt{local}),r.stmt(ast::DeclStmt{alias}),r.ret(main,r.read(alias))});emit(r,"returned_reference");

  Fixture t;auto read=t.function("read");auto q=t.parameter(read,"q",t.int_t,ast::BindingMode::CallReadOnlyAlias);t.body(read,{t.ret(read,t.read(q))});
  auto e=t.function();auto temporary=t.expr(t.int_t,ast::MaterializeTemporaryExpr{t.number(42),t.scope()},ast::Category::Place);
  t.body(e,{t.ret(e,t.call(read,{bind(t,temporary,ast::BindingMode::CallReadOnlyAlias)}))});emit(t,"temporary_reference");

  Fixture priv;auto increment=priv.function("increment");priv.fn(increment).linkage=ast::Linkage::Internal;
  auto arg=priv.parameter(increment,"q",priv.int_t,ast::BindingMode::MutableAlias);
  priv.body(increment,{priv.stmt(ast::ExprStmt{priv.assign(arg,priv.binary(ast::BinaryOp::Add,priv.read(arg),priv.number(1)))}),priv.ret(increment,priv.read(arg))});
  auto pe=priv.function();auto px=priv.variable("x",priv.int_t,priv.number(41));
  priv.body(pe,{priv.stmt(ast::DeclStmt{px}),priv.ret(pe,priv.call(increment,{bind(priv,priv.place(px))}))});
  auto private_reference=emit(priv,"private_reference");
  CHECK(private_reference.find("__nova_rt_v1_borrow_create")==std::string::npos);
  CHECK(private_reference.find("__nova_rt_v1_borrow_address")==std::string::npos);
}
void views() {
  Fixture f;auto fn=f.function();auto owner=f.string("aéz");
  auto slice=f.expr(f.string_t,ast::StringSliceExpr{owner,f.number(1),f.number(3)},ast::Category::Borrow);
  f.unit.borrows.push_back({ast::BorrowOriginKind::View,std::nullopt,owner,f.scope(),{},ast::LifetimeCheck::ProvenStatic});
  f.unit.expressions[slice.value-1].info.borrow=ast::BorrowId{1};
  auto alias=f.variable("slice",f.string_t,slice,ast::Storage::Local,ast::BindingMode::ReadOnlyAlias);
  auto index=f.expr(f.char_t,ast::IndexExpr{f.read(alias),{f.number(1)}},ast::Category::Place);
  auto value=f.expr(f.int_t,ast::ConvertExpr{ast::ConversionKind::CharToInt,ast::ConversionOrigin::Explicit,f.readPlace(index)});
  f.body(fn,{f.stmt(ast::DeclStmt{alias}),f.ret(fn,value)});emit(f,"string_slice");
}
void aggregateConstants() {
  Fixture f;auto t=f.addType(ast::FixedArrayType{f.string_t,{2}});
  auto values=f.expr(t,ast::ArrayLiteral{{f.string("alpha"),f.string("é")}});
  auto global=f.variable("names",t,values,ast::Storage::GlobalConstant);
  auto fn=f.function();auto index=f.expr(f.string_t,ast::IndexExpr{f.read(global),{f.number(1)}},ast::Category::Place);
  auto byte=f.expr(f.char_t,ast::IndexExpr{f.readPlace(index),{f.number(1)}},ast::Category::Place);
  auto value=f.expr(f.int_t,ast::ConvertExpr{ast::ConversionKind::CharToInt,ast::ConversionOrigin::Explicit,f.readPlace(byte)});
  f.body(fn,{f.ret(fn,value)});emit(f,"global_strings");
  Fixture d;auto n=d.variable("number",d.float_t,d.floating(42.75),ast::Storage::GlobalConstant);auto main=d.function();
  auto cast=d.expr(d.int_t,ast::ConvertExpr{ast::ConversionKind::FloatToInt,ast::ConversionOrigin::Explicit,d.read(n)});
  d.body(main,{d.ret(main,cast)});emit(d,"global_float");
}
void arrayIteration() {
  Fixture f;auto fn=f.function();auto t=f.addType(ast::FixedArrayType{f.int_t,{3}});
  auto array=f.variable("a",t,f.expr(t,ast::ArrayLiteral{{f.number(10),f.number(12),f.number(20)}}));
  auto sum=f.variable("sum",f.int_t,f.number(0));auto item=f.variable("item",f.int_t);
  auto body=f.block({f.stmt(ast::ExprStmt{f.assign(sum,f.binary(ast::BinaryOp::Add,f.read(sum),f.read(item)))})});
  auto loop=f.stmt(ast::ForEachStmt{item,f.scope(),ast::IterableKind::Array,f.read(array),body});
  f.body(fn,{f.stmt(ast::DeclStmt{array}),f.stmt(ast::DeclStmt{sum}),loop,f.ret(fn,f.read(sum))});
  auto array_text=emit(f,"array_each");
  CHECK(array_text.find("__nova_rt_v1_allocate")==std::string::npos);
  CHECK(array_text.find("alloca [12 x i8]")!=std::string::npos);
}
void taskExits() {
  Fixture f;auto global=f.variable("counter",f.int_t,f.number(0),ast::Storage::StaticField);
  auto child=f.function("child",f.void_t,ast::ExecutionKind::Async);
  f.body(child,{f.stmt(ast::ExprStmt{f.assign(global,f.binary(ast::BinaryOp::Add,f.read(global),f.number(1)))}),f.stmt(ast::ReturnStmt{child,std::nullopt})});
  auto main=f.function("entry",f.int_t,ast::ExecutionKind::Async);auto inner=f.scope();
  auto block=f.block({f.stmt(ast::ExprStmt{f.call(child,{},inner)})},std::nullopt,inner);
  f.body(main,{f.stmt(ast::ExprStmt{block}),f.ret(main,f.read(global))});emit(f,"task_block_wait");

  Fixture r;auto worker=r.function("worker",r.int_t,ast::ExecutionKind::Async);r.body(worker,{r.ret(worker,r.number(21))});
  auto entry=r.function("entry",r.int_t,ast::ExecutionKind::Async);auto scope=r.scope();auto call=r.call(worker,{},scope);
  auto task=r.variable("task",r.unit.expressions[call.value-1].info.type,call);
  auto a=r.expr(r.int_t,ast::AwaitExpr{r.read(task)}),b=r.expr(r.int_t,ast::AwaitExpr{r.read(task)});
  r.body(entry,{r.stmt(ast::DeclStmt{task}),r.ret(entry,r.binary(ast::BinaryOp::Add,a,b))},scope);emit(r,"repeated_await");
}
void shortCircuit() {
  Fixture f;auto fn=f.function();auto p=f.parameter(fn,"p",f.int_t);
  auto unsafe=f.binary(ast::BinaryOp::Equal,f.binary(ast::BinaryOp::Divide,f.number(1),f.read(p)),f.number(1),f.bool_t);
  auto value=f.binary(ast::BinaryOp::Or,f.boolean(true),unsafe,f.bool_t);
  auto choose=f.expr(f.int_t,ast::IfExpr{value,f.block({},f.number(42)),f.block({},f.number(0))});
  f.body(fn,{f.ret(fn,choose)});emit(f,"short_circuit");
}
void taskLoopExits() {
  for(bool stop:{false,true}) {
    Fixture f;auto counter=f.variable("counter",f.int_t,f.number(0),ast::Storage::StaticField);
    auto child=f.function("child",f.void_t,ast::ExecutionKind::Async);
    f.body(child,{f.stmt(ast::ExprStmt{f.assign(counter,f.binary(ast::BinaryOp::Add,f.read(counter),f.number(1)))}),f.stmt(ast::ReturnStmt{child,std::nullopt})});
    auto main=f.function("entry",f.int_t,ast::ExecutionKind::Async);auto item=f.variable("i",f.int_t);auto body_scope=f.scope();
    auto loop=f.stmt(ast::ForRangeStmt{item,f.scope(),f.number(0),f.number(3),f.number(1),f.block({})});
    auto jump=stop?f.stmt(ast::BreakStmt{loop}):f.stmt(ast::ContinueStmt{loop});
    auto body=f.block({f.stmt(ast::ExprStmt{f.call(child,{},body_scope)}),jump},std::nullopt,body_scope);
    std::get<ast::ForRangeStmt>(f.unit.statements[loop.value-1].payload).body=body;
    f.body(main,{loop,f.ret(main,f.read(counter))});emit(f,stop?"task_break_wait":"task_continue_wait");
  }
}
void generatorChildren() {
  Fixture f;auto counter=f.variable("counter",f.int_t,f.number(0),ast::Storage::StaticField);
  auto child=f.function("child",f.void_t,ast::ExecutionKind::Async);
  f.body(child,{f.stmt(ast::ExprStmt{f.assign(counter,f.number(1))}),f.stmt(ast::ReturnStmt{child,std::nullopt})});
  auto gen=f.function("generate",f.int_t,ast::ExecutionKind::Generator);auto owner=f.scope();
  f.body(gen,{f.stmt(ast::ExprStmt{f.call(child,{},owner)}),f.stmt(ast::YieldStmt{gen,f.number(7)}),
    f.stmt(ast::ExprStmt{f.assign(counter,f.number(99))}),f.stmt(ast::ReturnStmt{gen,std::nullopt})},owner);
  auto main=f.function("entry",f.int_t,ast::ExecutionKind::Async);auto scope=f.scope();auto call=f.call(gen,{},scope);
  auto stream=f.variable("stream",f.unit.expressions[call.value-1].info.type,call);auto item=f.variable("i",f.int_t);
  auto loop=f.stmt(ast::ForEachStmt{item,f.scope(),ast::IterableKind::Stream,f.read(stream),f.block({})});
  auto body=f.block({f.stmt(ast::BreakStmt{loop})});std::get<ast::ForEachStmt>(f.unit.statements[loop.value-1].payload).body=body;
  f.body(main,{f.stmt(ast::DeclStmt{stream}),loop,f.ret(main,f.read(counter))},scope);emit(f,"generator_children");
}
void nativeBoundary() {
  Fixture f;auto native=f.function("echo",f.char_t);f.fn(native).linkage=ast::Linkage::ImportedNative;f.parameter(native,"c",f.char_t);
  f.options.symbols[native.value]="nvc_test_echo";
  auto entry=f.function();auto byte=f.expr(f.char_t,ast::ConvertExpr{ast::ConversionKind::IntToChar,ast::ConversionOrigin::Explicit,f.number(255)});
  auto result=f.expr(f.int_t,ast::ConvertExpr{ast::ConversionKind::CharToInt,ast::ConversionOrigin::Explicit,f.call(native,{byte})});
  f.body(entry,{f.ret(entry,result)});emit(f,"native_char");
  f.options.symbols.erase(native.value);CHECK(!lower(f.unit,f.options));
}
void borrowedGenerator() {
  Fixture f;auto gen=f.function("generate",f.int_t,ast::ExecutionKind::Generator);f.fn(gen).result.mode=ast::ResultMode::ReadOnlyBorrow;
  auto p=f.parameter(gen,"p",f.int_t,ast::BindingMode::ReadOnlyAlias);auto borrow=bind(f,f.place(p,false),ast::BindingMode::ReadOnlyAlias);
  f.unit.borrows.push_back({ast::BorrowOriginKind::ParameterBorrow,p,std::nullopt,f.fn(gen).function_scope,{},ast::LifetimeCheck::RequiresRuntimeValidation});f.unit.expressions[borrow.value-1].info.borrow=ast::BorrowId{1};
  f.body(gen,{f.stmt(ast::YieldStmt{gen,borrow}),f.stmt(ast::ReturnStmt{gen,std::nullopt})});
  auto main=f.function("entry",f.int_t,ast::ExecutionKind::Async);auto owner=f.scope();auto x=f.variable("x",f.int_t,f.number(42));
  auto call=f.call(gen,{bind(f,f.place(x,false),ast::BindingMode::ReadOnlyAlias)},owner);auto stream=f.variable("stream",f.unit.expressions[call.value-1].info.type,call);
  auto sum=f.variable("sum",f.int_t,f.number(0));auto item=f.variable("item",f.int_t,std::nullopt,ast::Storage::Local,ast::BindingMode::ReadOnlyAlias);
  auto body=f.block({f.stmt(ast::ExprStmt{f.assign(sum,f.read(item))})});auto loop=f.stmt(ast::ForEachStmt{item,f.scope(),ast::IterableKind::Stream,f.read(stream),body});
  f.body(main,{f.stmt(ast::DeclStmt{x}),f.stmt(ast::DeclStmt{sum}),f.stmt(ast::DeclStmt{stream}),loop,f.ret(main,f.read(sum))},owner);emit(f,"borrowed_generator");
}
void builtinOutputs() {
  Fixture f;auto input=f.function("input",f.void_t);f.fn(input).builtin=ast::BuiltinOperation::Input;
  auto main=f.function();auto a=f.variable("a",f.int_t),b=f.variable("b",f.int_t);
  auto call=f.expr(f.void_t,ast::CallExpr{input,ast::DispatchKind::Builtin,f.scope(),std::nullopt,ast::ParameterEffectKind::None,
    {{bind(f,f.place(a)),ast::BindingMode::MutableAlias,ast::ParameterEffectKind::InitializeOnNormalReturn},
     {bind(f,f.place(b)),ast::BindingMode::MutableAlias,ast::ParameterEffectKind::InitializeOnNormalReturn}},std::nullopt},ast::Category::Void);
  f.body(main,{f.stmt(ast::DeclStmt{a}),f.stmt(ast::DeclStmt{b}),f.stmt(ast::ExprStmt{call}),f.ret(main,f.binary(ast::BinaryOp::Add,f.read(a),f.read(b)))});emit(f,"input_outputs");
  Fixture r;auto format=r.function("format",r.void_t);r.fn(format).builtin=ast::BuiltinOperation::Format;
  auto length=r.function("length");r.fn(length).builtin=ast::BuiltinOperation::StringLength;
  auto entry=r.function();auto text=r.variable("text",r.string_t);
  auto write=r.expr(r.void_t,ast::CallExpr{format,ast::DispatchKind::Builtin,r.scope(),r.place(text),ast::ParameterEffectKind::InitializeOnNormalReturn,
    {{r.string(""),ast::BindingMode::Value,ast::ParameterEffectKind::None},{r.number(42),ast::BindingMode::Value,ast::ParameterEffectKind::None}},std::nullopt},ast::Category::Void);
  auto size=r.expr(r.int_t,ast::CallExpr{length,ast::DispatchKind::Builtin,r.scope(),r.read(text),ast::ParameterEffectKind::Read,{},std::nullopt});
  r.body(entry,{r.stmt(ast::DeclStmt{text}),r.stmt(ast::ExprStmt{write}),r.ret(entry,size)});emit(r,"format_output");
}
void borrowJoin() {
  Fixture f;auto fn=f.function();auto condition=f.parameter(fn,"condition",f.bool_t);
  auto a=f.variable("a",f.int_t,f.number(42)),b=f.variable("b",f.int_t,f.number(24));
  auto choose=f.expr(f.int_t,ast::IfExpr{f.read(condition),f.block({},bind(f,f.place(a))),f.block({},bind(f,f.place(b)))},ast::Category::Borrow,true);
  auto alias=f.variable("selected",f.int_t,choose,ast::Storage::Local,ast::BindingMode::MutableAlias);
  f.body(fn,{f.stmt(ast::DeclStmt{a}),f.stmt(ast::DeclStmt{b}),f.stmt(ast::DeclStmt{alias}),f.ret(fn,f.read(alias))});emit(f,"borrow_join");
}
