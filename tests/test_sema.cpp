#define TEST_SUITE_NAME "sema"
#include "test_main.h"

#include "nova/Frontend.h"
#include "nova/Sema/Sema.h"

using namespace nova;

namespace {

FrontendResult compile(const std::string& src) {
  return compileFrontendFromMemory({{"test.nova", src}}, "main");
}

std::string allDiagnostics(const FrontendResult& r) {
  std::string out;
  for (const auto& s : r.renderedDiagnostics) {
    out += s;
    out += "\n";
  }
  return out;
}

} // namespace

TEST(valid_minimal_program) {
  auto r = compile("function main() -> int { return 0; }");
  EXPECT(r.success);
  EXPECT(allDiagnostics(r).empty());
}

TEST(type_mismatch_no_bool_truthiness) {
  auto r = compile("function main() -> int { let x = 1; if x { return 1; } return 0; }");
  EXPECT(!r.success);
  EXPECT_CONTAINS(allDiagnostics(r), "NOVA-E-TYPE");
}

TEST(use_before_init) {
  auto r = compile("function main() -> int { let n: int; return n; }");
  EXPECT(!r.success);
  EXPECT_CONTAINS(allDiagnostics(r), "NOVA-E-USE-BEFORE-INIT");
}

TEST(input_initializes) {
  auto r = compile("function main() -> int { let n: int; input(n); return n; }");
  EXPECT(r.success);
}

TEST(input_int_conditional_init) {
  auto r = compile(
      "function main() -> int {\n"
      "  let n: int;\n"
      "  if input_int(n) {\n"
      "    return n;\n"
      "  }\n"
      "  return 0;\n"
      "}");
  EXPECT(r.success);
}

TEST(input_int_ignoring_result_does_not_init) {
  auto r = compile(
      "function main() -> int {\n"
      "  let n: int;\n"
      "  input_int(n);\n"
      "  return n;\n"
      "}");
  EXPECT(!r.success);
  EXPECT_CONTAINS(allDiagnostics(r), "NOVA-E-USE-BEFORE-INIT");
}

TEST(char_arithmetic_forbidden) {
  auto r = compile("function main() -> int { let c = 'a'; return c + 1; }");
  EXPECT(!r.success);
}

TEST(char_explicit_conversion_ok) {
  auto r = compile("function main() -> int { let c = 'a'; return int(c) + 1; }");
  EXPECT(r.success);
}

TEST(numeric_promotion) {
  auto r = compile(
      "function main() -> int { let x = 1; let y = x + 1.5; return 0; }");
  EXPECT(r.success);
}

TEST(negative_int_min_literal) {
  auto r = compile("function main() -> int { return -2147483648; }");
  EXPECT(r.success);
}

TEST(positive_out_of_range_literal) {
  auto r = compile("function main() -> int { return 2147483648; }");
  EXPECT(!r.success);
  EXPECT_CONTAINS(allDiagnostics(r), "NOVA-E-INT-LITERAL");
}

TEST(void_in_value_position) {
  auto r = compile(
      "function v() -> void { }\n"
      "function main() -> int { let x = v(); return 0; }");
  EXPECT(!r.success);
}

TEST(none_only_in_return_and_tail) {
  auto r = compile(
      "function v() -> void { return none; }\n"
      "function main() -> int { v(); return 0; }");
  EXPECT(r.success);
  auto r2 = compile("function main() -> int { let x = none; return 0; }");
  EXPECT(!r2.success);
  auto r3 = compile("function main() -> int { none; return 0; }");
  EXPECT(!r3.success);
}

TEST(assignment_types_and_chaining) {
  auto r = compile(
      "function main() -> int { let a = 1; let b = 2; a = b; return 0; }");
  EXPECT(r.success);
  // a = b = c is illegal because assignment is void.
  auto r2 = compile(
      "function main() -> int { let a = 1; let b = 2; a = b = 3; return 0; }");
  EXPECT(!r2.success);
}

TEST(const_binding_not_writable) {
  auto r = compile(
      "function main() -> int { const k: int = 5; k = 6; return 0; }");
  EXPECT(!r.success);
  EXPECT_CONTAINS(allDiagnostics(r), "NOVA-E-NOT-WRITABLE");
}

TEST(missing_return_path) {
  auto r = compile(
      "function f(x: int) -> int { if x > 0 { return 1; } }");
  // Non-void with a reachable normal end of body.
  auto r2 = compile(
      "function f(x: int) -> int { if x > 0 { return 1; } }\n"
      "function main() -> int { return 0; }");
  EXPECT(!r2.success);
  EXPECT_CONTAINS(allDiagnostics(r2), "NOVA-E-RETURN");
  EXPECT(!r.success);
}

