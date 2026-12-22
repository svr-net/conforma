// Conforma - grammars: reading text into sentences of words, and how each word relates to the others.
//
// A grammar is learned from a treebank: sentences annotated with their words, each word's lemma and part of speech,
// and the word it depends on (its head) with the relation between them. Such annotations are written in CoNLL-U, the
// text format of Universal Dependencies (https://universaldependencies.org/format.html), which `read_conllu` reads and
// `write_conllu` writes. Nothing in this file knows a language: what a grammar reads, and how, comes from its treebank.
//
// A trained grammar reads raw text in five steps, each an averaged perceptron over features of the text around it:
//   tokens     where words begin and end inside a run of characters without spaces ("don't" is do + n't, "U.S." one word)
//   sentences  after which word a sentence ends
//   tags       each word's universal part of speech and the treebank's own tag
//   lemmas     each word's base form: the treebank's form for a word it saw with that tag, else a suffix rule learned
//              from the words it saw that end the same way
//   relations  each word's head and the relation to it: a transition parser (arc-hybrid, one root), trained with a
//              dynamic oracle on the treebank's trees made projective
//
// Given plain text as well, a grammar first learns groups of words from it: each word that is frequent there is placed
// by the words seen around it, and the words are split in two, and each half in two again, to a depth; a word's group
// is the path of its splits. The tagger and the parser read a word's group as well as the word, so that a word the
// treebank never shows is read like the words it is used like. The dot products of the splits are fused kernels run on
// the math backend given (math.hpp): the CPU's compiled loops when none is.
//
// A grammar is saved to bytes and loaded from them (`save`, `load`); a loaded grammar reads exactly as the saved one.
// Reading is const: one grammar is read from on any number of threads at once.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace conforma::math {
struct Backend;
}

namespace conforma::grammar {

/// A word of a sentence. `head` is the number of the word it depends on (1 for the first word), 0 for the sentence's
/// root. `start` and `end` are the bytes of the text it was read from (end excluded): where it was read, its form's
/// bytes; for a word of a token of several words ("do" of "don't"), the bytes of the whole token.
struct Word {
  std::string form;
  std::string lemma;
  std::string upos;   ///< the universal part of speech (NOUN, VERB, ...)
  std::string xpos;   ///< the treebank's own tag; "_" when it has none
  std::string feats;  ///< features as the treebank writes them; "_" when none
  int head = 0;
  std::string rel;    ///< the relation to the head (nsubj, obj, nmod:poss, ...); "root" for the root
  std::size_t start = 0;
  std::size_t end = 0;
  bool space_after = true;  ///< a space (or the end of the text) follows the word's token
  /// The word's group: bit l is the side it went to at split l, the first split in bit 0; -1 for a word the grammar
  /// learned no group for (or a grammar learned without text). Words with the same first bits are used alike.
  std::int64_t group = -1;
};

/// A token of several words, as CoNLL-U writes it ("9-10 don't"): words `first` .. `last`, counted from 1.
struct MultiWord {
  int first = 0;
  int last = 0;
  std::string form;
};

struct Sentence {
  std::string text;  ///< the sentence as written ("# text = ..."); empty when the treebank does not give it
  std::string id;    ///< "# sent_id = ..."
  bool new_doc = false;  ///< a document begins here ("# newdoc")
  bool new_par = false;  ///< a paragraph begins here ("# newpar")
  std::vector<Word> words;
  std::vector<MultiWord> multiwords;
};

/// The sentences of CoNLL-U text. Empty nodes ("8.1") are left out; a malformed line is an error that says which.
std::vector<Sentence> read_conllu(std::string_view text, std::string& error);
/// CoNLL-U text of sentences: comments for id and text, the multiword tokens, the words.
std::string write_conllu(const std::vector<Sentence>& sentences);

struct Options {
  int tagger_epochs = 8;
  int parser_epochs = 15;
  int tokenizer_epochs = 4;
  /// The tags the parser learns from are the tagger's, not the treebank's: each fold's sentences are tagged by a tagger
  /// trained on the other folds (2 or more; 1 learns from the treebank's tags).
  int folds = 5;
  std::uint64_t seed = 1;
  /// Groups of words from plain text: the splits made (1 to 16), and the most words given a group (the most frequent,
  /// each seen at least 5 times).
  int group_depth = 12;
  std::size_t group_words = 100000;
  /// Where the splits' kernels run; null: the CPU's compiled loops.
  const math::Backend* backend = nullptr;
};

/// How a grammar reads annotated sentences, against their annotation. Tags, lemmas and relations are counted on the
/// treebank's own words; tokens and sentences by reading the sentences' text again, as running text.
struct Scores {
  std::size_t words = 0;
  double upos = 0;    ///< share of words with the right universal part of speech
  double xpos = 0;
  double lemma = 0;
  double uas = 0;     ///< share of words with the right head
  double las = 0;     ///< share of words with the right head and relation
  double tokens = 0;  ///< F1 of the words read from the text (start, end and form)
  double sentences = 0;  ///< F1 of the sentences read from the text (their first and last word)
};

class Model;  // an averaged perceptron, trained or compiled

class Grammar {
 public:
  Grammar();
  ~Grammar();
  Grammar(Grammar&&) noexcept;
  Grammar& operator=(Grammar&&) noexcept;

  /// A grammar learned from annotated sentences. Sentences without words are left out; a sentence without text is
  /// learned from for everything but tokens. Throws std::invalid_argument when there is nothing to learn from.
  static Grammar train(const std::vector<Sentence>& treebank, const Options& options = {}, std::string_view text = {});
  /// The depth of the grammar's groups: 0 when it learned none.
  int group_depth() const;

  /// The grammar as bytes, and a grammar from bytes (throws std::runtime_error saying what is wrong with them).
  std::string save() const;
  static Grammar load(std::string_view bytes);

  /// The sentences of a text, each word with its tags, lemma, head and relation, and the bytes it was read from.
  std::vector<Sentence> read(std::string_view text) const;
  /// Tags, lemmas, heads and relations for sentences whose words are given (their forms are read; the rest is
  /// replaced).
  void annotate(Sentence& sentence) const;

  Scores evaluate(const std::vector<Sentence>& gold) const;

  /// What the grammar knows: its parts of speech, tags and relations.
  const std::vector<std::string>& upos_tags() const;
  const std::vector<std::string>& relations() const;

 private:
  struct Parts;
  std::unique_ptr<Parts> p_;
};

/// The grammars a program has loaded, each under its name for the rest of the program: a list that only grows, joined
/// with a compare-exchange, so that reading takes no lock. `install` returns "" once `name` holds the grammar of
/// `bytes`, which it does too when the same bytes were loaded under it before; otherwise why not: bytes that are no
/// grammar, or a name that holds another grammar already. `installed` is null for a name that holds none.
std::string install(const std::string& name, std::string_view bytes);
const Grammar* installed(std::string_view name);

/// Sentences in the packed form of `List<Sentence>` of std:grammar, which `unpack` reads: per sentence its start and
/// end, then its words, each its form, lemma, upos, xpos, feats, head, rel, start and end.
std::string pack_sentences(const std::vector<Sentence>& sentences);

/// Scores in the packed form of `Scores` of std:grammar.
std::string pack_scores(const Scores& scores);

}  // namespace conforma::grammar
