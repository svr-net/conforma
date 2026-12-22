// Conforma - grammars learned from treebanks (include/conforma/grammar.hpp says what they do).
#include "conforma/grammar.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <map>
#include <numeric>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace conforma::grammar {

// --- hashing -------------------------------------------------------------------------------------------------------
namespace {

inline std::uint64_t mix(std::uint64_t x) {
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ull;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebull;
  x ^= x >> 31;
  return x;
}
inline std::uint64_t hash_text(std::string_view s) {
  std::uint64_t h = 0xcbf29ce484222325ull;
  for (const unsigned char c : s) {
    h ^= c;
    h *= 0x100000001b3ull;
  }
  return mix(h ^ s.size());
}
inline std::uint64_t join(std::uint64_t a, std::uint64_t b) { return mix(a ^ (b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2))); }
/// A feature: the number of its template and the values it combines. Never 0 (0 marks an empty slot).
inline std::uint64_t feat(std::uint32_t t, std::uint64_t a) { return join(mix(0x5bd1e995ull * (t + 1)), a) | 1; }
inline std::uint64_t feat(std::uint32_t t, std::uint64_t a, std::uint64_t b) { return join(join(mix(0x5bd1e995ull * (t + 1)), a), b) | 1; }
inline std::uint64_t feat(std::uint32_t t, std::uint64_t a, std::uint64_t b, std::uint64_t c) {
  return join(join(join(mix(0x5bd1e995ull * (t + 1)), a), b), c) | 1;
}

// --- characters ----------------------------------------------------------------------------------------------------

/// The code point at `i` of UTF-8 text and its length in bytes; a byte that starts no well-formed sequence is U+FFFD.
char32_t code_point(std::string_view s, std::size_t i, std::size_t& len) {
  const unsigned char c = static_cast<unsigned char>(s[i]);
  len = 1;
  if (c < 0x80) return c;
  int more = 0;
  char32_t cp = 0;
  if ((c & 0xE0) == 0xC0) {
    more = 1;
    cp = c & 0x1F;
  } else if ((c & 0xF0) == 0xE0) {
    more = 2;
    cp = c & 0x0F;
  } else if ((c & 0xF8) == 0xF0) {
    more = 3;
    cp = c & 0x07;
  } else {
    return 0xFFFD;
  }
  if (i + static_cast<std::size_t>(more) >= s.size()) return 0xFFFD;
  for (int k = 1; k <= more; ++k) {
    const unsigned char d = static_cast<unsigned char>(s[i + static_cast<std::size_t>(k)]);
    if ((d & 0xC0) != 0x80) return 0xFFFD;
    cp = (cp << 6) | (d & 0x3F);
  }
  len = static_cast<std::size_t>(more) + 1;
  return cp;
}

enum Kind : char { kSpace = ' ', kUpper = 'X', kLower = 'x', kLetter = 'l', kDigit = 'd', kPunct = '.', kSymbol = '$' };

Kind kind_of(char32_t c) {
  if (c < 0x80) {
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') return kSpace;
    if (c >= 'A' && c <= 'Z') return kUpper;
    if (c >= 'a' && c <= 'z') return kLower;
    if (c >= '0' && c <= '9') return kDigit;
    if (c == '$' || c == '+' || c == '<' || c == '=' || c == '>' || c == '^' || c == '`' || c == '|' || c == '~') return kSymbol;
    if (c < 0x20 || c == 0x7F) return kSpace;
    return kPunct;
  }
  if (c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200B) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
      c == 0x3000 || c == 0xFEFF)
    return kSpace;
  if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return kUpper;
  if (c >= 0xDF && c <= 0xFF && c != 0xF7) return kLower;
  if (c == 0xD7 || c == 0xF7) return kSymbol;
  if (c < 0xC0) return (c == 0xAA || c == 0xB5 || c == 0xBA) ? kLower : (c == 0xA1 || c == 0xA7 || c == 0xAB || c == 0xB6 || c == 0xB7 || c == 0xBB || c == 0xBF) ? kPunct : kSymbol;
  if (c >= 0x2010 && c <= 0x2027) return kPunct;
  if (c >= 0x2030 && c <= 0x205E) return kPunct;
  if (c >= 0x20A0 && c <= 0x20CF) return kSymbol;
  if (c >= 0x2100 && c <= 0x2BFF) return kSymbol;
  if (c >= 0x3000 && c <= 0x303F) return kPunct;
  if (c >= 0x1F000 && c <= 0x1FAFF) return kSymbol;
  if (c == 0xFFFD) return kSymbol;
  if (c >= 0x0100 && c <= 0x024F) return (c % 2 == 0) ? kUpper : kLower;  // Latin Extended: mostly pairs, upper first
  return kLetter;
}

bool is_word_char(Kind k) { return k == kUpper || k == kLower || k == kLetter || k == kDigit; }

/// Lower case: ASCII, Latin-1 and the pairs of Latin Extended-A and -B; other letters as they are.
std::string lower(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size();) {
    std::size_t len = 0;
    char32_t c = code_point(s, i, len);
    if (len == 1) {
      const char b = s[i];
      out.push_back(b >= 'A' && b <= 'Z' ? static_cast<char>(b - 'A' + 'a') : b);
      i += 1;
      continue;
    }
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) c += 0x20;
    else if (c >= 0x0100 && c <= 0x017F && c % 2 == 0 && c != 0x0130) c += 1;
    if (c == 0xFFFD || c < 0x80) {
      out.append(s.substr(i, len));
    } else if (c < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (c >> 6)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
      out.append(s.substr(i, len));
    }
    i += len;
  }
  return out;
}

/// The code points of text, each as the bytes it takes.
std::vector<std::string_view> chars_of(std::string_view s) {
  std::vector<std::string_view> out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size();) {
    std::size_t len = 0;
    (void)code_point(s, i, len);
    out.push_back(s.substr(i, len));
    i += len;
  }
  return out;
}

/// The last `n` code points of text (all of it when shorter), and the first `n`.
std::string_view suffix(std::string_view s, std::size_t n) {
  std::size_t i = s.size();
  while (n > 0 && i > 0) {
    --i;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
    --n;
  }
  return s.substr(i);
}
std::string_view prefix(std::string_view s, std::size_t n) {
  std::size_t i = 0;
  while (n > 0 && i < s.size()) {
    std::size_t len = 0;
    (void)code_point(s, i, len);
    i += len;
    --n;
  }
  return s.substr(0, i);
}

/// The shape of a word: X for an upper-case letter, x for a lower-case one, d for a digit, other characters as they
/// are, a run of one kind cut to three ("Xxxx" for "London", "dddd" for "2024", "X.X." for "U.S.").
std::string shape(std::string_view s) {
  std::string out;
  char last = 0;
  int run = 0;
  for (std::size_t i = 0; i < s.size();) {
    std::size_t len = 0;
    const char32_t c = code_point(s, i, len);
    const Kind k = kind_of(c);
    char m = static_cast<char>(k);
    if (k == kLetter) m = 'x';
    if (k == kPunct || k == kSymbol) m = len == 1 ? s[i] : static_cast<char>(k);
    run = m == last ? run + 1 : 1;
    last = m;
    if (run <= 3) out.push_back(m);
    i += len;
  }
  return out;
}

// --- bytes ---------------------------------------------------------------------------------------------------------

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
  void u64(std::uint64_t v) {
    for (int k = 0; k < 8; ++k) out.push_back(static_cast<char>((v >> (8 * k)) & 0xFF));
  }
  void f32(float f) {
    std::uint32_t b = 0;
    std::memcpy(&b, &f, 4);
    for (int k = 0; k < 4; ++k) out.push_back(static_cast<char>((b >> (8 * k)) & 0xFF));
  }
  void text(std::string_view s) {
    var(s.size());
    out.append(s);
  }
};

struct Reader {
  std::string_view in;
  std::size_t at = 0;
  [[noreturn]] void bad(const char* what) const {
    throw std::runtime_error(std::string("not a grammar: ") + what + " at byte " + std::to_string(at));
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
  std::string text() {
    const std::size_t n = count(in.size());
    need(n);
    std::string s(in.substr(at, n));
    at += n;
    return s;
  }
};

/// A small random number generator, the same digits on every machine.
struct Rng {
  std::uint64_t s;
  explicit Rng(std::uint64_t seed) : s(seed * 0x9e3779b97f4a7c15ull + 1) {}
  std::uint64_t next() { return mix(s += 0x9e3779b97f4a7c15ull); }
  double unit() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
  template <class T>
  void shuffle(std::vector<T>& v) {
    for (std::size_t i = v.size(); i > 1; --i) std::swap(v[i - 1], v[static_cast<std::size_t>(next() % i)]);
  }
};

}  // namespace

// --- CoNLL-U -------------------------------------------------------------------------------------------------------

namespace {
std::vector<std::string_view> split_tabs(std::string_view line) {
  std::vector<std::string_view> out;
  std::size_t from = 0;
  for (std::size_t i = 0; i <= line.size(); ++i) {
    if (i == line.size() || line[i] == '\t') {
      out.push_back(line.substr(from, i - from));
      from = i + 1;
    }
  }
  return out;
}
bool parse_int(std::string_view s, int& v) {
  if (s.empty() || s.size() > 9) return false;
  int n = 0;
  for (const char c : s) {
    if (c < '0' || c > '9') return false;
    n = n * 10 + (c - '0');
  }
  v = n;
  return true;
}
bool no_space_after(std::string_view misc) {
  std::size_t from = 0;
  for (std::size_t i = 0; i <= misc.size(); ++i) {
    if (i == misc.size() || misc[i] == '|') {
      if (misc.substr(from, i - from) == "SpaceAfter=No") return true;
      from = i + 1;
    }
  }
  return false;
}
std::string_view after_equals(std::string_view comment) {
  const std::size_t eq = comment.find('=');
  if (eq == std::string_view::npos) return {};
  std::string_view v = comment.substr(eq + 1);
  while (!v.empty() && v.front() == ' ') v.remove_prefix(1);
  return v;
}
}  // namespace

