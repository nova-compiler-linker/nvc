// Nova lexer (规范 §1 词法结构).
//
// Translation phases ①–③ (§1.2): newline normalization is implicit (the lexer
// treats \n, \r\n and \r as line terminators), comments become whitespace and
// tokenization applies longest-match without context.
#pragma once

#include <vector>

#include "nova/Lex/Token.h"
#include "nova/Support/Diagnostic.h"

namespace nova {

class Lexer {
public:
  Lexer(const SourceManager& sm, FileIndex file, DiagnosticEngine& diags);

  // Tokenizes the whole buffer; always terminates with a single EndOfFile token.
  std::vector<Token> tokenize();

private:
  const SourceManager& sm_;
  FileIndex file_;
  const std::string& src_;
  DiagnosticEngine& diags_;
  std::vector<Token> out_;
  std::uint32_t pos_ = 0;

  bool atEnd() const { return pos_ >= src_.size(); }
  char peek(std::uint32_t off = 0) const;
  std::uint32_t codePointLength(char lead) const;

  void skipTrivia(bool skipScriptLine);
  void lexIdentifierOrKeyword();
  void lexNumber();
  void lexCharLiteral();
  void lexStringLiteral();
  void lexPunct();
  bool lexEscape(std::uint8_t& value); // after backslash; false on error
  void error(std::string message, std::uint32_t begin, std::uint32_t end);

  Token makeToken(TokKind kind, std::uint32_t begin);
  void push(Token t);
};

} // namespace nova
