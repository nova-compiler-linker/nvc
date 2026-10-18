#define TEST_SUITE_NAME "lexer"
#include "test_main.h"

#include "nova/Lex/Lexer.h"
#include "nova/Support/Diagnostic.h"

using namespace nova;

namespace {

struct LexResult {
  std::vector<Token> tokens;
  std::vector<Diagnostic> diags;
};

LexResult lex(const std::string& src) {
  SourceManager sm;
  FileIndex f = sm.addFile("test.nova", src);
  DiagnosticEngine diags(sm);
  Lexer lexer(sm, f, diags);
  LexResult r;
  r.tokens = lexer.tokenize();
  r.diags = diags.diagnostics();
  return r;
}

bool hasError(const LexResult& r) {
  for (const auto& d : r.diags) {
    if (d.severity == Severity::Error || d.severity == Severity::Fatal) return true;
  }
  return false;
}

const Token* next(const LexResult& r, std::size_t& i) {
  if (i >= r.tokens.size()) return nullptr;
  return &r.tokens[i++];
}

} // namespace

TEST(basic_tokens) {
  auto r = lex("let x = 1;");
  EXPECT(!hasError(r));
  std::size_t i = 0;
  const Token* t = next(r, i);
  EXPECT(t && t->kind == TokKind::Keyword && t->keyword == Kw::Let);
  t = next(r, i);
  EXPECT(t && t->kind == TokKind::Identifier && t->text == "x");
  t = next(r, i);
  EXPECT(t && t->kind == TokKind::Punct && t->punct == Punct::Assign);
  t = next(r, i);
  EXPECT(t && t->kind == TokKind::IntLiteral && t->intValue == 1);
  t = next(r, i);
  EXPECT(t && t->kind == TokKind::Punct && t->punct == Punct::Semi);
  t = next(r, i);
  EXPECT(t && t->kind == TokKind::EndOfFile);
}

TEST(longest_match_operators) {
  auto r = lex("a<>b a<=b a=>b a::b a<-b a->b a==b a>=b");
  EXPECT(!hasError(r));
  std::vector<Punct> expected{
      Punct::NotEqual,  Punct::LessEqual, Punct::FatArrow, Punct::ScopeRes,
      Punct::Inherit,   Punct::Arrow,     Punct::EqualEqual, Punct::GreaterEqual,
  };
  std::size_t idx = 0;
  int found = 0;
  for (const Token& t : r.tokens) {
    if (t.kind == TokKind::Punct) {
      EXPECT(idx < expected.size());
      if (idx < expected.size()) {
        EXPECT_EQ(t.punct, expected[idx]);
      }
      ++idx;
      ++found;
    }
  }
  EXPECT_EQ(found, (int)expected.size());
}

TEST(comments_and_script_line) {
  auto r = lex("#!/usr/bin/env nova\nlet a = 1 # trailing\n+ 2;\n");
  EXPECT(!hasError(r));
  // let a = 1 + 2 ;
  int kw = 0, plus = 0;
  for (const Token& t : r.tokens) {
    if (t.kind == TokKind::Keyword && t.keyword == Kw::Let) ++kw;
    if (t.kind == TokKind::Punct && t.punct == Punct::Plus) ++plus;
  }
  EXPECT_EQ(kw, 1);
  EXPECT_EQ(plus, 1);
}

TEST(numeric_literals) {
  auto r = lex("123 0x10 0b101 1_000 1.5 1. .5 1e10 1.5e-3");
  EXPECT(!hasError(r));
  std::vector<std::uint64_t> ints{123, 16, 5, 1000};
  std::size_t ii = 0;
  int floats = 0;
  for (const Token& t : r.tokens) {
    if (t.kind == TokKind::IntLiteral) {
      EXPECT(ii < ints.size());
      if (ii < ints.size()) EXPECT_EQ(t.intValue, ints[ii]);
      ++ii;
    } else if (t.kind == TokKind::FloatLiteral) {
      ++floats;
    }
  }
  EXPECT_EQ(ii, ints.size());
  EXPECT_EQ(floats, 5);
}

