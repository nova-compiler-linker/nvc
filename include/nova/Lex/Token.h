// Token definitions for the Nova lexer (规范 §1.4–§1.7).
#pragma once

#include <cstdint>
#include <string>

#include "nova/Support/SourceManager.h"

namespace nova {

enum class TokKind {
  EndOfFile,
  Identifier,
  Keyword,
  IntLiteral,
  FloatLiteral,
  CharLiteral,
  StringLiteral,
  Punct,
};

enum class Kw : std::uint8_t {
  NotKeyword = 0,
#define NOVA_KEYWORD(S, E) E,
#include "nova/Lex/Keywords.def"
#undef NOVA_KEYWORD
};

enum class Punct : std::uint8_t {
#define NOVA_PUNCT(S, E) E,
#include "nova/Lex/Punct.def"
#undef NOVA_PUNCT
};

struct Token {
  TokKind kind = TokKind::EndOfFile;
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
  std::string text;      // identifier spelling / keyword / punct spelling
  Kw keyword = Kw::NotKeyword;
  Punct punct = static_cast<Punct>(0);
  std::uint64_t intValue = 0;   // raw magnitude of an int literal (pre-range-check)
  double floatValue = 0.0;      // float literal value (binary64)
  std::uint8_t charValue = 0;   // decoded char literal byte (0-127 for written literals)
  std::string stringValue;      // decoded string literal bytes (UTF-8)
};

const char* keywordSpelling(Kw k);
const char* punctSpelling(Punct p);

} // namespace nova
