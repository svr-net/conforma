// Grammars learned from treebanks (include/conforma/grammar.hpp): CoNLL-U read and written, a grammar learned from a
// small treebank made here (so that no treebank of anyone else's is needed), saved, loaded, and read with, and the
// bytes of a grammar checked as they are loaded. The built-ins and std:grammar are tested in test_library.cpp and
// tests/native/grammar.conforma.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "conforma/grammar.hpp"
#include "conforma/math.h"
#include "conforma/math.hpp"
#include "test_framework.hpp"

using namespace conforma::grammar;

namespace {

/// One word of a sentence made here: its form, lemma, tags, head and relation, and whether a space follows it.
struct W {
  std::string form, lemma, upos, xpos;
  int head;
  std::string rel;
  bool space = true;
};

/// A sentence in CoNLL-U, its text written from its words. `multi` are its multiword tokens: first, last and form.
std::string sentence(const std::vector<W>& ws, const std::vector<std::tuple<int, int, std::string>>& multi = {}, const std::string& head = "") {
  std::string text;
  std::string lines;
  std::size_t m = 0;
  for (std::size_t i = 0; i < ws.size(); ++i) {
    const int id = static_cast<int>(i) + 1;
    if (m < multi.size() && std::get<0>(multi[m]) == id) {
      const auto& [first, last, form] = multi[m];
      const bool space = ws[static_cast<std::size_t>(last - 1)].space;
      lines += std::to_string(first) + "-" + std::to_string(last) + "\t" + form + "\t_\t_\t_\t_\t_\t_\t_\t" + (space ? "_" : "SpaceAfter=No") + "\n";
      text += form;
      if (space && last < static_cast<int>(ws.size())) text += " ";
      ++m;
    }
    const W& w = ws[i];
    const bool inside = m > 0 && std::get<0>(multi[m - 1]) <= id && id <= std::get<1>(multi[m - 1]);
    lines += std::to_string(id) + "\t" + w.form + "\t" + w.lemma + "\t" + w.upos + "\t" + w.xpos + "\t_\t" + std::to_string(w.head) + "\t" +
             w.rel + "\t_\t" + (!inside && !w.space ? "SpaceAfter=No" : "_") + "\n";
    if (!inside) {
      text += w.form;
      if (w.space && i + 1 < ws.size()) text += " ";
    }
  }
  return head + "# text = " + text + "\n" + lines + "\n";
}

/// A small treebank of a small language: determiners, adjectives, nouns, names, verbs, lists, contractions ("don't",
/// "cannot", "del" for "de el"), words outside ASCII, documents and paragraphs. The same treebank for the same seed.
std::string treebank(std::uint64_t seed, int count) {
  std::uint64_t s = seed * 6364136223846793005ull + 1442695040888963407ull;
  const auto pick = [&s](std::size_t n) {
    s = s * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<std::size_t>((s >> 33) % n);
  };
  const std::vector<std::string> dets = {"the", "a", "every", "this"};
  const std::vector<std::string> adjs = {"big", "small", "red", "old", "quiet"};
  const std::vector<std::pair<std::string, std::string>> nouns = {{"dog", "dogs"}, {"cat", "cats"}, {"bird", "birds"}, {"tree", "trees"},
                                                                  {"house", "houses"}, {"car", "cars"}, {"café", "cafés"}, {"box", "boxes"}};
  const std::vector<std::pair<std::string, std::string>> verbs = {{"see", "sees"}, {"like", "likes"}, {"chase", "chases"}, {"find", "finds"}};
  const std::vector<std::string> names = {"Anna", "Boris", "Émile", "Chloé", "Dmitri"};
  std::string out;
  for (int k = 0; k < count; ++k) {
    std::string head;
    if (k % 9 == 0) head += "# newdoc id = d" + std::to_string(k) + "\n";
    if (k % 3 == 0) head += "# newpar\n";
    head += "# sent_id = s" + std::to_string(k) + "\n";
    const auto noun = [&](bool plural) {
      const auto& n = nouns[pick(nouns.size())];
      return W{plural ? n.second : n.first, n.first, "NOUN", plural ? "NNS" : "NN", 0, "", true};
    };
    const auto verb = [&]() {
      const auto& v = verbs[pick(verbs.size())];
      return W{v.second, v.first, "VERB", "VBZ", 0, "root", true};
    };
    std::vector<W> ws;
    std::vector<std::tuple<int, int, std::string>> multi;
    switch (k % 6) {
      case 0: {  // the big dog sees a cat .
        ws.push_back({dets[pick(dets.size())], "", "DET", "DT", 3, "det"});
        ws.push_back({adjs[pick(adjs.size())], "", "ADJ", "JJ", 3, "amod"});
        ws.push_back(noun(false));
        ws.back().head = 4, ws.back().rel = "nsubj";
        ws.push_back(verb());
        ws.push_back({dets[pick(dets.size())], "", "DET", "DT", 6, "det"});
        ws.push_back(noun(pick(2) == 1));
        ws.back().head = 4, ws.back().rel = "obj";
        ws.back().space = false;
        ws.push_back({".", ".", "PUNCT", ".", 4, "punct"});
        break;
      }
      case 1: {  // Anna likes Boris .
        ws.push_back({names[pick(names.size())], "", "PROPN", "NNP", 2, "nsubj"});
        ws.push_back(verb());
        ws.push_back({names[pick(names.size())], "", "PROPN", "NNP", 2, "obj"});
        ws.back().space = false;
        ws.push_back({".", ".", "PUNCT", ".", 2, "punct"});
        break;
      }
      case 2: {  // dogs , cats and birds see the tree .
        ws.push_back(noun(true));
        ws.back().head = 7, ws.back().rel = "nsubj";
        ws.back().space = false;
        ws.push_back({",", ",", "PUNCT", ",", 3, "punct"});
        ws.push_back(noun(true));
        ws.back().head = 1, ws.back().rel = "conj";
        ws.push_back({"and", "and", "CCONJ", "CC", 5, "cc"});
        ws.push_back(noun(true));
        ws.back().head = 1, ws.back().rel = "conj";
        ws.push_back({"all", "all", "DET", "DT", 7, "advmod"});
        W v = verb();
        v.form = v.lemma;
        v.xpos = "VBP";
        ws.push_back(v);
        ws.push_back({"the", "the", "DET", "DT", 9, "det"});
        ws.push_back(noun(false));
        ws.back().head = 7, ws.back().rel = "obj";
        ws.back().space = false;
        ws.push_back({".", ".", "PUNCT", ".", 7, "punct"});
        break;
      }
      case 3: {  // Anna don't see the car .  ("don't" is "do" and "n't")
        ws.push_back({names[pick(names.size())], "", "PROPN", "NNP", 4, "nsubj"});
        ws.push_back({"do", "do", "AUX", "VBP", 4, "aux", false});
        ws.push_back({"n't", "not", "PART", "RB", 4, "advmod"});
        W v = verb();
        v.form = v.lemma;
        v.xpos = "VB";
        ws.push_back(v);
        ws.push_back({"the", "the", "DET", "DT", 6, "det"});
        ws.push_back(noun(false));
        ws.back().head = 4, ws.back().rel = "obj";
        ws.back().space = false;
        ws.push_back({".", ".", "PUNCT", ".", 4, "punct"});
        multi.emplace_back(2, 3, "don't");
        break;
      }
      case 4: {  // Boris cannot find the box del dog .  ("cannot" is "can" "not"; "del" is "de" "el")
        ws.push_back({names[pick(names.size())], "", "PROPN", "NNP", 4, "nsubj"});
        ws.push_back({"can", "can", "AUX", "MD", 4, "aux", false});
        ws.push_back({"not", "not", "PART", "RB", 4, "advmod"});
        W v = verb();
        v.form = v.lemma;
        v.xpos = "VB";
        ws.push_back(v);
        ws.push_back({"the", "the", "DET", "DT", 6, "det"});
        ws.push_back(noun(false));
        ws.back().head = 4, ws.back().rel = "obj";
        ws.push_back({"de", "de", "ADP", "IN", 9, "case", false});
        ws.push_back({"el", "el", "DET", "DT", 9, "det"});
        ws.push_back(noun(false));
        ws.back().head = 6, ws.back().rel = "nmod";
        ws.back().space = false;
        ws.push_back({".", ".", "PUNCT", ".", 4, "punct"});
        multi.emplace_back(2, 3, "cannot");
        multi.emplace_back(7, 8, "del");
        break;
      }
      default: {  // “ Chloé ” finds 12 boxes !
        ws.push_back({"“", "\"", "PUNCT", "``", 2, "punct", false});
        ws.push_back({names[pick(names.size())], "", "PROPN", "NNP", 4, "nsubj", false});
        ws.push_back({"”", "\"", "PUNCT", "''", 2, "punct"});
        ws.push_back(verb());
        ws.back().head = 0;
        ws.push_back({std::to_string(2 + pick(40)), "", "NUM", "CD", 6, "nummod"});
        ws.push_back(noun(true));
        ws.back().head = 4, ws.back().rel = "obj";
        ws.back().space = false;
        ws.push_back({"!", "!", "PUNCT", ".", 4, "punct"});
        break;
      }
    }
    for (W& w : ws) {
      if (w.lemma.empty()) w.lemma = w.form;
    }
    out += sentence(ws, multi, head);
  }
  return out;
}

std::vector<Sentence> parse_bank(const std::string& text) {
  std::string why;
  std::vector<Sentence> s = read_conllu(text, why);
  CHECK_MSG(why.empty(), why);
  return s;
}

/// A grammar learned once from the treebank of seed 1, for the tests that read with one.
const Grammar& learned() {
  static const Grammar g = Grammar::train(parse_bank(treebank(1, 240)));
  return g;
}

// --- bytes written by hand, for loading -------------------------------------------------------------------------------
struct Bytes {
  std::string b = std::string("CFGRAMMR", 8);
  Bytes& var(std::uint64_t v) {
    while (v >= 0x80) {
      b.push_back(static_cast<char>((v & 0x7F) | 0x80));
      v >>= 7;
    }
    b.push_back(static_cast<char>(v));
    return *this;
  }
  Bytes& text(const std::string& s) {
    var(s.size());
    b += s;
    return *this;
  }
  Bytes& f32(float f = 0) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, 4);
    for (int k = 0; k < 4; ++k) b.push_back(static_cast<char>((bits >> (8 * k)) & 0xFF));
    return *this;
  }
  Bytes& trim(std::size_t n) {
    b.resize(b.size() - n);
    return *this;
  }
  /// A model: its classes, its scale, then no features.
  Bytes& model(std::uint64_t classes) { return var(classes).f32(1).var(0); }
};

