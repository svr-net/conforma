// Link grammars (include/conforma/links.hpp): a small dictionary of a small English written here (so that no dictionary
// of anyone else's is needed), compiled, saved, loaded and read with; each part of the dictionary's format, each check of
// a whole linkage, and what is wrong with a dictionary or with a grammar's bytes. The built-ins and std:links are tested
// in test_library.cpp and tests/native/links.conforma.
#include <cstdio>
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

/// A sentence's links, "left-right:label", with the share when not all kept linkages have the link.
std::string links_of(const Sentence& s) {
  std::string out;
  for (const Link& l : s.links) {
    if (!out.empty()) out += " ";
    out += std::to_string(l.left) + "-" + std::to_string(l.right) + ":" + l.label;
    if (l.share < 1) {
      char buf[16];
      std::snprintf(buf, sizeof buf, "@%.2f", l.share);
      out += buf;
    }
  }
  return out;
}

std::string words_of(const Sentence& s) {
  std::string out;
  for (const Word& w : s.words) {
    if (!out.empty()) out += " ";
    out += w.form;
  }
  return out;
}

/// The `k`th entry word `w` of a sentence was read as ("" when there is none), and how many it was read as.
std::string entry_of(const Sentence& s, std::size_t w, std::size_t k = 0) {
  return w < s.words.size() && k < s.words[w].entries.size() ? s.words[w].entries[k] : std::string();
}
std::size_t entries_of(const Sentence& s, std::size_t w) { return w < s.words.size() ? s.words[w].entries.size() : 0; }

