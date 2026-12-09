#define TEST_SUITE_NAME "parser"
#include "test_main.h"

#include "nova/Ast/Ast.h"
#include "nova/Parse/Parser.h"
#include "nova/Support/Diagnostic.h"

using namespace nova;

namespace {

struct ParseResult {
  std::unique_ptr<AstContext> ctx; // the arena must outlive the tree
  std::unique_ptr<ParseOutput> output;
  std::vector<Diagnostic> diags;
  bool ok() const {
    for (const auto& d : diags) {
      if (d.severity == Severity::Error || d.severity == Severity::Fatal) return false;
    }
    return true;
  }
};

ParseResult parse(const std::string& src) {
  ParseResult r;
  r.ctx = std::make_unique<AstContext>();
  SourceManager sm;
  FileIndex f = sm.addFile("test.nova", src);
  DiagnosticEngine diags(sm);
  Parser parser(*r.ctx, sm, f, diags, "main", "test");
  r.output = std::make_unique<ParseOutput>(parser.parseModule());
  r.diags = diags.diagnostics();
  return r;
}

} // namespace

TEST(module_structure) {
  auto r = parse("import math;\nfunction f() -> void { }\nclass c { public { } }\n");
  EXPECT(r.ok());
  EXPECT_EQ(r.output->module->decls.size(), std::size_t(2));
  EXPECT_EQ(r.output->importDecls.size(), std::size_t(1));
}

TEST(precedence_shape) {
  auto r = parse("function f() -> int { return 1 + 2 * 3; }");
  EXPECT(r.ok());
  FuncDecl* fn = r.output->module->decls[0]->func;
  EXPECT(fn->body != nullptr);
  EXPECT_EQ(fn->body->statements.size(), std::size_t(1));
  EXPECT_EQ(fn->body->statements[0]->kind, StmtKind::Return);
  ReturnStmt* ret = static_cast<ReturnStmt*>(fn->body->statements[0]);
  EXPECT_EQ(ret->value->kind, ExprKind::Binary);
  Binary* top = static_cast<Binary*>(ret->value);
  EXPECT_EQ(top->op, BinaryOpK::Add);
  EXPECT_EQ(top->rhs->kind, ExprKind::Binary);
  EXPECT_EQ(static_cast<Binary*>(top->rhs)->op, BinaryOpK::Multiply);
}

TEST(logical_precedence) {
  auto r = parse("function f() -> bool { return true or false and false xor true; }");
  EXPECT(r.ok());
  ReturnStmt* ret =
      static_cast<ReturnStmt*>(static_cast<FuncDecl*>(r.output->module->decls[0]->func)->body->statements[0]);
  // or is lowest: (true) or ((false and false) xor true)? No: and > xor > or.
  // 1+2*3 analog: true or ((false and false) xor true) — and binds tighter than xor.
  Binary* top = static_cast<Binary*>(ret->value);
  EXPECT_EQ(top->op, BinaryOpK::Or);
  Binary* right = static_cast<Binary*>(top->rhs);
  EXPECT_EQ(right->op, BinaryOpK::Xor);
  EXPECT_EQ(static_cast<Binary*>(right->lhs)->op, BinaryOpK::And);
}

TEST(multi_assign_vs_single) {
  auto r = parse("function f() -> void { let a = 0; let b = 0; a = 1; a, b = b, a; }");
  EXPECT(r.ok());
  FuncDecl* fn = r.output->module->decls[0]->func;
  EXPECT_EQ(fn->body->statements.size(), std::size_t(4));
  ExprStmt* single = static_cast<ExprStmt*>(fn->body->statements[2]);
  EXPECT_EQ(single->expr->kind, ExprKind::Assign);
  ExprStmt* multi = static_cast<ExprStmt*>(fn->body->statements[3]);
  EXPECT_EQ(multi->expr->kind, ExprKind::MultiAssign);
  MultiAssign* m = static_cast<MultiAssign*>(multi->expr);
  EXPECT_EQ(m->targets.size(), std::size_t(2));
  EXPECT_EQ(m->values.size(), std::size_t(2));
}

TEST(index_commas_stay_in_suffix) {
  // a[i, j] = v; is a single multi-dimensional index target (§4.7 [2]).
  auto r = parse("function f(a: array[int | 2,2], v: int) -> void { a[0, 1] = v; }");
  EXPECT(r.ok());
  FuncDecl* fn = r.output->module->decls[0]->func;
  ExprStmt* es = static_cast<ExprStmt*>(fn->body->statements[0]);
  EXPECT_EQ(es->expr->kind, ExprKind::Assign);
}

TEST(if_elseif_else_shape) {
  auto r = parse(
      "function f(x: int) -> int { if x > 0 { return 1; } elseif x == 0 { return 0; "
      "} else { return -1; } }");
  EXPECT(r.ok());
  FuncDecl* fn = r.output->module->decls[0]->func;
  // A trailing if-with-else is the block tail expression (§4.5).
  EXPECT(fn->body->tail != nullptr);
  EXPECT_EQ(fn->body->tail->kind, ExprKind::If);
  If* top = static_cast<If*>(fn->body->tail);
  EXPECT(top->elseBranch != nullptr);
  EXPECT_EQ(top->elseBranch->kind, ExprKind::If); // elseif normalizes to nested If

  // An if-with-else followed by another statement is a statement, not a tail.
  auto r2 = parse(
      "function g(x: int) -> void { if x > 0 { println(1); } else { println(2); } "
      "println(3); }");
  EXPECT(r2.ok());
  FuncDecl* fn2 = r2.output->module->decls[0]->func;
  EXPECT_EQ(fn2->body->statements.size(), std::size_t(2));
  EXPECT_EQ(fn2->body->statements[0]->kind, StmtKind::ExprStmt);
  EXPECT(fn2->body->tail == nullptr);
}