std::string load_error(const std::string& bytes) {
  try {
    (void)Grammar::load(bytes);
  } catch (const std::runtime_error& e) {
    return e.what();
  }
  return "";
}

/// The bytes of a grammar of no features up to and including its tags (one tag, "X\tY").
Bytes up_to_tags() {
  Bytes x;
  x.var(3).model(2).var(0).var(0).model(2).var(1).text("X\tY");
  return x;
}

}  // namespace

TEST(grammar, conllu_is_read_with_its_comments_multiword_tokens_and_spaces) {
  const std::string text =
      "# newdoc id = a\r\n# newpar\r\n# sent_id = 1\r\n#text=Don't go.\r\n"
      "1-2\tDon't\t_\t_\t_\t_\t_\t_\t_\t_\r\n1\tDo\tdo\tAUX\tVB\t_\t3\taux\t_\t_\r\n2\tn't\tnot\tPART\tRB\t_\t3\tadvmod\t_\t_\r\n"
      "2.1\tx\tx\tX\tX\t_\t_\t_\t_\t_\r\n3\tgo\tgo\tVERB\tVB\t_\t0\troot\t_\tSpaceAfter=No\r\n4\t.\t.\tPUNCT\t.\t_\t3\tpunct\t_\t_\r\n\r\n"
      "\n# sent_id = 2\n1\tYes\tyes\tINTJ\tUH\t_\t_\t_\t_\tSpaceAfter=No|Foo=1\n";
  std::string why;
  const std::vector<Sentence> s = read_conllu(text, why);
  CHECK_EQ(why, std::string());
  CHECK_EQ(s.size(), std::size_t{2});
  if (s.size() != 2) return;
  CHECK(s[0].new_doc && s[0].new_par && !s[1].new_doc);
  CHECK_EQ(s[0].id, std::string("1"));
  CHECK_EQ(s[0].text, std::string("Don't go."));
  CHECK_EQ(s[0].words.size(), std::size_t{4});
  CHECK_EQ(s[0].multiwords.size(), std::size_t{1});
  CHECK(!s[0].words[0].space_after && s[0].words[1].space_after && !s[0].words[2].space_after);
  CHECK_EQ(s[0].words[2].head, 0);
  CHECK_EQ(s[1].words[0].head, -1);  // "_"
  CHECK(!s[1].words[0].space_after);
  // written and read again, the same
  const std::string written = write_conllu(s);
  const std::vector<Sentence> again = read_conllu(written, why);
  CHECK_EQ(why, std::string());
  CHECK_EQ(write_conllu(again), written);
  CHECK(written.find("1-2\tDon't\t_\t_\t_\t_\t_\t_\t_\t_\n") != std::string::npos);
  CHECK(written.find("1\tYes\tyes\tINTJ\tUH\t_\t_\t_\t_\tSpaceAfter=No\n") != std::string::npos);
  // a multiword token with no space after it
  const std::vector<Sentence> tight = read_conllu("1-2\tab\t_\t_\t_\t_\t_\t_\t_\tSpaceAfter=No\n1\ta\ta\tX\tX\t_\t0\troot\t_\t_\n2\tb\tb\tX\tX\t_\t1\tdep\t_\t_\n", why);
  CHECK(why.empty() && tight.size() == 1 && !tight[0].words[1].space_after);
  CHECK(write_conllu(tight).find("1-2\tab\t_\t_\t_\t_\t_\t_\t_\tSpaceAfter=No\n") != std::string::npos);
  // nothing but comments, and nothing at all
  CHECK(read_conllu("# just a comment\n\n", why).empty() && why.empty());
  CHECK(read_conllu("", why).empty() && why.empty());
  Sentence bare;
  bare.words.push_back(Word{});
  CHECK_EQ(write_conllu({bare}), std::string("1\t_\t_\t_\t_\t_\t0\t_\t_\t_\n\n"));
}

