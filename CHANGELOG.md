# Changes

A version is released when its number changes on `main` and every check has passed; the
notes of a release are its section here (see `.github/release.sh`).

## Unreleased

## 3.7.0

- A compiled program carries what it uses. `conforma build` finds out which parts of the runtime a program reaches - spaces,
  the quantum machine, the geometric algebra, grammars, link dictionaries - and links those; its spaces, gates and settings
  are set up from bytes written when it is built, where it parsed its own source again, with the library's, each time it
  started; of its source it keeps the lines a run-time error can point at; and what nothing reaches is left out, and the
  names (`--keep-cpp` keeps those). A program that prints a line is 0.67 MB (5.5 MB with 3.6.0), one that searches a space
  1.3 MB (5.5); as WebAssembly 0.71 and 1.29 MB (2.67 and 2.68). An engine of 11,000 lines that uses spaces and `std:links` is
  4.2 MB (8.2) and starts in 4 ms (82).
- The runtime library is compiled at `-O2` where it was `-O3`: programs are an eighth smaller and, by processor time, as fast.
- A library for WebAssembly (`--target wasm --lib`) is linked with Emscripten's optimiser on: about a seventh smaller, its
  JavaScript half.
- A space takes a fifth to a third less memory, and a map about 20 bytes an entry less, with the same answers, the same order
  and the same files. Names lie one after another in one text with a table of 4-byte slots, where each was two nodes of hash maps; the
  many short lists of an index (tags, meets, edges, the links above the lowest layer) are one pointer each until they hold
  something; the log of edges for the next save begins with the first save or load. A slot of a table holds bits of the hash
  beside the number of its entry, so that a table may be three quarters full and still seldom looks at an entry it does not
  want. 20,000 points of 16 numbers with `M: 16` take 638 bytes an entry (805 before), names included.

## 3.6.0

- Batches into a space (`insert_all`, `insert_caps`, `fit_caps`, `insert_edges`, `nearest_all`) take less time and build
  the same space, byte for byte. Their work runs on the program's own threads, those that have no message to handle, where
  each batch started threads of its own that shared the processors with them and began with empty search marks. Each new
  entry's choice among those of its part keeps the best as it goes, where it sorted them all. Names and labels go to the
  space's actors and back in one piece, where each was a value of 128 bytes, copied two or three times on the way. The
  directory of names is a hash table. 100,000 points, each fitted into one of 400 spheres (dimension 16), go in in 1.0 s,
  where 3.5.0 takes 1.9 s; 20,000 points with `M: 16` in 2.4 s, where it takes 3.8 s; 300,000 edges between them in 0.34 s,
  where it takes 1.16 s (4 threads, the middle of three runs of each in turn).
- A call of a built-in function finds it sooner: comparing its name with those of the built-ins calls nothing. A compiled
  program moves a list it does not read again into the call, where each of its items was copied.

## 3.5.0

- `edges_within(S, from, tag, to)`: the edges of a space found by what their ends lie in and by their tag. Each end is
  an entry, which stands for all that lies in it, or `""` for any; a tag that is an entry's name stands for the tags
  that lie in it, so that kinds of edge put in the space as spheres and points are asked for at any level. The space
  keeps the edges of each tag in a list of its own, so those of one tag are found without a walk of the rest.
- `fit_caps` takes a list of tags for each name, and fits the points of a batch on the space's
  threads; where each goes is the same on any number of them.
- The walks over a space's spheres (`insert_caps`, `fit_caps`, `insert_all` into a space with
  channels) ask how far the entries they come to are 64 at a time, in one pass of the fused kernels
  a search uses, so on the program's math backend; a fitted entry is put in with what the walk that
  found its place learnt. 16,160 spheres (dimension 16) go in in 0.30 s, where 3.4.0 takes 0.58 s,
  and 40,000 points, each fitted into one of them, in 1.0 s, where it takes 1.75 s (4 threads, the
  middle of three runs of each in turn).
- The dot products of a batch of distances run in registers as wide as the processor has (AVX-512,
  AVX2), chosen when the program starts, with the same digits on each: one of dimension 128 takes
  20 ns with AVX-512, where it took 83 ns.

## 3.4.0

- `std:links`: a `LinkPhrase` has its `readings`, the links of each kept linkage by itself, so that
  a program can read one linkage at a time where `links` holds those of all of them together. Of
  the linkages of the least cost those give a reading whose links are the shortest in all: a word
  hangs from the nearest word it can hang from. Linkages that differ only in the end of a link's
  name are one reading. On 1.1 MB of web text 1,994 of 14,994 phrases have more than one, 14 at
  most. Reading takes as long as before (233 KB on one thread: 10.1 s, where 3.3.0 takes 9.9 s,
  the least of five runs of each in turn, which differ by a quarter among themselves).

## 3.3.0

- A compiled program fills lists at once: a loop over a range whose every statement appends what is
  the same each time round to a list of its own (`for i in 0 .. n { xs.append(0); }`) gives each
  list its copies in one step. `read_links`, whose tables are such lists, reads 40 KB of web text on
  one thread in 0.71 s, where 3.2.0 takes 0.80 s (the least of 14 runs of each in turn), with the
  same linkages.

## 3.2.0

- A parallel loop inside a part of another - `par_collect` in the function of a `par_collect` -
  is shared out among the threads as well; it ran on the thread it came on. A thread that finds no
  item left of the outer loop takes items of the inner one, so one long item no longer leaves the
  others waiting.
- A program with `threads: N` has the N threads of its pool: those with no message to handle take
  the parts of its loops. It had N - 1 more, only for loops, and each of the two pools kept its
  processors busy while the other worked. The Collatz steps of 1 to 3,000,000 by `par_collect`
  with `threads: 4` on 4 processors take 254 ms, where they took 335 ms.
- `system { threads: all }` and `--threads all`: a pool with a thread for each processor of the
  machine, 256 at most.

## 3.1.0

- `read_links` reads in about half the time on four threads and in about two thirds on one, with
  the same linkages: 100 KB of web text in 0.9 to 1.2 s on four threads, where it took 1.8 to
  1.9 s, and in 3.3 to 3.8 s on one, where it took 4.3 to 6.0 s. On 4 MB of web text every
  linkage is the one 3.0.1 gives. A grammar and a saved dictionary of 3.0.1 are read as before.
- The classes of the words a dictionary does not list are looked for in one pass over a word's
  bytes, all of them at once: their patterns are compiled into tables of states when a grammar is
  compiled or loaded. Splitting 1 MB of web text into tokens takes 0.1 s, where it took 2.6 s;
  loading the English dictionary's grammar takes 0.16 s, where it took 0.10 s.
- In a pattern of `4.0.regex`, `\X` is one character of UTF-8, as the Link Grammar project's
  dictionaries mean it (it was read as the letter X).
- Breaking for a dictionary that uses them: a pattern of `4.0.regex` may not look around itself
  (`(?=`, `(?!`, `\b`) or refer back to a group (`\1`); it is refused, with the class it is of.
  None of the 17 dictionaries of the Link Grammar project's release 5.12.5 does either.

## 3.0.1

- `read_links` resolves a sentence part by part where its largest phrases can be made in too many
  ways: it is cut in two at the punctuation nearest its middle, and each half is read by itself,
  cut again if it has to be. A heading of 231 words, nearly all capitalized, reads in 12.2 s and
  595 MiB, loading the dictionary included, where it took 68.5 s and 1,728 MiB; the other 40,881
  sentences of 4.3 MB of web text read as before.

## 3.0.0

Link grammars (`std:links`) are read from compiled templates, phrase by phrase, about 25 times as
fast, and by linkages that keep the dictionary's rules.

- `links_space(name)` compiles each definition of the dictionary into a template, two small
  automata for the links to its left and to its right, and keeps it as a tag of the definition's
  point; the parts of formulas are no entries any more (100,933 entries where there were 143,270,
  saved to 33.1 MB where it was 39.5 MB). A space saved by 2.0.0 is not read: put the dictionary
  in again.
- `read_links` reads a sentence from its shortest stretches up. 100 KB of web text reads in 3.6 to
  5.6 s on one thread, where it took 121 to 122 s, and in 1.6 to 2.1 s on four, where it took 35
  to 44 s.
- The knowledge file's rules are checked in the stretch where a clause closes, so what is kept are
  the linkages of the least cost among those that keep the rules. 2.0.0 took the least cost first
  and found 213 of 906 sentences and parts with no linkage that passes.
- Where no linkage links every word, a sentence is read as its largest phrases, and a word that
  hangs together with nothing is set aside: nothing is chosen by a count of words left out.
- A text need not come whole: `link_span` reads a stretch, `join_spans` makes one of two that
  follow each other by working out only what spans the seam, and `read_span` reads it as a
  sentence, with the same linkages as the whole.
- Breaking: a `Linkage` has `phrases` (each a `LinkPhrase` with its `first` and `last` word, its
  `heads` and its `cost`), `aside` and `linked`; `left_out`, `cost`, `read`, `passes` and `checked`
  are gone. `LinkReader.work` and `LINKS_WORK` are gone: no sentence is given up on for the work it
  takes, and one of more than 252 tokens is cut in two.

## 2.0.0

Link grammars (`std:links`) are read from a space, by a parser written in Conforma.

- `links_space(name)` puts a dictionary into the space `LinkDictionary`, which `std:links`
  declares: kinds of word and of link as spheres, words and connector ends as points inside
  them, connectors that join as pairs tagged with their link, formulas as points with edges to
  their parts, and the dictionary's settings and checks as points. It is saved and loaded as
  any space is. `links_reader(name)` reads the parser's tables back from the space alone.
- `read_links(reader, text)` takes a `LinkReader`, not a name (a breaking change), and reads the
  sentences of a text on every thread. It keeps every linkage of the least cost, none ranked
  and none dropped by a count: a `Link` says whether every kept linkage has it (`sure`), and a
  `Linkage` gives the sets of words its linkages leave out (`left_out`), whether it was `read`
  and whether every kept linkage was `checked`. `nulls`, `kept`, `shares`, `linked` and `share`
  are gone. A part that many linkages share is read once for all of them, and what a formula
  gives for the words around it is kept for the sentences to come.
- The C++ search is removed, with `links_read`; what stays in C++ is compiling a dictionary,
  splitting a text into sentences, the classes of words the dictionary does not list, the
  checks of a whole linkage and the dictionary given whole: `links_sentences`, `links_class`,
  `links_acceptable` and `links_dictionary`.
- When no kept linkage passes the knowledge file's checks, they are all kept and the `Linkage`
  says so; Link Grammar's own parser reads again with one more word left out, and this one does
  not yet (213 of 906 sentences and parts of 100 KB of web text).
- The ways of a word that share a list of connectors on one side are checked once for that list
  when what cannot link is pruned, and a formula kept for the sentences to come keeps its lists
  with it. The 2.5 million ways of the words of 102 sentences of web text, before pruning, hold
  248,000 different left lists and 188,000 different right ones. Preparing every sentence of
  100 KB of web text took 12.5 s on one thread instead of 32.4 s once the formulas were kept, and
  23.6 s instead of 39.8 s the first time, with the same linkages.
- A function of `std:list` reached by a name of its own (`list.par_collect`) runs on the
  program's threads, as it does under a plain `import`; it ran on one.
- 102 sentences of web text read in 5.1 to 5.5 s on four threads, 100 KB of it in 35 to 44 s
  (121 to 122 s on one thread).

### Test coverage: a function counted once, where the sources define it

- The docker target `coverage` counts a function once, by its file and first line, as it counts
  a line, and a function is called when any copy the compiler made of it ran. gcovr counts each
  copy of a template - made once for each type it is used with - as a function of its own: a
  program that keeps a map of a new type, and whose test never splits its chunks, removes from
  it or walks it in order, added some 40 copies never called while the code they are made from
  ran, and a struct added its own copies of `box` and `order_key`. The copies are still
  measured, and shown in `summary.txt`; they are not held to a floor.
- Measured on `main` at release 1.5.0: functions 99.6% (3,190 of 3,200), their copies 91.6%
  (6,229 of 6,793); the floor of the functions is raised from 91.6% to 99.6%. The ten not called
  are four growths of a table no test fills, three constructors the compiler leaves out, two
  lambdas of the C++ link search and a split of a fused map no test makes large enough.

## 1.5.0

Link grammars (`std:links`): text read by a dictionary people write, with nothing learned.
`links_compile` compiles a dictionary in the Link Grammar project's format, `links_load` gives a
name its grammar, `read_links` reads text into sentences with the links of their cheapest
linkages, and `links_entries` gives the entries the dictionary has for a word.

- Link grammars (`std:links`): text read by a dictionary people write, which says for each word
  the links it can make to the words on its left and right, with nothing learned. `links_compile`
  compiles a dictionary in the format of the Link Grammar project's (the dictionary, affix, regex,
  dialect and knowledge files) to bytes, `links_load` gives a name its grammar, and `read_links`
  reads text into sentences, each with its words and the links of the cheapest linkages that pass
  the dictionary's checks, with the fewest words left unlinked; `links_entries` looks a word up in
  the dictionary. With the project's English
  dictionary (release 5.12.5), it left the same words unlinked as the project's own parser on 96 of
  97 sentences of web text. A sentence is read with at most 3 words left unlinked
  (`Options::max_nulls`); one that needs more is cut in two after punctuation and its halves are
  read the same way, so that text that is not sentences costs a bounded search.

## 1.4.0

A point fitted where spheres overlap, edges that come back from a saved space in the order they
were made, and DEFLATE read about three times as fast: `fit_caps` takes a radius of 0 and puts a
point where it lies in as many spheres of its list as it can lie in together, chosen by where they
are and not by their order; a space saved whole gives each entry's edges in back in the order they
were made; `inflate` looks a code of up to 9 bits up in one step.

### Edges loaded in the order they were made

- Fixed: a space saved whole gave each entry's edges out back in the order they were made, but
  its edges in in the order of the entries they came from, where `edges_in` and `edges_of`
  give them in the order they were made. A save now writes every edge in an order that keeps
  both: an edge goes once it is the first left out of its start and the first left into its
  end. Saves that only append (the edges made since the last save, in order) were right.

### Faster DEFLATE decoding

