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
// Reading a text: it is split into sentences (at the end of a line, and after a token that ends one, before a token that
// may begin one), each sentence into tokens by the affix file, each token given the dictionary's entries for it (or for
// its class; a capitalized word where capitals are a convention, first or after a full stop, a colon or a quotation
// mark, also as its lower-case word). Connectors that no linkage could use are pruned, and so are those of the knowledge
// file's rules that no pair of the sentence's connectors could satisfy. Then the linkages with the fewest words left
// unlinked (null words) are tried, cheapest first, for those that pass the knowledge file's checks; when none of
// `Options::tries` of them passes, those with one more null word, and so on. Those that pass at the least cost any
// passing one has are kept: every link any of them has is given, with the share of them that have it (1 when all do).
// No linkage is chosen over another the dictionary costs the same, and the same text gives the same linkages.
//
// A compiled grammar is bytes (`save`, `load`); loading the same bytes gives the same grammar on every machine. Reading
// is const: one grammar may be read from on any number of threads at once.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace conforma::links {

/// A word of a sentence as read. The first word of a sentence is the dictionary's LEFT-WALL and the last its RIGHT-WALL,
/// when it has them (their `form` is their name, and they take no bytes of the text: `start` == `end`).
struct Word {
  std::string form;                  ///< as written: one token of the text
  std::size_t start = 0;             ///< its bytes in the text (end excluded)
  std::size_t end = 0;
  std::vector<std::string> entries;  ///< the dictionary entries it was read as ("dog.n"), in the kept linkages
  std::vector<double> shares;        ///< for each entry, the share of the kept linkages that read it so
  double linked = 0;                 ///< the share of the kept linkages in which it is linked (1 - its share as a null word)
  bool guessed = false;              ///< the dictionary lists no entry for it: read by its class (a regex) or as unknown
};

/// A link of the kept linkages.
struct Link {
  int left = 0;           ///< the words it joins, by their number in the sentence (left < right)
  int right = 0;
  std::string label;      ///< the link's name: its connectors' upper-case part and subscript ("Ss", "MVp", "Js")
  /// Which end is the head, when the connectors mark it (`h`, `d`): 1 the left word, -1 the right word, 0 unmarked.
  int head = 0;
  double share = 0;       ///< the share of the kept linkages that have this link
};

struct Sentence {
  std::size_t start = 0;  ///< its bytes in the text
  std::size_t end = 0;
  std::vector<Word> words;
  std::vector<Link> links;
  int nulls = 0;          ///< the words every kept linkage leaves unlinked
  double cost = 0;        ///< the cost of the kept linkages
  double linkages = 0;    ///< how many linkages were kept (`Options::tries` at most); 0 when none was found
  /// Whether the kept linkages pass the grammar's checks of a whole linkage (its knowledge file): they are those of the
  /// least cost that pass. False when none of those tried passed: then they are those of the least cost.
  bool passes = true;
  /// False when the sentence was not read whole: longer than the most words a sentence may have (`max_words`), it was
  /// read in parts at its punctuation; or the work it took passed the limit, and it was read with the words it could.
  bool whole = true;
};

/// A word of a sentence read with sets (`Grammar::read_sets`): as written, where it is, the dictionary entries some
/// kept linkage reads it as, and whether the dictionary lists no entry for it.
struct ReadWord {
  std::string form;
  std::size_t start = 0;
  std::size_t end = 0;
  std::vector<std::string> entries;
  bool guessed = false;
};

/// A link some kept linkage has: the words it joins (left < right), its name, which end is the head when the
/// connectors mark it (1 the left word, -1 the right one, 0 unmarked), and whether every kept linkage has it.
struct ReadLink {
  int left = 0;
  int right = 0;
  std::string label;
  int head = 0;
  bool sure = false;
};

/// A sentence read with sets. The kept linkages are every linkage the dictionary allows at the least cost: those that
/// link every word when there are any; else, for each set of words left out that holds no other such set, those that
/// leave out just it, at the least cost of doing so. No linkage is put before another and none is counted.
struct Reading {
  std::size_t start = 0;
  std::size_t end = 0;
  std::vector<ReadWord> words;
  std::vector<ReadLink> links;
  std::vector<int> left_out;  ///< the words some kept linkage leaves out
  /// Whether the kept linkages pass the knowledge file's checks of a whole linkage: they are those that do, of the
  /// linkages above; false when none does, and then they are all of them.
  bool passes = true;
  /// Whether every kept linkage was checked against the knowledge file; false when there were more than the bound on
  /// work (`Options::max_work`) lets be walked one by one: then the kept linkages are every least-cost linkage.
  bool checked = true;
  /// False when the sentence was read in parts: longer than `Options::max_words`, or taking more than
  /// `Options::max_work`, it was cut after the punctuation nearest its middle.
  bool whole = true;
};

