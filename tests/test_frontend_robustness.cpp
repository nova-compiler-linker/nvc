#define TEST_SUITE_NAME "frontend_robustness"
#include "test_main.h"

#include <string>
#include <unordered_set>

#include "nova/Frontend.h"
#include "nova/Support/SourceManager.h"

using namespace nova;
namespace cu = nova::ast::v1;

namespace {

FrontendResult compile(const std::vector<std::pair<std::string, std::string>>& modules) {
  return compileFrontendFromMemory(modules, "robustness");
}

FrontendResult compile(const std::string& source) {
  return compile({{"main.nova", source}});
}

std::string diagnostics(const FrontendResult& result) {
  std::string output;
  for (const std::string& diagnostic : result.renderedDiagnostics) {
    output += diagnostic;
    output += '\n';
  }
  return output;
}

bool validId(std::uint32_t value, std::size_t size) {
  return value != 0 && value <= size;
}

} // namespace

TEST(missing_input_file_is_diagnostic) {
  FrontendOptions options;
  options.inputFiles.push_back("/definitely/not/a/nova/file.nova");
  FrontendResult result = compileFrontend(options);
  EXPECT(!result.success);
  EXPECT(!result.translationUnit.has_value());
  EXPECT_CONTAINS(diagnostics(result), "cannot read input file");
}

TEST(source_manager_clamps_diagnostic_ranges) {
  SourceManager sources;
  const FileIndex file = sources.addFile("unicode.nova", "a\r\n中\n");
  EXPECT_EQ(sources.lineCol(file, 100).line, std::uint32_t(3));
  EXPECT_EQ(sources.lineCol(file, 100).column, std::uint32_t(1));
  EXPECT_EQ(sources.lineCol(99, 0).line, std::uint32_t(1));
  EXPECT_EQ(sources.textInRange(99, 0, 4), std::string());
  EXPECT_EQ(sources.textInRange(file, 0, 100), std::string("a  中 "));
}

TEST(parser_error_does_not_emit_partial_contract) {
  auto result = compile("function main() -> int { let x = ; return x; }");
  EXPECT(!result.success);
  EXPECT(!result.translationUnit.has_value());
  EXPECT(!result.renderedDiagnostics.empty());
}

TEST(multimodule_contract_references_are_in_range) {
  auto result = compile({
      {"main.nova", "function main() -> int { return helper::answer; }"},
      {"helper.nova", "const answer: int = 42;"},
  });
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  EXPECT_EQ(tu.modules.size(), std::size_t(4));
  for (const auto& module : tu.modules) {
    EXPECT(validId(module.scope.value, tu.scopes.size()));
    for (const auto& declaration : module.declarations) {
      EXPECT(validId(declaration.value, tu.declarations.size()));
    }
    for (const auto& import : module.imports) {
      EXPECT(validId(import.module.value, tu.modules.size()));
    }
  }
}

TEST(contract_node_ids_and_spans_are_valid) {
  auto result = compile(
      "function main() -> int {\n"
      "  let x: int = 1;\n"
      "  let y: int = x + 2;\n"
      "  if y > 1 { return y; } else { return 0; }\n"
      "}");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  std::unordered_set<std::uint32_t> ids;
  auto checkHeader = [&](const cu::NodeHeader& header) {
    EXPECT(header.id.value != 0);
    EXPECT(ids.insert(header.id.value).second);
    EXPECT(validId(header.span.file.value, tu.files.size()));
    if (validId(header.span.file.value, tu.files.size())) {
      const auto& content = tu.files[header.span.file.value - 1].utf8_content;
      EXPECT(header.span.begin <= header.span.end);
      EXPECT(header.span.end <= content.size());
    }
  };
  for (const auto& declaration : tu.declarations) checkHeader(declaration.node);
  for (const auto& expression : tu.expressions) checkHeader(expression.node);
  for (const auto& statement : tu.statements) checkHeader(statement.node);
  EXPECT_EQ(ids.size(), tu.declarations.size() + tu.expressions.size() + tu.statements.size());
}

