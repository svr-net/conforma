// Conforma - link grammars: text read by a grammar written as rules, with no weights and nothing learned.
//
// A link grammar ("Parsing English with a Link Grammar", 1991) is a dictionary: each word with a
// formula of connectors, the links it can make to the words on its left (-) and on its right (+). A sentence is read
// when each word takes one way of satisfying its formula (a disjunct), every connector of it is joined to a matching
// connector of another word, and the links neither cross nor leave a word apart. Such a set of links is a linkage; a
// sentence can have several, and the dictionary's costs (in square brackets) say which ways of reading it are less
// usual. What the links are, and so what kinds of relation a text holds, is the dictionary's: nothing in this file
// knows a language.
//
// The dictionary is read in the format of the Link Grammar project's dictionaries (https://github.com/opencog/link-grammar,
// data/<language>/4.0.dict and the files beside it): entries `words: formula;` with `&` (and), `or`, `{}` (optional),
// `[]` (a cost of 1, or of the number or dialect name after it), `@` (a connector that joins one or more links),
// connectors whose name is upper-case letters and then a subscript of lower-case letters and `*`, `h` and `d` marking
// the head and the dependent, `<macros>`, word files (`/en/words/...`), idioms (`kind_of`), `#define`,
// `UNLIMITED-CONNECTORS` and `LENGTH-LIMIT-n`; the affix file (punctuation and suffixes split from words, quotation
// marks and bullets), the regex file (the classes of words the dictionary does not list: numbers, capitalized words,
// words ending in -ing), the dialect file (the costs of the named brackets) and the knowledge file (the checks of a
// whole linkage: links that start a domain, and rules on the links a domain must hold, may not hold, must close in a
// cycle or may not reach past).
//
// Reading a text: here it is split into sentences (at the end of a line, and after a token that ends one, before a token
// that may begin one) and each sentence into tokens by the affix file (`sentences`); a word the dictionary does not list
// is given its class by the regex file (`class_of`); and a linkage is checked as a whole by the knowledge file
// (`acceptable`). The sentences' linkages are found by std:links, a program in Conforma: it puts the dictionary
// (`dictionary`) into a space and reads every sentence from that space.
//
// A compiled grammar is bytes (`save`, `load`); loading the same bytes gives the same grammar on every machine. Its
// functions are const: one grammar may be used on any number of threads at once.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace conforma::links {

/// A token of a text: as written, and its bytes in the text (end excluded).
struct LinkToken {
  std::string form;
  std::size_t start = 0;
  std::size_t end = 0;
};

/// What a compiled grammar holds (links.cpp).
struct GrammarParts;

class Grammar {
 public:
  Grammar();
  ~Grammar();
  Grammar(Grammar&&) noexcept;
  Grammar& operator=(Grammar&&) noexcept;

  /// A grammar compiled from a dictionary's files: `files` maps each file's path ("en/4.0.dict", "en/words/words.n.1")
  /// to its text, and `language` names the directory of the dictionary ("en"). Its 4.0.dict is required; 4.0.affix,
  /// 4.0.regex, 4.0.dialect and 4.0.knowledge are read when present. Throws std::invalid_argument saying what is wrong and where.
  static Grammar compile(const std::map<std::string, std::string>& files, const std::string& language);

  /// The grammar as bytes, and a grammar from bytes (throws std::runtime_error saying what is wrong with them).
  std::string save() const;
  static Grammar load(std::string_view bytes);

  /// The sentences of a text as tokens: cut at the end of a line, and after a token that ends a sentence before a token
  /// that may begin one; each token split by the affix file.
  std::vector<std::vector<LinkToken>> sentences(std::string_view text) const;
  /// Whether a linkage of a sentence of `words` words passes the whole-sentence checks of the grammar's knowledge file:
  /// `ends[k]` are the words link `k` joins (left first) and `labels[k]` its name.
  bool acceptable(int words, const std::vector<std::pair<int, int>>& ends, const std::vector<std::string>& labels) const;

  /// What the grammar holds: the number of words it lists, of entries, and its connector names.
  std::size_t word_count() const;
  std::size_t entry_count() const;
  std::vector<std::string> link_names() const;
  /// The entries the dictionary lists for a word as written ("dogs" -> "dogs.n"), in the order of the dictionary: none for
  /// a word it does not list (its classes are not looked at: `class_of`).
  std::vector<std::string> entries_of(const std::string& word) const;

  /// The whole dictionary, packed for `unpack` into `Dictionary` of std:links: its upper parts, its connectors, its
  /// formulas as nodes, its entries, its words (by spelling) with their entries, the entries of the walls and of an
  /// unknown word, the pairs of connectors that join, and the knowledge file's rules, a line each: what a line is of
  /// ("needs", "bars", "starts", "loop", ..), then the names of links it says it of.
  std::string dictionary() const;
  /// The name of the first word class of the dictionary whose patterns a word not in the dictionary matches
  /// ("<CAPITALIZED-WORDS>"), its entries being those the dictionary lists under that name; "" when it matches none.
  std::string class_of(const std::string& word) const;

 private:

  std::unique_ptr<GrammarParts> p_;
};

/// The grammars a program has loaded, each under its name for the rest of the program: a list that only grows, joined
/// with a compare-exchange, so that reading takes no lock. `install` returns "" once `name` holds the grammar of
/// `bytes` (also when the same bytes were loaded under it before); otherwise why not. `installed` is null for a name that
/// holds none.
std::string install(const std::string& name, std::string_view bytes);
const Grammar* installed(std::string_view name);

/// Sentences as tokens in the packed form of `List<List<LinkToken>>` of std:links.
std::string pack_tokens(const std::vector<std::vector<LinkToken>>& sentences);

}  // namespace conforma::links