TEST(match_value_patterns) {
  auto r = compile(
      "function main() -> int {\n"
      "  let x = 2;\n"
      "  match x {\n"
      "    1 => { println(\"one\"); }\n"
      "    2 => { println(\"two\"); }\n"
      "    else => { println(\"other\"); }\n"
      "  }\n"
      "  return 0;\n"
      "}");
  EXPECT(r.success);
}

TEST(match_predicate_patterns) {
  auto r = compile(
      "function main() -> int {\n"
      "  let d = 0.5;\n"
      "  match d {\n"
      "    d > 0 => { println(\"pos\"); }\n"
      "    else => { println(\"neg\"); }\n"
      "  }\n"
      "  return 0;\n"
      "}");
  EXPECT(r.success);
}

TEST(match_pattern_mixing_rejected) {
  auto r = compile(
      "function main() -> int {\n"
      "  let x = 1;\n"
      "  match x {\n"
      "    1 => { println(\"one\"); }\n"
      "    x > 5 => { println(\"big\"); }\n"
      "    else => { }\n"
      "  }\n"
      "  return 0;\n"
      "}");
  EXPECT(!r.success);
}

TEST(if_expression_branch_types_exact) {
  auto r = compile(
      "function main() -> int { let x = if true { 1 } else { 2 }; return x; }");
  EXPECT(r.success);
  auto r2 = compile(
      "function main() -> int { let x = if true { 1 } else { 2.0 }; return 0; }");
  EXPECT(!r2.success);
  EXPECT_CONTAINS(allDiagnostics(r2), "NOVA-E-BRANCH-TYPE");
}

TEST(overload_resolution_exact_and_promotion) {
  auto r = compile(
      "function f(x: int) -> int { return x; }\n"
      "function f(x: float) -> int { return 0; }\n"
      "function main() -> int { f(1); f(1.5); return 0; }");
  EXPECT(r.success);
  auto r2 = compile(
      "function f(x: int) -> int { return x; }\n"
      "function f(x: float) -> int { return 0; }\n"
      "function main() -> int { f(true); return 0; }");
  EXPECT(!r2.success);
  EXPECT_CONTAINS(allDiagnostics(r2), "NOVA-E-OVERLOAD");
}

TEST(reference_param_requires_writable_stable_lvalue) {
  auto r = compile(
      "function bump(x: &int) -> void { x = x + 1; }\n"
      "function main() -> int { let n = 1; bump(n); return n == 2 ? 0 : 0; }");
  // no ternary in Nova — fix source:
  EXPECT(!r.success);
  auto r3 = compile(
      "function bump(x: &int) -> void { x = x + 1; }\n"
      "function main() -> int { let n = 1; bump(n); return n; }");
  EXPECT(r3.success);
  auto r4 = compile(
      "function bump(x: &int) -> void { }\n"
      "function main() -> int { const k = 1; bump(k); return 0; }");
  EXPECT(!r4.success);
  auto r5 = compile(
      "function bump(x: &int) -> void { }\n"
      "function main() -> int { bump(1); return 0; }");
  EXPECT(!r5.success);
}

TEST(call_readonly_accepts_literal) {
  auto r = compile(
      "function show(s: &string const) -> void { println(s); }\n"
      "function main() -> int { show(\"hi\"); return 0; }");
  EXPECT(r.success);
}

TEST(reference_binding_lifetime) {
  auto r = compile(
      "function main() -> int {\n"
      "  let r = 0;\n"
      "  {\n"
      "    let x = 1;\n"
      "    let &a = x;\n"
      "    r = a;\n"
      "  }\n"
      "  return r;\n"
      "}");
  EXPECT(r.success);
}

TEST(borrow_return_from_alias_param_ok) {
  auto r = compile(
      "function max_slot(a: &int, b: &int) -> &int {\n"
      "  if a > b {\n"
      "    return a;\n"
      "  }\n"
      "  return b;\n"
      "}\n"
      "function main() -> int {\n"
      "  let x = 1;\n"
      "  let y = 2;\n"
      "  let m = max_slot(x, y);\n"
      "  return m;\n"
      "}");
  EXPECT(r.success);
}

TEST(borrow_return_local_rejected) {
  auto r = compile(
      "function bad() -> &int {\n"
      "  let x = 1;\n"
      "  return x;\n"
      "}\n"
      "function main() -> int { return 0; }");
  EXPECT(!r.success);
  EXPECT_CONTAINS(allDiagnostics(r), "NOVA-E-BORROW-LIFETIME");
}