std::vector<Sentence> read_conllu(std::string_view text, std::string& error) {
  std::vector<Sentence> out;
  Sentence s;
  bool any = false;
  std::vector<std::pair<MultiWord, bool>> multis;  // with: no space after the token
  const auto finish = [&]() -> bool {
    if (!any) return true;
    for (const auto& [m, tight] : multis) {
      if (m.first < 1 || m.last > static_cast<int>(s.words.size()) || m.first > m.last) {
        error = "sentence " + std::to_string(out.size() + 1) + ": a multiword token " + std::to_string(m.first) + "-" +
                std::to_string(m.last) + " past its words";
        return false;
      }
      for (int k = m.first; k < m.last; ++k) s.words[static_cast<std::size_t>(k - 1)].space_after = false;
      s.words[static_cast<std::size_t>(m.last - 1)].space_after = !tight;
      s.multiwords.push_back(m);
    }
    if (!s.words.empty()) out.push_back(std::move(s));
    s = Sentence{};
    multis.clear();
    any = false;
    return true;
  };
  std::size_t line_no = 0;
  for (std::size_t from = 0; from <= text.size();) {
    std::size_t to = text.find('\n', from);
    if (to == std::string_view::npos) to = text.size();
    std::string_view line = text.substr(from, to - from);
    from = to + 1;
    ++line_no;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty()) {
      if (!finish()) return {};
      if (to == text.size()) break;
      continue;
    }
    any = true;
    if (line.front() == '#') {
      std::string_view c = line.substr(1);
      while (!c.empty() && c.front() == ' ') c.remove_prefix(1);
      if (c.rfind("text =", 0) == 0 || c.rfind("text=", 0) == 0) s.text = std::string(after_equals(c));
      else if (c.rfind("sent_id", 0) == 0) s.id = std::string(after_equals(c));
      else if (c.rfind("newdoc", 0) == 0) s.new_doc = true;
      else if (c.rfind("newpar", 0) == 0) s.new_par = true;
      if (to == text.size()) break;
      continue;
    }
    const std::vector<std::string_view> f = split_tabs(line);
    const auto fail = [&](const std::string& what) {
      error = "line " + std::to_string(line_no) + ": " + what;
      return std::vector<Sentence>{};
    };
    if (f.size() != 10) return fail("a word is 10 fields separated by tabs, not " + std::to_string(f.size()));
    const std::string_view id = f[0];
    if (id.find('.') != std::string_view::npos) {
      if (to == text.size()) break;
      continue;  // an empty node
    }
    if (const std::size_t dash = id.find('-'); dash != std::string_view::npos) {
      MultiWord m;
      if (!parse_int(id.substr(0, dash), m.first) || !parse_int(id.substr(dash + 1), m.last)) return fail("the id `" + std::string(id) + "`");
      m.form = std::string(f[1]);
      multis.emplace_back(std::move(m), no_space_after(f[9]));
      if (to == text.size()) break;
      continue;
    }
    int n = 0;
    if (!parse_int(id, n) || n != static_cast<int>(s.words.size()) + 1) {
      return fail("the id `" + std::string(id) + "` (the words of a sentence are numbered 1, 2, ...)");
    }
    Word w;
    w.form = std::string(f[1]);
    w.lemma = std::string(f[2]);
    w.upos = std::string(f[3]);
    w.xpos = std::string(f[4]);
    w.feats = std::string(f[5]);
    if (f[6] == "_") {
      w.head = -1;
    } else if (!parse_int(f[6], w.head)) {
      return fail("the head `" + std::string(f[6]) + "`");
    }
    w.rel = std::string(f[7]);
    w.space_after = !no_space_after(f[9]);
    s.words.push_back(std::move(w));
    if (to == text.size()) break;
  }
  if (!finish()) return {};
  for (const Sentence& x : out) {
    for (const Word& w : x.words) {
      if (w.head > static_cast<int>(x.words.size())) {
        error = "sentence " + (x.id.empty() ? std::string("?") : x.id) + ": a head past its words";
        return {};
      }
    }
  }
  return out;
}

std::string write_conllu(const std::vector<Sentence>& sentences) {
  std::string out;
  for (const Sentence& s : sentences) {
    if (s.new_doc) out += "# newdoc\n";
    if (s.new_par) out += "# newpar\n";
    if (!s.id.empty()) out += "# sent_id = " + s.id + "\n";
    if (!s.text.empty()) out += "# text = " + s.text + "\n";
    std::size_t m = 0;
    for (std::size_t i = 0; i < s.words.size(); ++i) {
      while (m < s.multiwords.size() && s.multiwords[m].first < static_cast<int>(i) + 1) ++m;
      if (m < s.multiwords.size() && s.multiwords[m].first == static_cast<int>(i) + 1) {
        const MultiWord& mw = s.multiwords[m];
        const bool tight = !s.words[static_cast<std::size_t>(mw.last - 1)].space_after;
        out += std::to_string(mw.first) + "-" + std::to_string(mw.last) + "\t" + mw.form + "\t_\t_\t_\t_\t_\t_\t_\t" +
               (tight ? "SpaceAfter=No" : "_") + "\n";
      }
      const Word& w = s.words[i];
      const bool inside = m < s.multiwords.size() && s.multiwords[m].first <= static_cast<int>(i) + 1 &&
                          static_cast<int>(i) + 1 <= s.multiwords[m].last;
      const auto field = [](const std::string& v) { return v.empty() ? std::string("_") : v; };
      out += std::to_string(i + 1) + "\t" + field(w.form) + "\t" + field(w.lemma) + "\t" + field(w.upos) + "\t" + field(w.xpos) +
             "\t" + field(w.feats) + "\t" + (w.head < 0 ? std::string("_") : std::to_string(w.head)) + "\t" + field(w.rel) +
             "\t_\t" + (!inside && !w.space_after ? "SpaceAfter=No" : "_") + "\n";
    }
    out += "\n";
  }
  return out;
}

// --- the averaged perceptron ---------------------------------------------------------------------------------------

/// Weights of features for classes, compiled for reading: a table from feature to its (class, weight) pairs. A slot
/// holds a feature and where its pairs are, so finding a feature reads one cache line; `score` asks for all the lines
/// of its features before it reads any. Every weight is a whole number of `scale`, at most 32767 of it either way, so
/// that it is saved in two bytes and loaded as the same float.
class Model {
 public:
  struct Slot {
    std::uint64_t key = 0;  // 0: empty
    std::uint32_t first = 0;
    std::uint32_t count = 0;
  };
  int classes = 0;
  float scale = 1;
  std::vector<Slot> slots;
  std::vector<std::uint16_t> cls;
  std::vector<float> weight;
  std::uint64_t mask = 0;

  void score(const std::uint64_t* f, std::size_t n, float* out) const {
    if (slots.empty()) return;
    std::array<const Slot*, 128> found{};
    const std::size_t m = std::min<std::size_t>(n, found.size());
    for (std::size_t k = 0; k < m; ++k) __builtin_prefetch(&slots[f[k] & mask]);
    for (std::size_t k = 0; k < m; ++k) {
      std::uint64_t at = f[k] & mask;
      found[k] = nullptr;
      while (true) {
        const Slot& sl = slots[at];
        if (sl.key == f[k]) {
          found[k] = &sl;
          __builtin_prefetch(&weight[sl.first]);
          __builtin_prefetch(&cls[sl.first]);
          break;
        }
        if (sl.key == 0) break;
        at = (at + 1) & mask;
      }
    }
    for (std::size_t k = 0; k < m; ++k) {
      const Slot* sl = found[k];
      if (sl == nullptr) continue;
      const std::uint32_t e = sl->first + sl->count;
      for (std::uint32_t j = sl->first; j < e; ++j) out[cls[j]] += weight[j];
    }
  }

  /// The features in the order of their keys, each key as its difference from the one before.
  void save(Writer& w) const {
    w.var(static_cast<std::uint64_t>(classes));
    w.f32(scale);
    std::vector<const Slot*> used;
    for (const Slot& sl : slots) {
      if (sl.key != 0) used.push_back(&sl);
    }
    std::sort(used.begin(), used.end(), [](const Slot* a, const Slot* b) { return a->key < b->key; });
    w.var(used.size());
    std::uint64_t last = 0;
    for (const Slot* sl : used) {
      w.var(sl->key - last);
      last = sl->key;
      w.var(sl->count);
      for (std::uint32_t j = sl->first; j < sl->first + sl->count; ++j) {
        w.var(cls[j]);
        const auto k = static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(weight[j] / scale)));
        w.u8(static_cast<std::uint8_t>(k & 0xFF));
        w.u8(static_cast<std::uint8_t>(k >> 8));
      }
    }
  }

  void build(std::vector<std::pair<std::uint64_t, std::vector<std::pair<std::uint16_t, float>>>>& rows) {
    std::size_t cap = 16;
    while (cap < rows.size() * 2 + 2) cap *= 2;
    slots.assign(cap, Slot{});
    mask = cap - 1;
    cls.clear();
    weight.clear();
    for (auto& [key, pairs] : rows) {
      std::uint64_t at = key & mask;
      while (slots[at].key != 0) at = (at + 1) & mask;
      slots[at].key = key;
      slots[at].first = static_cast<std::uint32_t>(cls.size());
      slots[at].count = static_cast<std::uint32_t>(pairs.size());
      for (const auto& [c, wt] : pairs) {
        cls.push_back(c);
        weight.push_back(wt);
      }
    }
  }

  static Model load(Reader& r) {
    Model m;
    m.classes = static_cast<int>(r.count(65535));
    if (m.classes < 1) r.bad("a model of no classes");
    m.scale = r.f32();
    if (!(m.scale > 0) || !std::isfinite(m.scale)) r.bad("a model's scale");
    const std::size_t used = r.count(r.in.size());
    std::vector<std::pair<std::uint64_t, std::vector<std::pair<std::uint16_t, float>>>> rows(used);
    std::uint64_t last = 0;
    for (auto& [key, pairs] : rows) {
      const std::uint64_t step = r.var();
      key = last + step;
      if (step == 0 || key < last) r.bad("features out of order");
      last = key;
      const std::size_t n = r.count(static_cast<std::size_t>(m.classes));
      pairs.resize(n);
      for (auto& [c, wt] : pairs) {
        c = static_cast<std::uint16_t>(r.count(static_cast<std::size_t>(m.classes) - 1));
        const std::uint16_t lo = r.u8(), hi = r.u8();
        wt = m.weight_of(static_cast<std::int16_t>(static_cast<std::uint16_t>(lo | (hi << 8))));
      }
    }
    m.build(rows);
    return m;
  }

  /// The weight of `k` steps of the scale: what training keeps and loading gives, the same float.
  float weight_of(std::int16_t k) const { return static_cast<float>(k) * scale; }
};

namespace {

/// The weights while they are learned, with what averaging them needs.
class Trainer {
 public:
  explicit Trainer(int classes) : classes_(classes) { grow(1u << 16); }

  int classes() const { return classes_; }

  void score(const std::uint64_t* f, std::size_t n, float* out) const {
    for (std::size_t k = 0; k < n; ++k) {
      const std::uint64_t slot = find(f[k]);
      if (keys_[slot] == 0) continue;
      for (std::uint32_t e = heads_[slot]; e != 0; e = entries_[e - 1].next) out[entries_[e - 1].cls] += entries_[e - 1].w;
    }
  }

  /// One example seen: the weights of `truth` up, those of `guess` down, when they differ.
  void update(const std::uint64_t* f, std::size_t n, int truth, int guess) {
    ++now_;
    if (truth == guess) return;
    for (std::size_t k = 0; k < n; ++k) {
      change(f[k], truth, 1.0f);
      change(f[k], guess, -1.0f);
    }
  }

