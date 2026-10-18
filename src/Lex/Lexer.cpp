#include "nova/Lex/Lexer.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>

namespace nova {

const char* keywordSpelling(Kw k) {
  switch (k) {
#define NOVA_KEYWORD(S, E) case Kw::E: return S;
#include "nova/Lex/Keywords.def"
#undef NOVA_KEYWORD
    default: return "";
  }
}

const char* punctSpelling(Punct p) {
  switch (p) {
#define NOVA_PUNCT(S, E) case Punct::E: return S;
#include "nova/Lex/Punct.def"
#undef NOVA_PUNCT
    default: return "";
  }
}

Lexer::Lexer(const SourceManager& sm, FileIndex file, DiagnosticEngine& diags)
    : sm_(sm), file_(file), src_(sm.content(file)), diags_(diags) {}

char Lexer::peek(std::uint32_t off) const {
  std::uint32_t i = pos_ + off;
  return i < src_.size() ? src_[i] : '\0';
}

std::uint32_t Lexer::codePointLength(char lead) const {
  unsigned char c = static_cast<unsigned char>(lead);
  if ((c & 0x80u) == 0x00u) return 1;
  if ((c & 0xE0u) == 0xC0u) return 2;
  if ((c & 0xF0u) == 0xE0u) return 3;
  if ((c & 0xF8u) == 0xF0u) return 4;
  return 1;
}

void Lexer::error(std::string message, std::uint32_t begin, std::uint32_t end) {
  SourceRange r;
  r.file = file_;
  r.begin = begin;
  r.end = end > begin ? end : begin + 1;
  diags_.report(Severity::Error, diag::Lexical, std::move(message), r);
}

Token Lexer::makeToken(TokKind kind, std::uint32_t begin) {
  Token t;
  t.kind = kind;
  t.begin = begin;
  t.end = pos_;
  return t;
}

void Lexer::push(Token t) { out_.push_back(std::move(t)); }

void Lexer::skipTrivia(bool skipScriptLine) {
  // Script line: first line starting with "#!/" is ignored entirely (§1.1 [3]).
  if (skipScriptLine && src_.size() >= 3 && src_[0] == '#' && src_[1] == '!' && src_[2] == '/') {
    while (!atEnd() && peek() != '\n' && peek() != '\r') ++pos_;
  }
  while (!atEnd()) {
    char c = peek();
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      ++pos_; // \n, \r\n, \r are equivalent line terminators (§1.1 [2])
    } else if (c == '#') {
      // Comment: '#' to end of line, replaced by a single space (§1.2/§1.3).
      while (!atEnd() && peek() != '\n' && peek() != '\r') ++pos_;
    } else {
      break;
    }
  }
}

void Lexer::lexIdentifierOrKeyword() {
  std::uint32_t begin = pos_;
  while (!atEnd()) {
    char c = peek();
    bool identChar = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                     (c >= '0' && c <= '9') || c == '_' || c == '$';
    if (!identChar) break;
    ++pos_;
  }
  Token t = makeToken(TokKind::Identifier, begin);
  t.text = src_.substr(begin, pos_ - begin);
#define NOVA_KEYWORD(S, E) \
  if (t.text == S) { t.kind = TokKind::Keyword; t.keyword = Kw::E; }
#include "nova/Lex/Keywords.def"
#undef NOVA_KEYWORD
  push(std::move(t));
}