TEST(async_generator_and_await_contract) {
  auto result = compile(
      "async function numbers() -> int {\n"
      "  yield 1;\n"
      "  yield 2;\n"
      "}\n"
      "async function main() -> int {\n"
      "  let stream = numbers();\n"
      "  for x in stream { return x; }\n"
      "  return 0;\n"
      "}");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  bool sawStream = false;
  for (const auto& type : tu.types) {
    if (std::holds_alternative<cu::StreamType>(type)) sawStream = true;
  }
  EXPECT(sawStream);
}

TEST(array_shape_and_string_view_contract) {
  auto result = compile(
      "function inspect(a: &array[int], s: string) -> int {\n"
      "  let view = s[0:1];\n"
      "  return a.length();\n"
      "}\n"
      "function main() -> int {\n"
      "  let a = [[1, 2], [3, 4]];\n"
      "  return inspect(a, \"x\");\n"
      "}");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  bool sawArrayParameter = false;
  bool sawFixedArray = false;
  bool sawSlice = false;
  for (const auto& type : tu.types) {
    sawArrayParameter |= std::holds_alternative<cu::ArrayParameterType>(type);
    if (std::holds_alternative<cu::FixedArrayType>(type)) sawFixedArray = true;
  }
  for (const auto& expression : tu.expressions) {
    sawSlice |= std::holds_alternative<cu::StringSliceExpr>(expression.payload);
  }
  EXPECT(sawArrayParameter);
  EXPECT(sawFixedArray);
  EXPECT(sawSlice);
}

TEST(invalid_borrow_and_control_flow_are_rejected) {
  auto result = compile(
      "function bad() -> &int {\n"
      "  let x = 1;\n"
      "  return &x;\n"
      "}\n"
      "function main() -> int {\n"
      "  break;\n"
      "  return 0;\n"
      "}");
  EXPECT(!result.success);
  EXPECT(!diagnostics(result).empty());
}

TEST(contract_call_references_are_valid) {
  auto result = compile(
      "function add(a: int, b: int) -> int { return a + b; }\n"
      "function main() -> int { return add(1, 2); }");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  for (const auto& expression : tu.expressions) {
    if (!std::holds_alternative<cu::CallExpr>(expression.payload)) continue;
    const auto& call = std::get<cu::CallExpr>(expression.payload);
    EXPECT(validId(call.callee.value, tu.declarations.size()));
    EXPECT(validId(call.call_scope.value, tu.scopes.size()));
    for (const auto& argument : call.arguments) {
      EXPECT(validId(argument.expression.value, tu.expressions.size()));
    }
  }
}

TEST(malformed_input_corpus_never_emits_partial_ast) {
  const std::vector<std::string> corpus = {
      "",
      "function",
      "function main(",
      "function main() -> {",
      "function main() -> int {",
      "function main() -> int { return ; }",
      "function main() -> int { let x = [1, 2; return 0; }",
      "function main() -> int { if true { return 1; } else",
      "class C { public { function __constructor__( { } }",
      "function main() -> int { let x = 1e999999999999999999999; return 0; }",
      "function main() -> int { let x = \"unterminated; return 0; }",
      "function main() -> int { let x = '\\xff'; return 0; }",
      "function main() -> int { let x = 1; x[0][1][2]; return 0; }",
  };
  for (const std::string& source : corpus) {
    auto result = compile(source);
    if (!result.success) EXPECT(!result.translationUnit.has_value());
  }
}

TEST(large_nested_expression_is_stable) {
  std::string expression = "1";
  for (int i = 0; i < 80; ++i) expression = "(" + expression + " + 1)";
  auto result = compile("function main() -> int { return " + expression + "; }");
  EXPECT(result.success);
  if (!result.success) return;
  EXPECT(!result.translationUnit->expressions.empty());
}