struct Options {
  /// The most words (tokens, walls included) a sentence is read with at once; longer ones are read in parts.
  std::size_t max_words = 96;
  /// The most entries of the count table one sentence may make before its reading stops.
  std::size_t max_work = std::size_t{1} << 22;
  /// The most linkages of a sentence tried, cheapest first, for those that pass the grammar's checks of a whole linkage.
  std::size_t tries = 100000;
  /// The most words of a sentence left unlinked. A sentence that needs more is cut in two after the punctuation nearest
  /// its middle, and each half is read the same way; a part with no punctuation to cut after is left unread.
  std::size_t max_nulls = 3;
  /// The threads `Grammar::read_sets` reads sentences on; 0 for every core.
  std::size_t threads = 0;
};

/// A token of a text: as written, and its bytes in the text (end excluded).
struct LinkToken {
  std::string form;
  std::size_t start = 0;
  std::size_t end = 0;
};

/// A sentence's words with every way the dictionary lets each of them link, once the connectors no linkage of the
/// sentence could use are pruned: what a program needs to find the sentence's linkages itself.
struct Prepared {
  /// A connector: its name's upper-case part and subscript, and which end of its link it is ('h' the head, 'd' the
  /// dependent, 0 neither). Two connectors join when their upper-case parts are the same, their subscripts agree letter
  /// by letter where both have one (a '*' agrees with any), and they are not both heads or both dependents.
  struct Connector {
    std::string upper;
    std::string lower;
    char head = 0;
  };
  /// A list of a disjunct's connectors on one side, farthest first, as a linked list: list 0 is the empty one, list i
  /// holds connector `con` and then list `next`. `multi` when the connector may join more than one link (`@`); `reach`
  /// the farthest it may link, in words; `nearest` the nearest word it may link: on the right the least, on the left the
  /// greatest.
  struct List {
    int con = 0;
    int next = 0;
    bool multi = false;
    int reach = 0;
    int nearest = 0;
  };
  /// A disjunct: a way of satisfying the formula of an entry (`entries[entry]`, "dog.n") of word `word`, with its lists
  /// to the left and to the right, and its cost: the sum of the dictionary's brackets around what it takes (0 for a
  /// usual way of using the word).
  struct Disjunct {
    int word = 0;
    int entry = 0;
    int left = 0;
    int right = 0;
    double cost = 0;
  };
  std::size_t start = 0;  ///< the sentence's bytes in the text
  std::size_t end = 0;
  std::vector<Word> words;  ///< walls included; their entries, shares and linked are left empty
  std::vector<Connector> connectors;
  std::vector<List> lists;  ///< lists[0] is the empty list
  std::vector<Disjunct> disjuncts;
  std::vector<std::string> entries;
  /// False when writing a word's formula out passed the most disjuncts a word may have: then there are no disjuncts.
  bool fits = true;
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

  /// The sentences of a text, each with its words and the links of its kept linkages.
  std::vector<Sentence> read(std::string_view text, const Options& options = {}) const;

  /// The sentences of a text as tokens, split as `read` splits them.
  std::vector<std::vector<LinkToken>> sentences(std::string_view text) const;
  /// A sentence's (or any run of tokens') words with the ways the dictionary lets each link, pruned.
  /// The sentences of `text`, each read with sets (`Reading`).
  std::vector<Reading> read_sets(std::string_view text, const Options& options = {}) const;
  /// Whether a linkage of a sentence of `words` words passes the whole-sentence checks of the grammar's knowledge file:
  /// `ends[k]` are the words link `k` joins (left first) and `labels[k]` its name.
  bool acceptable(int words, const std::vector<std::pair<int, int>>& ends, const std::vector<std::string>& labels) const;
  Prepared prepare(const std::vector<LinkToken>& tokens) const;

  /// What the grammar holds: the number of words it lists, of entries, and its connector names.
  std::size_t word_count() const;
  std::size_t entry_count() const;
  std::vector<std::string> link_names() const;
  /// The entries the dictionary lists for a word as written ("dogs" -> "dogs.n"), in the order of the dictionary: none for
  /// a word it does not list (its classes, which `read` gives such a word, are not looked at).
  std::vector<std::string> entries_of(const std::string& word) const;

  /// The whole dictionary, packed for `unpack` into `Dictionary` of std:links: its upper parts, its connectors, its
  /// formulas as nodes, its entries, its words (by spelling) with their entries, its word classes with theirs, the
  /// entries of the walls and of an unknown word, and the pairs of connectors that join.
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

/// Sentences in the packed form of `List<Linkage>` of std:links, which `unpack` reads.
std::string pack_sentences(const std::vector<Sentence>& sentences);
/// Sentences as tokens in the packed form of `List<List<LinkToken>>` of std:links.
std::string pack_tokens(const std::vector<std::vector<LinkToken>>& sentences);
/// A prepared sentence in the packed form of `Prepared` of std:links.
std::string pack_prepared(const Prepared& p);
/// The readings, packed for `unpack` into `List<Reading>` of std:links.
std::string pack_readings(const std::vector<Reading>& readings);

}  // namespace conforma::links
