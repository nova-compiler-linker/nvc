#include "nvc/ir/IR.h"
#include "nvc/ir/Printer.h"

#include <exception>
#include <iostream>

int main() {
  try {
    nvc::ir::Context context;
    // Architecture-only demonstration; no OS ABI or delivery DataLayout is selected.
    nvc::ir::Module module(context, "middle-end-demo", {"x86_64-unknown-unknown", ""});
    auto& function = module.addFunction("select_value", context.intType(32),
                                        {&context.intType(1), &context.intType(32), &context.intType(32)});
    auto& entry = function.addBlock();
    auto& yes = function.addBlock();
    auto& no = function.addBlock();
    auto& merge = function.addBlock();
    nvc::ir::Builder builder(entry);
    builder.conditionalBranch(function.argument(0), yes, no);
    builder.setInsertPoint(yes);
    builder.branch(merge);
    builder.setInsertPoint(no);
    builder.branch(merge);
    builder.setInsertPoint(merge);
    auto& value = builder.phi(context.intType(32));
    value.addIncoming(function.argument(1), yes);
    value.addIncoming(function.argument(2), no);
    builder.ret(value);
    std::cout << nvc::ir::print(module);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
