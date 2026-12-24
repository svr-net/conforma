// Conforma - link grammars (include/conforma/links.hpp): a dictionary of words and their connector formulas, compiled
// to bytes.
//
// What is here is what a program cannot write as well in Conforma: the dictionary's files compiled to bytes, a text cut
// into sentences and tokens by the affix file, a word's class by the regex file, a whole linkage checked by the knowledge
// file, and the dictionary given whole to std:links, whose program puts it in a space and reads sentences from that space
// (src/stdlib.cpp, kLinks).
#include "conforma/links.hpp"

#include "byte_scan.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <iterator>
#include <set>
#include <thread>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <queue>
#include <regex>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace conforma::links {
namespace {

// --- bytes ----------------------------------------------------------------------------------------------------------

struct Writer {
  std::string out;
  void u8(std::uint8_t v) { out.push_back(static_cast<char>(v)); }
  void var(std::uint64_t v) {
    while (v >= 0x80) {
      out.push_back(static_cast<char>((v & 0x7F) | 0x80));
      v >>= 7;
    }
    out.push_back(static_cast<char>(v));
  }
  void f32(float f) {
    std::uint32_t b = 0;
    std::memcpy(&b, &f, 4);
    for (int k = 0; k < 4; ++k) out.push_back(static_cast<char>((b >> (8 * k)) & 0xFF));
  }
  void f64(double d) {
    std::uint64_t b = 0;
    std::memcpy(&b, &d, 8);
    for (int k = 0; k < 8; ++k) out.push_back(static_cast<char>((b >> (8 * k)) & 0xFF));
  }
  void text(std::string_view s) {
    var(s.size());
    out.append(s);
  }
  void integer(std::int64_t v) { var((static_cast<std::uint64_t>(v) << 1) ^ static_cast<std::uint64_t>(v >> 63)); }
};

struct Reader {
  std::string_view in;
  std::size_t at = 0;
  [[noreturn]] void bad(const char* what) const {
    throw std::runtime_error(std::string("not a link grammar: ") + what + " at byte " + std::to_string(at));
  }
  void need(std::size_t n) const {
    if (in.size() - at < n) bad("the bytes end");
  }
  std::uint8_t u8() {
    need(1);
    return static_cast<std::uint8_t>(in[at++]);
  }
  std::uint64_t var() {
    std::uint64_t v = 0;
    for (int shift = 0; shift < 64; shift += 7) {
      const std::uint8_t b = u8();
      v |= static_cast<std::uint64_t>(b & 0x7F) << shift;
      if ((b & 0x80) == 0) return v;
    }
    bad("a number too long");
  }
  float f32() {
    need(4);
    std::uint32_t b = 0;
    for (int k = 0; k < 4; ++k) b |= static_cast<std::uint32_t>(static_cast<unsigned char>(in[at + static_cast<std::size_t>(k)])) << (8 * k);
    at += 4;
    float f = 0;
    std::memcpy(&f, &b, 4);
    return f;
  }
  std::size_t count(std::size_t most) {
    const std::uint64_t n = var();
    if (n > most || n > in.size()) bad("a count too large");
    return static_cast<std::size_t>(n);
  }
  std::uint32_t below(std::size_t limit) {
    const std::uint64_t n = var();
    if (n >= limit) bad("a number out of range");
    return static_cast<std::uint32_t>(n);
  }
  std::string text() {
    const std::size_t n = count(in.size());
    need(n);
    std::string s(in.substr(at, n));
    at += n;
    return s;
  }
};

std::uint64_t hash_bytes(std::string_view s) {
  std::uint64_t h = 1469598103934665603ull;
  for (const char c : s) {
    h ^= static_cast<unsigned char>(c);
    h *= 1099511628211ull;
  }
  return h;
}

bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }
bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alpha(char c) { return is_upper(c) || is_lower(c); }

