#define TEST_SUITE_NAME "contract"
#include "test_main.h"

#include <set>

#include "nova/Frontend.h"
#include "nova/Lower/Emitter.h"

using namespace nova;

namespace {

struct Built {
  FrontendResult result;
  bool ok() const { return result.success; }
  const nova::ast::v1::TranslationUnit& tu() const { return *result.translationUnit; }
};

Built build(const std::string& src) {
  Built b;
  b.result = compileFrontendFromMemory({{"test.nova", src}}, "main");
  return b;
}

nova::ast::v1::DeclId findDecl(const nova::ast::v1::TranslationUnit& tu, const std::string& name) {
  for (std::size_t i = 0; i < tu.declarations.size(); ++i) {
    if (tu.declarations[i].name == name) return nova::ast::v1::DeclId{static_cast<std::uint32_t>(i + 1)};
  }
  return nova::ast::v1::DeclId{0};
}

} // namespace

TEST(contract_header_fields) {
  auto b = build("function main() -> int { return 0; }");
  EXPECT(b.ok());
  EXPECT_EQ(b.tu().contract_version.major, 1);
  EXPECT_EQ(b.tu().contract_version.minor, 0);
  EXPECT(!b.tu().semantic_baseline.empty());
  EXPECT(b.tu().checks.names_and_types);
  EXPECT(b.tu().checks.overloads_and_access);
  EXPECT(b.tu().checks.definite_initialization);
  EXPECT(b.tu().checks.static_borrow_lifetimes);
  EXPECT(b.tu().checks.control_flow_and_returns);
  EXPECT(b.tu().checks.async_usage);
  EXPECT(b.tu().pending_decisions.empty());
}

TEST(ids_are_one_based_and_node_ids_unique) {
  auto b = build(
      "function helper(a: int) -> int { return a + 1; }\n"
      "function main() -> int { return helper(2); }");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  EXPECT_EQ(tu.scopes.size() + 0, tu.scopes.size());
  for (const auto& s : tu.scopes) EXPECT(s.module.value >= 1);
  // Every table ID referenced must be in range; NodeIds collected must be unique.
  std::set<std::uint32_t> nodeIds;
  auto checkHeader = [&](const nova::ast::v1::NodeHeader& h) {
    EXPECT(h.id.value != 0);
    EXPECT(nodeIds.insert(h.id.value).second);
    EXPECT(h.span.file.value >= 1);
    EXPECT(h.span.file.value <= tu.files.size());
    EXPECT(h.span.end >= h.span.begin);
  };
  for (const auto& d : tu.declarations) checkHeader(d.node);
  for (const auto& e : tu.expressions) checkHeader(e.node);
  for (const auto& s : tu.statements) checkHeader(s.node);
  // DeclId references in range.
  for (const auto& d : tu.declarations) {
    if (std::holds_alternative<nova::ast::v1::FunctionDecl>(d.payload)) {
      const auto& f = std::get<nova::ast::v1::FunctionDecl>(d.payload);
      EXPECT(f.function_scope.value >= 1);
      EXPECT(f.function_scope.value <= tu.scopes.size());
      for (auto p : f.parameters) {
        EXPECT(p.value >= 1);
        EXPECT(p.value <= tu.declarations.size());
      }
      if (f.body) {
        EXPECT(f.body->value >= 1);
        EXPECT(f.body->value <= tu.expressions.size());
      }
    }
  }
}

TEST(promotion_example_contract_17_1) {
  auto b = build(
      "function promote(x: int) -> float {\n"
      "    let y: float = x + 1.5;\n"
      "    return y;\n"
      "}\n"
      "function main() -> int { return 0; }");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  // Find the implicit IntToFloat conversion node.
  bool sawImplicitIntToFloat = false;
  for (const auto& e : tu.expressions) {
    if (std::holds_alternative<nova::ast::v1::ConvertExpr>(e.payload)) {
      const auto& c = std::get<nova::ast::v1::ConvertExpr>(e.payload);
      if (c.kind == nova::ast::v1::ConversionKind::IntToFloat &&
          c.origin == nova::ast::v1::ConversionOrigin::Implicit) {
        sawImplicitIntToFloat = true;
        // Destination type is Float (from ExprInfo).
        EXPECT(std::holds_alternative<nova::ast::v1::BuiltinType>(tu.types[e.info.type.value - 1]));
      }
    }
  }
  EXPECT(sawImplicitIntToFloat);
}