TEST(grammar, conllu_that_is_wrong_says_where) {
  const auto error = [](const std::string& text) {
    std::string why;
    const std::vector<Sentence> s = read_conllu(text, why);
    CHECK(s.empty());
    return why;
  };
  CHECK_EQ(error("1\ta\tb\n"), std::string("line 1: a word is 10 fields separated by tabs, not 3"));
  CHECK_EQ(error("x\ta\ta\tX\tX\t_\t0\troot\t_\t_\n"), std::string("line 1: the id `x` (the words of a sentence are numbered 1, 2, ...)"));
  CHECK_EQ(error("2\ta\ta\tX\tX\t_\t0\troot\t_\t_\n"), std::string("line 1: the id `2` (the words of a sentence are numbered 1, 2, ...)"));
  CHECK_EQ(error("1\ta\ta\tX\tX\t_\tz\troot\t_\t_\n"), std::string("line 1: the head `z`"));
  CHECK_EQ(error("1-x\tab\t_\t_\t_\t_\t_\t_\t_\t_\n"), std::string("line 1: the id `1-x`"));
  CHECK_EQ(error("1-3\tab\t_\t_\t_\t_\t_\t_\t_\t_\n1\ta\ta\tX\tX\t_\t0\troot\t_\t_\n\n"),
           std::string("sentence 1: a multiword token 1-3 past its words"));
  CHECK_EQ(error("# sent_id = q\n1\ta\ta\tX\tX\t_\t5\troot\t_\t_\n"), std::string("sentence q: a head past its words"));
  CHECK_EQ(error("1\ta\ta\tX\tX\t_\t5\troot\t_\t_\n"), std::string("sentence ?: a head past its words"));
  CHECK_EQ(error("1\ta\ta\tX\tX\t_\t1234567890\troot\t_\t_\n"), std::string("line 1: the head `1234567890`"));
}