std::string lower_ascii(std::string_view s) {
  std::string out(s);
  for (char& c : out) {
    if (is_upper(c)) c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

// --- the dictionary -------------------------------------------------------------------------------------------------

constexpr std::uint8_t kCon = 0;
constexpr std::uint8_t kAnd = 1;
constexpr std::uint8_t kOr = 2;
constexpr std::uint8_t kRef = 3;  // while compiling only: a macro or word named in a formula, made an kAnd of it after

constexpr std::uint8_t kUnlimited = 255;

/// A connector as the dictionary writes it, without `@` and its direction: "hWl", "Ss*s".
struct Con {
  std::string name;
  std::uint8_t hd = 0;     ///< 'h' (the head end of its link), 'd' (the dependent end) or 0
  std::uint32_t upper = 0;  ///< the number of its upper-case part
  std::string lower;       ///< its subscript: lower-case letters and '*'
  std::uint8_t limit = 0;  ///< the longest link it makes, in words; 0: the default (`short_length`), 255: any
};

struct Node {
  std::uint8_t type = kAnd;
  char dir = 0;          ///< kCon: '+' (links right) or '-' (links left)
  bool multi = false;    ///< kCon: '@', one or more links
  float cost = 0;
  std::uint32_t con = 0;    ///< kCon: its connector; kRef: the name's number in `refs`
  std::uint32_t first = 0;  ///< kAnd, kOr: its operands, kids[first, first + count)
  std::uint32_t count = 0;
};

struct Entry {
  std::string name;  ///< as the dictionary writes it, with its subscript: "dog.n"
  std::uint32_t root = 0;
};

struct Pattern {
  bool negated = false;
  std::string text;
};

/// A class of words by regex ("<CAPITALIZED-WORDS>"): a word is of it when it matches one of its patterns and none of
/// its negated ones.
struct WordClass {
  std::string name;
  std::vector<Pattern> patterns;
};

/// A rule of the dictionary's knowledge file that a sentence must keep: a link like `trigger` needs a link like one of
/// `required` in the same sentence. In a pattern, '#' stands for any letter and a missing letter for '*'.
struct Rule {
  std::string trigger;
  std::vector<std::string> required;
};

/// What a link name is to the checks of a whole linkage: for each rule, whether the name is the rule's link and whether it
/// is one of the links the rule names; whether it is of each set of links of the knowledge file; and the type of the
/// domain it starts. Worked out once for each name a sentence's linkages have.
struct LabelFacts {
  std::vector<bool> trigger, required, bar_trigger, bar_required, cycle;
  bool ignored = false, starter = false, contained = false, urfl = false, urfl_only = false, left = false, restricted = false;
  char type = 0;
};

/// The word classes from number `first` up to number `last`, their patterns looked for in one pass over a word: `of`
/// gives, for each set of patterns found, the first of those classes the word is of (-1: none).
struct ClassScan {
  ByteScan scan;
  std::vector<std::int32_t> of;
};

/// Finds a word by its spelling wherever it stands, without a copy of it.
struct SpellingHash {
  using is_transparent = void;
  std::size_t operator()(std::string_view s) const { return std::hash<std::string_view>{}(s); }
};

/// Punctuation split from the middle of a word: a string, or (group >= 0) a regex whose capture group is the punctuation.
struct Splitter {
  std::string text;
  int group = -1;
};

}  // namespace

struct GrammarParts {
  std::vector<std::string> uppers;
  std::vector<Con> cons;
  std::vector<Node> nodes;
  std::vector<std::uint32_t> kids;
  std::vector<Entry> entries;
  std::unordered_map<std::string, std::vector<std::uint32_t>, SpellingHash, std::equal_to<>> words;
  std::vector<WordClass> classes;
  std::vector<std::string> lpunc, rpunc, suffixes, prefixes;
  std::vector<Splitter> mpunc;
  // The affix file's quotation marks and bullets, one character each: a capitalized word after one may be capitalized
  // by convention (and so is read as its lower-case word too).
  std::vector<std::string> quotes, bullets;
  // The knowledge file (read_knowledge): the rules that a link needs another, the rules that it
  // bars others, the links that must lie on a cycle, the domains, and the domain types that must be bounded.
  std::vector<Rule> rules, bars;
  std::vector<std::vector<std::string>> cycles;
  std::vector<std::string> starters, urfl_starters, urfl_only_starters, left_starters, contained, ignored, restricted;
  std::vector<std::pair<std::string, char>> domain_types;
  std::string bounded;
  float max_cost = 10.0F;
  // The dictionary's empty connector ("#define empty-connector ZZZ;"): the word before a word that can link left by it
  // may link to that word by it, at no cost. English uses it for quotation marks that stand anywhere.
  std::string empty_connector;
  std::uint32_t empty_con = 0;   // its connector's number, `cons.size()` when the dictionary has none
  std::vector<bool> empty_left;  // per entry: whether its formula can link left by the empty connector
  int short_length = 16;

  // Made when loaded.
  std::size_t stride = 0;              // 64-bit words per row of `matches`
  std::vector<std::uint64_t> matches;  // bit b of row a: connectors a and b join
  std::vector<ClassScan> class_scans;  // of the classes in their order, as many together as keep the tables small
  std::vector<std::regex> mpunc_patterns;
  ByteScan mpunc_scan;                     // says which of `mpunc_patterns` a word has before one is looked for
  std::vector<std::size_t> mpunc_numbers;  // per pattern of it, its number in `mpunc`
  // Per entry: whether its formula has the dictionary's marker of a common noun or adjective that may name something
  // when capitalized (<marker-common-entity>, the connector XXXGIVEN), or of a name (<marker-entity>, XXXENTITY).
  std::vector<bool> common_entity, entity;
  std::vector<std::uint32_t> left_wall, right_wall, unknown;

  // Names this grammar apart from every other made while the program runs, for what a thread keeps of it.
  const std::uint64_t serial = next_serial();
  static std::uint64_t next_serial() {
    static std::atomic<std::uint64_t> made{0};
    return made.fetch_add(1, std::memory_order_relaxed) + 1;
  }
  GrammarParts() = default;
  GrammarParts(const GrammarParts&) = delete;
  GrammarParts& operator=(const GrammarParts&) = delete;

  bool join(std::uint32_t a, std::uint32_t b) const { return (matches[a * stride + b / 64] >> (b % 64)) & 1U; }
  int reach(std::uint32_t c) const {
    const std::uint8_t l = cons[c].limit;
    return l == 0 ? short_length : l;
  }
  const std::vector<std::uint32_t>* find(std::string_view w) const {
    const auto it = words.find(w);
    return it == words.end() ? nullptr : &it->second;
  }
  /// The class a word not in the dictionary is of, as its number: the first of those with entries that has one of its
  /// patterns in the word and none of its negated ones; -1 when there is none.
  std::int32_t word_class(std::string_view w) const {
    for (const ClassScan& c : class_scans) {
      if (const std::int32_t i = c.of[c.scan.scan(w)]; i >= 0) return i;
    }
    return -1;
  }
  void scan_classes(std::size_t first, std::size_t last);
  /// What a link name is to the checks of the knowledge file.
  LabelFacts facts_of(const std::string& label) const;
  /// Whether a linkage passes the checks of the knowledge file: its links' ends, and what each link's name is to them.
  bool acceptable(const std::vector<std::pair<int, int>>& ends, const std::vector<const LabelFacts*>& labels, int words) const;
  void prepare();
};

namespace {

/// Whether two connectors join: their upper-case parts are the same, their subscripts agree letter by letter where both
/// have one (a '*' agrees with any), and they are not both heads or both dependents.
bool connectors_join(const Con& a, const Con& b) {
  if (a.hd != 0 && b.hd != 0 && a.hd == b.hd) return false;
  if (a.upper != b.upper) return false;
  const std::size_t n = std::min(a.lower.size(), b.lower.size());
  for (std::size_t i = 0; i < n; ++i) {
    if (a.lower[i] != '*' && b.lower[i] != '*' && a.lower[i] != b.lower[i]) return false;
  }
  return true;
}

/// Whether a connector or link name is of a rule's pattern: the upper-case parts are the same, and each letter of the
/// pattern after it is '#' or the name's letter there ('*' where the name has none). A leading 'h' or 'd' of the name is
/// passed over.
bool of_pattern(std::string_view pattern, std::string_view name) {
  std::size_t i = 0, j = 0;
  if (j < name.size() && is_lower(name[j])) ++j;
  while ((i < pattern.size() && (is_upper(pattern[i]) || pattern[i] == '_')) || (j < name.size() && (is_upper(name[j]) || name[j] == '_'))) {
    if (i >= pattern.size() || j >= name.size() || pattern[i] != name[j]) return false;
    ++i;
    ++j;
  }
  for (; i < pattern.size(); ++i) {
    const char c = j < name.size() ? name[j++] : '*';
    if (pattern[i] != '#' && pattern[i] != c) return false;
  }
  return true;
}

// --- compiling: the dictionary's text -------------------------------------------------------------------------------

struct Token {
  std::string text;
  bool special = false;  // one of ( ) { } [ ] ; : & | ^
  bool quoted = false;
  int line = 0;
};

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
bool is_special(char c) { return std::strchr("(){}[];:&|^", c) != nullptr && c != '\0'; }

/// The tokens of a dictionary file: '%' starts a comment to the end of the line; a quoted token ends at a '"' that is
/// followed by a space, a special character or the end (so `"""` is the token `"`).
class Lexer {
 public:
  Lexer(std::string_view text, std::string file) : s_(text), file_(std::move(file)) {}

  bool next(Token& t) {
    skip();
    if (at_ >= s_.size()) return false;
    t = Token{};
    t.line = line_;
    const char c = s_[at_];
    if (c == '"') {
      std::size_t i = at_ + 1;
      while (i < s_.size()) {
        if (s_[i] == '"' && i > at_ + 1 && (i + 1 >= s_.size() || is_space(s_[i + 1]) || is_special(s_[i + 1]))) break;
        if (s_[i] == '\n') ++line_;
        ++i;
      }
      if (i >= s_.size()) fail("a quoted word that does not end");
      t.text = std::string(s_.substr(at_ + 1, i - at_ - 1));
      t.quoted = true;
      at_ = i + 1;
      return true;
    }
    if (is_special(c)) {
      t.text = std::string(1, c);
      t.special = true;
      ++at_;
      return true;
    }
    const std::size_t from = at_;
    while (at_ < s_.size() && !is_space(s_[at_]) && !is_special(s_[at_]) && s_[at_] != '%') ++at_;
    t.text = std::string(s_.substr(from, at_ - from));
    return true;
  }

  [[noreturn]] void fail(const std::string& what) const {
    throw std::invalid_argument(file_ + ", line " + std::to_string(line_) + ": " + what);
  }
  const std::string& file() const { return file_; }
  int line() const { return line_; }

 private:
  void skip() {
    while (at_ < s_.size()) {
      const char c = s_[at_];
      if (c == '\n') {
        ++line_;
        ++at_;
      } else if (is_space(c)) {
        ++at_;
      } else if (c == '%') {
        while (at_ < s_.size() && s_[at_] != '\n') ++at_;
      } else {
        break;
      }
    }
  }

  std::string_view s_;
  std::string file_;
  std::size_t at_ = 0;
  int line_ = 1;
};

/// A name as the dictionary writes it, split into the word and its subscript: "dog.n" is "dog" and "n"; "Mr." and
/// "e.g." have none; "<UNKNOWN-WORD>.n" is "<UNKNOWN-WORD>" and "n".
std::pair<std::string, std::string> split_subscript(const std::string& name) {
  if (name.size() > 2 && name[0] == '<') {
    const std::size_t close = name.find('>');
    if (close != std::string::npos) {
      if (close + 2 < name.size() && name[close + 1] == '.') return {name.substr(0, close + 1), name.substr(close + 2)};
      return {name, ""};
    }
  }
  // The last dot starts the subscript, unless it ends the word or a digit or a byte past ASCII follows it ("1.5",
  // "a.m."): "as.e", "as.#while" (read as "as").
  const std::size_t dot = name.rfind('.');
  if (dot != std::string::npos && dot > 0 && dot + 1 < name.size() && static_cast<unsigned char>(name[dot + 1]) < 0x80 &&
      !is_digit(name[dot + 1])) {
    return {name.substr(0, dot), name.substr(dot + 1)};
  }
  return {name, ""};
}

bool is_macro(const std::string& t) { return t.size() > 2 && t.front() == '<' && t.back() == '>'; }

bool is_number(const std::string& t) {
  if (t.empty()) return false;
  std::size_t i = (t[0] == '-' || t[0] == '+') ? 1 : 0;
  bool digit = false;
  for (; i < t.size(); ++i) {
    if (is_digit(t[i])) {
      digit = true;
    } else if (t[i] != '.') {
      return false;
    }
  }
  return digit;
}

class Compiler {
 public:
  Compiler(GrammarParts& g, const std::map<std::string, std::string>& files, std::string language)
      : g_(g), files_(files), language_(std::move(language)) {}

  void run() {
    read_dialect();
    const std::string dict = language_ + "/4.0.dict";
    const auto it = files_.find(dict);
    if (it == files_.end()) throw std::invalid_argument("no file " + dict);
    read_dictionary(it->second, dict);
    resolve();
    flatten();
    read_affixes();
    read_regexes();
    read_knowledge();
  }

 private:
  // The dialect file: sections "[name]", each with "component: cost" lines and the names of sections it takes in.
  void read_dialect() {
    const auto it = files_.find(language_ + "/4.0.dialect");
    if (it == files_.end()) return;
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> sections;  // name -> (component, value or "")
    std::string section;
    std::size_t at = 0;
    const std::string& s = it->second;
    while (at < s.size()) {
      std::size_t end = s.find('\n', at);
      if (end == std::string::npos) end = s.size();
      std::string line = s.substr(at, end - at);
      at = end + 1;
      const std::size_t pct = line.find('%');
      if (pct != std::string::npos) line.resize(pct);
      const auto trim = [](std::string x) {
        while (!x.empty() && is_space(x.back())) x.pop_back();
        std::size_t i = 0;
        while (i < x.size() && is_space(x[i])) ++i;
        return x.substr(i);
      };
      line = trim(line);
      if (line.empty()) continue;
      if (line.front() == '[' && line.back() == ']') {
        section = trim(line.substr(1, line.size() - 2));
        sections[section];
        continue;
      }
      const std::size_t colon = line.find(':');
      if (colon == std::string::npos) {
        sections[section].push_back({line, ""});
      } else {
        sections[section].push_back({trim(line.substr(0, colon)), trim(line.substr(colon + 1))});
      }
    }
    // The default dialect: its components, and those of the sections it names, in order (a later value wins).
    std::vector<std::string> stack;
    const std::function<void(const std::string&)> take = [&](const std::string& name) {
      if (std::find(stack.begin(), stack.end(), name) != stack.end()) {
        throw std::invalid_argument(language_ + "/4.0.dialect: the section [" + name + "] takes itself in");
      }
      const auto sec = sections.find(name);
      if (sec == sections.end()) throw std::invalid_argument(language_ + "/4.0.dialect: no section [" + name + "]");
      stack.push_back(name);
      for (const auto& [component, value] : sec->second) {
        if (value.empty()) {
          take(component);
        } else {
          char* stop = nullptr;
          const float v = std::strtof(value.c_str(), &stop);
          if (stop == value.c_str()) throw std::invalid_argument(language_ + "/4.0.dialect: the cost of " + component + " is no number");
          dialect_[component] = v;
        }
      }
      stack.pop_back();
    };
    if (sections.count("default") != 0) take("default");
  }

  std::uint32_t add_node(const Node& n) {
    building_.push_back(n);
    building_kids_.emplace_back();
    return static_cast<std::uint32_t>(building_.size() - 1);
  }
  std::uint32_t add_join(std::uint8_t type, std::vector<std::uint32_t> kids, float cost = 0) {
    Node n;
    n.type = type;
    n.cost = cost;
    const std::uint32_t id = add_node(n);
    building_kids_[id] = std::move(kids);
    return id;
  }
  std::uint32_t empty() { return add_join(kAnd, {}); }

  // A connector, as `is_connector` finds one: "@" for one that joins one or more links, "h" or "d" for the head or the
  // dependent, its upper-case part, its subscript, and its direction.
  std::uint32_t connector(const std::string& t, Lexer& lx) {
    Node n;
    n.type = kCon;
    n.multi = t[0] == '@';
    n.dir = t.back();
    std::string name = t.substr(n.multi ? 1 : 0, t.size() - 1 - (n.multi ? 1 : 0));
    Con c;
    c.name = name;
    std::size_t k = 0;
    if (name[0] == 'h' || name[0] == 'd') {
      c.hd = static_cast<std::uint8_t>(name[0]);
      ++k;
    }
    const std::size_t up = k;
    while (k < name.size() && (is_upper(name[k]) || name[k] == '_')) ++k;
    const std::string upper = name.substr(up, k - up);
    for (std::size_t j = k; j < name.size(); ++j) {
      if (!is_lower(name[j]) && !is_digit(name[j]) && name[j] != '*' && name[j] != '#') lx.fail("a connector's subscript: " + t);
    }
    c.lower = name.substr(k);
    const auto u = upper_ids_.find(upper);
    if (u == upper_ids_.end()) {
      c.upper = static_cast<std::uint32_t>(g_.uppers.size());
      upper_ids_[upper] = c.upper;
      g_.uppers.push_back(upper);
    } else {
      c.upper = u->second;
    }
    const auto known = con_ids_.find(name);
    if (known == con_ids_.end()) {
      n.con = static_cast<std::uint32_t>(g_.cons.size());
      con_ids_[name] = n.con;
      g_.cons.push_back(c);
    } else {
      n.con = known->second;
    }
    return add_node(n);
  }

  std::uint32_t reference(const std::string& name) {
    Node n;
    n.type = kRef;
    n.con = static_cast<std::uint32_t>(refs_.size());
    refs_.push_back(name);
    return add_node(n);
  }

  bool is_connector(const std::string& t) const {
    if (t.size() < 2) return false;
    const char last = t.back();
    if (last != '+' && last != '-') return false;
    std::size_t i = t[0] == '@' ? 1 : 0;
    if (i < t.size() && (t[i] == 'h' || t[i] == 'd')) ++i;
    return i < t.size() && (is_upper(t[i]) || t[i] == '_');
  }

  // expression := operand (op operand)*, every op of one level the same ("and" and "or" are not mixed without brackets);
  // "^" (sym) is an and of either order.
  std::uint32_t expression(Lexer& lx, Token& t) {
    std::vector<std::uint32_t> items{operand(lx, t)};
    std::vector<bool> sym{false};
    std::uint8_t op = 0;  // 0 none yet
    while (true) {
      std::uint8_t o = 0;
      bool s = false;
      if ((t.special && t.text == "&") || (!t.quoted && t.text == "and")) {
        o = kAnd;
      } else if ((t.special && t.text == "|") || (!t.quoted && t.text == "or")) {
        o = kOr;
      } else if ((t.special && t.text == "^") || (!t.quoted && t.text == "sym")) {
        o = kAnd;
        s = true;
      } else {
        break;
      }
      if (op != 0 && o != op) lx.fail("\"and\" and \"or\" at one level of a formula");
      op = o;
      if (!lx.next(t)) lx.fail("a formula that ends after an operator");
      items.push_back(operand(lx, t));
      sym.push_back(s);
    }
    if (items.size() == 1) return items[0];
    if (op == kOr) return add_join(kOr, items);
    std::uint32_t acc = items[0];
    std::vector<std::uint32_t> run{acc};
    for (std::size_t i = 1; i < items.size(); ++i) {
      if (!sym[i]) {
        run.push_back(items[i]);
        continue;
      }
      const std::uint32_t left = run.size() == 1 ? run[0] : add_join(kAnd, run);
      run = {add_join(kOr, {add_join(kAnd, {left, items[i]}), add_join(kAnd, {items[i], left})})};
    }
    return run.size() == 1 ? run[0] : add_join(kAnd, run);
  }

  std::uint32_t operand(Lexer& lx, Token& t) {
    if (t.special && (t.text == "(" || t.text == "{" || t.text == "[")) {
      const std::string open = t.text;
      const std::string close = open == "(" ? ")" : open == "{" ? "}" : "]";
      if (!lx.next(t)) lx.fail("a formula that ends after " + open);
      std::uint32_t e;
      if (t.special && t.text == close) {
        e = empty();
      } else {
        e = expression(lx, t);
        if (!(t.special && t.text == close)) lx.fail("expected " + close + ", found " + t.text);
      }
      if (!lx.next(t)) lx.fail("a formula that ends after " + close);
      if (open == "{") return add_join(kOr, {e, empty()});
      if (open == "(") return e;
      float cost = 1.0F;
      if (!t.special && !t.quoted && is_number(t.text)) {
        cost = std::strtof(t.text.c_str(), nullptr);
        if (!lx.next(t)) lx.fail("a formula that ends after a cost");
      } else if (!t.special && !t.quoted && !t.text.empty() && is_alpha(t.text[0]) && t.text != "or" && t.text != "and" &&
                 t.text != "sym" && !is_connector(t.text)) {
        const auto d = dialect_.find(t.text);
        if (d == dialect_.end()) lx.fail("the dialect sets no cost for " + t.text);
        cost = d->second;
        if (!lx.next(t)) lx.fail("a formula that ends after a dialect name");
      }
      return add_join(kAnd, {e}, cost);
    }
    if (t.special) lx.fail("expected a connector or a bracket, found " + t.text);
    std::uint32_t e;
    if (!t.quoted && is_connector(t.text)) {
      e = connector(t.text, lx);
    } else {
      e = reference(t.text);
    }
    if (!lx.next(t)) lx.fail("a formula that ends without ;");
    return e;
  }

  void read_dictionary(const std::string& text, const std::string& file) {
    Lexer lx(text, file);
    Token t;
    while (lx.next(t)) {
      if (!t.special && !t.quoted && t.text == "#define") {
        Token name, value, end;
        if (!lx.next(name) || !lx.next(value) || !lx.next(end) || !(end.special && end.text == ";")) lx.fail("#define name value;");
        defines_[name.text] = value.text;
        if (name.text == "max-disjunct-cost") g_.max_cost = std::strtof(value.text.c_str(), nullptr);
        if (name.text == "empty-connector") g_.empty_connector = value.text;
        continue;
      }
      std::vector<std::string> names;
      while (!(t.special && t.text == ":")) {
        if (t.special) lx.fail("expected a word or ':', found " + t.text);
        if (!t.quoted && !t.text.empty() && t.text[0] == '/') {
          read_word_file(t.text, names, lx);
        } else {
          names.push_back(t.text);
        }
        if (!lx.next(t)) lx.fail("an entry without ':'");
      }
      if (!lx.next(t)) lx.fail("an entry without a formula");
      const std::uint32_t root = expression(lx, t);
      if (!(t.special && t.text == ";")) lx.fail("expected ';', found " + t.text);
      for (const std::string& n : names) add_entry(n, root, lx);
    }
  }

  void read_word_file(const std::string& ref, std::vector<std::string>& names, Lexer& lx) {
    const std::string path = ref.substr(1);
    const auto it = files_.find(path);
    if (it == files_.end()) lx.fail("no word file " + path);
    Lexer words(it->second, path);
    Token w;
    while (words.next(w)) names.push_back(w.text);
  }

  void add_entry(const std::string& name, std::uint32_t root, Lexer& lx) {
    if (name == "UNLIMITED-CONNECTORS") {
      limits_.push_back({root, kUnlimited});
      return;
    }
    if (name.rfind("LENGTH-LIMIT-", 0) == 0) {
      const int n = std::atoi(name.c_str() + 13);
      if (n <= 0 || n > 254) lx.fail("a length limit out of range: " + name);
      limits_.push_back({root, static_cast<std::uint8_t>(n)});
      return;
    }
    const auto [word, sub] = split_subscript(name);
    if (!is_macro(word) && word.find('_') != std::string::npos && word.front() != '_' && word.back() != '_') {
      idiom(name, word, root);
      return;
    }
    entry(name, word, root);
  }

  void entry(const std::string& name, const std::string& word, std::uint32_t root) {
    g_.words[word].push_back(static_cast<std::uint32_t>(g_.entries.size()));
    g_.entries.push_back(Entry{name, root});
  }

  // An idiom "a_b_c": each word links to the next with links of the idiom alone that join neighbours only, and its
  // last word takes the formula.
  void idiom(const std::string& name, const std::string& word, std::uint32_t root) {
    std::vector<std::string> parts;
    std::size_t at = 0;
    while (at <= word.size()) {
      const std::size_t u = word.find('_', at);
      const std::size_t end = u == std::string::npos ? word.size() : u;
      if (end > at) parts.push_back(word.substr(at, end - at));
      if (u == std::string::npos) break;
      at = u + 1;
    }
    if (parts.size() < 2) {
      entry(name, word, root);
      return;
    }
    idiom_refs_[word].push_back({name, root});
    std::string base = "_I";
    for (std::size_t k = idioms_++;; k /= 26) {
      base.push_back(static_cast<char>('A' + k % 26));
      if (k < 26) break;
    }
    std::vector<std::uint32_t> links;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
      std::string upper = base + "X";
      for (std::size_t k = i;; k /= 26) {
        upper.push_back(static_cast<char>('A' + k % 26));
        if (k < 26) break;
      }
      const std::uint32_t id = static_cast<std::uint32_t>(g_.uppers.size());
      g_.uppers.push_back(upper);
      upper_ids_[upper] = id;
      Con c;
      c.name = upper;
      c.upper = id;
      c.limit = 1;
      con_ids_[upper] = static_cast<std::uint32_t>(g_.cons.size());
      links.push_back(static_cast<std::uint32_t>(g_.cons.size()));
      g_.cons.push_back(c);
    }
    const auto con = [&](std::uint32_t c, char dir) {
      Node n;
      n.type = kCon;
      n.dir = dir;
      n.con = c;
      return add_node(n);
    };
    // The last word takes the formula (its link to the word before it nearest), the others only link to their neighbours.
    const std::size_t last = parts.size() - 1;
    for (std::size_t i = 0; i < last; ++i) {
      const std::uint32_t r = i == 0 ? con(links[0], '+') : add_join(kAnd, {con(links[i - 1], '-'), con(links[i], '+')});
      entry(parts[i] + ".I", parts[i], r);
    }
    entry(name, parts[last], add_join(kAnd, {con(links[last - 1], '-'), root}));
  }

  // Each name in a formula becomes the formula it names (the entries of that macro or word, or-ed); a formula may not
  // name itself.
  void resolve() {
    std::vector<std::uint8_t> state(building_.size(), 0);  // 0 unseen, 1 on the way, 2 done
    const std::function<void(std::uint32_t)> visit = [&](std::uint32_t id) {
      if (state[id] == 2) return;
      state[id] = 1;
      Node& n = building_[id];
      if (n.type == kRef) {
        const std::string& name = refs_[n.con];
        const auto [word, sub] = split_subscript(name);
        const auto w = g_.words.find(word);
        std::vector<std::uint32_t> roots;
        if (w != g_.words.end()) {
          for (const std::uint32_t e : w->second) {
            if (sub.empty() || g_.entries[e].name == name) roots.push_back(g_.entries[e].root);
          }
        }
        const auto idiom = idiom_refs_.find(word);
        if (roots.empty() && idiom != idiom_refs_.end()) {
          for (const auto& [full, root] : idiom->second) {
            if (sub.empty() || full == name) roots.push_back(root);
          }
        }
        if (roots.empty()) throw std::invalid_argument("a formula names " + name + ", which the dictionary does not define");
        resolved_[id] = name;
        n.type = kAnd;
        n.con = 0;
        if (roots.size() == 1) {
          building_kids_[id] = roots;
        } else {
          const std::uint32_t any = add_join(kOr, roots);
          resolved_[any] = name;
          building_kids_[id] = {any};
        }
        state.resize(building_.size(), 0);
      }
      // Only the formulas a name stands for are reached twice: a name reached again on the way to it names itself.
      for (const std::uint32_t k : std::vector<std::uint32_t>(building_kids_[id])) {
        if (state[k] == 1) throw std::invalid_argument("a formula names itself: " + name_of(resolved_.count(k) != 0 ? k : id));
        visit(k);
      }
      state[id] = 2;
    };
    for (std::size_t i = 0; i < building_.size(); ++i) visit(static_cast<std::uint32_t>(i));
    // The length limits: every connector that joins one named in a limit's formula takes the limit, in the order the
    // limits are written.
    for (const auto& [root, limit] : limits_) {
      std::vector<std::uint32_t> named;
      const std::function<void(std::uint32_t)> gather = [&](std::uint32_t id) {
        if (building_[id].type == kCon) named.push_back(building_[id].con);
        for (const std::uint32_t k : building_kids_[id]) gather(k);
      };
      gather(root);
      for (const std::uint32_t n : named) {
        const Con a = g_.cons[n];
        for (Con& c : g_.cons) {
          if (c.upper == a.upper && connectors_join(Con{a.name, 0, a.upper, a.lower, 0}, Con{c.name, 0, c.upper, c.lower, 0})) c.limit = limit;
        }
      }
    }
  }

  std::string name_of(std::uint32_t id) const {
    const auto r = resolved_.find(id);
    return r != resolved_.end() ? r->second : "a formula";
  }

  void flatten() {
    g_.nodes = building_;
    g_.kids.clear();
    for (std::size_t i = 0; i < building_.size(); ++i) {
      g_.nodes[i].first = static_cast<std::uint32_t>(g_.kids.size());
      g_.nodes[i].count = static_cast<std::uint32_t>(building_kids_[i].size());
      g_.kids.insert(g_.kids.end(), building_kids_[i].begin(), building_kids_[i].end());
    }
  }

  // The affix file: "strings: CLASS+;" with the classes LPUNC, RPUNC, MPUNC, SUF, PRE (others are kept out).
  void read_affixes() {
    const std::string path = language_ + "/4.0.affix";
    const auto it = files_.find(path);
    if (it == files_.end()) return;
    Lexer lx(it->second, path);
    Token t;
    while (lx.next(t)) {
      std::vector<std::string> names;
      while (!(t.special && t.text == ":")) {
        if (t.special) lx.fail("expected an affix or ':', found " + t.text);
        if (!t.quoted && !t.text.empty() && t.text[0] == '/' && t.text.size() > 1 && t.text[1] != '/' && files_.count(t.text.substr(1)) != 0) {
          read_word_file(t.text, names, lx);
        } else {
          names.push_back(t.text);
        }
        if (!lx.next(t)) lx.fail("an affix entry without ':'");
      }
      Token cls, end;
      if (!lx.next(cls) || !lx.next(end) || !(end.special && end.text == ";")) lx.fail("expected CLASS+;");
      std::string c = cls.text;
      if (!c.empty() && c.back() == '+') c.pop_back();
      std::vector<std::string>* list = c == "LPUNC" ? &g_.lpunc : c == "RPUNC" ? &g_.rpunc : c == "SUF" ? &g_.suffixes : c == "PRE" ? &g_.prefixes : nullptr;
      for (const std::string& n : names) {
        if (n.size() > 2 && n.front() == '/') {
          // "/regex/.\N": the capture group N of the regex is the affix.
          const std::size_t close = n.rfind("/.\\");
          if (close == std::string::npos || close == 0) lx.fail("an affix regex must end /.\\N: " + n);
          if (c != "MPUNC") lx.fail("an affix regex is read for MPUNC only: " + n);
          g_.mpunc.push_back(Splitter{n.substr(1, close - 1), std::atoi(n.c_str() + close + 3)});
        } else if (c == "MPUNC") {
          g_.mpunc.push_back(Splitter{n, -1});
        } else if (c == "QUOTES" || c == "BULLETS") {
          std::vector<std::string>& chars = c == "QUOTES" ? g_.quotes : g_.bullets;
          for (std::size_t i = 0; i < n.size();) {
            std::size_t len = 1;
            const unsigned char b = static_cast<unsigned char>(n[i]);
            if (b >= 0xF0) len = 4; else if (b >= 0xE0) len = 3; else if (b >= 0xC0) len = 2;
            chars.push_back(n.substr(i, len));
            i += len;
          }
        } else if (list != nullptr) {
          list->push_back(n);
        }
      }
    }
  }

  // The regex file: "<CLASS>: /pattern/" or "<CLASS>: !/pattern/", the pattern ending at the first unescaped '/'.
  void read_regexes() {
    const std::string path = language_ + "/4.0.regex";
    const auto it = files_.find(path);
    if (it == files_.end()) return;
    const std::string& s = it->second;
    std::size_t at = 0;
    int line = 1;
    const auto fail = [&](const std::string& what) { throw std::invalid_argument(path + ", line " + std::to_string(line) + ": " + what); };
    while (true) {
      while (at < s.size()) {
        if (s[at] == '\n') {
          ++line;
          ++at;
        } else if (is_space(s[at])) {
          ++at;
        } else if (s[at] == '%') {
          while (at < s.size() && s[at] != '\n') ++at;
        } else {
          break;
        }
      }
      if (at >= s.size()) break;
      if (s[at] != '<') fail("expected <CLASS>:");
      const std::size_t close = s.find('>', at);
      if (close == std::string::npos || close + 1 >= s.size() || s[close + 1] != ':') fail("expected <CLASS>:");
      const std::string name = s.substr(at, close + 1 - at);
      at = close + 2;
      while (at < s.size() && is_space(s[at])) {
        if (s[at] == '\n') ++line;
        ++at;
      }
      bool negated = false;
      if (at < s.size() && s[at] == '!') {
        negated = true;
        ++at;
      }
      if (at >= s.size() || s[at] != '/') fail("expected /pattern/ after " + name);
      std::size_t end = at + 1;
      while (end < s.size() && s[end] != '/' && s[end] != '\n') end += s[end] == '\\' ? 2 : 1;
      if (end >= s.size() || s[end] != '/') fail("a pattern that does not end: " + name);
      const std::string pattern = s.substr(at + 1, end - at - 1);
      at = end + 1;
      if (g_.classes.empty() || g_.classes.back().name != name) g_.classes.push_back(WordClass{name, {}});
      g_.classes.back().patterns.push_back(Pattern{negated, pattern});
    }
  }

  // The knowledge file: sections "NAME:" of tokens; ';' starts a comment. The sets of links (the links that start a
  // domain, of each kind; those a domain holds; those ignored; those not followed back; the domain type of each
  // starter, in pairs) and the rules, each fields separated by commas and a quoted message ("pattern, patterns,
  // \"message\","; "@NAME" stands for the links of a set): CONTAINS_ONE_RULES, CONTAINS_NONE_RULES, FORM_A_CYCLE_RULES
  // and BOUNDED_RULES (the domain types whose links may not reach left of the domain's root).
  void read_knowledge() {
    const std::string path = language_ + "/4.0.knowledge";
    const auto it = files_.find(path);
    if (it == files_.end()) return;
    const std::string& s = it->second;
    std::map<std::string, std::vector<std::string>> sections;
    std::string section;
    std::size_t at = 0;
    while (at < s.size()) {
      const char c = s[at];
      if (c == ';') {
        while (at < s.size() && s[at] != '\n') ++at;
      } else if (is_space(c)) {
        ++at;
      } else if (c == ',') {
        sections[section].push_back(",");
        ++at;
      } else if (c == '"') {
        const std::size_t end = s.find('"', at + 1);
        if (end == std::string::npos) throw std::invalid_argument(path + ": a quoted message that does not end");
        sections[section].push_back(s.substr(at, end + 1 - at));
        at = end + 1;
      } else {
        const std::size_t from = at;
        while (at < s.size() && !is_space(s[at]) && s[at] != ',' && s[at] != ';') ++at;
        std::string t = s.substr(from, at - from);
        if (t.size() > 1 && t.back() == ':' && is_upper(t[0])) {
          section = t.substr(0, t.size() - 1);
          sections[section];
        } else {
          sections[section].push_back(t);
        }
      }
    }
    const auto expand = [&](const std::string& t, std::vector<std::string>& out) {
      if (t.size() > 1 && t[0] == '@') {
        const auto set = sections.find(t.substr(1));
        if (set == sections.end()) throw std::invalid_argument(path + ": no set " + t.substr(1));
        for (const std::string& x : set->second) {
          if (x != "," && x[0] != '"') out.push_back(x);
        }
      } else {
        out.push_back(t);
      }
    };
    const auto set_of = [&](const char* name) {
      std::vector<std::string> out;
      const auto sec = sections.find(name);
      if (sec == sections.end()) return out;
      for (const std::string& t : sec->second) {
        if (t != "," && t[0] != '"') expand(t, out);
      }
      return out;
    };
    g_.starters = set_of("DOMAIN_STARTER_LINKS");
    g_.urfl_starters = set_of("URFL_DOMAIN_STARTER_LINKS");
    g_.urfl_only_starters = set_of("URFL_ONLY_DOMAIN_STARTER_LINKS");
    g_.left_starters = set_of("LEFT_DOMAIN_STARTER_LINKS");
    g_.contained = set_of("DOMAIN_CONTAINS_LINKS");
    g_.ignored = set_of("IGNORE_THESE_LINKS");
    g_.restricted = set_of("RESTRICTED_LINKS");
    const std::vector<std::string> table = set_of("STARTING_LINK_TYPE_TABLE");
    if (table.size() % 2 != 0) throw std::invalid_argument(path + ": STARTING_LINK_TYPE_TABLE is pairs of a link and a domain type");
    for (std::size_t i = 0; i < table.size(); i += 2) g_.domain_types.push_back({table[i], table[i + 1][0]});
    // Each rule: fields separated by commas, then a quoted message and a comma, the last comma left out at the end.
    const auto rules_of = [&](const char* name, std::size_t fields) {
      std::vector<std::vector<std::vector<std::string>>> out;
      const auto sec = sections.find(name);
      if (sec == sections.end()) return out;
      const std::vector<std::string>& ts = sec->second;
      for (std::size_t i = 0; i < ts.size();) {
        std::vector<std::vector<std::string>> rule(fields);
        for (std::size_t f = 0; f < fields; ++f) {
          while (i < ts.size() && ts[i] != ",") expand(ts[i++], rule[f]);
          if (i++ >= ts.size() || rule[f].empty()) throw std::invalid_argument(path + ": a rule of " + name + " that ends early");
        }
        if (i >= ts.size() || ts[i][0] != '"') throw std::invalid_argument(path + ": a rule of " + name + " without its message");
        ++i;
        if (i < ts.size() && ts[i] == ",") ++i;
        out.push_back(std::move(rule));
      }
      return out;
    };
    for (const auto& r : rules_of("CONTAINS_ONE_RULES", 2)) {
      if (r[0].size() != 1) throw std::invalid_argument(path + ": a rule of CONTAINS_ONE_RULES names one link first");
      g_.rules.push_back(Rule{r[0][0], r[1]});
    }
    for (const auto& r : rules_of("CONTAINS_NONE_RULES", 2)) {
      if (r[0].size() != 1) throw std::invalid_argument(path + ": a rule of CONTAINS_NONE_RULES names one link first");
      g_.bars.push_back(Rule{r[0][0], r[1]});
    }
    for (const auto& r : rules_of("FORM_A_CYCLE_RULES", 1)) g_.cycles.push_back(r[0]);
    for (const auto& r : rules_of("BOUNDED_RULES", 1)) {
      for (const std::string& t : r[0]) g_.bounded.push_back(t[0]);
    }
  }

  GrammarParts& g_;
  const std::map<std::string, std::string>& files_;
  std::string language_;
  std::map<std::string, float> dialect_;
  std::map<std::string, std::string> defines_;
  std::vector<Node> building_;
  std::vector<std::vector<std::uint32_t>> building_kids_;
  std::vector<std::string> refs_;
  std::unordered_map<std::uint32_t, std::string> resolved_;  // a name in a formula, by the node it became
  std::unordered_map<std::string, std::uint32_t> upper_ids_, con_ids_;
  std::vector<std::pair<std::uint32_t, std::uint8_t>> limits_;
  std::unordered_map<std::string, std::vector<std::pair<std::string, std::uint32_t>>> idiom_refs_;  // an idiom's formulas
  std::size_t idioms_ = 0;
};

}  // namespace