- `inflate`, `inflate_after`, `zlib_decompress`, `gunzip` and an `Inflate` look a code of up
  to 9 bits up in a table of the block's codes, in one step, instead of reading every code a
  bit at a time; a longer code is still read a bit at a time. The same bytes and the same
  errors. Compiled, 149 MB of binary data came back from a stream of 75 MB in 1.2 to 1.6 s
  instead of 4.2 to 5.3 s, and 1 MiB of text in 5 to 6 ms instead of 8 to 15 ms (in docker,
  with another build running). New test: `library.inflate_reads_codes_longer_than_it_looks_up_at_once`.

### A point fitted where spheres overlap

- `fit_caps` takes a radius of 0, as `insert_caps` does, and puts a point where it lies in the
  spheres of its list: where it is proposed when it lies in each of them there, else at the
  point deepest inside as many of them as it can lie in together, chosen by where they are and
  not by their order; never in another sphere and never on an entry. Before, a radius of 0 was
  an error. The test `channels.fitting_a_sphere_checks_what_it_is_given` checks a radius below
  0 instead.

## 1.3.0

Spaces that hold more than points and spheres, and spaces larger than memory: many pairs and
circles in one message, with tags and the points each was made from (`insert_pairs`,
`insert_circles`, `ends`); edges, tagged links from one entry to another found from either end
(`insert_edges`, `edges_out`, `edges_in`, `edges_of`); and `memory: N`, a space that keeps
about N MiB of its entries in memory and the rest in a file of its own, read back when needed
(`space_spans`).

### A space larger than memory

- A space keeps its entries in spans of 256 (each entry's point, links, meets and edges). With
  the setting `memory: N` it keeps about N MiB of spans in memory: after each call on the space,
  and within long ones (`insert_all`, `insert_edges`, `save`, `load`, `compact`), the spans used
  least lately are written out to a file of its own (made in `TMPDIR`, gone with the program)
  and read back when an entry of theirs is needed, by whichever thread needs one first, with
  compare-exchange and no lock. The space answers as the same space without a limit, to the
  bit; every unit test passes with every span let go at each chance
  (`CONFORMA_SPACE_MEMORY=1`, a limit for every space that sets none).
- `insert_edges` fills the lists span by span and reads the spans it needs next ahead on the
  space's threads: 5,000,000 edges in batches of 100,000 took 1.8 s where they took 4.9 s one
  by one.
- `space_spans(S)`: `[spans, in memory, written out, read back]`.
- An append save writes, after a mark that clears the edges in the file, every edge, when the
  list of edges made since the last save outgrew an eighth of the limit and was let go.
- Measured with 1,000,000 points of 16 numbers and 5,000,000 edges: peak resident memory
  659 MB with no limit, 414 MB with 256 MiB, 281 MB with 128 MiB. With 256 MiB the edges took
  32.5 s and 1,000 searches 12.6 s (1.8 s and 85 ms with no limit): a search walks the graph
  wherever it leads and pays for each span it reads back.

### Edges: tagged links between entries, found from either end

- `insert_edges(S, froms, tos, tags)` makes edges from one entry to another, each with a tag,
  in one message; `remove_edges` removes them; `edges_out(S, name, tag)` and
  `edges_in(S, name, tag)` find the other ends from either end, `edges_of(S, name)` lists an
  entry's edges as `[from, tag, to]`, `edge_count(S)` counts them. An edge has no name and no
  place in the search graph, joins entries of any grade, in a space with channels or without,
  and goes when either end is removed.
- A space saves its edges in a new record (EDGES): a full save writes them all, an append the
  edges made and removed since the last one, in order. A file that names an entry or a tag that
  does not exist, or runs past its record, does not load and says why.
- Measured in a space of 16 numbers with 100,000 points: 1,000,000 edges in 3,130 ms
  (3.1 µs each) and 48 bytes each in memory (`space_bytes`); a pair took 155 µs and 681 bytes.
  10,000 `edges_out` calls took 87 ms.

### Many pairs and circles in one message, with tags, and the points each was made from

- `insert_pairs(S, names, as, bs[, tags])` and `insert_circles(S, names, as, bs, cs[, tags])`
  put many pairs or circles in a space with channels in one message, in the order given; each
  is checked before any is put in, and the error names the one that cannot be made.
  `insert_pair` and `insert_circle` take tags too.
- `ends(S, name)`: the points a pair or circle was made from, in the order given when it was
  made, those still there.
- A pair reads its points' coordinates while they are where they were, and keeps a copy of its
  two ends only before one of them moves or is removed: in a space of 16 numbers a pair took
  924 bytes and takes 604 (measured with `space_bytes`, 20,000 points and 40,000 pairs).
- A new point is checked against the space's circles only: it looked at every pair and circle
  of the space, so a space of many pairs grew slower with each point.
- A point that moves still ends the pairs and circles made from it (`"end"` / `"joins"`), as
  the reference says: it was made from it. Before, a point that moved away no longer ended
  them, and ended them again when it came back to the same place. A removed point ends them
  no longer, as before. The test `channels.a_pair_joins_two_points` is rewritten for it.

## 1.2.0

Grammars learned from treebanks: a program learns from a treebank in CoNLL-U how to read text
into sentences of words, each with its part of speech, lemma, features, head and relation
(`grammar_learn`, `grammar_load`, `grammar_read`, `std:grammar`), and from plain text groups of
words used alike, which the tagger and the parser read with each word. The WebGPU libraries'
kernels run on the CPU in their tests too.

### The WebGPU libraries' tests run their kernels on the CPU too

- `tests/native/exported/webgpu` and `webgpu_qpu` run their kernels a second time where the
  host chooses `cpu`: the C program ends the library's program (`conforma_close()`) and
  chooses before the next call, the JavaScript one loads the library again with
  `{ math: 'cpu' }` (in the browser, through a loader `tests/browser.sh` hands it). The lines
  of the GPU level are the CPU's digit for digit, natively, in Node.js and on WebGPU. The CPU
  path of these kernels had not run in any test, and the functions it compiles to had brought
  the coverage of functions under its floor on `main` (91.2%, floor 91.6%) since pull request 84.

### Groups of words learned from plain text

- `grammar_learn(treebank, text)` learns groups of words from the plain text first: each word
  seen at least 5 times (the 100,000 most frequent) is placed by which of the text's 1,000 most
  frequent words stand around it, and the words are split in two by the cosine, 12 times; a
  word's group is the path of its splits (`Word.group`, -1 for none). The tagger and the parser
  read a word's group with the word, so a word the treebank does not show is read like the words
  it is used like. The splits' dot products are fused kernels on the program's math backend; the
  CPU, the GPU simulated on the CPU and the simulated QPU learn the same bytes. A grammar learned
  from `""` has no groups and reads as it did. The grammar's bytes are format 3 (the groups
  after the parser). Learned from the English Web Treebank (release 2.15) and 300 MB of English
  web text, the test set's parts of speech went from 94.56% to 95.00% right, and its heads and
  relations from 81.35% to 82.09%.

### Grammars learned from treebanks

- Grammars learned from treebanks: `grammar_learn` learns from a treebank in CoNLL-U where
  words and sentences begin, each word's part of speech, lemma and features, and the relation
  from each word to its head (an averaged perceptron, the relations by arc-hybrid transitions
  with a dynamic oracle); `grammar_load` gives a name its grammar, `grammar_read`,
  `grammar_scores`, `grammar_relations` and `grammar_tags` use it, and the module `std:grammar`
  unpacks what they give into `Sentence`, `Word` and `Scores` (`sentences`, `scores`). Learned
  from the English Web Treebank (release 2.15), it gave 94.56% of the words of the test set the
  right part of speech and 81.35% the right head and relation, and read 56,000 to 69,000 words a
  second on one thread. A grammar saves each weight in two bytes, as whole steps of a scale.

## 1.1.0

The browser's WebGPU as a level of the `gpu` chain, and of `qpu` on top of it: a WebAssembly
library whose backend is `gpu` or `qpu` runs its kernels on the browser's GPU, with the CPU's
digits (each double operation worked out exactly in WGSL), and its functions give Promises.

### The browser's WebGPU, a level of `gpu`

- A WebAssembly library whose backend is `gpu` or `qpu`, in a browser that has WebGPU and
  JavaScript Promise Integration, runs its kernels on the browser's GPU: the level
  `gpu (WebGPU: <adapter>)`, between the engine's Vulkan GPU and the GPU simulated on the
  CPU, and `qpu simulated on the gpu (WebGPU: ...)` on top of it. The shader is the Vulkan
  level's in WGSL, with each `+`, `-`, `*` and `/` of doubles worked out exactly on pairs of
  32-bit integers, so it gives the CPU's digits. The module waits for the GPU through JSPI:
  the library's functions then give Promises, called one after another, and its `async` is
  `true`; `conformaLoad({ webgpu: false })` keeps to the simulated GPU. The Vulkan and
  WebGPU levels lay a kernel out alike (`gpu_layout`, `gpu_fill`, `gpu_finish`).
- `tests/browser.sh` shows its pages with WebGPU (`--enable-unsafe-webgpu`, on SwiftShader),
  holds the shell's virtual clock while the GPU works, and takes `<name>.browser.expected`
  where a library names another level in a browser; `tests/native.sh` takes
  `<name>.wasm.expected` for a library's WebAssembly build, whose C library may give other
  last digits (the QPU's circuit angles).

## 1.0.0

The host chooses the math backend a program's kernels run on (`conforma_math_choose`,
`CONFORMA_MATH`, `conformaLoad({ math })`), and compiled programs make fewer copies and
allocations: a built-in's arguments stay where the call stands, `unpack` sizes what it makes
once, and the hashes of `std:hash` allocate nothing per block.

### The host chooses the math backend

- The host that starts a program may choose the backend its kernels run on, in place of the
  one the program names in `math { backend }`: `conforma_math_choose(name)` in C or C++, the
  environment variable `CONFORMA_MATH` for `conforma run` and built programs, and
  `conformaLoad({ math: name })` for a WebAssembly library. The name is `cpu`, `shared`,
  `gpu`, `qpu` or a registered backend's; the chains `gpu` and `qpu` fall back level by level
  as before, and `math_backend()` says which level ran.

### Fewer copies and allocations in compiled programs

- A built-in's arguments are made where the call stands and read there: nothing is
  allocated to pass them, and a list of bytes or a text given to a built-in is no longer
  copied into the list of arguments. A variable read for the last time moves into a
  built-in, as it moves into a constructor. The runtime's call is `Ctx::builtin_of`, with
  the values and their count; `ctx.builtin(name, {...}, where)` calls it.
- A `match` statement that looks into a value of its own (what a call gave) and has no
  case with a condition lets a name its case gives move out of that value where the name
  is read for the last time (`match (find(n)) { Some(xs) => { return Ok(xs); } ... }`).
- `unpack` gives a list or a map all its room at once, from the count the bytes carry, and
  `Map` values boxed or unboxed are made at their size: `OrderedMap::reserve` sizes the
  table once, to the smallest power of two that keeps it a quarter full. It no longer makes
  the words for where each number starts unless they go into a message.
- The SHA-1, SHA-256 and SHA-512 of `std:hash` hold their schedules in arrays and change
  their state where it is: a block allocates nothing (it allocated eight or nine times).
- Up to six arguments of a built-in in the interpreter are pointed to from the stack.

## 0.14.0

A space saved into bytes and loaded from them, with no file (`save_bytes`, `load_bytes`), and
put back as declared (`renew`); standard output handed over when a program flushes it or reads
its standard input, so a program can answer on a pipe; and the actors of a program opened for
calls (a library, or WebAssembly) keep their own list of fields.

### Actors of an opened program keep their own list of fields

- A program opened for calls from C or JavaScript (`conforma build --lib`, and so every
  WebAssembly build) registered its actors from a copy of the program that is freed once it
  has opened. Each actor kept a pointer into that copy, to the names of its state's fields,
  and read it when the actor was first asked for, after the program had opened. Once that
  memory had been used again, the first ask failed ("activation failed: vector", or a
  wrong count of fields), or an actor's state was saved or loaded wrong. Each actor now
  holds its own copy of the list, shared by every activation of it. A program run with
  `conforma run` or a native executable never did this: its copy lives until it ends.
- Test: an actor of an opened program asked after the memory of that copy has been taken
  and overwritten.

### A space saved into bytes, and loaded from them

- `save_bytes(S)` gives the whole space as bytes, with no file: the header, the records and
  the commit a file holds. The same space gives the same bytes: the commit's token comes
  from them.
- `load_bytes(S, data)` loads such bytes, or the bytes of a file `save` wrote, into an empty
  space: checked as a file is, all or nothing.
- Neither needs `io`, so a program compiled to WebAssembly keeps a space where there is no
  file system, and a program can keep a space inside a file of its own.
- After `save_bytes`, the next `save` to a file writes the whole space.

### A space put back as declared

- `renew(S)` empties a space and puts it back as declared: no entries or names, labels from
  1, the declared field and the random state of its seed. The same steps after it give the
  same space as in a fresh program, and the same `save_bytes`.

### Standard output handed over when asked

- `flush(stdout())` returns once everything printed and written to `stdout()` before it is
  handed to the operating system; it did nothing before, so a program that answers on a pipe
  had its answers held back until it ended. Reading `stdin()` hands it over too, before it
  waits, so a prompt or an answer is out while the program waits for its next line.

## 0.13.0

A sphere fitted with `fit_caps` lies in the spheres of its list that fit where they are, the
list taken as a set: no sphere of it must come first, and the order of the list does not
change where the sphere goes.

### Fitted spheres: the spheres to lie in are a set

- `fit_caps` no longer needs a sphere to lie in the first sphere of its list `within`: it
  lies in one of them at least, and which ones is decided by where they are, not by their
  order. It goes where it is proposed when that fits and lies in all of them; else in the
  lens of all of them, or of all but one, and so on, while that is more of them than the
  proposal lies in. The one left out is the one that meets the fewest of the rest, missing
  them by most; when each meets every other, the one the point deepest in them lies furthest
  out of; then the smallest; then the one put in last. In none of them together, it goes in
  one alone, the widest first.
