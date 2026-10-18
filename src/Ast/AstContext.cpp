#include "nova/Ast/Ast.h"

namespace nova {

bool Scope::declares(const std::string& n) const {
  for (const Decl* d : decls) {
    if (d->name == n) return true;
  }
  return false;
}

void Scope::add(Decl* d) { decls.push_back(d); }

std::vector<Decl*> Scope::find(const std::string& n) const {
  std::vector<Decl*> found;
  for (Decl* d : decls) {
    if (d->name == n) found.push_back(d);
  }
  return found;
}

} // namespace nova