TEST(string_view_binding_and_reindex) {
  auto r = compile(
      "function main() -> int {\n"
      "  let s = \"héllo\";\n"
      "  let v = s[0:2];\n"
      "  let &w = v[1:2];\n"
      "  return int(w[0]);\n"
      "}");
  EXPECT(r.success);
}

TEST(string_view_return_records_owner) {
  // S-38/契约 §18.3 P02: view returns are legal source; the frontend records
  // the owner fact and registers the StringViewABI pending decision instead of
  // rejecting the program.
  auto r = compile(
      "function pick(s: string) -> &string {\n"
      "  return s[0:1];\n"
      "}\n"
      "function main() -> int { return 0; }");
  EXPECT(r.success);
  EXPECT(r.translationUnit.has_value());
  bool sawViewABI = false;
  for (const auto& pd : r.translationUnit->pending_decisions) {
    if (pd.issue == nova::ast::v1::OpenIssue::StringViewABI) sawViewABI = true;
  }
  EXPECT(sawViewABI);
}

TEST(classes_fields_and_construct) {
  auto r = compile(
      "class point {\n"
      "  private { x: float; y: float; }\n"
      "  public {\n"
      "    function __constructor__($x: float, $y: float) {\n"
      "      x = $x; y = $y;\n"
      "    }\n"
      "    function get_x() -> float { return x; }\n"
      "  }\n"
      "}\n"
      "function main() -> int {\n"
      "  let p = point(1.0, 2.0);\n"
      "  return 0;\n"
      "}");
  EXPECT(r.success);
}

TEST(class_type_field_definite_init) {
  auto r = compile(
      "class inner { public { } }\n"
      "class outer {\n"
      "  public {\n"
      "    i: inner;\n"
      "    function __constructor__() { }\n"
      "  }\n"
      "}\n"
      "function main() -> int { return 0; }");
  EXPECT(!r.success); // class-type field without initializer and not assigned in ctor
}

TEST(class_type_field_ctor_init_ok) {
  auto r = compile(
      "class inner { public { } }\n"
      "class outer {\n"
      "  public {\n"
      "    i: inner;\n"
      "    function __constructor__() {\n"
      "      i = inner();\n"
      "    }\n"
      "  }\n"
      "}\n"
      "function main() -> int { return 0; }");
  EXPECT(r.success);
}

TEST(derived_must_call_super) {
  auto r = compile(
      "class base { public { function __constructor__() { } } }\n"
      "class derived <- public base {\n"
      "  public {\n"
      "    function __constructor__() { }\n"
      "  }\n"
      "}\n"
      "function main() -> int { return 0; }");
  EXPECT(!r.success);
  EXPECT_CONTAINS(allDiagnostics(r), "NOVA-E-CTOR");
}

TEST(override_requires_modifier) {
  auto r = compile(
      "class a { public { function cry() -> void { } } }\n"
      "class b <- public a {\n"
      "  public {\n"
      "    function cry() -> void { }\n"
      "  }\n"
      "}\n"
      "function main() -> int { return 0; }");
  EXPECT(!r.success);
  EXPECT_CONTAINS(allDiagnostics(r), "NOVA-E-OVERRIDE");
}

TEST(default_constructor_synthesized) {
  auto r = compile(
      "class empty { public { } }\n"
      "function main() -> int { let e = empty(); return 0; }");
  EXPECT(r.success);
}

TEST(static_members_via_scope_resolution) {
  auto r = compile(
      "class counter {\n"
      "  public {\n"
      "    static total: int = 0;\n"
      "    static function bump() -> int {\n"
      "      counter::total = counter::total + 1;\n"
      "      return counter::total;\n"
      "    }\n"
      "  }\n"
      "}\n"
      "function main() -> int { counter::bump(); return counter::total; }");
  EXPECT(r.success);
}

TEST(async_call_rules) {
  auto r = compile(
      "async function work() -> int { return 1; }\n"
      "async function main() -> int {\n"
      "  let t = work();\n"
      "  let v = await t;\n"
      "  return v;\n"
      "}");
  EXPECT(r.success);

  auto r2 = compile(
      "async function work() -> int { return 1; }\n"
      "function main() -> int { work(); return 0; }");
  EXPECT(!r2.success);
  EXPECT_CONTAINS(allDiagnostics(r2), "NOVA-E-ASYNC");
}

TEST(await_requires_async_context) {
  auto r = compile(
      "async function work() -> int { return 1; }\n"
      "function main() -> int { let t = 0; await t; return 0; }");
  EXPECT(!r.success);
}

