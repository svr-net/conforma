// Conforma - link grammars (include/conforma/links.hpp): a dictionary of words and their connector formulas, compiled
// to bytes, and text read by it.
//
// Reading one sentence:
//   1. each word's formulas are written out as disjuncts (one way of satisfying the formula each: the connectors it
//      links to its left and to its right, and its cost), leaving out every connector that no word of the sentence
//      could join and every disjunct that costs more than the dictionary's most;
//   2. disjuncts with a connector that no disjunct of a word in reach can join are dropped, again until none is; then
//      those with a connector that a rule of the knowledge file names when no pair of the sentence's connectors could
//      make a link the rule needs, and again the first;
//   3. the linkages are counted (the link grammar's recursion over the regions between two words, each region with
//      what its two end words still have to link inside it), keeping for each region the least cost of a way to link it
//      and how many ways have that cost, first with no word left unlinked, then with one, and so on;
//   4. the linkages with the fewest null words are taken one by one, cheapest first (lazy k-best enumeration
//      over the count table), and checked as a whole by the knowledge file; the cheapest that pass are kept, and when
//      none of those tried passes, the count goes on to one more null word.
#include "conforma/links.hpp"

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

/// Punctuation split from the middle of a word: a string, or (group >= 0) a regex whose capture group is the punctuation.
struct Splitter {
  std::string text;
  int group = -1;
};

}  // namespace

/// An entry's disjuncts as one sentence's neighbours leave them: written out once for a pattern - which connectors of
/// the formula have something to link to - and kept for every later word of that entry that meets the same pattern.
/// Each disjunct's cost and connectors (nearest first, left side then right side, each con << 1 | multi).
struct Pruned {
  std::vector<std::uint64_t> pattern;  // bit k: the formula's k-th connector key has something to link to
  std::vector<float> cost;
  std::vector<std::uint32_t> at;     // per disjunct: where its connectors start in `conns`; one more at the end
  std::vector<std::uint16_t> lefts;  // per disjunct: how many of them are on its left
  std::vector<std::uint32_t> conns;
  const Pruned* next = nullptr;      // the entry's other patterns
  std::size_t weight() const { return pattern.size() * 2 + cost.size() * 3 + conns.size() + 8; }
};

/// What an entry's formula is to the store above: its connector keys (con << 1 | 1 for the right side), in order, and
/// the patterns met so far.
struct EntryStore {
  std::vector<std::uint32_t> keys;
  std::atomic<const Pruned*> patterns{nullptr};
  ~EntryStore() {
    const Pruned* p = patterns.load(std::memory_order_acquire);
    while (p != nullptr) {
      const Pruned* n = p->next;
      delete p;
      p = n;
    }
  }
};

struct GrammarParts {
  std::vector<std::string> uppers;
  std::vector<Con> cons;
  std::vector<Node> nodes;
  std::vector<std::uint32_t> kids;
  std::vector<Entry> entries;
  std::unordered_map<std::string, std::vector<std::uint32_t>> words;
  std::vector<WordClass> classes;
  std::vector<std::string> lpunc, rpunc, suffixes, prefixes;
  std::vector<Splitter> mpunc;
  // The affix file's quotation marks and bullets, one character each: a capitalized word after one may be capitalized
  // by convention (and so is read as its lower-case word too).
  std::vector<std::string> quotes, bullets;
  // The knowledge file (read_knowledge): the rules that a link needs another (also used to prune), the rules that it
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
  std::vector<std::vector<std::regex>> class_patterns;
  std::vector<std::regex> mpunc_patterns;
  // Per entry: whether its formula has the dictionary's marker of a common noun or adjective that may name something
  // when capitalized (<marker-common-entity>, the connector XXXGIVEN), or of a name (<marker-entity>, XXXENTITY).
  std::vector<bool> common_entity, entity;
  std::vector<std::uint32_t> left_wall, right_wall, unknown;
  std::vector<std::vector<std::uint64_t>> rule_triggers;  // per rule: the connectors its trigger names, as bits
  // Per rule: the pairs of connectors (the left word's, the right word's) that join into a link the rule needs.
  std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> rule_pairs;

  // Per entry, what the sentences read so far have written out of its formula, shared by every reading on every thread:
  // each part installed by compare-exchange, never changed, freed with the grammar.
  mutable std::vector<std::atomic<EntryStore*>> stores;
  mutable std::atomic<std::size_t> kept_weight{0};
  std::size_t keep_at_most = std::size_t{1} << 25;  // 32-bit words of every kept pattern together
  // Names this grammar apart from every other made while the program runs, for what a thread keeps of it.
  const std::uint64_t serial = next_serial();
  static std::uint64_t next_serial() {
    static std::atomic<std::uint64_t> made{0};
    return made.fetch_add(1, std::memory_order_relaxed) + 1;
  }
  GrammarParts() = default;
  GrammarParts(const GrammarParts&) = delete;
  GrammarParts& operator=(const GrammarParts&) = delete;
  ~GrammarParts() {
    for (std::atomic<EntryStore*>& e : stores) delete e.load(std::memory_order_acquire);
  }
  /// The store of entry `e`, made now when no reading has yet.
  EntryStore& store_of(std::uint32_t e) const;
  /// Keeps a pattern of entry `e` unless every kept pattern together would pass `keep_at_most`; true when kept.
  bool keep_pattern(EntryStore& s, std::unique_ptr<Pruned> p) const;

