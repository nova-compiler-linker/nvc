// Human-readable dump of a contract TranslationUnit.
//
// This is a debugging/inspection aid, not a serialization format: the contract
// states that std::variant layout is not a wire format (契约 §2.3). A versioned
// binary encoding for cross-process handoff would be a separate protocol.
#include "nova/Lower/Emitter.h"

#include <cstdio>
#include <variant>

namespace nova {

using AST = nova::ast::v1::TranslationUnit;

static const char* categoryName(nova::ast::v1::Category c) {
  switch (c) {
    case nova::ast::v1::Category::Value: return "Value";
    case nova::ast::v1::Category::Place: return "Place";
    case nova::ast::v1::Category::Borrow: return "Borrow";
    case nova::ast::v1::Category::Void: return "Void";
  }
  return "?";
}

static std::string describeType(const AST& tu, nova::ast::v1::TypeId id) {
  if (id.value == 0 || id.value > tu.types.size()) return "?";
  const nova::ast::v1::Type& t = tu.types[id.value - 1];
  struct V {
    const AST& tu;
    std::string operator()(const nova::ast::v1::BuiltinType& b) const {
      switch (b.kind) {
        case nova::ast::v1::BuiltinKind::Void: return "void";
        case nova::ast::v1::BuiltinKind::Bool: return "bool";
        case nova::ast::v1::BuiltinKind::Char: return "char";
        case nova::ast::v1::BuiltinKind::Int: return "int";
        case nova::ast::v1::BuiltinKind::Float: return "float";
        case nova::ast::v1::BuiltinKind::String: return "string";
      }
      return "?";
    }
    std::string operator()(const nova::ast::v1::ClassType& c) const {
      return "class#" + std::to_string(c.declaration.value);
    }
    std::string operator()(const nova::ast::v1::FixedArrayType& a) const {
      std::string s = "array[" + describeType(tu, a.element) + " | ";
      for (std::size_t i = 0; i < a.dimensions.size(); ++i) {
        if (i) s += ",";
        s += std::to_string(a.dimensions[i]);
      }
      return s + "]";
    }
    std::string operator()(const nova::ast::v1::ArrayParameterType& a) const {
      if (a.element) return "array[" + describeType(tu, *a.element) + "]";
      return "array";
    }
    std::string operator()(const nova::ast::v1::TaskType& t) const {
      return "Task#f" + std::to_string(t.function.value);
    }
    std::string operator()(const nova::ast::v1::StreamType& t) const {
      return "Stream#f" + std::to_string(t.function.value);
    }
  };
  return std::visit(V{tu}, t);
}

void dumpTranslationUnit(const AST& tu, std::string& out) {
  char buf[1024];
  std::snprintf(buf, sizeof(buf),
                "TranslationUnit contract=v%d.%d baseline=%s\n"
                "  files=%zu scopes=%zu types=%zu decls=%zu exprs=%zu stmts=%zu "
                "borrows=%zu summaries=%zu modules=%zu primary=%zu pending=%zu\n",
                tu.contract_version.major, tu.contract_version.minor,
                tu.semantic_baseline.c_str(), tu.files.size(), tu.scopes.size(),
                tu.types.size(), tu.declarations.size(), tu.expressions.size(),
                tu.statements.size(), tu.borrows.size(), tu.function_summaries.size(),
                tu.modules.size(), tu.primary_modules.size(), tu.pending_decisions.size());
  out += buf;

  for (std::size_t i = 0; i < tu.modules.size(); ++i) {
    const nova::ast::v1::Module& m = tu.modules[i];
    out += "module " + std::to_string(i + 1) + ": " + m.package_name + "::" + m.module_name;
    bool primary = false;
    for (auto pm : tu.primary_modules) {
      if (pm.value == i + 1) primary = true;
    }
    out += primary ? "  [primary]\n" : "  [interface]\n";
    for (const auto& imp : m.imports) {
      out += "  import -> module " + std::to_string(imp.module.value) + "\n";
    }
    for (auto d : m.declarations) {
      const nova::ast::v1::Decl& decl = tu.declarations[d.value - 1];
      out += "  decl " + std::to_string(d.value) + " " + decl.name + "\n";
    }
  }

  for (std::size_t i = 0; i < tu.declarations.size(); ++i) {
    const nova::ast::v1::Decl& d = tu.declarations[i];
    out += "decl#" + std::to_string(i + 1) + " '" + d.name + "'";
    if (std::holds_alternative<nova::ast::v1::VariableDecl>(d.payload)) {
      const nova::ast::v1::VariableDecl& v = std::get<nova::ast::v1::VariableDecl>(d.payload);
      out += " var type=" + describeType(tu, v.type);
      out += " storage=" + std::to_string(static_cast<int>(v.storage));
      out += " binding=" + std::to_string(static_cast<int>(v.binding));
    } else if (std::holds_alternative<nova::ast::v1::FunctionDecl>(d.payload)) {
      const nova::ast::v1::FunctionDecl& f = std::get<nova::ast::v1::FunctionDecl>(d.payload);
      out += " function exec=" + std::to_string(static_cast<int>(f.execution));
      out += " linkage=" + std::to_string(static_cast<int>(f.linkage));
      out += " builtin=" + std::to_string(static_cast<int>(f.builtin));
      out += " result=" + describeType(tu, f.result.type);
      out += " params=[";
      for (std::size_t j = 0; j < f.parameters.size(); ++j) {
        if (j) out += ",";
        out += std::to_string(f.parameters[j].value);
      }
      out += "]";
      if (f.body) out += " body=e" + std::to_string(f.body->value);
    } else if (std::holds_alternative<nova::ast::v1::ClassDecl>(d.payload)) {
      const nova::ast::v1::ClassDecl& c = std::get<nova::ast::v1::ClassDecl>(d.payload);
      out += " class members=[";
      for (std::size_t j = 0; j < c.members.size(); ++j) {
        if (j) out += ",";
        out += std::to_string(c.members[j].value);
      }
      out += "]";
      if (c.base) {
        out += " base=d" + std::to_string(c.base->declaration.value);
      }
    } else if (std::holds_alternative<nova::ast::v1::TypeAliasDecl>(d.payload)) {
      const nova::ast::v1::TypeAliasDecl& a = std::get<nova::ast::v1::TypeAliasDecl>(d.payload);
      out += " alias=" + describeType(tu, a.canonical_type);
    }
    out += "\n";
  }

  for (std::size_t i = 0; i < tu.expressions.size(); ++i) {
    const nova::ast::v1::Expr& e = tu.expressions[i];
    out += "expr#" + std::to_string(i + 1) + " type=" + describeType(tu, e.info.type) +
           " cat=" + categoryName(e.info.category);
    if (e.info.borrow) out += " borrow=b" + std::to_string(e.info.borrow->value);
    out += " payload=";
    std::visit(
        [&](const auto& p) {
          using T = std::decay_t<decltype(p)>;
          if constexpr (std::is_same_v<T, nova::ast::v1::IntLiteral>) {
            out += "IntLit(" + std::to_string(p.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::FloatLiteral>) {
            out += "FloatLit(bits)";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::BoolLiteral>) {
            out += p.value ? "BoolLit(true)" : "BoolLit(false)";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::CharLiteral>) {
            out += "CharLit(" + std::to_string(p.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::StringLiteral>) {
            out += "StringLit(" + std::to_string(p.utf8_bytes.size()) + "B)";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::NoneLiteral>) {
            out += "NoneLit";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::ArrayLiteral>) {
            out += "ArrayLit(n=" + std::to_string(p.elements.size()) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::DeclRefExpr>) {
            out += "DeclRef(d" + std::to_string(p.declaration.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::ReadExpr>) {
            out += "Read(e" + std::to_string(p.place.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::UnaryExpr>) {
            out += "Unary(e" + std::to_string(p.operand.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::BinaryExpr>) {
            out += "Binary(e" + std::to_string(p.left.value) + ",e" +
                   std::to_string(p.right.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::ConvertExpr>) {
            out += "Convert(e" + std::to_string(p.operand.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::MaterializeTemporaryExpr>) {
            out += "Materialize(e" + std::to_string(p.value.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::BindReferenceExpr>) {
            out += "BindRef(e" + std::to_string(p.place.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::AssignExpr>) {
            out += "Assign(e" + std::to_string(p.target.value) + ",e" +
                   std::to_string(p.value.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::MultiAssignExpr>) {
            out += "MultiAssign(n=" + std::to_string(p.targets.size()) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::CallExpr>) {
            out += "Call(d" + std::to_string(p.callee.value) + ",n=" +
                   std::to_string(p.arguments.size()) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::ConstructExpr>) {
            out += "Construct(d" + std::to_string(p.class_decl.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::FieldExpr>) {
            out += "Field(e" + std::to_string(p.object.value) + ",d" +
                   std::to_string(p.field.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::IndexExpr>) {
            out += "Index(e" + std::to_string(p.object.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::StringSliceExpr>) {
            out += "Slice(e" + std::to_string(p.string.value) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::BlockExpr>) {
            out += "Block(n=" + std::to_string(p.statements.size()) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::IfExpr>) {
            out += "If";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::MatchExpr>) {
            out += "Match(n=" + std::to_string(p.arms.size()) + ")";
          } else if constexpr (std::is_same_v<T, nova::ast::v1::AwaitExpr>) {
            out += "Await";
          }
        },
        e.payload);
    out += "\n";
  }

  for (std::size_t i = 0; i < tu.statements.size(); ++i) {
    const nova::ast::v1::Stmt& s = tu.statements[i];
    out += "stmt#" + std::to_string(i + 1) + " kind=" +
           std::to_string(s.payload.index()) + "\n";
  }

  for (std::size_t i = 0; i < tu.function_summaries.size(); ++i) {
    const nova::ast::v1::FunctionSemanticSummary& s = tu.function_summaries[i];
    out += "summary d" + std::to_string(s.function.value) +
           " receiver_effect=" + std::to_string(static_cast<int>(s.receiver_effect)) +
           " returned_borrows=" + std::to_string(s.returned_borrow_parameters.size()) +
           " self=" + (s.may_return_self_borrow ? "1" : "0") +
           " static=" + (s.may_return_static_borrow ? "1" : "0") +
           " heap=" + (s.may_return_heap_borrow ? "1" : "0") + "\n";
  }

  for (const auto& pd : tu.pending_decisions) {
    out += "pending issue=" + std::to_string(static_cast<int>(pd.issue)) + " " + pd.detail + "\n";
  }
}

} // namespace nova