TEST(semantic_boundary_matrix) {
  const std::vector<std::pair<std::string, bool>> cases = {
      {"function main() -> int { return 0; }", true},
      {"function main() -> int { let b: bool = true; return 0; }", true},
      {"function main() -> int { let c: char = 255; return 0; }", false},
      {"function main() -> int { let x: int; x = 1; return x; }", true},
      {"function main() -> int { let x: int; x += 1; return x; }", false},
      {"function main() -> int { let a = [[1], [2, 3]]; return 0; }", false},
      {"function main() -> int { for i in range(0, 3) { } return 0; }", true},
      // Zero-step handling is a runtime range policy; the frontend preserves
      // the validated integer arguments for the middle-end.
      {"function main() -> int { for i in range(0, 3, 0) { } return 0; }", true},
      {"function main() -> int { let s = \"abc\"; return s.length(); }", true},
      {"function main() -> int { let s: string; s.format(\"x\"); return 0; }", true},
  };
  for (const auto& [source, expectedSuccess] : cases) {
    auto result = compile(source);
    EXPECT_EQ(result.success, expectedSuccess);
    if (!result.success) EXPECT(!result.translationUnit.has_value());
  }
}

TEST(contract_nested_control_flow_references_are_valid) {
  auto result = compile(
      "function main() -> int {\n"
      "  let total = 0;\n"
      "  for i in range(0, 4) {\n"
      "    while i < 2 { total = total + i; break; }\n"
      "  }\n"
      "  return total;\n"
      "}");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  for (const auto& statement : tu.statements) {
    if (std::holds_alternative<cu::BreakStmt>(statement.payload)) {
      const auto& jump = std::get<cu::BreakStmt>(statement.payload);
      EXPECT(validId(jump.loop.value, tu.statements.size()));
    }
    if (std::holds_alternative<cu::ContinueStmt>(statement.payload)) {
      const auto& jump = std::get<cu::ContinueStmt>(statement.payload);
      EXPECT(validId(jump.loop.value, tu.statements.size()));
    }
  }
}

TEST(repeated_compilation_does_not_leak_frontend_state) {
  const std::string source =
      "function main() -> int { let x = 1; return x; }";
  auto first = compile(source);
  auto second = compile(source);
  EXPECT(first.success);
  EXPECT(second.success);
  if (!first.success || !second.success) return;
  EXPECT_EQ(first.translationUnit->declarations.size(),
            second.translationUnit->declarations.size());
  EXPECT_EQ(first.translationUnit->expressions.size(),
            second.translationUnit->expressions.size());
  EXPECT_EQ(first.translationUnit->statements.size(),
            second.translationUnit->statements.size());
}

TEST(valid_feature_matrix_compiles_without_partial_output) {
  const std::vector<std::string> programs = {
      "function main() -> int { return 1 + 2 * 3; }",
      "function main() -> int { let x = 1; let y = 2.0; let z: float = x + y; return 0; }",
      "function main() -> int { let c = 'a'; return int(c); }",
      "function main() -> int { let a = [1, 2, 3]; return a.length(); }",
      "function main() -> int { let a: array[int | 2,2] = [[1, 2], [3, 4]]; return a[1,0]; }",
      "function main() -> int { let s = \"abc\"; let v = s[0:2]; return v.length(); }",
      "function main() -> int { let x = true and false or true; return 0; }",
      "function main() -> int { let x = 1; if x == 1 { return 1; } else { return 0; } }",
      "function main() -> int { let x = 2; match x { 1 => { return 1; } else => { return 0; } } }",
      "function main() -> int { let x = 0; while x < 3 { x = x + 1; } return x; }",
      "function main() -> int { let x = 0; for i in range(0, 3) { x = x + i; } return x; }",
      "function main() -> int { let a = [1, 2]; for x in a { println(\"{}\", x); } return 0; }",
      "function main() -> int { let s = \"abc\"; for c in s { println(\"{}\", c); } return 0; }",
      "function inc(x: int) -> int { return x + 1; } function main() -> int { return inc(1); }",
      "function read(x: &int const) -> int { return x; } function main() -> int { return read(1); }",
      "function set(x: &int) -> void { x = 1; } function main() -> int { let x = 0; set(x); return x; }",
      "function main() -> int { let x: int; input(x); return x; }",
      "function main() -> int { let x: int; if input_int(x) { return x; } return 0; }",
      "function main() -> int { let s: string; s.format(\"value {}\", 1); return s.length(); }",
      "async function work() -> int { return 1; } async function main() -> int { let t = work(); return await t; }",
      "async function stream() -> int { yield 1; yield 2; } async function main() -> int { for x in stream() { return x; } return 0; }",
      "class Base { public { function cry() -> void { println(\"base\"); } } } "
      "class Child <- public Base { public { override function cry() -> void { println(\"child\"); } } } "
      "function main() -> int { let x: Base = Child(); x.cry(); return 0; }",
      "class Box { public { value: int; function __constructor__(x: int) { value = x; } } } "
      "function main() -> int { let b = Box(1); return b.value; }",
      "function main() -> int { let a = 1; let b = 2; a, b = b, a; return a; }",
  };
  for (const std::string& source : programs) {
    auto result = compile(source);
    EXPECT(result.success);
    EXPECT(result.translationUnit.has_value());
  }
}