  bool join(std::uint32_t a, std::uint32_t b) const { return (matches[a * stride + b / 64] >> (b % 64)) & 1U; }
  int reach(std::uint32_t c) const {
    const std::uint8_t l = cons[c].limit;
    return l == 0 ? short_length : l;
  }
  const std::vector<std::uint32_t>* find(const std::string& w) const {
    const auto it = words.find(w);
    return it == words.end() ? nullptr : &it->second;
  }
  /// The class a word not in the dictionary is of, as the entries of the class; null when it is of none.
  const std::vector<std::uint32_t>* word_class(const std::string& w) const;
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

/// The name of the link two connectors make: the upper-case part, then the subscripts merged (where one is '*' or
/// missing, the other's letter).
std::string link_label(const Con& a, const Con& b, const std::vector<std::string>& uppers) {
  std::string out = uppers[a.upper];
  const std::size_t n = std::max(a.lower.size(), b.lower.size());
  for (std::size_t i = 0; i < n; ++i) {
    const char x = i < a.lower.size() ? a.lower[i] : '*';
    const char y = i < b.lower.size() ? b.lower[i] : '*';
    out.push_back(x == '*' ? y : x);
  }
  return out;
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

EntryStore& GrammarParts::store_of(std::uint32_t e) const {
  std::atomic<EntryStore*>& slot = stores[e];
  EntryStore* have = slot.load(std::memory_order_acquire);
  if (have != nullptr) return *have;
  auto made = std::make_unique<EntryStore>();
  std::vector<std::uint32_t> stack{entries[e].root};
  std::unordered_set<std::uint32_t> seen;
  while (!stack.empty()) {
    const std::uint32_t id = stack.back();
    stack.pop_back();
    if (!seen.insert(id).second) continue;
    const Node& nd = nodes[id];
    if (nd.type == kCon) {
      made->keys.push_back((nd.con << 1) | (nd.dir == '+' ? 1U : 0U));
    } else {
      for (std::uint32_t k = 0; k < nd.count; ++k) stack.push_back(kids[nd.first + k]);
    }
  }
  std::sort(made->keys.begin(), made->keys.end());
  made->keys.erase(std::unique(made->keys.begin(), made->keys.end()), made->keys.end());
  EntryStore* expected = nullptr;
  if (slot.compare_exchange_strong(expected, made.get(), std::memory_order_acq_rel)) return *made.release();
  return *expected;
}

bool GrammarParts::keep_pattern(EntryStore& s, std::unique_ptr<Pruned> p) const {
  const std::size_t w = p->weight();
  std::size_t before = kept_weight.load(std::memory_order_relaxed);
  do {
    if (before + w > keep_at_most) return false;
  } while (!kept_weight.compare_exchange_weak(before, before + w, std::memory_order_relaxed));
  const Pruned* head = s.patterns.load(std::memory_order_acquire);
  Pruned* mine = p.release();
  do {
    mine->next = head;
  } while (!s.patterns.compare_exchange_weak(head, mine, std::memory_order_acq_rel));
  return true;
}

void GrammarParts::prepare() {
  stores = std::vector<std::atomic<EntryStore*>>(entries.size());
#ifdef __EMSCRIPTEN__
  keep_at_most = std::size_t{1} << 23;
#endif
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
  rule_triggers.assign(rules.size(), std::vector<std::uint64_t>(stride, 0));
  rule_pairs.assign(rules.size(), {});
  std::map<std::string, std::vector<std::pair<std::size_t, const std::string*>>> needs_by_upper;
  for (std::size_t r = 0; r < rules.size(); ++r) {
    for (std::uint32_t c = 0; c < n; ++c) {
      if (of_pattern(rules[r].trigger, cons[c].name)) rule_triggers[r][c / 64] |= std::uint64_t{1} << (c % 64);
    }
    for (const std::string& q : rules[r].required) {
      std::size_t k = 0;
      while (k < q.size() && is_upper(q[k])) ++k;
      needs_by_upper[q.substr(0, k)].push_back({r, &q});
    }
  }
  for (const std::vector<std::uint32_t>& group : by_upper) {
    if (group.empty()) continue;
    const auto needs = needs_by_upper.find(uppers[cons[group[0]].upper]);
    if (needs == needs_by_upper.end()) continue;
    for (const std::uint32_t a : group) {
      for (const std::uint32_t b : group) {
        if (!connectors_join(cons[a], cons[b])) continue;
        const std::string label = link_label(cons[a], cons[b], uppers);
        std::size_t last = rules.size();
        for (const auto& [r, q] : needs->second) {
          if (r != last && of_pattern(*q, label)) {
            rule_pairs[r].push_back({a, b});
            last = r;
          }
        }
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
  class_patterns.clear();
  for (const WordClass& c : classes) {
    std::vector<std::regex> rs;
    for (const Pattern& p : c.patterns) {
      try {
        rs.emplace_back(p.text, std::regex::ECMAScript | std::regex::optimize);
      } catch (const std::regex_error&) {
        throw std::runtime_error("the regex of " + c.name + " is not one this reader reads: /" + p.text + "/");
      }
    }
    class_patterns.push_back(std::move(rs));
  }
  mpunc_patterns.clear();
  for (const Splitter& s : mpunc) {
    if (s.group < 0) {
      mpunc_patterns.emplace_back();
      continue;
    }
    try {
      mpunc_patterns.emplace_back(s.text, std::regex::ECMAScript | std::regex::optimize);
    } catch (const std::regex_error&) {
      throw std::runtime_error("the regex of an MPUNC affix is not one this reader reads: /" + s.text + "/");
    }
  }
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

const std::vector<std::uint32_t>* GrammarParts::word_class(const std::string& w) const {
  for (std::size_t i = 0; i < classes.size(); ++i) {
    bool hit = false, barred = false;
    for (std::size_t k = 0; k < classes[i].patterns.size(); ++k) {
      if (!std::regex_search(w, class_patterns[i][k])) continue;
      if (classes[i].patterns[k].negated) {
        barred = true;
      } else {
        hit = true;
      }
    }
    if (hit && !barred) {
      if (const auto* e = find(classes[i].name)) return e;
    }
  }
  return nullptr;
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

struct Tok {
  std::string text;
  std::size_t start = 0;
  std::size_t end = 0;
};

bool starts_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }
bool ends_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(s.size() - p.size()) == p; }

/// A token after which a sentence may end: one made of full stops, question and exclamation marks and ellipses.
bool ends_sentence(const std::string& t) {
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
bool closes(const std::string& t) {
  static const char* const kClosers[] = {")", "]", "}", "\"", "'", "\xE2\x80\x9D", "\xE2\x80\x99", "\xC2\xBB", "''"};
  for (const char* c : kClosers) {
    if (t == c) return true;
  }
  return false;
}

/// A token a sentence may begin with: a capital letter or a digit first, an opening quote or bracket, or a letter
/// outside ASCII.
bool may_begin(const std::string& t) {
  if (t.empty()) return false;
  const unsigned char c = static_cast<unsigned char>(t[0]);
  return is_upper(t[0]) || is_digit(t[0]) || c >= 0x80 || t[0] == '"' || t[0] == '(' || t[0] == '[' || t[0] == '\'';
}

struct Value {
  float cost = std::numeric_limits<float>::infinity();
  double count = 0;
};
constexpr float kSame = 1e-3F;
const Value kZero{};
const Value kOne{0.0F, 1.0};

/// The counts of a sentence's regions by their keys (never 0): a table of open addressing whose size doubles as it fills
/// past half, so that a lookup is a few probes of one array.
class Memo {
 public:
  Memo() : keys_(kFirst, 0), values_(kFirst) {}
  std::size_t size() const { return used_; }
  const Value* find(std::uint64_t k) const {
    for (std::size_t i = mix(k) & (keys_.size() - 1);; i = (i + 1) & (keys_.size() - 1)) {
      if (keys_[i] == k) return &values_[i];
      if (keys_[i] == 0) return nullptr;
    }
  }
  void put(std::uint64_t k, const Value& v) {
    if ((used_ + 1) * 2 > keys_.size()) grow();
    place(k, v);
    ++used_;
  }

 private:
  static constexpr std::size_t kFirst = std::size_t{1} << 12;
  static std::size_t mix(std::uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return static_cast<std::size_t>(k);
  }
  void place(std::uint64_t k, const Value& v) {
    std::size_t i = mix(k) & (keys_.size() - 1);
    while (keys_[i] != 0) i = (i + 1) & (keys_.size() - 1);
    keys_[i] = k;
    values_[i] = v;
  }
  void grow() {
    std::vector<std::uint64_t> keys(keys_.size() * 2, 0);
    std::vector<Value> values(keys_.size() * 2);
    keys.swap(keys_);
    values.swap(values_);
    for (std::size_t i = 0; i < keys.size(); ++i) {
      if (keys[i] != 0) place(keys[i], values[i]);
    }
  }
  std::vector<std::uint64_t> keys_;
  std::vector<Value> values_;
  std::size_t used_ = 0;
};

Value times(const Value& a, const Value& b) {
  if (a.count == 0 || b.count == 0) return kZero;
  return Value{a.cost + b.cost, a.count * b.count};
}
Value plus(const Value& a, const Value& b) {
  if (a.count == 0) return b;
  if (b.count == 0) return a;
  if (std::fabs(a.cost - b.cost) <= kSame) return Value{std::min(a.cost, b.cost), a.count + b.count};
  return a.cost < b.cost ? a : b;
}

struct TooMuch {};

/// One connector of a list of a word's connectors on one side, farthest first: what is left after it is `next`.
struct ListNode {
  std::uint32_t con = 0;
  bool multi = false;
  std::uint32_t next = 0;
  std::uint32_t upper = 0;
  int reach = 0;
  int nearest = 0;  ///< the nearest word it may link: on the right the least, on the left the greatest
};

/// A connector of a disjunct while it is pruned: its number << 1 | multi, and the nearest word it may still link.
struct Inst {
  std::uint32_t c = 0;
  int nearest = 0;
};

/// A disjunct while it is pruned: its connectors on each side, nearest first.
struct Live {
  float cost = 0;
  std::uint32_t entry = 0;
  std::vector<Inst> left, right;
};

struct Disjunct {
  float cost = 0;
  std::uint32_t entry = 0;
  std::uint32_t left = 0;   // the list of its connectors to the left, farthest first (0: none)
  std::uint32_t right = 0;
};

/// A disjunct while formulas are written out: its connectors on each side, nearest first, each con << 1 | multi.
struct Draft {
  float cost = 0;
  std::vector<std::uint32_t> left, right;
};

struct Region {
  int L = 0, R = 0;
  std::uint32_t le = 0, re = 0;
  int n = 0;
};

class Parse {
 public:
  Parse(const GrammarParts& g, std::vector<std::vector<std::uint32_t>> entries, std::size_t max_work)
      : g_(g), max_work_(max_work), entries_(std::move(entries)) {
    words_ = static_cast<int>(entries_.size());
    lists_.push_back(ListNode{});
  }

  /// The pruned disjuncts, their lists and connectors, for a program to read them (after `prepare`).
  void export_to(Prepared& out) const {
    std::vector<int> local(g_.cons.size(), -1);
    out.lists.assign(lists_.size(), Prepared::List{});
    for (std::size_t i = 1; i < lists_.size(); ++i) {
      const ListNode& n = lists_[i];
      if (local[n.con] < 0) {
        local[n.con] = static_cast<int>(out.connectors.size());
        const Con& c = g_.cons[n.con];
        out.connectors.push_back(Prepared::Connector{g_.uppers[c.upper], c.lower, static_cast<char>(c.hd)});
      }
      out.lists[i] = Prepared::List{local[n.con], static_cast<int>(n.next), n.multi, n.reach, n.nearest};
    }
    std::vector<int> entry_of(g_.entries.size(), -1);
    for (int w = 0; w < words_; ++w) {
      for (const Disjunct& d : dis_[static_cast<std::size_t>(w)]) {
        if (entry_of[d.entry] < 0) {
          entry_of[d.entry] = static_cast<int>(out.entries.size());
          out.entries.push_back(g_.entries[d.entry].name);
        }
        out.disjuncts.push_back(Prepared::Disjunct{w, entry_of[d.entry], static_cast<int>(d.left), static_cast<int>(d.right), d.cost});
      }
    }
  }

  /// Writes out the words' disjuncts and prunes them. False when some word has none (it can only be left unlinked).
  void prepare() {
    gather();
    dis_.resize(static_cast<std::size_t>(words_));
    live_.resize(static_cast<std::size_t>(words_));
    for (int w = 0; w < words_; ++w) expand_word(w);
    prune();
    index();
  }


  /// The kept linkages: their value (least cost, how many), with the fewest null words, from `from` to `most`, that give
  /// any; -1 nulls when none does.
  Value solve(int& nulls, int from, int most) {
    for (int n = from; n <= std::min(words_, most); ++n) {
      const Value v = top(n);
      if (v.count > 0) {
        nulls = n;
        return v;
      }
    }
    nulls = -1;
    return kZero;
  }

  /// Keeps the linkages with `nulls` null words that pass the grammar's checks of a whole linkage at the least cost
  /// any passing one has, trying them cheapest first, at most `tries` of them; when none of those passes, the ones of
  /// the least cost. Fills the sentence's entries, links and shares from them.
  bool keep(int nulls, std::size_t tries, Sentence& out, bool fallback) {
    root_ = Way{};
    ways_.clear();
    for (int F = 0; F <= std::min(nulls, words_ - 1); ++F) {
      for (const std::uint32_t d : starts_[static_cast<std::size_t>(F)]) {
        const Disjunct& dj = dis_[static_cast<std::size_t>(F)][d];
        const Region r{F, words_, dj.right, 0, nulls - F};
        if (count(r).count == 0) continue;
        Edge e;
        e.cost = dj.cost;
        e.word = F;
        e.entry = dj.entry;
        e.tail[0] = r;
        e.tails = 1;
        root_.edges.push_back(e);
      }
    }
    start(root_);
    std::vector<Linkage> passing, cheapest;
    float least = 0;
    for (std::size_t k = 0; k < tries; ++k) {
      if (!get(root_, k)) break;
      const float cost = root_.found[k].cost;
      if (!passing.empty() && cost > least + kSame) break;
      Linkage l;
      l.entry.assign(static_cast<std::size_t>(words_), kNoEntry);
      collect(root_, k, l);
      std::vector<std::pair<int, int>> ends;
      std::vector<const LabelFacts*> labels;
      for (const auto& [a, b, ca, cb] : l.links) {
        ends.push_back({a, b});
        const std::string label = link_label(g_.cons[ca], g_.cons[cb], g_.uppers);
        auto it = facts_.find(label);
        if (it == facts_.end()) it = facts_.emplace(label, g_.facts_of(label)).first;
        labels.push_back(&it->second);
      }
      if (cheapest.empty() || cost <= root_.found[0].cost + kSame) cheapest.push_back(l);
      const bool ok = g_.acceptable(ends, labels, words_);
      if (ok) {
        if (passing.empty()) least = cost;
        passing.push_back(std::move(l));
      }
    }
    if (passing.empty() && !fallback) return false;
    out.passes = !passing.empty();
    out.nulls = nulls;
    const std::vector<Linkage>& kept = out.passes ? passing : cheapest;
    out.cost = out.passes ? least : root_.found[0].cost;
    out.linkages = static_cast<double>(kept.size());
    const double total = static_cast<double>(kept.size());
    std::map<std::pair<int, std::string>, double> by_name;
    std::map<std::tuple<int, int, std::string, int>, double> links;
    for (const Linkage& l : kept) {
      for (int w = 0; w < words_; ++w) {
        if (l.entry[static_cast<std::size_t>(w)] != kNoEntry) by_name[{w, g_.entries[l.entry[static_cast<std::size_t>(w)]].name}] += 1;
      }
      for (const auto& [a, b, ca, cb] : l.links) {
        const Con& x = g_.cons[ca];
        const Con& y = g_.cons[cb];
        const int head = (x.hd == 'h' || y.hd == 'd') ? 1 : (x.hd == 'd' || y.hd == 'h') ? -1 : 0;
        links[{a, b, link_label(x, y, g_.uppers), head}] += 1;
      }
    }
    for (const auto& [k, c] : by_name) {
      Word& w = out.words[static_cast<std::size_t>(k.first)];
      w.entries.push_back(k.second);
      w.shares.push_back(c / total);
      w.linked += c / total;
    }
    for (Word& w : out.words) {
      std::vector<std::size_t> order(w.entries.size());
      for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
      std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return w.shares[a] > w.shares[b]; });
      std::vector<std::string> es;
      std::vector<double> ss;
      for (const std::size_t i : order) {
        es.push_back(w.entries[i]);
        ss.push_back(w.shares[i]);
      }
      w.entries = std::move(es);
      w.shares = std::move(ss);
      w.linked = std::min(1.0, w.linked);
    }
    for (const auto& [k, c] : links) {
      const auto& [L, R, label, head] = k;
      out.links.push_back(Link{L, R, label, head, std::min(1.0, c / total)});
    }
    return true;
  }

  // ----- Reading with sets -----
  // A reading of a region: the words it leaves out (bits over the sentence's words) and the least cost of linking the
  // rest. Reading every word: one cost per region (`least`). Leaving words out: a region keeps every reading whose words
  // left out hold no other's (`reads`).
  struct Bits {
    std::array<std::uint64_t, 4> w{};
    void set(int i) { w[static_cast<std::size_t>(i) >> 6] |= std::uint64_t{1} << (i & 63); }
    bool has(int i) const { return ((w[static_cast<std::size_t>(i) >> 6] >> (i & 63)) & 1U) != 0; }
    Bits operator|(const Bits& o) const {
      Bits b;
      for (std::size_t k = 0; k < 4; ++k) b.w[k] = w[k] | o.w[k];
      return b;
    }
    bool within(const Bits& o) const {
      for (std::size_t k = 0; k < 4; ++k) {
        if ((w[k] & ~o.w[k]) != 0) return false;
      }
      return true;
    }
    bool empty() const { return (w[0] | w[1] | w[2] | w[3]) == 0; }
    bool operator==(const Bits& o) const { return w == o.w; }
    // The words of this from `a` to `b`, both excluded.
    Bits between(int a, int b) const {
      Bits x;
      for (int i = a + 1; i < b; ++i) {
        if (has(i)) x.set(i);
      }
      return x;
    }
    std::size_t hash() const {
      std::uint64_t h = 0x9E3779B97F4A7C15ULL;
      for (const std::uint64_t x : w) h = (h ^ x) * 0x100000001B3ULL;
      return static_cast<std::size_t>(h);
    }
  };
  struct SetReading {
    Bits out;
    float cost = 0;
  };
  using Readings = std::vector<SetReading>;
  static constexpr float kInf = std::numeric_limits<float>::infinity();

  // Adds a reading to an antichain of left-out sets: dropped when a kept set lies within its set (the same set keeps
  // the least cost); else it takes its place and the kept sets that hold it go.
  static void add_reading(Readings& xs, const SetReading& r) {
    for (SetReading& x : xs) {
      if (x.out == r.out) {
        if (r.cost < x.cost) x.cost = r.cost;
        return;
      }
      if (x.out.within(r.out)) return;
    }
    std::size_t k = 0;
    for (std::size_t i = 0; i < xs.size(); ++i) {
      if (!r.out.within(xs[i].out)) xs[k++] = xs[i];
    }
    xs.resize(k);
    xs.push_back(r);
  }

  // The least cost of linking a region with every word between its ends linked; kInf when it cannot be.
  float least(const Region& s) {
    if (s.R == s.L + 1) return (s.le == 0 && s.re == 0) ? 0.0F : kInf;
    if (s.le == 0 && s.re == 0) return kInf;
    const std::uint64_t k = key(s);
    const auto it = lmemo_.find(k);
    if (it != lmemo_.end()) return it->second;
    float best = kInf;
    terms(s, [&](int, const Disjunct& d, bool, const Region* lefts, int nl, const Region* rights, const bool*, int nr) {
      float lc = kInf;
      for (int i = 0; i < nl; ++i) lc = std::min(lc, least(lefts[i]));
      if (lc == kInf) return;
      float rc = kInf;
      for (int j = 0; j < nr; ++j) rc = std::min(rc, least(rights[j]));
      if (rc == kInf) return;
      best = std::min(best, d.cost + lc + rc);
    });
    if (lmemo_.size() >= work_) throw TooMuch{};
    lmemo_.emplace(k, best);
    return best;
  }

  // The readings of a region that may leave words out.
  const Readings& reads(const Region& s) {
    if (s.R == s.L + 1) return (s.le == 0 && s.re == 0) ? one_ : none_;
    const std::uint64_t k = key(s);
    const auto it = rmemo_.find(k);
    if (it != rmemo_.end()) return rpool_[it->second];
    Readings found;
    if (s.le == 0 && s.re == 0) {
      Bits b;
      for (int i = s.L + 1; i < s.R; ++i) b.set(i);
      found.push_back(SetReading{b, 0});
    } else {
      terms(s, [&](int, const Disjunct& d, bool, const Region* lefts, int nl, const Region* rights, const bool*, int nr) {
        Readings A;
        for (int i = 0; i < nl; ++i) {
          for (const SetReading& x : reads(lefts[i])) add_reading(A, x);
        }
        if (A.empty()) return;
        Readings B;
        for (int j = 0; j < nr; ++j) {
          for (const SetReading& x : reads(rights[j])) add_reading(B, x);
        }
        if (B.empty()) return;
        // The words left out on the two sides lie apart, so no pair's set holds another pair's of this way.
        for (const SetReading& a : A) {
          for (const SetReading& b : B) add_reading(found, SetReading{a.out | b.out, d.cost + a.cost + b.cost});
        }
      });
    }
    used_ += found.size() + 1;
    if (used_ >= work_) throw TooMuch{};
    rmemo_.emplace(k, static_cast<std::uint32_t>(rpool_.size()));
    rpool_.push_back(std::move(found));
    return rpool_.back();
  }

  // The least cost of linking a region leaving out just the words `out`; kInf when it cannot be.
  float cost_of(const Region& s, const Bits& out) {
    if (!gaps_) return out.empty() ? least(s) : kInf;
    for (const SetReading& r : reads(s)) {
      if (r.out == out) return r.cost;
    }
    return kInf;
  }

  struct Tie {
    int a, b;
    std::uint32_t ca, cb;
    bool operator<(const Tie& o) const { return std::tie(a, b, ca, cb) < std::tie(o.a, o.b, o.ca, o.cb); }
    bool operator==(const Tie& o) const { return a == o.a && b == o.b && ca == o.ca && cb == o.cb; }
  };
  using Ties = std::vector<Tie>;  // sorted

  static void meet(Ties& into, bool& first, const Ties& with) {
    if (first) {
      into = with;
      first = false;
      return;
    }
    Ties both;
    std::set_intersection(into.begin(), into.end(), with.begin(), with.end(), std::back_inserter(both));
    into = std::move(both);
  }
  static Ties joined(Ties a, const Ties& b) {
    Ties all;
    std::set_union(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(all));
    return all;
  }

  // One way a region of the least cost is linked: the word it links to, the disjunct, and the regions on each side of
  // the word that link at their least cost, with whether each right one links the word to R.
  struct Step {
    int W;
    const Disjunct* d;
    bool toL;
    Bits lo, ro;
    std::vector<Region> lefts, rights;
    std::vector<bool> both;
  };
  std::vector<Step> steps_of(const Region& s, const Bits& out) {
    std::vector<Step> steps;
    const float whole = cost_of(s, out);
    if (whole == kInf) return steps;
    terms(s, [&](int W, const Disjunct& d, bool toL, const Region* lefts, int nl, const Region* rights, const bool* both, int nr) {
      if (out.has(W)) return;
      Step st{W, &d, toL, out.between(s.L, W), out.between(W, s.R), {}, {}, {}};
      float lc = kInf, rc = kInf;
      std::vector<float> lcs, rcs;
      for (int i = 0; i < nl; ++i) {
        lcs.push_back(cost_of(lefts[i], st.lo));
        lc = std::min(lc, lcs.back());
      }
      if (lc == kInf) return;
      for (int j = 0; j < nr; ++j) {
        rcs.push_back(cost_of(rights[j], st.ro));
        rc = std::min(rc, rcs.back());
      }
      if (rc == kInf || d.cost + lc + rc > whole + kSame) return;
      for (int i = 0; i < nl; ++i) {
        if (lcs[static_cast<std::size_t>(i)] <= lc + kSame) st.lefts.push_back(lefts[i]);
      }
      for (int j = 0; j < nr; ++j) {
        if (rcs[static_cast<std::size_t>(j)] <= rc + kSame) {
          st.rights.push_back(rights[j]);
          st.both.push_back(both[j]);
        }
      }
      steps.push_back(std::move(st));
    });
    return steps;
  }

  struct NodeKey {
    std::uint64_t k;
    Bits out;
    bool operator==(const NodeKey& o) const { return k == o.k && out == o.out; }
  };
  struct NodeHash {
    std::size_t operator()(const NodeKey& n) const { return static_cast<std::size_t>(n.k * 0x9E3779B97F4A7C15ULL) ^ n.out.hash(); }
  };

  // The links every least-cost linkage of a region has; adds the links some of them has to `some_`, and the entries
  // they read each word as to `uses_`. No linkage is walked one by one.
  const Ties& sure_of(const Region& s, const Bits& out) {
    static const Ties kNone;
    if (s.le == 0 && s.re == 0) return kNone;
    const NodeKey nk{key(s), out};
    const auto it = sure_.find(nk);
    if (it != sure_.end()) return it->second;
    Ties sure;
    bool first = true;
    for (const Step& st : steps_of(s, out)) {
      uses_[static_cast<std::size_t>(st.W)].insert(st.d->entry);
      Ties mine;
      if (st.toL) {
        const Tie t{s.L, st.W, lists_[s.le].con, lists_[st.d->left].con};
        mine.push_back(t);
        some_.insert(t);
      }
      Ties left;
      bool lfirst = true;
      for (const Region& r : st.lefts) meet(left, lfirst, sure_of(r, st.lo));
      Ties right;
      bool rfirst = true;
      for (std::size_t j = 0; j < st.rights.size(); ++j) {
        Ties one = sure_of(st.rights[j], st.ro);
        if (st.both[j]) {
          const Tie t{st.W, s.R, lists_[st.d->right].con, lists_[s.re].con};
          one = joined(std::move(one), Ties{t});
          some_.insert(t);
        }
        meet(right, rfirst, one);
      }
      meet(sure, first, joined(joined(std::move(mine), left), right));
    }
    if (++nodes_ >= work_) throw TooMuch{};
    return sure_.emplace(nk, std::move(sure)).first->second;
  }

  struct Pending {
    Region s;
    Bits out;
  };
  struct Kept {
    bool any = false;
    Ties sure, some;
    std::vector<std::set<std::uint32_t>> entries;
  };
  struct TooMany {};

  static void keep_into(Kept& k, Ties links, const std::vector<std::uint32_t>& uses, int words) {
    std::sort(links.begin(), links.end());
    if (!k.any) {
      k.any = true;
      k.sure = links;
      k.entries.assign(static_cast<std::size_t>(words), {});
    } else {
      Ties both;
      std::set_intersection(k.sure.begin(), k.sure.end(), links.begin(), links.end(), std::back_inserter(both));
      k.sure = std::move(both);
    }
    k.some = joined(std::move(k.some), links);
    for (int w = 0; w < words; ++w) {
      if (uses[static_cast<std::size_t>(w)] != kNoEntry) k.entries[static_cast<std::size_t>(w)].insert(uses[static_cast<std::size_t>(w)]);
    }
  }

  // Every least-cost linkage of the pending regions, one by one, for the knowledge file's checks; `found` gets each.
  // Throws TooMany past the bound on work.
  template <class F>
  void walk(std::vector<Pending>& todo, Ties& links, std::vector<std::uint32_t>& uses, F&& found) {
    if (++walked_ >= work_) throw TooMany{};
    if (todo.empty()) {
      found(links, uses);
      return;
    }
    const Pending p = todo.back();
    todo.pop_back();
    if (p.s.le == 0 && p.s.re == 0) {
      walk(todo, links, uses, found);
      todo.push_back(p);
      return;
    }
    for (const Step& st : steps_of(p.s, p.out)) {
      const std::uint32_t before = uses[static_cast<std::size_t>(st.W)];
      uses[static_cast<std::size_t>(st.W)] = st.d->entry;
      for (const Region& l : st.lefts) {
        for (std::size_t j = 0; j < st.rights.size(); ++j) {
          const std::size_t mark = links.size();
          if (st.toL) links.push_back(Tie{p.s.L, st.W, lists_[p.s.le].con, lists_[st.d->left].con});
          if (st.both[j]) links.push_back(Tie{st.W, p.s.R, lists_[st.d->right].con, lists_[p.s.re].con});
          todo.push_back(Pending{l, st.lo});
          todo.push_back(Pending{st.rights[j], st.ro});
          walk(todo, links, uses, found);
          todo.pop_back();
          todo.pop_back();
          links.resize(mark);
        }
      }
      uses[static_cast<std::size_t>(st.W)] = before;
    }
    todo.push_back(p);
  }

  // The tops of the sentence: each set of words left out (none when every word links) with its least cost, and the
  // first word linked with the disjunct it starts with.
  struct Top {
    Bits out;
    float cost;
    int F;
    std::uint32_t d;
  };

  /// Reads the sentence with sets into `out`; false when it has no linkage, even leaving words out. Throws TooMuch when
  /// it takes more work than the bound.
  bool read_sets(Reading& out) {
    if (work_ == 0) work_ = max_work_;
    std::vector<Top> tops;
    for (int stage = 0; stage < 2 && tops.empty(); ++stage) {
      gaps_ = stage == 1;
      Readings best;
      std::vector<Top> all;
      for (int F = 0; F <= (gaps_ ? words_ - 1 : 0); ++F) {
        Bits before;
        for (int i = 0; i < F; ++i) before.set(i);
        for (const std::uint32_t di : starts_[static_cast<std::size_t>(F)]) {
          const Disjunct& dj = dis_[static_cast<std::size_t>(F)][di];
          const Region r{F, words_, dj.right, 0, 0};
          if (!gaps_) {
            const float c = least(r);
            if (c != kInf) {
              all.push_back(Top{before, c + dj.cost, F, di});
              add_reading(best, SetReading{before, c + dj.cost});
            }
            continue;
          }
          for (const SetReading& x : reads(r)) {
            all.push_back(Top{x.out | before, x.cost + dj.cost, F, di});
            add_reading(best, SetReading{x.out | before, x.cost + dj.cost});
          }
        }
      }
      for (const Top& t : all) {
        for (const SetReading& b : best) {
          if (b.out == t.out && t.cost <= b.cost + kSame) tops.push_back(t);
        }
      }
    }
    if (tops.empty()) return false;
    // Every least-cost linkage, from the shared structure: the links each has, the links some has.
    uses_.assign(static_cast<std::size_t>(words_), {});
    Ties sure;
    bool first = true;
    for (const Top& t : tops) {
      const Disjunct& dj = dis_[static_cast<std::size_t>(t.F)][t.d];
      uses_[static_cast<std::size_t>(t.F)].insert(dj.entry);
      meet(sure, first, sure_of(Region{t.F, words_, dj.right, 0, 0}, t.out.between(t.F, words_)));
    }
    // The knowledge file's checks, on each least-cost linkage when the bound on work lets them be walked one by one.
    Kept passing;
    bool checked = true;
    try {
      Ties links;
      std::vector<std::uint32_t> uses(static_cast<std::size_t>(words_), kNoEntry);
      std::vector<Pending> todo;
      for (const Top& t : tops) {
        const Disjunct& dj = dis_[static_cast<std::size_t>(t.F)][t.d];
        uses[static_cast<std::size_t>(t.F)] = dj.entry;
        todo.assign(1, Pending{Region{t.F, words_, dj.right, 0, 0}, t.out.between(t.F, words_)});
        walk(todo, links, uses, [&](const Ties& ls, const std::vector<std::uint32_t>& us) {
          std::vector<std::pair<int, int>> ends;
          std::vector<const LabelFacts*> labels;
          for (const Tie& x : ls) {
            ends.push_back({x.a, x.b});
            const std::string label = link_label(g_.cons[x.ca], g_.cons[x.cb], g_.uppers);
            auto it = facts_.find(label);
            if (it == facts_.end()) it = facts_.emplace(label, g_.facts_of(label)).first;
            labels.push_back(&it->second);
          }
          if (g_.acceptable(ends, labels, words_)) keep_into(passing, ls, us, words_);
        });
        uses[static_cast<std::size_t>(t.F)] = kNoEntry;
      }
    } catch (const TooMany&) {
      checked = false;
    }
    out.passes = checked && passing.any;
    out.checked = checked;
    std::set<int> gone;
    for (const Top& t : tops) {
      for (int i = 0; i < words_; ++i) {
        if (t.out.has(i)) gone.insert(i);
      }
    }
    out.left_out.assign(gone.begin(), gone.end());
    Ties some;
    std::vector<std::set<std::uint32_t>> entries;
    if (out.passes) {
      sure = passing.sure;
      some = passing.some;
      entries = passing.entries;
    } else {
      some.assign(some_.begin(), some_.end());
      entries = uses_;
    }
    for (int w = 0; w < words_; ++w) {
      for (const std::uint32_t e : entries[static_cast<std::size_t>(w)]) out.words[static_cast<std::size_t>(w)].entries.push_back(g_.entries[e].name);
    }
    for (const Tie& t : some) {
      const Con& x = g_.cons[t.ca];
      const Con& y = g_.cons[t.cb];
      const int head = (x.hd == 'h' || y.hd == 'd') ? 1 : (x.hd == 'd' || y.hd == 'h') ? -1 : 0;
      out.links.push_back(ReadLink{t.a, t.b, link_label(x, y, g_.uppers), head, std::binary_search(sure.begin(), sure.end(), t)});
    }
    return true;
  }

  std::size_t work_ = 0;
  bool gaps_ = false;
  std::size_t used_ = 0, nodes_ = 0, walked_ = 0;
  std::unordered_map<std::uint64_t, float> lmemo_;
  std::unordered_map<std::uint64_t, std::uint32_t> rmemo_;
  std::deque<Readings> rpool_;
  Readings one_{SetReading{}};
  Readings none_;
  std::unordered_map<NodeKey, Ties, NodeHash> sure_;
  std::set<Tie> some_;
  std::vector<std::set<std::uint32_t>> uses_;

 private:
  // Whether word `w` may link to the next word by the empty connector: the next word can link left by it, and `w` is
  // not the left wall, which has its own.
  bool takes_empty(int w) const {
    if (g_.empty_con >= g_.cons.size() || w + 1 >= words_ || (w == 0 && !g_.left_wall.empty())) return false;
    for (const std::uint32_t e : entries_[static_cast<std::size_t>(w) + 1]) {
      if (g_.empty_left[e]) return true;
    }
    return false;
  }

  // The connectors each word's formulas hold, on each side, as bit sets over the connectors; with the empty connector
  // of a word that takes it.
  void gather() {
    const std::size_t n = g_.cons.size();
    stride_ = (n + 63) / 64;
    plus_.assign(static_cast<std::size_t>(words_) * stride_, 0);
    minus_.assign(static_cast<std::size_t>(words_) * stride_, 0);
    std::vector<std::uint32_t> stack;
    std::vector<std::uint8_t> seen(g_.nodes.size(), 0);
    for (int w = 0; w < words_; ++w) {
      if (takes_empty(w)) plus_[static_cast<std::size_t>(w) * stride_ + g_.empty_con / 64] |= std::uint64_t{1} << (g_.empty_con % 64);
      std::fill(seen.begin(), seen.end(), 0);
      for (const std::uint32_t e : entries_[static_cast<std::size_t>(w)]) stack.push_back(g_.entries[e].root);
      while (!stack.empty()) {
        const std::uint32_t id = stack.back();
        stack.pop_back();
        if (seen[id] != 0) continue;
        seen[id] = 1;
        const Node& nd = g_.nodes[id];
        if (nd.type == kCon) {
          std::vector<std::uint64_t>& bits = nd.dir == '+' ? plus_ : minus_;
          bits[static_cast<std::size_t>(w) * stride_ + nd.con / 64] |= std::uint64_t{1} << (nd.con % 64);
        } else {
          for (std::uint32_t k = 0; k < nd.count; ++k) stack.push_back(g_.kids[nd.first + k]);
        }
      }
    }
  }

  /// Whether a connector of word `w` could join a connector of a word in its reach on its side, by the bit sets.
  bool viable(int w, std::uint32_t con, char dir, const std::vector<std::uint64_t>& plus, const std::vector<std::uint64_t>& minus) const {
    const int r = g_.reach(con);
    const std::uint64_t* row = &g_.matches[con * g_.stride];
    if (dir == '-') {
      for (int v = w - 1; v >= std::max(0, w - r); --v) {
        const std::uint64_t* bits = &plus[static_cast<std::size_t>(v) * stride_];
        for (std::size_t k = 0; k < stride_; ++k) {
          if ((bits[k] & row[k]) != 0) return true;
        }
      }
    } else {
      for (int v = w + 1; v <= std::min(words_ - 1, w + r); ++v) {
        const std::uint64_t* bits = &minus[static_cast<std::size_t>(v) * stride_];
        for (std::size_t k = 0; k < stride_; ++k) {
          if ((bits[k] & row[k]) != 0) return true;
        }
      }
    }
    return false;
  }

  const std::vector<Draft>& expand(std::uint32_t id, int w, std::unordered_map<std::uint32_t, std::vector<Draft>>& memo,
                                   std::unordered_map<std::uint64_t, bool>& alive) {
    const auto found = memo.find(id);
    if (found != memo.end()) return found->second;
    const Node& nd = g_.nodes[id];
    std::vector<Draft> out;
    if (nd.type == kCon) {
      const std::uint64_t k = (static_cast<std::uint64_t>(nd.con) << 1) | (nd.dir == '+' ? 1U : 0U);
      auto it = alive.find(k);
      if (it == alive.end()) it = alive.emplace(k, viable(w, nd.con, nd.dir, plus_, minus_)).first;
      if (it->second && nd.cost <= g_.max_cost) {
        Draft d;
        d.cost = nd.cost;
        (nd.dir == '+' ? d.right : d.left).push_back((nd.con << 1) | (nd.multi ? 1U : 0U));
        out.push_back(std::move(d));
      }
    } else if (nd.type == kOr) {
      for (std::uint32_t k = 0; k < nd.count; ++k) {
        for (const Draft& d : expand(g_.kids[nd.first + k], w, memo, alive)) {
          if (d.cost + nd.cost > g_.max_cost) continue;
          out.push_back(d);
          out.back().cost += nd.cost;
        }
      }
    } else {
      out.push_back(Draft{nd.cost, {}, {}});
      for (std::uint32_t k = 0; k < nd.count && !out.empty(); ++k) {
        const std::vector<Draft>& part = expand(g_.kids[nd.first + k], w, memo, alive);
        std::vector<Draft> next;
        next.reserve(out.size() * part.size());
        for (const Draft& a : out) {
          for (const Draft& b : part) {
            if (a.cost + b.cost > g_.max_cost) continue;
            Draft d;
            d.cost = a.cost + b.cost;
            d.left.reserve(a.left.size() + b.left.size());
            d.left = a.left;
            d.left.insert(d.left.end(), b.left.begin(), b.left.end());
            d.right = a.right;
            d.right.insert(d.right.end(), b.right.begin(), b.right.end());
            next.push_back(std::move(d));
          }
        }
        out = std::move(next);
        if (out.size() > kMostDrafts) throw TooMuch{};
      }
    }
    return memo.emplace(id, std::move(out)).first->second;
  }

  void expand_word(int w) {
    std::unordered_map<std::uint64_t, bool> alive;
    std::unordered_map<std::uint32_t, std::vector<Draft>> memo;
    // A word followed by one that can link left by the empty connector may link to it by that connector, nearest of
    // its connectors to the right, at no cost; not the left wall, which has its own.
    const bool empty = takes_empty(w);
    std::vector<std::uint32_t> es = entries_[static_cast<std::size_t>(w)];
    std::sort(es.begin(), es.end());
    es.erase(std::unique(es.begin(), es.end()), es.end());
    std::vector<Live>& kept = live_[static_cast<std::size_t>(w)];
    const auto keep = [&](std::uint32_t e, float cost, const std::uint32_t* l, std::size_t nl, const std::uint32_t* r, std::size_t nr) {
      Live x;
      x.cost = cost;
      x.entry = e;
      x.left.reserve(nl);
      x.right.reserve(nr);
      for (std::size_t i = 0; i < nl; ++i) x.left.push_back(Inst{l[i], w - 1});
      for (std::size_t i = 0; i < nr; ++i) x.right.push_back(Inst{r[i], w + 1});
      kept.push_back(std::move(x));
    };
    for (const std::uint32_t e : es) {
      EntryStore& st = g_.store_of(e);
      std::vector<std::uint64_t> pattern((st.keys.size() + 63) / 64, 0);
      for (std::size_t k = 0; k < st.keys.size(); ++k) {
        const std::uint32_t key = st.keys[k];
        auto it = alive.find(key);
        if (it == alive.end()) it = alive.emplace(key, viable(w, key >> 1, (key & 1U) != 0 ? '+' : '-', plus_, minus_)).first;
        if (it->second) pattern[k / 64] |= std::uint64_t{1} << (k % 64);
      }
      const Pruned* hit = st.patterns.load(std::memory_order_acquire);
      while (hit != nullptr && hit->pattern != pattern) hit = hit->next;
      std::unique_ptr<Pruned> made;
      if (hit == nullptr) {
        // The entry's disjuncts for this pattern, sorted by their connectors and each kept once at its least cost.
        std::vector<Draft> ds = expand(g_.entries[e].root, w, memo, alive);
        std::sort(ds.begin(), ds.end(), [](const Draft& x, const Draft& y) {
          if (x.left != y.left) return x.left < y.left;
          if (x.right != y.right) return x.right < y.right;
          return x.cost < y.cost;
        });
        made = std::make_unique<Pruned>();
        made->pattern = pattern;
        for (std::size_t i = 0; i < ds.size(); ++i) {
          if (i > 0 && ds[i].left == ds[i - 1].left && ds[i].right == ds[i - 1].right) continue;
          made->cost.push_back(ds[i].cost);
          made->at.push_back(static_cast<std::uint32_t>(made->conns.size()));
          made->lefts.push_back(static_cast<std::uint16_t>(ds[i].left.size()));
          made->conns.insert(made->conns.end(), ds[i].left.begin(), ds[i].left.end());
          made->conns.insert(made->conns.end(), ds[i].right.begin(), ds[i].right.end());
        }
        made->at.push_back(static_cast<std::uint32_t>(made->conns.size()));
        hit = made.get();
      }
      const std::uint32_t* c = hit->conns.data();
      if (!empty) {
        // Already sorted and each once: a disjunct with no connector stands apart and is not kept.
        for (std::size_t i = 0; i < hit->cost.size(); ++i) {
          const std::uint32_t a = hit->at[i], m = a + hit->lefts[i], b = hit->at[i + 1];
          if (a == b) continue;
          keep(e, hit->cost[i], c + a, m - a, c + m, b - m);
        }
      } else {
        std::vector<Draft> all;
        for (std::size_t i = 0; i < hit->cost.size(); ++i) {
          const std::uint32_t a = hit->at[i], m = a + hit->lefts[i], b = hit->at[i + 1];
          Draft d;
          d.cost = hit->cost[i];
          d.left.assign(c + a, c + m);
          d.right.assign(c + m, c + b);
          Draft z = d;
          z.right.insert(z.right.begin(), g_.empty_con << 1);
          all.push_back(std::move(z));
          if (a != b) all.push_back(std::move(d));
        }
        std::sort(all.begin(), all.end(), [](const Draft& x, const Draft& y) {
          if (x.left != y.left) return x.left < y.left;
          if (x.right != y.right) return x.right < y.right;
          return x.cost < y.cost;
        });
        for (std::size_t i = 0; i < all.size(); ++i) {
          if (i > 0 && all[i].left == all[i - 1].left && all[i].right == all[i - 1].right) continue;
          keep(e, all[i].cost, all[i].left.data(), all[i].left.size(), all[i].right.data(), all[i].right.size());
        }
      }
      if (made != nullptr) (void)g_.keep_pattern(st, std::move(made));
    }
  }

  // Power pruning: a connector is kept only when some word on its side, in reach of both and beyond the word the
  // connector nearer to it links, has a connector that joins it, and the two are not both deep (not the farthest of
  // their lists: two deep connectors that join would cross the links of the farther ones). Each connector's nearest
  // word is narrowed as it is checked. A disjunct with a connector that cannot be kept is dropped, and so is one with a
  // connector that a rule of the knowledge file bars; until none is.
  struct Mark {
    std::uint32_t con = 0;
    bool shallow = false;
    int nearest = 0;
  };

  void index_side(bool right_side, std::vector<std::unordered_map<std::uint32_t, std::vector<Mark>>>& out) const {
    out.assign(static_cast<std::size_t>(words_), {});
    for (int v = 0; v < words_; ++v) {
      auto& by_upper = out[static_cast<std::size_t>(v)];
      for (const Live& d : live_[static_cast<std::size_t>(v)]) {
        const std::vector<Inst>& side = right_side ? d.right : d.left;
        for (std::size_t k = 0; k < side.size(); ++k) {
          const std::uint32_t con = side[k].c >> 1;
          const bool shallow = k + 1 == side.size();
          std::vector<Mark>& list = by_upper[g_.cons[con].upper];
          bool merged = false;
          for (Mark& m : list) {
            if (m.con == con && m.shallow == shallow) {
              m.nearest = right_side ? std::min(m.nearest, side[k].nearest) : std::max(m.nearest, side[k].nearest);
              merged = true;
              break;
            }
          }
          if (!merged) list.push_back(Mark{con, shallow, side[k].nearest});
        }
      }
    }
  }

  // One pass over the connectors of one side of every word; true when something changed.
  bool power_pass(bool left_side) {
    std::vector<std::unordered_map<std::uint32_t, std::vector<Mark>>> other;
    index_side(left_side, other);  // a left connector joins a right one, and the other way
    bool changed = false;
    for (int w = 0; w < words_; ++w) {
      std::vector<Live>& ds = live_[static_cast<std::size_t>(w)];
      std::size_t keep = 0;
      for (std::size_t i = 0; i < ds.size(); ++i) {
        std::vector<Inst>& side = left_side ? ds[i].left : ds[i].right;
        int prev = w;
        bool ok = true;
        for (std::size_t k = 0; k < side.size() && ok; ++k) {
          Inst& c = side[k];
          const std::uint32_t con = c.c >> 1;
          const bool shallow = k + 1 == side.size();
          const int reach = g_.reach(con);
          const std::uint32_t upper = g_.cons[con].upper;
          int found = -1;
          if (left_side) {
            for (int v = std::min(c.nearest, prev - 1); v >= std::max(0, w - reach) && found < 0; --v) {
              const auto it = other[static_cast<std::size_t>(v)].find(upper);
              if (it == other[static_cast<std::size_t>(v)].end()) continue;
              for (const Mark& m : it->second) {
                if ((shallow || m.shallow) && m.nearest <= w && w - v <= g_.reach(m.con) && g_.join(m.con, con)) {
                  found = v;
                  break;
                }
              }
            }
            if (found >= 0 && found < c.nearest) {
              c.nearest = found;
              changed = true;
            }
          } else {
            for (int v = std::max(c.nearest, prev + 1); v <= std::min(words_ - 1, w + reach) && found < 0; ++v) {
              const auto it = other[static_cast<std::size_t>(v)].find(upper);
              if (it == other[static_cast<std::size_t>(v)].end()) continue;
              for (const Mark& m : it->second) {
                if ((shallow || m.shallow) && m.nearest >= w && v - w <= g_.reach(m.con) && g_.join(con, m.con)) {
                  found = v;
                  break;
                }
              }
            }
            if (found >= 0 && found > c.nearest) {
              c.nearest = found;
              changed = true;
            }
          }
          ok = found >= 0;
          prev = found;
        }
        if (!ok) {
          changed = true;
          continue;
        }
        if (keep != i) ds[keep] = std::move(ds[i]);
        ++keep;
      }
      ds.resize(keep);
    }
    return changed;
  }

  // The rules of the knowledge file that a link needs another (the link grammar's pruning by post-processing): a
  // rule whose needed links no two connectors left could make, one pointing right and one left, bars the disjuncts
  // with a connector of its trigger. A trigger with a '*' is barred only when no connector it could join has a letter
  // where the '*' is (the link it makes is then surely of the trigger). True when a disjunct was dropped.
  bool rule_pass() {
    if (g_.rules.empty()) return false;
    std::vector<std::uint64_t> plus(stride_, 0), minus(stride_, 0);
    const auto set = [](std::vector<std::uint64_t>& bits, std::uint32_t c) { bits[c / 64] |= std::uint64_t{1} << (c % 64); };
    const auto has = [](const std::vector<std::uint64_t>& bits, std::uint32_t c) { return ((bits[c / 64] >> (c % 64)) & 1U) != 0; };
    for (int w = 0; w < words_; ++w) {
      for (const Live& d : live_[static_cast<std::size_t>(w)]) {
        for (const Inst& c : d.left) set(minus, c.c >> 1);
        for (const Inst& c : d.right) set(plus, c.c >> 1);
      }
    }
    std::vector<std::uint64_t> barred(stride_, 0);
    bool any = false;
    for (std::size_t r = 0; r < g_.rules.size(); ++r) {
      bool triggered = false;
      for (std::size_t k = 0; k < stride_ && !triggered; ++k) triggered = (g_.rule_triggers[r][k] & (plus[k] | minus[k])) != 0;
      if (!triggered) continue;
      bool met = false;
      for (const auto& [a, b] : g_.rule_pairs[r]) {
        if (has(plus, a) && has(minus, b)) {
          met = true;
          break;
        }
      }
      if (met) continue;
      const std::string& selector = g_.rules[r].trigger;
      const bool wild = selector.find('*') != std::string::npos;
      for (std::uint32_t c = 0; c < g_.cons.size(); ++c) {
        if (!has(g_.rule_triggers[r], c) || !(has(plus, c) || has(minus, c))) continue;
        if (wild) {
          // The connectors it could join, pointing the other way.
          bool unsure = false;
          for (std::uint32_t x = 0; x < g_.cons.size() && !unsure; ++x) {
            if (!((has(plus, c) && has(minus, x)) || (has(minus, c) && has(plus, x)))) continue;
            if (!g_.join(c, x)) continue;
            std::string_view name = g_.cons[x].name;
            if (!name.empty() && is_lower(name[0])) name.remove_prefix(1);
            for (std::size_t i = 0; i < selector.size() && !unsure; ++i) unsure = selector[i] == '*' && i < name.size() && name[i] != '*';
          }
          if (unsure) continue;
        }
        set(barred, c);
        any = true;
      }
    }
    if (!any) return false;
    const auto bad = [&](const Inst& c) { return has(barred, c.c >> 1); };
    bool dropped = false;
    for (int w = 0; w < words_; ++w) {
      std::vector<Live>& ds = live_[static_cast<std::size_t>(w)];
      const std::size_t before = ds.size();
      ds.erase(std::remove_if(ds.begin(), ds.end(), [&](const Live& d) {
                 return std::any_of(d.left.begin(), d.left.end(), bad) || std::any_of(d.right.begin(), d.right.end(), bad);
               }),
               ds.end());
      dropped = dropped || ds.size() != before;
    }
    return dropped;
  }

  // Power pruning until nothing changes, then the rules once, then power pruning again.
  void prune() {
    const auto power = [&]() {
      for (int round = 0; round < 64; ++round) {
        bool changed = power_pass(true);
        changed = power_pass(false) || changed;
        if (!changed) break;
      }
    };
    power();
    if (rule_pass()) power();
  }

  std::uint32_t intern(const Inst& c, std::uint32_t next) {
    const std::uint64_t k = (static_cast<std::uint64_t>(c.c) << 40) ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.nearest)) << 24) ^ next;
    const auto range = interned_.equal_range(k);
    for (auto it = range.first; it != range.second; ++it) {
      const ListNode& n = lists_[it->second];
      if (n.con == (c.c >> 1) && n.multi == ((c.c & 1U) != 0) && n.nearest == c.nearest && n.next == next) return it->second;
    }
    ListNode n;
    n.con = c.c >> 1;
    n.multi = (c.c & 1U) != 0;
    n.next = next;
    n.upper = g_.cons[n.con].upper;
    n.reach = g_.reach(n.con);
    n.nearest = c.nearest;
    const std::uint32_t id = static_cast<std::uint32_t>(lists_.size());
    if (id >= (1U << 20)) throw TooMuch{};
    lists_.push_back(n);
    interned_.emplace(k, id);
    return id;
  }

  // The disjuncts as lists of connectors, farthest first, and for each word those that link left (by the upper-case
  // part of their farthest left connector), those that link right (likewise) and those that link nothing to the left.
  void index() {
    const std::size_t uppers = g_.uppers.size();
    by_left_.assign(static_cast<std::size_t>(words_), std::vector<std::vector<std::uint32_t>>(uppers));
    by_right_.assign(static_cast<std::size_t>(words_), std::vector<std::vector<std::uint32_t>>(uppers));
    starts_.assign(static_cast<std::size_t>(words_), {});
    for (int w = 0; w < words_; ++w) {
      std::vector<Disjunct>& out = dis_[static_cast<std::size_t>(w)];
      for (const Live& l : live_[static_cast<std::size_t>(w)]) {
        Disjunct d;
        d.cost = l.cost;
        d.entry = l.entry;
        for (const Inst& c : l.left) d.left = intern(c, d.left);
        for (const Inst& c : l.right) d.right = intern(c, d.right);
        const std::uint32_t id = static_cast<std::uint32_t>(out.size());
        out.push_back(d);
        if (d.left != 0) by_left_[static_cast<std::size_t>(w)][lists_[d.left].upper].push_back(id);
        if (d.right != 0) by_right_[static_cast<std::size_t>(w)][lists_[d.right].upper].push_back(id);
        if (d.left == 0) starts_[static_cast<std::size_t>(w)].push_back(id);
      }
    }
    live_.clear();
  }

  static std::uint64_t key(const Region& r) {
    return static_cast<std::uint64_t>(r.L) | (static_cast<std::uint64_t>(r.R) << 8) | (static_cast<std::uint64_t>(r.n) << 16) |
           (static_cast<std::uint64_t>(r.le) << 24) | (static_cast<std::uint64_t>(r.re) << 44);
  }

  bool leaf(const Region& r) const { return r.R == r.L + 1 || (r.le == 0 && r.re == 0); }

  /// Calls `f` for each way of linking a region: the word W that the farthest remaining connector of L (or else of R)
  /// links to, its disjunct, whether it links to L, and the regions left of W and right of W that each way leads to
  /// (several when a connector that may link more than once does), the right ones marked when W links to R too.
  template <class F>
  void terms(const Region& s, F&& f) {
    const int L = s.L, R = s.R, n = s.n;
    Region lefts[4], rights[5];
    bool both[5];
    const auto pairs = [&](int a, int b, std::uint32_t x, std::uint32_t y, int nn, Region* out, bool mark, bool* marks, int at) {
      const ListNode& X = lists_[x];
      const ListNode& Y = lists_[y];
      int k = at;
      const std::uint32_t xs[2] = {X.next, x};
      const std::uint32_t ys[2] = {Y.next, y};
      for (int i = 0; i < (X.multi ? 2 : 1); ++i) {
        for (int j = 0; j < (Y.multi ? 2 : 1); ++j) {
          out[k] = Region{a, b, xs[i], ys[j], nn};
          if (marks != nullptr) marks[k] = mark;
          ++k;
        }
      }
      return k;
    };
    if (s.le != 0) {
      const ListNode& A = lists_[s.le];
      const int far = std::min(R - 1, L + A.reach);
      for (int W = std::max(L + 1, A.nearest); W <= far; ++W) {
        for (const std::uint32_t di : by_left_[static_cast<std::size_t>(W)][A.upper]) {
          const Disjunct& d = dis_[static_cast<std::size_t>(W)][di];
          const ListNode& B = lists_[d.left];
          if (B.nearest < L || W - L > B.reach || !g_.join(A.con, B.con)) continue;
          bool linkR = false;
          if (s.re != 0 && d.right != 0) {
            const ListNode& C = lists_[d.right];
            const ListNode& E = lists_[s.re];
            linkR = C.nearest <= R && E.nearest >= W && R - W <= C.reach && R - W <= E.reach && g_.join(C.con, E.con);
          }
          for (int nL = 0; nL <= std::min(n, W - L - 1); ++nL) {
            const int nR = n - nL;
            if (nR > R - W - 1) continue;
            const int nl = pairs(L, W, s.le, d.left, nL, lefts, false, nullptr, 0);
            rights[0] = Region{W, R, d.right, s.re, nR};
            both[0] = false;
            int nr = 1;
            if (linkR) nr = pairs(W, R, d.right, s.re, nR, rights, true, both, 1);
            f(W, d, true, lefts, nl, rights, both, nr);
          }
        }
      }
    } else if (s.re != 0) {
      const ListNode& E = lists_[s.re];
      for (int W = std::max(L + 1, R - E.reach); W <= std::min(R - 1, E.nearest); ++W) {
        for (const std::uint32_t di : by_right_[static_cast<std::size_t>(W)][E.upper]) {
          const Disjunct& d = dis_[static_cast<std::size_t>(W)][di];
          const ListNode& C = lists_[d.right];
          if (C.nearest > R || R - W > C.reach || !g_.join(C.con, E.con)) continue;
          for (int nL = 0; nL <= std::min(n, W - L - 1); ++nL) {
            const int nR = n - nL;
            if (nR > R - W - 1) continue;
            lefts[0] = Region{L, W, 0, d.left, nL};
            const int nr = pairs(W, R, d.right, s.re, nR, rights, true, both, 0);
            f(W, d, false, lefts, 1, rights, both, nr);
          }
        }
      }
    }
  }

  Value count(const Region& s) {
    if (s.n < 0) return kZero;
    if (s.R == s.L + 1) return (s.le == 0 && s.re == 0 && s.n == 0) ? kOne : kZero;
    if (s.le == 0 && s.re == 0) return s.n == s.R - s.L - 1 ? kOne : kZero;
    if (s.n > s.R - s.L - 1) return kZero;
    const std::uint64_t k = key(s);
    if (const Value* v = memo_.find(k)) return *v;
    Value total;
    terms(s, [&](int, const Disjunct& d, bool, const Region* lefts, int nl, const Region* rights, const bool*, int nr) {
      Value A;
      for (int i = 0; i < nl; ++i) A = plus(A, count(lefts[i]));
      if (A.count == 0) return;
      Value B;
      for (int j = 0; j < nr; ++j) B = plus(B, count(rights[j]));
      total = plus(total, times(Value{d.cost, 1.0}, times(A, B)));
    });
    if (memo_.size() >= max_work_) throw TooMuch{};
    memo_.put(k, total);
    return total;
  }

  Value top(int n) {
    Value total;
    for (int F = 0; F <= std::min(n, words_ - 1); ++F) {
      for (const std::uint32_t d : starts_[static_cast<std::size_t>(F)]) {
        const Disjunct& dj = dis_[static_cast<std::size_t>(F)][d];
        total = plus(total, times(Value{dj.cost, 1.0}, count(Region{F, words_, dj.right, 0, n - F})));
      }
    }
    return total;
  }

  static constexpr std::size_t kMostDrafts = 1U << 20;

  const GrammarParts& g_;
  std::size_t max_work_;
  std::vector<std::vector<std::uint32_t>> entries_;
  // What each link name the sentence's linkages have is to the checks of a whole linkage, worked out once.
  std::unordered_map<std::string, LabelFacts> facts_;
  int words_ = 0;
  std::size_t stride_ = 0;
  std::vector<std::uint64_t> plus_, minus_;
  std::vector<std::vector<Live>> live_;
  std::vector<std::vector<Disjunct>> dis_;
  std::vector<ListNode> lists_;
  std::unordered_multimap<std::uint64_t, std::uint32_t> interned_;
  std::vector<std::vector<std::vector<std::uint32_t>>> by_left_, by_right_;
  std::vector<std::vector<std::uint32_t>> starts_;
  Memo memo_;
  // The linkages one by one, cheapest first (lazy k-best enumeration, over the count table): each region not a
  // leaf is a node; each way to link it (a word W, its disjunct, and one region on each side) an edge; a derivation of
  // a node is an edge and which derivation of each region it leads to, found cheapest first as they are asked for.
  static constexpr std::uint32_t kNoEntry = std::numeric_limits<std::uint32_t>::max();
  struct Edge {
    float cost = 0;
    int word = 0;
    std::uint32_t entry = 0;
    Region tail[2];
    int tails = 0;
    int links = 0;
    int a[2] = {0, 0}, b[2] = {0, 0};
    std::uint32_t ca[2] = {0, 0}, cb[2] = {0, 0};
  };
  struct Deriv {
    float cost = 0;
    std::uint32_t edge = 0;
    std::uint32_t j[2] = {0, 0};
  };
  struct Later {
    bool operator()(const Deriv& x, const Deriv& y) const {
      if (x.cost != y.cost) return x.cost > y.cost;
      return std::tie(x.edge, x.j[0], x.j[1]) > std::tie(y.edge, y.j[0], y.j[1]);
    }
  };
  /// A region's ways to be linked, and its derivations found so far.
  struct Way {
    std::vector<Edge> edges;
    std::vector<Deriv> found;
    std::priority_queue<Deriv, std::vector<Deriv>, Later> next;
    std::unordered_set<std::uint64_t> seen;
    bool started = false;
    bool grown = true;  ///< whether the derivations after the last one found are among `next`
  };
  struct Linkage {
    std::vector<std::uint32_t> entry;  ///< each word's entry, kNoEntry for a null word
    std::vector<std::tuple<int, int, std::uint32_t, std::uint32_t>> links;
  };
  Way root_;
  std::unordered_map<std::uint64_t, Way> ways_;

  Way& way(const Region& r) {
    Way& v = ways_[key(r)];
    if (!v.started) {
      terms(r, [&](int W, const Disjunct& d, bool linkL, const Region* lefts, int nl, const Region* rights, const bool* both, int nr) {
        for (int i = 0; i < nl; ++i) {
          if (count(lefts[i]).count == 0) continue;
          for (int j = 0; j < nr; ++j) {
            if (count(rights[j]).count == 0) continue;
            Edge e;
            e.cost = d.cost;
            e.word = W;
            e.entry = d.entry;
            e.tail[0] = lefts[i];
            e.tail[1] = rights[j];
            e.tails = 2;
            if (linkL) {
              e.a[e.links] = r.L;
              e.b[e.links] = W;
              e.ca[e.links] = lists_[r.le].con;
              e.cb[e.links] = lists_[d.left].con;
              ++e.links;
            }
            if (both[j]) {
              e.a[e.links] = W;
              e.b[e.links] = r.R;
              e.ca[e.links] = lists_[d.right].con;
              e.cb[e.links] = lists_[r.re].con;
              ++e.links;
            }
            v.edges.push_back(e);
          }
        }
      });
      start(v);
    }
    return v;
  }
  void start(Way& v) {
    v.started = true;
    for (std::uint32_t e = 0; e < v.edges.size(); ++e) {
      const Edge& x = v.edges[e];
      Deriv d;
      d.edge = e;
      d.cost = x.cost;
      for (int i = 0; i < x.tails; ++i) d.cost += count(x.tail[i]).cost;
      v.seen.insert(pack(d));
      v.next.push(d);
    }
  }
  static std::uint64_t pack(const Deriv& d) {
    if (d.edge >= (1U << 24) || d.j[0] >= (1U << 20) || d.j[1] >= (1U << 20)) throw TooMuch{};
    return (std::uint64_t{d.edge} << 40) | (std::uint64_t{d.j[0]} << 20) | d.j[1];
  }
  /// The cost of a region's k-th cheapest derivation; false when it has fewer.
  bool nth(const Region& r, std::uint32_t k, float& cost) {
    if (leaf(r)) {
      cost = 0;
      return k == 0 && count(r).count > 0;
    }
    if (k == 0) {
      const Value v = count(r);
      cost = v.cost;
      return v.count > 0;
    }
    Way& v = way(r);
    if (!get(v, k)) return false;
    cost = v.found[k].cost;
    return true;
  }
  /// Finds a node's derivations up to the k-th; false when it has fewer.
  bool get(Way& v, std::size_t k) {
    while (v.found.size() <= k) {
      if (!v.grown) {
        v.grown = true;
        const Deriv last = v.found.back();
        const Edge& x = v.edges[last.edge];
        for (int i = 0; i < x.tails; ++i) {
          Deriv d = last;
          ++d.j[i];
          float c = 0;
          if (!nth(x.tail[i], d.j[i], c)) continue;
          d.cost = x.cost;
          for (int t = 0; t < x.tails; ++t) {
            float ct = 0;
            if (t == i) {
              ct = c;
            } else {
              nth(x.tail[t], d.j[t], ct);
            }
            d.cost += ct;
          }
          if (v.seen.insert(pack(d)).second) v.next.push(d);
        }
      }
      if (v.next.empty()) return false;
      v.found.push_back(v.next.top());
      v.next.pop();
      v.grown = false;
      if (v.found.size() + v.next.size() > max_work_) throw TooMuch{};
    }
    return true;
  }
  void collect(Way& v, std::size_t k, Linkage& out) {
    const Deriv d = v.found[k];
    const Edge x = v.edges[d.edge];
    out.entry[static_cast<std::size_t>(x.word)] = x.entry;
    for (int i = 0; i < x.links; ++i) out.links.emplace_back(x.a[i], x.b[i], x.ca[i], x.cb[i]);
    for (int i = 0; i < x.tails; ++i) {
      if (leaf(x.tail[i])) continue;
      Way& t = way(x.tail[i]);
      get(t, d.j[i]);
      collect(t, d.j[i], out);
    }
  }
};

}  // namespace