- On the meaning engine's program of 10 GiB of text, its code unchanged: 1,847 spheres lie
  in two or more of their list (1,728 before), 38,855 spheres of a list are not lain in
  (39,006), every sphere is placed, in 19.0 s (19.2 s). With the engine proposing a sphere
  with several holders among them all, not in the first: 4,131 and 32,905, in 23.2 s.
- Tests: `channels.the_spheres_a_fitted_sphere_lies_in_do_not_depend_on_their_order` (the
  same spheres in three orders; two spheres apart in two orders, the proposal kept, and the
  wider taken for a proposal in neither). In
  `channels.a_fitted_sphere_goes_in_the_lens_of_the_spheres_it_lies_in` the last case's
  comment says why c is left out (it meets neither of the others); its checks are unchanged.

## 0.12.1

Every sphere fitted finds its place: `fit_caps` puts a sphere where it crosses no sphere
past its centre, so that a sphere crossed by a larger one fitted later keeps room for what
it is to hold.

### Fitted spheres cross no sphere past its centre

- `fit_caps` puts a sphere where it crosses no sphere deeply: of a sphere it crosses,
  neither holds the centre of the other. A sphere fitted later and larger could lie over
  almost all of a sphere it crossed, which then had no room left for what it was to hold: on
  the meaning engine's program of 10 GiB of text, 828 of 195,018 spheres found no place.
  With the rule every one is placed (19.2 s for all).
- The check is in the walk that looks for what a ball would hold, and in the crossings
  linked to the sphere it is walked from: a sphere the ball would cross meets that sphere.
- Tests: `channels.a_fitted_sphere_crosses_no_sphere_past_its_centre` (a ball that would
  hold the centre of the sphere it crosses, one whose centre that sphere would hold, and one
  that crosses it shallowly and stays where it was proposed).

## 0.12.0

Spheres that cross, and spheres fitted where they lie: two spheres of a space with channels
that share more than a point, neither holding the other, are linked (`meets(S, name,
"overlaps")`), and `fit_caps` puts each sphere of a batch where it fits, in the lens of the
spheres it is to lie in when they cross, so that what lies in two of them is one sphere.

### Spheres that cross, linked

- In a space with channels, two spheres that cross (they share more than a point and
  neither holds the other: some of one are the other) are linked to each other, and
  `meets(S, name, "overlaps")` gives the spheres an entry crosses. A conformal map keeps
  what holds what, but it cannot keep every pair of spheres apart; the space says which
  ones cross.
- The links are found as a sphere comes in, without a scan. A sphere that crosses the new
  one meets it, and so does every sphere that holds it: it lies inside the holder that the
  walk for what the new sphere holds starts from, and that walk passes it, or it crosses
  that holder and is one of the holder's own links. With no holder, the walk starts from the
  spheres that nothing holds. Removing a sphere, moving it or changing its radius drops its
  links and finds them again.
- A saved space keeps the links; a space saved with them does not load in 0.11.0 or earlier
  ("a meet out of range").
- Tests: `channels.spheres_that_cross_are_linked_both_ways` (crossing, touching, a lens, a
  removal, a radius, a move, a save and a load);
  `channels.the_links_inside_are_those_a_scan_of_every_pair_finds` now also checks every
  sphere's crossings against a scan of every pair; the program of
  `channels_lang.grades_meets_walks_and_searches_in_a_program` and
  `tests/native/space_channels.conforma` read them.

### Spheres fitted where they lie

- `fit_caps(S, names, centres, radii, within)` puts many spheres in a space with channels
  in one message, each where it fits: in the first sphere of its list, in no sphere but
  those of the list and the spheres that hold them, and holding no entry. A sphere to lie
  in two spheres that cross goes in their lens. It gives, for each name, the spheres of its
  list it lies in; a name it found no place for is not put in.
- A sphere goes at the centre and radius proposed when that fits and lies in every sphere of
  its list. Otherwise it goes in the lens of the whole list, or of the first sphere and each
  of the rest in turn that can join it: about the point deepest inside them (on the arc
  between two centres; for more, steps toward the centre of the sphere it is least deep in),
  then about that point in 48 directions drawn from its label (between the axes and their
  diagonals, where a program that places siblings along those has put them) and each axis
  both ways, nearer, then smaller.
- The check is the walks of the links: the smallest spheres that would hold it, down from
  the first sphere of its list and the spheres that cross it (every crossing is linked), and
  what it would hold, down from the one of those with the fewest links. The meaning
  engine's program of 10 GiB of text (194,190 spheres) is fitted in 23.6-24.0 s (two runs);
  with the walk from the spheres nothing holds and the 450 axes and diagonals, 118.1 s.
- Tests: `channels.a_fitted_sphere_goes_in_the_lens_of_the_spheres_it_lies_in`,
  `channels.a_fitted_sphere_finds_the_lens_of_more_spheres` (spherical and elliptic),
  `channels.a_sphere_that_fits_nowhere_is_not_put_in`,
  `channels.fitting_a_sphere_checks_what_it_is_given`,
  `cov_b_engine.spheres_fitted_in_batches`, and `tests/native/space_channels.conforma`.

## 0.11.0

No message left behind in an actor's mailbox, and a new sphere's meets found from the sphere
that holds it: an actor that gave up its turn as a message came in could leave the message
unrun and the program waiting for good, and a sphere put in a space with channels now looks
for what it holds from the sphere that holds it, not from the top of the space.

### A new sphere's meets found from the sphere that holds it

- In a space with channels, a new sphere looks for what it holds down from the sphere that
  holds it with the fewest links, not from the top of the space: what it holds lies inside
  every sphere that holds it. Among nested spheres the walk passes over the new sphere's
  siblings only, where it passed over the siblings of every sphere above it. The links are
  the same.
- The walks over the links (what holds a new entry, what a new sphere holds, `over`, `under`)
  mark what they have seen in a list kept by each thread and numbered by walk, not in a hash
  set made for each call; the walk for a batch of points still runs on the threads.
- Measured in svr-net/meaning (a question places the spheres of the names it needs, then walks
  them), on a program of 1.58 million facts, three runs each, the old and the new taking
  turns: `ask water` 16.4-17.8 s before, 9.6-11.0 s after; `impact water` 6.2-7.8 s, then
  5.4-6.2 s; `ask Paris` 8.0-9.4 s, then 8.2-8.6 s. The answers are the same line for line.
- Tests: `channels.the_links_inside_are_those_a_scan_of_every_pair_finds` puts spheres nested
  three deep, and spheres and points scattered over them, in a shuffled order, then takes a
  third out, and checks each entry's links against a scan of every pair.

### No message left behind in an actor's mailbox

- Fixed: an actor that gave up its turn, having read its mailbox empty, while a message was
  sent to it could leave that message in the mailbox with nobody to run it: the sender saw
  the actor still scheduled and left it to run the message, but the actor had read its
  mailbox before the message was in it. It cleared its flag with a store, which can wait in
  the processor's store buffer while the mailbox is read. The system then never became idle,
  and `run_until_idle`, and so the end of every program, waited for good. Seen in
  svr-net/meaning: `findings` over a program of 1.58 million facts finished its work and did
  not exit; its process held one message in the mailbox of the space's coordinator, which was
  not scheduled. The turn is now given up with an exchange, which reads the flag the sender
  wrote and so sees its message.
- Tests: `actor.no_message_is_left_behind_when_an_actor_hands_back_its_turn`: 1.2 million
  messages from three threads to 64 actors whose handler does nothing, each handled.

## 0.10.0

Caps in batches: `insert_caps` puts many caps in a space in one message and `remove_all`
takes many entries out, where `insert_cap` and `remove` are two messages each; in a space
with channels each cap of a batch meets those before it, as one at a time.

### Caps in batches

- `insert_caps(S, names, centres, radii)` puts many caps in a space in one message, in the
  order given, each as `insert_cap` puts it (a radius of 0 is a point); in a space with
  channels each meets those before it as it comes in, so the links are those of the caps put
  in one at a time. Every name or none: a name the space holds, or one given twice, is an
  error before anything changes.
- `remove_all(S, names)` removes many entries in one message, each as `remove` removes it; a
  name the space does not hold is left out. Each gives the number of entries it put in or
  took out.
- Each `insert_cap` is two messages to the space's actors and two replies (the name, then the
  entry), and each `remove` two more; a program that builds a space of many caps and empties
  it again (the meaning engine places every name of a program as a cap for each question)
  spends its time waiting on the replies. A batch is two messages in all.
- Tests: the unit tests (a space without channels, an empty batch, a batch of the wrong
  sizes, a negative radius, a name the space holds), `tests/native/space_batches.conforma`
  (nested caps in a space with channels, the links after a removal, a space without them),
  and the example in the language reference. `site/reference.html` explains both.

## 0.9.0

Router channels by grade in the EC-HNSW index: points, pairs, circles and lines, spheres and
planes each searched in a graph of its own, linked where they meet, with walks up and down
what holds what. The website explains every function of the language, in the format of the
meaning page, and the tests run 99.8% of the lines of the source.

### Test coverage

- `tests/cli.sh` runs what no check ran before: no command, `help` and `version`; each option
  without its value; `bench` with too few points, and with more than a list can hold (an
  error a command throws); `fmt` of a program it cannot parse, `fmt --check` and `fmt` to
  standard output; `export-qasm` to standard output and `emit-cpp -o`; an actor that fails
  with no restart left; the REPL's `:help`, `:ir` and `:qasm`, and brackets inside a string
  or a comment; `build` with no runtime where `--runtime` says, from standard input, of a
  name with no stem, and with the C++ file of an `extern` block in a library and in
  WebAssembly when the compiler fails; `run` with no temporary directory, and of a program
  that ends on a signal (exit 128 + the signal).
- Unit tests: the order of the keys of a parallel map of every kind (a Bool, a list of
  numbers, bytes, 128-bit integers, a point of unsigned words in Z order); an empty index
  with channels and the memory of its shapes; the gates and calibrations of a gate table,
  a quantum machine's numbers, an actor system's settings, a case that takes the rest, a
  path integral's steps.
- `tests/native/space_threads.conforma` waits up to 120 s for a reply (`ask_timeout`):
  under the coverage build its batch took longer than the default 5 s and the program
  failed, on CI as well.
- The lines that run only with a Vulkan GPU (a build with `CONFORMA_GPU`, which the target
  `gpu` runs) and `insert_all`'s rollback (only when the router's reply misses the ask
  timeout or memory runs out) are marked as left out, with the reason beside each.
- Measured by the docker target `coverage`: lines 99.8% (28,874 of 28,912), functions 91.7%
  (5,625 of 6,128); on `main` before, as CI measured it, 99.5% (28,791 of 28,929) and 91.6%.
  The floor rises to lines 99.5 and functions 91.6.

### The website in the meaning page's format

