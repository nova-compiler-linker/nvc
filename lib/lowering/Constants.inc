// Independent constant evaluation uses checked language arithmetic, never the
// wrapping semantics of raw IR arithmetic or unsafe host narrowing conversions.
Lowerer::Constant Lowerer::evaluateConstant(ast::ExprId id) {
  const auto& e = expression(id); const auto* previous = current_; current_ = &e.node;
  if (!constant_active_.insert(id.value).second || constant_active_.size() > 512) fail("lowering_invalid_ast", "constant initializer cycle or excessive depth");
  auto integer_result = [&](std::int64_t value) -> Constant {
    if (builtin(e.info.type, ast::BuiltinKind::Int) && (value < std::numeric_limits<std::int32_t>::min() || value > std::numeric_limits<std::int32_t>::max())) fail("nova_integer_overflow", "NOVA-R-INT-OVERFLOW: constant arithmetic overflow");
    return {e.info.type,value};
  };
  auto result = std::visit(Visit{
    [&](const ast::IntLiteral& n) -> Constant { return integer_result(n.value); },
    [&](const ast::BoolLiteral& n) -> Constant { return integer_result(n.value); },
    [&](const ast::CharLiteral& n) -> Constant { if(n.value>127)fail("lowering_invalid_ast","source char literal must be ASCII"); return integer_result(n.value); },
    [&](const ast::FloatLiteral& n) -> Constant { double value; std::memcpy(&value,&n.binary64_bits,8); return {e.info.type,value}; },
    [&](const ast::StringLiteral& n) -> Constant { return {e.info.type,n.utf8_bytes}; },
    [&](const ast::DeclRefExpr& n) -> Constant {
      const auto& v=variable(n.declaration);
      if(v.storage!=ast::Storage::GlobalConstant || !v.initializer)fail("lowering_invalid_ast","constant expression refers to nonconstant storage");
      return evaluateConstant(*v.initializer);
    },
    [&](const ast::ArrayLiteral& n) -> Constant {
      std::vector<Constant> values;
      for (auto id : n.elements) values.push_back(evaluateConstant(id));
      return {e.info.type, std::move(values)};
    },
    [&](const ast::ReadExpr& n) -> Constant { return evaluateConstant(n.place); },
    [&](const ast::UnaryExpr& n) -> Constant {
      auto value=evaluateConstant(n.operand);
      if(!sameType(value.type,e.info.type) || (n.op==ast::UnaryOp::Not ? !builtin(value.type,ast::BuiltinKind::Bool) : !builtin(value.type,ast::BuiltinKind::Int)&&!builtin(value.type,ast::BuiltinKind::Float)))fail("lowering_invalid_ast","invalid constant unary types");
      if(auto* f=std::get_if<double>(&value.value)) { if(n.op==ast::UnaryOp::Not)fail("lowering_invalid_ast","not requires bool"); return {e.info.type,n.op==ast::UnaryOp::Negate ? -*f : *f}; }
      auto i=std::get<std::int64_t>(value.value);
      return integer_result(n.op==ast::UnaryOp::Not ? !i : n.op==ast::UnaryOp::Negate ? -i : i);
    },
    [&](const ast::ConvertExpr& n) -> Constant {
      auto value=evaluateConstant(n.operand);
      if(n.kind==ast::ConversionKind::IntToFloat)return {e.info.type,static_cast<double>(std::get<std::int64_t>(value.value))};
      if(n.kind==ast::ConversionKind::CharToInt)return integer_result(std::get<std::int64_t>(value.value));
      if(n.kind==ast::ConversionKind::FloatToInt) {
        auto f=std::get<double>(value.value);
        if(!std::isfinite(f) || f<=-2147483649.0 || f>=2147483648.0)fail("nova_conversion","NOVA-R-CONVERSION: constant float-to-int out of range");
        return integer_result(static_cast<std::int64_t>(f));
      }
      if(n.kind==ast::ConversionKind::IntToChar) {
        auto i=std::get<std::int64_t>(value.value); if(i<0||i>255)fail("nova_conversion","NOVA-R-CONVERSION: constant int-to-char out of range"); return integer_result(i);
      }
      fail("lowering_invalid_ast","nonconstant class conversion in constant initializer");
    },
    [&](const ast::BinaryExpr& n) -> Constant {
      const auto operand_type=expression(n.left).info.type;
      const bool comparison=n.op>=ast::BinaryOp::Less && n.op<=ast::BinaryOp::NotEqual;
      const bool logical=n.op>=ast::BinaryOp::And && n.op<=ast::BinaryOp::Xor;
      if(!sameType(operand_type,expression(n.right).info.type) || (comparison ? !builtin(e.info.type,ast::BuiltinKind::Bool) : !sameType(operand_type,e.info.type)))fail("lowering_invalid_ast","constant binary type mismatch");
      if(logical ? !builtin(operand_type,ast::BuiltinKind::Bool) : !comparison && !builtin(operand_type,ast::BuiltinKind::Int)&&!builtin(operand_type,ast::BuiltinKind::Float))fail("lowering_invalid_ast","invalid constant binary operands");
      if(comparison && n.op!=ast::BinaryOp::Equal && n.op!=ast::BinaryOp::NotEqual && (builtin(operand_type,ast::BuiltinKind::String)||builtin(operand_type,ast::BuiltinKind::Bool)))fail("lowering_invalid_ast","constant ordering is not supported for this type");
      auto a=evaluateConstant(n.left);
      if(n.op==ast::BinaryOp::And && !std::get<std::int64_t>(a.value))return integer_result(0);
      if(n.op==ast::BinaryOp::Or && std::get<std::int64_t>(a.value))return integer_result(1);
      auto b=evaluateConstant(n.right);
      auto apply_compare=[&](const auto& x,const auto& y) -> Constant {
        switch(n.op) {
        case ast::BinaryOp::Equal:return integer_result(x==y); case ast::BinaryOp::NotEqual:return integer_result(x!=y);
        case ast::BinaryOp::Less:return integer_result(x<y); case ast::BinaryOp::LessEqual:return integer_result(x<=y);
        case ast::BinaryOp::Greater:return integer_result(x>y); case ast::BinaryOp::GreaterEqual:return integer_result(x>=y);
        default:fail("lowering_invalid_ast","invalid constant comparison operator");
        }
      };
      if(n.op>=ast::BinaryOp::Less && n.op<=ast::BinaryOp::NotEqual) {
        if(a.value.index()!=b.value.index())fail("lowering_invalid_ast","constant operands need explicit conversion");
        if(auto* x=std::get_if<double>(&a.value))return apply_compare(*x,std::get<double>(b.value));
        if(auto* x=std::get_if<std::string>(&a.value))return apply_compare(*x,std::get<std::string>(b.value));
        return apply_compare(std::get<std::int64_t>(a.value),std::get<std::int64_t>(b.value));
      }
      if(auto* x=std::get_if<double>(&a.value)) {
        auto y=std::get<double>(b.value);
        switch(n.op) {
        case ast::BinaryOp::Add:return {e.info.type,*x+y}; case ast::BinaryOp::Subtract:return {e.info.type,*x-y};
        case ast::BinaryOp::Multiply:return {e.info.type,*x*y}; case ast::BinaryOp::Divide:return {e.info.type,*x/y};
        default:fail("lowering_invalid_ast","invalid floating constant operator");
        }
      }
      auto x=std::get<std::int64_t>(a.value),y=std::get<std::int64_t>(b.value);
      switch(n.op) {
      case ast::BinaryOp::Add:return integer_result(x+y); case ast::BinaryOp::Subtract:return integer_result(x-y);
      case ast::BinaryOp::Multiply:return integer_result(x*y);
      case ast::BinaryOp::Divide:case ast::BinaryOp::Remainder:
        if(y==0||(x==std::numeric_limits<std::int32_t>::min()&&y==-1))fail("nova_integer_overflow","NOVA-R-INT-OVERFLOW: constant division/remainder");
        return integer_result(n.op==ast::BinaryOp::Divide?x/y:x%y);
      case ast::BinaryOp::And:return integer_result(x&&y); case ast::BinaryOp::Or:return integer_result(x||y); case ast::BinaryOp::Xor:return integer_result(bool(x)!=bool(y));
      default:fail("lowering_invalid_ast","invalid integer constant operator");
      }
    },
    [&](const auto&) -> Constant { fail("lowering_invalid_ast","global initializer is not an approved constant expression"); }
  },e.payload);
  constant_active_.erase(id.value); current_=previous; return result;
}
GlobalVariable& Lowerer::constantGlobal(std::string name, ast::TypeId id, const Constant& value, bool constant, ir::Linkage linkage) {
  if (auto* integer = std::get_if<std::int64_t>(&value.value)) return module().addGlobal(std::move(name), type(id), static_cast<std::uint64_t>(*integer), constant, linkage);
  if (auto* number = std::get_if<double>(&value.value)) return module().addScalarGlobal(std::move(name), floating(*number), constant, linkage);
  if (auto* text = std::get_if<std::string>(&value.value)) {
    auto& bytes = module().addData(".nova.global.bytes."+std::to_string(data_count_++), *text);
    return module().addStringGlobal(std::move(name), stringType(), bytes, constant, linkage);
  }
  const auto* array = std::get_if<ast::FixedArrayType>(&semanticType(id));
  if (!array || array->dimensions.empty()) fail("lowering_invalid_ast", "constant array requires fixed dimensions");
  const auto& values = std::get<std::vector<Constant>>(value.value);
  std::uint64_t count = 1;
  for (auto dimension : array->dimensions) {
    if (!dimension || dimension > std::numeric_limits<std::int32_t>::max() || count > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())/dimension) fail("lowering_capacity", "constant array size overflow");
    count *= dimension;
  }
  auto stride = valueSize(array->element);
  if (count != values.size() || count > std::numeric_limits<std::uint32_t>::max()/stride) fail("lowering_invalid_ast", "constant array dimensions/count mismatch");
  std::string bytes(count*stride, '\0'); std::vector<DataRelocation> relocations;
  auto write = [&](std::size_t at, std::uint64_t bits, std::size_t size) { for(std::size_t b=0;b<size;++b)bytes[at+b]=static_cast<char>((bits>>(b*8))&255); };
  for (std::size_t i=0;i<values.size();++i) {
    const auto& value=values[i]; if(!sameType(value.type,array->element))fail("lowering_invalid_ast","constant array element type mismatch");
    if(auto* integer=std::get_if<std::int64_t>(&value.value))write(i*stride,static_cast<std::uint64_t>(*integer),stride);
    else if(auto* number=std::get_if<double>(&value.value)) { std::uint64_t bits;std::memcpy(&bits,number,8);write(i*stride,bits,8); }
    else if(auto* text=std::get_if<std::string>(&value.value)) {
      auto& data=module().addData(".nova.global.element."+std::to_string(data_count_++),*text);
      relocations.push_back({i*stride,&data});write(i*stride+8,text->size(),8);
    } else fail("lowering_invalid_ast","array elements cannot themselves be arrays");
  }
  auto& data=module().addData(".nova.global.array."+std::to_string(data_count_++),std::move(bytes),std::move(relocations),false);
  std::string shape;
  auto append=[&](std::uint64_t value){for(unsigned b=0;b<8;++b)shape+=static_cast<char>((value>>(b*8))&255);};
  append(array->dimensions.size());append(count);for(auto dimension:array->dimensions)append(dimension);
  auto& descriptor=module().addData(".nova.global.shape."+std::to_string(data_count_++),std::move(shape));
  return module().addPointerPairGlobal(std::move(name),arrayType(),data,descriptor,constant,linkage);
}
