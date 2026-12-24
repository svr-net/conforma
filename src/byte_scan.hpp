// Conforma - patterns looked for in a text byte by byte (used by src/links.cpp).
//
// Regular expressions compiled together into one table of states: a text is read once, one step per byte, and the state
// it ends in says which of the patterns are found in it, however many there are.
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace conforma {

/// What is read of a pattern: literals, `.` (any byte but a line's end), `[...]` with ranges and classes ([:upper:]),
/// `\w \W \d \D \s \S`, `\X` (one character, whatever its bytes in UTF-8), `\xHH`, `\t \n \r \f \v \0`, any other sign
/// after a backslash as itself, `(...)`, `(?:...)`, `|`, `* + ? {n} {n,} {n,m}` (and the same with `?` after, which finds
/// the same texts), `^` and `$` (the text's beginning and end). A pattern is found anywhere in a text, as
/// std::regex_search finds it; letters are those of ASCII.
class ByteScan {
 public:
  ByteScan() = default;

  /// Adds a pattern, the next number being its own. Throws std::invalid_argument when it is not one that is read here.
  void add(std::string_view pattern) {
    Reader r{pattern, 0};
    const Tree t = r.either();
    if (r.at < pattern.size()) throw std::invalid_argument("a `)` that closes nothing");
    const std::int32_t match = node(Kind::kMatch, static_cast<std::int32_t>(patterns_++));
    const std::int32_t first = emit(t, match);
    const std::int32_t loop = node(Kind::kSet, 0);
    nodes_[static_cast<std::size_t>(loop)].set.set();
    const std::int32_t start = node(Kind::kSplit, first);
    nodes_[static_cast<std::size_t>(start)].other = loop;
    nodes_[static_cast<std::size_t>(loop)].next = start;
    starts_.push_back(start);
  }

  /// Makes the table of the patterns added. Their states are those a text can lead to; when they are more than
  /// `most`, std::length_error.
  void build(std::size_t most = 1U << 20) {
    group_bytes();
    table_.clear();
    ends_.clear();
    found_.clear();
    std::map<std::vector<std::int32_t>, std::uint32_t> number;
    std::map<std::vector<std::uint32_t>, std::uint32_t> sets;
    std::vector<std::vector<std::int32_t>> todo;
    mark_.assign(nodes_.size(), 0);
    const auto state = [&](std::vector<std::int32_t> s, bool first) {
      const auto [it, made] = number.emplace(s, static_cast<std::uint32_t>(todo.size()));
      if (!made) return it->second;
      if (todo.size() >= most) throw std::length_error("the patterns need too many states");
      ends_.push_back(set_of(sets, s, first));
      todo.push_back(std::move(s));
      return it->second;
    };
    state(closed(starts_, true, false), true);
    std::vector<std::int32_t> next;
    for (std::size_t at = 0; at < todo.size(); ++at) {
      for (std::size_t c = 0; c < wide_; ++c) {
        next.clear();
        for (const std::int32_t n : todo[at]) {
          const Node& x = nodes_[static_cast<std::size_t>(n)];
          if (x.kind == Kind::kMatch) next.push_back(n);
          if (x.kind == Kind::kSet && x.set[sample_[c]]) next.push_back(x.next);
        }
        const std::uint32_t to = state(closed(next, false, false), false);
        table_.push_back(to);
      }
    }
    states_ = todo.size();
    for (std::uint32_t& to : table_) to *= static_cast<std::uint32_t>(wide_);
  }

  /// Which patterns a text has, as the number of the set of them: `found` lists it.
  std::uint32_t scan(std::string_view text) const {
    std::uint32_t at = 0;
    for (const char c : text) at = table_[at + group_[static_cast<unsigned char>(c)]];
    return ends_[at / wide_];
  }
  const std::vector<std::vector<std::uint32_t>>& found() const { return found_; }
  std::size_t states() const { return states_; }

 private:
  using Set = std::bitset<256>;
  enum class Kind : std::uint8_t { kSet, kSplit, kBegin, kEnd, kMatch };
  struct Node {
    Kind kind = Kind::kSet;
    std::int32_t next = -1;   // kMatch: the pattern's number
    std::int32_t other = -1;  // kSplit: the second way on
    Set set;
  };
  struct Tree {
    enum class Kind : std::uint8_t { kEmpty, kSet, kBegin, kEnd, kAll, kEither, kTimes } kind = Kind::kEmpty;
    Set set;
    std::vector<Tree> parts;
    int least = 0, most = -1;  // kTimes: how often its part comes (most -1: any number)
  };

  struct Reader {
    std::string_view p;
    std::size_t at;
    int deep = 0;

    [[noreturn]] static void bad(const char* what) { throw std::invalid_argument(what); }
    bool more() const { return at < p.size(); }
    bool take(char c) {
      if (!more() || p[at] != c) return false;
      ++at;
      return true;
    }

    Tree either() {
      if (++deep > 200) bad("groups nested too deep");
      Tree t = row();
      if (more() && p[at] == '|') {
        Tree all;
        all.kind = Tree::Kind::kEither;
        all.parts.push_back(std::move(t));
        while (take('|')) all.parts.push_back(row());
        t = std::move(all);
      }
      --deep;
      return t;
    }

    Tree row() {
      Tree t;
      t.kind = Tree::Kind::kAll;
      while (more() && p[at] != '|' && p[at] != ')') t.parts.push_back(times(one()));
      return t;
    }

    Tree times(Tree x) {
      while (more() && (p[at] == '*' || p[at] == '+' || p[at] == '?' || p[at] == '{')) {
        Tree t;
        t.kind = Tree::Kind::kTimes;
        const char c = p[at++];
        if (c == '+') t.least = 1;
        if (c == '?') t.most = 1;
        if (c == '{') {
          t.least = number();
          t.most = t.least;
          if (take(',')) t.most = more() && p[at] == '}' ? -1 : number();
          if (!take('}') || (t.most >= 0 && t.most < t.least)) bad("a `{` that is no count");
        }
        take('?');  // the shortest of what it finds: what is found is the same
        t.parts.push_back(std::move(x));
        x = std::move(t);
      }
      return x;
    }

    int number() {
      const std::size_t from = at;
      int n = 0;
      while (more() && p[at] >= '0' && p[at] <= '9' && n <= 1000) n = n * 10 + (p[at++] - '0');
      if (at == from || n > 1000) bad("a `{` that is no count");
      return n;
    }

    static Tree set_tree(const Set& s) {
      Tree t;
      t.kind = Tree::Kind::kSet;
      t.set = s;
      return t;
    }

    Tree one() {
      const char c = p[at++];
      Tree t;
      switch (c) {
        case '^': t.kind = Tree::Kind::kBegin; return t;
        case '$': t.kind = Tree::Kind::kEnd; return t;
        case '(':
          if (take('?') && !take(':')) bad("a group that looks around itself");
          t = either();
          if (!take(')')) bad("a `(` that is not closed");
          return t;
        case '.': {
          Set s;
          s.set();
          s.reset('\n');
          s.reset('\r');
          return set_tree(s);
        }
        case '[': return set_tree(in_brackets());
        case '\\': return take('X') ? character() : set_tree(after_backslash());
        case '*': case '+': case '?': case '{': bad("a count of nothing");
        default: break;
      }
      Set s;
      s.set(static_cast<unsigned char>(c));
      return set_tree(s);
    }

    /// `\X`: a byte of ASCII, or a first byte of two, three or four and those that follow it.
    static Tree character() {
      const auto bytes = [](int from, int to) {
        Set s;
        for (int b = from; b <= to; ++b) s.set(static_cast<std::size_t>(b));
        return set_tree(s);
      };
      Tree any;
      any.kind = Tree::Kind::kEither;
      any.parts.push_back(bytes(0, 0x7F));
      for (const auto& [from, to] : {std::pair(0xC0, 0xDF), std::pair(0xE0, 0xEF), std::pair(0xF0, 0xF7)}) {
        Tree one;
        one.kind = Tree::Kind::kAll;
        one.parts.push_back(bytes(from, to));
        for (std::size_t more = 0; more < any.parts.size(); ++more) one.parts.push_back(bytes(0x80, 0xBF));
        any.parts.push_back(std::move(one));
      }
      return any;
    }

    static Set named(std::string_view name) {
      Set s;
      for (int b = 0; b < 128; ++b) {
        const bool up = b >= 'A' && b <= 'Z', low = b >= 'a' && b <= 'z', digit = b >= '0' && b <= '9';
        const bool seen = b > 32 && b < 127, space = b == ' ' || (b >= 9 && b <= 13);
        const bool in = name == "upper"    ? up
                        : name == "lower"  ? low
                        : name == "alpha"  ? up || low
                        : name == "digit" || name == "d" ? digit
                        : name == "alnum"  ? up || low || digit
                        : name == "w"      ? up || low || digit || b == '_'
                        : name == "punct"  ? seen && !up && !low && !digit
                        : name == "space" || name == "s" ? space
                        : name == "blank"  ? b == ' ' || b == '\t'
                        : name == "cntrl"  ? b < 32 || b == 127
                        : name == "graph"  ? seen
                        : name == "print"  ? seen || b == ' '
                                           : digit || (b >= 'a' && b <= 'f') || (b >= 'A' && b <= 'F');  // xdigit
        s.set(static_cast<std::size_t>(b), in);
      }
      return s;
    }

    Set after_backslash() {
      if (!more()) bad("a `\\` with nothing after it");
      const char c = p[at++];
      switch (c) {
        case 'w': return named("w");
        case 'W': return ~named("w");
        case 'd': return named("d");
        case 'D': return ~named("d");
        case 's': return named("s");
        case 'S': return ~named("s");
        default: break;
      }
      int b = static_cast<unsigned char>(c);
      if (c == 't') b = '\t';
      else if (c == 'n') b = '\n';
      else if (c == 'r') b = '\r';
      else if (c == 'f') b = '\f';
      else if (c == 'v') b = '\v';
      else if (c == '0') b = 0;
      else if (c == 'x') {
        b = 0;
        for (int k = 0; k < 2; ++k) {
          const char h = more() ? p[at++] : ' ';
          const int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
          if (d < 0) bad("a `\\x` without its two digits");
          b = b * 16 + d;
        }
      } else if (named("w")[static_cast<std::size_t>(b)] && c != '_') {
        bad("a letter or digit after `\\` that means nothing here");
      }
      Set s;
      s.set(static_cast<std::size_t>(b));
      return s;
    }

    Set in_brackets() {
      static constexpr std::array<std::string_view, 12> kNames = {"upper", "lower", "alpha", "digit", "alnum", "punct",
                                                                  "space", "blank", "cntrl", "graph", "print", "xdigit"};
      const bool other = take('^');
      Set s;
      while (true) {
        if (!more()) bad("a `[` that is not closed");
        if (take(']')) break;
        Set x;
        if (p[at] == '[' && at + 1 < p.size() && (p[at + 1] == ':' || p[at + 1] == '.' || p[at + 1] == '=')) {
          const std::size_t end = p.find(":]", at + 2);
          const std::string_view name = end == std::string_view::npos ? std::string_view() : p.substr(at + 2, end - at - 2);
          if (p[at + 1] != ':' || std::find(kNames.begin(), kNames.end(), name) == kNames.end()) bad("a class of bytes with no such name");
          s |= named(name);
          at = end + 2;
          continue;
        }
        if (take('\\')) {
          x = after_backslash();
        } else {
          x.set(static_cast<unsigned char>(p[at++]));
        }
        // a range, unless the `-` stands last
        if (x.count() == 1 && at + 1 < p.size() && p[at] == '-' && p[at + 1] != ']') {
          ++at;
          Set y;
          if (take('\\')) {
            y = after_backslash();
          } else {
            y.set(static_cast<unsigned char>(p[at++]));
          }
          std::size_t a = 0, b = 0;
          while (!x[a]) ++a;
          while (b < 256 && !y[b]) ++b;
          if (y.count() != 1 || b < a) bad("a range that ends before it begins");
          for (std::size_t c = a; c <= b; ++c) x.set(c);
        }
        s |= x;
      }
      return other ? ~s : s;
    }
  };

  std::int32_t node(Kind kind, std::int32_t next) {
    if (nodes_.size() >= (1U << 20)) throw std::invalid_argument("a pattern that is too long");
    Node n;
    n.kind = kind;
    n.next = next;
    nodes_.push_back(n);
    return static_cast<std::int32_t>(nodes_.size()) - 1;
  }

  /// The nodes of a pattern's part, `then` coming after it: the first of them.
  std::int32_t emit(const Tree& t, std::int32_t then) {
    switch (t.kind) {
      case Tree::Kind::kEmpty: return then;
      case Tree::Kind::kBegin: return node(Kind::kBegin, then);
      case Tree::Kind::kEnd: return node(Kind::kEnd, then);
      case Tree::Kind::kSet: {
        const std::int32_t n = node(Kind::kSet, then);
        nodes_[static_cast<std::size_t>(n)].set = t.set;
        return n;
      }
      case Tree::Kind::kAll:
        for (std::size_t i = t.parts.size(); i-- > 0;) then = emit(t.parts[i], then);
        return then;
      case Tree::Kind::kEither: {
        std::int32_t first = emit(t.parts[0], then);
        for (std::size_t i = 1; i < t.parts.size(); ++i) {
          const std::int32_t way = emit(t.parts[i], then);
          first = node(Kind::kSplit, first);
          nodes_[static_cast<std::size_t>(first)].other = way;
        }
        return first;
      }
      case Tree::Kind::kTimes: break;
    }
    const Tree& x = t.parts[0];
    if (t.most < 0) {
      const std::int32_t again = node(Kind::kSplit, -1);
      const std::int32_t body = emit(x, again);
      nodes_[static_cast<std::size_t>(again)].next = body;
      nodes_[static_cast<std::size_t>(again)].other = then;
      then = again;
    } else {
      const std::int32_t out = then;
      for (int k = t.least; k < t.most; ++k) {
        const std::int32_t body = emit(x, then);
        then = node(Kind::kSplit, body);
        nodes_[static_cast<std::size_t>(then)].other = out;
      }
    }
    for (int k = 0; k < t.least; ++k) then = emit(x, then);
    return then;
  }

  /// The nodes reached from `from` without a byte, those that wait for one (or for the end) alone.
  std::vector<std::int32_t> closed(const std::vector<std::int32_t>& from, bool begin, bool end) {
    ++turn_;
    std::vector<std::int32_t> out, todo;
    const auto reach = [&](std::int32_t n) {
      if (mark_[static_cast<std::size_t>(n)] == turn_) return;
      mark_[static_cast<std::size_t>(n)] = turn_;
      todo.push_back(n);
    };
    for (const std::int32_t n : from) reach(n);
    while (!todo.empty()) {
      const std::int32_t n = todo.back();
      todo.pop_back();
      const Node& x = nodes_[static_cast<std::size_t>(n)];
      switch (x.kind) {
        case Kind::kSplit:
          reach(x.next);
          reach(x.other);
          break;
        case Kind::kBegin:
          if (begin) reach(x.next);
          break;
        case Kind::kEnd:
          out.push_back(n);
          if (end) reach(x.next);
          break;
        case Kind::kSet:
        case Kind::kMatch: out.push_back(n); break;
      }
    }
    std::sort(out.begin(), out.end());
    return out;
  }

  /// The patterns found when a text ends in this state, as the number of their set.
  std::uint32_t set_of(std::map<std::vector<std::uint32_t>, std::uint32_t>& sets, const std::vector<std::int32_t>& s, bool first) {
    std::vector<std::uint32_t> found;
    for (const std::int32_t n : closed(s, first, true)) {
      const Node& x = nodes_[static_cast<std::size_t>(n)];
      if (x.kind == Kind::kMatch) found.push_back(static_cast<std::uint32_t>(x.next));
    }
    std::sort(found.begin(), found.end());
    const auto [it, made] = sets.emplace(found, static_cast<std::uint32_t>(found_.size()));
    if (made) found_.push_back(std::move(found));
    return it->second;
  }

  /// The bytes that no pattern tells apart, as one: a state has a way on for each group of them.
  void group_bytes() {
    group_.fill(0);
    wide_ = 1;
    for (const Node& n : nodes_) {
      if (n.kind != Kind::kSet || n.set.all()) continue;
      std::map<std::pair<std::uint16_t, bool>, std::uint16_t> now;
      std::array<std::uint16_t, 256> next{};
      for (std::size_t b = 0; b < 256; ++b) {
        next[b] = now.emplace(std::make_pair(group_[b], n.set[b]), static_cast<std::uint16_t>(now.size())).first->second;
      }
      group_ = next;
      wide_ = now.size();
    }
    sample_.assign(wide_, 0);
    for (std::size_t b = 0; b < 256; ++b) sample_[group_[b]] = b;
  }

  std::vector<Node> nodes_;
  std::vector<std::int32_t> starts_;
  std::size_t patterns_ = 0;
  std::array<std::uint16_t, 256> group_{};  // per byte its group
  std::vector<std::size_t> sample_;         // per group a byte of it
  std::size_t wide_ = 1, states_ = 0;
  std::vector<std::uint32_t> table_;  // per state and group of bytes, where the next state's row starts
  std::vector<std::uint32_t> ends_;   // per state, the set of patterns found when the text ends there
  std::vector<std::vector<std::uint32_t>> found_;
  std::vector<std::uint64_t> mark_;
  std::uint64_t turn_ = 0;
};

}  // namespace conforma