TEST(invalid_feature_matrix_rejects_without_partial_output) {
  const std::vector<std::string> programs = {
      "function main() -> int { return true; }",
      "function main() -> int { let x: bool = 1; return 0; }",
      "function main() -> int { let x: int; return x; }",
      "function main() -> int { let x = 1; x = 2.0; return 0; }",
      "function main() -> int { const x: int = 1; x = 2; return 0; }",
      "function main() -> int { let x = 1; return x(); }",
      "function main() -> int { let x = [1, 2]; return x[3][0]; }",
      "function main() -> int { let x = [[1], [2, 3]]; return 0; }",
      "function main() -> int { let x = \"abc\"; x[0] = 'x'; return 0; }",
      "function main() -> int { return none; }",
      "function main() -> int { none; return 0; }",
      "function main() -> int { continue; return 0; }",
      "function main() -> int { break; return 0; }",
      "function main() -> int { for x in 1 { return 0; } return 0; }",
      "function main() -> int { for x in range(1, 2, 0.5) { } return 0; }",
      "function main() -> int { let x = 1; if x { return 0; } return 0; }",
      "function main() -> int { let x: int; input_int(x); return x; }",
      "function main() -> int { let x: int; if input_int(x) { } return x; }",
      "function main() -> int { let x: int; let y: &int = x; return 0; }",
      "function main() -> int { let x = 1; let y: &int = 1; return 0; }",
      "function main() -> int { let a: &array; return a[0]; }",
      "function main() -> int { let a: &array; for x in a { } return 0; }",
      "function main() -> int { await 1; return 0; }",
      "function main() -> int { yield 1; return 0; }",
      "async function stream() -> int { yield; } function main() -> int { return 0; }",
      "function f() -> int { if true { return 1; } }",
      "function main() -> int { let x = unknown_name; return 0; }",
      "function main() -> int { return missing(1); }",
      "function main() -> int { let x = 1; x.y; return 0; }",
  };
  for (const std::string& source : programs) {
    auto result = compile(source);
    EXPECT(!result.success);
    EXPECT(!result.translationUnit.has_value());
    EXPECT(!result.renderedDiagnostics.empty());
  }
}