  /// The averaged weights, each a whole number of steps of the scale that the largest of them is 32767 steps of; a
  /// weight under half a step is dropped.
  Model compile() const {
    const double now = std::max<double>(1.0, now_);
    const auto average = [&](const Entry& x) { return (x.total + static_cast<double>(now_ - x.stamp) * x.w) / now; };
    double most = 0;
    for (const Entry& x : entries_) most = std::max(most, std::fabs(average(x)));
    Model m;
    m.classes = classes_;
    m.scale = most > 0 ? static_cast<float>(most / 32767.0) : 1.0f;
    std::vector<std::pair<std::uint64_t, std::vector<std::pair<std::uint16_t, float>>>> rows;
    for (std::size_t s = 0; s < keys_.size(); ++s) {
      if (keys_[s] == 0) continue;
      std::vector<std::pair<std::uint16_t, float>> pairs;
      for (std::uint32_t e = heads_[s]; e != 0; e = entries_[e - 1].next) {
        const Entry& x = entries_[e - 1];
        const long k = std::clamp(std::lround(average(x) / m.scale), -32767L, 32767L);
        if (k != 0) pairs.emplace_back(x.cls, m.weight_of(static_cast<std::int16_t>(k)));
      }
      if (pairs.empty()) continue;
      std::sort(pairs.begin(), pairs.end());
      rows.emplace_back(keys_[s], std::move(pairs));
    }
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    m.build(rows);
    return m;
  }

 private:
  struct Entry {
    std::uint16_t cls = 0;
    std::uint32_t next = 0;
    float w = 0;
    std::uint32_t stamp = 0;
    double total = 0;
  };

  std::uint64_t find(std::uint64_t key) const {
    std::uint64_t slot = key & mask_;
    while (keys_[slot] != 0 && keys_[slot] != key) slot = (slot + 1) & mask_;
    return slot;
  }

  void grow(std::size_t cap) {
    std::vector<std::uint64_t> keys = std::move(keys_);
    std::vector<std::uint32_t> heads = std::move(heads_);
    keys_.assign(cap, 0);
    heads_.assign(cap, 0);
    mask_ = cap - 1;
    for (std::size_t s = 0; s < keys.size(); ++s) {
      if (keys[s] == 0) continue;
      const std::uint64_t slot = find(keys[s]);
      keys_[slot] = keys[s];
      heads_[slot] = heads[s];
    }
  }

  void change(std::uint64_t key, int c, float by) {
    std::uint64_t slot = find(key);
    if (keys_[slot] == 0) {
      if ((used_ + 1) * 2 > keys_.size()) {
        grow(keys_.size() * 2);
        slot = find(key);
      }
      keys_[slot] = key;
      ++used_;
    }
    for (std::uint32_t e = heads_[slot]; e != 0; e = entries_[e - 1].next) {
      Entry& x = entries_[e - 1];
      if (x.cls == c) {
        x.total += static_cast<double>(now_ - x.stamp) * x.w;
        x.stamp = now_;
        x.w += by;
        return;
      }
    }
    Entry x;
    x.cls = static_cast<std::uint16_t>(c);
    x.next = heads_[slot];
    x.w = by;
    x.stamp = now_;
    entries_.push_back(x);
    heads_[slot] = static_cast<std::uint32_t>(entries_.size());
  }