void Lexer::lexNumber() {
  std::uint32_t begin = pos_;

  if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
    // Hex literal: "0x" hex-digit { hex-digit } (附录 A.1).
    pos_ += 2;
    std::uint64_t value = 0;
    bool any = false;
    while (!atEnd()) {
      char c = peek();
      int d;
      if (c >= '0' && c <= '9') d = c - '0';
      else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
      else break;
      value = value * 16 + static_cast<std::uint64_t>(d);
      if (value > 0xFFFFFFFFull) value = 0xFFFFFFFFull + 1; // saturate; sema rejects
      ++pos_;
      any = true;
    }
    if (!any) {
      error("hex literal requires at least one digit after '0x'", begin, pos_ + 1);
      while (!atEnd() && (isalnum(static_cast<unsigned char>(peek())) || peek() == '_')) ++pos_;
      return;
    }
    Token t = makeToken(TokKind::IntLiteral, begin);
    t.intValue = value;
    push(std::move(t));
    return;
  }

  if (peek() == '0' && (peek(1) == 'b' || peek(1) == 'B')) {
    // Binary literal: "0b" ( "0" | "1" ) { "0" | "1" }.
    pos_ += 2;
    std::uint64_t value = 0;
    bool any = false;
    while (!atEnd() && (peek() == '0' || peek() == '1')) {
      value = value * 2 + static_cast<std::uint64_t>(peek() - '0');
      if (value > 0xFFFFFFFFull) value = 0xFFFFFFFFull + 1;
      ++pos_;
      any = true;
    }
    if (!any) {
      error("binary literal requires at least one digit after '0b'", begin, pos_ + 1);
      while (!atEnd() && (isalnum(static_cast<unsigned char>(peek())) || peek() == '_')) ++pos_;
      return;
    }
    Token t = makeToken(TokKind::IntLiteral, begin);
    t.intValue = value;
    push(std::move(t));
    return;
  }

  // Decimal integer or float (§1.5 float grammar):
  //   digits "." [digits] [exponent] | digits exponent
  // Longest match: "1." and "1.e3" are valid float tokens.
  auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
  auto skipDigits = [&]() {
    while (!atEnd() && isDigit(peek())) ++pos_;
  };
  auto atExponent = [&]() {
    if (atEnd() || (peek() != 'e' && peek() != 'E')) return false;
    if (isDigit(peek(1))) return true;
    if ((peek(1) == '+' || peek(1) == '-') && isDigit(peek(2))) return true;
    return false;
  };

  bool isFloat = false;
  while (!atEnd() && (isDigit(peek()) || peek() == '_')) {
    if (peek() == '_' && !isDigit(peek(1))) {
      error("'_' must appear between digits in a numeric literal", pos_, pos_ + 1);
    }
    ++pos_;
  }
  if (!atEnd() && peek() == '.') {
    // Digits "." — always a float under longest match ("1.", "1.5", "1.e3").
    isFloat = true;
    ++pos_;
    skipDigits();
  }
  if (atExponent()) {
    isFloat = true;
    ++pos_;
    if (peek() == '+' || peek() == '-') ++pos_;
    skipDigits();
  }

  std::string text = src_.substr(begin, pos_ - begin);
  if (isFloat) {
    std::string normalized;
    normalized.reserve(text.size());
    for (char c : text) {
      if (c != '_') normalized.push_back(c);
    }
    Token t = makeToken(TokKind::FloatLiteral, begin);
    errno = 0;
    t.floatValue = std::strtod(normalized.c_str(), nullptr);
    push(std::move(t));
    return;
  }

  std::uint64_t value = 0;
  bool saturated = false;
  for (char c : text) {
    if (c == '_') continue;
    std::uint64_t next = value * 10 + static_cast<std::uint64_t>(c - '0');
    if (next < value || next > 0xFFFFFFFFull) saturated = true;
    value = next;
  }
  if (saturated) value = 0xFFFFFFFFull + 1; // out of int range; sema reports
  Token t = makeToken(TokKind::IntLiteral, begin);
  t.intValue = value;
  push(std::move(t));
}

bool Lexer::lexEscape(std::uint8_t& value) {
  // pos_ points at the backslash.
  char e = peek(1);
  std::uint32_t begin = pos_;
  ++pos_;
  ++pos_;
  switch (e) {
    case 'n': value = 0x0A; return true;
    case 'r': value = 0x0D; return true;
    case 't': value = 0x09; return true;
    case '\\': value = 0x5C; return true;
    case '\'': value = 0x27; return true;
    case '"': value = 0x22; return true;
    case '0': value = 0x00; return true;
    default:
      error("unknown escape sequence", begin, pos_);
      value = 0;
      return false;
  }
}

void Lexer::lexCharLiteral() {
  std::uint32_t begin = pos_;
  ++pos_; // consume '
  std::uint8_t value = 0;
  std::uint32_t count = 0;
  while (!atEnd() && peek() != '\'' && peek() != '\n' && peek() != '\r') {
    char c = peek();
    std::uint32_t len = codePointLength(c);
    if (len > 1) {
      // Non-ASCII code point: written char literals are ASCII-only (§1.5/S-31).
      error("character literal must be a single ASCII character (0-127); "
            "non-ASCII bytes are only valid inside string literals",
            begin, pos_ + len);
      pos_ += len;
      ++count;
      continue;
    }
    if (c == '\\') {
      if (pos_ + 1 >= src_.size()) {
        error("unterminated escape sequence", begin, pos_);
        return;
      }
      std::uint8_t v = 0;
      lexEscape(v);
      value = v;
    } else {
      value = static_cast<std::uint8_t>(c);
      ++pos_;
    }
    ++count;
  }
  if (atEnd() || peek() != '\'') {
    error("unterminated character literal", begin, pos_);
    return;
  }
  ++pos_; // consume '
  if (count == 0) {
    error("empty character literal", begin, pos_);
    return;
  }
  if (count > 1) {
    error("character literal must contain exactly one character", begin, pos_);
    return;
  }
  Token t = makeToken(TokKind::CharLiteral, begin);
  t.charValue = value;
  push(std::move(t));
}

