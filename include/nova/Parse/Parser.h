// Recursive-descent parser for Nova (规范 §4–§6, 附录 A).
//
// The parser is pure syntax: it builds the frontend AST with unresolved names
// and ParsedType trees. All semantic decisions (name resolution, overload
// selection, type checks) belong to Sema. Longest-match token stream is taken
// as-is; `=>`, `::`, `<-` etc. are single tokens.
#pragma once

#include <vector>

#include "nova/Ast/Ast.h"
#include "nova/Lex/Lexer.h"
#include "nova/Support/Diagnostic.h"

namespace nova {

class Parser {
public:
  Parser(AstContext& ctx, const SourceManager& sm, FileIndex file,
         DiagnosticEngine& diags, std::string packageName, std::string moduleName);

  // Parses one module file. Always returns a module (possibly with errors
  // recorded in the diagnostic engine).
  ParseOutput parseModule();

private:
  AstContext& ctx_;
  const SourceManager& sm_;
  FileIndex file_;
  DiagnosticEngine& diags_;
  std::string packageName_;
  std::string moduleName_;
  std::vector<Token> toks_;
  std::size_t pos_ = 0;
  ParseOutput out_;

  // --- token access ---
  const Token& cur() const { return toks_[pos_]; }
  const Token& peek(std::size_t off = 1) const;
  bool at(TokKind k) const { return cur().kind == k; }
  bool atPunct(Punct p) const { return cur().kind == TokKind::Punct && cur().punct == p; }
  bool atKw(Kw k) const { return cur().kind == TokKind::Keyword && cur().keyword == k; }
  bool advance() { if (cur().kind != TokKind::EndOfFile) ++pos_; return true; }
  bool eatPunct(Punct p);
  bool eatKw(Kw k);
  bool expectPunct(Punct p, const char* context);
  bool expectKw(Kw k, const char* context);
  bool expectIdentifier(const char* context, Token& out);
  SourceRange prevRange() const; // span of token at pos_-1
  SourceRange tokSpan(const Token& t) const;

  void errorAtCur(std::string message);
  void error(std::string message, SourceRange r);
  void syncTo(std::initializer_list<Punct> stops); // panic-mode recovery

  // --- declarations ---
  void parseImports(ModuleInfo* module);
  void parseTopLevel(ModuleInfo* module);
  void parseFunctionTail(FuncDecl* fn, Decl* decl, bool isMethod);
  void parseParams(FuncDecl* fn, bool isConstructor);
  void parseClass(Decl* decl);
  void parseMemberGroup(ClassDecl* klass);
  void parseMember(ClassDecl* klass, Visibility vis);

  // --- types ---
  std::unique_ptr<ParsedType> parseType(bool paramContext);
  std::unique_ptr<ParsedType> parseTypeElement(bool paramContext);

  // --- statements ---
  Stmt* parseStatement();
  Stmt* parseLet();
  Stmt* parseLocalConst();
  Stmt* parseLocalTypeAlias();
  Stmt* parseWhile();
  Stmt* parseFor();
  Stmt* parseReturn();
  Stmt* parseJump(StmtKind kind);   // break / continue
  Stmt* parseYield();
  Block* parseBlock();

  // --- expressions ---
  // allowMultiAssign: top-level commas start a multiple assignment (§4.7).
  // Comma-separated argument/index/element lists parse with false so that
  // "[ ] 内的逗号归属索引后缀" (§4.7 [2]).
  Expr* parseExpression(bool allowMultiAssign = true);
  Expr* parseConditional();    // or/xor/and/equality/relational/additive/multiplicative/unary/postfix/primary
  Expr* parseOr();
  Expr* parseXor();
  Expr* parseAnd();
  Expr* parseEquality();
  Expr* parseRelational();
  Expr* parseAdditive();
  Expr* parseMultiplicative();
  Expr* parseUnary();
  Expr* parsePostfix();
  Expr* parsePrimary();
  Expr* parseIf();
  Expr* parseMatch();
  Block* parseBraceBlock();
  Expr* parseArrayLiteral();
  bool isLhsShape(Expr* e) const;
};

} // namespace nova