  int classes_;
  std::vector<std::uint64_t> keys_;
  std::vector<std::uint32_t> heads_;
  std::uint64_t mask_ = 0;
  std::size_t used_ = 0;
  std::vector<Entry> entries_;
  std::uint32_t now_ = 0;
};

int best_of(const float* scores, int n, const bool* allowed) {
  int best = -1;
  for (int c = 0; c < n; ++c) {
    if (allowed != nullptr && !allowed[c]) continue;
    if (best < 0 || scores[c] > scores[best]) best = c;
  }
  return best;
}

/// A list of names and their numbers (tags, relations).
struct Names {
  std::vector<std::string> list;
  std::unordered_map<std::string, int> index;
  int add(const std::string& s) {
    const auto it = index.find(s);
    if (it != index.end()) return it->second;
    const int n = static_cast<int>(list.size());
    list.push_back(s);
    index.emplace(s, n);
    return n;
  }
  int find(const std::string& s) const {
    const auto it = index.find(s);
    return it == index.end() ? -1 : it->second;
  }
  void save(Writer& w) const {
    w.var(list.size());
    for (const std::string& s : list) w.text(s);
  }
  void load(Reader& r) {
    const std::size_t n = r.count(65535);
    for (std::size_t i = 0; i < n; ++i) add(r.text());
  }
};

// --- tokens --------------------------------------------------------------------------------------------------------

/// A token read from text: its bytes, whether a space and whether a line break come before the next token.
struct Token {
  std::size_t start = 0;
  std::size_t end = 0;
  bool space_after = true;
  bool break_after = false;  // a line break between this token and the next
};

/// A run of characters without spaces, and where a word may begin inside it.
struct Chunk {
  std::string_view text;
  std::vector<std::string_view> chars;
  std::vector<Kind> kinds;
  std::vector<std::size_t> at;  // the byte each character begins at, within the chunk
  explicit Chunk(std::string_view t) : text(t), chars(chars_of(t)) {
    std::size_t b = 0;
    for (const std::string_view c : chars) {
      std::size_t len = 0;
      kinds.push_back(kind_of(code_point(c, 0, len)));
      at.push_back(b);
      b += c.size();
    }
  }
  bool plain() const {
    for (const Kind k : kinds) {
      if (!is_word_char(k)) return false;
    }
    return true;
  }
};

constexpr std::uint64_t kNone = 0x6e6f6e65ull;  // "none"

/// Features of a word boundary before character `i` of a chunk.
std::size_t boundary_features(const Chunk& c, std::size_t i, std::uint64_t* f) {
  const auto ch = [&](std::ptrdiff_t k) -> std::uint64_t {
    const std::ptrdiff_t j = static_cast<std::ptrdiff_t>(i) + k;
    if (j < 0 || j >= static_cast<std::ptrdiff_t>(c.chars.size())) return kNone;
    return hash_text(c.chars[static_cast<std::size_t>(j)]);
  };
  const auto kd = [&](std::ptrdiff_t k) -> std::uint64_t {
    const std::ptrdiff_t j = static_cast<std::ptrdiff_t>(i) + k;
    if (j < 0 || j >= static_cast<std::ptrdiff_t>(c.chars.size())) return '_';
    return static_cast<std::uint64_t>(c.kinds[static_cast<std::size_t>(j)]);
  };
  const std::size_t byte = c.at[i];
  const std::string left = lower(c.text.substr(0, byte));
  const std::string right = lower(c.text.substr(byte));
  const std::uint64_t whole = c.text.size() <= 24 ? hash_text(lower(c.text)) : kNone;
  std::size_t n = 0;
  f[n++] = feat(0, 0);
  f[n++] = feat(1, ch(-1));
  f[n++] = feat(2, ch(0));
  f[n++] = feat(3, ch(-1), ch(0));
  f[n++] = feat(4, ch(-2), ch(-1));
  f[n++] = feat(5, ch(0), ch(1));
  f[n++] = feat(6, ch(-3), ch(-2), ch(-1));
  f[n++] = feat(7, ch(0), ch(1), ch(2));
  f[n++] = feat(8, (kd(-3) << 24) | (kd(-2) << 16) | (kd(-1) << 8) | kd(0), (kd(1) << 8) | kd(2));
  f[n++] = feat(9, kd(-1), kd(0));
  f[n++] = feat(10, left.size() <= 12 ? hash_text(left) : hash_text("#" + std::string(suffix(left, 6))));
  f[n++] = feat(11, right.size() <= 12 ? hash_text(right) : hash_text(std::string(prefix(right, 6)) + "#"));
  f[n++] = feat(12, whole, i);
  f[n++] = feat(13, std::min<std::size_t>(i, 4), std::min<std::size_t>(c.chars.size() - i, 4), (kd(-1) << 8) | kd(0));
  f[n++] = feat(14, hash_text(suffix(left, 3)), hash_text(prefix(right, 3)));
  return n;
}
constexpr std::size_t kBoundaryFeatures = 15;

/// Features of a sentence ending after token `t` of `n` (forms lower-cased in `w`, shapes in `sh`).
std::size_t end_features(const std::vector<std::uint64_t>& w, const std::vector<std::uint64_t>& sh,
                         const std::vector<std::uint64_t>& first, const std::vector<Token>& tokens, std::size_t t, std::uint64_t* f) {
  const std::size_t n = w.size();
  const auto at = [&](const std::vector<std::uint64_t>& v, std::ptrdiff_t k) -> std::uint64_t {
    const std::ptrdiff_t j = static_cast<std::ptrdiff_t>(t) + k;
    return j < 0 || j >= static_cast<std::ptrdiff_t>(n) ? kNone : v[static_cast<std::size_t>(j)];
  };
  const std::uint64_t gap = tokens[t].break_after ? 2 : tokens[t].space_after ? 1 : 0;
  std::size_t k = 0;
  f[k++] = feat(20, 0);
  f[k++] = feat(21, at(w, 0));
  f[k++] = feat(22, at(w, 1));
  f[k++] = feat(23, at(w, -1), at(w, 0));
  f[k++] = feat(24, at(w, 0), at(w, 1));
  f[k++] = feat(25, at(w, 0), at(first, 1));
  f[k++] = feat(26, at(sh, 0), at(first, 1));
  f[k++] = feat(27, gap);
  f[k++] = feat(28, gap, at(w, 0));
  f[k++] = feat(29, gap, at(first, 1));
  f[k++] = feat(30, at(w, 1), at(w, 2));
  f[k++] = feat(31, at(sh, -1), at(w, 0), at(first, 1));
  f[k++] = feat(32, at(w, -1), at(w, 0), at(first, 1));
  return k;
}
constexpr std::size_t kEndFeatures = 13;

// --- tags ----------------------------------------------------------------------------------------------------------

constexpr std::size_t kTagFeatures = 24;

struct TagContext {
  std::vector<std::uint64_t> w;    // lower-cased forms
  std::vector<std::uint64_t> s1, s2, s3, s4, p1, sh;
  explicit TagContext(const std::vector<std::string>& forms) {
    for (const std::string& form : forms) {
      const std::string lo = lower(form);
      w.push_back(hash_text(lo));
      s1.push_back(hash_text(suffix(lo, 1)));
      s2.push_back(hash_text(suffix(lo, 2)));
      s3.push_back(hash_text(suffix(lo, 3)));
      s4.push_back(hash_text(suffix(lo, 4)));
      p1.push_back(hash_text(prefix(form, 1)));
      sh.push_back(hash_text(shape(form)));
    }
  }
};

std::size_t tag_features(const TagContext& c, std::size_t i, std::uint64_t t1, std::uint64_t t2, std::uint64_t* f) {
  const std::size_t n = c.w.size();
  const auto at = [&](const std::vector<std::uint64_t>& v, std::ptrdiff_t k) -> std::uint64_t {
    const std::ptrdiff_t j = static_cast<std::ptrdiff_t>(i) + k;
    if (j < 0) return 0x7374617274ull;  // start
    if (j >= static_cast<std::ptrdiff_t>(n)) return 0x656e64ull;  // end
    return v[static_cast<std::size_t>(j)];
  };
  std::size_t k = 0;
  f[k++] = feat(40, 0);
  f[k++] = feat(41, at(c.w, 0));
  f[k++] = feat(42, at(c.s3, 0));
  f[k++] = feat(43, at(c.s2, 0));
  f[k++] = feat(44, at(c.s1, 0));
  f[k++] = feat(45, at(c.s4, 0));
  f[k++] = feat(46, at(c.p1, 0));
  f[k++] = feat(47, at(c.sh, 0));
  f[k++] = feat(48, t1);
  f[k++] = feat(49, t2);
  f[k++] = feat(50, t1, t2);
  f[k++] = feat(51, t1, at(c.w, 0));
  f[k++] = feat(52, at(c.w, -1));
  f[k++] = feat(53, at(c.s3, -1));
  f[k++] = feat(54, at(c.w, -2));
  f[k++] = feat(55, at(c.w, 1));
  f[k++] = feat(56, at(c.s3, 1));
  f[k++] = feat(57, at(c.w, 2));
  f[k++] = feat(58, at(c.w, -1), at(c.w, 0));
  f[k++] = feat(59, at(c.w, 0), at(c.w, 1));
  f[k++] = feat(60, i == 0 ? 1 : 0, at(c.sh, 0));
  f[k++] = feat(61, at(c.sh, -1), at(c.sh, 0), at(c.sh, 1));
  f[k++] = feat(62, t1, at(c.s3, 0));
  f[k++] = feat(63, at(c.sh, 1), at(c.w, 1));
  return k;
}

// --- relations: the arc-hybrid transition system --------------------------------------------------------------------

constexpr std::size_t kParseFeatures = 70;

struct ParseState {
  int n = 0;  // words; the root is n
  std::vector<int> stack;
  int i = 0;  // the first word of the buffer; n: only the root is left
  std::vector<int> head, label;
  std::vector<std::array<int, 2>> left, right;  // leftmost two and rightmost two children, -1 none
  std::vector<int> nleft, nright;
  std::vector<char> on_stack;
  explicit ParseState(int words)
      : n(words),
        head(static_cast<std::size_t>(words), -1),
        label(static_cast<std::size_t>(words), -1),
        left(static_cast<std::size_t>(words) + 1, {-1, -1}),
        right(static_cast<std::size_t>(words) + 1, {-1, -1}),
        nleft(static_cast<std::size_t>(words) + 1, 0),
        nright(static_cast<std::size_t>(words) + 1, 0),
        on_stack(static_cast<std::size_t>(words) + 1, 0) {
    stack.reserve(static_cast<std::size_t>(words));
  }
  bool done() const { return i == n && stack.empty(); }
  bool can_shift() const { return i < n; }
  bool can_left() const { return !stack.empty() && (i < n || stack.size() == 1); }
  bool can_right() const { return stack.size() >= 2; }
  void arc(int h, int d, int l) {
    head[static_cast<std::size_t>(d)] = h;
    label[static_cast<std::size_t>(d)] = l;
    const std::size_t hh = static_cast<std::size_t>(h);
    if (d < h) {
      ++nleft[hh];
      auto& a = left[hh];
      if (a[0] < 0 || d < a[0]) {
        a[1] = a[0];
        a[0] = d;
      } else if (a[1] < 0 || d < a[1]) {
        a[1] = d;
      }
    } else {
      ++nright[hh];
      auto& a = right[hh];
      if (a[0] < 0 || d > a[0]) {
        a[1] = a[0];
        a[0] = d;
      } else if (a[1] < 0 || d > a[1]) {
        a[1] = d;
      }
    }
  }
  void shift() {
    on_stack[static_cast<std::size_t>(i)] = 1;
    stack.push_back(i++);
  }
  void reduce_left(int l) {
    const int d = stack.back();
    stack.pop_back();
    on_stack[static_cast<std::size_t>(d)] = 0;
    arc(i, d, l);
  }
  void reduce_right(int l) {
    const int d = stack.back();
    stack.pop_back();
    on_stack[static_cast<std::size_t>(d)] = 0;
    arc(stack.back(), d, l);
  }
};

struct ParseContext {
  std::vector<std::uint64_t> w, p;  // per word, and the root at n
  std::vector<std::uint64_t> lab;   // per relation number + 1; 0: none
};

std::size_t parse_features(const ParseState& st, const ParseContext& c, std::uint64_t* f) {
  const int n = st.n;
  const auto W = [&](int k) -> std::uint64_t { return k < 0 ? kNone : c.w[static_cast<std::size_t>(k)]; };
  const auto P = [&](int k) -> std::uint64_t { return k < 0 ? kNone : c.p[static_cast<std::size_t>(k)]; };
  const auto L = [&](int k) -> std::uint64_t {
    return k < 0 || k >= n || st.label[static_cast<std::size_t>(k)] < 0 ? kNone : c.lab[static_cast<std::size_t>(st.label[static_cast<std::size_t>(k)])];
  };
  const std::size_t sz = st.stack.size();
  const int s0 = sz >= 1 ? st.stack[sz - 1] : -1;
  const int s1 = sz >= 2 ? st.stack[sz - 2] : -1;
  const int s2 = sz >= 3 ? st.stack[sz - 3] : -1;
  const int n0 = st.i <= n ? st.i : -1;
  const int n1 = st.i + 1 <= n ? st.i + 1 : -1;
  const int n2 = st.i + 2 <= n ? st.i + 2 : -1;
  const auto child = [&](int h, bool on_left, int which) -> int {
    if (h < 0) return -1;
    return on_left ? st.left[static_cast<std::size_t>(h)][static_cast<std::size_t>(which)] : st.right[static_cast<std::size_t>(h)][static_cast<std::size_t>(which)];
  };
  const int s0l1 = child(s0, true, 0), s0l2 = child(s0, true, 1), s0r1 = child(s0, false, 0), s0r2 = child(s0, false, 1);
  const int n0l1 = child(n0, true, 0), n0l2 = child(n0, true, 1), s1r1 = child(s1, false, 0);
  std::uint64_t d = kNone;
  if (s0 >= 0 && n0 >= 0) {
    const int dist = n0 - s0;
    d = dist <= 4 ? static_cast<std::uint64_t>(dist) : dist <= 6 ? 5 : dist <= 9 ? 6 : 7;
  }
  const std::uint64_t vl0 = s0 < 0 ? kNone : static_cast<std::uint64_t>(std::min(st.nleft[static_cast<std::size_t>(s0)], 4));
  const std::uint64_t vr0 = s0 < 0 ? kNone : static_cast<std::uint64_t>(std::min(st.nright[static_cast<std::size_t>(s0)], 4));
  const std::uint64_t vln = n0 < 0 ? kNone : static_cast<std::uint64_t>(std::min(st.nleft[static_cast<std::size_t>(n0)], 4));
  std::size_t k = 0;
  f[k++] = feat(100, 0);
  f[k++] = feat(101, W(s0));
  f[k++] = feat(102, P(s0));
  f[k++] = feat(103, W(s0), P(s0));
  f[k++] = feat(104, W(n0));
  f[k++] = feat(105, P(n0));
  f[k++] = feat(106, W(n0), P(n0));
  f[k++] = feat(107, W(n1));
  f[k++] = feat(108, P(n1));
  f[k++] = feat(109, W(n1), P(n1));
  f[k++] = feat(110, W(n2));
  f[k++] = feat(111, P(n2));
  f[k++] = feat(112, W(s1));
  f[k++] = feat(113, P(s1));
  f[k++] = feat(114, W(s1), P(s1));
  f[k++] = feat(115, P(s2));
  f[k++] = feat(116, W(s0), W(n0));
  f[k++] = feat(117, W(s0), P(s0), P(n0));
  f[k++] = feat(118, P(s0), W(n0), P(n0));
  f[k++] = feat(119, W(s0), P(s0), W(n0));
  f[k++] = feat(120, P(s0), P(n0));
  f[k++] = feat(121, P(n0), P(n1));
  f[k++] = feat(122, P(n0), P(n1), P(n2));
  f[k++] = feat(123, P(s0), P(n0), P(n1));
  f[k++] = feat(124, P(s1), P(s0), P(n0));
  f[k++] = feat(125, P(s0), P(s0l1), P(n0));
  f[k++] = feat(126, P(s0), P(s0r1), P(n0));
  f[k++] = feat(127, P(s0), P(n0), P(n0l1));
  f[k++] = feat(128, W(s0), d);
  f[k++] = feat(129, P(s0), d);
  f[k++] = feat(130, W(n0), d);
  f[k++] = feat(131, P(n0), d);
  f[k++] = feat(132, W(s0), W(n0), d);
  f[k++] = feat(133, P(s0), P(n0), d);
  f[k++] = feat(134, W(s0), vr0);
  f[k++] = feat(135, P(s0), vr0);
  f[k++] = feat(136, W(s0), vl0);
  f[k++] = feat(137, P(s0), vl0);
  f[k++] = feat(138, W(n0), vln);
  f[k++] = feat(139, P(n0), vln);
  f[k++] = feat(140, W(s0l1));
  f[k++] = feat(141, P(s0l1));
  f[k++] = feat(142, L(s0l1));
  f[k++] = feat(143, W(s0r1));
  f[k++] = feat(144, P(s0r1));
  f[k++] = feat(145, L(s0r1));
  f[k++] = feat(146, W(n0l1));
  f[k++] = feat(147, P(n0l1));
  f[k++] = feat(148, L(n0l1));
  f[k++] = feat(149, W(s0l2));
  f[k++] = feat(150, P(s0l2));
  f[k++] = feat(151, L(s0l2));
  f[k++] = feat(152, W(s0r2));
  f[k++] = feat(153, P(s0r2));
  f[k++] = feat(154, L(s0r2));
  f[k++] = feat(155, W(n0l2));
  f[k++] = feat(156, P(n0l2));
  f[k++] = feat(157, L(n0l2));
  f[k++] = feat(158, P(s0), L(s0l1), L(s0l2));
  f[k++] = feat(159, P(s0), L(s0r1), L(s0r2));
  f[k++] = feat(160, P(n0), L(n0l1), L(n0l2));
  f[k++] = feat(161, P(s1), P(s0));
  f[k++] = feat(162, W(s1), W(s0));
  f[k++] = feat(163, P(s2), P(s1), P(s0));
  f[k++] = feat(164, P(s1), L(s1r1), P(s0));
  f[k++] = feat(165, W(s1), P(s0));
  f[k++] = feat(166, P(s1), W(s0));
  f[k++] = feat(167, W(n0), W(n1));
  f[k++] = feat(168, P(s0), L(s0l1), P(n0));
  f[k++] = feat(169, sz == 0 ? 0 : sz == 1 ? 1 : 2, st.i == n ? 1 : 0, P(s0));
  return k;
}

/// Gold heads made projective: an arc that crosses a word its head does not govern is lifted to the head's head, until
/// none is left. `heads` are 0 .. n-1 for words, n for the root.
void projectivize(std::vector<int>& heads) {
  const int n = static_cast<int>(heads.size());
  const auto governs = [&](int h, int k) {
    for (int x = k, steps = 0; x != n && steps <= n; x = heads[static_cast<std::size_t>(x)], ++steps) {
      if (x == h) return true;
    }
    return h == n;
  };
  for (int round = 0; round < n * n + 1; ++round) {
    int worst = -1;
    int span = 0;
    for (int d = 0; d < n; ++d) {
      const int h = heads[static_cast<std::size_t>(d)];
      if (h == n) continue;
      const int a = std::min(h, d), b = std::max(h, d);
      bool crossing = false;
      for (int k = a + 1; k < b && !crossing; ++k) crossing = !governs(h, k);
      if (crossing && (worst < 0 || b - a < span)) {
        worst = d;
        span = b - a;
      }
    }
    if (worst < 0) return;
    heads[static_cast<std::size_t>(worst)] = heads[static_cast<std::size_t>(heads[static_cast<std::size_t>(worst)])];
  }
}

/// Whether heads (0 .. n-1, n for the root) are a tree with one root.
bool is_tree(const std::vector<int>& heads) {
  const int n = static_cast<int>(heads.size());
  int roots = 0;
  for (int d = 0; d < n; ++d) {
    const int h = heads[static_cast<std::size_t>(d)];
    if (h < 0 || h > n || h == d) return false;
    roots += h == n;
    int x = d;
    for (int steps = 0; x != n; ++steps) {
      if (steps > n) return false;
      x = heads[static_cast<std::size_t>(x)];
    }
  }
  return roots == 1;
}

}  // namespace