namespace {

/// The sentences of a text as the grammar's tokens: a line ends a sentence, and so does a token that ends one (with the
/// closing marks after it) when what follows may begin one.
std::vector<std::vector<Tok>> sentences_of(const GrammarParts& g, std::string_view text) {
  std::vector<std::vector<Tok>> found;
  // Is a token a word the grammar reads as it is (no punctuation to split off)?
  const auto known = [&](const std::string& t) {
    if (g.find(t) != nullptr) return true;
    if (!t.empty() && is_upper(t[0]) && g.find(lower_ascii(t)) != nullptr) return true;
    return g.word_class(t) != nullptr;
  };

  // The tokens of one run of characters without spaces.
  const auto split = [&](std::string_view chunk, std::size_t base, std::vector<Tok>& toks) {
    // Punctuation in the middle of the run splits it.
    std::vector<Tok> pieces;
    std::size_t from = 0;
    const std::string whole(chunk);
    if (!known(whole)) {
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
        if (cut > from) pieces.push_back(Tok{std::string(chunk.substr(from, cut - from)), base + from, base + cut});
        pieces.push_back(Tok{std::string(chunk.substr(cut, len)), base + cut, base + cut + len});
        from = cut + len;
        i = from + 1;
      }
    }
    if (from < chunk.size()) pieces.push_back(Tok{std::string(chunk.substr(from)), base + from, base + chunk.size()});
    // Regex splitters: the capture group, inside the piece, is a token of its own.
    for (std::size_t m = 0; m < g.mpunc.size(); ++m) {
      if (g.mpunc[m].group < 0) continue;
      std::vector<Tok> next;
      for (const Tok& p : pieces) {
        Tok rest = p;
        while (!known(rest.text)) {
          std::smatch mt;
          if (!std::regex_search(rest.text, mt, g.mpunc_patterns[m])) break;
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
            front.push_back(Tok{a, w.start, w.start + a.size()});
            w = Tok{w.text.substr(a.size()), w.start + a.size(), w.end};
            cut = true;
            break;
          }
        }
        if (cut) continue;
        for (const std::vector<std::string>* list : {&g.rpunc, &g.suffixes}) {
          for (const std::string& a : *list) {
            if (w.text.size() > a.size() && ends_with(w.text, a)) {
              back.insert(back.begin(), Tok{a, w.end - a.size(), w.end});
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
            front.push_back(Tok{a, w.start, w.start + a.size()});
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

/// A sentence's words and the dictionary's entries for each, walls included. A capitalized word is read as its
/// lower-case word too where it may be capitalized by convention: first in the sentence, or after a colon, a full stop,
/// a question or exclamation mark, an ellipsis, a bullet or a quotation mark. Not in the dictionary, it is read by its
/// class (a regex) where it may not be capitalized by convention, or where its lower-case word is one that may name
/// something (a common entity) or its class marks a name.
void words_of(const GrammarParts& g, const std::vector<Tok>& toks, std::vector<Word>& words, std::vector<std::vector<std::uint32_t>>& entries) {
  const std::size_t start = toks.front().start;
  const std::size_t end = toks.back().end;
  if (!g.left_wall.empty()) {
    words.push_back(Word{"LEFT-WALL", start, start, {}, {}, 0, false});
    entries.push_back(g.left_wall);
  }
  const std::string* before = nullptr;
  for (const Tok& t : toks) {
    Word w{t.text, t.start, t.end, {}, {}, 0, false};
    std::vector<std::uint32_t> es;
    const auto* known = g.find(t.text);
    if (known != nullptr) es = *known;
    const bool capital = !t.text.empty() && is_upper(t.text[0]);
    const auto in = [&](const std::vector<std::string>& set) { return std::find(set.begin(), set.end(), *before) != set.end(); };
    const bool conventional = before == nullptr || *before == ":" || *before == "." || *before == "..." || *before == "\u2026" ||
                              *before == "?" || *before == "!" || *before == "\uff1f" || *before == "\uff01" || in(g.bullets) || in(g.quotes);
    bool lower = false;
    if (capital && conventional) {
      const std::string lc = lower_ascii(t.text);
      if (const auto* e = g.find(lc)) {
        lower = true;
        bool common = false;
        for (const std::uint32_t x : *e) common = common || g.common_entity[x];
        es.insert(es.end(), e->begin(), e->end());
        if (known == nullptr) {
          if (const auto* c = g.word_class(t.text)) {
            bool named = false;
            for (const std::uint32_t x : *c) named = named || g.entity[x];
            if (common || named) es.insert(es.end(), c->begin(), c->end());
          }
        }
      }
    }
    if (known == nullptr && !lower) {
      if (const auto* e = g.word_class(t.text)) {
        es = *e;
        w.guessed = true;
      }
    }
    if (es.empty()) {
      es = g.unknown;
      w.guessed = true;
    }
    before = &t.text;
    std::sort(es.begin(), es.end());
    es.erase(std::unique(es.begin(), es.end()), es.end());
    words.push_back(std::move(w));
    entries.push_back(std::move(es));
  }
  if (!g.right_wall.empty()) {
    words.push_back(Word{"RIGHT-WALL", end, end, {}, {}, 0, false});
    entries.push_back(g.right_wall);
  }
}

}  // namespace

std::vector<std::vector<LinkToken>> Grammar::sentences(std::string_view text) const {
  std::vector<std::vector<LinkToken>> out;
  for (const std::vector<Tok>& toks : sentences_of(*p_, text)) {
    std::vector<LinkToken> s;
    s.reserve(toks.size());
    for (const Tok& t : toks) s.push_back(LinkToken{t.text, t.start, t.end});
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

Prepared Grammar::prepare(const std::vector<LinkToken>& tokens) const {
  Prepared out;
  if (tokens.empty()) return out;
  std::vector<Tok> toks;
  toks.reserve(tokens.size());
  for (const LinkToken& t : tokens) toks.push_back(Tok{t.form, t.start, t.end});
  out.start = toks.front().start;
  out.end = toks.back().end;
  std::vector<std::vector<std::uint32_t>> entries;
  words_of(*p_, toks, out.words, entries);
  try {
    Parse p(*p_, std::move(entries), Options{}.max_work);
    p.prepare();
    p.export_to(out);
  } catch (const TooMuch&) {
    out.fits = false;
    out.connectors.clear();
    out.lists.assign(1, Prepared::List{});
    out.disjuncts.clear();
    out.entries.clear();
  }
  if (out.lists.empty()) out.lists.assign(1, Prepared::List{});
  return out;
}

std::vector<Reading> Grammar::read_sets(std::string_view text, const Options& options) const {
  const GrammarParts& g = *p_;
  const auto cuts_after = [](const std::string& t) { return t == "," || t == ";" || t == ":" || t == "--" || t == "\xE2\x80\x94"; };
  // Reads a part's tokens with sets; one that takes more than `max_work` is cut in two after the punctuation nearest its
  // middle, and each half read the same way (one with nothing to cut after is added with every word left out).
  const std::function<void(const std::vector<Tok>&, bool, std::vector<Reading>&)> part = [&](const std::vector<Tok>& toks, bool whole,
                                                                                            std::vector<Reading>& into) {
    Reading r;
    r.start = toks.front().start;
    r.end = toks.back().end;
    r.whole = whole;
    std::vector<Word> words;
    std::vector<std::vector<std::uint32_t>> entries;
    words_of(g, toks, words, entries);
    for (const Word& w : words) r.words.push_back(ReadWord{w.form, w.start, w.end, {}, w.guessed});
    try {
      Parse p(g, std::move(entries), options.max_work);
      p.prepare();
      if (!p.read_sets(r)) {
        for (int i = 0; i < static_cast<int>(r.words.size()); ++i) r.left_out.push_back(i);
      }
      into.push_back(std::move(r));
      return;
    } catch (const TooMuch&) {
    }
    std::size_t cut = 0;
    for (std::size_t k = 1; k < toks.size(); ++k) {
      const auto off = [&](std::size_t x) { return x > toks.size() / 2 ? x - toks.size() / 2 : toks.size() / 2 - x; };
      if (cuts_after(toks[k - 1].text) && (cut == 0 || off(k) < off(cut))) cut = k;
    }
    if (cut == 0) {
      r.whole = false;
      r.links.clear();
      r.left_out.clear();
      for (ReadWord& w : r.words) w.entries.clear();
      for (int i = 0; i < static_cast<int>(r.words.size()); ++i) r.left_out.push_back(i);
      into.push_back(std::move(r));
      return;
    }
    part(std::vector<Tok>(toks.begin(), toks.begin() + static_cast<long>(cut)), false, into);
    part(std::vector<Tok>(toks.begin() + static_cast<long>(cut), toks.end()), false, into);
  };
  // The parts: each sentence, or, longer than `max_words`, its pieces cut after punctuation.
  struct Piece {
    std::vector<Tok> toks;
    bool whole;
  };
  std::vector<Piece> pieces;
  const std::size_t most = std::min<std::size_t>(std::max<std::size_t>(options.max_words, 4), 254) - 2;
  for (std::vector<Tok>& toks : sentences_of(g, text)) {
    if (toks.empty()) continue;
    std::size_t from = 0;
    while (from < toks.size()) {
      std::size_t to = std::min(toks.size(), from + most);
      if (to < toks.size()) {
        for (std::size_t k = to; k > from + most / 2; --k) {
          if (cuts_after(toks[k - 1].text)) {
            to = k;
            break;
          }
        }
      }
      pieces.push_back(Piece{std::vector<Tok>(toks.begin() + static_cast<long>(from), toks.begin() + static_cast<long>(to)), from == 0 && to == toks.size()});
      from = to;
    }
  }
  // Read on every core: each thread takes the next piece by an atomic counter; each piece's readings go in its own slot.
  std::vector<std::vector<Reading>> slots(pieces.size());
  std::atomic<std::size_t> next{0};
  const auto work = [&] {
    for (std::size_t i = next.fetch_add(1, std::memory_order_relaxed); i < pieces.size(); i = next.fetch_add(1, std::memory_order_relaxed)) {
      part(pieces[i].toks, pieces[i].whole, slots[i]);
    }
  };
  std::size_t threads = options.threads != 0 ? options.threads : std::max(1U, std::thread::hardware_concurrency());
  threads = std::min(threads, pieces.size());
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
  threads = std::min<std::size_t>(threads, 1);
#endif
  if (threads <= 1) {
    work();
  } else {
    std::vector<std::thread> pool;
    for (std::size_t t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (std::thread& t : pool) t.join();
  }
  std::vector<Reading> out;
  for (std::vector<Reading>& s : slots) {
    for (Reading& r : s) out.push_back(std::move(r));
  }
  return out;
}

std::vector<Sentence> Grammar::read(std::string_view text, const Options& options) const {
  const GrammarParts& g = *p_;
  std::vector<Sentence> out;

  // Reads a sentence's tokens. When no linkage leaves at most `max_nulls` words unlinked, the sentence is added unread
  // (every word null) if `must`, and otherwise not added: false is returned.
  const auto read_sentence = [&](const std::vector<Tok>& toks, bool whole, bool must) {
    Sentence s;
    s.start = toks.front().start;
    s.end = toks.back().end;
    s.whole = whole;
    std::vector<std::vector<std::uint32_t>> entries;
    words_of(g, toks, s.words, entries);
    try {
      Parse p(g, std::move(entries), options.max_work);
      p.prepare();
      // The fewest null words with which some linkage passes the checks of a whole linkage (each count tried with
      // its cheapest linkages, `tries` of them at most); when none passes, the fewest with which there is a linkage.
      const int most = static_cast<int>(std::min<std::size_t>(options.max_nulls, 255));
      int nulls = -1;
      p.solve(nulls, 0, most);
      if (nulls >= 0) {
        const int least = nulls;
        bool kept = false;
        for (int n = least; n >= 0; p.solve(n, n + 1, most)) {
          if ((kept = p.keep(n, options.tries, s, false))) break;
        }
        if (!kept) p.keep(least, options.tries, s, true);
      } else {
        if (!must) return false;
        s.nulls = static_cast<int>(s.words.size());
      }
    } catch (const TooMuch&) {
      if (!must) return false;
      s.whole = false;
      s.nulls = static_cast<int>(s.words.size());
      s.links.clear();
      for (Word& w : s.words) {
        w.entries.clear();
        w.shares.clear();
        w.linked = 0;
      }
    }
    out.push_back(std::move(s));
    return true;
  };

  // A sentence's tokens, read at once or, when there are more than the most a sentence may have, in parts cut after
  // punctuation. A sentence or part that needs more than `max_nulls` unlinked words is cut in two after the punctuation
  // nearest its middle, and each half is read the same way; one with no punctuation to cut after is left unread.
  const std::size_t most = std::max<std::size_t>(options.max_words, 4) - 2;
  const auto cuts_after = [](const std::string& t) { return t == "," || t == ";" || t == ":" || t == "--" || t == "\xE2\x80\x94"; };
  const std::function<void(const std::vector<Tok>&, bool)> part = [&](const std::vector<Tok>& toks, bool whole) {
    if (read_sentence(toks, whole, false)) return;
    std::size_t cut = 0;
    for (std::size_t k = 1; k < toks.size(); ++k) {
      const auto off = [&](std::size_t x) { return x > toks.size() / 2 ? x - toks.size() / 2 : toks.size() / 2 - x; };
      if (cuts_after(toks[k - 1].text) && (cut == 0 || off(k) < off(cut))) cut = k;
    }
    if (cut == 0) {
      read_sentence(toks, whole, true);
      return;
    }
    part(std::vector<Tok>(toks.begin(), toks.begin() + static_cast<long>(cut)), false);
    part(std::vector<Tok>(toks.begin() + static_cast<long>(cut), toks.end()), false);
  };
  const auto sentence = [&](std::vector<Tok>& toks) {
    if (toks.empty()) return;
    if (toks.size() <= most) {
      part(toks, true);
      return;
    }
    std::size_t from = 0;
    while (from < toks.size()) {
      std::size_t to = std::min(toks.size(), from + most);
      if (to < toks.size()) {
        for (std::size_t k = to; k > from + most / 2; --k) {
          if (cuts_after(toks[k - 1].text)) {
            to = k;
            break;
          }
        }
      }
      part(std::vector<Tok>(toks.begin() + static_cast<long>(from), toks.begin() + static_cast<long>(to)), false);
      from = to;
    }
  };

  for (std::vector<Tok>& toks : sentences_of(g, text)) sentence(toks);
  return out;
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

std::string pack_readings(const std::vector<Reading>& readings) {
  Writer w;
  w.var(readings.size());
  for (const Reading& r : readings) {
    w.integer(static_cast<std::int64_t>(r.start));
    w.integer(static_cast<std::int64_t>(r.end));
    w.var(r.words.size());
    for (const ReadWord& x : r.words) {
      w.text(x.form);
      w.integer(static_cast<std::int64_t>(x.start));
      w.integer(static_cast<std::int64_t>(x.end));
      w.var(x.entries.size());
      for (const std::string& e : x.entries) w.text(e);
      w.u8(x.guessed ? 1 : 0);
    }
    w.var(r.links.size());
    for (const ReadLink& l : r.links) {
      w.integer(l.left);
      w.integer(l.right);
      w.text(l.label);
      w.integer(l.head);
      w.u8(l.sure ? 1 : 0);
    }
    w.var(r.left_out.size());
    for (const int i : r.left_out) w.integer(i);
    w.u8(r.passes ? 1 : 0);
    w.u8(r.checked ? 1 : 0);
    w.u8(r.whole ? 1 : 0);
  }
  return w.out;
}

std::string Grammar::class_of(const std::string& word) const {
  const GrammarParts& g = *p_;
  for (std::size_t i = 0; i < g.classes.size(); ++i) {
    bool hit = false, barred = false;
    for (std::size_t k = 0; k < g.classes[i].patterns.size(); ++k) {
      if (!std::regex_search(word, g.class_patterns[i][k])) continue;
      if (g.classes[i].patterns[k].negated) {
        barred = true;
      } else {
        hit = true;
      }
    }
    if (hit && !barred && g.find(g.classes[i].name) != nullptr) return g.classes[i].name;
  }
  return {};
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
  w.var(g.classes.size());
  for (const WordClass& k : g.classes) w.text(k.name);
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
  w.integer(g.short_length);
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
  // The rules that a link needs another: the trigger as written, the connectors it names, and the pairs of connectors
  // (the left word's, the right word's) that make a link it needs.
  w.var(g.rules.size());
  for (std::size_t r = 0; r < g.rules.size(); ++r) {
    w.text(g.rules[r].trigger);
    std::vector<std::int64_t> trig;
    for (std::size_t c = 0; c < g.cons.size(); ++c) {
      if ((g.rule_triggers[r][c / 64] >> (c % 64)) & 1U) trig.push_back(static_cast<std::int64_t>(c));
    }
    w.var(trig.size());
    for (const std::int64_t c : trig) w.integer(c);
    w.var(g.rule_pairs[r].size() * 2);
    for (const auto& [a, b] : g.rule_pairs[r]) {
      w.integer(static_cast<std::int64_t>(a));
      w.integer(static_cast<std::int64_t>(b));
    }
  }
  return w.out;
}

std::string pack_prepared(const Prepared& p) {
  Writer w;
  w.integer(static_cast<std::int64_t>(p.start));
  w.integer(static_cast<std::int64_t>(p.end));
  w.var(p.words.size());
  for (const Word& x : p.words) {
    w.text(x.form);
    w.integer(static_cast<std::int64_t>(x.start));
    w.integer(static_cast<std::int64_t>(x.end));
    w.u8(x.guessed ? 1 : 0);
  }
  w.var(p.connectors.size());
  for (const Prepared::Connector& c : p.connectors) {
    w.text(c.upper);
    w.text(c.lower);
    w.text(c.head == 0 ? std::string() : std::string(1, c.head));
  }
  w.var(p.lists.size());
  for (const Prepared::List& l : p.lists) {
    w.integer(l.con);
    w.integer(l.next);
    w.u8(l.multi ? 1 : 0);
    w.integer(l.reach);
    w.integer(l.nearest);
  }
  w.var(p.disjuncts.size());
  for (const Prepared::Disjunct& d : p.disjuncts) {
    w.integer(d.word);
    w.integer(d.entry);
    w.integer(d.left);
    w.integer(d.right);
    w.f64(d.cost);
  }
  w.var(p.entries.size());
  for (const std::string& e : p.entries) w.text(e);
  w.u8(p.fits ? 1 : 0);
  return w.out;
}

std::string pack_sentences(const std::vector<Sentence>& sentences) {
  Writer w;
  w.var(sentences.size());
  for (const Sentence& s : sentences) {
    w.integer(static_cast<std::int64_t>(s.start));
    w.integer(static_cast<std::int64_t>(s.end));
    w.var(s.words.size());
    for (const Word& x : s.words) {
      w.text(x.form);
      w.integer(static_cast<std::int64_t>(x.start));
      w.integer(static_cast<std::int64_t>(x.end));
      w.var(x.entries.size());
      for (const std::string& e : x.entries) w.text(e);
      w.var(x.shares.size());
      for (const double d : x.shares) w.f64(d);
      w.f64(x.linked);
      w.u8(x.guessed ? 1 : 0);
    }
    w.var(s.links.size());
    for (const Link& l : s.links) {
      w.integer(l.left);
      w.integer(l.right);
      w.text(l.label);
      w.integer(l.head);
      w.f64(l.share);
    }
    w.integer(s.nulls);
    w.f64(s.cost);
    w.f64(s.linkages);
    w.u8(s.passes ? 1 : 0);
    w.u8(s.whole ? 1 : 0);
  }
  return w.out;
}

}  // namespace conforma::links