TEST(contract_recursive_payload_references_are_valid) {
  auto result = compile(
      "function helper(x: int) -> int { return x + 1; }\n"
      "function main() -> int {\n"
      "  let a = [1, 2];\n"
      "  let b = if a.length() > 0 { helper(a[0]) } else { 0 };\n"
      "  match b { 1 => { return helper(b); } else => { return 0; } }\n"
      "}");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  for (const auto& expression : tu.expressions) {
    if (std::holds_alternative<cu::ReadExpr>(expression.payload)) {
      EXPECT(validId(std::get<cu::ReadExpr>(expression.payload).place.value,
                     tu.expressions.size()));
    } else if (std::holds_alternative<cu::BinaryExpr>(expression.payload)) {
      const auto& binary = std::get<cu::BinaryExpr>(expression.payload);
      EXPECT(validId(binary.left.value, tu.expressions.size()));
      EXPECT(validId(binary.right.value, tu.expressions.size()));
    } else if (std::holds_alternative<cu::BlockExpr>(expression.payload)) {
      const auto& block = std::get<cu::BlockExpr>(expression.payload);
      EXPECT(validId(block.scope.value, tu.scopes.size()));
      for (const auto& statement : block.statements) {
        EXPECT(validId(statement.value, tu.statements.size()));
      }
      if (block.tail) EXPECT(validId(block.tail->value, tu.expressions.size()));
    } else if (std::holds_alternative<cu::IfExpr>(expression.payload)) {
      const auto& branch = std::get<cu::IfExpr>(expression.payload);
      EXPECT(validId(branch.condition.value, tu.expressions.size()));
      EXPECT(validId(branch.then_block.value, tu.expressions.size()));
      if (branch.else_branch) EXPECT(validId(branch.else_branch->value, tu.expressions.size()));
    } else if (std::holds_alternative<cu::MatchExpr>(expression.payload)) {
      const auto& match = std::get<cu::MatchExpr>(expression.payload);
      EXPECT(validId(match.subject.value, tu.expressions.size()));
      for (const auto& arm : match.arms) {
        EXPECT(validId(arm.body.value, tu.expressions.size()));
      }
      if (match.else_block) EXPECT(validId(match.else_block->value, tu.expressions.size()));
    }
  }
}

TEST(one_hundred_distinct_frontend_cases) {
  std::vector<std::string> cases;
  cases.reserve(100);

  for (int value = 0; value < 25; ++value) {
    cases.push_back("function main() -> int { return " + std::to_string(value) + "; }");
  }
  for (int value = 0; value < 25; ++value) {
    cases.push_back("function main() -> int { let x = " + std::to_string(value) +
                    "; let y = x + " + std::to_string(value + 1) +
                    "; return y; }");
  }
  for (int value = 0; value < 25; ++value) {
    cases.push_back("function main() -> int { let x: int; input(x); if x > " +
                    std::to_string(value) + " { return x; } return " +
                    std::to_string(value) + "; }");
  }
  for (int value = 0; value < 25; ++value) {
    cases.push_back("function main() -> int { let x = unknown_" +
                    std::to_string(value) + "; return 0; }");
  }

  EXPECT_EQ(cases.size(), std::size_t(100));
  for (std::size_t index = 0; index < cases.size(); ++index) {
    auto result = compile(cases[index]);
    if (index < 75) {
      EXPECT(result.success);
      EXPECT(result.translationUnit.has_value());
    } else {
      EXPECT(!result.success);
      EXPECT(!result.translationUnit.has_value());
      EXPECT(!result.renderedDiagnostics.empty());
    }
  }
}

TEST(twenty_five_literal_boundary_cases) {
  for (int value = 0; value < 25; ++value) {
    const std::string source =
        "function main() -> int { let x: int = " + std::to_string(value) +
        "; let y: float = x + 0.5; return int(y); }";
    auto result = compile(source);
    EXPECT(result.success);
  }
}

TEST(twenty_five_operator_shape_cases) {
  const std::vector<std::string> operators = {
      "+", "-", "*", "/", "%", "<", ">", "<=", ">=", "==", "<>",
      "and", "or", "xor", "+", "-", "*", "/", "%", "<", ">", "<=", ">=",
      "==", "<>",
  };
  for (std::size_t index = 0; index < operators.size(); ++index) {
    const std::string op = operators[index];
    const bool comparison = op == "<" || op == ">" || op == "<=" ||
                            op == ">=" || op == "==" || op == "<>";
    const bool logical = index >= 11 && index <= 13;
    const std::string resultType = comparison || logical ? "bool" : "int";
    const std::string left = logical ? "true" : "1";
    const std::string right = logical ? "false" : (comparison ? "1" : "2");
    const std::string source =
        "function main() -> int { let x: " + resultType + " = " +
        left + " " + op + " " + right +
        "; return 0; }";
    auto result = compile(source);
    EXPECT(result.success);
  }
}

