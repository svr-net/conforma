// Patterns looked for byte by byte (src/byte_scan.hpp): what one table of states finds in a text is what
// std::regex_search finds, pattern by pattern, and a pattern that is not read is refused with what is wrong with it.
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

#include "../src/byte_scan.hpp"
#include "test_framework.hpp"

using conforma::ByteScan;

namespace {

ByteScan scan_of(const std::vector<std::string>& patterns) {
  ByteScan s;
  for (const std::string& p : patterns) s.add(p);
  s.build();
  return s;
}

/// The patterns found in a text, by their numbers: "0 2".
std::string found(const ByteScan& s, const std::string& text) {
  std::string out;
  for (const std::uint32_t i : s.found()[s.scan(text)]) out += (out.empty() ? "" : " ") + std::to_string(i);
  return out;
}

/// Every text of up to `most` signs of `signs`.
std::vector<std::string> texts_of(const std::vector<std::string>& signs, int most) {
  std::vector<std::string> out{""};
  std::size_t from = 0;
  for (int n = 0; n < most; ++n) {
    const std::size_t to = out.size();
    for (std::size_t i = from; i < to; ++i) {
      for (const std::string& c : signs) out.push_back(out[i] + c);
    }
    from = to;
  }
  return out;
}

/// The first text in which what the patterns' table finds is not what std::regex finds; "" when there is none.
std::string differs(const std::vector<std::string>& patterns, const std::vector<std::string>& texts) {
  const ByteScan s = scan_of(patterns);
  std::vector<std::regex> rs;
  for (const std::string& p : patterns) rs.emplace_back(p, std::regex::ECMAScript);
  for (const std::string& t : texts) {
    std::vector<std::uint32_t> want;
    for (std::uint32_t i = 0; i < rs.size(); ++i) {
      if (std::regex_search(t, rs[i])) want.push_back(i);
    }
    if (s.found()[s.scan(t)] != want) return "`" + t + "`";
  }
  return "";
}

std::string refused(const std::string& pattern) {
  try {
    ByteScan s;
    s.add(pattern);
  } catch (const std::invalid_argument& e) {
    return e.what();
  }
  return "";
}

}  // namespace

TEST(byte_scan, one_pass_finds_every_pattern_a_text_has) {
  const std::vector<std::string> texts = texts_of({"a", "b", "c", "-"}, 5);
  CHECK_EQ(differs({"a", "ab", "^ab", "ab$", "^ab$", "^$", "^", "$", ""}, texts), std::string());
  CHECK_EQ(differs({"a|bc", "^(a|bc)+$", "^(?:ab|b)c?$", "(a|b|)c", "^a|b$", "a(b(c|-)|a)"}, texts), std::string());
  CHECK_EQ(differs({"^a*b", "^a+b", "^a?b", "^a*?b+?$", "(ab)*c", "^(a*)*b$", "^(a|b*)+c$"}, texts), std::string());
  CHECK_EQ(differs({"^a{2}$", "^a{2,}$", "^a{1,3}b", "^(ab){0,2}$", "a{0}b", "^[ab]{3}c?$"}, texts), std::string());
  CHECK_EQ(differs({"[ab]c", "[^ab]", "[a-c]-", "[-a]b", "[a-]b", "[^-]$", "^[a\\-]+$"}, texts), std::string());
  CHECK_EQ(differs({"a^b", "a$b", "(^a|-)b", "(a|$)b"}, texts), std::string());
}