TEST(grammar, a_grammar_learns_to_read_the_language_of_its_treebank) {
  const Grammar& g = learned();
  // scored on sentences it has not seen
  const Scores s = g.evaluate(parse_bank(treebank(2, 60)));
  CHECK(s.words > 300);
  CHECK_MSG(s.upos > 0.95, s.upos);
  CHECK_MSG(s.lemma > 0.9, s.lemma);
  CHECK_MSG(s.uas > 0.9, s.uas);
  CHECK_MSG(s.las > 0.85, s.las);
  CHECK_MSG(s.tokens > 0.95, s.tokens);
  CHECK_MSG(s.sentences > 0.8, s.sentences);
  CHECK(!g.upos_tags().empty() && !g.relations().empty());
  bool has_conj = false;
  for (const std::string& r : g.relations()) has_conj = has_conj || r == "conj";
  CHECK(has_conj);
}

TEST(grammar, text_is_read_into_sentences_of_words_with_their_places) {
  const Grammar& g = learned();
  const std::string text = "the old dog sees a cat. Boris cannot find the box del dog.\nAnna don't see the car.";
  const std::vector<Sentence> s = g.read(text);
  CHECK_EQ(s.size(), std::size_t{3});
  if (s.size() != 3) return;
  for (const Sentence& x : s) {
    for (const Word& w : x.words) {
      CHECK(w.end <= text.size() && w.start < w.end);
      CHECK(w.head >= 0 && w.head <= static_cast<int>(x.words.size()));
    }
    int roots = 0;
    for (const Word& w : x.words) roots += w.head == 0;
    CHECK_EQ(roots, 1);
  }
  // "cannot" is "can" and "not", each where it is written; "del" is "de" and "el", a token of two words that do not
  // spell it, which share its place
  const std::vector<Word>& b = s[1].words;
  CHECK(b.size() >= 4 && b[1].form == "can" && b[2].form == "not" && b[1].end == b[2].start);
  CHECK_EQ(s[1].multiwords.size(), std::size_t{1});
  bool del = false;
  for (const Word& w : b) del = del || (w.form == "de" && text.substr(w.start, w.end - w.start) == "del");
  CHECK(del);
  // "don't" is split where its words spell it
  const std::vector<Word>& c = s[2].words;
  CHECK(c.size() >= 3 && c[1].form == "do" && c[2].form == "n't" && text.substr(c[1].start, c[1].end - c[1].start) == "do");
  CHECK_EQ(s[0].words[0].upos, std::string("DET"));
  CHECK_EQ(s[0].words[2].lemma, std::string("dog"));
  // a word it has not seen gets a lemma by the endings of its tag
  const std::vector<Sentence> u = g.read("the cat chases a zebras.");
  CHECK(!u.empty() && u[0].words.size() == 6);
  if (!u.empty() && u[0].words.size() == 6) CHECK_EQ(u[0].words[4].lemma, std::string("zebra"));
  // a capital of a contraction is kept
  const std::vector<Sentence> d = g.read("Del dog.");
  CHECK(!d.empty() && !d[0].words.empty() && d[0].words[0].form == "De");
  // nothing, and spaces only
  CHECK(g.read("").empty());
  CHECK(g.read(" \n\t ").empty());
  // a run of words with no end is cut at 200 words
  std::string run;
  for (int i = 0; i < 450; ++i) run += "dogs ";
  const std::vector<Sentence> r = g.read(run);
  CHECK(r.size() >= 3);
  for (const Sentence& x : r) CHECK(x.words.size() <= 201);
}

