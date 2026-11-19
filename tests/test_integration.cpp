#define TEST_SUITE_NAME "integration"
#include "test_main.h"

#include <string>
#include <vector>

#include "nova/Frontend.h"
#include "nova/Lower/Emitter.h"

using namespace nova;

namespace {

std::string samplePath(const std::string& name) {
  return std::string(NOVA_SAMPLES_DIR) + "/" + name;
}

void compileSample(const std::string& name, const std::vector<std::string>& modules = {}) {
  FrontendOptions opts;
  opts.inputFiles.push_back(samplePath(name));
  for (const std::string& m : modules) opts.inputFiles.push_back(samplePath(m));
  FrontendResult r = compileFrontend(opts);
  if (!r.success) {
    std::printf("  diagnostics for %s:\n", name.c_str());
    for (const auto& line : r.renderedDiagnostics) {
      std::printf("    %s\n", line.c_str());
    }
    ++testfw::failures();
    return;
  }
  // The emitted unit must be structurally consistent.
  const auto& tu = *r.translationUnit;
  EXPECT(tu.contract_version.major == 1);
  EXPECT(!tu.modules.empty());
  EXPECT(!tu.primary_modules.empty());
  // Spot check: every expression has a valid type id.
  for (const auto& e : tu.expressions) {
    EXPECT(e.info.type.value >= 1);
    EXPECT(e.info.type.value <= tu.types.size());
  }
  // Every primary module owns a real source file.
  for (auto pm : tu.primary_modules) {
    const auto& m = tu.modules[pm.value - 1];
    bool foundFile = false;
    for (const auto& f : tu.files) {
      if (f.display_path == m.module_name + ".nova" ||
          f.display_path.find(m.module_name + ".nova") != std::string::npos) {
        foundFile = true;
      }
    }
    EXPECT(foundFile);
  }
}

} // namespace

TEST(declarations_keep_actual_module_owners) {
  auto result=compileFrontendFromMemory({{"main.nova","function main() -> int { let x = math::sqrt(4.0); return lib::value(); }"},
      {"lib.nova","function value() -> int { return 7; }"}},"demo");
  EXPECT(result.success && result.translationUnit.has_value());
  if(!result.translationUnit) return;
  const auto& unit=*result.translationUnit;
  bool sawMain=false,sawLib=false,sawMath=false;
  for(const auto& module:unit.modules) for(auto id:module.declarations) {
    const auto& declaration=unit.declarations[id.value-1];
    const auto& owner=unit.modules[declaration.module.value-1];
    EXPECT(owner.package_name==module.package_name && owner.module_name==module.module_name);
    sawMain |= owner.module_name=="main" && declaration.name=="main";
    sawLib |= owner.module_name=="lib" && declaration.name=="value";
    sawMath |= owner.package_name=="math" && owner.module_name=="math" && declaration.name=="sqrt";
  }
  EXPECT(sawMain && sawLib && sawMath);
}

TEST(spec_sample_gcd) { compileSample("gcd.nova"); }
TEST(spec_sample_gcd_recursion) { compileSample("gcd_递归.nova"); }
TEST(spec_sample_hanoi) { compileSample("hanoi.nova"); }
TEST(spec_sample_point) { compileSample("point.nova"); }
TEST(spec_sample_inherit) { compileSample("inherit.nova"); }
TEST(spec_sample_sort) { compileSample("sort.nova"); }
TEST(spec_sample_eqroot) { compileSample("eqroot.nova"); }

TEST(extended_refs) { compileSample("refs.nova"); }
TEST(extended_async) { compileSample("async_demo.nova"); }

TEST(multi_module_same_package) { compileSample("multi_mod.nova", {"lib_mod.nova"}); }

int main() { return testfw::runAll(TEST_SUITE_NAME); }
