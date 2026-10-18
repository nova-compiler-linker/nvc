#include "nvc/ir/Printer.h"
#include "nvc/middle/PassManager.h"

#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char** argv) {
  try {
    using namespace nvc::ir;
    using nvc::middle::PassManager;
    bool before = false;
    std::vector<std::string> selected;
    for (int i = 1; i < argc; ++i) {
      const std::string option = argv[i];
      if (option == "--before") before = true;
      else if (option == "--list-passes" && argc == 2) {
        for (auto name : PassManager::retainedNames()) std::cout << name << '\n';
        return 0;
      } else if (option == "--pass" && i + 1 < argc) selected.emplace_back(argv[++i]);
      else throw std::invalid_argument("usage: nvc-pass-demo [--before] [--pass NAME ...] | --list-passes");
    }
    Context context;
    Module module(context, "pass-demo", {"x86_64-unknown-unknown", ""});
    const auto& i32 = context.intType(32);
    auto number = [&](std::uint64_t value) -> ConstantInt& { return context.integer(i32, value); };
    auto& global = module.addGlobal("initial", i32, 3, false, Linkage::Internal);
    auto& helper = module.addFunction("double_value", i32, {&i32}, false, Linkage::Internal);
    Builder builder(helper.addBlock()); builder.ret(builder.mul(helper.argument(0), number(2)));
    auto& function = module.addFunction("sum", i32, {&i32});
    auto& entry = function.addBlock(); auto& header = function.addBlock();
    auto& body = function.addBlock(); auto& exit = function.addBlock();
    builder.setInsertPoint(entry);
    const auto& array = context.arrayType(i32, 2);
    auto& aggregate = builder.allocate(array);
    auto& field = builder.addressElement(aggregate, array, {1});
    builder.store(builder.load(i32, global), field);
    auto& index = builder.allocate(i32); auto& total = builder.allocate(i32);
    builder.store(number(0), index); builder.store(builder.load(i32, field), total); builder.branch(header);
    builder.setInsertPoint(header);
    auto& condition = builder.compare(Predicate::ULT, builder.load(i32, index), function.argument(0));
    builder.conditionalBranch(condition, body, exit);
    builder.setInsertPoint(body); auto& current = builder.load(i32, index);
    auto& invoked = builder.call(helper, {&current});
    builder.store(builder.add(builder.load(i32, total), invoked), total);
    builder.store(builder.add(current, number(1)), index); builder.branch(header);
    builder.setInsertPoint(exit); builder.ret(builder.load(i32, total));

    if (!before) {
      PassManager passes; passes.setExportedSymbols({"sum"});
      if (selected.empty()) for (auto name : PassManager::retainedNames()) passes.add(name);
      else for (const auto& name : selected) passes.add(name);
      const auto result = passes.run(module);
      for (const auto& execution : result.executions)
        std::cerr << execution.name << ": " << (execution.changed ? "changed" : "unchanged") << '\n';
    }
    std::cout << print(module);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n'; return 1;
  }
}