TEST(grammar, characters_beyond_ascii_and_broken_bytes_are_read_without_harm) {
  const Grammar& g = learned();
  const std::string text =
      "“Émile” finds 12 cafés! ÀÉÎ àéî ×÷ ª ¡¿ © ‘x’ ‰ € → 「x」 😀 Āā Ăă İ α β \xFF\xFE broken \xC3 \xE2\x82 and \x01 $5 +x "
      "\xC2\xA0" "nbsp\xE2\x80\x83" "em\xE3\x80\x80" "ideo AAAAbbbb1111....!!!!";
  const std::vector<Sentence> s = g.read(text);
  CHECK(!s.empty());
  std::size_t words = 0;
  for (const Sentence& x : s) {
    words += x.words.size();
    for (const Word& w : x.words) CHECK(w.end <= text.size());
  }
  CHECK(words > 20);
}

TEST(grammar, a_grammar_is_the_same_bytes_saved_loaded_and_saved_again) {
  const Grammar& g = learned();
  const std::string bytes = g.save();
  const Grammar h = Grammar::load(bytes);
  CHECK(h.save() == bytes);
  const std::vector<Sentence> treebank2 = parse_bank(treebank(2, 30));
  const Scores a = g.evaluate(treebank2), b = h.evaluate(treebank2);
  CHECK(a.las == b.las && a.upos == b.upos && a.tokens == b.tokens && a.sentences == b.sentences && a.lemma == b.lemma);
  // learning again from the same treebank gives the same bytes
  CHECK(Grammar::train(parse_bank(treebank(1, 240))).save() == bytes);
  // a moved grammar reads as it did
  Grammar moved = Grammar::load(bytes);
  Grammar target;
  target = std::move(moved);
  CHECK(target.save() == bytes);
  const Grammar built(std::move(target));
  CHECK(built.save() == bytes);
  // annotate fills a sentence whose words are given
  Sentence one;
  for (const char* f : {"the", "dog", "sees", "a", "cat", "."}) one.words.push_back(Word{f, "", "", "", "", 0, "", 0, 0, true});
  g.annotate(one);
  CHECK_EQ(one.words[1].upos, std::string("NOUN"));
  Sentence none;
  g.annotate(none);
  CHECK(none.words.empty());
}