void Lexer::lexStringLiteral() {
  std::uint32_t begin = pos_;
  ++pos_; // consume "
  std::string bytes;
  for (;;) {
    if (atEnd() || peek() == '\n' || peek() == '\r') {
      error("unterminated string literal", begin, pos_);
      break;
    }
    char c = peek();
    if (c == '"') {
      ++pos_;
      break;
    }
    if (c == '\\') {
      if (pos_ + 1 >= src_.size()) {
        error("unterminated escape sequence", begin, pos_);
        break;
      }
      std::uint8_t v = 0;
      lexEscape(v);
      bytes.push_back(static_cast<char>(v));
      continue;
    }
    std::uint32_t len = codePointLength(c);
    for (std::uint32_t i = 0; i < len && pos_ + i < src_.size(); ++i) {
      bytes.push_back(src_[pos_ + i]);
    }
    pos_ += len;
  }
  Token t = makeToken(TokKind::StringLiteral, begin);
  t.stringValue = std::move(bytes);
  push(std::move(t));
}

void Lexer::lexPunct() {
  std::uint32_t begin = pos_;
  // Two-character punctuators first (longest match, §1.2 [2]).
  char c0 = peek();
  char c1 = peek(1);
  bool twoFound = false;
  Punct two = Punct::ScopeRes;
  if (c0 == ':' && c1 == ':') { two = Punct::ScopeRes; twoFound = true; }
  else if (c0 == '-' && c1 == '>') { two = Punct::Arrow; twoFound = true; }
  else if (c0 == '=' && c1 == '>') { two = Punct::FatArrow; twoFound = true; }
  else if (c0 == '<' && c1 == '-') { two = Punct::Inherit; twoFound = true; }
  else if (c0 == '<' && c1 == '=') { two = Punct::LessEqual; twoFound = true; }
  else if (c0 == '>' && c1 == '=') { two = Punct::GreaterEqual; twoFound = true; }
  else if (c0 == '=' && c1 == '=') { two = Punct::EqualEqual; twoFound = true; }
  else if (c0 == '<' && c1 == '>') { two = Punct::NotEqual; twoFound = true; }

  if (twoFound) {
    pos_ += 2;
    Token t = makeToken(TokKind::Punct, begin);
    t.punct = two;
    t.text = src_.substr(begin, 2);
    push(std::move(t));
    return;
  }

  Punct one = static_cast<Punct>(0);
  switch (c0) {
    case '+': one = Punct::Plus; break;
    case '-': one = Punct::Minus; break;
    case '*': one = Punct::Star; break;
    case '/': one = Punct::Slash; break;
    case '%': one = Punct::Percent; break;
    case '<': one = Punct::Less; break;
    case '>': one = Punct::Greater; break;
    case '=': one = Punct::Assign; break;
    case '(': one = Punct::LParen; break;
    case ')': one = Punct::RParen; break;
    case '[': one = Punct::LBracket; break;
    case ']': one = Punct::RBracket; break;
    case '{': one = Punct::LBrace; break;
    case '}': one = Punct::RBrace; break;
    case ';': one = Punct::Semi; break;
    case ',': one = Punct::Comma; break;
    case ':': one = Punct::Colon; break;
    case '.': one = Punct::Dot; break;
    case '|': one = Punct::Pipe; break;
    case '&': one = Punct::Amp; break;
    default: break;
  }
  if (one != static_cast<Punct>(0)) {
    ++pos_;
    Token t = makeToken(TokKind::Punct, begin);
    t.punct = one;
    t.text = src_.substr(begin, 1);
    push(std::move(t));
    return;
  }

  std::uint32_t len = codePointLength(c0);
  error("unexpected character in source: only printable ASCII, '@' and '$' are "
        "allowed outside string literals (§1.1)",
        begin, begin + len);
  pos_ += len;
}

std::vector<Token> Lexer::tokenize() {
  out_.clear();
  pos_ = 0;
  bool firstSkip = true;
  for (;;) {
    skipTrivia(firstSkip);
    firstSkip = false;
    if (atEnd()) break;
    char c = peek();
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$') {
      lexIdentifierOrKeyword();
    } else if (c >= '0' && c <= '9') {
      lexNumber();
    } else if (c == '\'') {
      lexCharLiteral();
    } else if (c == '"') {
      lexStringLiteral();
    } else if (c == '.') {
      // ".5" float or '.' punctuator (longest match).
      if (peek(1) >= '0' && peek(1) <= '9') {
        lexNumber();
      } else {
        lexPunct();
      }
    } else {
      lexPunct();
    }
  }
  Token eof;
  eof.kind = TokKind::EndOfFile;
  eof.begin = pos_;
  eof.end = pos_;
  out_.push_back(eof);
  return std::move(out_);
}

} // namespace nova