TEST(twenty_five_control_flow_cases) {
  for (int count = 1; count <= 25; ++count) {
    const std::string source =
        "function main() -> int { let x = 0; for i in range(0, " +
        std::to_string(count) +
        ") { while x < 1 { x = x + 1; break; } } return x; }";
    auto result = compile(source);
    EXPECT(result.success);
  }
}

TEST(twenty_five_array_shape_cases) {
  for (int dimension = 1; dimension <= 25; ++dimension) {
    const std::string source =
        "function main() -> int { let a: array[int | " +
        std::to_string(dimension) + "] = [";
    std::string complete = source;
    for (int index = 0; index < dimension; ++index) {
      if (index != 0) complete += ",";
      complete += std::to_string(index);
    }
    complete += "]; return a.length(); }";
    auto result = compile(complete);
    EXPECT(result.success);
  }
}

TEST(twenty_five_string_view_cases) {
  for (int begin = 0; begin < 25; ++begin) {
    const int end = begin + 1;
    const std::string source =
        "function main() -> int { let s = \"abcdefghijklmnopqrstuvwxyz\"; "
        "let v = s[" + std::to_string(begin) + ":" + std::to_string(end) +
        "]; return v.length(); }";
    auto result = compile(source);
    EXPECT(result.success);
  }
}

TEST(twenty_five_function_call_cases) {
  for (int argument = 0; argument < 25; ++argument) {
    const std::string source =
        "function identity(x: int) -> int { return x; } "
        "function main() -> int { return identity(" + std::to_string(argument) +
        "); }";
    auto result = compile(source);
    EXPECT(result.success);
  }
}

TEST(twenty_five_initialization_effect_cases) {
  for (int argument = 0; argument < 25; ++argument) {
    const std::string source =
        "function main() -> int { let x: int; input(x); "
        "if x > " + std::to_string(argument) + " { return x; } return 0; }";
    auto result = compile(source);
    EXPECT(result.success);
  }
}

TEST(twenty_five_invalid_name_cases) {
  for (int index = 0; index < 25; ++index) {
    const std::string source =
        "function main() -> int { return missing_symbol_" +
        std::to_string(index) + "; }";
    auto result = compile(source);
    EXPECT(!result.success);
    EXPECT(!result.translationUnit.has_value());
    EXPECT(!result.renderedDiagnostics.empty());
  }
}

TEST(source_manager_empty_buffer_has_stable_position) {
  SourceManager sources;
  const FileIndex file = sources.addFile("empty.nova", "");
  const LineCol position = sources.lineCol(file, 0);
  EXPECT_EQ(position.line, std::uint32_t(1));
  EXPECT_EQ(position.column, std::uint32_t(1));
  EXPECT_EQ(sources.textInRange(file, 0, 0), std::string());
}

TEST(source_manager_preserves_registered_paths) {
  SourceManager sources;
  const FileIndex first = sources.addFile("dir/main.nova", "x");
  const FileIndex second = sources.addFile("dir/main.nova", "y");
  EXPECT_EQ(sources.fileCount(), std::size_t(2));
  EXPECT_EQ(sources.displayPath(first), std::string("dir/main.nova"));
  EXPECT_EQ(sources.displayPath(second), std::string("dir/main.nova"));
  EXPECT_EQ(sources.content(first), std::string("x"));
  EXPECT_EQ(sources.content(second), std::string("y"));
}