TEST(grammar, plain_text_teaches_groups_of_words_used_alike_on_every_math_level) {
  // Plain text of the treebank's language that uses words the treebank never shows: "fox" and "owl" where its nouns
  // stand, "greets" where its verbs do.
  std::string text;
  for (const Sentence& s : parse_bank(treebank(3, 400))) text += s.text + "\n";
  for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{{" dog ", " fox "}, {" birds ", " owls "}, {" sees ", " greets "}}) {
    std::size_t at = 0, k = 0;
    while ((at = text.find(from, at)) != std::string::npos) {
      if (++k % 2 == 0) text.replace(at, from.size(), to);
      at += to.size();
    }
  }
  Options o;
  o.group_depth = 6;
  const Grammar g = Grammar::train(parse_bank(treebank(1, 240)), o, text);
  CHECK_EQ(g.group_depth(), 6);
  CHECK_EQ(learned().group_depth(), 0);
  const auto read_one = [&g](const std::string& t) {
    const std::vector<Sentence> s = g.read(t);
    std::vector<std::int64_t> groups;
    for (const Sentence& x : s) {
      for (const Word& w : x.words) groups.push_back(w.group);
    }
    return groups;
  };
  // the same first bits: how alike two words' groups say they are used
  const auto shared = [](std::int64_t a, std::int64_t b) {
    int n = 0;
    while (n < 6 && ((a >> n) & 1) == ((b >> n) & 1)) ++n;
    return n;
  };
  const std::vector<std::int64_t> one = read_one("the fox greets a dog .");
  CHECK_EQ(one.size(), std::size_t{6});
  if (one.size() != 6) return;
  for (const std::int64_t x : one) CHECK(x >= 0 && x < 64);
  const std::int64_t fox = one[1], greets = one[2], dog = one[4];
  CHECK_MSG(shared(fox, dog) > shared(fox, greets), "fox " << fox << ", dog " << dog << ", greets " << greets);
  // a word the text never has has no group
  CHECK_EQ(read_one("zebra")[0], std::int64_t{-1});
  // saved and loaded, the groups are the same; learning again gives the same bytes
  const std::string bytes = g.save();
  CHECK(Grammar::load(bytes).save() == bytes);
  CHECK(Grammar::train(parse_bank(treebank(1, 240)), o, text).save() == bytes);
  // the splits' kernels on the GPU simulated on the CPU, and on the simulated QPU, give the CPU's grammar
  bool known = false;
  (void)conforma_math_use_vulkan(0);
  for (const char* level : {"gpu", "qpu"}) {
    Options on = o;
    on.backend = conforma::math::find_backend(level, &known);
    CHECK(on.backend != nullptr && known);
    CHECK_MSG(Grammar::train(parse_bank(treebank(1, 240)), on, text).save() == bytes, level);
  }
  // reading still scores as well as without groups on sentences it has not seen
  const Scores with = g.evaluate(parse_bank(treebank(2, 60)));
  CHECK_MSG(with.upos > 0.95 && with.las > 0.85, with.upos << " " << with.las);
  // text too small to place two words teaches no groups
  CHECK_EQ(Grammar::train(parse_bank(treebank(1, 240)), o, "one").group_depth(), 0);
}