// --- the grammar ---------------------------------------------------------------------------------------------------

struct Grammar::Parts {
  // tokens
  Model boundary;
  std::unordered_map<std::string, std::vector<std::size_t>> plain_splits;  // a plain chunk (lower-cased) and where it splits
  std::unordered_map<std::string, std::vector<std::string>> multi;  // a token whose words do not spell it: its words
  // sentences
  Model ending;
  // tags
  Names tags;                     // "UPOS\tXPOS"
  std::vector<std::string> upos;  // per tag
  std::vector<std::string> xpos;
  std::unordered_map<std::string, int> tag_of;  // a frequent, unambiguous word: its tag
  Model tagger;
  // lemmas
  std::unordered_map<std::string, std::string> lemma_of;  // form \t tag -> lemma
  std::unordered_map<std::string, std::string> rule_of;   // tag \t suffix -> strip \t add
  std::vector<char> keep_case;                            // per tag
  std::vector<std::string> feats_of;                      // per tag: the features seen most with it
  std::unordered_map<std::string, std::string> word_feats;  // form \t tag -> features
  // relations
  Names rels;
  Model parser;
  std::vector<std::string> upos_list;

  int classes() const { return 1 + 2 * static_cast<int>(rels.list.size()); }

  // -- reading --

  std::vector<Token> tokenize(std::string_view text, std::vector<std::vector<std::string>>* words_of) const {
    std::vector<Token> out;
    std::size_t i = 0;
    std::uint64_t f[kBoundaryFeatures];
    float sc[2];
    while (i < text.size()) {
      std::size_t len = 0;
      const char32_t c = code_point(text, i, len);
      if (kind_of(c) == kSpace) {
        if (!out.empty()) {
          if (c == '\n' || c == 0x2028 || c == 0x2029) out.back().break_after = true;
        }
        i += len;
        continue;
      }
      std::size_t j = i;
      while (j < text.size()) {
        std::size_t l2 = 0;
        const char32_t d = code_point(text, j, l2);
        if (kind_of(d) == kSpace) break;
        j += l2;
      }
      const std::string_view chunk_text = text.substr(i, j - i);
      std::vector<std::size_t> cuts;  // bytes within the chunk where a word begins (0 not included)
      const Chunk chunk(chunk_text);
      if (chunk.plain()) {
        const auto it = plain_splits.find(lower(chunk_text));
        if (it != plain_splits.end()) cuts = it->second;
      } else {
        for (std::size_t k = 1; k < chunk.chars.size(); ++k) {
          sc[0] = sc[1] = 0;
          const std::size_t nf = boundary_features(chunk, k, f);
          boundary.score(f, nf, sc);
          if (sc[1] > sc[0]) cuts.push_back(chunk.at[k]);
        }
      }
      std::size_t from = 0;
      cuts.push_back(chunk_text.size());
      for (const std::size_t cut : cuts) {
        if (cut <= from || cut > chunk_text.size()) continue;
        Token t;
        t.start = i + from;
        t.end = i + cut;
        t.space_after = cut == chunk_text.size();
        out.push_back(t);
        from = cut;
      }
      i = j;
    }
    if (!out.empty()) out.back().space_after = true;
    if (words_of != nullptr) {
      words_of->assign(out.size(), {});
      for (std::size_t k = 0; k < out.size(); ++k) {
        const std::string_view form = text.substr(out[k].start, out[k].end - out[k].start);
        const auto it = multi.find(lower(form));
        if (it != multi.end()) {
          (*words_of)[k] = it->second;
          // the case of the token's first letter
          if (!(*words_of)[k].empty() && !form.empty() && form[0] >= 'A' && form[0] <= 'Z') {
            std::string& first = (*words_of)[k][0];
            if (!first.empty() && first[0] >= 'a' && first[0] <= 'z') first[0] = static_cast<char>(first[0] - 'a' + 'A');
          }
        }
      }
    }
    return out;
  }

  /// Where sentences end: after token `k` for each k given (the last token always ends one).
  std::vector<std::size_t> sentence_ends(std::string_view text, const std::vector<Token>& tokens) const {
    std::vector<std::uint64_t> w, sh, first;
    w.reserve(tokens.size());
    for (const Token& t : tokens) {
      const std::string_view form = text.substr(t.start, t.end - t.start);
      w.push_back(hash_text(lower(form)));
      sh.push_back(hash_text(shape(form)));
      std::size_t len = 0;
      first.push_back(static_cast<std::uint64_t>(kind_of(code_point(form, 0, len))));
    }
    std::vector<std::size_t> ends;
    std::uint64_t f[kEndFeatures];
    float sc[2];
    std::size_t since = 0;
    for (std::size_t t = 0; t + 1 < tokens.size(); ++t) {
      ++since;
      sc[0] = sc[1] = 0;
      const std::size_t nf = end_features(w, sh, first, tokens, t, f);
      ending.score(f, nf, sc);
      if (sc[1] > sc[0] || since >= 200) {
        ends.push_back(t);
        since = 0;
      }
    }
    if (!tokens.empty()) ends.push_back(tokens.size() - 1);
    return ends;
  }

  std::vector<int> tag(const std::vector<std::string>& forms) const {
    const TagContext c(forms);
    std::vector<int> out(forms.size(), 0);
    std::vector<float> sc(tags.list.size());
    std::uint64_t f[kTagFeatures];
    std::uint64_t t1 = 0x7374617274ull, t2 = 0x7374617274ull;
    for (std::size_t i = 0; i < forms.size(); ++i) {
      int best = -1;
      const auto it = tag_of.find(forms[i]);
      if (it != tag_of.end()) {
        best = it->second;
      } else {
        std::fill(sc.begin(), sc.end(), 0.0f);
        const std::size_t nf = tag_features(c, i, t1, t2, f);
        tagger.score(f, nf, sc.data());
        best = best_of(sc.data(), static_cast<int>(sc.size()), nullptr);
      }
      out[i] = best;
      t2 = t1;
      t1 = mix(static_cast<std::uint64_t>(best) + 77);
    }
    return out;
  }

  std::string lemma(const std::string& form, int t) const {
    const std::string& name = tags.list[static_cast<std::size_t>(t)];
    if (const auto it = lemma_of.find(form + "\t" + name); it != lemma_of.end()) return it->second;
    const std::string lo = lower(form);
    if (const auto it = lemma_of.find(lo + "\t" + name); it != lemma_of.end()) return it->second;
    std::string base = form;
    for (std::size_t len = 6;; --len) {
      const std::string_view end = suffix(lo, len);
      const auto it = rule_of.find(name + "\t" + std::string(end));
      if (it != rule_of.end()) {
        const std::size_t tab = it->second.find('\t');
        const std::string strip = it->second.substr(0, tab), add = it->second.substr(tab + 1);
        if (strip.size() <= form.size() && lo.compare(lo.size() - strip.size(), strip.size(), strip) == 0) {
          base = form.substr(0, form.size() - strip.size()) + add;
          break;
        }
      }
      if (len == 0) break;
    }
    return keep_case[static_cast<std::size_t>(t)] ? base : lower(base);
  }

  void parse(Sentence& s, const std::vector<int>& tagnums) const {
    const int n = static_cast<int>(s.words.size());
    ParseContext c;
    c.w.reserve(static_cast<std::size_t>(n) + 1);
    for (const Word& w : s.words) c.w.push_back(hash_text(lower(w.form)));
    for (const int t : tagnums) c.p.push_back(mix(static_cast<std::uint64_t>(t) + 991));
    c.w.push_back(0x726f6f74ull);
    c.p.push_back(0x726f6f74ull);
    c.lab.resize(rels.list.size());
    for (std::size_t l = 0; l < rels.list.size(); ++l) c.lab[l] = mix(l + 5003);
    ParseState st(n);
    const int classes_n = classes();
    const int nrel = static_cast<int>(rels.list.size());
    std::vector<float> sc(static_cast<std::size_t>(classes_n));
    std::vector<char> ok(static_cast<std::size_t>(classes_n));
    std::uint64_t f[kParseFeatures];
    while (!st.done()) {
      std::fill(sc.begin(), sc.end(), 0.0f);
      const std::size_t nf = parse_features(st, c, f);
      parser.score(f, nf, sc.data());
      ok[0] = st.can_shift();
      const bool l = st.can_left(), r = st.can_right();
      for (int k = 0; k < nrel; ++k) {
        ok[static_cast<std::size_t>(1 + k)] = l;
        ok[static_cast<std::size_t>(1 + nrel + k)] = r;
      }
      const int move = best_of(sc.data(), classes_n, reinterpret_cast<const bool*>(ok.data()));
      if (move == 0) st.shift();
      else if (move <= nrel) st.reduce_left(move - 1);
      else st.reduce_right(move - 1 - nrel);
    }
    for (int d = 0; d < n; ++d) {
      Word& w = s.words[static_cast<std::size_t>(d)];
      const int h = st.head[static_cast<std::size_t>(d)];
      w.head = h == n ? 0 : h + 1;
      w.rel = h == n ? std::string("root") : rels.list[static_cast<std::size_t>(st.label[static_cast<std::size_t>(d)])];
    }
  }

  void annotate(Sentence& s) const {
    std::vector<std::string> forms;
    forms.reserve(s.words.size());
    for (const Word& w : s.words) forms.push_back(w.form);
    const std::vector<int> t = tag(forms);
    for (std::size_t i = 0; i < s.words.size(); ++i) {
      Word& w = s.words[i];
      const int k = t[i];
      w.upos = upos[static_cast<std::size_t>(k)];
      w.xpos = xpos[static_cast<std::size_t>(k)];
      w.lemma = lemma(w.form, k);
      const auto it = word_feats.find(w.form + "\t" + tags.list[static_cast<std::size_t>(k)]);
      w.feats = it != word_feats.end() ? it->second : feats_of[static_cast<std::size_t>(k)];
    }
    if (!s.words.empty()) parse(s, t);
  }
};

