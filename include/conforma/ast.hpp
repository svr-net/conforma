// Conforma - source model: spans, diagnostics, tokens, the syntax tree, the
// parser, the formatter and the static checker's public interface.
//
// Pipeline (each level is a separate, testable step):
//
//   source --lex--> tokens --parse--> Program (AST) --Checker--> types, effects,
//   space and affine-qubit rules --ir::lower--> high-level IR --> routed /
//   scheduled HNSW + QISA IR (src/ir.hpp) --> Engine (include/conforma/engine.hpp)
//
// Diagnostics are data first (code, severity, span, message, hint) and text
// second: `render` gives the human form with the source line and a caret,
// `to_json` one JSON object per diagnostic for tools and agents.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "conforma/common.hpp"

namespace conforma {

/// 1-based line and column of the first character, and the length in characters.
/// `file` is the place of the file in the program's SourceSet: 0 is the file the
/// program starts in, the files it imports follow.
struct Span {
  int line = 0;
  int col = 0;
  int len = 0;
  int file = 0;
};

/// One source file of a program: the name it is reported under, and its text.
struct SourceFile {
  std::string name;
  std::string text;
  /// The imports of the file that name a package (`import "geometry:shapes";`), each with
  /// the index of the file it was found as: a package's place is read from its
  /// `conforma.package` when the program is loaded, and these keep it for a program that
  /// is parsed again later (a compiled one), where no manifest is read.
  std::vector<std::pair<std::string, int>> packages;
};
/// The files of one program. `files[0]` is the file it starts in; every file it
/// imports, directly or through another, follows once.
struct SourceSet {
  std::vector<SourceFile> files;
};

/// The library that comes with the language: modules written in Conforma and held in the
/// compiler. `import "std:list";` joins one to a program.
struct LibraryModule {
  std::string_view name;  ///< "std:list"
  std::string_view text;  ///< its source, in canonical form
};
const std::vector<LibraryModule>& library_modules();
/// The place of library module `k` among the files of any program: a span of its code
/// carries `kLibraryFile + k`, and a diagnostic there shows the module's own text.
inline constexpr int kLibraryFile = 1 << 20;

/// What the files of a program call the declarations that are not known everywhere.
struct ModuleNames {
  /// file -> the name as written -> the name in the program: what the file declares itself
  /// and reaches by the plain name, where no other file does.
  std::map<int, std::map<std::string, std::string>> own;
  /// file -> the name after `as` in an import -> the file imported
  std::map<int, std::map<std::string, int>> aliases;
  /// file -> the names of its `private import ... as name;`: they are not reached through it
  /// (`geo.shapes` where `geo` names the file).
  std::map<int, std::set<std::string>> hidden;
  /// file -> what it offers a file that imports it: the name as written -> the name in the program
  std::map<int, std::map<std::string, std::string>> offers;
  /// The files reached by name only: their declarations are not known by the plain name elsewhere.
  std::set<int> by_name;
  /// The files already settled (a session takes its chunks one at a time).
  std::set<int> settled;
  /// The variants given a name of their own in the program (`Red$2`): inside the parentheses
  /// of a case such a name stays the variant's, where the value there has that variant.
  std::set<std::string> variants;
};

struct Diagnostic {
  enum class Severity { Error, Warning, Note };
  Severity severity = Severity::Error;
  std::string code;     ///< stable identifier, e.g. "E0301"
  std::string message;
  Span span;
  std::string hint;     ///< how to fix it; may be empty
};

/// "file:line:col: error[E0301]: message", the source line, a caret line and the hint.
std::string render(const Diagnostic& diagnostic, std::string_view source, std::string_view filename);
/// One JSON object: {"severity":..,"code":..,"message":..,"file":..,"line":..,"col":..,"len":..,"hint":..}.
std::string to_json(const Diagnostic& diagnostic, std::string_view filename);
/// The same for a program of several files: the diagnostic's own file is shown.
std::string render(const Diagnostic& diagnostic, const SourceSet& sources);
std::string to_json(const Diagnostic& diagnostic, const SourceSet& sources);
bool has_errors(const std::vector<Diagnostic>& diagnostics) noexcept;

// --- effects -------------------------------------------------------------------

/// Capability / effect set of a function, handler or expression (bit mask).
/// `pure` is the empty set.
enum Effect : unsigned {
  kPure = 0,
  kActorIo = 1u << 0,           ///< sends, asks, awaits, space mutation, passivation
  kApproxRoute = 1u << 1,       ///< ~, cdist, omega, hop, refine, take, nearest, within, arc
  kQuantumStochastic = 1u << 2, ///< measure, reset, expect, channels, swap kernels
  kIo = 1u << 3,                ///< files, the standard streams and the clocks: open, read, write, clock_ns, ...
  kAllEffects = kActorIo | kApproxRoute | kQuantumStochastic | kIo,
};
/// "pure", or the names joined by ", ".
std::string effect_names(unsigned effects);
bool parse_effect(std::string_view name, unsigned& effect) noexcept;

// --- tokens --------------------------------------------------------------------

struct Token {
  enum class Kind { Ident, Int, Float, String, Duration, Angle, Punct, End };
  Kind kind = Kind::End;
  std::string text;      ///< identifier, punctuation, string contents, or the literal as written
  double number = 0.0;   ///< Int / Float value; seconds for Duration; radians for Angle
  std::int64_t integer = 0;
  std::uint64_t high = 0;  ///< Int: bits 64 .. 127 of a literal that needs more than 64 (only an I128 or a U128 takes it)
  Span span;
  std::vector<std::string> comments;  ///< `// ...` lines that precede the token
};

/// Never fails: unknown characters become diagnostics and are skipped. The
/// last token is always End (it carries any trailing comments).
std::vector<Token> lex(std::string_view source, std::vector<Diagnostic>& diagnostics, int file = 0);

// --- syntax tree -----------------------------------------------------------------

namespace ast {

struct TypeRef {
  std::string name;               ///< empty = not written
  std::string arg;                ///< Point<S>, Hit<S>, Route<S>, Actor<A>: the name inside; Array<T, N>: the constant N names
  int n = -1;                     ///< QReg<N>, CReg<N>, Array<T, N>: the size written as a number
  std::shared_ptr<TypeRef> elem;  ///< List<T>, Future<T>, Option<T>; the T of Result<T, E>; the K of Map<K, V>
  std::shared_ptr<TypeRef> elem2; ///< the E of Result<T, E>; the V of Map<K, V>
  /// `Pair<Int, String>`, `Tree<T>`: the types a struct or an enum with type parameters is used with.
  std::vector<TypeRef> args;
  /// `Fn(Int, String) -> Bool`, the type of a function: what it takes (`elem` is what it
  /// gives; none = nothing) and, after `with`, what it may do. As the type of a parameter
  /// of a `def` it makes the `def` a pattern, one function for each function handed in;
  /// anywhere else it is the type of a function kept as a value.
  bool is_fn = false;
  std::vector<TypeRef> fn_params;
  bool fn_has_effects = false;  ///< `with ...` was written
  unsigned fn_effects = kPure;
  Span span;
  bool empty() const noexcept { return name.empty(); }
  std::string str() const;
};

struct Block;
struct Expr;
struct FuncDecl;
using ExprPtr = std::unique_ptr<Expr>;

/// What a case of a `match` takes: a variant (`Circle`), every value (`_`), a value written
/// out (`3`, `-1`, `"red"`, `true`), or a range of whole numbers (`0 .. 10`, the end not in it).
/// Inside parentheses a place may take one of several patterns (`Some(1 | 2)`): `either`.
struct Pattern {
  std::string variant;  ///< a variant's name, or "_"; empty for a value, a range or a name
  ExprPtr value;        ///< the value written out; the start of a range
  ExprPtr upto;         ///< the end of a range
  /// Inside the parentheses of a variant, a name the value there gets: `r` in `Circle(r)`.
  /// The checker makes it a variant when the value at that place has a variant of that name
  /// (`Dot` in `Some(Dot)`).
  std::string name;
  std::vector<Pattern> held;  ///< inside the parentheses: one pattern per value the variant holds
  bool has_held = false;      ///< parentheses were written
  /// Inside the parentheses, the patterns written with `|` between them at one place
  /// (`1 | 2` in `Some(1 | 2)`); the other fields are empty then. Only `MatchArm::written`
  /// holds such a place: the parser makes of it one way of the case for each choice.
  std::vector<Pattern> either;
  Span span;
  /// Takes every value at its place: `_` or a name.
  bool takes_any() const noexcept { return either.empty() && (variant == "_" || (variant.empty() && !name.empty())); }
  /// Names a value somewhere inside.
  bool binds() const noexcept {
    if (!name.empty()) return true;
    for (const Pattern& p : held) {
      if (p.binds()) return true;
    }
    for (const Pattern& p : either) {
      if (p.binds()) return true;
    }
    return false;
  }
  /// The names it gives, in the order they are written (of a place with `|`, those of its
  /// first choice: each choice names the same ones).
  void names(std::vector<std::string>& out) const {
    if (!either.empty()) {
      either[0].names(out);
      return;
    }
    if (!name.empty()) out.push_back(name);
    for (const Pattern& p : held) p.names(out);
  }
};

/// One case of a `match`: `Circle(r) => { ... }`, `Empty | Dot => { ... }`, `0 | 1 => { ... }`,
/// `_ => { ... }`, `Circle(r) if r > 1.0 => { ... }`, `Some(Circle(r)) => { ... }`,
/// `Ring(r, _) | Disc(r) => { ... }`, `Some(1 | 2) => { ... }`. Where the `match` gives a
/// value the case holds an expression: `0 => "none",`.
struct MatchArm {
  /// The ways the case takes a value: one, or several with `|` between them. Each is a whole
  /// pattern: a case written with `|` inside parentheses has one way for each choice there
  /// (`Some(1 | 2)` is `Some(1)` and `Some(2)`). Each way names the same values.
  std::vector<Pattern> alts;
  /// The patterns as they are written, when one holds `|` inside parentheses; empty
  /// otherwise (then `alts` is as written). The formatter prints these.
  std::vector<Pattern> written;
  ExprPtr guard;                   ///< the condition after `if`, tested once the names are bound; empty if none
  std::unique_ptr<Block> body;     ///< the case of a `match` statement
  ExprPtr value;                   ///< the case of a `match` that gives a value
  Span span;
  std::vector<std::string> comments;
  /// `_`: the case that takes every other value.
  bool takes_all() const noexcept { return alts.size() == 1 && alts[0].variant == "_"; }
  /// `_` without a condition: nothing after it is reached.
  bool takes_rest() const noexcept { return takes_all() && !guard; }
  /// The names the case gives its values, in the order they are written (those of its first
  /// way: each way names the same ones).
  std::vector<std::string> names() const {
    std::vector<std::string> out;
    if (!alts.empty()) alts[0].names(out);
    return out;
  }
};

struct Expr {
  enum class Kind {
    Int, Float, String, Bool, Duration, Angle,
    Ident,       ///< text = name
    List,        ///< args = items
    Map,         ///< [k: v, ...]: args = each key and then its value; [:] has none
    Repeat,      ///< [x; N]: args = the item and the count; an Array<T, N>, or a List where one is wanted
    Unary,       ///< text = "-" or "!"; args[0]
    Binary,      ///< text = operator; args[0], args[1]
    Call,        ///< text = callee; args
    Index,       ///< args[0][args[1]]
    Field,       ///< args[0].text
    Ask,         ///< args[0] ? text(args[1..])
    Await,       ///< await args[0]
    Measure,     ///< measure args[0]
    DurationOf,  ///< durationof({ block })
    Try,         ///< try args[0]: the value inside an Ok or a Some; an Err or a None leaves the function
    InOut,       ///< inout args[0]: an argument lent to a function, which changes it where it is
    Lambda,      ///< fn(a, b) => a < b, fn(x: Int) -> Int { ... }: a function written where one is taken (`lambda`)
    Match,       ///< match (args[0]) { arms }: the value of the case that takes args[0]
    Apply,       ///< args[0](args[1..]): a call of a function kept as a value
  };
  Kind kind = Kind::Int;
  Span span;
  std::int64_t integer = 0;
  std::uint64_t high = 0;  ///< Int: bits 64 .. 127 of a literal wider than 64 bits
  double number = 0.0;  ///< Float value, seconds, radians
  bool boolean = false;
  std::string text;
  std::vector<ExprPtr> args;
  std::vector<std::string> names;  ///< Call with named arguments, `Fact(subject: "a", weight: 2)`: one name per argument
  /// Call written `x.name(args)`: 1 as parsed (text = name, args[0] = x); 2 once the checker
  /// has settled what it calls (text = that function, args[0] = x, lent with `inout` when
  /// the function changes it). `Tally.new()`, a function of the type with no value in
  /// front, becomes a plain call of `Tally.new` (0).
  std::uint8_t method = 0;
  std::unique_ptr<Block> block;
  std::unique_ptr<FuncDecl> lambda;  ///< Lambda: its parameters (types may be left out), result and body
  std::vector<MatchArm> arms;        ///< Match: its cases, each with a value
  /// A call that hands functions to a function: the call as it was written. The checker
  /// turns the call itself into one of the function made for these functions.
  ExprPtr written;
};

/// The value of an integer literal, or of `-` applied to one: what a typed
/// place (`let x: I8 = -128;`) takes as a constant of its own type. With 128 bits
/// (`wide_literal`) a literal wider than 64 bits is one too; `int_literal` takes
/// only those of 64 bits.
inline bool wide_literal(const Expr& e, bool& negative, uint128& magnitude) noexcept {
  const Expr* at = &e;
  negative = false;
  if (at->kind == Expr::Kind::Unary && at->text == "-" && at->args.size() == 1) {
    negative = true;
    at = at->args[0].get();
  }
  if (at->kind != Expr::Kind::Int) return false;
  magnitude = (static_cast<uint128>(at->high) << 64) | static_cast<std::uint64_t>(at->integer);
  return true;
}
inline bool int_literal(const Expr& e, bool& negative, std::uint64_t& magnitude) noexcept {
  uint128 wide = 0;
  if (!wide_literal(e, negative, wide) || (wide >> 64) != 0) return false;
  magnitude = static_cast<std::uint64_t>(wide);
  return true;
}

struct Modifier {
  enum class Kind { Ctrl, NegCtrl, Inv, Pow };
  Kind kind = Kind::Ctrl;
  ExprPtr arg;  ///< number of controls (optional) or the exponent
  Span span;
};

struct Stmt;

struct Stmt {
  enum class Kind {
    Let,      ///< let name[: type] [= value];
    Var,      ///< var name[: type] = value;
    Assign,   ///< name = value;  target = value;  with `op`: name += value; target <<= value; ...
    If,       ///< if (value) body [else orelse]
    While,    ///< while (value) body
    ForRange, ///< for name in value .. value2 body
    ForIn,    ///< for name in value body
    Return,   ///< return [value];
    ExprStmt, ///< value;
    Tell,     ///< value ! name(args);
    Gate,     ///< mods name(args) operands;
    Reset,    ///< reset operands;
    Delay,    ///< delay value operands;
    Barrier,  ///< barrier operands;
    Box,      ///< box [duration: value] body
    Channel,  ///< channel name(value) operands;
    Break,    ///< break;
    Continue, ///< continue;
    Match,    ///< match (value) { arms }
  };
  Kind kind = Kind::ExprStmt;
  Span span;
  std::string name;
  TypeRef type;
  ExprPtr value;
  ExprPtr value2;
  ExprPtr target;   ///< Assign to a place that is not a plain name: xs[i], s.field, m[key], and chains of these
  std::string op;   ///< Assign: empty, or the operator of `+=`, `-=`, `*=`, `/=`, `%=`, `&=`, `|=`, `^=`, `<<=`, `>>=`
  std::vector<MatchArm> arms;
  std::vector<ExprPtr> args;
  std::vector<ExprPtr> operands;
  std::vector<Modifier> mods;
  std::unique_ptr<Block> body;
  std::unique_ptr<Block> orelse;
  std::vector<std::string> comments;
};

struct Block {
  std::vector<std::unique_ptr<Stmt>> stmts;
  std::vector<std::string> trailing_comments;
  Span span;
};

struct Param {
  std::string name;
  TypeRef type;
  Span span;
  bool inout = false;  ///< `inout name: Type`: the function changes the caller's own value
  /// A field of a struct written `private`: read, changed and built only in the file that
  /// declares the struct.
  bool is_private = false;
};

struct KeyValue {
  std::string key;
  ExprPtr value;
  Span span;
};

/// `extern "geo.hpp", "geo.cpp" { def ...; }`: functions written in C++ and compiled with
/// the program. The header is included where the program is compiled; the C++ files are
/// compiled and linked with it.
struct ExternDecl {
  /// `<cmath>`, a header of the system; any other text is a path from the directory of the
  /// file that declares the block.
  std::string header;
  std::vector<std::string> sources;  ///< C++ files, paths from that directory
  Span span;
};

/// `def`, and the handlers of an actor (`on Name(...)`, `on activate`,
/// `on passivate`, `on failure(child, error)`).
struct FuncDecl {
  std::string name;  ///< `note`, or `Tally.note` for a function of the type `Tally`
  /// `def first<T>(xs: List<T>)`: the names that stand for types. Such a function, and one
  /// with a parameter that takes a function (`less: Fn(T, T) -> Bool`), is a pattern
  /// (Item::Kind::Generic); the checker makes one ordinary function from it for each set of
  /// types and functions it is called with.
  std::vector<std::string> type_params;
  /// `def largest<T: Ordered>`: the traits each name asks of its type, one list per name
  /// (empty where none is written).
  std::vector<std::vector<std::string>> type_bounds;
  /// Made by the checker from a pattern, with the types put in (`first<Int>`); not printed.
  bool instance = false;
  bool arrow = false;  ///< a `fn(...) => value`: the body is the one `return`
  bool is_private = false;  ///< `private def`: known in its own file only
  /// A kernel of the library (`par_collect`, `par_fold`, `par_for` of std:list and their forms
  /// over a range): a compiled program shares the calls of the functions it is handed out
  /// among its threads, so the checker asks of those functions that they give a value and do
  /// nothing else. Only the library has them; their instances do too.
  bool kernel = false;
  /// A function written in C++ (`extern`): the block that declares it, and the name C++ calls
  /// it by (`std::cbrt`; its own name when none is written). It has no body.
  std::shared_ptr<const ExternDecl> external;
  std::string cpp_name;
  /// `export def name(...)`: a function C and JavaScript call, by this name (the one written,
  /// kept as it is when a module's names are given their file). Empty for any other function.
  std::string export_name;
  std::vector<Param> params;
  TypeRef ret;
  unsigned effects = kPure;
  bool has_effects = false;  ///< a `with` clause was written
  Block body;
  Span span;
  std::vector<std::string> comments;
};

/// `gate name(theta: Angle, q0, q1) { ... }`: typed names are parameters,
/// untyped names (or `: Qubit`) are qubit operands.
struct GateDecl {
  std::string name;
  std::vector<Param> params;
  Block body;
  Span span;
};

/// `defcal name [duration: 35ns, depolarizing: 0.01];` with an optional
/// operand list and replacement body like a gate.
struct DefcalDecl {
  std::string name;
  std::vector<Param> params;
  std::vector<KeyValue> props;
  std::unique_ptr<Block> body;
  Span span;
};

struct SpaceDecl {
  std::string name;
  std::vector<KeyValue> props;
  Span span;
};

/// `quantum { ... }` or `system { ... }`.
struct ConfigDecl {
  std::string section;
  std::vector<KeyValue> props;
  Span span;
};

struct StateDecl {
  std::string name;
  TypeRef type;
  ExprPtr init;
  Span span;
  std::vector<std::string> comments;
};

/// `struct Fact { subject: String, weight: Float }`.
struct StructDecl {
  std::string name;
  /// `struct Pair<A, B>`: the names that stand for types. Such a struct is a pattern; the
  /// checker makes one ordinary struct from it (`Pair<Int, String>`) for each set of types
  /// it is used with.
  std::vector<std::string> type_params;
  std::vector<std::vector<std::string>> type_bounds;  ///< `struct Sorted<T: Ordered>`: one list per name
  std::vector<Param> fields;
  Span span;
  bool is_private = false;  ///< `private struct`: known in its own file only
};

/// `enum Shape { Circle(Float), Rect(Float, Float), Empty }`.
struct VariantDecl {
  std::string name;
  std::vector<TypeRef> fields;
  Span span;
};
struct EnumDecl {
  std::string name;
  std::vector<std::string> type_params;  ///< `enum Tree<T>`: as for a struct
  std::vector<std::vector<std::string>> type_bounds;  ///< `enum Heap<T: Ordered>`: one list per name
  std::vector<VariantDecl> variants;
  Span span;
  bool is_private = false;  ///< `private enum`: it and its variants are known in its own file only
};

/// `trait Shape { def area(s: Self) -> Float; }`: the functions a type has to have the
/// trait. `Self` stands for that type. A trait leaves nothing in a checked program: it is
/// what a name that stands for a type may ask of its type (`def total<T: Shape>(...)`).
struct TraitDecl {
  std::string name;
  std::vector<FuncDecl> functions;  ///< what each takes and gives; no body
  Span span;
  bool is_private = false;  ///< `private trait`: known in its own file only
};

/// `import "geometry/shapes.conforma";`: the declarations of another file join the program.
/// The path is taken from the directory of the file that holds the import.
/// `import "geometry/shapes.conforma" as shapes;`: the file's declarations are reached as
/// `shapes.area(...)`, `shapes.Circle`; they do not join the names every file knows.
struct ImportDecl {
  std::string path;
  std::string alias;  ///< the name after `as`; empty: the declarations join the program's names
  bool is_private = false;  ///< `private import "x" as y;`: `y` is not reached through this file
  Span span;
};

/// `const LIMIT: Int = 64;`: a name for a value that never changes, known in every
/// function, handler and file of the program.
struct ConstDecl {
  std::string name;
  TypeRef type;  ///< may be empty: the value's own type
  ExprPtr init;
  Span span;
  bool is_private = false;  ///< `private const`: known in its own file only
};

struct ActorDecl {
  std::string name;
  std::vector<KeyValue> options;
  std::vector<StateDecl> state;
  std::vector<FuncDecl> handlers;
  std::vector<std::string> trailing_comments;
  Span span;
};

struct Item {
  enum class Kind { Space, Actor, Func, Gate, Defcal, Config, Stmt, Struct, Enum, Import, Const,
                    Generic,  ///< a function with type parameters or function parameters (`func`): a pattern, never run itself
                    Trait     ///< `trait`: read by the checker only
  };
  Kind kind = Kind::Stmt;
  std::unique_ptr<ImportDecl> import;
  std::unique_ptr<ConstDecl> constant;
  std::unique_ptr<StructDecl> record;
  std::unique_ptr<EnumDecl> choice;
  std::unique_ptr<TraitDecl> trait;
  std::unique_ptr<SpaceDecl> space;
  std::unique_ptr<ActorDecl> actor;
  std::unique_ptr<FuncDecl> func;
  std::unique_ptr<GateDecl> gate;
  std::unique_ptr<DefcalDecl> defcal;
  std::unique_ptr<ConfigDecl> config;
  std::unique_ptr<Stmt> stmt;
  std::vector<std::string> comments;
};

struct Program {
  std::vector<Item> items;
  std::vector<std::string> trailing_comments;
  /// The names that are not known in every file, once the program's files are joined
  /// (load_program, parse_sources, join_library); none for a single parsed text.
  std::shared_ptr<const ModuleNames> names;
};

}  // namespace ast

/// Recursive-descent parser. Always returns a Program (possibly partial);
/// syntax errors are appended to `diagnostics` and parsing resumes at the
/// next statement.
/// `file` is the file's place in the program's SourceSet; every span carries it.
std::unique_ptr<ast::Program> parse(std::string_view source, std::vector<Diagnostic>& diagnostics, int file = 0);

/// Reads a file whole; false when it cannot be read.
using FileReader = std::function<bool(const std::string& path, std::string& text)>;
/// Reads the file a program starts in and every file it imports, directly or through
/// another file, each once: `sources.files[0]` is `path`, the others follow in the order
/// they are first met. An import's path is taken from the directory of the file that
/// holds it. Returns the whole program: the declarations of the imported files, then the
/// starting file. A file that cannot be read, or an imported file that holds anything but
/// declarations, is an error; `sources` is filled either way, so the errors can be shown.
/// `name` is how the starting file is reported (default: its path).
std::unique_ptr<ast::Program> load_program(const std::string& path, const FileReader& read, SourceSet& sources,
                                           std::vector<Diagnostic>& diagnostics, const std::string& name = {});
/// The same from files already read (a compiled program carries its sources): parses
/// `sources.files` in order and joins them. Imports of files are not followed; the
/// library modules the files import join them.
std::unique_ptr<ast::Program> parse_sources(const SourceSet& sources, std::vector<Diagnostic>& diagnostics);
/// A chunk of text is a program without files. The library modules it imports
/// (`import "std:list";`) join it in front of its own declarations and those imports are
/// taken out; an import of a file stays, for the checker to refuse. A module named in
/// `taken` is part of the session already and is not joined again; the names of those
/// joined now are added to `joined`.
void join_library(ast::Program& program, std::vector<Diagnostic>& diagnostics, const std::vector<std::string>& taken = {},
                  std::vector<std::string>* joined = nullptr, std::shared_ptr<const ModuleNames> before = nullptr);

/// Canonical source text of a program (the `fmt` command). Comments are
/// kept; a comment at the end of a line moves in front of the next statement.
std::string format(const ast::Program& program);
std::string format(const ast::Expr& expr);
/// A copy of a function, down to every statement and expression.
std::unique_ptr<ast::FuncDecl> copy(const ast::FuncDecl& fn);
ast::ExprPtr copy(const ast::Expr& expr);

// --- static checking ----------------------------------------------------------------

/// A resolved type.
struct Type {
  enum class Kind {
    Error, Unit, Bool, Int, Float, String, Angle, Duration, Stretch, Vec, Point, Hit, Route, List,
    Qubit, QReg, CBit, CReg, Actor, Future, Space, Any,
    U8, U16, U32, U64, U128, I8, I16, I32, I128,  ///< integers of a fixed width (Int is the 64-bit signed one); keep together
    Struct, Enum, Option, Result, Map,
    File,  ///< an open file or a standard stream: a handle, shared by its copies
    Fn,    ///< a function kept as a value: `params`, what it gives (`elem`; none = nothing), `effects`
    F32,   ///< a 32-bit float: its arithmetic rounds to 32 bits and never mixes with another type
    Atomic, ///< Atomic<Int>, Atomic<U64> (`elem`): one integer changed by atomic instructions, shared by its copies
    /// ParMap<K, V> (`elem`, `elem2`), ParSet<T> (`elem`) and ParIndex (`elem` the key of its
    /// order, `elem2` a map's key or a set's value, `params` {V} of a map's index): `name` says
    /// which. The lock-free ordered map and set, shared by their copies.
    Par
  };
  Kind kind = Kind::Error;
  std::string name;            ///< space of Point / Hit / Route / Space; actor type of Actor; name of a Struct / Enum
  int n = -1;                  ///< size of QReg / CReg (-1 = not known statically)
  std::shared_ptr<Type> elem;  ///< element of List, result of Future, inside of Option, Ok of Result, key of Map
  std::shared_ptr<Type> elem2; ///< Err of Result, value of Map
  std::vector<Type> params;    ///< Fn: what the function takes
  unsigned effects = kPure;    ///< Fn: what the function may do
  std::string str() const;
  bool is(Kind k) const noexcept { return kind == k; }
  bool numeric() const noexcept { return kind == Kind::Int || kind == Kind::Float; }
  /// Float or F32.
  bool floating() const noexcept { return kind == Kind::Float || kind == Kind::F32; }
  /// U8 .. I128: arithmetic wraps in the type's width and never mixes with another type.
  bool fixed() const noexcept { return kind >= Kind::U8 && kind <= Kind::I128; }
  bool integral() const noexcept { return kind == Kind::Int || fixed(); }
  bool is_unsigned() const noexcept { return kind >= Kind::U8 && kind <= Kind::U128; }
  /// I128 or U128: held in 128 bits, beyond what an Int holds.
  bool wide() const noexcept { return kind == Kind::U128 || kind == Kind::I128; }
  int bits() const noexcept {
    switch (kind) {
      case Kind::U8:
      case Kind::I8: return 8;
      case Kind::U16:
      case Kind::I16: return 16;
      case Kind::U32:
      case Kind::I32: return 32;
      case Kind::U64:
      case Kind::Int: return 64;
      case Kind::U128:
      case Kind::I128: return 128;
      default: return 0;
    }
  }
  friend bool operator==(const Type& a, const Type& b);
};

struct FuncSig {
  std::vector<std::pair<std::string, Type>> params;
  /// One per parameter when any is `inout` (empty otherwise): the caller's value is changed where it is.
  std::vector<bool> inout;
  Type ret;
  unsigned effects = kPure;
  bool lends(std::size_t i) const noexcept { return i < inout.size() && inout[i]; }
  bool lends_any() const noexcept { return !inout.empty(); }
};

struct ActorInfo {
  const ast::ActorDecl* decl = nullptr;
  std::map<std::string, FuncSig> handlers;  ///< message name -> signature
  std::map<std::string, Type> state;
};

struct GateInfo {
  std::size_t nparams = 0;
  std::size_t arity = 0;
};

struct StructInfo {
  const ast::StructDecl* decl = nullptr;
  std::vector<std::pair<std::string, Type>> fields;  ///< in the order they were declared
};

struct VariantInfo {
  std::string name;
  std::vector<Type> fields;
};
struct EnumInfo {
  const ast::EnumDecl* decl = nullptr;
  std::vector<VariantInfo> variants;  ///< a value's tag is the index here
};

/// Everything the checker learned; the IR lowering and the engine read it.
struct ProgramInfo {
  std::map<std::string, const ast::SpaceDecl*> spaces;
  std::map<std::string, ActorInfo> actors;
  std::map<std::string, FuncSig> funcs;
  std::map<std::string, const ast::FuncDecl*> func_decls;
  std::map<std::string, GateInfo> gates;  ///< user gates
  std::map<std::string, const ast::GateDecl*> gate_decls;
  std::map<std::string, StructInfo> structs;
  std::map<std::string, EnumInfo> enums;
  /// Variant name -> its enum and its tag. The names of all variants are distinct.
  std::map<std::string, std::pair<std::string, int>> variants;
  /// Structs and enums with type parameters (`struct Pair<A, B>`), by name: patterns. They
  /// are in neither `structs` nor `enums`; those hold what was made from them
  /// (`Pair<Int, String>`). An expression that builds from a pattern - `Pair(1, "a")`, or a
  /// variant of such an enum, whose entry in `variants` names the pattern - builds the struct
  /// or enum that the expression's type names.
  std::set<std::string> patterns;
  std::map<const ast::Expr*, Type> expr_types;
  std::map<const ast::Expr*, unsigned> expr_effects;
  /// N of each `[x; N]`: how many copies of x it makes, worked out before the program runs.
  std::map<const ast::Expr*, std::int64_t> repeat_counts;
  /// Type of the variable a `let`, `var` or `for` statement declares; of the place an assignment changes.
  std::map<const ast::Stmt*, Type> var_types;
  /// Int expressions whose value flows into a Float (a parameter, a declared
  /// variable, a result, a list item): both back ends convert it there, so a
  /// value always has the type the checker gave it.
  std::set<const ast::Expr*> widen;
  std::map<std::string, Type> globals;  ///< top-level variables (kept between REPL chunks)
  /// A constant: its type and the expression that gives its value. Both back ends put
  /// the expression where the name is used.
  struct ConstInfo {
    Type type;
    const ast::Expr* init = nullptr;
  };
  std::map<std::string, ConstInfo> consts;
  /// An expression that makes a function value - the name of a function, or a `fn` written
  /// where a value is used: the function it calls, and the variables whose values at that
  /// moment go with it (they follow the arguments of every call).
  struct FnMake {
    std::string target;
    std::vector<std::string> taken;
  };
  std::map<const ast::Expr*, FnMake> fn_values;
};

/// Static checker: names and types, space safety (values of two spaces never
/// mix), capability / effect rules, the affine qubit discipline, message
/// signatures and what may travel in a message. One Checker can check
/// several programs in sequence (the REPL): declarations and top-level
/// variables of earlier programs stay visible.
class Checker {
 public:
  Checker();
  ~Checker();
  Checker(const Checker&) = delete;
  Checker& operator=(const Checker&) = delete;
  /// Returns true when no error was reported for this program. A program
  /// with errors leaves the checker's state as it was before.
  bool check(const ast::Program& program, std::vector<Diagnostic>& diagnostics);
  /// For a program that passed check() and then failed while running: forgets
  /// the top-level variables it declared and what it recorded about earlier
  /// ones (a qubit it measured counts as before; the machine still knows).
  /// Its spaces, functions, gates and actors stay declared.
  void forget_last_variables();
  /// For a program that passed check() and whose declarations could not be
  /// loaded: the checker is as it was before that program.
  void forget_last_program();
  const ProgramInfo& info() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::unique_ptr<Impl> before_;  ///< the state before the last accepted program
};

}  // namespace conforma