TEST(int_range_flagged_in_sema_not_lexer) {
  // The lexer stores magnitudes; range errors surface in Sema. Huge values do
  // not crash the lexer.
  auto r = lex("99999999999999999999");
  EXPECT(!hasError(r));
}

TEST(string_escapes_and_utf8) {
  auto r = lex("\"a\\n\\t\\\"\\\\\\0\" \"héllo\"");
  EXPECT(!hasError(r));
  std::size_t strings = 0;
  for (const Token& t : r.tokens) {
    if (t.kind == TokKind::StringLiteral) {
      ++strings;
      if (strings == 1) {
        std::string expected = "a\n\t\"\\\0";
        expected.push_back('\0');
        expected.resize(5); // a \n \t " \  \0 -> 6 bytes total
        EXPECT_EQ(t.stringValue.size(), std::size_t(6));
        EXPECT_EQ(t.stringValue[0], 'a');
        EXPECT_EQ(t.stringValue[1], '\n');
        EXPECT_EQ(t.stringValue[4], '\\');
        EXPECT_EQ(t.stringValue[5], '\0');
      } else {
        // "héllo" — UTF-8: é is two bytes.
        EXPECT_EQ(t.stringValue.size(), std::size_t(6));
      }
    }
  }
  EXPECT_EQ(strings, std::size_t(2));
}

TEST(char_literals) {
  auto r = lex("'a' '\\n' '\"'");
  EXPECT(!hasError(r));
  std::vector<std::uint8_t> expected{'a', '\n', '"'};
  std::size_t i = 0;
  for (const Token& t : r.tokens) {
    if (t.kind == TokKind::CharLiteral) {
      EXPECT(i < expected.size());
      if (i < expected.size()) EXPECT_EQ(t.charValue, expected[i]);
      ++i;
    }
  }
  EXPECT_EQ(i, expected.size());
}

TEST(char_literal_rejects_non_ascii) {
  auto r = lex("'é'");
  EXPECT(hasError(r));
}

TEST(identifiers_with_dollar_and_underscore) {
  // '$' and '_' are ordinary identifier characters (§1.4); a bare '$' is a
  // valid (if unusual) identifier per the grammar.
  auto r = lex("$x _ $ foo_bar $0k");
  EXPECT(!hasError(r));
  int idents = 0;
  for (const Token& t : r.tokens) {
    if (t.kind == TokKind::Identifier) ++idents;
  }
  EXPECT_EQ(idents, 5);
}

TEST(illegal_characters) {
  auto r = lex("a ! b");
  EXPECT(hasError(r));
  auto r2 = lex("a && b");
  // '&&' is not an operator; two '&' punctuators are lexed (grammar rejects).
  EXPECT(!hasError(r2));
}

TEST(elif_is_not_accepted_keyword_spelling) {
  // 'elif' lexes as identifier 'elif' (not a keyword), which the parser rejects.
  auto r = lex("elif");
  EXPECT(!hasError(r));
  bool isIdent = false;
  for (const Token& t : r.tokens) {
    if (t.kind == TokKind::Identifier && t.text == "elif") isIdent = true;
  }
  EXPECT(isIdent);
}

TEST(keywords_complete) {
  auto r = lex(
      "and array async await bool break char class const continue else elseif false "
      "float for function if import in int let match none not or override private "
      "protected public return self static string super true type void while xor yield");
  EXPECT(!hasError(r));
  int keywords = 0;
  for (const Token& t : r.tokens) {
    if (t.kind == TokKind::Keyword) ++keywords;
  }
  EXPECT_EQ(keywords, 40);
}

TEST(malformed_literals_report_lexical_errors) {
  EXPECT(hasError(lex("\"unterminated")));
  EXPECT(hasError(lex("'ab'")));
  EXPECT(hasError(lex("\"bad\\q\"")));
}

TEST(whitespace_variants_are_ignored) {
  auto r = lex(" \t\r\n let\r\n value\t=\t42 ; ");
  EXPECT(!hasError(r));
  int identifiers = 0;
  for (const Token& token : r.tokens) {
    if (token.kind == TokKind::Identifier && token.text == "value") ++identifiers;
  }
  EXPECT_EQ(identifiers, 1);
}

int main() { return testfw::runAll(TEST_SUITE_NAME); }