Grammar::Grammar() : p_(std::make_unique<Parts>()) {}
Grammar::~Grammar() = default;
Grammar::Grammar(Grammar&&) noexcept = default;
Grammar& Grammar::operator=(Grammar&&) noexcept = default;

const std::vector<std::string>& Grammar::upos_tags() const { return p_->upos_list; }
const std::vector<std::string>& Grammar::relations() const { return p_->rels.list; }

void Grammar::annotate(Sentence& sentence) const { p_->annotate(sentence); }

std::vector<Sentence> Grammar::read(std::string_view text) const {
  std::vector<std::vector<std::string>> words_of;
  const std::vector<Token> tokens = p_->tokenize(text, &words_of);
  const std::vector<std::size_t> ends = p_->sentence_ends(text, tokens);
  std::vector<Sentence> out;
  out.reserve(ends.size());
  std::size_t from = 0;
  for (const std::size_t last : ends) {
    Sentence s;
    s.text = std::string(text.substr(tokens[from].start, tokens[last].end - tokens[from].start));
    for (std::size_t k = from; k <= last; ++k) {
      const Token& t = tokens[k];
      if (!words_of[k].empty()) {
        MultiWord m;
        m.first = static_cast<int>(s.words.size()) + 1;
        m.form = std::string(text.substr(t.start, t.end - t.start));
        for (const std::string& form : words_of[k]) {
          Word w;
          w.form = form;
          w.start = t.start;
          w.end = t.end;
          w.space_after = false;
          s.words.push_back(std::move(w));
        }
        s.words.back().space_after = t.space_after;
        m.last = static_cast<int>(s.words.size());
        s.multiwords.push_back(std::move(m));
        continue;
      }
      Word w;
      w.form = std::string(text.substr(t.start, t.end - t.start));
      w.start = t.start;
      w.end = t.end;
      w.space_after = t.space_after;
      s.words.push_back(std::move(w));
    }
    p_->annotate(s);
    out.push_back(std::move(s));
    from = last + 1;
  }
  return out;
}

// --- learning ------------------------------------------------------------------------------------------------------

namespace {

/// The tokens a sentence's words were written as: a multiword token's form, or a word's.
struct Surface {
  std::string form;
  std::vector<std::string> words;
  bool space_after = true;
};

std::vector<Surface> surfaces(const Sentence& s) {
  std::vector<Surface> out;
  std::size_t m = 0;
  for (std::size_t i = 0; i < s.words.size();) {
    while (m < s.multiwords.size() && s.multiwords[m].first < static_cast<int>(i) + 1) ++m;
    if (m < s.multiwords.size() && s.multiwords[m].first == static_cast<int>(i) + 1) {
      const MultiWord& mw = s.multiwords[m];
      Surface x;
      x.form = mw.form;
      for (int k = mw.first; k <= mw.last; ++k) x.words.push_back(s.words[static_cast<std::size_t>(k - 1)].form);
      x.space_after = s.words[static_cast<std::size_t>(mw.last - 1)].space_after;
      out.push_back(std::move(x));
      i = static_cast<std::size_t>(mw.last);
      continue;
    }
    Surface x;
    x.form = s.words[i].form;
    x.words = {s.words[i].form};
    x.space_after = s.words[i].space_after;
    out.push_back(std::move(x));
    ++i;
  }
  return out;
}

/// Where in `text` each surface token stands (its first byte), or an empty list when they do not spell it.
std::vector<std::size_t> align(std::string_view text, const std::vector<Surface>& toks) {
  std::vector<std::size_t> at;
  std::size_t pos = 0;
  for (const Surface& t : toks) {
    while (pos < text.size()) {
      std::size_t len = 0;
      if (kind_of(code_point(text, pos, len)) != kSpace) break;
      pos += len;
    }
    if (text.compare(pos, t.form.size(), t.form) != 0) return {};
    at.push_back(pos);
    pos += t.form.size();
  }
  return at;
}

std::string join_words(const std::vector<std::string>& w) {
  std::string s;
  for (const std::string& x : w) s += x;
  return s;
}

}  // namespace