TEST(byte_scan, classes_of_bytes_and_signs_after_a_backslash) {
  const std::vector<std::string> texts =
      texts_of({"a", "F", "z", "0", "9", "_", " ", "\t", "\n", "\r", "\v", "\f", ".", "(", "\\", "\x7F", "\x01", "\xC3\xA9"}, 2);
  CHECK_EQ(differs({"\\w", "\\W", "\\d", "\\D", "\\s", "\\S", ".", "^.$", "^..$"}, texts), std::string());
  CHECK_EQ(differs({"[[:upper:]]", "[[:lower:]]", "[[:alpha:]]", "[[:digit:]]", "[[:alnum:]]", "[[:punct:]]", "[[:space:]]", "[[:blank:]]",
                    "[[:cntrl:]]", "[[:graph:]]", "[[:print:]]", "[[:xdigit:]]"},
                   texts),
           std::string());
  CHECK_EQ(differs({"\\.", "\\(", "\\\\", "\\t", "\\n", "\\r", "\\f", "\\v", "\\x61", "\\x7f", "\\x7F", "\\_"}, texts), std::string());
  CHECK_EQ(differs({"[\\w.]$", "[^\\s]a", "[[:digit:]_-]", "[\\x30-\\x39]a", "[(.]", "[0-9a]z"}, texts), std::string());
  // A letter outside ASCII is its bytes, one after another.
  CHECK_EQ(differs({"\xC3\xA9", "^[\xC3\xA9]{2}$", "[^\xC3\xA9]"}, texts), std::string());
  // `\X` is one character of UTF-8, of one to four bytes.
  const ByteScan one = scan_of({"^\\X$", "^\\X{2}$", "^=\\X+"});
  const std::vector<std::string> letters = {"a", "\n", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80"};
  for (const std::string& a : letters) {
    CHECK_EQ(found(one, a), std::string("0"));
    CHECK_EQ(found(one, "=" + a), std::string("1 2"));
    for (const std::string& b : letters) CHECK_EQ(found(one, a + b), std::string("1"));
  }
  CHECK_EQ(found(one, ""), std::string());
  CHECK_EQ(found(one, "\xC3"), std::string());
  // `\0` is the byte 0.
  const ByteScan zero = scan_of({"a\\0b"});
  CHECK_EQ(found(zero, std::string("a\0b", 3)), std::string("0"));
  CHECK_EQ(found(zero, "a0b"), std::string());
}

TEST(byte_scan, a_pattern_that_is_not_read_is_refused) {
  CHECK_EQ(refused("a)"), std::string("a `)` that closes nothing"));
  CHECK_EQ(refused("(a"), std::string("a `(` that is not closed"));
  CHECK_EQ(refused("[a"), std::string("a `[` that is not closed"));
  CHECK_EQ(refused("(?=a)"), std::string("a group that looks around itself"));
  CHECK_EQ(refused("*a"), std::string("a count of nothing"));
  CHECK_EQ(refused("a|+"), std::string("a count of nothing"));
  for (const char* p : {"a{", "a{,2}", "a{2", "a{2,1}", "a{2,x}", "a{1001}"}) CHECK_EQ(refused(p), std::string("a `{` that is no count"));
  CHECK_EQ(refused("a\\"), std::string("a `\\` with nothing after it"));
  for (const char* p : {"\\x6", "\\xg1"}) CHECK_EQ(refused(p), std::string("a `\\x` without its two digits"));
  for (const char* p : {"\\1", "\\b", "(a)\\1", "[\\X]"}) CHECK_EQ(refused(p), std::string("a letter or digit after `\\` that means nothing here"));
  for (const char* p : {"[[:word:]]", "[[.a.]]", "[[=a=]]", "[[:alpha"}) CHECK_EQ(refused(p), std::string("a class of bytes with no such name"));
  for (const char* p : {"[b-a]", "[a-\\d]"}) CHECK_EQ(refused(p), std::string("a range that ends before it begins"));
  CHECK_EQ(refused(std::string(300, '(') + std::string(300, ')')), std::string("groups nested too deep"));
  CHECK_EQ(refused("((a{1000}){1000}){2}"), std::string("a pattern that is too long"));
  CHECK_EQ(refused("a{1000}"), std::string());
}

TEST(byte_scan, a_table_is_as_large_as_it_is_let_be) {
  ByteScan s;
  s.add("a.{8}$");  // which of the last nine bytes were an a: 2^9 states and some
  CHECK_THROWS(s.build(100));
  s.build();
  CHECK(s.states() > 256);
  CHECK_EQ(found(s, "bba12345678"), std::string("0"));
  CHECK_EQ(found(s, "bba1234567"), std::string());
  // With no pattern there is nothing to find.
  const ByteScan none = scan_of({});
  CHECK_EQ(found(none, "a"), std::string());
}