TEST(source_manager_handles_lone_carriage_returns) {
  SourceManager sources;
  const FileIndex file = sources.addFile("legacy.nova", "a\rb\r");
  EXPECT_EQ(sources.lineCol(file, 0).line, std::uint32_t(1));
  EXPECT_EQ(sources.lineCol(file, 2).line, std::uint32_t(2));
  EXPECT_EQ(sources.lineCol(file, 4).line, std::uint32_t(3));
}

TEST(source_manager_normalizes_tabs_only_for_diagnostic_text) {
  SourceManager sources;
  const FileIndex file = sources.addFile("tabs.nova", "a\tb\n");
  EXPECT_EQ(sources.content(file), std::string("a\tb\n"));
  EXPECT_EQ(sources.textInRange(file, 0, 4), std::string("a b "));
}

TEST(source_manager_rejects_reversed_text_ranges) {
  SourceManager sources;
  const FileIndex file = sources.addFile("range.nova", "abcdef");
  EXPECT_EQ(sources.textInRange(file, 4, 2), std::string());
  EXPECT_EQ(sources.textInRange(file, 6, 6), std::string());
  EXPECT_EQ(sources.textInRange(file, 7, 9), std::string());
}

TEST(frontend_accepts_minimal_main_function) {
  auto result = compile("function main() -> int { return 0; }");
  EXPECT(result.success);
  EXPECT(result.translationUnit.has_value());
  EXPECT(result.renderedDiagnostics.empty());
}

TEST(frontend_keeps_contract_files_in_registration_order) {
  auto result = compile("function main() -> int { return 0; }");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& files = result.translationUnit->files;
  EXPECT_EQ(files.size(), std::size_t(3));
  EXPECT_EQ(files[0].display_path, std::string("<builtin:uni>"));
  EXPECT_EQ(files[1].display_path, std::string("<builtin:math>"));
  EXPECT_EQ(files[2].display_path, std::string("main.nova"));
}

TEST(frontend_rejects_malformed_entry_module_without_partial_contract) {
  auto result = compile("function helper( -> int { return 1; }");
  EXPECT(!result.success);
  EXPECT(!result.translationUnit.has_value());
  EXPECT(!result.renderedDiagnostics.empty());
}

TEST(frontend_rejects_duplicate_main_definitions) {
  auto result = compile(
      "function main() -> int { return 0; } "
      "function main() -> int { return 1; }");
  EXPECT(!result.success);
  EXPECT(!result.translationUnit.has_value());
  EXPECT(!result.renderedDiagnostics.empty());
}

TEST(frontend_isolates_sequential_memory_compilations) {
  auto valid = compile("function main() -> int { return 7; }");
  auto invalid = compile("function main() -> int { return unknown_value; }");
  auto validAgain = compile("function main() -> int { return 8; }");
  EXPECT(valid.success);
  EXPECT(!invalid.success);
  EXPECT(validAgain.success);
  EXPECT(validAgain.translationUnit.has_value());
}

TEST(contract_exposes_expected_version_and_baseline) {
  auto result = compile("function main() -> int { return 0; }");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  EXPECT_EQ(tu.contract_version.major, std::uint16_t(1));
  EXPECT_EQ(tu.contract_version.minor, std::uint16_t(0));
  EXPECT_EQ(tu.semantic_baseline, std::string("nova-spec-merged-2.0-2026-10-15"));
}

TEST(memory_compile_preserves_custom_package_metadata) {
  auto result = compileFrontendFromMemory(
      {{"custom.nova", "function main() -> int { return 0; }"}}, "custom.package");
  EXPECT(result.success);
  if (!result.success) return;
  EXPECT_EQ(result.translationUnit->semantic_baseline, std::string("nova-spec-merged-2.0-2026-10-15"));
  bool sawPackage = false;
  for (const auto& module : result.translationUnit->modules) {
    sawPackage = sawPackage || module.package_name == "custom.package";
  }
  EXPECT(sawPackage);
}

