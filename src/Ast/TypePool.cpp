#include "nova/Ast/Types.h"

#include "nova/Ast/Ast.h"

namespace nova {

std::string Type::describe() const {
  switch (kind) {
    case TypeKind::Builtin: {
      switch (builtin) {
        case BuiltinKind::Void: return "void";
        case BuiltinKind::Bool: return "bool";
        case BuiltinKind::Char: return "char";
        case BuiltinKind::Int: return "int";
        case BuiltinKind::Float: return "float";
        case BuiltinKind::String: return "string";
      }
      return "<builtin>";
    }
    case TypeKind::Class: {
      if (classDecl) return classDecl->decl->name;
      return "<class>";
    }
    case TypeKind::FixedArray: {
      std::string s = "array[" + (fixedElem ? fixedElem->describe() : "?") + " | ";
      for (std::size_t i = 0; i < dims.size(); ++i) {
        if (i) s += ",";
        s += std::to_string(dims[i]);
      }
      s += "]";
      return s;
    }
    case TypeKind::ArrayParam: {
      if (paramElem) return "array[" + paramElem->describe() + "]";
      return "array";
    }
    case TypeKind::Task: {
      std::string s = "Task<";
      s += taskFn ? taskFn->decl->name : "?";
      s += ">";
      return s;
    }
    case TypeKind::Stream: {
      std::string s = "Stream<";
      s += streamFn ? streamFn->decl->name : "?";
      s += ">";
      return s;
    }
  }
  return "<type>";
}

const Type* TypePool::intern(Type t, const std::string& key) {
  auto it = index_.find(key);
  if (it != index_.end()) return it->second;
  auto stored = std::make_unique<Type>(std::move(t));
  const Type* p = stored.get();
  pool_.push_back(std::move(stored));
  index_[key] = p;
  return p;
}

const Type* TypePool::builtin(BuiltinKind k) {
  Type t;
  t.kind = TypeKind::Builtin;
  t.builtin = k;
  return intern(t, "b" + std::to_string(static_cast<int>(k)));
}

const Type* TypePool::classType(ClassDecl* decl) {
  Type t;
  t.kind = TypeKind::Class;
  t.classDecl = decl;
  return intern(t, "c" + std::to_string(reinterpret_cast<std::uintptr_t>(decl)));
}

const Type* TypePool::fixedArray(const Type* elem, std::vector<std::uint64_t> dims) {
  Type t;
  t.kind = TypeKind::FixedArray;
  t.fixedElem = elem;
  t.dims = std::move(dims);
  std::string key = "f" + std::to_string(reinterpret_cast<std::uintptr_t>(elem));
  for (std::uint64_t d : t.dims) key += "," + std::to_string(d);
  return intern(t, key);
}

const Type* TypePool::arrayParam(const Type* elem) {
  Type t;
  t.kind = TypeKind::ArrayParam;
  t.paramElem = elem;
  return intern(t, "p" + std::to_string(reinterpret_cast<std::uintptr_t>(elem)));
}

const Type* TypePool::taskType(FuncDecl* fn, const Type* result) {
  Type t;
  t.kind = TypeKind::Task;
  t.taskFn = fn;
  t.taskResult = result;
  return intern(t, "t" + std::to_string(reinterpret_cast<std::uintptr_t>(fn)));
}

const Type* TypePool::streamType(FuncDecl* fn, const Type* elem) {
  Type t;
  t.kind = TypeKind::Stream;
  t.streamFn = fn;
  t.streamElem = elem;
  return intern(t, "s" + std::to_string(reinterpret_cast<std::uintptr_t>(fn)));
}

} // namespace nova