void GrammarParts::prepare() {
  const std::size_t n = cons.size();
  stride = (n + 63) / 64;
  matches.assign(n * stride, 0);
  std::vector<std::vector<std::uint32_t>> by_upper(uppers.size());
  for (std::uint32_t i = 0; i < n; ++i) by_upper[cons[i].upper].push_back(i);
  for (const std::vector<std::uint32_t>& group : by_upper) {
    for (const std::uint32_t a : group) {
      for (const std::uint32_t b : group) {
        if (connectors_join(cons[a], cons[b])) matches[a * stride + b / 64] |= std::uint64_t{1} << (b % 64);
      }
    }
  }
  // The entries with the markers of names (common_entity, entity), and those that can link left by the empty connector.
  common_entity.assign(entries.size(), false);
  entity.assign(entries.size(), false);
  empty_left.assign(entries.size(), false);
  std::uint32_t given = n, named = n;
  empty_con = n;
  for (std::uint32_t c = 0; c < n; ++c) {
    if (cons[c].name == "XXXGIVEN") given = c;
    if (cons[c].name == "XXXENTITY") named = c;
    if (!empty_connector.empty() && cons[c].name == empty_connector) empty_con = c;
  }
  if (given < n || named < n || empty_con < n) {
    for (std::size_t e = 0; e < entries.size(); ++e) {
      std::vector<std::uint32_t> todo{entries[e].root};
      while (!todo.empty()) {
        const Node& nd = nodes[todo.back()];
        todo.pop_back();
        if (nd.type == kCon) {
          if (nd.con == given) common_entity[e] = true;
          if (nd.con == named) entity[e] = true;
          if (nd.con == empty_con && nd.dir == '-') empty_left[e] = true;
        } else {
          for (std::uint32_t k = 0; k < nd.count; ++k) todo.push_back(kids[nd.first + k]);
        }
      }
    }
  }
  class_scans.clear();
  if (!classes.empty()) scan_classes(0, classes.size());
  mpunc_patterns.clear();
  mpunc_numbers.clear();
  mpunc_scan = ByteScan();
  for (const Splitter& s : mpunc) {
    if (s.group < 0) {
      mpunc_patterns.emplace_back();
      continue;
    }
    mpunc_numbers.push_back(mpunc_patterns.size());
    try {
      mpunc_scan.add(s.text);
      mpunc_patterns.emplace_back(s.text, std::regex::ECMAScript | std::regex::optimize);
    } catch (const std::exception&) {
      throw std::runtime_error("the regex of an MPUNC affix is not one this reader reads: /" + s.text + "/");
    }
  }
  mpunc_scan.build();
  const auto longest_first = [](std::vector<std::string>& v) {
    std::stable_sort(v.begin(), v.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
  };
  longest_first(lpunc);
  longest_first(rpunc);
  longest_first(suffixes);
  longest_first(prefixes);
  const auto entries_of = [this](const std::string& w) {
    const auto* e = find(w);
    return e == nullptr ? std::vector<std::uint32_t>{} : *e;
  };
  left_wall = entries_of("LEFT-WALL");
  right_wall = entries_of("RIGHT-WALL");
  unknown = entries_of("<UNKNOWN-WORD>");
}

// The classes from number `first` up to number `last` as one table of states, or, where it would be a large one, as two of
// half of them each.
void GrammarParts::scan_classes(std::size_t first, std::size_t last) {
  constexpr std::size_t kStates = 256, kStatesOfOne = 1U << 14;
  ClassScan c;
  std::vector<std::pair<std::size_t, bool>> of;  // per pattern its class, and whether it is a negated one
  for (std::size_t i = first; i < last; ++i) {
    for (const Pattern& p : classes[i].patterns) {
      try {
        c.scan.add(p.text);
      } catch (const std::invalid_argument&) {
        throw std::runtime_error("the regex of " + classes[i].name + " is not one this reader reads: /" + p.text + "/");
      }
      of.emplace_back(i, p.negated);
    }
  }
  try {
    c.scan.build(last - first == 1 ? kStatesOfOne : kStates);
  } catch (const std::length_error&) {
    if (last - first == 1) throw std::runtime_error("the regexes of " + classes[first].name + " are too many states for this reader");
    scan_classes(first, first + (last - first) / 2);
    scan_classes(first + (last - first) / 2, last);
    return;
  }
  for (const std::vector<std::uint32_t>& found : c.scan.found()) {
    std::int32_t is = -1;
    for (std::size_t k = 0; k < found.size() && is < 0; ++k) {
      const std::size_t i = of[found[k]].first;
      const bool barred = std::any_of(found.begin(), found.end(), [&](std::uint32_t q) { return of[q] == std::make_pair(i, true); });
      if (!barred && find(classes[i].name) != nullptr) is = static_cast<std::int32_t>(i);
    }
    c.of.push_back(is);
  }
  class_scans.push_back(std::move(c));
}

namespace {
bool any_of_patterns(const std::vector<std::string>& patterns, const std::string& label) {
  for (const std::string& p : patterns) {
    if (of_pattern(p, label)) return true;
  }
  return false;
}
}  // namespace

// The checks of a whole linkage (the link grammar's post-processing). The links that start a domain each gather the
// links reachable from one of their ends, not going back past the other: a domain from its right word without passing
// its left one (DOMAIN_STARTER_LINKS); with the left one (URFL_DOMAIN_STARTER_LINKS, the link itself in it); from its
// left word to the right, short of its right word (URFL_ONLY_DOMAIN_STARTER_LINKS); from its left word, without passing
// its right one (LEFT_DOMAIN_STARTER_LINKS). A link of RESTRICTED_LINKS back to the left of the root is not followed.
// Each link belongs to the smallest domain that holds it. Then: a link of a rule needs one of the rule's links in the
// linkage, and in its domain (CONTAINS_ONE_RULES); a link bars the rule's links from its domain (CONTAINS_NONE_RULES);
// a link that must form a cycle has its ends linked without it (FORM_A_CYCLE_RULES); and no link of a domain of a
// bounded type reaches left of the domain's root (BOUNDED_RULES).
LabelFacts GrammarParts::facts_of(const std::string& label) const {
  LabelFacts f;
  for (const Rule& r : rules) {
    f.trigger.push_back(of_pattern(r.trigger, label));
    f.required.push_back(any_of_patterns(r.required, label));
  }
  for (const Rule& r : bars) {
    f.bar_trigger.push_back(of_pattern(r.trigger, label));
    f.bar_required.push_back(any_of_patterns(r.required, label));
  }
  for (const std::vector<std::string>& c : cycles) f.cycle.push_back(any_of_patterns(c, label));
  f.ignored = any_of_patterns(ignored, label);
  f.starter = any_of_patterns(starters, label);
  f.contained = any_of_patterns(contained, label);
  f.urfl = any_of_patterns(urfl_starters, label);
  f.urfl_only = any_of_patterns(urfl_only_starters, label);
  f.left = any_of_patterns(left_starters, label);
  f.restricted = any_of_patterns(restricted, label);
  for (const auto& [pattern, type] : domain_types) {
    if (of_pattern(pattern, label)) {
      f.type = type;
      break;
    }
  }
  return f;
}

bool GrammarParts::acceptable(const std::vector<std::pair<int, int>>& ends, const std::vector<const LabelFacts*>& labels, int words) const {
  const std::size_t n = ends.size();
  for (std::size_t r = 0; r < rules.size(); ++r) {
    bool has = false, met = false;
    for (std::size_t i = 0; i < n && !has; ++i) has = labels[i]->trigger[r];
    if (!has) continue;
    for (std::size_t i = 0; i < n && !met; ++i) met = labels[i]->required[r];
    if (!met) return false;
  }
  struct Adj {
    int word;
    std::size_t link;
  };
  std::vector<std::vector<Adj>> adj(static_cast<std::size_t>(words));
  std::vector<bool> skip(n, false);
  for (std::size_t i = 0; i < n; ++i) {
    if (labels[i]->ignored) {
      skip[i] = true;
      continue;
    }
    adj[static_cast<std::size_t>(ends[i].first)].push_back(Adj{ends[i].second, i});
    adj[static_cast<std::size_t>(ends[i].second)].push_back(Adj{ends[i].first, i});
  }
  struct Domain {
    std::size_t start = 0;
    char type = 0;
    std::vector<std::size_t> links;
  };
  std::vector<Domain> domains;
  std::vector<bool> seen(static_cast<std::size_t>(words), false);
  const auto barred_back = [&](const Adj& a, int root, int w) { return a.word < root && a.word < w && labels[a.link]->restricted; };
  // kind 0: from the right word, never through the root; 1: with the root, not leaving it leftwards; 2: from the root,
  // short of the right word; the links to the left of each word reached are gathered (from the root too for kind 0).
  const std::function<void(int, int, int, std::size_t, int)> walk = [&](int w, int root, int right, std::size_t start, int kind) {
    seen[static_cast<std::size_t>(w)] = true;
    for (const Adj& a : adj[static_cast<std::size_t>(w)]) {
      if (a.word < w && a.link != start && (kind == 0 || w != root)) domains.back().links.push_back(a.link);
    }
    for (const Adj& a : adj[static_cast<std::size_t>(w)]) {
      if (seen[static_cast<std::size_t>(a.word)] || barred_back(a, root, w)) continue;
      if (kind == 0 && a.word == root) continue;
      if (kind == 1 && w == root && a.word < w) continue;
      if (kind == 2 && w == root && (a.word >= right || a.word < root)) continue;
      walk(a.word, root, right, start, kind);
    }
  };
  for (std::size_t i = 0; i < n; ++i) {
    if (skip[i]) continue;
    const int l = ends[i].first, r = ends[i].second;
    const auto begin = [&]() {
      domains.push_back(Domain{i, labels[i]->type, {}});
      std::fill(seen.begin(), seen.end(), false);
    };
    if (labels[i]->starter) {
      begin();
      if (labels[i]->contained) domains.back().links.push_back(i);
      walk(r, l, 0, i, 0);
    } else if (labels[i]->urfl) {
      begin();
      domains.back().links.push_back(i);
      walk(r, l, 0, i, 1);
    } else if (labels[i]->urfl_only) {
      begin();
      walk(l, l, r, i, 2);
    } else if (labels[i]->left) {
      begin();
      seen[static_cast<std::size_t>(l)] = true;
      for (const Adj& a : adj[static_cast<std::size_t>(l)]) {
        if (a.word < l && a.link != i) domains.back().links.push_back(a.link);
      }
      for (const Adj& a : adj[static_cast<std::size_t>(l)]) {
        if (!seen[static_cast<std::size_t>(a.word)] && a.word != r) walk(a.word, r, 0, i, 0);
      }
    }
  }
  std::stable_sort(domains.begin(), domains.end(), [](const Domain& a, const Domain& b) { return a.links.size() < b.links.size(); });
  // Each link's group: the smallest domain that holds it.
  std::vector<std::vector<std::size_t>> group(domains.size());
  for (std::size_t i = 0; i < n; ++i) {
    for (std::size_t d = 0; d < domains.size(); ++d) {
      if (std::find(domains[d].links.begin(), domains[d].links.end(), i) != domains[d].links.end()) {
        group[d].push_back(i);
        break;
      }
    }
  }
  const auto group_has = [&](const std::vector<std::size_t>& g, const std::vector<bool> LabelFacts::*which, std::size_t r) {
    for (const std::size_t i : g) {
      if ((labels[i]->*which)[r]) return true;
    }
    return false;
  };
  for (std::size_t r = 0; r < rules.size(); ++r) {
    for (const auto& g : group) {
      if (group_has(g, &LabelFacts::trigger, r) && !group_has(g, &LabelFacts::required, r)) return false;
    }
  }
  for (std::size_t r = 0; r < bars.size(); ++r) {
    for (const auto& g : group) {
      if (group_has(g, &LabelFacts::bar_trigger, r) && group_has(g, &LabelFacts::bar_required, r)) return false;
    }
  }
  for (std::size_t c = 0; c < cycles.size(); ++c) {
    for (std::size_t i = 0; i < n; ++i) {
      if (!labels[i]->cycle[c]) continue;
      const int a = ends[i].first, b = ends[i].second;
      std::fill(seen.begin(), seen.end(), false);
      std::vector<int> stack{a};
      seen[static_cast<std::size_t>(a)] = true;
      while (!stack.empty()) {
        const int w = stack.back();
        stack.pop_back();
        for (const Adj& x : adj[static_cast<std::size_t>(w)]) {
          if ((w == a && x.word == b) || (w == b && x.word == a) || seen[static_cast<std::size_t>(x.word)]) continue;
          seen[static_cast<std::size_t>(x.word)] = true;
          stack.push_back(x.word);
        }
      }
      if (!seen[static_cast<std::size_t>(b)]) return false;
    }
  }
  for (const char type : bounded) {
    for (const Domain& d : domains) {
      if (d.type != type) continue;
      const int root = ends[d.start].first;
      for (const std::size_t i : d.links) {
        if (ends[i].first < root) return false;
      }
    }
  }
  return true;
}


Grammar::Grammar() : p_(std::make_unique<GrammarParts>()) {}
Grammar::~Grammar() = default;
Grammar::Grammar(Grammar&&) noexcept = default;
Grammar& Grammar::operator=(Grammar&&) noexcept = default;

Grammar Grammar::compile(const std::map<std::string, std::string>& files, const std::string& language) {
  Grammar g;
  Compiler(*g.p_, files, language).run();
  try {
    g.p_->prepare();
  } catch (const std::runtime_error& e) {
    throw std::invalid_argument(e.what());
  }
  return g;
}

namespace {
constexpr char kMagic[] = "conforma link grammar 1\n";
}

std::string Grammar::save() const {
  const GrammarParts& g = *p_;
  Writer w;
  w.out.append(kMagic);
  w.f32(g.max_cost);
  w.text(g.empty_connector);
  w.var(static_cast<std::uint64_t>(g.short_length));
  w.var(g.uppers.size());
  for (const std::string& u : g.uppers) w.text(u);
  w.var(g.cons.size());
  for (const Con& c : g.cons) {
    w.text(c.name);
    w.u8(c.hd);
    w.var(c.upper);
    w.text(c.lower);
    w.u8(c.limit);
  }
  w.var(g.nodes.size());
  for (const Node& n : g.nodes) {
    w.u8(n.type);
    if (n.type == kCon) {
      w.u8(n.dir == '+' ? 1 : 0);
      w.u8(n.multi ? 1 : 0);
      w.var(n.con);
    } else {
      w.var(n.first);
      w.var(n.count);
    }
    w.f32(n.cost);
  }
  w.var(g.kids.size());
  for (const std::uint32_t k : g.kids) w.var(k);
  w.var(g.entries.size());
  for (const Entry& e : g.entries) {
    w.text(e.name);
    w.var(e.root);
  }
  std::vector<const std::pair<const std::string, std::vector<std::uint32_t>>*> words;
  for (const auto& kv : g.words) words.push_back(&kv);
  std::sort(words.begin(), words.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
  w.var(words.size());
  for (const auto* kv : words) {
    w.text(kv->first);
    w.var(kv->second.size());
    for (const std::uint32_t e : kv->second) w.var(e);
  }
  w.var(g.classes.size());
  for (const WordClass& c : g.classes) {
    w.text(c.name);
    w.var(c.patterns.size());
    for (const Pattern& p : c.patterns) {
      w.u8(p.negated ? 1 : 0);
      w.text(p.text);
    }
  }
  for (const std::vector<std::string>* list : {&g.lpunc, &g.rpunc, &g.suffixes, &g.prefixes}) {
    w.var(list->size());
    for (const std::string& s : *list) w.text(s);
  }
  for (const std::vector<std::string>* list : {&g.quotes, &g.bullets}) {
    w.var(list->size());
    for (const std::string& x : *list) w.text(x);
  }
  w.var(g.mpunc.size());
  for (const Splitter& s : g.mpunc) {
    w.text(s.text);
    w.var(static_cast<std::uint64_t>(s.group + 1));
  }
  for (const std::vector<Rule>* list : {&g.rules, &g.bars}) {
    w.var(list->size());
    for (const Rule& r : *list) {
      w.text(r.trigger);
      w.var(r.required.size());
      for (const std::string& q : r.required) w.text(q);
    }
  }
  w.var(g.cycles.size());
  for (const auto& c : g.cycles) {
    w.var(c.size());
    for (const std::string& x : c) w.text(x);
  }
  for (const std::vector<std::string>* list : {&g.starters, &g.urfl_starters, &g.urfl_only_starters, &g.left_starters, &g.contained, &g.ignored, &g.restricted}) {
    w.var(list->size());
    for (const std::string& x : *list) w.text(x);
  }
  w.var(g.domain_types.size());
  for (const auto& [pattern, type] : g.domain_types) {
    w.text(pattern);
    w.u8(static_cast<std::uint8_t>(type));
  }
  w.text(g.bounded);
  return w.out;
}

Grammar Grammar::load(std::string_view bytes) {
  Grammar out;
  GrammarParts& g = *out.p_;
  Reader r{bytes};
  const std::size_t magic = std::strlen(kMagic);
  if (bytes.size() < magic || bytes.substr(0, magic) != std::string_view(kMagic, magic)) r.bad("it does not begin as one");
  r.at = magic;
  g.max_cost = r.f32();
  g.empty_connector = r.text();
  g.short_length = static_cast<int>(r.count(254));
  g.uppers.resize(r.count(bytes.size()));
  for (std::string& u : g.uppers) u = r.text();
  g.cons.resize(r.count(bytes.size()));
  for (Con& c : g.cons) {
    c.name = r.text();
    c.hd = r.u8();
    c.upper = r.below(g.uppers.size());
    c.lower = r.text();
    c.limit = r.u8();
  }
  g.nodes.resize(r.count(bytes.size()));
  for (Node& n : g.nodes) {
    n.type = r.u8();
    if (n.type == kCon) {
      n.dir = r.u8() != 0 ? '+' : '-';
      n.multi = r.u8() != 0;
      n.con = r.below(g.cons.size());
    } else if (n.type == kAnd || n.type == kOr) {
      n.first = static_cast<std::uint32_t>(r.var());
      n.count = static_cast<std::uint32_t>(r.var());
    } else {
      r.bad("a formula of no kind");
    }
    n.cost = r.f32();
  }
  g.kids.resize(r.count(bytes.size()));
  for (std::uint32_t& k : g.kids) k = r.below(g.nodes.size());
  for (const Node& n : g.nodes) {
    if (n.type != kCon && (n.first > g.kids.size() || n.count > g.kids.size() - n.first)) r.bad("a formula's operands out of range");
  }
  g.entries.resize(r.count(bytes.size()));
  for (Entry& e : g.entries) {
    e.name = r.text();
    e.root = r.below(g.nodes.size());
  }
  const std::size_t words = r.count(bytes.size());
  g.words.reserve(words);
  for (std::size_t i = 0; i < words; ++i) {
    std::string w = r.text();
    std::vector<std::uint32_t> es(r.count(bytes.size()));
    for (std::uint32_t& e : es) e = r.below(g.entries.size());
    g.words.emplace(std::move(w), std::move(es));
  }
  g.classes.resize(r.count(bytes.size()));
  for (WordClass& c : g.classes) {
    c.name = r.text();
    c.patterns.resize(r.count(bytes.size()));
    for (Pattern& p : c.patterns) {
      p.negated = r.u8() != 0;
      p.text = r.text();
    }
  }
  for (std::vector<std::string>* list : {&g.lpunc, &g.rpunc, &g.suffixes, &g.prefixes}) {
    list->resize(r.count(bytes.size()));
    for (std::string& s : *list) s = r.text();
  }
  for (std::vector<std::string>* list : {&g.quotes, &g.bullets}) {
    list->resize(r.count(bytes.size()));
    for (std::string& x : *list) x = r.text();
  }
  g.mpunc.resize(r.count(bytes.size()));
  for (Splitter& s : g.mpunc) {
    s.text = r.text();
    s.group = static_cast<int>(r.count(1000)) - 1;
  }
  for (std::vector<Rule>* list : {&g.rules, &g.bars}) {
    list->resize(r.count(bytes.size()));
    for (Rule& rule : *list) {
      rule.trigger = r.text();
      rule.required.resize(r.count(bytes.size()));
      for (std::string& q : rule.required) q = r.text();
    }
  }
  g.cycles.resize(r.count(bytes.size()));
  for (auto& c : g.cycles) {
    c.resize(r.count(bytes.size()));
    for (std::string& x : c) x = r.text();
  }
  for (std::vector<std::string>* list : {&g.starters, &g.urfl_starters, &g.urfl_only_starters, &g.left_starters, &g.contained, &g.ignored, &g.restricted}) {
    list->resize(r.count(bytes.size()));
    for (std::string& x : *list) x = r.text();
  }
  g.domain_types.resize(r.count(bytes.size()));
  for (auto& [pattern, type] : g.domain_types) {
    pattern = r.text();
    type = static_cast<char>(r.u8());
  }
  g.bounded = r.text();
  if (r.at != bytes.size()) r.bad("bytes after the grammar");
  // A formula may not hold itself: its operands come before or after it, but walking down never meets it again.
  std::vector<std::uint8_t> state(g.nodes.size(), 0);
  std::vector<std::pair<std::uint32_t, std::uint32_t>> stack;
  for (std::uint32_t i = 0; i < g.nodes.size(); ++i) {
    if (state[i] != 0) continue;
    stack.push_back({i, 0});
    state[i] = 1;
    while (!stack.empty()) {
      auto& [id, k] = stack.back();
      const Node& n = g.nodes[id];
      if (n.type == kCon || k == n.count) {
        state[id] = 2;
        stack.pop_back();
        continue;
      }
      const std::uint32_t kid = g.kids[n.first + k++];
      if (state[kid] == 1) r.bad("a formula that holds itself");
      if (state[kid] == 0) {
        state[kid] = 1;
        stack.push_back({kid, 0});
      }
    }
  }
  g.prepare();
  return out;
}

std::size_t Grammar::word_count() const { return p_->words.size(); }
std::size_t Grammar::entry_count() const { return p_->entries.size(); }
std::vector<std::string> Grammar::link_names() const { return p_->uppers; }

std::vector<std::string> Grammar::entries_of(const std::string& word) const {
  std::vector<std::string> out;
  if (const auto* e = p_->find(word)) {
    for (const std::uint32_t x : *e) {
      if (std::find(out.begin(), out.end(), p_->entries[x].name) == out.end()) out.push_back(p_->entries[x].name);
    }
  }
  return out;
}

// --- reading --------------------------------------------------------------------------------------------------------

namespace {

/// A token where it stands in its text.
struct Tok {
  std::string_view text;
  std::size_t start = 0;
  std::size_t end = 0;
};

bool starts_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }
bool ends_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(s.size() - p.size()) == p; }

/// A token after which a sentence may end: one made of full stops, question and exclamation marks and ellipses.
bool ends_sentence(std::string_view t) {
  if (t.empty()) return false;
  std::size_t i = 0;
  while (i < t.size()) {
    if (t[i] == '.' || t[i] == '?' || t[i] == '!') {
      ++i;
    } else if (t.compare(i, 3, "\xE2\x80\xA6") == 0 || t.compare(i, 3, "\xE3\x80\x82") == 0) {  // … 。
      i += 3;
    } else {
      return false;
    }
  }
  return true;
}

/// A token that closes what a sentence's end may be inside of: quotes and brackets.
bool closes(std::string_view t) {
  static const char* const kClosers[] = {")", "]", "}", "\"", "'", "\xE2\x80\x9D", "\xE2\x80\x99", "\xC2\xBB", "''"};
  for (const char* c : kClosers) {
    if (t == c) return true;
  }
  return false;
}

/// A token a sentence may begin with: a capital letter or a digit first, an opening quote or bracket, or a letter
/// outside ASCII.
bool may_begin(std::string_view t) {
  if (t.empty()) return false;
  const unsigned char c = static_cast<unsigned char>(t[0]);
  return is_upper(t[0]) || is_digit(t[0]) || c >= 0x80 || t[0] == '"' || t[0] == '(' || t[0] == '[' || t[0] == '\'';
}

}  // namespace