TEST(grammar, a_treebank_with_sentences_it_cannot_learn_from_learns_from_the_rest) {
  // a sentence of two roots, one with a cycle, one without heads, one whose words do not spell its text, one with no
  // text, and one whose relations cross (it is learned with its arcs lifted until none crosses)
  std::string bank = treebank(3, 30);
  bank += "# text = a b\n1\ta\ta\tX\tX\t_\t0\troot\t_\t_\n2\tb\tb\tX\tX\t_\t0\troot\t_\t_\n\n";
  bank += "# text = a b\n1\ta\ta\tX\tX\t_\t2\tdep\t_\t_\n2\tb\tb\tX\tX\t_\t1\tdep\t_\t_\n\n";
  bank += "# text = a\n1\ta\ta\tX\tX\t_\t_\t_\t_\t_\n\n";
  bank += "# text = something else\n1\ta\ta\tX\tX\t_\t0\troot\t_\t_\n\n";
  bank += "1\ta\ta\tX\tX\t_\t0\troot\t_\t_\n\n";
  bank += "# text = w x y z\n1\tw\tw\tX\tX\t_\t3\tdep\t_\t_\n2\tx\tx\tX\tX\t_\t4\tdep\t_\t_\n3\ty\ty\tX\tX\t_\t0\troot\t_\t_\n4\tz\tz\tX\tX\t_\t1\tdep\t_\t_\n\n";
  bank += "# text = q\n1\tq\t_\tX\tX\t_\t0\troot\t_\t_\n\n";  // no lemma
  Options o;
  o.folds = 0;
  o.parser_epochs = 3;
  o.tagger_epochs = 2;
  const Grammar g = Grammar::train(parse_bank(bank), o);
  const std::vector<Sentence> s = g.read("w x y z.");
  CHECK(!s.empty());
  // evaluating on it passes over what cannot be scored
  const Scores sc = g.evaluate(parse_bank(bank));
  CHECK(sc.words > 0);
  CHECK(g.evaluate({}).words == 0);
}

TEST(grammar, there_is_nothing_to_learn_from_no_sentences) {
  CHECK_THROWS((void)Grammar::train({}));
  Sentence empty;
  CHECK_THROWS((void)Grammar::train({empty}));
}

TEST(grammar, bytes_that_are_no_grammar_are_refused_with_the_reason) {
  CHECK(load_error("").find("the bytes end") != std::string::npos);
  CHECK(load_error("NOTAGRAMMAR").find("do not begin as a grammar's") != std::string::npos);
  CHECK(load_error(Bytes{}.var(2).b).find("another format") != std::string::npos);
  CHECK(load_error(Bytes{}.var(3).model(3).b).find("a token model") != std::string::npos);
  CHECK(load_error(Bytes{}.var(3).var(0).b).find("a model of no classes") != std::string::npos);
  CHECK(load_error(Bytes{}.var(3).var(2).f32(0).b).find("a model's scale") != std::string::npos);
  CHECK(load_error(Bytes{}.var(3).var(2).f32(1).var(2).var(5).var(0).var(0).var(0).b).find("features out of order") != std::string::npos);
  CHECK(load_error(Bytes{}.var(3).var(2).f32(1).var(2).var(~std::uint64_t{0}).var(0).var(5).var(0).b).find("features out of order") !=
        std::string::npos);
  CHECK(load_error(Bytes{}.var(3).var(2).f32(1).var(1).var(5).var(1).var(2).b).find("a count too large") != std::string::npos);
  CHECK(load_error(Bytes{}.var(3).var(2).f32(1).var(1).var(5).var(1).var(1).var(7).b).find("the bytes end") != std::string::npos);
  std::string long_number = Bytes{}.b;
  long_number += std::string(10, '\xFF');
  CHECK(load_error(long_number).find("a number too long") != std::string::npos);
  CHECK(load_error(Bytes{}.var(3).model(2).var(0).var(0).model(3).b).find("a sentence model") != std::string::npos);
  CHECK(load_error(Bytes{}.var(3).model(2).var(0).var(0).model(2).var(0).b).find("no tags") != std::string::npos);
  CHECK(load_error(Bytes{}.var(3).model(2).var(0).var(0).model(2).var(1).text("X").b).find("a tag") != std::string::npos);
  CHECK(load_error(up_to_tags().var(0).model(2).b).find("a tag model") != std::string::npos);
  CHECK(load_error(up_to_tags().var(0).model(1).var(0).var(1).text("X\t-").text("nodelimiter").b).find("a lemma rule") != std::string::npos);
  CHECK(load_error(up_to_tags().var(0).model(1).var(0).var(0).var(2).b).find("a count too large") != std::string::npos);
  CHECK(load_error(up_to_tags().var(0).model(1).var(0).var(0).var(0).b).find("the cases of the tags") != std::string::npos);
  CHECK(load_error(up_to_tags().var(0).model(1).var(0).var(0).var(1).var(1).var(0).b).find("the features of the tags") != std::string::npos);
  Bytes whole = up_to_tags();
  whole.var(0).model(1).var(0).var(0).var(1).var(0).var(1).text("_").var(0).var(1).text("dep");
  CHECK(load_error(Bytes(whole).model(2).b).find("a relation model") != std::string::npos);
  CHECK(load_error(Bytes(whole).model(3).var(17).b).find("a count too large") != std::string::npos);
  CHECK(load_error(Bytes(whole).model(3).var(0).var(1).var(5).var(0).b).find("groups of no depth") != std::string::npos);
  CHECK(load_error(Bytes(whole).model(3).var(2).var(2).var(5).var(0).var(0).var(1).b).find("groups out of order") != std::string::npos);
  CHECK(load_error(Bytes(whole).model(3).var(2).var(2).var(5).var(0).var(~std::uint64_t{0}).var(1).b).find("groups out of order") !=
        std::string::npos);
  CHECK(load_error(Bytes(whole).model(3).var(2).var(1).var(5).var(4).b).find("deeper than its grammar's") != std::string::npos);
  CHECK_EQ(load_error(Bytes(whole).model(3).var(2).var(2).var(0).var(3).var(5).var(1).b), std::string());
  const std::string good = Bytes(whole).model(3).var(0).var(0).b;
  CHECK_EQ(load_error(good), std::string());
  CHECK(load_error(good + "x").find("bytes after the grammar") != std::string::npos);
  // a grammar of no features reads text all the same: every word a sentence's, none split
  const Grammar empty = Grammar::load(good);
  const std::vector<Sentence> s = empty.read("a b, c");
  CHECK(!s.empty());
  // every cut of a real grammar's bytes is refused
  const std::string bytes = learned().save();
  for (std::size_t n = 0; n < bytes.size(); n += 1 + n / 3) CHECK(!load_error(bytes.substr(0, n)).empty());
  // the plain splits and the multiword tokens of a grammar are checked too
  CHECK(!load_error(Bytes{}.var(3).model(2).var(1).text("ab").var(1).var(9).b).empty());
}