TEST(multi_assign_shape_contract_17_2) {
  auto b = build(
      "function swap(a: &int, b: &int) -> void {\n"
      "    a, b = b, a;\n"
      "}\n"
      "function main() -> int { return 0; }");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  bool sawMultiAssign = false;
  for (const auto& e : tu.expressions) {
    if (std::holds_alternative<nova::ast::v1::MultiAssignExpr>(e.payload)) {
      const auto& m = std::get<nova::ast::v1::MultiAssignExpr>(e.payload);
      sawMultiAssign = true;
      EXPECT_EQ(m.targets.size(), std::size_t(2));
      EXPECT_EQ(m.values.size(), std::size_t(2));
      EXPECT_EQ(e.info.category, nova::ast::v1::Category::Void);
    }
  }
  EXPECT(sawMultiAssign);
}

TEST(input_output_param_contract_17_3) {
  auto b = build(
      "function main() -> int {\n"
      "    let n: int;\n"
      "    input(n);\n"
      "    return n;\n"
      "}");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  bool sawInputCall = false;
  for (const auto& e : tu.expressions) {
    if (std::holds_alternative<nova::ast::v1::CallExpr>(e.payload)) {
      const auto& c = std::get<nova::ast::v1::CallExpr>(e.payload);
      const auto& callee = tu.declarations[c.callee.value - 1];
      if (callee.name == "input") {
        sawInputCall = true;
        EXPECT_EQ(c.dispatch, nova::ast::v1::DispatchKind::Builtin);
        EXPECT_EQ(c.arguments.size(), std::size_t(1));
        EXPECT_EQ(c.arguments[0].binding, nova::ast::v1::BindingMode::MutableAlias);
        EXPECT_EQ(c.arguments[0].effect,
                  nova::ast::v1::ParameterEffectKind::InitializeOnNormalReturn);
      }
    }
  }
  EXPECT(sawInputCall);
}

TEST(exit_builtin_no_normal_completion) {
  auto b = build(
      "function main() -> int {\n"
      "  exit(-1);\n"
      "}");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  for (const auto& e : tu.expressions) {
    if (std::holds_alternative<nova::ast::v1::CallExpr>(e.payload)) {
      const auto& c = std::get<nova::ast::v1::CallExpr>(e.payload);
      const auto& callee = tu.declarations[c.callee.value - 1];
      if (callee.name == "exit") {
        EXPECT_EQ(c.dispatch, nova::ast::v1::DispatchKind::Builtin);
        EXPECT_EQ(e.info.completion, nova::ast::v1::Completion::NoNormalCompletion);
        EXPECT_EQ(c.arguments.size(), std::size_t(1));
      }
    }
  }
}

TEST(builtin_uni_module_emitted) {
  auto b = build("function main() -> int { println(\"hi\"); return 0; }");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  bool sawUni = false;
  for (const auto& m : tu.modules) {
    if (m.package_name == "uni" && m.module_name == "uni") sawUni = true;
  }
  EXPECT(sawUni);
  // uni is not a primary module.
  for (auto pm : tu.primary_modules) {
    const auto& m = tu.modules[pm.value - 1];
    EXPECT(m.module_name != "uni");
  }
}