namespace {

/// The sentences of a text as the grammar's tokens: a line ends a sentence, and so does a token that ends one (with the
/// closing marks after it) when what follows may begin one.
std::vector<std::vector<Tok>> sentences_of(const GrammarParts& g, std::string_view text) {
  std::vector<std::vector<Tok>> found;
  // Is a token a word the grammar reads as it is (no punctuation to split off)?
  const auto known = [&](std::string_view t) {
    if (g.find(t) != nullptr) return true;
    if (!t.empty() && is_upper(t[0]) && g.find(lower_ascii(t)) != nullptr) return true;
    return g.word_class(t) >= 0;
  };

  // The tokens of one run of characters without spaces.
  const auto split = [&](std::string_view chunk, std::size_t base, std::vector<Tok>& toks) {
    // Punctuation in the middle of the run splits it.
    std::vector<Tok> pieces;
    std::size_t from = 0;
    if (!known(chunk)) {
      std::size_t i = 1;
      while (i + 1 < chunk.size()) {
        std::size_t cut = 0, len = 0;
        for (std::size_t m = 0; m < g.mpunc.size() && len == 0; ++m) {
          if (g.mpunc[m].group >= 0) continue;
          const std::string& p = g.mpunc[m].text;
          if (i + p.size() < chunk.size() && chunk.compare(i, p.size(), p) == 0) {
            cut = i;
            len = p.size();
          }
        }
        if (len == 0) {
          ++i;
          continue;
        }
        if (cut > from) pieces.push_back(Tok{chunk.substr(from, cut - from), base + from, base + cut});
        pieces.push_back(Tok{chunk.substr(cut, len), base + cut, base + cut + len});
        from = cut + len;
        i = from + 1;
      }
    }
    if (from < chunk.size()) pieces.push_back(Tok{chunk.substr(from), base + from, base + chunk.size()});
    // Regex splitters: the capture group, inside the piece, is a token of its own.
    const std::vector<std::vector<std::uint32_t>>& found = g.mpunc_scan.found();
    for (std::size_t q = 0; q < g.mpunc_numbers.size(); ++q) {
      const std::size_t m = g.mpunc_numbers[q];
      const auto has = [&](std::string_view t) {
        const std::vector<std::uint32_t>& in = found[g.mpunc_scan.scan(t)];
        return std::find(in.begin(), in.end(), static_cast<std::uint32_t>(q)) != in.end();
      };
      std::vector<Tok> next;
      for (const Tok& p : pieces) {
        Tok rest = p;
        while (has(rest.text) && !known(rest.text)) {
          std::cmatch mt;
          if (!std::regex_search(rest.text.data(), rest.text.data() + rest.text.size(), mt, g.mpunc_patterns[m])) break;
          const std::size_t gi = static_cast<std::size_t>(g.mpunc[m].group);
          if (gi >= mt.size() || !mt[gi].matched) break;
          const std::size_t s = static_cast<std::size_t>(mt.position(static_cast<long>(gi)));
          const std::size_t l = static_cast<std::size_t>(mt.length(static_cast<long>(gi)));
          if (s == 0 || s + l >= rest.text.size() || l == 0) break;
          next.push_back(Tok{rest.text.substr(0, s), rest.start, rest.start + s});
          next.push_back(Tok{rest.text.substr(s, l), rest.start + s, rest.start + s + l});
          rest = Tok{rest.text.substr(s + l), rest.start + s + l, rest.end};
        }
        next.push_back(rest);
      }
      pieces = std::move(next);
    }
    // Punctuation and affixes at the ends come off, until the rest is a word the grammar reads.
    for (const Tok& p : pieces) {
      std::vector<Tok> front, back;
      Tok w = p;
      for (int guard = 0; guard < 64 && !known(w.text); ++guard) {
        bool cut = false;
        for (const std::string& a : g.lpunc) {
          if (w.text.size() > a.size() && starts_with(w.text, a)) {
            front.push_back(Tok{w.text.substr(0, a.size()), w.start, w.start + a.size()});
            w = Tok{w.text.substr(a.size()), w.start + a.size(), w.end};
            cut = true;
            break;
          }
        }
        if (cut) continue;
        for (const std::vector<std::string>* list : {&g.rpunc, &g.suffixes}) {
          for (const std::string& a : *list) {
            if (w.text.size() > a.size() && ends_with(w.text, a)) {
              back.insert(back.begin(), Tok{w.text.substr(w.text.size() - a.size()), w.end - a.size(), w.end});
              w = Tok{w.text.substr(0, w.text.size() - a.size()), w.start, w.end - a.size()};
              cut = true;
              break;
            }
          }
          if (cut) break;
        }
        if (cut) continue;
        for (const std::string& a : g.prefixes) {
          if (w.text.size() > a.size() && starts_with(w.text, a)) {
            front.push_back(Tok{w.text.substr(0, a.size()), w.start, w.start + a.size()});
            w = Tok{w.text.substr(a.size()), w.start + a.size(), w.end};
            cut = true;
            break;
          }
        }
        if (!cut) break;
      }
      toks.insert(toks.end(), front.begin(), front.end());
      toks.push_back(w);
      toks.insert(toks.end(), back.begin(), back.end());
    }
  };

  std::size_t at = 0;
  while (at < text.size()) {
    std::size_t end = text.find('\n', at);
    if (end == std::string_view::npos) end = text.size();
    // The tokens of the line.
    std::vector<Tok> toks;
    std::size_t i = at;
    while (i < end) {
      while (i < end && (is_space(text[i]) || (static_cast<unsigned char>(text[i]) == 0xC2 && i + 1 < end && static_cast<unsigned char>(text[i + 1]) == 0xA0))) {
        i += static_cast<unsigned char>(text[i]) == 0xC2 ? 2 : 1;
      }
      const std::size_t from = i;
      while (i < end && !is_space(text[i]) && !(static_cast<unsigned char>(text[i]) == 0xC2 && i + 1 < end && static_cast<unsigned char>(text[i + 1]) == 0xA0)) ++i;
      if (i > from) split(text.substr(from, i - from), from, toks);
    }
    // Its sentences.
    std::vector<Tok> current;
    for (std::size_t k = 0; k < toks.size(); ++k) {
      current.push_back(toks[k]);
      if (!ends_sentence(toks[k].text)) continue;
      std::size_t j = k + 1;
      while (j < toks.size() && closes(toks[j].text)) current.push_back(toks[j++]);
      const bool initial = k > 0 && toks[k - 1].text.size() == 1 && is_upper(toks[k - 1].text[0]) && toks[k].text == ".";
      if ((j == toks.size() || may_begin(toks[j].text)) && !initial) {
        found.push_back(std::move(current));
        current.clear();
      }
      k = j - 1;
    }
    if (!current.empty()) found.push_back(std::move(current));
    at = end + 1;
  }
  return found;
}


}  // namespace

