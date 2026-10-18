// Semantic types for the Nova frontend (规范 §3, 契约 §4).
//
// Types are interned (canonicalized) in a TypePool: one object per distinct
// semantic type per compilation. These objects are the frontend's internal
// view; the contract emitter interns them again into the TranslationUnit type
// table preserving first-use order.
//
// References are NOT encoded as types (契约 §4.3): the referent object type
// lives in Type, while BindingMode/ResultMode carry the alias/return shape.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nova {

struct ClassDecl;
struct FuncDecl;
struct Type;

enum class BuiltinKind : std::uint8_t { Void, Bool, Char, Int, Float, String };
enum class TypeKind : std::uint8_t { Builtin, Class, FixedArray, ArrayParam, Task, Stream };

enum class BindingMode : std::uint8_t {
  Value,              // x: T
  MutableAlias,       // &T
  ReadOnlyAlias,      // const &T
  CallReadOnlyAlias,  // &T const
};

enum class ResultMode : std::uint8_t { Value, MutableBorrow, ReadOnlyBorrow };

struct Type {
  TypeKind kind;
  BuiltinKind builtin = BuiltinKind::Void;      // Builtin
  ClassDecl* classDecl = nullptr;               // Class
  const Type* fixedElem = nullptr;              // FixedArray element (never an array)
  std::vector<std::uint64_t> dims;              // FixedArray dimensions (non-empty, > 0)
  const Type* paramElem = nullptr;              // ArrayParam element; nullptr = bare array
  FuncDecl* taskFn = nullptr;                   // Task producer
  const Type* taskResult = nullptr;             // Task result
  FuncDecl* streamFn = nullptr;                 // Stream producer
  const Type* streamElem = nullptr;             // Stream element

  bool isBuiltin(BuiltinKind k) const { return kind == TypeKind::Builtin && builtin == k; }
  bool isVoid() const { return isBuiltin(BuiltinKind::Void); }
  bool isBool() const { return isBuiltin(BuiltinKind::Bool); }
  bool isChar() const { return isBuiltin(BuiltinKind::Char); }
  bool isInt() const { return isBuiltin(BuiltinKind::Int); }
  bool isFloat() const { return isBuiltin(BuiltinKind::Float); }
  bool isString() const { return isBuiltin(BuiltinKind::String); }
  bool isClass() const { return kind == TypeKind::Class; }
  bool isFixedArray() const { return kind == TypeKind::FixedArray; }
  bool isArrayParam() const { return kind == TypeKind::ArrayParam; }
  bool isTask() const { return kind == TypeKind::Task; }
  bool isStream() const { return kind == TypeKind::Stream; }
  bool isNumeric() const { return isInt() || isFloat(); }

  // Human-readable rendering for diagnostics, e.g. "array[int | 2,3]".
  std::string describe() const;
};

class TypePool {
public:
  const Type* builtin(BuiltinKind k);
  const Type* classType(ClassDecl* decl);
  // Element must not be an array of any shape, Void, Task or Stream (契约 §4.4).
  const Type* fixedArray(const Type* elem, std::vector<std::uint64_t> dims);
  // elem == nullptr encodes the bare "&array" parameter shape.
  const Type* arrayParam(const Type* elem);
  const Type* taskType(FuncDecl* fn, const Type* result);
  const Type* streamType(FuncDecl* fn, const Type* elem);

  std::size_t typeCount() const { return pool_.size(); }

private:
  const Type* intern(Type t, const std::string& key);
  std::map<std::string, const Type*> index_;
  std::vector<std::unique_ptr<Type>> pool_;
};

// Shared type pointers for quick access.
struct BuiltinTypes {
  const Type* Void;
  const Type* Bool;
  const Type* Char;
  const Type* Int;
  const Type* Float;
  const Type* String;
  explicit BuiltinTypes(TypePool& pool)
      : Void(pool.builtin(BuiltinKind::Void)),
        Bool(pool.builtin(BuiltinKind::Bool)),
        Char(pool.builtin(BuiltinKind::Char)),
        Int(pool.builtin(BuiltinKind::Int)),
        Float(pool.builtin(BuiltinKind::Float)),
        String(pool.builtin(BuiltinKind::String)) {}
};

} // namespace nova
