#include "nvc/ir/IR.h"
#include "nvc/ir/Printer.h"
#include "nvc/middle/PassManager.h"

#include <exception>
#include <iostream>
#include <stdexcept>
#include <string_view>

int main(int argc, char** argv) {
  try {
    const bool before = argc == 2 && std::string_view(argv[1]) == "--before";
    if (argc > 2 || (argc == 2 && !before))
      throw std::invalid_argument("usage: nvc-mem2reg-demo [--before]");

    nvc::ir::Context context;
    // Architecture-only example; the target OS and delivery layout remain unset.
    nvc::ir::Module module(context, "mem2reg-demo", {"x86_64-unknown-unknown", ""});
    const auto& i32 = context.intType(32);
    auto& function = module.addFunction("select_local", i32,
                                        {&context.intType(1), &i32, &i32});
    auto& entry = function.addBlock();
    auto& yes = function.addBlock();
    auto& no = function.addBlock();
    auto& merge = function.addBlock();
    nvc::ir::Builder builder(entry);
    auto& slot = builder.allocate(i32);
    builder.conditionalBranch(function.argument(0), yes, no);
    builder.setInsertPoint(yes);
    builder.store(function.argument(1), slot);
    builder.branch(merge);
    builder.setInsertPoint(no);
    builder.store(function.argument(2), slot);
    builder.branch(merge);
    builder.setInsertPoint(merge);
    auto& value = builder.load(i32, slot);
    builder.ret(value);

    if (!before) {
      nvc::middle::PassManager passes;
      for (auto name : {"verify", "domtree", "mem2reg", "verify"}) passes.add(name);
      const auto result = passes.run(module);
      const auto& promotion = result.executions.at(2);
      std::cerr << "mem2reg: " << promotion.promoted_allocas << " slot promoted, "
                << promotion.inserted_phis << " phi inserted\n";
    }
    std::cout << nvc::ir::print(module);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
