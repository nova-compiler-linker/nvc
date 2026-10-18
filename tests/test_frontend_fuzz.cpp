#define TEST_SUITE_NAME "frontend_fuzz"
#include "test_main.h"

#include <cstdint>
#include <string>
#include <vector>

#include "nova/Frontend.h"

using namespace nova;

namespace {

class Generator {
public:
  std::uint32_t next() {
    state_ = state_ * 1664525u + 1013904223u;
    return state_;
  }

  std::string source() {
    static const char* const expressions[] = {
        "0", "1 + 2", "true", "\"text\"", "none", "x", "x + 1", "x == 0"};
    static const char* const statements[] = {
        "let x: int = 1;",
        "let x: int = 1 + 2;",
        "let x: int;",
        "input(x);",
        "if x > 0 { x = x + 1; }",
        "while x < 3 { x = x + 1; break; }",
        "println(\"fuzz\");",
        "missing_name();",
    };
    std::string body = "function main() -> int { ";
    const std::uint32_t count = next() % 5;
    for (std::uint32_t i = 0; i < count; ++i) {
      body += statements[next() % (sizeof(statements) / sizeof(*statements))];
    }
    if ((next() & 3u) == 0) {
      body += "return ";
      body += expressions[next() % (sizeof(expressions) / sizeof(*expressions))];
      body += ";";
    } else {
      body += "return 0;";
    }
    body += " }";
    if ((next() & 31u) == 0) body += " @";
    return body;
  }

private:
  std::uint32_t state_ = 0xC0FFEEu;
};

void checkSuccessfulContract(const FrontendResult& result) {
  EXPECT(result.translationUnit.has_value());
  if (!result.translationUnit) return;
  const auto& tu = *result.translationUnit;
  EXPECT(!tu.files.empty());
  EXPECT(!tu.modules.empty());
  for (const auto& declaration : tu.declarations) EXPECT(declaration.node.id.value != 0);
  for (const auto& expression : tu.expressions) EXPECT(expression.node.id.value != 0);
  for (const auto& statement : tu.statements) EXPECT(statement.node.id.value != 0);
}

} // namespace

TEST(deterministic_generated_sources_never_crash_frontend) {
  Generator generator;
  for (int i = 0; i < 500; ++i) {
    const std::string source = generator.source();
    const auto result =
        compileFrontendFromMemory({{"generated_" + std::to_string(i) + ".nova", source}},
                                  "fuzz");
    if (result.success) checkSuccessfulContract(result);
    else EXPECT(!result.translationUnit.has_value());
  }
}

TEST(seed_mutations_preserve_failure_contract) {
  const std::vector<std::string> seeds = {
      "function main() -> int { return 0; }",
      "function main() -> int { let x: int = 1; return x; }",
      "function main() -> int { let s = \"abc\"; return s.length(); }",
  };
  for (const std::string& seed : seeds) {
    for (std::size_t position = 0; position < seed.size(); position += 3) {
      std::string mutated = seed;
      mutated[position] = static_cast<char>('!' + (position % 32));
      const auto result = compileFrontendFromMemory({{"mutated.nova", mutated}}, "fuzz");
      if (result.success) checkSuccessfulContract(result);
      else EXPECT(!result.translationUnit.has_value());
    }
  }
}

int main() { return testfw::runAll(TEST_SUITE_NAME); }