std::vector<std::vector<LinkToken>> Grammar::sentences(std::string_view text) const {
  std::vector<std::vector<LinkToken>> out;
  for (const std::vector<Tok>& toks : sentences_of(*p_, text)) {
    std::vector<LinkToken> s;
    s.reserve(toks.size());
    for (const Tok& t : toks) s.push_back(LinkToken{std::string(t.text), t.start, t.end});
    out.push_back(std::move(s));
  }
  return out;
}

bool Grammar::acceptable(int words, const std::vector<std::pair<int, int>>& ends, const std::vector<std::string>& labels) const {
  if (ends.size() != labels.size() || words < 0) return false;
  for (const std::pair<int, int>& e : ends) {
    if (e.first < 0 || e.second >= words || e.first >= e.second) return false;
  }
  // What each link name is to the knowledge file's checks, kept by each thread for the grammar it last checked with:
  // a reading checks linkage after linkage with the same few names.
  thread_local std::uint64_t kept_for = 0;
  thread_local std::unordered_map<std::string, LabelFacts> facts;
  if (kept_for != p_->serial || facts.size() > (std::size_t{1} << 16)) {
    facts.clear();
    kept_for = p_->serial;
  }
  std::vector<const LabelFacts*> of;
  of.reserve(labels.size());
  for (const std::string& l : labels) {
    auto it = facts.find(l);
    if (it == facts.end()) it = facts.emplace(l, p_->facts_of(l)).first;
    of.push_back(&it->second);
  }
  return p_->acceptable(ends, of, words);
}