TEST(contract_marks_semantic_checks_as_enabled) {
  auto result = compile("function main() -> int { return 0; }");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& checks = result.translationUnit->checks;
  EXPECT(checks.names_and_types);
  EXPECT(checks.overloads_and_access);
  EXPECT(checks.definite_initialization);
  EXPECT(checks.static_borrow_lifetimes);
  EXPECT(checks.control_flow_and_returns);
  EXPECT(checks.async_usage);
}

TEST(contract_primary_module_reference_is_valid) {
  auto result = compile("function main() -> int { return 0; }");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  EXPECT(!tu.primary_modules.empty());
  for (const auto module : tu.primary_modules) {
    EXPECT(validId(module.value, tu.modules.size()));
  }
}

TEST(contract_module_names_follow_memory_paths) {
  auto result = compile({{"alpha.nova", "function main() -> int { return 0; }"},
                         {"beta.nova", "const value: int = 1;"}});
  EXPECT(result.success);
  if (!result.success) return;
  bool sawAlpha = false;
  bool sawBeta = false;
  for (const auto& module : result.translationUnit->modules) {
    sawAlpha = sawAlpha || module.module_name == "alpha";
    sawBeta = sawBeta || module.module_name == "beta";
  }
  EXPECT(sawAlpha);
  EXPECT(sawBeta);
}

TEST(frontend_strips_only_final_nova_suffix_from_module_names) {
  auto result = compile({
      {"dir.with.dot/example.nova", "function main() -> int { return 0; }"},
      {"windows\\path\\helper.nova", "const value: int = 1;"},
  });
  EXPECT(result.success);
  if (!result.success) return;
  bool sawExample = false;
  bool sawHelper = false;
  for (const auto& module : result.translationUnit->modules) {
    sawExample = sawExample || module.module_name == "example";
    sawHelper = sawHelper || module.module_name == "helper";
  }
  EXPECT(sawExample);
  EXPECT(sawHelper);
}

TEST(frontend_diagnostics_include_memory_source_path) {
  auto result = compile({{"diagnostic_case.nova",
                          "function main() -> int { return missing_name; }"}});
  EXPECT(!result.success);
  EXPECT_CONTAINS(diagnostics(result), "diagnostic_case.nova");
}

TEST(contract_node_tables_use_one_based_ids) {
  auto result = compile(
      "function main() -> int { let x: int = 2; return x + 1; }");
  EXPECT(result.success);
  if (!result.success) return;
  const auto& tu = *result.translationUnit;
  EXPECT(!tu.declarations.empty());
  EXPECT(!tu.expressions.empty());
  EXPECT(!tu.statements.empty());
  for (const auto& declaration : tu.declarations) EXPECT(declaration.node.id.value > 0);
  for (const auto& expression : tu.expressions) EXPECT(expression.node.id.value > 0);
  for (const auto& statement : tu.statements) EXPECT(statement.node.id.value > 0);
}

TEST(frontend_accepts_nested_block_scopes) {
  auto result = compile(
      "function main() -> int { let x = 1; if x > 0 { let y = 2; return y; } return x; }");
  EXPECT(result.success);
  if (!result.success) return;
  EXPECT(result.translationUnit->scopes.size() >= std::size_t(3));
}

TEST(frontend_accepts_multiple_memory_modules_with_imports) {
  auto result = compile({
      {"main.nova", "function main() -> int { return 0; }"},
      {"helper.nova", "const value: int = 4;"},
  });
  EXPECT(result.success);
  EXPECT(result.translationUnit.has_value());
  if (!result.success) return;
  EXPECT(result.translationUnit->modules.size() >= std::size_t(4));
}

TEST(frontend_contract_preserves_async_task_types) {
  auto result = compile(
      "async function compute() -> int { return 1; } "
      "async function main() -> int { let task = compute(); return await task; }");
  EXPECT(result.success);
  if (!result.success) return;
  bool sawTask = false;
  for (const auto& type : result.translationUnit->types) {
    sawTask = sawTask || std::holds_alternative<cu::TaskType>(type);
  }
  EXPECT(sawTask);
}

int main() { return testfw::runAll(TEST_SUITE_NAME); }