- Every page of `site/` is laid out like the page of svr-net/meaning: dark bands, one for
  each section, under a header that stays at the top with the name, the version and a link
  to every page. A page opens with its title, a lede and its sections in a row ("On this
  page"); the sidebar and its menu button are gone, and each page ends with a map of the
  site. On a narrow screen the links in the header scroll sideways, kept on this page's.
- `site/assets/site.css` takes the meaning page's colours: blue bands, gold code, green for
  what a program prints, and the same colours for the code's words. Printing a page leaves
  the header, the map and the bands' colours out.

### Every function on the website

- `site/reference.html`, "Every function": each of the 277 functions built into the
  language, the 24 methods of `ParMap`, `ParSet` and `ParIndex`, the 20 gates and the 173
  functions of the standard library, with its signature, what it does and the effect it
  needs. Every page links it, after the standard library.
- `tests/site.sh <conforma> <site/> <src/>` checks the page against the language: an entry
  for each name the checker takes as a built-in function (`src/typecheck.cpp`), each method
  of the shared maps and sets, each gate (`src/quantum.cpp`) and each function `conforma lib`
  lists, and no entry for anything else. The `test` and `coverage` targets give it `src/`.
- The language reference and the site named two functions that do not exist, `unwrap_err`
  and `i64(x)`; they now name `unwrap` alone and `int(x)` for `I64`.

### Router channels by grade in the EC-HNSW index

- `space S { ..., channels: grade }`: a router channel for each grade of entry - points (1),
  point pairs (2), circles and lines (3), spheres and planes (4). Each channel is a graph of
  its own (an entry links only to entries of its grade) with its own entry point and levels,
  and an entry's level comes from a hash of its name (`key_level`), so the same names make
  the same levels in any order. `channels: one` (the default) is the one graph of before,
  and its files are written byte for byte as before.
- Entries that meet are linked across the channels, found exactly when an entry comes in: a
  point, a pair, a circle or a sphere inside a sphere, a point on a sphere's boundary or on a
  circle, a pair whose points are on a circle, a point that ends a pair. Containment is kept
  as its direct links (to the smallest spheres that hold an entry), so a walk up or down
  them is every sphere that holds an entry, or everything a sphere holds, without a scan.
- New built-ins: `insert_pair(S, name, a, b)`, `insert_circle(S, name, a, b, c)`,
  `grade(S, name)`, `meets(S, name, how)`, `over(S, name)`, `under(S, name)`,
  `nearest_grade(S, g, q, k)`, `nearest_across(S, q, from, to, k)`, `level_up(S, name)`,
  `level_down(S, name)`. In a space with channels `insert` makes a point and `insert_cap`
  with a radius above 0 a sphere; `insert_all` finds what each new point meets on the
  threads. `nearest` and the routes go through the points' channel.
- Saved and loaded with the rest of a space: a record of each entry's grade, shape and
  meets (type 11) and one of the channels' entry points (type 12); a space with channels
  loaded into one declared without them, or the other way round, is an error that says so.
- The C++ API: `HnswParams::channels`, `EcHnsw::insert_point`, `insert_sphere`,
  `insert_pair`, `insert_circle`, `grade_of`, `meets`, `over`, `under`, `search_grade`,
  `search_across`, `level_up`, `level_down`, and `insert_batch` with keys. New tests:
  `tests/test_channels.cpp` (24) and `tests/native/space_channels`.

### A website

- `site/`: the website of the language, static pages written by hand (HTML, CSS and a small
  script that colours code, with nothing loaded from another site), to be published at
  https://svr-net.github.io/conforma/. Sixteen pages: what Conforma is, getting started, a
  tour of the language (values and types, structs and enums, functions, modules and effects),
  concurrency, math and geometric algebra, spaces, quantum operations, the library, interop,
  binary formats, the measurements, what it is not yet, and the releases.
- Every program a page shows is a file of `site/examples/` with what it prints beside it.
  `tests/site.sh` runs each one with the interpreter (or checks it, where it calls C++ or
  needs a file), compares what it prints, writes, traces or rejects with the files, compares
  every block of code and output on the pages with its file byte for byte, and checks every
  internal link and anchor. It runs in the Dockerfile's `test` target, with `site/` copied
  in last; no other image holds the site.
- `.github/workflows/pages.yml`: a pull request that touches `site/` builds the Pages
  artifact; a push to `main` builds and deploys it with GitHub Pages (Settings > Pages >
  Source: GitHub Actions). Every action is pinned to a commit.

### The ParMap store: a put at a chunk's end appends in place, and Z-order heads

- A header's word now holds its chunk and the number of the chunk's cells in use (bits 48 to
  54 with 64-bit pointers, chunks aligned as malloc aligns them; bits 1 to 7 with 32-bit
  pointers, chunks on multiples of 256). A put whose key goes after the last cell of a chunk
  with room claims the next cell (a compare-exchange from empty, so one thread writes each
  cell), writes it, and counts it in by one compare-exchange on the header's word, in place
  of copying the chunk (about 1 KB). A reader loads the word once and reads the cells it
  counts, which never change, so readers still never wait. When there is no room or the
  cell is taken, the put copies the chunk as before; when the word changed, it looks again.
  A copy that puts a key at the end is made with room for 64 cells, and a thread whose new
  key comes right after its last one in a full chunk splits that chunk at the new key, so
  its run goes on by appends.
- Z-order keys get a real head word: the first 64 bits of the interleaved coordinates (the
  order `z_compare` gives), in place of 0, so searches in Z order compare cells and links by
  one word until two heads are equal.
- Fixed, older than this change: a split that found a redirect already linked after its
  header (one whose freeze had failed) linked another, and since a plan splits at the first,
  every later split happened one redirect behind: chunks filled by four threads were left at
  21 and 43 cells (with the appends in, 1,025 to 2,253 headers for 40,000 rising keys put
  in blocks of 1,000, against 625 for one thread). A split now uses the pending redirect:
  640 to 664 headers.
- What stays the same: no lock, readers never wait, an entry goes live in every order by one
  compare-exchange, epoch-based reclamation, `within` with BIGMIN, and the language surface.
- Tests: the existing tests are unchanged; three new store tests in tests/test_par.cpp: four
  threads putting rising runs of keys in blocks while walks go on in both orders (with a
  bound on the number of headers), four threads appending at one end at once and then
  removing while walking back, and Z-order heads (2, 3 and 16 coordinates) keeping the order
  of `z_compare` in walks both ways and in `within`. The store tests ran clean three times
  each under ThreadSanitizer and under AddressSanitizer with UndefinedBehaviorSanitizer, and
  once each with the chunk cache off (so that every chunk is freed where LeakSanitizer sees
  it).
- Measured, compiled, in the docker image on the shared 4-core machine, the store before
  this change and after it back to back in one container, three runs each (the range of the
  three), nanoseconds per operation, load average about 1. By `par_for` on four threads,
  put in ascending order: 298 to 468 before, 43 to 150 now (238 to 269 for the store with a
  node for each key, before 0.8.0). The other rows: four threads, put scattered 705 to 940
  before, 719 to 993 now; get scattered 204 to 261 and 202 to 351; get ascending 68 to 74
  and 55 to 112. One thread, 10^6 Int keys: put scattered 506 to 763 and 584 to 672; get
  in that order 472 to 682 and 546 to 631; get ascending 137 to 156 and 137 to 157; put
  ascending 153 to 159 and 138 to 145 (a `Map` in the same runs, the same code in both:
  put 66 to 72 and 67 to 85, get 33 to 40 and 38 to 48). Walks, per entry: 10^5 keys of
  10^6 forwards 16 to 20 and 18 to 28, backwards 13 to 18 and 13 to 22; the whole map 28 to
  34 and 33 to 39 forwards, 38 to 46 and 37 to 44 backwards. Boxes, microseconds a box: 100
  x 100 of 1000 x 1000 by `within` in Z order 2,538 to 3,068 and 2,356 to 2,526, by
  `within` on the order of the keys 9,269 to 11,452 and 7,974 to 9,581, a walk over every
  point 58,960 to 68,057 and 57,282 to 63,211; 20 x 20 x 20 of 100^3: 3,298 to 3,764 and
  3,263 to 4,245; 20,837 to 25,148 and 20,516 to 28,236; 58,016 to 62,976 and 58,206 to
  75,896. Peak resident memory for 10^6 entries less a run without them: 87.7 to 87.8
  bytes an entry before, 87.6 now for a ParMap<Int, Int>; 170.2 to 170.5 and 170.2 to
  170.4 with one index. The `Map` rows, the same code in both, differ by up to 20% between
  the two, which is the noise of these runs; four more runs with the order of the two
  turned every other time gave medians within it for every row but the forward walk of the
  whole map (35 before, 42.5 now; 32 and 33 in the runs above), which is not settled.

### Test coverage, measured and held to a floor; four mistakes of the command fixed

- `docker build --target coverage -o out .`: the library, the command and the unit tests
  built with the new CMake build type `Coverage` (`-O0 --coverage -fprofile-update=atomic`),
  then the unit tests (one process for each processor), `tests/cli.sh`, `tests/native.sh`
  and `tests/site.sh` run on that build; the programs `native.sh` compiles are compiled with
  `--coverage` too (`tests/coverage_cxx.sh`), so that what they run of `native.hpp` and of the
  library counts. gcovr counts the lines (that hold code), the functions and the branches
  (not an exception's) of `src/` and `include/`: `summary.txt`, `files.txt` (each file, with
  counts and percent), `missing.txt` (the lines and functions no run reached) and
  `exclusions.txt` (what is left out, with the reason), written by `tests/coverage_report.py`.
  Measured on main 726b47a with this change: 96.4% of the lines (27,116 of 28,115), 90.9% of the
  functions (5,440 of 5,983) and 82.5% of the branches (42,308 of 51,221), in 37 minutes on 4
  processors that other builds shared.
- The CI job `coverage` runs the target after a push to `main` (not on pull requests, whose
  job `test` runs every test; a release does not wait for it) and fails when the lines or the
  functions covered fall below `tests/coverage-floor.txt` (`tests/coverage_floor.sh`), set to what was measured,
  rounded down to a tenth: lines 96.4, functions 90.9. The floor is raised as tests are
  added, up to 100.
- `tests/native.sh` takes the seconds a program may run from `CONFORMA_TIMEOUT` (120 by
  default; the coverage target gives 3600).
- `conforma fmt --write` writes the canonical form beside the file and renames it into
  place, with the file's permissions: a write that failed (no room, a file too large) left
  the file emptied and exited 0. It now says `cannot write`, exits 2 and leaves the file as it
  was.
- `conforma export-qasm -o` checks its write after flushing it: one that failed on the last
  buffer exited 0.
- A directory given as the program, or imported, cannot be read: `cannot read` and exit 2 (as
  for a file that is not there), E0213 for an import. It ended with exit 1 and libstdc++'s
  `basic_filebuf::underflow error reading the file`.
- `conforma build` that stops before the compiler runs (an archive, a header or a loader it
  cannot write) removes the C++ it wrote (unless `--keep-cpp`) and the header; it left them
  behind.
- Coverage of the parser, the IR, the C++ back end and the WebAssembly output to every line
  and function; `conforma explain --ir` printed the fused kernels `abs`, `sqrt`, `exp`, `acos`
  and `asin` as `neg`, and now prints their names.
- Two mistakes of the actor runtime fixed, found by the coverage of `src/actor.cpp`: a
  write-ahead log that refused an append ended the process (the exception left a pool
  worker); now the asker gets an error, a `DeadLetter` "not logged: ..." is sent and the
  message is not handled. A step that threw (an event hook) left the actor marked as
  scheduled but out of the run queue, so it never ran again; it is now put back.

## 0.8.0

Ordered maps, sets and indexes shared by threads and actors without a lock (ParMap, ParSet,
ParIndex), kept in chunks of 64 keys; and a write-ahead log of actor state, so a process
killed at any point loses nothing it acknowledged.

### Ordered maps and sets shared by threads: ParMap, ParSet and ParIndex

- `ParMap<K, V>` and `ParSet<T>`, made by `par_map()` and `par_set()`: entries kept in the
  order of their keys, shared by every copy (as an Atomic is) and by the threads of
  `par_for`, `par_fold`, `par_collect` and actors, without a lock: a lock-free skip list
  whose removed nodes are freed by epoch-based reclamation (`include/conforma/par.hpp`). The
  same store in the interpreter and in a compiled program (`cf::ParOf`).
- `put`, `put_new`, `add`, `remove`, `get`, `has`, `size`, `first`, `last`, `first_key`,
  `last_key`, `pop_first`, `pop_last`, `walk`, `walk_back`, `walk_from`, `walk_back_from`,
  `walk_between`, `walk_back_between` (a walk stops where its function gives false),
  `keys_from`, `values_from` and `within`.
- More orders of the same entries: `index(f)` orders them by a key worked out from each value
  (a map is reached from its values this way), `index_z(f)` by a point of 1 to 16 numbers in
  Z order, where `within(lo, hi, f)` finds the entries in a box and jumps over the stretches
  of the order outside it (BIGMIN, by the most significant differing bit). An index reads as
  its map does (`ParIndex<I, K, V>`, `ParIndex<I, T>`); an entry goes into every order and
  leaves every order by one compare-exchange, and `pop_first` and `pop_last` work on each.
  Indexes are made before the first value goes in (E0900 after it), at most 7.
- Keys: numbers by value (a Float -0 is 0; NaN last), Strings byte by byte, lists item by
  item, structs field by field, enums (Option and Result too) by variant and then what they
  hold. Two puts of one key take effect one after the other: one finds what was there, and
  the value that stays is the one no put gave back.
- The checker refuses a key with no order, `==`, a map key, `pack`, a write through an index,
  `within` on a key that is no point, a key function with effects (E0327) and a ParMap in
  actor state (E0704); `par_map()` with no type is E0312. A message may carry one.
- Tests: tests/test_par.cpp (the store: puts, walks both ways, Z order and BIGMIN, two
  threads on one key, four threads putting, removing, reading, walking and popping at once),
  six tests in tests/test_library.cpp, and tests/native/par_map.conforma (threads: 4, left out
  of the WebAssembly run) and par_map_index_error.conforma for both back ends. The store tests
  ran clean five times each under ThreadSanitizer and AddressSanitizer with
  UndefinedBehaviorSanitizer, and par_map.conforma compiled against a ThreadSanitizer runtime
  three times.
- Measured, compiled, inside the docker image on the shared 4-core machine, three runs each
  (the range of the three; another build ran on the machine meanwhile). 10^6 Int keys on one
  thread, nanoseconds per operation: ParMap put 2,028 to 2,828, get in the order of the puts
  2,646 to 3,700, get in ascending order 351 to 515; `Map` put 95 to 100, get 35 to 42 and 34
  to 44. By `par_for` on four threads (wall time over all of them): put 746 to 801, get 900 to
  1,000 and 180 to 203 (on one thread of the pool: 2,119 to 2,359, 2,586 to 3,321, 332 to
  364). Walks over 10^5 keys of 10^6: 126 to 197 ns an entry forwards, 324 to 435 backwards
  (each step back is a search); the whole map 188 to 222. Boxes in 10^6 points, per box:
  100 x 100 of a 1000 x 1000 grid (10^4 points) 2.1 to 3.4 ms by `within` in Z order, 24 to
  31 ms by `within` on the order of the keys, 247 to 256 ms by a walk over every point;
  20 x 20 x 20 of a 100^3 grid (8,000 points) 4.0 to 5.0 ms, 46 to 60 ms and 232 to 307 ms.
  Peak resident memory for 10^6 entries, less a run of the same loop without them: 121
  bytes an entry for a ParMap<Int, Int>, 221 with one index, 33 for a `Map<Int, Int>`.

### A write-ahead log of actor state: a killed process loses nothing it acknowledged

- With `system { store: "dir" }`, every change a handled message makes to an actor's state
  is appended to the store's log before anything acknowledges the message: the answer of an
  ask, and every message its handler sends, wait until the log holds the fields it changed
  (a handler that asks, or sends to a bounded mailbox, has what it changed so far written
  first). A message that changes nothing writes nothing; a handler that fails writes
  nothing. The same files and the same behaviour in the interpreter and in a compiled
  program (`StateLog` in `include/conforma/actor.hpp`, `src/actor.cpp`).
- When a program starts, each actor's state is its snapshot file with the log replayed
  after it; the store then writes the snapshots and removes the log. A record cut short by
  a kill is told by its CRC-32 and dropped; a wrong checksum before the last record is
  damage and stops the start. A log longer than `log_bytes` (64 MiB if not set) is
  checkpointed: the snapshot of every actor it changed is written, the old log removed.
- `durability`: `"flush"` (the default: written to the operating system before the
  acknowledgement), `"sync"` (also fdatasync), `"none"` (no log, the store of 0.7.0).
  E0306 for another value, and for a `log_bytes` below 4096.
- No lock: a record takes room in one of two buffers by fetch-add; the thread that needs
  it written becomes the flusher by compare-exchange or spins with backoff while another
  writes, so the records of every actor that came in meanwhile share one write and, with
  `"sync"`, one fdatasync. The snapshot file of one actor is written by whoever takes its
  flag by compare-exchange.
- The files are records with a CRC-32 (the frame of the spaces' files): `log-<n>.wal`
  (FIELDS, WHOLE, EMPTIED, each with the actor, its record number and the fields) and
  `Type@key.snap`, now a header, a HEAD record (the number of the last record it holds) and
  one FIELD record a field; a snapshot of 0.7.0 is still read. The format is in
  docs/language.md.
- With a log, a restart after a failure starts from the state after the last message the
  actor handled. A WebAssembly program keeps the store of 0.7.0 (`durability` is taken as
  `"none"`). Atomic, ParMap and functions stay refused in state (E0704), as before.
- Tests: `state_log.*` in `tests/test_actor.cpp` (records and checksums, replay of a record
  over the one before it, a record cut short or with a wrong checksum, checkpoints with at
  most two logs on disk, group commit of eight threads, a reply after the log holds the
  change); `tests/cli.sh` kills a program that prints each acknowledgement with SIGKILL at
  a random point, ten times each in the interpreter on one and two threads and compiled,
  and reads every acknowledged change back; `tests/native/actor_log.conforma`.
- Measured compiled in the docker dev image on 4 shared cores, three runs each (one actor
  answering 10^6 asks one after another; 64 actors told 10^6 messages from the top level on
  4 threads). One actor: no store 327-344 ms, the store of 0.7.0 (its binary) 311-382 ms,
  `"none"` 311-504 ms, `"flush"` 1135-1271 ms (0.79-0.88 million messages a second);
  `"sync"` 20000 asks in 2738-2951 ms (6800-7300 a second, an fdatasync each). 64 actors: no
  store 818-1876 ms, the store of 0.7.0 1148-2020 ms, `"none"` 627-1064 ms, `"flush"`
  2199-3212 ms; `"sync"` 10^5 messages in 7632-10536 ms (9500-13100 a second, records
  sharing fdatasyncs). A record of that actor is 80 bytes. Killed after 10^6 messages with
  `log_bytes` of 1 GiB: 80,000,016 bytes of log, and opening the store and one ask took
  324-392 ms against 6 ms for a store that was closed; with the default 64 MiB, 12.9 MB of
  log and 68-86 ms; 16 MiB, 12.9 MB and 53-76 ms; 1 MiB, 309,456 bytes and 11-16 ms (8-12 ms
  closed). The time to the 10^6th answer was 2020-2374 ms with 1 MiB and 1279-1483 ms with
  64 MiB. Not measured: a store on a real disk with `"sync"` (the docker overlay was used),
  and many actors with big states.

### The ParMap store: keys in chunks, faster and smaller

- Each order of a ParMap, ParSet and ParIndex is now a lock-free skip list of chunks of up to
  64 keys in order (`include/conforma/par.hpp`), in place of a skip list with a node for each
  key. A cell of a chunk is the first 8 bytes of a key, compared as one word, and the item
  that holds the key. A chunk is never changed: a put or a removal installs a copy by one
  compare-exchange on the header's word; a full chunk is split in two by steps that each
  are one compare-exchange, which any thread can do and none can do twice (a header for the
  upper half is linked first and passed over by searches, then the chunk is frozen, the
  halves agreed and installed); an emptied chunk's header is unlinked. Keys that come in
  rising order fill each chunk. The links of the skip list carry the first key word of the
  header they point to, so a search compares without loading the header. A new key's slot,
  its entry and its places in the indexes are one allocation. Freed chunks are kept by each
  thread for its next copies, and what waits for reclamation is collected every 32
  retirements. What stays the same: no lock, readers never wait, an entry enters and leaves
  every order by one compare-exchange, the walks, `within` with BIGMIN, epoch-based
  reclamation, and the language surface.
- Why: a profile of the old store gave 97% of a get to the loads of one node after another
  in the search, and most of a put to the search for its place. Now a get loads a few
  headers and one chunk, and a walk reads chunks as arrays (backwards too, where each step
  back was a search).
- Tests: the existing store tests and ParMap tests pass unchanged; three new store tests in
  tests/test_par.cpp: four threads splitting chunks while others walk both ways, walks going
  on while every entry is taken out and put back (popped from an index and removed from the
  top, on two threads), and a rising run of keys filling each chunk. The store tests ran
  clean three times each under ThreadSanitizer and under AddressSanitizer with
  UndefinedBehaviorSanitizer.
- Measured, compiled, inside the docker image on the shared 4-core machine (load average 8 to
  12 from other builds), the old store and the new back to back, three runs each (the range
  of the three), nanoseconds per operation. One thread, 10^6 Int keys: put in scattered order
  2,036 to 2,123 before, 683 to 724 now; get in that order 2,376 to 2,792 before, 684 to 768
  now; get in ascending order 329 to 388 before, 165 to 187 now; put in ascending order 228
  to 294 before, 157 to 189 now (a `Map` in the same runs: put 75 to 101, get 38 to 66). By
  `par_for` on four threads (wall time over all): put scattered 1,347 to 1,543 before, 1,253
  to 1,549 now; get scattered 1,450 to 1,854 before, 610 to 751 now; get ascending 230 to 250
  before, 154 to 189 now; put ascending 238 to 269 before, 608 to 661 now (slower: each put
  copies a chunk). Walks, a counter added to for each entry: 10^5 keys of 10^6 forwards 104 to
  194 before, 17 to 59 now; backwards 342 to 415 before, 13 to 37 now; the whole map 171 to
  207 and 329 to 412 before, 31 to 44 and 43 to 72 now. Boxes in 10^6 points, microseconds a
  box: 100 x 100 of 1000 x 1000 by `within` in Z order 3,450 to 4,610 before, 2,743 to 2,809
  now; by `within` on the order of the keys 21,945 to 32,744 before, 11,648 to 11,746 now; a
  walk over every point 210,455 to 318,420 before, 66,916 to 82,220 now. 20 x 20 x 20 of
  100^3: 3,683 to 4,911 before, 4,202 to 4,514 now; 39,774 to 57,925 before, 27,456 to 30,446
  now; 267,622 to 296,812 before, 65,587 to 90,921 now. Peak resident memory for 10^6
  entries less a run of the same loop without them: 112.8 to 112.9 bytes an entry before,
  87.5 to 87.7 now for a ParMap<Int, Int>; 213.0 to 213.1 before, 170.1 to 170.4 now with one
  index (a `Map<Int, Int>` 33.3 to 33.5).

## 0.7.0

Parallel folds and loops over ranges without a list, atomics shared by threads and actors,
and an EC-HNSW index three to eight times faster with the same graph and the same digits.

### A parallel fold, loops over a range that make no list, and atomics

- `par_fold(xs, init, step, combine)` (`std:list`): the items folded in parts by `step` from
  `init`, and the values of the parts joined first to last by `combine`. The parts are
  decided by the number of items alone (up to 1024 items one part; more, at most 1024 parts),
  so the value is the same on one thread and on many, Floats included, digit for digit. A
  compiled program with a pool of threads folds the parts on its threads (`cf::par_fold`);
  the interpreter folds the same parts one after another. Of steps that fail, the first
  item's is reported.
- `par_for(xs, f)` (`std:list`): calls `f` with each item, shared out among the threads of a
  compiled program in no fixed order; what it does, it does to an `Atomic`.
- `range(a, b)` handed to `par_collect`, `par_fold` or `par_for` makes no list: the checker
  reads the call as `par_collect_range(a, b, f)`, `par_fold_range(a, b, init, step,
  combine)` or `par_for_range(a, b, f)`, which go over the integers themselves, in the
  interpreter and in the compiled program. (`for i in a .. b` made no list already, in
  either.)
- `Atomic<Int>` and `Atomic<U64>`: one integer shared by every copy of the value, made by
  `atomic(x)`, with `load`, `store`, `exchange`, `fetch_add`, `fetch_sub` and
  `compare_exchange` (which gives the value it found), each sequentially consistent: a
  lock-free `std::atomic` of 64 bits in a compiled program (`cf::Atomic`), and the same
  operations on the same cell in the interpreter. The functions handed to `par_collect`,
  `par_fold` and `par_for` may change one; an Atomic travels in a message and the actor that
  gets it shares the cell. It is not kept in an actor's state (E0704), not compared, no map
  key and not packed (E0302).
- E0327 covers `step` and `combine` of `par_fold` and the `f` of `par_for`, and its hint says
  what to do instead (for `par_for`: count in an Atomic).
- Measured, compiled, inside the docker image on the shared 4-core machine (wall time of the
  process, best of three; a program that does nothing takes 3 to 5 ms): the sum of the
  squares of 0 .. 10^8 by `par_fold(range(0, n), 0, square, add)` takes 44.0 ms on one thread
  and 18.6 ms on four; the plain loop `for i in 0 .. n { s += i * i; }` 36.1 ms. Over 10^9:
  395.4 ms, 152.4 ms, and 327.3 ms for the loop. The peak resident memory (`ru_maxrss`) of the
  range form is 6.7 to 6.9 MiB at 10^7, 10^8 and 10^9 items, the plain loop's 6.4 to 6.7 MiB;
  folding a list made by `range(0, n)` takes 135 MiB at 10^7 and 1,031 MiB at 10^8.

### A faster EC-HNSW index, with the same graph and the same digits

- The index keeps the entries' points side by side in one block aligned to cache lines,
  their Omega and tombstones in arrays of their own, and the links of layer 0 in
  `M_max0 + 1` words an entry (the count, then the ids). A search reads a neighbour's point
  without a pointer to follow, and asks the points of the neighbours it has not seen into
  the cache as it finds them.
- The dot products of a batch keep the eight lanes of a sum in registers (the same order of
  sums, so the same digits); the buffers of a batch, the heaps of a search and its marks of
  what it has seen (a 16-bit stamp an entry, cleared once in 65,535 searches) belong to the
  thread and are not allocated again.
- Once the beam of a search is full, a kernel first gives a lower bound of each distance,
  squared (`2 (h + h^3 / 6 + 3 h^5 / 40) <= acos(c)`, `h^2 = (1 - c) / 2`, no root taken),
  and a neighbour whose bound is beyond the farthest of the beam, with a margin of 1e-12
  (a thousand times the rounding of either), gets no `acos`. The rule that keeps the links
  diverse takes the same bound against `gamma` times the candidate's distance. The bound is
  a kernel like the others: offered to the backend, run from its description by `shared`.
- `insert_all` makes each entry's choice of links on the threads too (a choice reads only
  the points, which linking does not change), then the links back to each list, in the
  order of the entries, one task a list: the graph is the one of linking the entries one
  after the other, on any number of threads.
- `exact` sorts only the `k` nearest of the scan.
- `vector_of` in C++ gives a copy of the entry's point, made at the first call; it stays
  valid until the point changes, `compact` drops the entry, or the index goes. `point_of`
  copies the point into a `Vec` of the caller's and keeps nothing: `vector(S, name)` in the
  language uses it.
- A saved entry whose list on layer 0 is longer than `M_max0` is refused when it is loaded
  (the index has `M_max0` places for it; `check_invariants` refused such a list before).
- The graph, the hits and their digits are those of 0.6.0: at 20,000 and at 100,000 entries
  of 32 coordinates (the settings below), the digests of the graph built one insert after
  another, of the graph `insert_batch` builds on 1 and on 4 threads, of the hits of 1000
  queries and of the exact answers were the same before and after (`--bench
  --filter=space_basis_profile`, which prints them; `CONFORMA_PROFILE_N` sets the size).
- Measured at 100,000 entries of 32 coordinates (M 16, `M_max0` 32, `ef_construction` 200,
  `ef_search` 64, 1000 queries; `--bench --filter=space_basis_at_1e5_entries`, 0.6.0 and
  this build one after the other in one image on 4 cores, load average 0.5 and 1.0 at
  their starts):

  | | 0.6.0 | now |
  |---|---|---|
  | one insert after another | 207.3 s | 61.6 s |
  | recall@10 | 0.8510 | 0.8510 |
  | a query | 484.3 us | 114.9 us |
  | `insert_batch` on 1 thread | 192.3 s | 65.0 s |
  | `insert_batch` on 4 threads | 131.0 s | 16.7 s |
  | `search_batch`, 1000 queries, 1 thread | 0.531 s | 0.109 s |
  | `search_batch`, 1000 queries, 4 threads | 0.095 s | 0.029 s |
  | bytes an entry, resident | 616 | 539 |
  | bytes an entry, counted by `memory_bytes` | 588 | 669 |

  `memory_bytes` counts the room the arrays have grown to: they double as they grow, so at
  this size they have room for 131,072 entries; the pages not written yet are not resident.

## 0.6.0

The elliptic conformal geometric algebra in full and spaces as the basis of a meaning engine:
sparse and accurate kernels in up to ten dimensions with batches, every grade, involution,
product, inverse and conformal map with the objects and relations a meaning engine reads,
and the EC-HNSW index with tags and filtered search, concepts as caps, the graph, batches on
threads, and spaces saved to and loaded from a file.

### Faster and more accurate kernels for geometric algebra

- `math.h` has the accurate sums `CONFORMA_MATH_SUM_ACCURATE` and
  `CONFORMA_MATH_SUM_ACCURATE_SQRT`: the digits of a sum done in about twice the precision,
  rounded once (Dot2 and Sum2: each product taken exactly with `fma`, TwoSum in every lane and
  join), in the lanes and blocks of a sum. They run on the compiled loops, `shared`, the C++
  back end and the GPU simulated on the CPU, with the same digits; the Vulkan GPU and the
  QPU's circuit hand them back. `dot_accurate(x, y)` and `norm_accurate(x)` are the built-ins.
- Products of multivectors are sparse kernels: only the coordinates of `a` that are not 0
  (the items) and the result blades that can be other than 0 (the rows), the signs computed
  as the kernel's tables are filled, in runs of rows of at most 32,768 items, so nothing is
  kept in proportion to 2^(n+2) squared. Each coordinate is an accurate sum. Measured (median
  of 7, one core): a point by a point 6.10 -> 0.59 us at n = 3 and 2372 -> 2.13 us at n = 6; a
  rotor applied to a point 12.04 -> 0.95 and 4446 -> 2.86 us; the meet of two spheres
  21.65 -> 0.80 and 7090 -> 2.42 us.
- Bases go up to n = 10 (4096 coordinates), up from 6.
- `ga_apply_all(V, xs)` and `ga_gp_all(a, xs)` apply one versor, or multiply by one
  multivector, a whole `List<Vec>` in one kernel: a rotor applied to 100,000 points of a base
  of 3 took 41.6 ms against 101.3 ms one by one (measured; 208.5 against 432.6 ms at n = 6).
- The norm of a multivector and `|x|^2` of a point are accurate sums. For points 1e-8 apart
  (n = 3, |x| about 1, 1000 pairs), the error of `X . Y` against the exact inner product of
  the coordinates as stored went from 1.01 times `|x - y|^2 / 2` on average (9.13 at most) to
  8.9e-17 times it (1.2e-15 at most), and the error of the norm of a point from 1.7e-8 to
  3.3e-24 (measured against sums in 113 bits). Against the true `-|x - y|^2 / 2` the error
  stays about 1.4 times it: the coordinates as stored carry the rounding of `|x|^2 / 2`.
- A matrix kernel of one column (the index's distance batches, a product's rows) is tiled
  four rows at a time: a batch of 32 distances in 32 dimensions took 380 ns against 1209 ns
  (measured), with the same digits.
- The digits of the `ga_` products changed: each coordinate is now an accurate sum of the
  pairs whose coordinates are not 0, where it was a plain sum over every pair.

### The rest of elliptic conformal geometric algebra

- The objects and relations a meaning engine reads, in every dimension n: spheres, planes,
  caps of the unit sphere (`ga_cap`) and points as regions (`P . X >= 0`), and
  `ga_relation` of two of them: `equal`, `inside` (is-a), `contains`, `overlap` (some A are
  B), `cover`, `disjoint`, each with ` touching` when the boundaries touch. `ga_lens` (where
  two boundaries meet), `ga_radical`, `ga_signed_distance`, `ga_gap`, `ga_inversive` and
  `ga_angle` (kept by every conformal map), `ga_cap_center`, `ga_cap_radius`,
  `ga_cap_distance`.
- Rounds and flats through points (`ga_round`, `ga_flat`) and their readouts: `ga_center`,
  `ga_radius2` (signed, so imaginary rounds show), `ga_direction`, `ga_location`,
  `ga_euclid`, the two ends of a point pair (`ga_ends`, `ga_other_end`) and `ga_kind`.
- Conformal maps: `ga_sandwich` (`V^ X V^-1`, right for odd versors and versors of any
  norm), `ga_dilator_at`, `ga_inversion`, `ga_reflection`, `ga_transversor`, `ga_motor`, and
  the maps of the unit sphere `ga_sphere_rotor` and `ga_boost`. `ga_apply` is unchanged.
- Every grade and involution: `ga_involute`, `ga_conjugate`, `ga_scalar`, `ga_grades`,
  `ga_even`, `ga_odd`; the products `ga_rcontract`, `ga_scalar_product`, `ga_commutator`,
  `ga_vee`; `ga_versor_inverse`, `ga_inverse` (any invertible multivector: LU with partial
  pivoting on kernels and one step of refinement), `ga_normalize`, `ga_project`,
  `ga_reject`.
- `ga_exp` of a bivector (closed forms for one plane, a plane with a commuting null plane,
  and two commuting planes; otherwise the series scaled and squared), `ga_log` of rotors,
  translators, dilators, boosts, motors and two commuting planes (taken in the numbers that
  1 and the grade-4 part span, never split into planes, so two planes of close or equal
  angles keep every digit), `ga_sqrt` and `ga_interp`.
- All of them are built of the products' fused kernels and of map and sum kernels offered to
  the program's backend (`include/conforma/ecga_ops.hpp`, `src/ecga_ops.cpp`), the same in
  the interpreter and in compiled programs. The language reference lists every `ga_`
  built-in with its signature.

### Spaces as the basis of a meaning engine

- Tags and filtered search: `insert(S, name, position, tags)`, `tag`, `untag`, `tags`, and
  `nearest_where(S, q, k, tag)`, which keeps to the tag inside the search and so gives `k`
  matches where a filter on the hits afterwards gives few. It scans the entries with the
  tag (exact) when that costs fewer distances than the beam, otherwise filters inside the
  beam on layer 0, where every entry still routes; `exact_where` is the full scan.
- Concepts as caps: `insert_cap(S, name, centre, radius[, tags])` inserts a ball of the
  space whose radius is the concept's scope; `cap_relation` (equal, contains, inside,
  overlaps, touches, disjoint), `cap_gap`, `cap_depth`, `cap_lens`, `cap_radius`,
  `set_radius`, and the queries `caps_containing`, `caps_over` (an entry's kinds, the most
  specific first), `caps_under`, `caps_overlapping` and `caps_disjoint`. Exact: one pass
  over the caps, the distances in batches of kernels.