TEST(generator_rules) {
  auto r = compile(
      "async function count(n: int) -> int {\n"
      "  for i in range(n) {\n"
      "    yield i;\n"
      "  }\n"
      "}\n"
      "async function main() -> int {\n"
      "  let s = count(3);\n"
      "  let acc = 0;\n"
      "  for v in s {\n"
      "    acc = acc + v;\n"
      "  }\n"
      "  return acc;\n"
      "}");
  EXPECT(r.success);

  // Generator without explicit element type.
  auto r2 = compile(
      "async function g() -> ??? { yield 1; }\n");
  EXPECT(!r2.success);
}

TEST(yield_is_statement_only) {
  auto r = compile(
      "async function g() -> int { let x = yield 1; return x; }");
  EXPECT(!r.success);
}

TEST(bare_array_param_restrictions) {
  auto r = compile(
      "function count(a: const &array) -> int {\n"
      "  return a.length();\n"
      "}\n"
      "function main() -> int {\n"
      "  let data: array[int | 4] = [1,2,3,4];\n"
      "  return count(data);\n"
      "}");
  EXPECT(r.success);
  // Indexing a bare array is forbidden.
  auto r2 = compile(
      "function first(a: const &array) -> int {\n"
      "  return a[0];\n"
      "}\n"
      "function main() -> int { return 0; }");
  EXPECT(!r2.success);
}

TEST(erased_array_param_binding) {
  auto r = compile(
      "function count(a: const &array[int]) -> int {\n"
      "  let s = 0;\n"
      "  for v in a {\n"
      "    s = s + v;\n"
      "  }\n"
      "  return s;\n"
      "}\n"
      "function main() -> int {\n"
      "  let data: array[int | 4] = [1,2,3,4];\n"
      "  return count(data);\n"
      "}");
  EXPECT(r.success);
}

TEST(main_signature) {
  auto r = compile("function main(x: int) -> int { return x; }");
  EXPECT(!r.success);
  auto r2 = compile("function main() { }");
  EXPECT(!r2.success);
  EXPECT_CONTAINS(allDiagnostics(r2), "NOVA-E-MAIN");
}

TEST(reserved_hook_names) {
  auto r = compile("function __weird__() -> void { }");
  EXPECT(!r.success);
}

TEST(package_consts_must_be_constant) {
  auto r = compile(
      "const k: int = 42;\n"
      "function main() -> int { return k; }");
  EXPECT(r.success);
  auto r2 = compile(
      "function id(x: int) -> int { return x; }\n"
      "const k: int = id(1);\n"
      "function main() -> int { return k; }");
  EXPECT(!r2.success);
  EXPECT_CONTAINS(allDiagnostics(r2), "NOVA-E-NOT-CONSTANT");
}

TEST(type_alias_expansion) {
  auto r = compile(
      "type meters = int;\n"
      "function main() -> int { let d: meters = 3; return d; }");
  EXPECT(r.success);
}

TEST(multidim_arrays) {
  auto r = compile(
      "function main() -> int {\n"
      "  let m: array[int | 2,3] = [[1,2,3],[4,5,6]];\n"
      "  return m[1,2];\n"
      "}");
  EXPECT(r.success);
  auto r2 = compile(
      "function main() -> int {\n"
      "  let m: array[int | 2,3] = [[1,2],[3,4],[5,6]];\n"
      "  return 0;\n"
      "}");
  EXPECT(!r2.success); // shape mismatch
}

TEST(partial_index_rejected) {
  auto r = compile(
      "function main() -> int {\n"
      "  let m: array[int | 2,3] = [[1,2,3],[4,5,6]];\n"
      "  return m[0];\n"
      "}");
  EXPECT(!r.success);
}

TEST(empty_module_produces_stable_empty_contract) {
  auto r = compile("");
  EXPECT(r.success);
  EXPECT(r.translationUnit.has_value());
  EXPECT(allDiagnostics(r).empty());
  EXPECT(!r.translationUnit->files.empty());
  EXPECT(!r.translationUnit->modules.empty());
}

TEST(boolean_operator_operands_are_checked) {
  auto r = compile("function main() -> int { return 1 and true; }");
  EXPECT(!r.success);
  EXPECT_CONTAINS(allDiagnostics(r), "NOVA-E-TYPE");
}

TEST(array_index_requires_integer_indices) {
  auto r = compile(
      "function main() -> int { let values: array[int | 2] = [1, 2]; "
      "return values[1.5]; }");
  EXPECT(!r.success);
}

int main() { return testfw::runAll(TEST_SUITE_NAME); }