Grammar Grammar::train(const std::vector<Sentence>& treebank, const Options& options) {
  Grammar g;
  Parts& p = *g.p_;
  Rng rng(options.seed);
  std::vector<const Sentence*> data;
  for (const Sentence& s : treebank) {
    if (!s.words.empty()) data.push_back(&s);
  }
  if (data.empty()) throw std::invalid_argument("a grammar learns from sentences, and there are none");

  // -- tokens: from each sentence whose text its tokens spell --
  {
    struct Example {
      std::string chunk;
      std::vector<std::size_t> cuts;
    };
    std::vector<Example> examples;
    std::map<std::string, std::map<std::vector<std::size_t>, int>> plain;  // lower-cased plain chunk: how it was cut
    std::map<std::string, std::map<std::vector<std::string>, int>> multi;
    for (const Sentence* s : data) {
      if (s->text.empty()) continue;
      const std::vector<Surface> toks = surfaces(*s);
      const std::vector<std::size_t> at = align(s->text, toks);
      if (at.empty()) continue;
      // the chunks of the text, and the bytes where a word begins
      std::vector<std::size_t> begins;
      for (std::size_t k = 0; k < toks.size(); ++k) {
        const Surface& t = toks[k];
        begins.push_back(at[k]);
        if (t.words.size() > 1) {
          if (join_words(t.words) == t.form) {
            std::size_t b = at[k];
            for (std::size_t w = 0; w + 1 < t.words.size(); ++w) {
              b += t.words[w].size();
              begins.push_back(b);
            }
          } else {
            std::vector<std::string> lw;
            for (const std::string& w : t.words) lw.push_back(lower(w));
            ++multi[lower(t.form)][lw];
          }
        }
      }
      std::sort(begins.begin(), begins.end());
      const std::string_view text = s->text;
      for (std::size_t i = 0; i < text.size();) {
        std::size_t len = 0;
        if (kind_of(code_point(text, i, len)) == kSpace) {
          i += len;
          continue;
        }
        std::size_t j = i;
        while (j < text.size()) {
          std::size_t l2 = 0;
          if (kind_of(code_point(text, j, l2)) == kSpace) break;
          j += l2;
        }
        Example e;
        e.chunk = std::string(text.substr(i, j - i));
        for (const std::size_t b : begins) {
          if (b > i && b < j) e.cuts.push_back(b - i);
        }
        const Chunk c(e.chunk);
        if (c.plain()) {
          ++plain[lower(e.chunk)][e.cuts];
        } else {
          examples.push_back(std::move(e));
        }
        i = j;
      }
    }
    for (const auto& [chunk, ways] : plain) {
      int total = 0, best = 0;
      const std::vector<std::size_t>* way = nullptr;
      for (const auto& [cuts, n] : ways) {
        total += n;
        if (n > best) {
          best = n;
          way = &cuts;
        }
      }
      if (way != nullptr && !way->empty() && best * 2 > total) p.plain_splits.emplace(chunk, *way);
    }
    for (const auto& [form, ways] : multi) {
      int best = 0;
      const std::vector<std::string>* words = nullptr;
      for (const auto& [w, n] : ways) {
        if (n > best) {
          best = n;
          words = &w;
        }
      }
      if (words != nullptr) p.multi.emplace(form, *words);
    }
    Trainer t(2);
    std::uint64_t f[kBoundaryFeatures];
    float sc[2];
    std::vector<std::size_t> order(examples.size());
    std::iota(order.begin(), order.end(), 0);
    for (int epoch = 0; epoch < options.tokenizer_epochs; ++epoch) {
      rng.shuffle(order);
      for (const std::size_t x : order) {
        const Example& e = examples[x];
        const Chunk c(e.chunk);
        for (std::size_t k = 1; k < c.chars.size(); ++k) {
          const int truth = std::binary_search(e.cuts.begin(), e.cuts.end(), c.at[k]) ? 1 : 0;
          sc[0] = sc[1] = 0;
          const std::size_t nf = boundary_features(c, k, f);
          t.score(f, nf, sc);
          t.update(f, nf, truth, sc[1] > sc[0] ? 1 : 0);
        }
      }
    }
    p.boundary = t.compile();
  }

  // -- sentences: the documents' sentences run together, a space between two in a paragraph, a line break before one
  //    that begins a paragraph --
  {
    struct Run {
      std::vector<std::uint64_t> w, sh, first;
      std::vector<Token> tokens;
      std::vector<char> ends;
    };
    std::vector<Run> runs;
    Run cur;
    const auto close = [&]() {
      if (cur.tokens.size() > 1) runs.push_back(std::move(cur));
      cur = Run{};
    };
    for (const Sentence* s : data) {
      if (s->new_doc) close();
      if (s->new_par && !cur.tokens.empty()) cur.tokens.back().break_after = true;
      if (!cur.tokens.empty()) cur.tokens.back().space_after = true;
      for (const Surface& t : surfaces(*s)) {
        Token tk;
        tk.space_after = t.space_after;
        cur.tokens.push_back(tk);
        cur.w.push_back(hash_text(lower(t.form)));
        cur.sh.push_back(hash_text(shape(t.form)));
        std::size_t len = 0;
        cur.first.push_back(t.form.empty() ? 0 : static_cast<std::uint64_t>(kind_of(code_point(t.form, 0, len))));
        cur.ends.push_back(0);
      }
      if (!cur.ends.empty()) cur.ends.back() = 1;
    }
    close();
    Trainer t(2);
    std::uint64_t f[kEndFeatures];
    float sc[2];
    std::vector<std::size_t> order(runs.size());
    std::iota(order.begin(), order.end(), 0);
    for (int epoch = 0; epoch < options.tokenizer_epochs; ++epoch) {
      rng.shuffle(order);
      for (const std::size_t x : order) {
        const Run& r = runs[x];
        for (std::size_t k = 0; k + 1 < r.tokens.size(); ++k) {
          sc[0] = sc[1] = 0;
          const std::size_t nf = end_features(r.w, r.sh, r.first, r.tokens, k, f);
          t.score(f, nf, sc);
          t.update(f, nf, r.ends[k], sc[1] > sc[0] ? 1 : 0);
        }
      }
    }
    p.ending = t.compile();
  }

  // -- tags --
  std::vector<std::vector<int>> gold_tags(data.size());
  {
    std::map<std::string, std::map<int, int>> seen;  // form: tag counts
    std::map<std::string, std::map<std::string, int>> uposes;
    for (std::size_t s = 0; s < data.size(); ++s) {
      for (const Word& w : data[s]->words) {
        const int t = p.tags.add(w.upos + "\t" + w.xpos);
        gold_tags[s].push_back(t);
        ++seen[w.form][t];
      }
    }
    for (const std::string& name : p.tags.list) {
      const std::size_t tab = name.find('\t');
      p.upos.push_back(name.substr(0, tab));
      p.xpos.push_back(name.substr(tab + 1));
    }
    {
      std::vector<std::string> u = p.upos;
      std::sort(u.begin(), u.end());
      u.erase(std::unique(u.begin(), u.end()), u.end());
      p.upos_list = u;
    }
    for (const auto& [form, counts] : seen) {
      int total = 0, best = 0, which = -1;
      for (const auto& [t, n] : counts) {
        total += n;
        if (n > best) {
          best = n;
          which = t;
        }
      }
      if (total >= 20 && static_cast<double>(best) / total >= 0.97) p.tag_of.emplace(form, which);
    }
  }
  const int ntags = static_cast<int>(p.tags.list.size());
  const auto train_tagger = [&](const std::vector<std::size_t>& on) {
    Trainer t(ntags);
    std::vector<float> sc(static_cast<std::size_t>(ntags));
    std::uint64_t f[kTagFeatures];
    std::vector<std::size_t> order = on;
    for (int epoch = 0; epoch < options.tagger_epochs; ++epoch) {
      rng.shuffle(order);
      for (const std::size_t s : order) {
        std::vector<std::string> forms;
        for (const Word& w : data[s]->words) forms.push_back(w.form);
        const TagContext c(forms);
        std::uint64_t t1 = 0x7374617274ull, t2 = 0x7374617274ull;
        for (std::size_t i = 0; i < forms.size(); ++i) {
          const int truth = gold_tags[s][i];
          int guess = -1;
          if (const auto it = p.tag_of.find(forms[i]); it != p.tag_of.end()) {
            guess = it->second;
          } else {
            std::fill(sc.begin(), sc.end(), 0.0f);
            const std::size_t nf = tag_features(c, i, t1, t2, f);
            t.score(f, nf, sc.data());
            guess = best_of(sc.data(), ntags, nullptr);
            t.update(f, nf, truth, guess);
          }
          t2 = t1;
          t1 = mix(static_cast<std::uint64_t>(guess) + 77);
        }
      }
    }
    return t.compile();
  };
  std::vector<std::size_t> everyone(data.size());
  std::iota(everyone.begin(), everyone.end(), 0);
  p.tagger = train_tagger(everyone);

  // the tags the parser learns from: each fold tagged by a tagger that has not seen it
  std::vector<std::vector<int>> parse_tags = gold_tags;
  if (options.folds >= 2) {
    const std::size_t k = static_cast<std::size_t>(options.folds);
    Model keep = std::move(p.tagger);
    for (std::size_t fold = 0; fold < k; ++fold) {
      std::vector<std::size_t> rest;
      for (std::size_t s = 0; s < data.size(); ++s) {
        if (s % k != fold) rest.push_back(s);
      }
      p.tagger = train_tagger(rest);
      for (std::size_t s = fold; s < data.size(); s += k) {
        std::vector<std::string> forms;
        for (const Word& w : data[s]->words) forms.push_back(w.form);
        parse_tags[s] = p.tag(forms);
      }
    }
    p.tagger = std::move(keep);
  }

  // -- lemmas and features --
  {
    std::map<std::string, std::map<std::string, int>> lemmas, rules, wfeats;
    std::vector<std::array<int, 2>> cases(static_cast<std::size_t>(ntags), {0, 0});
    std::vector<std::map<std::string, int>> tfeats(static_cast<std::size_t>(ntags));
    for (std::size_t s = 0; s < data.size(); ++s) {
      for (std::size_t i = 0; i < data[s]->words.size(); ++i) {
        const Word& w = data[s]->words[i];
        const int t = gold_tags[s][i];
        const std::string& name = p.tags.list[static_cast<std::size_t>(t)];
        if (w.lemma.empty() || w.lemma == "_") continue;
        ++lemmas[w.form + "\t" + name][w.lemma];
        ++wfeats[w.form + "\t" + name][w.feats];
        ++tfeats[static_cast<std::size_t>(t)][w.feats];
        const std::string lf = lower(w.form), ll = lower(w.lemma);
        std::size_t same = 0;
        while (same < lf.size() && same < ll.size() && lf[same] == ll[same]) ++same;
        // whole characters only
        while (same > 0 && same < lf.size() && (static_cast<unsigned char>(lf[same]) & 0xC0) == 0x80) --same;
        const std::string strip = lf.substr(same), add = ll.substr(same);
        const std::string rule = strip + "\t" + add;
        for (std::size_t len = 0; len <= 6; ++len) {
          const std::string_view end = suffix(lf, len);
          if (end.size() < strip.size()) continue;
          ++rules[name + "\t" + std::string(end)][rule];
          if (end.size() == lf.size()) break;
        }
        // whether the tag keeps a word's capitals in its lemma: learned from the words that have capitals
        if (lf != w.form) {
          const std::string kept = w.form.substr(0, w.form.size() >= strip.size() ? w.form.size() - strip.size() : 0) + add;
          if (kept == w.lemma) cases[static_cast<std::size_t>(t)][1] += 1;
          else if (lower(kept) == w.lemma) cases[static_cast<std::size_t>(t)][0] += 1;
        }
      }
    }
    const auto most = [](const std::map<std::string, int>& m) {
      const std::string* best = nullptr;
      int n = -1;
      for (const auto& [k, c] : m) {
        if (c > n) {
          n = c;
          best = &k;
        }
      }
      return best == nullptr ? std::string() : *best;
    };
    for (const auto& [k, m] : lemmas) p.lemma_of.emplace(k, most(m));
    for (const auto& [k, m] : rules) p.rule_of.emplace(k, most(m));
    for (const auto& [k, m] : wfeats) p.word_feats.emplace(k, most(m));
    for (int t = 0; t < ntags; ++t) {
      p.keep_case.push_back(cases[static_cast<std::size_t>(t)][1] > cases[static_cast<std::size_t>(t)][0] ? 1 : 0);
      std::string f = most(tfeats[static_cast<std::size_t>(t)]);
      p.feats_of.push_back(f.empty() ? std::string("_") : f);
    }
  }

  // -- relations --
  {
    struct Example {
      std::size_t s;
      std::vector<int> heads;  // 0 .. n-1, n for the root
      std::vector<int> labels;
    };
    std::vector<Example> examples;
    for (std::size_t s = 0; s < data.size(); ++s) {
      const Sentence& x = *data[s];
      const int n = static_cast<int>(x.words.size());
      Example e;
      e.s = s;
      bool ok = true;
      for (const Word& w : x.words) {
        if (w.head < 0 || w.rel.empty() || w.rel == "_") ok = false;
        e.heads.push_back(w.head == 0 ? n : w.head - 1);
        e.labels.push_back(w.head == 0 ? -1 : p.rels.add(w.rel));
      }
      if (!ok || !is_tree(e.heads)) continue;
      projectivize(e.heads);
      examples.push_back(std::move(e));
    }
    const int nrel = static_cast<int>(p.rels.list.size());
    const int classes_n = p.classes();
    Trainer t(classes_n);
    std::vector<float> sc(static_cast<std::size_t>(classes_n));
    std::vector<char> ok(static_cast<std::size_t>(classes_n)), free(static_cast<std::size_t>(classes_n));
    std::uint64_t f[kParseFeatures];
    std::vector<std::size_t> order(examples.size());
    std::iota(order.begin(), order.end(), 0);
    for (int epoch = 0; epoch < options.parser_epochs; ++epoch) {
      rng.shuffle(order);
      for (const std::size_t x : order) {
        const Example& e = examples[x];
        const Sentence& sent = *data[e.s];
        const int n = static_cast<int>(sent.words.size());
        std::vector<std::vector<int>> kids(static_cast<std::size_t>(n) + 1);
        for (int d = 0; d < n; ++d) kids[static_cast<std::size_t>(e.heads[static_cast<std::size_t>(d)])].push_back(d);
        ParseContext c;
        for (const Word& w : sent.words) c.w.push_back(hash_text(lower(w.form)));
        for (const int tg : parse_tags[e.s]) c.p.push_back(mix(static_cast<std::uint64_t>(tg) + 991));
        c.w.push_back(0x726f6f74ull);
        c.p.push_back(0x726f6f74ull);
        c.lab.resize(static_cast<std::size_t>(nrel));
        for (int l = 0; l < nrel; ++l) c.lab[static_cast<std::size_t>(l)] = mix(static_cast<std::uint64_t>(l) + 5003);
        ParseState st(n);
        const auto gh = [&](int d) { return e.heads[static_cast<std::size_t>(d)]; };
        while (!st.done()) {
          std::fill(sc.begin(), sc.end(), 0.0f);
          const std::size_t nf = parse_features(st, c, f);
          t.score(f, nf, sc.data());
          const bool can_s = st.can_shift(), can_l = st.can_left(), can_r = st.can_right();
          ok[0] = can_s;
          for (int k = 0; k < nrel; ++k) {
            ok[static_cast<std::size_t>(1 + k)] = can_l;
            ok[static_cast<std::size_t>(1 + nrel + k)] = can_r;
          }
          // the cost of each move: the gold arcs it makes impossible
          const int s0 = st.stack.empty() ? -1 : st.stack.back();
          const int s1 = st.stack.size() >= 2 ? st.stack[st.stack.size() - 2] : -1;
          const int b = st.i;
          int cost_s = 0, cost_l = 0, cost_r = 0;
          if (can_s) {
            for (const int d : kids[static_cast<std::size_t>(b)]) cost_s += st.on_stack[static_cast<std::size_t>(d)] ? 1 : 0;
            const int h = gh(b);
            if (h != s0 && h < n && st.on_stack[static_cast<std::size_t>(h)]) cost_s += 1;
          }
          if (s0 >= 0) {
            int lost = 0;
            for (const int d : kids[static_cast<std::size_t>(s0)]) lost += d >= b ? 1 : 0;
            const int h = gh(s0);
            cost_l = lost + ((h != b && (h == s1 || h > b)) ? 1 : 0);
            cost_r = lost + ((h != s1 && h >= b) ? 1 : 0);
          }
          bool any = false;
          free[0] = can_s && cost_s == 0;
          any = any || free[0];
          const int h0 = s0 >= 0 ? gh(s0) : -2;
          const int lab0 = s0 >= 0 ? e.labels[static_cast<std::size_t>(s0)] : -1;
          for (int k = 0; k < nrel; ++k) {
            const bool fl = can_l && cost_l == 0 && (h0 != b || h0 == n || lab0 == k);
            const bool fr = can_r && cost_r == 0 && (h0 != s1 || lab0 == k);
            free[static_cast<std::size_t>(1 + k)] = fl;
            free[static_cast<std::size_t>(1 + nrel + k)] = fr;
            any = any || fl || fr;
          }
          const int guess = best_of(sc.data(), classes_n, reinterpret_cast<const bool*>(ok.data()));
          int best = any ? best_of(sc.data(), classes_n, reinterpret_cast<const bool*>(free.data())) : guess;
          if (!free[static_cast<std::size_t>(guess)] && any) {
            t.update(f, nf, best, guess);
          } else {
            t.update(f, nf, guess, guess);
          }
          const int move = (epoch >= 1 && rng.unit() < 0.9) || !any ? guess : best;
          if (move == 0) st.shift();
          else if (move <= nrel) st.reduce_left(move - 1);
          else st.reduce_right(move - 1 - nrel);
        }
      }
    }
    p.parser = t.compile();
  }
  return g;
}