- The graph for reasoning: `neighbors(S, name, layer)`, `expand(S, name, hops, limit)` (a
  breadth-first walk of layer 0 in one call) and `graph_path(S, from, to, max_hops)`.
  `neighbors` of the index no longer lists removed entries.
- Batches: `insert_all(S, names, positions)` and `nearest_all(S, queries, k)` share their
  work out among the program's threads (`system { threads: N }`), with search state per
  thread (thread-local visit marks; the index's members for them are gone), helper threads
  that claim work with a fetch-add, and a spin until they are done: no lock, no join. The
  results do not depend on the number of threads. `insert_all` searches each part of 256
  entries in the graph as it was, on the threads, then links in order on one thread.
- Saving and loading: `save(S, path)` and `load(S, path)` (`io`, `Result`) write and read a
  binary file (`include/conforma/space_file.hpp`): records with a CRC-32 each and a commit
  record at the end of each save. A save to the file the last save or load left appends
  only what changed; a load reads it a record at a time and applies it up to the last
  commit, so a file cut short loads to the save before; index and names load together or
  not at all. `space_bytes(S)` is what the space holds in memory.
- Measured (`test_conforma --bench --filter=space_basis`, 100000 entries of 32 coordinates,
  M 16, ef_construction 200, ef_search 64, 1000 queries, on 4 cores that two other builds
  shared, load average 3.5 to 6.5, so the times are rough): one insert after another
  273 s, recall@10 0.8510, 519 us a query; 616 bytes an entry resident (588 counted by
  `space_bytes`); `insert_all` 288 s on one thread and 177 s on four, recall@10 0.8519;
  `nearest_all` of 1000 queries 0.637 s on one thread and 0.315 s on four. The filter in
  the beam: recall@10 0.9948 at 5264 us a query for a tag on every 10th entry, 1.0000 at
  102918 us for every 1000th, which is why `nearest_where` now scans such tags (the scan's
  times were not measured at this size). A whole save 41.9 MB in 0.32 s, a load in 0.50 s
  (9.9 MB resident more than the index it builds), 1000 more entries appended as 4.50 MB
  in 0.044 s. Against the tree before (the same program, one insert after another): build
  246 s before and 254 s after, recall@10 0.8510 in both, 584 and 616 bytes an entry (each
  entry now holds a radius and a list of tags), 769 and 932 us a query, measured one after
  the other at load averages 6.3 and 1.5.
- Tests: `tests/test_space.cpp` (17 tests and the benchmark `space_basis_at_1e5_entries`),
  `tests/native/space_basis.conforma` and `tests/native/space_threads.conforma` (the
  interpreter and the compiled program print the same), and six programs in the language
  reference.

## 0.5.0

Elliptic conformal geometry on the fused kernels: the operations on one value in `math.h`
on every level, the geometry of the spaces and the index in batches of kernels, and the
`ga_` built-ins of elliptic conformal geometric algebra.

### Elliptic conformal geometry on the fused kernels

- `math.h` has the operations on one value `ABS`, `SQRT`, `EXP`, `ACOS` and `ASIN` (the last
  two clip to `[-1, 1]`), on every level: the compiled loops, the description run by
  `shared`, the C++ back end, and the chains `gpu` and `qpu`. The GPU simulated on the CPU
  runs them with the CPU's digits; the Vulkan GPU runs `ABS` and hands back a kernel with
  `SQRT`, `EXP`, `ACOS` or `ASIN` (Vulkan's doubles do not promise the CPU's digits for
  them); the QPU's circuit takes them inside the `X` and `Y` of a sum of `X * Y`. `abs`,
  `sqrt`, `exp`, `acos` and `asin` of a `Vec` are kernels.
- The geometry of the spaces runs as batches of kernels offered to the program's backend:
  distances (`d_E`, `d_EC`) of many points in one batch, the field `omega` as one sum kernel
  over its anchors, and the index's searches, candidate lists and pruning in batches.
  `omega` with two anchors or more now adds the anchors' terms in the order of a kernel's
  sum, then `omega0`; the chord of two close points is summed in that order too.
- Elliptic conformal geometric algebra (`ga_` built-ins, `include/conforma/ecga.hpp`):
  points as null vectors, geometric, outer and inner products, reversion, grades, duals,
  norms, spheres and planes as vectors, meet and join, rotors, translators and dilators,
  and the elliptic distance, each a kernel.

## 0.4.0

The math backends `gpu` and `qpu`, with their fallback levels: a program asks for a GPU or
a QPU and runs on the first level that is there, down to the CPU.

### Math backends `gpu` and `qpu`

- `math { backend: gpu }` and `math { backend: qpu }` are the engine's own, as chains of
  levels resolved when the program starts: `gpu` runs on the host's GPU device, else the
  engine's Vulkan GPU, else the GPU's shader work simulated on the CPU; `qpu` runs on the
  host's QPU device, else the QPU's circuit (amplitude encoding and a Hadamard test, as a
  state vector) simulated on the level `gpu` takes. Every level of `gpu` gives the digits
  of `cpu`; every simulated level of `qpu` gives the same digits as the others (those of
  `cpu` for `norm` and `distances`, the circuit's, a few units of 2^-52 of |x| |y| away,
  for `dot`, `matvec` and `dots`). See "The chains `gpu` and `qpu`" in docs/language.md.
- `math_backend()` gives the level a program runs on; `conforma run --verbose` prints it
  on stderr with how many kernels it ran and handed back.
- C ABI (`include/conforma/math.h`): `conforma_register_math_device("gpu" | "qpu", ...)`
  puts a device of the host at the head of a chain; `conforma_math_use_vulkan(0 | 1)`.
  `gpu` and `qpu` can no longer be registered with `conforma_register_math`.
- The Vulkan level is built with `-DCONFORMA_GPU=ON` (Vulkan headers, `glslangValidator`;
  Vulkan is opened at run time). The docker target `gpu` builds it and runs it on Mesa's
  lavapipe, a Vulkan device in software.
- `QuantumMachine::hadamard_kernel(u, v)`: the signed overlap of two amplitude-encoded
  vectors, from a Hadamard test.
- CI runs the docker target `gpu` (Vulkan on Mesa's lavapipe, no GPU needed) as a job of
  its own.

## 0.3.1

Faster checks; no change to the language, the library or the runtime.

### Build and CI

- The unit tests run as one process for each processor (`tests/run_tests.sh`,
  `test_conforma --shard=i/n`). `tests/native.sh` takes `CONFORMA_SHARD=i/n`, and CI runs
  `native` and `wasm` in two parts each. The targets `native`, `wasm` and `browser`
  compile the command and the library without the unit tests (CMake option
  `CONFORMA_TESTS`). Each stage copies only the files it reads, and CI keeps every job's
  layers in a registry cache.

## 0.3.0

The changes of pull requests 13 to 38. In the language: traits checked where a generic
body is written; conditions, nested patterns and `|` in `match` cases; private fields;
packages; the types `F32`, `I128` and `U128`; constant lists, map literals and constant
maps; arrays of a fixed length; calling C++ (`extern`); and functions that C and
JavaScript call (`export def`, `conforma build --lib`). For actors: state kept in a store
between runs. In the library: `par_collect` on a pool of threads without locks; maps and
sets keyed by structs; number functions; `std:hash`, `std:sign` (Ed25519),
`std:deflate` and `std:json`, written in Conforma; directories and environment variables.
Compiled programs now move values at their last use. Arithmetic on vectors and matrices
is done by fused kernels, which a backend registered by name may run (a GPU, a QPU or
another CPU), in a summing order the language defines. Nothing in the runtime blocks any
more: its threads spin and compare-exchange. The checks now include a WebAssembly library
called from a page in Chromium.

**Language**

- The body of a function with type parameters is checked once, where it is written,
  against what its type parameters ask for, also when nothing calls it. A `T` that asks
  for nothing can be copied, compared with `==`, printed, put in a collection and used as
  a map key. Anything more needs a trait: `<`, `<=`, `>`, `>=` need `Ordered`; `+ - * /`
  and unary `-` need `Number`; `% & | ^ << >>` and `~` need `Integer`; `x.area()` and
  `T.fresh()` need a trait that has the function. A mistake in the body is reported once,
  at the body. Before, it was reported for each type the function was used with, inside
  the copy made for it, and a function nothing called was not checked. The copies made
  for real types still find `==` on a type that holds a function, and a map key of a type
  that cannot be one. **A program whose generic function uses an operator on a `T`
  without a bound is now refused** (E0302 at the operator; the hint names the bound to
  add).
- `Integer`, a third trait of the language: `Int` and the fixed-width whole numbers. For
  what a bound allows, `Integer` gives what `Number` gives, and `Number` what `Ordered`
  gives.
- A whole number from 0 to 127 is a value of a `T: Number`, so `var all: T = 0;` works.
- A field of a struct may be `private`: it is read, changed and built only in the file
  that declares the struct (E0326 elsewhere), so a module keeps what holds its values
  together and offers functions that keep it so.
- A case of a `match` may look inside the values a variant holds, at any depth:
  `Some(Circle(r))`, `Add(Num(0), x)`, `Ok(1 .. 10)`, `Err("")`, `Some(Some(true))`. A
  name inside the parentheses is the variant of that name where the value there has one
  (`Some(Dot)`), and names the value otherwise. The checker reads the cases of a variant
  together: it names a value no case takes (`no case for: Some(Dot)`), and refuses a case
  that the cases before it take entirely (E0311).
- A case of a `match` may have a condition after its names: `Circle(r) if r > 2.0 => ...`
  takes a circle only when its radius is over 2; otherwise the next case is tried. A
  case with a condition does not count as covering its variant or value, so the case
  without one follows it (E0311 when it comes first, or when there is none and no `_`).
- Fixed: a `fn` that calls a function held in a variable around it (`fn(x) => f(f(x))`,
  with `f` a parameter or a variable of a function type) takes a copy of it. Before, the
  checker said "there is no function named `f`" (since 0.2.0).

- A package is a directory with a file `conforma.package`: lines `name`, `version` and
  `needs NAME VERSIONS` (`needs geometry 1.2` takes 1.2.0 up to before 2.0.0, `0.3`
  takes 0.3.x, `=1.2.3` that version only). `import "geometry:shapes" as shapes;`
  imports the file `shapes.conforma` of the package `geometry`. The program's package is
  the nearest directory with a manifest from its first file upwards, and the packages it
  needs are in `packages/NAME` beside it. Every `needs` line of every package is checked
  against the version found, and an import of a package that the file's own package does
  not need is refused (E0215). Compiled programs keep the files they were built from,
  and read no manifest when they run.
- A file offers the files it imports by name: `geo.shapes.area(c)`, `geo.shapes.SIDES`,
  the type `geo.shapes.Circle`. `private import "x.conforma" as x;` keeps the name to its
  file.
- A place inside the parentheses of a case may take one of several patterns:
  `Some(1 | 2)`, `Some(Circle(_) | Dot)`, `Ok(0 .. 10 | 100)`, at any depth. A case
  takes a value in at most 256 ways (E0311 past that).
- A case with `|` may name values when each of its ways names the same ones, each of one
  type: `Circle(r) | Ring(_, r) => r`. Before, such a case was refused (E0311).

- A map's key may be a struct, an enum, an `Option`, a `Result` or a `List`, when it is made
  of integers, Strings and Bools all the way down: `Map<Cell, Int>`, `Map<Shape, String>`,
  `Map<List<String>, Int>`. It is hashed and compared part by part, the same in the
  interpreter, in compiled programs and in WebAssembly, and it is packed, sent and kept
  in an actor's state like any other key. A key that holds a `Float`, a function or a map
  is refused (E0302), and the error names the part: "`Event` holds a Float: the field
  `level` of `Reading`". Before, a key was an integer, a String or a Bool.
- `Key`, a trait of the language: a type that can be a map's key. Every `Integer` is one.
- Fixed: in `x.name()`, when `x` itself has an error, that error is reported. Before, the
  call fell back to the language's own function of that name (`size` of a space) and
  reported its errors instead.
- Numbers, built into the language: `atan2`, `hypot`, `fmod`, `log2`, `log10`,
  `is_finite`, `is_nan`; `mantissa(x)` and `exponent(x)` (C's `frexp`) and `ldexp(x, e)`;
  the bits of a Float, `float_bits(x)` (a `U64`) and `float_from_bits(b)`; the bits of an
  integer in its own width, `count_ones`, `leading_zeros`, `trailing_zeros`,
  `rotate_left`, `rotate_right`; a number as text, `str(x, digits)` (`%g` with 1 .. 17
  significant digits) and `fixed(x, decimals)` (`%f`); and back, `parse_float(s)`, an
  `Option<Float>` that takes only a whole decimal number, `inf` or `nan`. A compiled
  program calls the C library and `<bit>` directly; the interpreter and WebAssembly give
  the same.
- `F32`, the 32-bit float, C++'s `float` in a compiled program (`F64` is another name of
  `Float`). Its arithmetic rounds to 32 bits after each step, it does not mix with
  another number without `f32(x)`, `float(x)` or `int(x)`, a literal beside it is one
  (each literal the nearest F32, a too large one refused with E0102), and the math
  functions give an F32 for an F32, worked out as a Float and rounded. `f32_bits(x)` and
  `f32_from_bits(b)` give and take its 32 bits as a `U32`; packed, it is four bytes. It
  has `Number` and `Ordered`, so `std:num` and functions with a `T: Number` take it.
- `I128` and `U128`, integers of 128 bits (the compiler's `__int128` and
  `unsigned __int128` in a compiled program). They wrap around in 128 bits as the other
  widths do in theirs; the operators, `min`, `max`, the bit functions and `match` take
  them; a literal beside one is one, up to 39 digits or 32 hexadecimal ones; `i128(x)`
  and `u128(x)` convert an integer or a `Bool` (an `Int` carries its sign up), `int(x)`
  and `u64(x)` keep the low 64 bits. They have `Number`, `Ordered`, `Integer` and `Key`;
  packed, each is a varint of up to 19 bytes. A literal of more than 64 bits written
  where no 128-bit type takes it is refused (E0102), as before.
- A variant named as a type (`Int(Int)` of an enum) left the type unusable in a file whose
  names are its own (one imported by a name, or a `private enum`): `Int` was read as the
  variant everywhere in that file. A variant is no type now.
- `conforma fmt` wrote bytes that only look like UTF-8 - a surrogate, a longer form than
  the character needs, a value past U+10FFFF - into a string as they are, so the file was
  no longer UTF-8. Such a string is written with `\xHH` now, as any string that is not
  UTF-8.
- `shortest(x)`: a number as text with the fewest significant digits that give the same
  Float back through `parse_float`, as `str(x, digits)` writes them. It starts from the
  shortest digits C++'s `to_chars` finds, where the C++ library has it, and otherwise
  tries one count of digits after another. `std:json` writes its numbers with it:
  writing a 6.4 MB document went from 154-172 ms to 66-75 ms.
- A constant may be a list - of numbers, Bools, Strings, angles, durations or lists of
  them - built from literals, lists, other constants, operators and number conversions:
  `const ROWS: List<List<Int>> = [[1, 2], [3]];`. It is built once, when the program
  starts, before its first statement, and read where it is: `K[i]` and `f(K)` copy
  nothing. Nothing changes it (E0307 for `=`, `append`, an index and `inout`); `var xs =
  K;` is a copy that can change. An item that cannot be worked out, such as a division by
  zero, stops the program before its first statement, in the interpreter and compiled.
  `conforma fmt` writes a list too long for one line with as many items to a line as fit.
  Before, a list was refused as a constant (E0318).
- A map is written with its entries: `["http": 80, "https": 443]`, and an empty one as
  `[:]` (`map()` still works). The keys have one type and the values one; an `Int` among
  `Float`s becomes a `Float`, and the place a map goes to (`let e: Map<Int, String> =
  [:];`, a parameter, a result) types its entries. Keys and values are worked out in the
  order they are written, each key before its value; a key written twice keeps its first
  place and its last value. `[:]` with nothing to say what it holds is E0312.
- A constant may be a map, as it may be a list: `const PORTS: Map<String, Int> =
  ["http": 80, "https": 443];`, built once when the program starts and never changed.
- In a list or a map, an item that only its place can type - `None`, `[:]` - takes the
  type of the other items: `[Some(1), None]`, `["a": ["x": 1], "b": [:]]`. Before, it was
  E0312.
- Arrays of a fixed length: `Array<T, N>` holds exactly `N` items, `N` a whole number or a
  constant known before the program runs (0 to 65536), and `[x; N]` is `N` copies of `x`,
  worked out once. An array is read and changed item by item as a list is (`a[i]`, `len`,
  `for`, `slice`, `inout a[i]`), but `append`, `pop` and `clear` refuse it (E0302). It goes
  where a list is wanted, as a copy; a list, or an array of another length, is never an
  array. An index known before the run that is outside the array is E0328. A struct or an
  enum may name a constant declared after it as the length (`Array<Float, DIM>`); a
  constant may be an array.

**Math**

- Arithmetic on vectors is done by fused kernels: an expression of `+ - * /` and unary `-`
  whose value is a `Vec` is one pass over the items that makes no list in between, in the
  interpreter, in native programs and in WebAssembly. So are `dot`, `norm`, `v += w`,
  `v -= w`, `v *= s` and `v /= s`.
- Three built-ins on matrices (a `List<Vec>` of rows): `matvec(m, x)`, `dots(a, b)` (a
  `List<Vec>`) and `distances(m, q)`.
- The order of a sum is part of the language: blocks of 4096 items in order, eight lanes
  in a block (item `i` to lane `i mod 8`), the lanes added in pairs, no fused
  multiply-add. **`dot` and `norm` of 4 items or more may print other last digits than
  before**, which added the items one after the other; so may a space's distances, which
  use the same `dot`. The interpreter, native programs, WebAssembly and a program with a
  pool of threads print the same digits.
- **`v / s` divides each item by `s`.** Before, it multiplied by `1 / s`, which can differ
  in the last digit.
- On the CPU: the eight lanes of a sum unrolled, a map four items a step, a matrix kernel
  tiled 4 by 4 by 256 items, and a kernel of 65,536 items or more shared out among the
  program's threads.
- Backends: every kernel has one description (`include/conforma/math.h`: its inputs,
  scalars and the operations on one item in postfix order) that every backend reads. A
  backend is registered by name through C (`conforma_register_math`) and picked with
  `math { backend: name }`; each kernel is offered to it, and one it hands back runs on
  the CPU (`conforma_math_cpu`). Built in: `cpu` and `shared` (the CPU running the
  description). An unknown name is an error when the program starts (E0900); a `math`
  setting other than `backend`, or one that is not a name, is refused (E0306). No GPU or
  QPU backend is in this release.
- Size errors are reported at the operation that joins two vectors of different sizes
  (E0900 "the two vectors have different sizes"), and at a row of a matrix that is not
  the size of the vector.
- `-DCONFORMA_SIMD=ON` now only adds `-mavx2`; the hand-written AVX2 `dot` with fused
  multiply-add is gone, as it summed in another order.

**Actors**

- Nothing in the runtime blocks: a thread that waits spins (64 pauses, then gives up its
  turn and looks again) and the words it waits on change by compare-exchange; no futex,
  no timed sleep, no `join`. A signal is a counter that only grows. The pools count their
  running threads down when they stop. An idle thread of a pool spins and gives up its
  turn, so it keeps asking for a core while it waits.
- The state of the actors outlasts the program: with `system { store: "state" }`, or
  `conforma run --store DIR` and `--store DIR` on a compiled program, each actor's
  fields are kept in a file of the directory (`Ledger@main.snap`), written when the
  actor is passivated and when the program ends, and read back when the actor is next
  activated, in this run or a later one. A field the program no longer declares is
  dropped; a field it adds starts from its initializer; a field whose type changed is
  refused with an error that names it. When the last write fails, the program says
  which actor's state was not saved (E0900) and exits with status 1. The same in the
  interpreter, in compiled programs and in WebAssembly.

**Library**

- `std:hash`, `std:sign` and `std:deflate` keep their tables as constant lists: the round
  constants of SHA-256 and SHA-512, the order of Ed25519's base point, and the order in
  which a DEFLATE block gives its code lengths.
- The functions that compare or compute say so: `sort`, `sorted`, `is_sorted`,
  `lower_bound`, `binary_search`, `largest`, `smallest` and `clamp` take a `T: Ordered`;
  `sign`, `ipow`, `sum` and `product` a `T: Number`; `gcd` and `lcm` a `T: Integer`. A
  call with another type is E0324 at the call, no longer an error inside the library's
  text.
- `std:set`: `Set<T: Key>`, each value once, in the order first added, held in a map:
  `empty_set()`, `set_of(xs)`, `add`, `add_all`, `remove`, `clear`, `has`, `size`,
  `is_empty`, `values`, `union`, `intersection`, `difference`, `is_subset`, `is_disjoint`.
  Two sets are `==` when they hold the same values. Written in Conforma.
- `par_collect(xs, f)` (`std:list`) gives what `collect` gives, in the order of the
  items. A compiled program with `threads` above 1 shares the calls of `f` out among a
  pool of its threads: each thread takes the next part of the list with an atomic
  counter, with no lock; an error stops the parts that start after it, and the error
  told is that of the lowest item, as in a run in order. The interpreter, a WebAssembly
  program and a program with one thread run the loop in order. The function handed to
  it gives a value and does nothing else: a function with an effect, one that prints or
  uses qubits (also through a function it calls), one that changes a `var` around it,
  and a function kept as a value are refused (E0327), with the reason.
- Directories, the environment and random bytes, built in and with the `io` effect:
  `list_dir(path)` (the names, in the order of their bytes), `make_dir(path)` (each
  directory of the path that is not there yet), `remove_dir(path)` (an empty one),
  `is_dir(path)`, `modified_ms(path)`, `env(name)` (an `Option<String>`) and
  `random_bytes(n)` (from `/dev/urandom`). A WebAssembly program now has the environment
  the process was started with, no longer Emscripten's made-up one.
- `std:hash`: `sha256` and `sha512`, with `Sha256` and `Sha512` that take their data a
  piece at a time as `Sha1` does; `hmac_sha256(key, data)` and `hmac_sha512(key, data)`
  (RFC 2104); `crc32(data)` and `crc32_more(crc, data)`, the CRC-32 of zip, gzip and PNG.
  Written in Conforma, and tested against the published vectors of FIPS 180-4, RFC 4231
  and the CRC-32 check value, in one piece and a piece at a time.
- `std:sign`, a new module: Ed25519 signatures (RFC 8032). `ed25519_public_key(seed)`,
  `ed25519_sign(seed, message)` and `ed25519_verify(public_key, message, signature)`.
  Written in Conforma on `sha512`, which it imports with `private import "std:hash" as
  hash;`. Tested against tests 1 to 3 of RFC 8032; `ed25519_verify` gives `false` for a
  changed message, signature or key, for a second half of the signature that is not below
  the order of the base point, and for wrong lengths.
- `std:deflate`, a new module: DEFLATE (RFC 1951) and the zlib (RFC 1950) and gzip
  (RFC 1952) formats. `deflate(data)`, `inflate(data, limit)`; `deflate_piece(window, data,
  last)`, whose pieces joined are one stream, so they are compressed one after another or
  by `par_collect`; `inflate_after(window, data, limit)`; `Inflate`, which reads a stream
  in pieces; `adler32`, `adler32_more`, `zlib_compress`, `zlib_decompress`, `gzip`,
  `gunzip`. Written in Conforma. Tested against streams written by zlib, and its own
  output was read back by Python's zlib when this was written.
- `std:json`, a new module: JSON (RFC 8259). `parse_json(text)` gives a `Json` (`Null`,
  `Boolean`, `Integer`, `Number`, `Text`, `Array`, `Object`) or an error with its line
  and column; it is strict (UTF-8 checked, `\u` pairs joined, nesting at most 128 deep).
  `json_text(v)` and `json_pretty(v, indent)` write a value as Python's `json.dumps` does,
  a Float with the fewest digits that give it back; `json_quote(s)`; `v.field(name)` and
  `v.item(i)`, which give `Null` when there is none, and `as_text`, `as_int`, `as_float`,
  `as_bool`. Written in Conforma. 414 texts, written by Python's json with random values,
  are read and written back as Python writes them.

**Compiling and installing**

- `docker build --target browser`: the WebAssembly libraries of `tests/native/exported/`
  are called from a page in Chromium's headless shell, which must show what the C and
  Node.js callers print. Pull requests run it as a ninth target.
- The docker stages install only what they use: the stages of g++ no longer install clang
  (326 MB of packages instead of 558 MB on the base image), which only the `clang` target
  installs, below the sources so that a change to them does not install it again.
- A compiled program moves a value where a variable is read for the last time, instead
  of copying it: into a `let`, an assignment, a `return`, `append`, a list or a
  constructor, when no path reads the variable again; and out of the result a `try`
  takes apart. A variable read again in a loop, one a case of `match` still looks into
  through a name it gives, one read twice in a statement, and a parameter are copied as
  before. Reading a 6.4 MB JSON document with `std:json` went from 436-459 ms to
  162-175 ms. The program does the same: the native suite compares every program with
  the interpreter, and `tests/native/moves.conforma` reads values after each place where
  a move would be wrong.
- A compiled loop over `bytes(s)`, `keys(m)` or `values(m)` makes no list: it walks the
  string or the map where it is, and `m[k]` with `k` the loop's key is the entry the loop
  is at, found without a lookup. A body that changes `s` or `m` walks a copy made before
  the loop, as before. Writing a 6.4 MB JSON document went from 177-199 ms to 154-172 ms.
- A compiled program holds each list constant in one vector, built when it starts, that
  every function reads where it is; a map constant likewise, in one map. A map literal
  sets its entries in place, one after another, in the map it gives.
- A compiled program holds an `Array<T, N>` as a `std::array`: in a variable, a field or
  another array, with nothing allocated; `[x; N]` builds its copies in place. `pack`
  writes an array's items with no count before them, in both back ends.
- A program calls functions written in C++: an `extern "header.hpp", "file.cpp" { def
  name(params) -> T = "ns::name"; }` block declares them, and `conforma build` compiles
  the C++ files with the program and links them in (native and WebAssembly); `--link ARG`
  hands the linker a library or an object file. Numbers, Bool, String, Bytes, Vec, and
  lists and arrays of them cross as the C++ types the program already has for them, with
  no conversion; `inout` hands C++ the caller's variable. Other types are E0329. An
  exception thrown in C++ is an error of the program at the declaration. The interpreter
  has no C++ to call (E0802), so `conforma run` builds such a program in a directory of its
  own and runs it compiled. `tests/native/compiled/extern.conforma` calls `std::sqrt`,
  `std::hypot` and a C++ file beside it with every type that crosses.
- C and JavaScript call a program's functions: `export def name(...)` exports one, and
  `conforma build --lib` builds the program as a library, natively `name.a` and `name.h`
  (each function a C function of its name), with `--target wasm` `name.wasm` and
  `name.js`, whose `conformaLoad()` gives a promise of an object with a JavaScript
  function for each (Int as a BigInt, String as a string, Bytes and lists of numbers as
  typed arrays). The first call starts the program; it stays, with its actors, until
  `conforma_close()`. Calls run one at a time, waiting on an atomic flag. An error makes
  the function give 0 and `conforma_error()` the message, with the line (JavaScript: an
  `Error`). Types that do not cross, `inout`, `main`, functions of a type, generic
  functions and names C cannot have are E0330. `tests/native/exported/` calls a library
  from C natively and from JavaScript in Node.js.

## 0.2.1

The language and the library of 0.2.0, released again to carry the build for Linux
x86_64: release 0.2.0 was published without it. This repository's releases are immutable
once published, and the release script sent the files after publishing, which GitHub
refused ("Cannot upload assets to an immutable release").

**Compiling and installing**

- `.github/release.sh` makes a new release as a draft, attaches the tarball and its
  checksum to the draft, and then publishes it; the tag is made when it is published. A
  draft left by a run that stopped is found on the next run, gets what it lacks and is
  published; a draft made from another commit stops the script. A published release that
  is immutable and lacks a file is said and left as it is, and the release job ends
  without an error.
- Fixed: a compiled program could fuse a multiplication with the addition or subtraction
  after it into one multiply-add, which rounds once, and so give another number than the
  interpreter: compiled to WebAssembly, `big * 10.0 - big * 10.0` with `big = 1e308` was
  -inf, not "not a number". Programs, the runtime library and the interpreter are now
  compiled with `-ffp-contract=off`, so each step rounds on its own.

## 0.2.0

Functions kept as values, traits, generic structs and enums, `match` on values, private
declarations and imports by name; four library modules and two clocks; programs
compiled to WebAssembly; and a build for Linux x86_64 attached to the release.

**Language**

- A function is a value: `Fn(A, B) -> R` is the type of a variable, a field, an item of
  a list or a map, a variant's value and a function's result. The value is made from the
  name of a function (`double`, `Tally.size`, a function with type parameters where the
  place says the type), from a `fn`, which takes a copy of each variable it reads, or from
  a function handed in; it is called as `f(x)`, `b.on_click(x)`, `steps[i](x)`,
  `adder(1)(2)`. Effects are part of the type, `Fn(String) with io`; a pure function fits
  where one with effects is taken. A function that cannot be kept is E0325, a new code:
  a `fn` that changes a `var` around it, a function with `inout` parameters or one that
  takes a qubit. A value that holds a function does not travel in a message, is not
  actor state, is not packed and is not compared (two functions are never equal). Before,
  a function type stood only as the type of a `def` parameter (E0323).
- A `fn` handed to a function now has the effects its body has, not every effect of the
  function around it.
- Calling a variable that holds no function says so (E0302), instead of "there is no
  function named".
- A `fn` changes the `var`s of the function around it: `each(xs, fn(x) { total += x; });`.
  The variable is lent to the `fn` for the length of the call, as an `inout` argument is:
  the call stands on its own and uses the variable nowhere else. Before, a `fn` took a
  copy and could not change it (E0307).
- The names a block inside a `fn` declares end with that block: a variable of the
  function around it with the same name is seen again after it.
- Structs and enums take type parameters: `struct Pair<A, B>`, `enum Tree<T>`, written as
  types with the types they hold (`Pair<Int, String>`, `List<Tree<String>>`). A value is
  built without them - `Pair(1, "one")`, `Node(Leaf, 3, Leaf)` - and which one it is, the
  place it goes to says, or else its values. The checker makes one ordinary struct or enum
  for each set of types, so a compiled program holds typed fields, not boxed values.
- A type parameter of a function that no argument names is told by the place the result
  goes to: `let xs: List<Int> = empty();` for a `def empty<T>() -> List<T>`. Before, such
  a call was an error (E0322); it still is where no place says the type.
- `private` in front of a `def`, a `const`, a `struct` or an `enum` makes it known in its
  own file only: two files may each have a `helper` of their own.
- `import "shapes.conforma" as shapes;` reaches a file's declarations by name -
  `shapes.area(c)`, `shapes.Circle(r: 1.5)`, the type `shapes.Circle` - without joining
  them to the names every file knows. The library too: with `import "std:list" as list;`
  a program has a `sort` of its own and calls `list.sort(inout xs)`.
- `match` takes whole numbers, strings and Bools by the value written out: `0 => { ... }`,
  `"red" => { ... }`, `true => { ... }`. A case takes several values or variants with `|`
  between them (`9 | 10 | 32`, `Space | Newline`) and ranges of whole numbers
  (`48 .. 58`, the end not part of it). A `match` on a number or a string ends with `_`.
  Before, `match` took enums, `Option` and `Result` only.
- `match` gives a value where one is used: `let kind = match (b) { 48 .. 58 => "digit",
  _ => "other", };`. Each case is an expression, and all cases give one type.
- Traits: `trait Shape { def area(s: Self) -> Float; }` lists the functions a type has
  to have, and a name that stands for a type asks for it - `def total<T: Shape>(...)`,
  `struct Sorted<T: Ordered>`, several with `+`. A type has a trait when it has those
  functions as functions of its own; nothing else is declared. `Ordered` and `Number`
  are the traits of the operators. A use with a type that lacks the trait is an error at
  the call or at the written type, naming the function that is missing or differs
  (E0324). The body of such a function is still checked for each set of types.

**Library**

- `import "std:map";`: a module for maps, written in Conforma. A value or a default
  (`get_or`), the entries a `fn` holds for (`keep_entries`), every value changed
  (`collect_values`), `each_entry`, `fold_entries`, `any_entry`, `all_entries`,
  `count_entries`, `find_key`, `key_of`, two maps in one (`merge`, `merge_with`), `invert`,
  and maps made from lists: `from_lists`, `group_by`, `count_by`, `index_by`.
- `import "std:num";`: a module for numbers, written in Conforma. `clamp`, `sign`, `gcd`,
  `lcm`, `ipow` (a whole power), `sum` and `product` of a list, for `Int`, `Float` and the
  integers of a fixed width; `div_floor` and `mod_floor`, which round down where `/` and
  `%` round towards zero; and what says `None` where an `Int` would wrap or lose bits:
  `checked_add`, `checked_sub`, `checked_mul`, the conversions `to_u8` ... `to_i32`,
  `to_int` (of a `U64`) and `truncated` (of a `Float`).
- Two clocks are built in, in the interpreter and in a compiled program: `clock_ns()`,
  nanoseconds on a clock that never goes back, and `unix_ms()`, the time of day in
  milliseconds since 1970-01-01T00:00:00Z. Both give an `Int` and need the `io` effect.
- `import "std:time";`: a module for time, written in Conforma. `elapsed_ns` and `elapsed`
  since a reading of `clock_ns()`, and the calendar in UTC, which needs no clock: the
  struct `DateTime` with `DateTime.from_unix`, `unix`, `iso` (`2000-02-29T12:00:00Z`),
  `DateTime.parse_iso`, `is_valid`, `weekday` and `DateTime.now`; `iso_of_unix`,
  `is_leap_year`, `days_in_month`, `days_from_date`.
- `import "std:hash";`: a module for hashes of `Bytes`, written in Conforma. `fnv1a` (64
  bits, `fnv1a_more` continues it), `sha1` (20 bytes), and `Sha1.start()`, `add` and
  `finish`, which take the data a piece at a time, so a file is hashed without being
  held; `hex` writes bytes as text.

**Compiling and installing**

- `conforma build --target wasm program.conforma -o program` compiles a program to
  WebAssembly: `program.wasm` and `program.js`, run by `node program.js [arguments]`
  with the standard output, standard error and exit status of the native executable.
  It goes through Emscripten (`em++`) and the runtime compiled for WebAssembly
  (`lib/wasm/libconforma.a`). Files, standard input, arguments and the two clocks are the
  machine's; a run-time error and calls nested too deep are reported with their line. A
  WebAssembly program runs on one thread: `system { threads: N }` is refused when it is
  built (E0801), `--threads N` when it is started. `docker build --target wasm` compares
  every example, every program of the reference and of `tests/native/` with the
  interpreter.
- A release carries a build for Linux x86_64: `conforma-<version>-linux-x86_64.tar.gz` and
  its `.sha256`. Inside, `bin/conforma`, linked statically, and the headers and the
  library `conforma build` compiles against, found from wherever the tree is unpacked.
  `docker build --target dist` makes the tarball and uses it on another system before it
  is let out: on Debian 13 with no compiler, then with its g++ 14.2.0 for `conforma build`.
  The library in the tarball is built with g++ 13.3.0 and glibc 2.39: with the g++ 12.2.0
  of Debian 12, `conforma build` fails at the link. `README.md` says how to install.

## 0.1.0

The first release: the language, its checker, an interpreter, an ahead-of-time compiler,
the actor runtime, and a small library.

**Language**

- Static types, checked before a program starts: `Int`, `Float`, `Bool`, `String`,
  integers of a fixed width (`I8` ... `I64`, `U8` ... `U64`), `Bytes`, `List`, `Map`
  (insertion order kept), `Option`, `Result` with `try`, `struct`, and `enum` with a
  `match` that must cover every case. No null and no exceptions.
- Functions with effects in the signature (`approx_route`, `quantum_stochastic`,
  `actor_io`, `io`); `inout` parameters that change the caller's value where it is;
  functions of a type (`def Tally.note(...)`, `t.note("a")`); functions with type
  parameters (`def largest<T>(...)`); functions handed to functions (`Fn(T) -> Bool`
  parameters, `fn(x) => ...`). Type parameters and handed functions are settled by the
  checker: nothing is dispatched or boxed at run time.
- Programs of several files (`import`), constants, `main` with arguments and an exit
  status, files and standard streams read a piece at a time, `pack` and `unpack` of typed
  records as bytes.
- A library written in Conforma, held by the compiler: `import "std:list";` and
  `import "std:text";` (`conforma lib` lists them).
- Built in: points in elliptic and spherical spaces with a conformal scale field and an
  approximate nearest-neighbour index (EC-HNSW); virtual actors with mailboxes,
  passivation, snapshots and supervision; quantum gates, measurement, timing and noise on
  built-in simulators.

**Tools**

- `conforma run`, `check`, `fmt`, `explain`, `export-qasm`, `repl`, `lib`, `bench`.
- `conforma build` compiles a program ahead of time to a native executable by way of
  generated C++ (`emit-cpp` shows it); it needs a C++20 compiler on the machine that
  builds. The tests compile every example and every program of the reference and compare
  each with the interpreter: standard output, standard error and exit status.
- The actor runtime holds no mutex: compare-exchange and spin-wait, and a parked wait on
  the Linux futex.

**Not in this release**

Generic types written by the user, traits, functions as values, private and qualified
names in modules, `match` on numbers and strings, a WebAssembly target, a network
transport for actors. `README.md` has the full list under "What it is not yet" and what
was measured under "Measured".

This release is the source: no built binaries are attached. `docker build --target cli -o out .`
builds the `conforma` binary.