// --- loaded grammars ------------------------------------------------------------------------------------------------

namespace {
struct Installed {
  std::string name;
  std::uint64_t digest = 0;
  std::size_t size = 0;
  Grammar grammar;
  const Installed* next = nullptr;
};
// The newest grammar loaded; each points to the one loaded before it. Never freed: a program loads few, and a reader
// may hold one while another is loaded.
std::atomic<const Installed*> g_installed{nullptr};

const Installed* find_installed(std::string_view name) {
  for (const Installed* x = g_installed.load(std::memory_order_acquire); x != nullptr; x = x->next) {
    if (x->name == name) return x;
  }
  return nullptr;
}
}  // namespace

std::string install(const std::string& name, std::string_view bytes) {
  const std::uint64_t digest = hash_bytes(bytes);
  const auto same = [&](const Installed* x) -> std::string {
    if (x->digest == digest && x->size == bytes.size()) return "";
    return "the name `" + name + "` holds another link grammar already";
  };
  if (const Installed* x = find_installed(name)) return same(x);
  auto* made = new Installed;
  try {
    made->grammar = Grammar::load(bytes);
  } catch (const std::exception& e) {
    delete made;
    return e.what();
  }
  made->name = name;
  made->digest = digest;
  made->size = bytes.size();
  const Installed* head = g_installed.load(std::memory_order_acquire);
  while (true) {
    for (const Installed* x = head; x != nullptr; x = x->next) {
      if (x->name == name) {
        delete made;
        return same(x);
      }
    }
    made->next = head;
    if (g_installed.compare_exchange_weak(head, made, std::memory_order_acq_rel, std::memory_order_acquire)) return "";
  }
}

