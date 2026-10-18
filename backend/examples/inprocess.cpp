// Proof of the in-process API: construct llvm::Module directly, no .ll file.
#include "nova/backend/CodeGen.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/raw_ostream.h"

#include <utility>

int main(int argc, char **argv) {
  if (argc != 2) {
    llvm::errs() << "usage: nova-backend-inprocess-example output.o\n";
    return 2;
  }
  llvm::LLVMContext context;
  llvm::Module module("inprocess-api-example", context);
  auto *type = llvm::FunctionType::get(llvm::Type::getInt32Ty(context), false);
  auto *main_func = llvm::Function::Create(
      type, llvm::GlobalValue::ExternalLinkage, "main", module);
  auto *entry = llvm::BasicBlock::Create(context, "entry", main_func);
  llvm::IRBuilder<> builder(entry);
  builder.CreateRet(llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), 42));

  if (llvm::Error error = nova::backend::emitModuleToFile(module, argv[1])) {
    llvm::errs() << "error: " << llvm::toString(std::move(error)) << "\n";
    return 1;
  }
  return 0;
}
