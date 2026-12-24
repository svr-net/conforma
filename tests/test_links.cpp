// Link grammars (include/conforma/links.hpp): a small dictionary of a small English written here (so that no dictionary
// of anyone else's is needed), compiled, saved and loaded; a text cut into sentences and tokens, the classes of words it
// does not list, the checks of a whole linkage, the dictionary given whole, and what is wrong with a dictionary or with
// a grammar's bytes. Reading sentences into their linkages is std:links, a program in Conforma: it is tested in
// tests/native/links.conforma, compiled and in the interpreter.
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "conforma/links.hpp"
#include "test_framework.hpp"

using namespace conforma::links;

namespace {

/// The files of the small dictionary, under the language "xx".
std::map<std::string, std::string> small_files() {
  std::map<std::string, std::string> f;
  f["xx/4.0.dict"] = R"lg(% A small grammar of a small English.
#define max-disjunct-cost 5;
#define empty-connector ZZZ;

LEFT-WALL: (Wd+ & {RW+ or Xp+}) or (Wi+ & {RW+ or Xp+}) or [[ZZZ+ & Wd+ & {RW+ or Xp+}]];
RIGHT-WALL: RW-;

<noun>: {@A-} & {D-} & ((Wd- & Ss+) or O- or J-);
<name>: (Wd- & Ss+) or O- or J-;

the a: D+;
/xx/words/words.n: <noun>;
cat.n: <noun> or [A+]colloquial;
ice_cream: <noun>;
big small: A+;
very: EA+;
<adj-very>: {EA-} & A+;
tall: <adj-very>;
sees chases.v: Ss- & {O+} & {@MV+};
says: Ss- & QU+;
runs: (Ss- & {@MV+}) or [Wi-]0.5;
see: Wi- & O+;
in on: MV- & J+;
.: Xp- & RW+;
""": [[ZZZ-]] or QU-;
<NUMBERS>: A+;
<CAPITALIZED-WORDS>: <name>;
<UNKNOWN-WORD>: <noun>;
Paris.p: <name> or XXXENTITY+;
dogs: <noun> or XXXGIVEN+;
Rexes: <name> or XXXENTITY+;
pets: hA- or dA+;

UNLIMITED-CONNECTORS: MV+;
LENGTH-LIMIT-1: ZZZ+ & EA+;
)lg";
  f["xx/words/words.n"] = "dog park\nfish\n";
  f["xx/4.0.affix"] = R"lg(% Punctuation split from words.
"(" """: LPUNC+;
")" "." ":" """: RPUNC+;
's: SUF+;
un: PRE+;
"/[a-z](--)[a-z]/.\1": MPUNC+;
""«»": QUOTES+;
"•": BULLETS+;
)lg";
  f["xx/4.0.regex"] = R"lg(% The classes of words the dictionary does not list.
<NUMBERS>: /^[0-9]+$/
<CAPITALIZED-WORDS>: /^[A-Z][a-z]+$/
<CAPITALIZED-WORDS>: !/^Zz/
)lg";
  f["xx/4.0.dialect"] = R"lg(% Costs of the named brackets.
[default]
casual
[casual]
colloquial: 1.5
)lg";
  f["xx/4.0.knowledge"] = R"lg(; The checks of a whole linkage.
DOMAIN_STARTER_LINKS: Ss MV;
URFL_DOMAIN_STARTER_LINKS: Wi;
URFL_ONLY_DOMAIN_STARTER_LINKS: Wd;
LEFT_DOMAIN_STARTER_LINKS: QU;
DOMAIN_CONTAINS_LINKS: Ss MV;
IGNORE_THESE_LINKS: Xp;
RESTRICTED_LINKS: J;
MUST_FORM_A_CYCLE_LINKS: EA;
STARTING_LINK_TYPE_TABLE: Ss s MV m Wi i Wd d QU q;
CONTAINS_ONE_RULES:
O, Ss Wi, "an object needs a subject or a command",
CONTAINS_NONE_RULES:
Wi, Ss, "a command has no subject",
FORM_A_CYCLE_RULES:
@MUST_FORM_A_CYCLE_LINKS, "a link that must close a cycle"
BOUNDED_RULES:
m, "a link of a modifier's domain reaches past it",
)lg";
  return f;
}

const Grammar& small() {
  static const Grammar g = Grammar::compile(small_files(), "xx");
  return g;
}

/// Each sentence of `text` as its tokens, joined by spaces.
std::vector<std::string> sentences_of(const Grammar& g, const std::string& text) {
  std::vector<std::string> out;
  for (const std::vector<LinkToken>& s : g.sentences(text)) {
    std::string line;
    for (const LinkToken& t : s) line += (line.empty() ? "" : " ") + t.form;
    out.push_back(line);
  }
  return out;
}

/// The tokens of the one sentence of `text`.
std::string tokens_of(const std::string& text) {
  const std::vector<std::string> ss = sentences_of(small(), text);
  CHECK_EQ(ss.size(), std::size_t{1});
  return ss.empty() ? std::string() : ss[0];
}

/// A linkage given as "left-right:label" links: whether the knowledge file's checks pass it, for a sentence of `words`
/// words (walls included).
bool passes(const Grammar& g, int words, const std::vector<std::string>& links) {
  std::vector<std::pair<int, int>> ends;
  std::vector<std::string> labels;
  for (const std::string& l : links) {
    const std::size_t dash = l.find('-');
    const std::size_t colon = l.find(':');
    ends.emplace_back(std::stoi(l.substr(0, dash)), std::stoi(l.substr(dash + 1, colon - dash - 1)));
    labels.push_back(l.substr(colon + 1));
  }
  return g.acceptable(words, ends, labels);
}

/// The linkages of the old tests of reading, with whether they pass: every word linked; "very" linked by a link that must
/// close a cycle and closes none; "very" left out; a command; a quotation that starts a domain to its left.
struct Case {
  int words;
  std::vector<std::string> links;
  bool passes;
};
const std::vector<Case>& cases() {
  static const std::vector<Case> c = {
      {8, {"0-2:Wd", "0-6:Xp", "1-2:D", "2-3:Ss", "3-5:O", "4-5:D", "6-7:RW"}, true},
      {8, {"0-4:Wd", "0-6:Xp", "1-4:D", "2-3:EA", "3-4:A", "4-5:Ss", "6-7:RW"}, false},
      {8, {"0-4:Wd", "0-6:Xp", "1-4:D", "3-4:A", "4-5:Ss", "6-7:RW"}, true},
      {5, {"0-1:Wi", "0-4:RW", "1-3:O", "2-3:D"}, true},
      {6, {"0-2:Wd", "0-5:RW", "1-2:D", "2-3:Ss", "3-4:QU"}, true},
  };
  return c;
}

/// What is wrong with the small dictionary with `file` set to `text` ("" when it compiles).
std::string wrong(const std::string& file, const std::string& text) {
  std::map<std::string, std::string> f = small_files();
  f[file] = text;
  try {
    (void)Grammar::compile(f, "xx");
  } catch (const std::invalid_argument& e) {
    return e.what();
  }
  return "";
}

/// What is wrong with the small dictionary with `line` added to its 4.0.dict.
std::string wrong_entry(const std::string& line) { return wrong("xx/4.0.dict", small_files()["xx/4.0.dict"] + line + "\n"); }

/// What is wrong with a grammar's bytes ("" when they load).
std::string wrong_bytes(const std::string& bytes) {
  try {
    (void)Grammar::load(bytes);
  } catch (const std::runtime_error& e) {
    return e.what();
  }
  return "";
}

}  // namespace

TEST(links, a_dictionary_compiles_to_bytes_that_load_to_the_same_grammar) {
  const Grammar& g = small();
  CHECK_EQ(g.word_count(), std::size_t{33});
  CHECK(g.entry_count() >= g.word_count());
  const std::vector<std::string> names = g.link_names();
  // The link types: connectors' upper-case parts.
  for (const char* n : {"W", "S", "O", "D", "A", "MV", "J", "RW", "X", "ZZZ", "EA", "QU"}) {
    bool found = false;
    for (const std::string& x : names) found = found || x == n;
    CHECK_MSG(found, n << " is not among the grammar's links");
  }
  const std::string bytes = g.save();
  const Grammar h = Grammar::load(bytes);
  CHECK(h.save() == bytes);
  CHECK(Grammar::compile(small_files(), "xx").save() == bytes);  // the same files, the same bytes
  CHECK(h.dictionary() == g.dictionary());
  CHECK(sentences_of(h, "the dog sees a cat.") == sentences_of(g, "the dog sees a cat."));
  Grammar moved = Grammar::load(bytes);
  Grammar other = std::move(moved);
  moved = std::move(other);
  CHECK_EQ(moved.word_count(), g.word_count());
  // A word looked up as the dictionary lists it: by its file too, not by its class.
  CHECK(g.entries_of("cat") == std::vector<std::string>{"cat.n"});
  CHECK(g.entries_of("dog") == std::vector<std::string>{"dog"});
  CHECK(g.entries_of("fish") == std::vector<std::string>{"fish"});
  CHECK(g.entries_of("12").empty());
  CHECK(g.entries_of("nothing").empty());
}

TEST(links, a_text_is_split_into_sentences_and_tokens) {
  // A line ends a sentence, and so does a full stop before a word that may begin one.
  CHECK(sentences_of(small(), "The dog runs. The cat runs. the dog runs\nsee the dog\n\n   ") ==
        (std::vector<std::string>{"The dog runs .", "The cat runs . the dog runs", "see the dog"}));
  const std::vector<std::vector<LinkToken>> ss = small().sentences("The dog runs. The cat runs.");
  CHECK_EQ(ss.size(), std::size_t{2});
  if (ss.size() == 2) {
    CHECK_EQ(ss[1][0].start, std::size_t{14});
    CHECK_EQ(ss[1][0].end, std::size_t{17});
    CHECK_EQ(ss[1][3].form, std::string("."));
    CHECK_EQ(ss[1][3].start, std::size_t{26});
  }
  CHECK(small().sentences("").empty());
  CHECK(small().sentences(" \n\t ").empty());
  // Punctuation before and after a word, a suffix, a prefix, a mark between two words; an idiom's words stay apart.
  CHECK_EQ(tokens_of("(the dog) runs."), std::string("( the dog ) runs ."));
  CHECK_EQ(tokens_of("the dog's cat runs"), std::string("the dog 's cat runs"));
  CHECK_EQ(tokens_of("the undog runs"), std::string("the un dog runs"));
  CHECK_EQ(tokens_of("the dog--cat runs"), std::string("the dog -- cat runs"));
  CHECK_EQ(tokens_of("the ice cream runs."), std::string("the ice cream runs ."));
  CHECK_EQ(tokens_of("the dog sees \"the cat\"."), std::string("the dog sees \" the cat \" ."));
}

TEST(links, a_word_the_dictionary_does_not_list_is_of_the_first_class_whose_patterns_it_matches) {
  CHECK_EQ(small().class_of("12"), std::string("<NUMBERS>"));
  CHECK_EQ(small().class_of("Rex"), std::string("<CAPITALIZED-WORDS>"));
  // A negated pattern keeps a word out of its class; a word of no class has none.
  CHECK_EQ(small().class_of("Zzz"), std::string(""));
  CHECK_EQ(small().class_of("cats"), std::string(""));
  CHECK_EQ(small().class_of(""), std::string(""));
}

TEST(links, many_classes_of_words_are_looked_for_in_their_order) {
  // Classes whose patterns make one large table are looked for in several: the first in the file is still the word's.
  std::map<std::string, std::string> f = small_files();
  std::string regex = "<NONE>: /^x/\n";  // the dictionary has no entries for it: no word is of it
  std::string dict;
  for (char c = 'a'; c <= 'l'; ++c) {
    const std::string name = std::string("<L") + static_cast<char>(c - 'a' + 'A') + ">";
    regex += name + ": /" + c + ".{4}$/\n";
    dict += name + ": <noun>;\n";
  }
  f["xx/4.0.regex"] = regex + "<NUMBERS>: /^[0-9]+$/\n<LA>: /^zz/\n<LA>: !/9/\n";
  f["xx/4.0.dict"] += dict;
  const Grammar g = Grammar::load(Grammar::compile(f, "xx").save());
  CHECK_EQ(g.class_of("xa1234"), std::string("<LA>"));
  CHECK_EQ(g.class_of("xl1234"), std::string("<LL>"));
  CHECK_EQ(g.class_of("abcdefghijkl"), std::string("<LH>"));
  CHECK_EQ(g.class_of("1234"), std::string("<NUMBERS>"));
  CHECK_EQ(g.class_of("zz1"), std::string("<LA>"));
  CHECK_EQ(g.class_of("zz9"), std::string(""));
  CHECK_EQ(g.class_of("xyz"), std::string(""));
  // One class whose patterns alone are too many states is refused.
  f["xx/4.0.regex"] = "<NUMBERS>: /1.{15}$/\n";
  std::string why;
  try {
    (void)Grammar::load(Grammar::compile(f, "xx").save());
  } catch (const std::exception& e) {
    why = e.what();
  }
  CHECK_EQ(why, std::string("the regexes of <NUMBERS> are too many states for this reader"));
}

TEST(links, the_checks_of_a_whole_linkage_pass_or_refuse_it) {
  for (const Case& c : cases()) CHECK_EQ(passes(small(), c.words, c.links), c.passes);
  // A grammar without a knowledge file passes every linkage.
  std::map<std::string, std::string> f = small_files();
  f.erase("xx/4.0.knowledge");
  const Grammar plain = Grammar::compile(f, "xx");
  for (const Case& c : cases()) CHECK(passes(plain, c.words, c.links));
  // Two grammars checked one after the other on one thread: what is kept of each link's name is the grammar's own.
  for (int round = 0; round < 2; ++round) {
    CHECK(!passes(small(), cases()[1].words, cases()[1].links));
    CHECK(passes(plain, cases()[1].words, cases()[1].links));
  }
}

TEST(links, the_dictionary_is_given_whole_and_the_same_by_the_same_grammar) {
  const std::string d = small().dictionary();
  CHECK(!d.empty());
  CHECK(Grammar::load(small().save()).dictionary() == d);
  // The knowledge file's rules, a line each.
  CHECK(d.find("needs O Ss Wi") != std::string::npos);
  CHECK(d.find("bars Wi Ss") != std::string::npos);
  CHECK(d.find("starts Ss MV") != std::string::npos);
  CHECK(d.find("loop EA") != std::string::npos);
  std::map<std::string, std::string> f = small_files();
  f["xx/4.0.dict"] += "extra: A+;\n";
  CHECK(Grammar::compile(f, "xx").dictionary() != d);
}

TEST(links, one_grammar_is_used_on_many_threads_at_once) {
  const std::vector<std::string> want = sentences_of(small(), "the big dog runs in the park. The cat runs.");
  std::vector<std::vector<std::string>> got(4);
  std::vector<int> checked(4, 0);
  std::vector<std::thread> ts;
  for (std::size_t i = 0; i < got.size(); ++i) {
    ts.emplace_back([&got, &checked, i]() {
      got[i] = sentences_of(small(), "the big dog runs in the park. The cat runs.");
      for (int k = 0; k < 50; ++k) {
        for (const Case& c : cases()) checked[i] += passes(small(), c.words, c.links) == c.passes ? 1 : 0;
      }
    });
  }
  for (std::thread& t : ts) t.join();
  for (const std::vector<std::string>& g : got) CHECK(g == want);
  for (const int n : checked) CHECK_EQ(n, static_cast<int>(50 * cases().size()));
}

TEST(links, what_is_wrong_with_a_dictionary_is_said_with_where) {
  CHECK_EQ(wrong_entry(""), std::string(""));
  CHECK_EQ(wrong_entry("x: A+ & B+ or C+;"), std::string("xx/4.0.dict, line 36: \"and\" and \"or\" at one level of a formula"));
  CHECK_EQ(wrong_entry("x: A+ &"), std::string("xx/4.0.dict, line 37: a formula that ends after an operator"));
  CHECK_EQ(wrong_entry("x: ("), std::string("xx/4.0.dict, line 37: a formula that ends after ("));
  CHECK_EQ(wrong_entry("x: (A+;"), std::string("xx/4.0.dict, line 36: expected ), found ;"));
  CHECK_EQ(wrong_entry("x: (A+)"), std::string("xx/4.0.dict, line 37: a formula that ends after )"));
  CHECK_EQ(wrong_entry("x: [A+]2"), std::string("xx/4.0.dict, line 37: a formula that ends after a cost"));
  CHECK_EQ(wrong_entry("x: [A+]formal;"), std::string("xx/4.0.dict, line 36: the dialect sets no cost for formal"));
  CHECK_EQ(wrong_entry("x: [A+]colloquial"), std::string("xx/4.0.dict, line 37: a formula that ends after a dialect name"));
  CHECK_EQ(wrong_entry("x: ;"), std::string("xx/4.0.dict, line 36: expected a connector or a bracket, found ;"));
  CHECK_EQ(wrong_entry("x: A+"), std::string("xx/4.0.dict, line 37: a formula that ends without ;"));
  CHECK_EQ(wrong_entry("x: A+ B+;"), std::string("xx/4.0.dict, line 36: expected ';', found B+"));
  CHECK_EQ(wrong_entry("#define x;"), std::string("xx/4.0.dict, line 37: #define name value;"));
  CHECK_EQ(wrong_entry("x ;"), std::string("xx/4.0.dict, line 36: expected a word or ':', found ;"));
  CHECK_EQ(wrong_entry("x"), std::string("xx/4.0.dict, line 37: an entry without ':'"));
  CHECK_EQ(wrong_entry("x:"), std::string("xx/4.0.dict, line 37: an entry without a formula"));
  CHECK_EQ(wrong_entry("/xx/words/none: A+;"), std::string("xx/4.0.dict, line 36: no word file xx/words/none"));
  CHECK_EQ(wrong_entry("LENGTH-LIMIT-0: A+;"), std::string("xx/4.0.dict, line 36: a length limit out of range: LENGTH-LIMIT-0"));
  // What is not a connector is a name: "aA+" is no connector (a connector begins with its upper-case part, after "h"
  // or "d").
  CHECK_EQ(wrong_entry("x: aA+;"), std::string("a formula names aA+, which the dictionary does not define"));
  CHECK_EQ(wrong_entry("x: Ab-c+;"), std::string("xx/4.0.dict, line 36: a connector's subscript: Ab-c+"));
  CHECK_EQ(wrong_entry("x: \"unended"), std::string("xx/4.0.dict, line 37: a quoted word that does not end"));
  CHECK_EQ(wrong_entry("<loop>: <loop>;"), std::string("a formula names itself: <loop>"));
  CHECK_EQ(wrong_entry("<one>: A+ & <two>;\n<two>: <one>;"), std::string("a formula names itself: <two>"));
  CHECK_EQ(wrong_entry("x.a: A+;\nx.b: <x>;\n<x>: x;"), std::string("a formula names itself: <x>"));
  CHECK_EQ(wrong_entry("x: <none>;"), std::string("a formula names <none>, which the dictionary does not define"));
  CHECK_EQ(wrong_entry("x: dog.v;"), std::string("a formula names dog.v, which the dictionary does not define"));
  CHECK_EQ(wrong("xx/4.0.dialect", "[default]\nfancy\n"), std::string("xx/4.0.dialect: no section [fancy]"));
  CHECK_EQ(wrong("xx/4.0.dialect", "[default]\nloop\n[loop]\ndefault\n"), std::string("xx/4.0.dialect: the section [default] takes itself in"));
  CHECK_EQ(wrong("xx/4.0.dialect", "[default]\ncolloquial: much\n"), std::string("xx/4.0.dialect: the cost of colloquial is no number"));
  CHECK_EQ(wrong("xx/4.0.affix", "x ;"), std::string("xx/4.0.affix, line 1: expected an affix or ':', found ;"));
  CHECK_EQ(wrong("xx/4.0.affix", "x"), std::string("xx/4.0.affix, line 1: an affix entry without ':'"));
  CHECK_EQ(wrong("xx/4.0.affix", "x: LPUNC+"), std::string("xx/4.0.affix, line 1: expected CLASS+;"));
  CHECK_EQ(wrong("xx/4.0.affix", "\"/x/\": MPUNC+;"), std::string("xx/4.0.affix, line 1: an affix regex must end /.\\N: /x/"));
  CHECK_EQ(wrong("xx/4.0.affix", "\"/(x)/.\\1\": LPUNC+;"), std::string("xx/4.0.affix, line 1: an affix regex is read for MPUNC only: /(x)/.\\1"));
  CHECK_EQ(wrong("xx/4.0.regex", "NUMBERS: /1/\n"), std::string("xx/4.0.regex, line 1: expected <CLASS>:"));
  CHECK_EQ(wrong("xx/4.0.regex", "<NUMBERS> /1/\n"), std::string("xx/4.0.regex, line 1: expected <CLASS>:"));
  CHECK_EQ(wrong("xx/4.0.regex", "<NUMBERS>: 1\n"), std::string("xx/4.0.regex, line 1: expected /pattern/ after <NUMBERS>"));
  CHECK_EQ(wrong("xx/4.0.regex", "<NUMBERS>: /1\n"), std::string("xx/4.0.regex, line 1: a pattern that does not end: <NUMBERS>"));
  CHECK_EQ(wrong("xx/4.0.knowledge", "X: \"unended"), std::string("xx/4.0.knowledge: a quoted message that does not end"));
  CHECK_EQ(wrong("xx/4.0.knowledge", "CONTAINS_ONE_RULES: O, @NONE, \"m\""), std::string("xx/4.0.knowledge: no set NONE"));
  CHECK_EQ(wrong("xx/4.0.knowledge", "STARTING_LINK_TYPE_TABLE: Ss s MV;"), std::string("xx/4.0.knowledge: STARTING_LINK_TYPE_TABLE is pairs of a link and a domain type"));
  CHECK_EQ(wrong("xx/4.0.knowledge", "CONTAINS_ONE_RULES: O, Ss"), std::string("xx/4.0.knowledge: a rule of CONTAINS_ONE_RULES that ends early"));
  CHECK_EQ(wrong("xx/4.0.knowledge", "CONTAINS_ONE_RULES: O, Ss, Wi"), std::string("xx/4.0.knowledge: a rule of CONTAINS_ONE_RULES without its message"));
  CHECK_EQ(wrong("xx/4.0.knowledge", "CONTAINS_ONE_RULES: O D, Ss, \"m\""), std::string("xx/4.0.knowledge: a rule of CONTAINS_ONE_RULES names one link first"));
  CHECK_EQ(wrong("xx/4.0.knowledge", "CONTAINS_NONE_RULES: O D, Ss, \"m\""), std::string("xx/4.0.knowledge: a rule of CONTAINS_NONE_RULES names one link first"));
  std::map<std::string, std::string> none = small_files();
  none.erase("xx/4.0.dict");
  CHECK_THROWS(Grammar::compile(none, "xx"));
  CHECK_THROWS(Grammar::compile(small_files(), "yy"));
  // A regex this reader cannot read.
  std::string why;
  try {
    std::map<std::string, std::string> f = small_files();
    f["xx/4.0.regex"] = "<NUMBERS>: /[/\n";
    (void)Grammar::compile(f, "xx");
  } catch (const std::invalid_argument& e) {
    why = e.what();
  }
  CHECK_EQ(why.rfind("the regex of <NUMBERS> is not one this reader reads", 0), std::size_t{0});
}

TEST(links, a_grammars_bytes_are_checked_as_they_are_loaded) {
  const std::string bytes = small().save();
  CHECK_EQ(wrong_bytes(bytes), std::string(""));
  CHECK_EQ(wrong_bytes("x"), std::string("not a link grammar: it does not begin as one at byte 0"));
  CHECK_EQ(wrong_bytes(bytes + "x").rfind("not a link grammar: bytes after the grammar", 0), std::size_t{0});
  // Every shorter prefix of the bytes is refused, and so is every byte changed at a few places.
  std::size_t refused = 0;
  for (std::size_t n = 0; n < bytes.size(); n += 7) refused += wrong_bytes(bytes.substr(0, n)).empty() ? 0 : 1;
  CHECK_EQ(refused, (bytes.size() + 6) / 7);
  for (std::size_t at = 8; at < bytes.size(); at += 97) {
    std::string b = bytes;
    b[at] = static_cast<char>(0xff);
    (void)wrong_bytes(b);  // refused or loaded; never a crash
  }
}

TEST(links, a_grammar_is_loaded_once_under_its_name) {
  const std::string bytes = small().save();
  CHECK_EQ(install("links-test", bytes), std::string(""));
  CHECK_EQ(install("links-test", bytes), std::string(""));
  CHECK_EQ(install("links-bad", bytes + "x").rfind("not a link grammar", 0), std::size_t{0});
  CHECK(installed("links-bad") == nullptr);
  std::string other = Grammar::compile([] {
                         auto f = small_files();
                         f["xx/4.0.dict"] += "extra: A+;\n";
                         return f;
                       }(),
                                       "xx")
                          .save();
  CHECK_EQ(install("links-test", other), std::string("the name `links-test` holds another link grammar already"));
  CHECK(installed("links-test") != nullptr);
  CHECK(installed("links-none") == nullptr);
  CHECK(sentences_of(*installed("links-test"), "the dog runs") == std::vector<std::string>{"the dog runs"});
  // Several threads loading under new names at once: each name holds its grammar.
  std::vector<std::thread> ts;
  for (int i = 0; i < 4; ++i) ts.emplace_back([&bytes, i]() { (void)install("links-thread-" + std::to_string(i), bytes); });
  for (std::thread& t : ts) t.join();
  for (int i = 0; i < 4; ++i) CHECK(installed("links-thread-" + std::to_string(i)) != nullptr);
  // The packed form of sentences as tokens: their count first.
  const std::string packed = pack_tokens(small().sentences("The dog runs. The cat runs."));
  CHECK(!packed.empty());
  CHECK_EQ(static_cast<int>(packed[0]), 2);
  CHECK_EQ(pack_tokens({}), std::string(1, '\0'));
}