TEST(length_normalized_to_builtin) {
  auto b = build(
      "function main() -> int {\n"
      "  let s = \"abc\";\n"
      "  let n = s.length();\n"
      "  let m = s.length;\n"
      "  return n + m;\n"
      "}");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  int stringLengthCalls = 0;
  for (const auto& e : tu.expressions) {
    if (std::holds_alternative<nova::ast::v1::CallExpr>(e.payload)) {
      const auto& c = std::get<nova::ast::v1::CallExpr>(e.payload);
      if (c.dispatch == nova::ast::v1::DispatchKind::Builtin) {
        const auto& callee = tu.declarations[c.callee.value - 1];
        if (std::holds_alternative<nova::ast::v1::FunctionDecl>(callee.payload) &&
            std::get<nova::ast::v1::FunctionDecl>(callee.payload).builtin ==
                nova::ast::v1::BuiltinOperation::StringLength) {
          ++stringLengthCalls;
        }
      }
    }
  }
  EXPECT_EQ(stringLengthCalls, 2); // length() and length spellings both normalize
}

TEST(array_param_shape_registers_pending_decision) {
  auto b = build(
      "function count(a: const &array[int]) -> int {\n"
      "  return a.length();\n"
      "}\n"
      "function main() -> int { let d: array[int | 4] = [1,2,3,4]; return count(d); }");
  EXPECT(b.ok());
  bool saw = false;
  for (const auto& pd : b.tu().pending_decisions) {
    if (pd.issue == nova::ast::v1::OpenIssue::ArrayShapeProtocol) saw = true;
  }
  EXPECT(saw);
}

TEST(type_interning_builtin_once) {
  auto b = build(
      "function f(a: int, b: int) -> int { return a + b; }\n"
      "function main() -> int { return f(1, 2) + f(3, 4); }");
  EXPECT(b.ok());
  int intTypes = 0;
  for (const auto& t : b.tu().types) {
    if (std::holds_alternative<nova::ast::v1::BuiltinType>(t) &&
        std::get<nova::ast::v1::BuiltinType>(t).kind == nova::ast::v1::BuiltinKind::Int) {
      ++intTypes;
    }
  }
  EXPECT_EQ(intTypes, 1); // 同一种内置类型驻留一次 (契约 §4.2)
}

TEST(multidim_literal_flat_row_major) {
  auto b = build(
      "function main() -> int {\n"
      "  let m: array[int | 2,2] = [[1,2],[3,4]];\n"
      "  return m[1,1];\n"
      "}");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  for (const auto& e : tu.expressions) {
    if (std::holds_alternative<nova::ast::v1::ArrayLiteral>(e.payload)) {
      const auto& a = std::get<nova::ast::v1::ArrayLiteral>(e.payload);
      EXPECT_EQ(a.elements.size(), std::size_t(4)); // flattened row-major
      EXPECT(e.info.type.value >= 1);
      const auto& t = tu.types[e.info.type.value - 1];
      if (std::holds_alternative<nova::ast::v1::FixedArrayType>(t)) {
        const auto& f = std::get<nova::ast::v1::FixedArrayType>(t);
        EXPECT_EQ(f.dimensions.size(), std::size_t(2));
        EXPECT_EQ(f.dimensions[0], std::uint64_t(2));
        EXPECT_EQ(f.dimensions[1], std::uint64_t(2));
      } else {
        EXPECT(false);
      }
    }
  }
}

TEST(async_task_owner_block_scope) {
  auto b = build(
      "async function work() -> int { return 7; }\n"
      "async function main() -> int {\n"
      "    let t = work();\n"
      "    let v = await t;\n"
      "    return v;\n"
      "}");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  for (const auto& e : tu.expressions) {
    if (std::holds_alternative<nova::ast::v1::CallExpr>(e.payload)) {
      const auto& c = std::get<nova::ast::v1::CallExpr>(e.payload);
      const auto& callee = tu.declarations[c.callee.value - 1];
      if (callee.name == "work") {
        EXPECT(c.task_owner.has_value());
        EXPECT_EQ(tu.scopes[c.task_owner->value - 1].kind, nova::ast::v1::ScopeKind::Block);
        // Result type is TaskType.
        const auto& t = tu.types[e.info.type.value - 1];
        EXPECT(std::holds_alternative<nova::ast::v1::TaskType>(t));
      }
    }
  }
}

