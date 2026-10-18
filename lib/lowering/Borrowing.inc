// A Nova reference remains one machine word. Internal references point to a
// Runtime borrow cell; native C boundaries receive the checked raw address.
void Lowerer::leaveRegions(std::size_t depth) {
  for(std::size_t i=regions_.size();i>depth;--i)(void)rt("region_leave",context().voidType(),{regions_[i-1]});
}
Value& Lowerer::borrowAddress(Value& handle) {
  const auto location=position(current_);auto end=location;
  if(current_)end=sources_.resolve({files_[current_->span.file.value-1],current_->span.end});
  auto& file=stringLiteral(location.file);
  return rt("borrow_address",context().pointerType(),{&handle,&file,&integer(32,static_cast<std::int64_t>(location.line)),&integer(32,static_cast<std::int64_t>(location.column)),&integer(32,static_cast<std::int64_t>(end.line)),&integer(32,static_cast<std::int64_t>(end.column))});
}
Value& Lowerer::makeBorrow(Value& address,const ast::Expr& e) {
  Value* owner=&context().nullPointer();Value* parent=&context().nullPointer();Value* region=&context().nullPointer();
  unsigned origin=3,copy=0,flags=0;
  const ast::BorrowFact* fact=e.info.borrow?&lookup(unit_.borrows,*e.info.borrow,"borrow"):nullptr;
  if(fact) {
    origin=static_cast<unsigned>(fact->origin);
    if(fact->owner_value) {
      auto known=evaluated_.find(fact->owner_value->value);
      if(known==evaluated_.end())fail("lowering_invalid_ast","borrow owner was not already evaluated");
      owner=known->second;
      if(owner->type().isAggregate())owner=&(&owner->type()==&arrayType()?arrayPart(*owner,0):stringPart(*owner,0));
    }
    if(fact->root_declaration && (!fact->owner_value || (origin!=4&&origin!=5))) {
      auto known=slots_.find(fact->root_declaration->value);
      if(known!=slots_.end()) {
        owner=known->second;
        if(variable(*fact->root_declaration).binding!=ast::BindingMode::Value)parent=owner;
      } else if(auto global=globals_.find(fact->root_declaration->value);global!=globals_.end())owner=global->second;
    }
    for(auto dependency:fact->dependencies) {
      auto known=borrow_values_.find(dependency.value);
      if(known!=borrow_values_.end()&&borrow_handles_.count(known->second)){parent=known->second;break;}
    }
    if(origin==5 && builtin(e.info.type,ast::BuiltinKind::String)){copy=16;flags=1;}
  } else if(const auto* bind=std::get_if<ast::BindReferenceExpr>(&e.payload)) {
    const auto& source=expression(bind->place);
    if(const auto* ref=std::get_if<ast::DeclRefExpr>(&source.payload)) {
      if(auto local=slots_.find(ref->declaration.value);local!=slots_.end())owner=local->second;
      else if(auto global=globals_.find(ref->declaration.value);global!=globals_.end())owner=global->second;
      origin=0;
      if(variable(ref->declaration).binding!=ast::BindingMode::Value){parent=owner;origin=2;}
    } else if(std::holds_alternative<ast::MaterializeTemporaryExpr>(source.payload)&&bind->mode==ast::BindingMode::CallReadOnlyAlias) {
      copy=static_cast<unsigned>(sizeOf(type(e.info.type)));flags=2;origin=0;
    } else fail("lowering_invalid_ast","borrow expression lacks provenance facts");
  } else fail("lowering_invalid_ast","borrow expression lacks provenance facts");
  // Dynamic heap/view owners are weak: a view does not turn its buffer into a
  // new owning object. A region-owned slot is looked up by Runtime generation.
  if(origin==0||origin==1)region=regions_.empty()?static_cast<Value*>(&context().nullPointer()):regions_.back();
  auto kind=type(e.info.type).kind()==TypeKind::Pointer?1:&type(e.info.type)==&arrayType()?3:builtin(e.info.type,ast::BuiltinKind::String)?2:0;
  auto& handle=rt("borrow_create",context().pointerType(),{&address,owner,&integer(32,origin),region,&integer(32,copy),&integer(32,flags),&integer(32,kind),parent});
  borrow_handles_.insert(&handle);return handle;
}