TEST(grammar, a_name_holds_one_grammar_for_the_rest_of_the_program) {
  const std::string bytes = learned().save();
  CHECK_EQ(install("grammar-test-a", bytes), std::string());
  CHECK_EQ(install("grammar-test-a", bytes), std::string());
  CHECK_EQ(install("grammar-test-a", bytes + "x"), std::string("the name `grammar-test-a` holds another grammar already"));
  CHECK(install("grammar-test-b", "no grammar").find("not a grammar") != std::string::npos);
  CHECK(installed("grammar-test-b") == nullptr);
  const Grammar* g = installed("grammar-test-a");
  CHECK(g != nullptr);
  if (g != nullptr) CHECK(!g->read("the dog sees a cat.").empty());
  // loaded at once from many threads: one grammar, and every load says so
  std::atomic<int> ok{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t]() {
      if (install("grammar-test-c", bytes).empty()) ok.fetch_add(1);
      if (install("grammar-test-d" + std::to_string(t % 2), bytes).empty()) ok.fetch_add(1);
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(ok.load(), 8);
  CHECK(installed("grammar-test-c") != nullptr && installed("grammar-test-d0") != nullptr && installed("grammar-test-d1") != nullptr);
}

TEST(grammar, sentences_and_scores_are_packed_as_std_grammar_reads_them) {
  Sentence s;
  s.words.push_back(Word{"a", "a", "DET", "DT", "_", 2, "det", 0, 1, true});
  s.words.push_back(Word{"dog", "dog", "NOUN", "NN", "_", 0, "root", 2, 5, true});
  const std::string p = pack_sentences({s, Sentence{}});
  // two sentences; the first from 0 to 5 with two words; the first word "a" ...
  CHECK_EQ(p.substr(0, 5), std::string("\x02\x00\x0A\x02\x01", 5));
  CHECK_EQ(p.substr(5, 3), std::string("a\x01" "a", 3));
  // the last sentence: from 0 to 0, no words
  CHECK_EQ(p.substr(p.size() - 3), std::string("\x00\x00\x00", 3));
  Scores sc;
  sc.words = 3;
  sc.las = 0.5;
  const std::string q = pack_scores(sc);
  CHECK_EQ(q.size(), std::size_t{1 + 7 * 8});
  CHECK_EQ(q[0], '\x06');
}
