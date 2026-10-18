#define TEST_SUITE_NAME "frontend_robustness"
#include "test_main.h"

#include <string>
#include <unordered_set>

#include "nova/Frontend.h"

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

int main() { return testfw::runAll(TEST_SUITE_NAME); }