/// The one sentence of `text`.
Sentence one(const std::string& text, const Options& options = {}) {
  const std::vector<Sentence> ss = small().read(text, options);
  CHECK_EQ(ss.size(), std::size_t{1});
  return ss.empty() ? Sentence{} : ss[0];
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
  CHECK_EQ(links_of(h.read("the dog sees a cat.")[0]), links_of(g.read("the dog sees a cat.")[0]));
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

TEST(links, a_sentence_is_read_into_its_words_and_the_links_of_its_cheapest_linkage) {
  const Sentence s = one("the dog sees a cat.");
  CHECK_EQ(words_of(s), std::string("LEFT-WALL the dog sees a cat . RIGHT-WALL"));
  CHECK_EQ(links_of(s), std::string("0-2:Wd 0-6:Xp 1-2:D 2-3:Ss 3-5:O 4-5:D 6-7:RW"));
  CHECK_EQ(s.nulls, 0);
  CHECK_NEAR(s.cost, 0.0, 1e-9);
  CHECK_NEAR(s.linkages, 1.0, 1e-9);
  CHECK(s.passes && s.whole);
  CHECK_EQ(s.start, std::size_t{0});
  CHECK_EQ(s.end, std::size_t{19});
  // Each word's place in the text, and the entry it was read as.
  CHECK_EQ(s.words[2].start, std::size_t{4});
  CHECK_EQ(s.words[2].end, std::size_t{7});
  CHECK_EQ(entries_of(s, 2), std::size_t{1});
  CHECK_EQ(entry_of(s, 2), std::string("dog"));
  CHECK_NEAR(s.words[2].shares[0], 1.0, 1e-9);
  CHECK_NEAR(s.words[2].linked, 1.0, 1e-9);
  CHECK(!s.words[2].guessed);
  CHECK_EQ(entry_of(s, 5), std::string("cat.n"));
  CHECK_EQ(s.words[0].start, s.words[0].end);  // the walls take no bytes
  // An adjective, a modifier that reaches as far as it likes, and a sentence without a full stop.
  CHECK_EQ(links_of(one("the big dog runs in the park.")), std::string("0-3:Wd 0-8:Xp 1-3:D 2-3:A 3-4:Ss 4-5:MV 5-7:J 6-7:D 8-9:RW"));
  CHECK_EQ(links_of(one("see the cat")), std::string("0-1:Wi 0-4:RW 1-3:O 2-3:D"));
  CHECK_EQ(links_of(one("the dog runs in the park in the park in the park in the park in the park in the park")).size() > 0, true);
}

TEST(links, a_text_is_split_into_sentences_and_tokens) {
  // A line ends a sentence, and so does a full stop before a word that may begin one.
  const std::vector<Sentence> ss = small().read("The dog runs. The cat runs. the dog runs\nsee the dog\n\n   ");
  CHECK_EQ(ss.size(), std::size_t{3});
  if (ss.size() == 3) {
    CHECK_EQ(words_of(ss[1]), std::string("LEFT-WALL The cat runs . the dog runs RIGHT-WALL"));
    CHECK_EQ(ss[1].start, std::size_t{14});
    CHECK_EQ(words_of(ss[2]), std::string("LEFT-WALL see the dog RIGHT-WALL"));
  }
  CHECK(small().read("").empty());
  CHECK(small().read(" \n\t ").empty());
  // Punctuation before and after a word, a suffix, a prefix, a mark between two words, and an idiom.
  CHECK_EQ(words_of(one("(the dog) runs.")), std::string("LEFT-WALL ( the dog ) runs . RIGHT-WALL"));
  CHECK_EQ(words_of(one("the dog's cat runs")), std::string("LEFT-WALL the dog 's cat runs RIGHT-WALL"));
  CHECK_EQ(words_of(one("the undog runs")), std::string("LEFT-WALL the un dog runs RIGHT-WALL"));
  CHECK_EQ(words_of(one("the dog--cat runs")), std::string("LEFT-WALL the dog -- cat runs RIGHT-WALL"));
  const Sentence idiom = one("the ice cream runs.");
  CHECK_EQ(links_of(idiom), std::string("0-3:Wd 0-5:Xp 1-3:D 2-3:_IAXA 3-4:Ss 5-6:RW"));
  CHECK_EQ(entry_of(idiom, 2), std::string("ice.I"));
  CHECK_EQ(entry_of(idiom, 3), std::string("ice_cream"));
}

TEST(links, words_the_dictionary_does_not_list_are_read_by_their_class) {
  // A number, a capitalized word, a word of no class, and one a negated pattern keeps out of its class.
  const Sentence s = one("the dog sees 12 cats.");
  CHECK_EQ(links_of(s), std::string("0-2:Wd 0-6:Xp 1-2:D 2-3:Ss 3-5:O 4-5:A 6-7:RW"));
  CHECK(s.words[4].guessed);
  CHECK_EQ(entry_of(s, 4), std::string("<NUMBERS>"));
  CHECK_EQ(entry_of(s, 5), std::string("<UNKNOWN-WORD>"));
  const Sentence name = one("the dog sees Rex");
  CHECK_EQ(entry_of(name, 4), std::string("<CAPITALIZED-WORDS>"));
  CHECK_EQ(entry_of(one("the dog sees Zzz"), 4), std::string("<UNKNOWN-WORD>"));
  CHECK_EQ(entry_of(one("the dog sees Paris"), 4), std::string("Paris.p"));
}

TEST(links, a_capital_where_capitals_are_a_convention_is_read_as_the_lower_case_word_too) {
  // First in its sentence: "Cat" is read as "cat" only; "Dogs", whose lower-case word may name something, also by its
  // class; after a colon, a quotation mark or a bullet as first.
  const Sentence cat = one("Cat runs.");
  CHECK_EQ(entries_of(cat, 1), std::size_t{1});
  CHECK_EQ(entry_of(cat, 1), std::string("cat.n"));
  const Sentence dogs = one("Dogs runs.");
  CHECK_EQ(entries_of(dogs, 1), std::size_t{2});
  CHECK_NEAR(dogs.linkages, 2.0, 1e-9);
  const Sentence after = one("the dog sees: Cat");
  CHECK_EQ(entry_of(after, 5), std::string("cat.n"));
  CHECK_EQ(entry_of(one("the dog sees \"Cat\""), 5), std::string("cat.n"));
  CHECK_EQ(entry_of(one("• Cat runs"), 2), std::string("cat.n"));
  // Not after a word: read by its class.
  CHECK_EQ(entry_of(one("the dog sees Cat"), 4), std::string("<CAPITALIZED-WORDS>"));
  // A capital whose class marks a name, its lower-case word in the dictionary.
  CHECK_EQ(entries_of(one("Rexes runs"), 1) >= std::size_t{1}, true);
}

TEST(links, quotation_marks_anywhere_link_to_the_word_before_them_at_a_cost) {
  const Sentence s = one("the dog sees \"the cat\".");
  CHECK_EQ(links_of(s), std::string("0-2:Wd 0-8:Xp 1-2:D 2-3:Ss 3-4:ZZZ 3-6:O 5-6:D 6-7:ZZZ 8-9:RW"));
  CHECK_NEAR(s.cost, 4.0, 1e-9);
  CHECK_EQ(s.nulls, 0);
  // First in its sentence, a mark links to the left wall.
  CHECK_EQ(one("\"the dog runs").nulls, 0);
}

TEST(links, the_checks_of_a_whole_linkage_choose_among_linkages) {
  // "very" can only link to "tall" by a link that must close a cycle, and nothing closes it: it is left unlinked.
  const Sentence very = one("the very tall dog runs.");
  CHECK_EQ(very.nulls, 1);
  CHECK(very.passes);
  CHECK_NEAR(very.words[2].linked, 0.0, 1e-9);
  // A command has no subject, and an object needs a subject or a command.
  CHECK_EQ(links_of(one("see the cat")), std::string("0-1:Wi 0-4:RW 1-3:O 2-3:D"));
  CHECK_EQ(one("the dog runs").nulls, 0);
  // A quotation that starts a domain to its left.
  const Sentence says = one("the dog says \"");
  CHECK_EQ(says.nulls, 0);
  // A linkage of one null word more is tried when none of those tried passes: with one try for each count, more words
  // are left unlinked, and what is kept passes.
  Options one_try;
  one_try.tries = 1;
  one_try.max_nulls = 100;
  const Sentence tried = one("the very tall dog runs.", one_try);
  CHECK(tried.nulls >= 1);
  CHECK(tried.passes);
  // When none passes within the null words allowed, the cheapest linkage with the fewest is kept, marked as not passing.
  one_try.max_nulls = 3;
  const Sentence kept = one("the very tall dog runs.", one_try);
  CHECK_EQ(kept.nulls, 0);
  CHECK(!kept.passes);
  CHECK_EQ(links_of(kept), std::string("0-4:Wd 0-6:Xp 1-4:D 2-3:EA 3-4:A 4-5:Ss 6-7:RW"));
}

TEST(links, a_sentence_that_needs_more_unlinked_words_than_allowed_is_cut_after_punctuation) {
  // Read whole, "the very tall dog runs: the cat runs." needs more than three unlinked words (the second "runs" has no
  // subject the left wall can begin): it is cut after ":", and each half is read; the first leaves "very" and ":"
  // unlinked (two, as many as allowed).
  std::vector<Sentence> parts = small().read("the very tall dog runs: the cat runs.");
  CHECK_EQ(parts.size(), std::size_t{2});
  if (parts.size() == 2) {
    CHECK(!parts[0].whole);
    CHECK_EQ(parts[0].nulls, 2);
    CHECK_EQ(links_of(parts[0]), std::string("0-4:Wd 0-7:RW 1-4:D 3-4:A 4-5:Ss"));
    CHECK(!parts[1].whole);
    CHECK_EQ(parts[1].nulls, 0);
    CHECK_EQ(links_of(parts[1]), std::string("0-2:Wd 0-4:Xp 1-2:D 2-3:Ss 4-5:RW"));
  }
  // With none allowed, the first half still needs some and has no punctuation to cut after but its last word: it is left
  // unread, every word null; the second is read.
  Options none;
  none.max_nulls = 0;
  parts = small().read("the very tall dog runs: the cat runs.", none);
  CHECK_EQ(parts.size(), std::size_t{2});
  if (parts.size() == 2) {
    CHECK(!parts[0].whole);
    CHECK_EQ(parts[0].nulls, static_cast<int>(parts[0].words.size()));
    CHECK(parts[0].links.empty());
    CHECK_EQ(parts[1].nulls, 0);
  }
  // A sentence that reads within the limit is read whole.
  const Sentence fine = one("the dog runs.", none);
  CHECK(fine.whole);
  CHECK_EQ(fine.nulls, 0);
  // With one allowed, "the very tall dog runs." reads whole with "very" unlinked.
  Options one_null;
  one_null.max_nulls = 1;
  CHECK_EQ(one("the very tall dog runs.", one_null).nulls, 1);
}

TEST(links, a_named_cost_comes_from_the_dialect) {
  // "cat" read as an adjective costs 1.5 (colloquial); as a noun, nothing: the cheaper is kept.
  const Sentence s = one("the cat dog runs.");
  CHECK_NEAR(s.cost, 1.5, 1e-9);
  CHECK_EQ(s.nulls, 0);
  CHECK_EQ(entry_of(s, 2), std::string("cat.n"));
}

TEST(links, a_long_sentence_is_read_in_parts_and_hard_work_stops) {
  Options few;
  few.max_words = 6;
  const std::vector<Sentence> parts = small().read("the dog sees the cat, the dog sees the cat, the dog runs.", few);
  CHECK(parts.size() >= 2);
  for (const Sentence& s : parts) CHECK(!s.whole);
  Options little;
  little.max_work = 1;
  const Sentence s = one("the big dog sees the big cat in the park.", little);
  CHECK(!s.whole);
}

TEST(links, one_grammar_is_read_from_on_many_threads_at_once) {
  const std::string want = links_of(one("the big dog runs in the park."));
  std::vector<std::string> got(4);
  std::vector<std::thread> ts;
  for (std::size_t i = 0; i < got.size(); ++i) {
    ts.emplace_back([&got, i]() { got[i] = links_of(small().read("the big dog runs in the park.")[0]); });
  }
  for (std::thread& t : ts) t.join();
  for (const std::string& g : got) CHECK_EQ(g, want);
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
  CHECK_EQ(links_of(installed("links-test")->read("the dog runs")[0]), std::string("0-2:Wd 0-4:RW 1-2:D 2-3:Ss"));
  // Several threads loading under new names at once: each name holds its grammar.
  std::vector<std::thread> ts;
  for (int i = 0; i < 4; ++i) ts.emplace_back([&bytes, i]() { (void)install("links-thread-" + std::to_string(i), bytes); });
  for (std::thread& t : ts) t.join();
  for (int i = 0; i < 4; ++i) CHECK(installed("links-thread-" + std::to_string(i)) != nullptr);
  // The packed form of sentences: their count first.
  const std::string packed = pack_sentences(small().read("The dog runs. The cat runs."));
  CHECK(!packed.empty());
  CHECK_EQ(static_cast<int>(packed[0]), 2);
  CHECK_EQ(pack_sentences({}), std::string(1, '\0'));
}