TEST(match_shape) {
  auto r = parse(
      "function f(x: int) -> void { match x { 1 => { println(\"one\"); } else => { "
      "println(\"other\"); } } }");
  EXPECT(r.ok());
  FuncDecl* fn = r.output->module->decls[0]->func;
  // Trailing match-with-else is the block tail expression (§4.5).
  EXPECT(fn->body->tail != nullptr);
  EXPECT_EQ(fn->body->tail->kind, ExprKind::Match);
  Match* m = static_cast<Match*>(fn->body->tail);
  EXPECT_EQ(m->arms.size(), std::size_t(1));
  EXPECT(m->elseBlock != nullptr);
}

TEST(class_shape) {
  auto r = parse(
      "class p <- public base {\n"
      "  private { x: float = 0.0; }\n"
      "  public {\n"
      "    function __constructor__() { }\n"
      "    static total: int = 0;\n"
      "    function get() -> float { return x; }\n"
      "  }\n"
      "}");
  EXPECT(r.ok());
  Decl* d = r.output->module->decls[0];
  EXPECT_EQ(d->kind, Decl::Kind::Class);
  ClassDecl* c = d->klass;
  EXPECT_EQ(c->members.size(), std::size_t(4));
  bool sawCtor = false, sawStatic = false, sawField = false, sawMethod = false;
  for (Decl* m : c->members) {
    if (m->kind == Decl::Kind::Func && m->func->isConstructor) sawCtor = true;
    if (m->kind == Decl::Kind::Func && !m->func->isConstructor) sawMethod = true;
    if (m->kind == Decl::Kind::Var && m->var->storage == Storage::StaticField) sawStatic = true;
    if (m->kind == Decl::Kind::Var && m->var->storage == Storage::InstanceField) sawField = true;
  }
  EXPECT(sawCtor);
  EXPECT(sawMethod);
  EXPECT(sawStatic);
  EXPECT(sawField);
}

TEST(block_tail_vs_statement) {
  // { x } — tail; { x; } — expression statement (§4.5).
  auto r = parse("function f() -> int { { 1 } }");
  EXPECT(r.ok());
  FuncDecl* fn = r.output->module->decls[0]->func;
  EXPECT(fn->body->tail != nullptr);
  EXPECT_EQ(fn->body->tail->kind, ExprKind::Block);
  Block* inner = static_cast<Block*>(fn->body->tail);
  EXPECT(inner->tail != nullptr);
  EXPECT(inner->statements.empty());

  auto r2 = parse("function f() -> void { { 1; } }");
  EXPECT(r2.ok());
  FuncDecl* fn2 = r2.output->module->decls[0]->func;
  EXPECT(fn2->body->tail != nullptr);
  Block* inner2 = static_cast<Block*>(fn2->body->tail);
  EXPECT(inner2->tail == nullptr);
  EXPECT_EQ(inner2->statements.size(), std::size_t(1));
}

TEST(for_loop_shape) {
  auto r = parse("function f() -> void { for i in range(3) { println(\"{}\"); } }");
  EXPECT(r.ok());
  FuncDecl* fn = r.output->module->decls[0]->func;
  EXPECT_EQ(fn->body->statements[0]->kind, StmtKind::ForEach); // normalized in Sema
}

TEST(nested_declarations_rejected) {
  auto r = parse("function f() -> void { function g() { } }");
  EXPECT(!r.ok());
  auto r2 = parse("function f() -> void { class c { public { } } }");
  EXPECT(!r2.ok());
}

TEST(import_must_come_first) {
  auto r = parse("function f() { }\nimport math;\n");
  EXPECT(!r.ok());
}

TEST(slice_suffix) {
  auto r = parse("function f(s: string) -> ??? { let v = s[0:2]; return 0; }");
  EXPECT(!r.ok()); // ??? is not a type — but slicing itself parses

  auto r2 = parse("function f(s: string) -> int { let v = s[0:2]; return v.length(); }");
  EXPECT(r2.ok());
  FuncDecl* fn = r2.output->module->decls[0]->func;
  DeclStmt* ds = static_cast<DeclStmt*>(fn->body->statements[0]);
  EXPECT_EQ(ds->kind, StmtKind::DeclStmt);
  EXPECT_EQ(fn->body->statements[1]->kind, StmtKind::Return);
}

TEST(parser_recovers_after_multiple_bad_declarations) {
  auto r = parse(
      "function broken( -> int { return ; }\n"
      "const = ;\n"
      "function valid() -> int { return 1; }\n");
  EXPECT(!r.ok());
  EXPECT(r.output != nullptr);
  EXPECT(r.output->module != nullptr);
}

TEST(malformed_class_member_terminates) {
  // Regression: a visibility group followed by a stray 'static' member used
  // to leave the member loop without consuming a token.
  auto r = parse(
      "class C { public static let k: int = 3; "
      "public { function __constructor__() {} } }\n"
      "function valid() -> int { return 1; }\n");
  EXPECT(!r.ok());
  EXPECT(r.output != nullptr);
  EXPECT(r.output->module != nullptr);
}

TEST(empty_and_comment_only_modules_remain_safe) {
  auto empty = parse("");
  EXPECT(empty.ok());
  EXPECT(empty.output->module != nullptr);
  EXPECT(empty.output->module->decls.empty());

  auto comments = parse("# comment\n# another comment\n");
  EXPECT(comments.ok());
  EXPECT(comments.output->module->decls.empty());
}

int main() { return testfw::runAll(TEST_SUITE_NAME); }
