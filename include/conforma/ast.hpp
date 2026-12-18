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
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace conforma {

/// 1-based line and column of the first character, and the length in characters.
struct Span {
  int line = 0;
  int col = 0;
  int len = 0;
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
bool has_errors(const std::vector<Diagnostic>& diagnostics) noexcept;

// --- effects -------------------------------------------------------------------

/// Capability / effect set of a function, handler or expression (bit mask).
/// `pure` is the empty set.
enum Effect : unsigned {
  kPure = 0,
  kActorIo = 1u << 0,           ///< sends, asks, awaits, space mutation, passivation
  kApproxRoute = 1u << 1,       ///< ~, cdist, omega, hop, refine, take, nearest, within, arc
  kQuantumStochastic = 1u << 2, ///< measure, reset, expect, channels, swap kernels
  kAllEffects = kActorIo | kApproxRoute | kQuantumStochastic,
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
  Span span;
  std::vector<std::string> comments;  ///< `// ...` lines that precede the token
};

/// Never fails: unknown characters become diagnostics and are skipped. The
/// last token is always End (it carries any trailing comments).
std::vector<Token> lex(std::string_view source, std::vector<Diagnostic>& diagnostics);

// --- syntax tree -----------------------------------------------------------------

namespace ast {

struct TypeRef {
  std::string name;               ///< empty = not written
  std::string arg;                ///< Point<S>, Hit<S>, Route<S>, Actor<A>: the name inside
  int n = -1;                     ///< QReg<N>, CReg<N>
  std::shared_ptr<TypeRef> elem;  ///< List<T>, Future<T>
  Span span;
  bool empty() const noexcept { return name.empty(); }
  std::string str() const;
};

struct Block;
struct Expr;
using ExprPtr = std::unique_ptr<Expr>;

struct Expr {
  enum class Kind {
    Int, Float, String, Bool, Duration, Angle,
    Ident,       ///< text = name
    List,        ///< args = items
    Unary,       ///< text = "-" or "!"; args[0]
    Binary,      ///< text = operator; args[0], args[1]
    Call,        ///< text = callee; args
    Index,       ///< args[0][args[1]]
    Field,       ///< args[0].text
    Ask,         ///< args[0] ? text(args[1..])
    Await,       ///< await args[0]
    Measure,     ///< measure args[0]
    DurationOf,  ///< durationof({ block })
  };
  Kind kind = Kind::Int;
  Span span;
  std::int64_t integer = 0;
  double number = 0.0;  ///< Float value, seconds, radians
  bool boolean = false;
  std::string text;
  std::vector<ExprPtr> args;
  std::unique_ptr<Block> block;
};

struct Modifier {
  enum class Kind { Ctrl, NegCtrl, Inv, Pow };
  Kind kind = Kind::Ctrl;
  ExprPtr arg;  ///< number of controls (optional) or the exponent
  Span span;
};

struct Stmt {
  enum class Kind {
    Let,      ///< let name[: type] [= value];
    Var,      ///< var name[: type] = value;
    Assign,   ///< name = value;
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
  };
  Kind kind = Kind::ExprStmt;
  Span span;
  std::string name;
  TypeRef type;
  ExprPtr value;
  ExprPtr value2;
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
};

struct KeyValue {
  std::string key;
  ExprPtr value;
  Span span;
};

/// `def`, and the handlers of an actor (`on Name(...)`, `on activate`,
/// `on passivate`, `on failure(child, error)`).
struct FuncDecl {
  std::string name;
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

struct ActorDecl {
  std::string name;
  std::vector<KeyValue> options;
  std::vector<StateDecl> state;
  std::vector<FuncDecl> handlers;
  std::vector<std::string> trailing_comments;
  Span span;
};

struct Item {
  enum class Kind { Space, Actor, Func, Gate, Defcal, Config, Stmt };
  Kind kind = Kind::Stmt;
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
};

}  // namespace ast

/// Recursive-descent parser. Always returns a Program (possibly partial);
/// syntax errors are appended to `diagnostics` and parsing resumes at the
/// next statement.
std::unique_ptr<ast::Program> parse(std::string_view source, std::vector<Diagnostic>& diagnostics);

/// Canonical source text of a program (the `fmt` command). Comments are
/// kept; a comment at the end of a line moves in front of the next statement.
std::string format(const ast::Program& program);
std::string format(const ast::Expr& expr);

// --- static checking ----------------------------------------------------------------

/// A resolved type.
struct Type {
  enum class Kind {
    Error, Unit, Bool, Int, Float, String, Angle, Duration, Stretch, Vec, Point, Hit, Route, List,
    Qubit, QReg, CBit, CReg, Actor, Future, Space, Any
  };
  Kind kind = Kind::Error;
  std::string name;            ///< space of Point / Hit / Route / Space; actor type of Actor
  int n = -1;                  ///< size of QReg / CReg (-1 = not known statically)
  std::shared_ptr<Type> elem;  ///< element of List, result of Future
  std::string str() const;
  bool is(Kind k) const noexcept { return kind == k; }
  bool numeric() const noexcept { return kind == Kind::Int || kind == Kind::Float; }
  friend bool operator==(const Type& a, const Type& b);
};

struct FuncSig {
  std::vector<std::pair<std::string, Type>> params;
  Type ret;
  unsigned effects = kPure;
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

/// Everything the checker learned; the IR lowering and the engine read it.
struct ProgramInfo {
  std::map<std::string, const ast::SpaceDecl*> spaces;
  std::map<std::string, ActorInfo> actors;
  std::map<std::string, FuncSig> funcs;
  std::map<std::string, const ast::FuncDecl*> func_decls;
  std::map<std::string, GateInfo> gates;  ///< user gates
  std::map<std::string, const ast::GateDecl*> gate_decls;
  std::map<const ast::Expr*, Type> expr_types;
  std::map<const ast::Expr*, unsigned> expr_effects;
  /// Type of the variable a `let`, `var` or `for` statement declares.
  std::map<const ast::Stmt*, Type> var_types;
  /// Int expressions whose value flows into a Float (a parameter, a declared
  /// variable, a result, a list item): both back ends convert it there, so a
  /// value always has the type the checker gave it.
  std::set<const ast::Expr*> widen;
  std::map<std::string, Type> globals;  ///< top-level variables (kept between REPL chunks)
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