const Grammar* installed(std::string_view name) {
  const Installed* x = find_installed(name);
  return x == nullptr ? nullptr : &x->grammar;
}

std::string pack_tokens(const std::vector<std::vector<LinkToken>>& sentences) {
  Writer w;
  w.var(sentences.size());
  for (const std::vector<LinkToken>& s : sentences) {
    w.var(s.size());
    for (const LinkToken& t : s) {
      w.text(t.form);
      w.integer(static_cast<std::int64_t>(t.start));
      w.integer(static_cast<std::int64_t>(t.end));
    }
  }
  return w.out;
}


std::string Grammar::class_of(const std::string& word) const {
  const std::int32_t i = p_->word_class(word);
  return i < 0 ? std::string() : p_->classes[static_cast<std::size_t>(i)].name;
}

std::string Grammar::dictionary() const {
  const GrammarParts& g = *p_;
  Writer w;
  w.var(g.uppers.size());
  for (const std::string& u : g.uppers) w.text(u);
  w.var(g.cons.size());
  for (const Con& c : g.cons) {
    w.text(c.name);
    w.integer(static_cast<std::int64_t>(c.upper));
    w.text(c.lower);
    w.text(c.hd == 0 ? std::string() : std::string(1, static_cast<char>(c.hd)));
    w.integer(c.limit == kUnlimited ? -1 : static_cast<std::int64_t>(c.limit == 0 ? g.short_length : c.limit));
  }
  w.var(g.nodes.size());
  for (const Node& n : g.nodes) {
    w.integer(n.type);
    w.integer(n.type == kCon ? (n.dir == '+' ? 1 : -1) : 0);
    w.u8(n.multi ? 1 : 0);
    w.f64(n.cost);
    w.integer(n.type == kCon ? static_cast<std::int64_t>(n.con) : -1);
    w.var(n.type == kCon ? 0 : n.count);
    if (n.type != kCon) {
      for (std::uint32_t i = 0; i < n.count; ++i) w.integer(static_cast<std::int64_t>(g.kids[n.first + i]));
    }
  }
  w.var(g.entries.size());
  for (const Entry& e : g.entries) {
    w.text(e.name);
    w.integer(static_cast<std::int64_t>(e.root));
  }
  std::vector<const std::pair<const std::string, std::vector<std::uint32_t>>*> words;
  words.reserve(g.words.size());
  for (const auto& kv : g.words) words.push_back(&kv);
  std::sort(words.begin(), words.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
  w.var(words.size());
  for (const auto* kv : words) {
    w.text(kv->first);
    w.var(kv->second.size());
    for (const std::uint32_t e : kv->second) w.integer(static_cast<std::int64_t>(e));
  }
  const auto ids = [&w](const std::vector<std::uint32_t>& xs) {
    w.var(xs.size());
    for (const std::uint32_t x : xs) w.integer(static_cast<std::int64_t>(x));
  };
  ids(g.left_wall);
  ids(g.right_wall);
  ids(g.unknown);
  std::vector<std::int64_t> joins;
  for (std::size_t a = 0; a < g.cons.size(); ++a) {
    for (std::size_t b = 0; b < g.cons.size(); ++b) {
      if ((g.matches[a * g.stride + b / 64] >> (b % 64)) & 1U) {
        joins.push_back(static_cast<std::int64_t>(a));
        joins.push_back(static_cast<std::int64_t>(b));
      }
    }
  }
  w.var(joins.size());
  for (const std::int64_t x : joins) w.integer(x);
  w.f64(g.max_cost);
  w.integer(g.empty_con >= g.cons.size() ? -1 : static_cast<std::int64_t>(g.empty_con));
  const auto flags = [&w](const std::vector<bool>& xs, std::size_t n) {
    w.var(n);
    for (std::size_t i = 0; i < n; ++i) w.u8(i < xs.size() && xs[i] ? 1 : 0);
  };
  flags(g.empty_left, g.entries.size());
  flags(g.common_entity, g.entries.size());
  flags(g.entity, g.entries.size());
  w.var(g.quotes.size());
  for (const std::string& q : g.quotes) w.text(q);
  w.var(g.bullets.size());
  for (const std::string& b : g.bullets) w.text(b);
  // The knowledge file's rules, each a line: what it is, then the names of links it is of.
  std::vector<std::string> rules;
  const auto line = [&rules](std::string what, const std::vector<std::string>& names) {
    for (const std::string& x : names) what += " " + x;
    rules.push_back(std::move(what));
  };
  for (const Rule& r : g.rules) line("needs " + r.trigger, r.required);
  for (const Rule& r : g.bars) line("bars " + r.trigger, r.required);
  line("starts", g.starters);
  line("holds", g.urfl_starters);
  line("between", g.urfl_only_starters);
  line("left", g.left_starters);
  line("inside", g.contained);
  line("ignored", g.ignored);
  std::vector<std::string> names;
  for (const std::vector<std::string>& c : g.cycles) names.insert(names.end(), c.begin(), c.end());
  line("loop", names);
  names.clear();
  for (const auto& [pattern, type] : g.domain_types) {
    names.push_back(pattern);
    names.emplace_back(1, type);
  }
  line("types", names);
  names.clear();
  for (const char type : g.bounded) names.emplace_back(1, type);
  line("bounded", names);
  w.var(rules.size());
  for (const std::string& x : rules) w.text(x);
  return w.out;
}



}  // namespace conforma::links