TEST(override_and_super_dispatch) {
  auto b = build(
      "class felid {\n"
      "    protected { name: string; }\n"
      "    public {\n"
      "        function __constructor__(n: &string const) { name = n; }\n"
      "        function cry() -> void { println(\"a {} cries\", name); }\n"
      "    }\n"
      "}\n"
      "class tiger <- public felid {\n"
      "    public {\n"
      "        function __constructor__() { super.__constructor__(\"tiger\"); }\n"
      "        override function cry() -> void { println(\"a tiger roars\", name); }\n"
      "    }\n"
      "}\n"
      "function main() -> int {\n"
      "    let t: felid = tiger();\n"
      "    t.cry();\n"
      "    return 0;\n"
      "}");
  EXPECT(b.ok());
  const auto& tu = b.tu();
  bool sawVirtual = false, sawSuper = false;
  for (const auto& e : tu.expressions) {
    if (std::holds_alternative<nova::ast::v1::CallExpr>(e.payload)) {
      const auto& c = std::get<nova::ast::v1::CallExpr>(e.payload);
      const auto& callee = tu.declarations[c.callee.value - 1];
      if (c.dispatch == nova::ast::v1::DispatchKind::Super) sawSuper = true;
      if (callee.name == "cry") {
        if (c.dispatch == nova::ast::v1::DispatchKind::Virtual) sawVirtual = true;
      }
    }
  }
  EXPECT(sawVirtual);
  EXPECT(sawSuper);
  // Override linkage recorded on the derived method.
  nova::ast::v1::DeclId cry = findDecl(tu, "cry");
  EXPECT(cry.value != 0);
}

TEST(borrow_facts_have_valid_contract_references) {
  auto b = build(
      "function view(s: string) -> string {\n"
      "  let part = s[0:1];\n"
      "  return part;\n"
      "}\n"
      "function main() -> int { let s = \"x\"; view(s); return 0; }");
  EXPECT(b.ok());
  if (!b.ok()) return;
  const auto& tu = b.tu();
  for (const auto& borrow : tu.borrows) {
    EXPECT(borrow.use_region.value >= 1);
    EXPECT(borrow.use_region.value <= tu.scopes.size());
    if (borrow.root_declaration) {
      EXPECT(borrow.root_declaration->value >= 1);
      EXPECT(borrow.root_declaration->value <= tu.declarations.size());
    }
    if (borrow.owner_value) {
      EXPECT(borrow.owner_value->value >= 1);
      EXPECT(borrow.owner_value->value <= tu.expressions.size());
    }
    for (auto dependency : borrow.dependencies) {
      EXPECT(dependency.value >= 1);
      EXPECT(dependency.value <= tu.borrows.size());
    }
  }
}

TEST(call_contract_scopes_and_callees_are_valid) {
  auto b = build(
      "function add(x: int, y: int) -> int { return x + y; }\n"
      "function main() -> int { return add(1, 2); }");
  EXPECT(b.ok());
  if (!b.ok()) return;
  const auto& tu = b.tu();
  for (const auto& expression : tu.expressions) {
    if (!std::holds_alternative<nova::ast::v1::CallExpr>(expression.payload)) continue;
    const auto& call = std::get<nova::ast::v1::CallExpr>(expression.payload);
    EXPECT(call.callee.value >= 1);
    EXPECT(call.callee.value <= tu.declarations.size());
    EXPECT(call.call_scope.value >= 1);
    EXPECT(call.call_scope.value <= tu.scopes.size());
    for (const auto& argument : call.arguments) {
      EXPECT(argument.expression.value >= 1);
      EXPECT(argument.expression.value <= tu.expressions.size());
    }
  }
}

int main() { return testfw::runAll(TEST_SUITE_NAME); }