// --- saving and loading --------------------------------------------------------------------------------------------

namespace {
constexpr char kMagic[8] = {'C', 'F', 'G', 'R', 'A', 'M', 'M', 'R'};
constexpr std::uint64_t kFormat = 2;

template <class Map>
void save_map(Writer& w, const Map& m) {
  std::vector<std::pair<std::string, typename Map::mapped_type>> v(m.begin(), m.end());
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  w.var(v.size());
  for (const auto& [k, x] : v) {
    w.text(k);
    if constexpr (std::is_same_v<typename Map::mapped_type, std::string>) {
      w.text(x);
    } else if constexpr (std::is_same_v<typename Map::mapped_type, int>) {
      w.var(static_cast<std::uint64_t>(x));
    } else if constexpr (std::is_same_v<typename Map::mapped_type, std::vector<std::size_t>>) {
      w.var(x.size());
      for (const std::size_t b : x) w.var(b);
    } else {
      w.var(x.size());
      for (const std::string& s : x) w.text(s);
    }
  }
}
}  // namespace

std::string Grammar::save() const {
  const Parts& p = *p_;
  Writer w;
  w.out.append(kMagic, 8);
  w.var(kFormat);
  p.boundary.save(w);
  save_map(w, p.plain_splits);
  save_map(w, p.multi);
  p.ending.save(w);
  p.tags.save(w);
  save_map(w, p.tag_of);
  p.tagger.save(w);
  save_map(w, p.lemma_of);
  save_map(w, p.rule_of);
  w.var(p.keep_case.size());
  for (const char c : p.keep_case) w.u8(static_cast<std::uint8_t>(c));
  w.var(p.feats_of.size());
  for (const std::string& f : p.feats_of) w.text(f);
  save_map(w, p.word_feats);
  p.rels.save(w);
  p.parser.save(w);
  return w.out;
}

Grammar Grammar::load(std::string_view bytes) {
  Grammar g;
  Parts& p = *g.p_;
  Reader r{bytes};
  r.need(8);
  if (bytes.substr(0, 8) != std::string_view(kMagic, 8)) r.bad("the bytes do not begin as a grammar's");
  r.at = 8;
  if (r.var() != kFormat) r.bad("a grammar of another format");
  p.boundary = Model::load(r);
  if (p.boundary.classes != 2) r.bad("a token model");
  {
    const std::size_t n = r.count(bytes.size());
    for (std::size_t i = 0; i < n; ++i) {
      std::string k = r.text();
      std::vector<std::size_t> cuts(r.count(k.size()));
      for (std::size_t& c : cuts) c = r.count(k.size());
      p.plain_splits.emplace(std::move(k), std::move(cuts));
    }
  }
  {
    const std::size_t n = r.count(bytes.size());
    for (std::size_t i = 0; i < n; ++i) {
      std::string k = r.text();
      std::vector<std::string> words(r.count(bytes.size()));
      for (std::string& x : words) x = r.text();
      p.multi.emplace(std::move(k), std::move(words));
    }
  }
  p.ending = Model::load(r);
  if (p.ending.classes != 2) r.bad("a sentence model");
  p.tags.load(r);
  if (p.tags.list.empty()) r.bad("no tags");
  for (const std::string& name : p.tags.list) {
    const std::size_t tab = name.find('\t');
    if (tab == std::string::npos) r.bad("a tag");
    p.upos.push_back(name.substr(0, tab));
    p.xpos.push_back(name.substr(tab + 1));
  }
  {
    std::vector<std::string> u = p.upos;
    std::sort(u.begin(), u.end());
    u.erase(std::unique(u.begin(), u.end()), u.end());
    p.upos_list = u;
  }
  const std::size_t ntags = p.tags.list.size();
  {
    const std::size_t n = r.count(bytes.size());
    for (std::size_t i = 0; i < n; ++i) {
      std::string k = r.text();
      const std::size_t t = r.count(ntags - 1);
      p.tag_of.emplace(std::move(k), static_cast<int>(t));
    }
  }
  p.tagger = Model::load(r);
  if (p.tagger.classes != static_cast<int>(ntags)) r.bad("a tag model");
  const auto load_texts = [&](std::unordered_map<std::string, std::string>& m) {
    const std::size_t n = r.count(bytes.size());
    for (std::size_t i = 0; i < n; ++i) {
      std::string k = r.text();
      m.emplace(std::move(k), r.text());
    }
  };
  load_texts(p.lemma_of);
  load_texts(p.rule_of);
  for (const auto& [k, v] : p.rule_of) {
    if (v.find('\t') == std::string::npos) r.bad("a lemma rule");
  }
  if (r.count(ntags) != ntags) r.bad("the cases of the tags");
  for (std::size_t t = 0; t < ntags; ++t) p.keep_case.push_back(static_cast<char>(r.u8() != 0));
  if (r.count(ntags) != ntags) r.bad("the features of the tags");
  for (std::size_t t = 0; t < ntags; ++t) p.feats_of.push_back(r.text());
  load_texts(p.word_feats);
  p.rels.load(r);
  p.parser = Model::load(r);
  if (p.parser.classes != p.classes()) r.bad("a relation model");
  if (r.at != bytes.size()) r.bad("bytes after the grammar");
  return g;
}

// --- scores --------------------------------------------------------------------------------------------------------

Scores Grammar::evaluate(const std::vector<Sentence>& gold) const {
  Scores sc;
  std::size_t upos = 0, xpos = 0, lemma = 0, uas = 0, las = 0;
  for (const Sentence& g : gold) {
    if (g.words.empty()) continue;
    Sentence s = g;
    annotate(s);
    for (std::size_t i = 0; i < s.words.size(); ++i) {
      const Word& a = s.words[i];
      const Word& b = g.words[i];
      ++sc.words;
      upos += a.upos == b.upos;
      xpos += a.xpos == b.xpos;
      lemma += a.lemma == b.lemma;
      uas += a.head == b.head;
      las += a.head == b.head && a.rel == b.rel;
    }
  }
  if (sc.words > 0) {
    const double n = static_cast<double>(sc.words);
    sc.upos = upos / n;
    sc.xpos = xpos / n;
    sc.lemma = lemma / n;
    sc.uas = uas / n;
    sc.las = las / n;
  }
  // tokens and sentences: the documents' text read again
  std::size_t gold_tok = 0, read_tok = 0, both_tok = 0, gold_sent = 0, read_sent = 0, both_sent = 0;
  std::string text;
  std::vector<std::pair<std::size_t, std::size_t>> words, sentences;
  const auto flush = [&]() {
    if (text.empty()) return;
    const std::vector<Sentence> got = read(text);
    std::vector<std::pair<std::size_t, std::size_t>> rw, rs;
    for (const Sentence& s : got) {
      if (s.words.empty()) continue;
      rs.emplace_back(s.words.front().start, s.words.back().end);
      for (const Word& w : s.words) rw.emplace_back(w.start, w.end);
    }
    std::sort(rw.begin(), rw.end());
    std::sort(words.begin(), words.end());
    std::sort(rs.begin(), rs.end());
    std::sort(sentences.begin(), sentences.end());
    std::vector<std::pair<std::size_t, std::size_t>> common;
    std::set_intersection(rw.begin(), rw.end(), words.begin(), words.end(), std::back_inserter(common));
    gold_tok += words.size();
    read_tok += rw.size();
    both_tok += common.size();
    common.clear();
    std::set_intersection(rs.begin(), rs.end(), sentences.begin(), sentences.end(), std::back_inserter(common));
    gold_sent += sentences.size();
    read_sent += rs.size();
    both_sent += common.size();
    text.clear();
    words.clear();
    sentences.clear();
  };
  for (const Sentence& g : gold) {
    if (g.new_doc) flush();
    if (g.text.empty() || g.words.empty()) {
      flush();
      continue;
    }
    const std::vector<Surface> toks = surfaces(g);
    const std::vector<std::size_t> at = align(g.text, toks);
    if (at.empty()) {
      flush();
      continue;
    }
    if (!text.empty()) text += g.new_par ? "\n" : " ";
    const std::size_t base = text.size();
    text += g.text;
    for (std::size_t k = 0; k < toks.size(); ++k) {
      const Surface& t = toks[k];
      if (t.words.size() > 1 && join_words(t.words) == t.form) {
        std::size_t b = base + at[k];
        for (const std::string& w : t.words) {
          words.emplace_back(b, b + w.size());
          b += w.size();
        }
      } else {
        for (std::size_t w = 0; w < t.words.size(); ++w) words.emplace_back(base + at[k], base + at[k] + t.form.size());
      }
    }
    sentences.emplace_back(base + at.front(), base + at.back() + toks.back().form.size());
  }
  flush();
  const auto f1 = [](std::size_t g, std::size_t r, std::size_t b) {
    return g + r == 0 ? 0.0 : 2.0 * static_cast<double>(b) / static_cast<double>(g + r);
  };
  sc.tokens = f1(gold_tok, read_tok, both_tok);
  sc.sentences = f1(gold_sent, read_sent, both_sent);
  return sc;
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
  const std::uint64_t digest = hash_text(bytes);
  const auto same = [&](const Installed* x) -> std::string {
    if (x->digest == digest && x->size == bytes.size()) return "";
    return "the name `" + name + "` holds another grammar already";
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

// --- packed forms --------------------------------------------------------------------------------------------------

namespace {
void put_int(Writer& w, std::int64_t v) { w.var((static_cast<std::uint64_t>(v) << 1) ^ static_cast<std::uint64_t>(v >> 63)); }
void put_float(Writer& w, double d) {
  std::uint64_t b = 0;
  std::memcpy(&b, &d, 8);
  w.u64(b);
}
}  // namespace

std::string pack_sentences(const std::vector<Sentence>& sentences) {
  Writer w;
  w.var(sentences.size());
  for (const Sentence& s : sentences) {
    put_int(w, s.words.empty() ? 0 : static_cast<std::int64_t>(s.words.front().start));
    put_int(w, s.words.empty() ? 0 : static_cast<std::int64_t>(s.words.back().end));
    w.var(s.words.size());
    for (const Word& x : s.words) {
      w.text(x.form);
      w.text(x.lemma);
      w.text(x.upos);
      w.text(x.xpos);
      w.text(x.feats);
      put_int(w, x.head);
      w.text(x.rel);
      put_int(w, static_cast<std::int64_t>(x.start));
      put_int(w, static_cast<std::int64_t>(x.end));
    }
  }
  return w.out;
}

std::string pack_scores(const Scores& sc) {
  Writer w;
  put_int(w, static_cast<std::int64_t>(sc.words));
  for (const double d : {sc.upos, sc.xpos, sc.lemma, sc.uas, sc.las, sc.tokens, sc.sentences}) put_float(w, d);
  return w.out;
}

}  // namespace conforma::grammar
