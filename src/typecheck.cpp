// Conforma - static checker.
//
// What is checked before anything runs
// ------------------------------------
//  * Names and types, with Int -> Float as the only implicit conversion.
//  * Space safety: Point<S>, Hit<S> and Route<S> carry their space; values of
//    two spaces never meet in `~`, `cdist`, `==`, a search or a kernel, and a
//    literal vector must have the space's dimension.
//  * Capabilities / effects: a `def` is pure unless it says `with ...`; a
//    handler has actor_io unless it says otherwise; the top level has every
//    effect. Using an operation, or calling a function, that needs an effect
//    the enclosing body does not have is an error. The split follows the
//    specification: exact math is pure (this includes dist and angle, the
//    geodesic distance and angle of the manifold itself); `~`, cdist,
//    pathdist, omega, hop, refine, take, nearest, within and arc read the
//    conformal field or the index and are approx_route; measure, reset,
//    expect, prob, channels and the swap kernels are quantum_stochastic;
//    sends, asks, awaits, space mutation, embeddings and exact scans through
//    the actors are actor_io.
//  * Affine qubits: a qubit is never copied (`let b = a;` moves it), never
//    appears twice in one gate, cannot be used after `measure` until `reset`,
//    cannot be stored in actor state or sent in a message, and a function
//    must hand back the qubits it borrowed unmeasured. Branches are joined
//    conservatively ("may have been measured"); loop bodies are checked
//    against the state after any number of iterations.
//  * Messages: the target's actor type must declare the message, with the
//    right number and types of arguments; only values that can be
//    serialised may travel.
//
// What is deliberately dynamic: list element types of mixed literals (Any),
// replies of built-in entity actors, and the size of a register allocated
// with a non-literal count.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

#include "conforma/ast.hpp"
#include "conforma/quantum.hpp"

#include "fuse.hpp"
#include "pack.hpp"

namespace conforma {

using namespace ast;

std::string Type::str() const {
  switch (kind) {
    case Kind::Error: return "<error>";
    case Kind::Unit: return "Unit";
    case Kind::Bool: return "Bool";
    case Kind::Int: return "Int";
    case Kind::Float: return "Float";
    case Kind::F32: return "F32";
    case Kind::String: return "String";
    case Kind::Angle: return "Angle";
    case Kind::Duration: return "Duration";
    case Kind::Stretch: return "Stretch";
    case Kind::Vec: return "Vec";
    case Kind::Point: return "Point<" + name + ">";
    case Kind::Hit: return "Hit<" + name + ">";
    case Kind::Route: return "Route<" + name + ">";
    case Kind::List:
      if (n >= 0) return "Array<" + (elem ? elem->str() : std::string("Any")) + ", " + std::to_string(n) + ">";
      return "List<" + (elem ? elem->str() : std::string("Any")) + ">";
    case Kind::Qubit: return "Qubit";
    case Kind::QReg: return n >= 0 ? "QReg<" + std::to_string(n) + ">" : "QReg";
    case Kind::CBit: return "CBit";
    case Kind::CReg: return n >= 0 ? "CReg<" + std::to_string(n) + ">" : "CReg";
    case Kind::Actor: return "Actor<" + name + ">";
    case Kind::Future: return "Future<" + (elem ? elem->str() : std::string("Any")) + ">";
    case Kind::Space: return "Space<" + name + ">";
    case Kind::Any: return "Any";
    case Kind::U8: return "U8";
    case Kind::U16: return "U16";
    case Kind::U32: return "U32";
    case Kind::U64: return "U64";
    case Kind::U128: return "U128";
    case Kind::I8: return "I8";
    case Kind::I16: return "I16";
    case Kind::I32: return "I32";
    case Kind::I128: return "I128";
    case Kind::Struct:
    case Kind::Enum: return name;
    case Kind::Option: return "Option<" + (elem ? elem->str() : std::string("Any")) + ">";
    case Kind::Result:
      return "Result<" + (elem ? elem->str() : std::string("Any")) + ", " + (elem2 ? elem2->str() : std::string("Any")) + ">";
    case Kind::Map:
      return "Map<" + (elem ? elem->str() : std::string("Any")) + ", " + (elem2 ? elem2->str() : std::string("Any")) + ">";
    case Kind::File: return "File";
    case Kind::Atomic: return "Atomic<" + (elem ? elem->str() : std::string("Int")) + ">";
    case Kind::Par: {
      std::string out = name + "<" + (elem ? elem->str() : std::string("Any"));
      if (elem2) out += ", " + elem2->str();
      for (const Type& p : params) out += ", " + p.str();
      return out + ">";
    }
    case Kind::Fn: break;  // written below: every other kind returns above
  }
  std::string out = "Fn(";
  for (std::size_t i = 0; i < params.size(); ++i) out += (i == 0 ? "" : ", ") + params[i].str();
  out += ")";
  if (elem) {
    const bool own_with = elem->kind == Kind::Fn && effects != kPure && elem->effects == kPure;
    out += " -> " + (own_with ? "(" + elem->str() + ")" : elem->str());
  }
  if (effects != kPure) out += " with " + effect_names(effects);
  return out;
}

bool operator==(const Type& a, const Type& b) {
  if (a.kind != b.kind || a.name != b.name) return false;
  if (a.kind == Type::Kind::Par) {  // a map's index holds the map's value type too
    if (a.params.size() != b.params.size()) return false;
    for (std::size_t i = 0; i < a.params.size(); ++i) {
      if (!(a.params[i] == b.params[i])) return false;
    }
  }
  if (a.kind == Type::Kind::Fn) {  // what it gives is part of it: none is nothing, not "any"
    if (a.effects != b.effects || a.params.size() != b.params.size() || !a.elem != !b.elem) return false;
    for (std::size_t i = 0; i < a.params.size(); ++i) {
      if (!(a.params[i] == b.params[i])) return false;
    }
    return !a.elem || *a.elem == *b.elem;
  }
  if ((a.kind == Type::Kind::QReg || a.kind == Type::Kind::CReg) && a.n >= 0 && b.n >= 0 && a.n != b.n) return false;
  if (a.kind == Type::Kind::List && a.n != b.n) return false;  // an Array<T, N> is no List<T>, nor an array of another length
  if (a.elem && b.elem && !(*a.elem == *b.elem)) return false;
  return !a.elem2 || !b.elem2 || *a.elem2 == *b.elem2;
}

namespace {

using K = Type::Kind;

/// The kind a table gives a name, if it names one.
template <std::size_t N>
std::optional<K> kind_named(const std::pair<std::string_view, K> (&table)[N], std::string_view name) {
  for (const auto& [text, kind] : table) {
    if (text == name) return kind;
  }
  return std::nullopt;
}

Type make(K kind, std::string name = {}) {
  Type t;
  t.kind = kind;
  t.name = std::move(name);
  return t;
}
Type list_of(Type elem) {
  Type t = make(K::List);
  t.elem = std::make_shared<Type>(std::move(elem));
  return t;
}
/// Array<T, N>: a list of a length fixed before the program runs.
Type array_of(Type elem, int n) {
  Type t = list_of(std::move(elem));
  t.n = n;
  return t;
}
/// The List an array is copied into where a list is wanted; any other type as it is.
Type as_list(Type t) {
  if (t.kind == Type::Kind::List) t.n = -1;
  return t;
}
/// The most items an array holds: it lives where its variable is (in a compiled program, on
/// the stack of the function), so a large buffer is a List.
constexpr std::int64_t kMaxArray = 65536;
Type future_of(Type elem) {
  Type t = make(K::Future);
  t.elem = std::make_shared<Type>(std::move(elem));
  return t;
}
Type sized(K kind, int n) {
  Type t = make(kind);
  t.n = n;
  return t;
}
Type option_of(Type elem) {
  Type t = make(K::Option);
  t.elem = std::make_shared<Type>(std::move(elem));
  return t;
}
Type result_of(Type ok, Type err) {
  Type t = make(K::Result);
  t.elem = std::make_shared<Type>(std::move(ok));
  t.elem2 = std::make_shared<Type>(std::move(err));
  return t;
}
Type map_of(Type key, Type value) {
  Type t = make(K::Map);
  t.elem = std::make_shared<Type>(std::move(key));
  t.elem2 = std::make_shared<Type>(std::move(value));
  return t;
}
/// ParMap<K, V>, ParSet<T>, ParIndex<I, K, V> (a map's) and ParIndex<I, T> (a set's).
Type par_of(const char* name, Type first, std::optional<Type> second = std::nullopt, std::optional<Type> third = std::nullopt) {
  Type t = make(K::Par);
  t.name = name;
  t.elem = std::make_shared<Type>(std::move(first));
  if (second) t.elem2 = std::make_shared<Type>(std::move(*second));
  if (third) t.params.push_back(std::move(*third));
  return t;
}
/// Atomic<Int>, Atomic<U64>: `item` is what it holds.
Type atomic_of(Type item) {
  Type t = make(K::Atomic);
  t.elem = std::make_shared<Type>(std::move(item));
  return t;
}

/// Names the language keeps for the two built-in enums.
bool reserved_variant(const std::string& name) noexcept {
  return name == "Some" || name == "None" || name == "Ok" || name == "Err";
}

/// The range of a fixed-width integer type, for messages.
std::string range_text(const Type& t) {
  const int bits = t.bits();
  const uint128 one = 1;
  if (t.is_unsigned()) return "0 to " + u128_text(bits == 128 ? ~uint128{0} : (one << bits) - 1);
  return "-" + u128_text(one << (bits - 1)) + " to " + u128_text((one << (bits - 1)) - 1);
}

/// The built-in actor type of every indexed entity.
const char* const kEntityActor = "Entity";

enum class QState { Live, Measured, Moved, MaybeMeasured, MaybeMoved };

struct QInfo {
  QState whole = QState::Live;
  std::map<int, QState> elems;  ///< elements whose state differs from `whole`
  bool owned = true;            ///< false for borrowed parameters
};

QState join(QState a, QState b) noexcept {
  if (a == b) return a;
  if (a == QState::Moved || b == QState::Moved || a == QState::MaybeMoved || b == QState::MaybeMoved) {
    return QState::MaybeMoved;
  }
  return QState::MaybeMeasured;
}

struct Var {
  Type type;
  bool is_mutable = false;
  bool taken = false;  ///< a copy a `fn` took with it from the function around it
  QInfo q;
  Span span;
};

using Scopes = std::vector<std::map<std::string, Var>>;

const std::set<std::string>& space_keys() {
  static const std::set<std::string> keys = {"dim", "kappa", "model", "omega0", "M", "M_max", "ef_construction",
                                            "ef_search", "alpha", "gamma", "min_angle_deg", "prune_mode", "backfill",
                                            "seed", "max_level", "metric", "path_steps", "embedding", "channels", "memory"};
  return keys;
}

}  // namespace

struct Checker::Impl {
  ProgramInfo info;
  std::string quantum_backend = "statevector";

  // --- state of one check() call --------------------------------------------
  std::vector<Diagnostic>* diags = nullptr;
  int silent = 0;
  /// While the ways of a case written with `|` inside parentheses are checked: the problems
  /// reported already, so that a part the ways share is reported once.
  std::set<std::string>* once_in_case = nullptr;
  Scopes scopes;
  unsigned allowed = kAllEffects;   ///< effects of the body being checked
  std::string body_name = "the top level";
  std::string body_kind = "top";    ///< "top", "def", "handler", "gate"
  /// Actor types of the chunk being checked: a signature may name its own type or a later one.
  std::set<std::string> declaring_actors;
  Type ret_type = make(K::Unit);
  bool in_box = false;
  /// The one expression that may be a mutating built-in (append, pop, clear, erase) in the
  /// statement being checked: the statement itself, or the whole value it stores or returns.
  const Expr* mutator_ok = nullptr;
  /// The one expression that may be a call with an `inout` argument: the statement itself, the whole
  /// value it stores, returns, tests or matches - or what a `try` in that place looks into.
  const Expr* lend_ok = nullptr;
  std::string self_actor;
  /// Struct and enum names of the chunk being checked: a field may name its own type or a later one.
  std::set<std::string> declaring_structs;
  std::set<std::string> declaring_enums;
  /// Every constant of the program (kept between REPL chunks), and those whose value is being checked.
  std::map<std::string, const ConstDecl*> const_decls;
  /// Every constant of the program by its name, before the constants are checked: the length
  /// of an array in a struct or an enum, declared before them, may name one (`Array<Float, DIM>`).
  std::map<std::string, const ConstDecl*> early_consts;
  /// Functions with type parameters, by name: patterns that calls make ordinary functions from.
  std::map<std::string, const FuncDecl*> generics;
  std::map<std::string, Span> exported_;  ///< the names C and JavaScript call, each where it is exported
  /// Structs and enums with type parameters: patterns. One ordinary struct or enum is made
  /// from a pattern for each set of types it is used with, named as that use is written
  /// (`Pair<Int, String>`); the back ends see only those.
  std::map<std::string, const StructDecl*> generic_structs;
  std::map<std::string, const EnumDecl*> generic_enums;
  /// The program's traits: what a name that stands for a type may ask of its type.
  std::map<std::string, const TraitDecl*> traits;
  /// The keys of maps that are structs, enums, Options, Results or Lists, with where each is
  /// written: looked at once every type of the program is declared.
  std::vector<std::pair<Type, Span>> pending_keys;
  // Method calls whose receiver has no type: what the receiver's own error says is what is
  // reported, not a function of the same name that some other type has.
  std::set<const Expr*> lost_receivers;
  /// What over_range took out of the tree: kept until the check ends, so that no other
  /// expression is made where one of them was.
  std::vector<std::shared_ptr<const Expr>> retired;
  /// While the body of a pattern is checked where it is written (see check_pattern): each name
  /// that stands for a type, with the traits it asks for. In that check's own copy of the
  /// checker each is a struct with no fields, so a value of it is copied, compared with `==`,
  /// printed and kept in a collection, and does what its traits name and nothing else.
  std::map<std::string, std::vector<std::string>> standins;
  /// Set while that check runs: what it reports is not reported again from a function made
  /// from the pattern (see error).
  bool once = false;
  struct MadeType {
    std::string pattern;
    std::vector<Type> args;
  };
  std::map<std::string, MadeType> made_types;  ///< `Pair<Int, String>` -> `Pair` and [Int, String]
  /// The call whose result goes to a place of a known type, and that type: read by
  /// `instantiate` when it is asked for that very call.
  /// The names that are not known in every file of the program (see ModuleNames).
  std::shared_ptr<const ModuleNames> names;
  const Expr* wanted_for = nullptr;
  Type wanted;
  std::vector<std::string> made_structs_now;   ///< the structs made in this run: checked for a value that never ends
  /// The functions made from patterns during this check whose bodies are still to be checked.
  std::vector<std::unique_ptr<FuncDecl>>* fresh = nullptr;
  /// While the body of such a function is checked: its name, added to what is reported there.
  std::string instance_note;
  std::set<std::string> instance_reports;  ///< one report per place and code, however many types a pattern is used with
  int instances_made = 0;
  /// What a parameter of type `Fn(...)` stands for in one function made from a pattern: the
  /// function to call, and the variables that go with every call of it (what a `fn` written
  /// in place reads or changes of the function around it; whether one is lent or copied is
  /// in the function's own signature: see lends_extra).
  struct FnValue {
    std::string target;
    std::vector<std::string> extras;
  };
  std::map<std::string, std::map<std::string, FnValue>> fn_bindings;  ///< by the name of the function made
  std::map<std::string, FnValue> fn_now;                              ///< those of the function being checked
  std::map<std::string, std::set<std::string>> taken_by;              ///< the variables each `fn` took a copy of
  /// For each function made: the made function whose body asked for it ("" for the
  /// program's own code), and where.
  std::map<std::string, std::pair<std::string, Span>> made_for;
  std::string instance_name;  ///< the made function whose body is being checked
  int lambdas_made = 0;
  unsigned needed_now = kPure;  ///< the effects asked for since it was last cleared (see effects_of)
  std::set<std::string> consts_in_work;
  /// One entry per loop being checked: the qubit states at each `break` and `continue` inside it.
  std::vector<std::vector<Scopes>> loop_exits;

  // --- diagnostics --------------------------------------------------------------
  void error(Span span, std::string code, std::string message, std::string hint = {}) {
    if (silent > 0) return;
    const std::string key = std::to_string(span.file) + ":" + std::to_string(span.line) + ":" + std::to_string(span.col) + ":" + code;
    if (once_in_case != nullptr && !once_in_case->insert(key + ":" + message).second) return;
    if (!instance_note.empty()) {
      if (!instance_reports.insert(key).second) return;
      if (message.find(instance_note) == std::string::npos) message += " (in " + instance_note + ")";
    } else if (once) {
      instance_reports.insert(key);
    }
    // A `fn` written in place has a number in its made name; a reader sees `fn`.
    for (std::size_t at = message.find("fn#"); at != std::string::npos; at = message.find("fn#", at + 2)) {
      std::size_t end = at + 3;
      while (end < message.size() && message[end] >= '0' && message[end] <= '9') ++end;
      message.erase(at + 2, end - at - 2);
    }
    // A name that is not known in every file carries its file (`area$2`); a reader sees `area`.
    if (message.find('$') != std::string::npos) message = plain_name(message);
    if (hint.find('$') != std::string::npos) hint = plain_name(hint);
    Diagnostic d;
    d.code = std::move(code);
    d.message = std::move(message);
    d.span = span;
    d.hint = std::move(hint);
    diags->push_back(std::move(d));
    // A mistake inside a function made from a pattern: the place in the program's own code
    // that asked for it, however many made functions lie between.
    if (instance_note.empty() || instance_name.empty()) return;
    std::string root = instance_name;
    for (int depth = 0; depth < 64; ++depth) {
      const auto up = made_for.find(root);
      if (up == made_for.end() || up->second.first.empty()) break;
      root = up->second.first;
    }
    const auto asked = made_for.find(root);
    if (asked == made_for.end() || root.rfind("fn#", 0) == 0) return;  // a `fn` of the program's own: the mistake is at its line
    Diagnostic note;
    note.severity = Diagnostic::Severity::Note;
    note.code = diags->back().code;
    note.message = "`" + (root.size() > 80 ? root.substr(0, 60) + "..." : root) + "` is made for this call";
    for (std::size_t at = note.message.find("fn#"); at != std::string::npos; at = note.message.find("fn#", at + 2)) {
      std::size_t end = at + 3;
      while (end < note.message.size() && note.message[end] >= '0' && note.message[end] <= '9') ++end;
      note.message.erase(at + 2, end - at - 2);
    }
    note.span = asked->second.second;
    diags->push_back(std::move(note));
  }

  // --- scopes -------------------------------------------------------------------
  Var* find(const std::string& name) {
    for (auto it = scopes.rbegin(); it != scopes.rend(); ++it) {
      const auto found = it->find(name);
      if (found != it->end()) return &found->second;
    }
    return nullptr;
  }

  /// What a plain name written in `file` names in the program: the file's own declaration
  /// when it has one by that name that the other files do not know (a `private` one, or
  /// one of a file that is only imported by name), otherwise the name itself.
  std::string seen_as(const std::string& name, int file) const {
    if (!names) return name;
    const auto mine = names->own.find(file);
    if (mine == names->own.end()) return name;
    const auto found = mine->second.find(name);
    return found == mine->second.end() ? name : found->second;
  }
  /// For `shapes.name` that the file `shapes` stands for does not offer: what to say about it.
  /// Empty when `name` is not written through an imported file's name.
  std::string module_hint(const std::string& name, int file) const {
    const std::size_t dot = name.find('.');
    if (dot == std::string::npos || !names_module(name.substr(0, dot), file)) return {};
    return "the file `" + name.substr(0, dot) + "` stands for offers no `" + name.substr(dot + 1) +
           "`: a `private` declaration is known in its own file only";
  }
  /// Whether `name` is what an imported file is reached by in `file` (`import "..." as name;`).
  bool names_module(const std::string& name, int file) const {
    if (!names) return false;
    const auto mine = names->aliases.find(file);
    return mine != names->aliases.end() && mine->second.count(name) != 0;
  }

  void declare(const std::string& written, Var var, Span span) {
    if (scopes.back().count(written) != 0) {
      error(span, "E0305", "`" + written + "` is already declared in this scope");
    }
    const std::string name = seen_as(written, span.file);
    if (names_module(written, span.file)) {
      error(span, "E0305", "`" + written + "` is the name an imported file is reached by here");
    }
    if (info.spaces.count(name) != 0 || info.actors.count(name) != 0) {
      error(span, "E0305", "`" + name + "` is already the name of a space or an actor");
    }
    if (info.variants.count(name) != 0 || info.structs.count(name) != 0 || info.enums.count(name) != 0 || is_pattern_type(name)) {
      error(span, "E0305", "`" + name + "` is already the name of a struct, an enum or a variant");
    }
    if (const_decls.count(name) != 0) error(span, "E0305", "`" + name + "` is already the name of a constant");
    if (written == "pi" || written == "self" || reserved_variant(written)) error(span, "E0305", "`" + written + "` is a reserved name");
    var.span = span;
    scopes.back()[written] = std::move(var);
  }

  static void join_scopes(Scopes& into, const Scopes& other) {
    for (std::size_t i = 0; i < into.size() && i < other.size(); ++i) {
      for (auto& [name, var] : into[i]) {
        const auto found = other[i].find(name);
        if (found == other[i].end()) continue;
        const QInfo& b = found->second.q;
        QInfo& a = var.q;
        std::set<int> indices;
        for (const auto& [index, state] : a.elems) indices.insert(index);
        for (const auto& [index, state] : b.elems) indices.insert(index);
        for (const int index : indices) {
          const QState sa = a.elems.count(index) != 0 ? a.elems[index] : a.whole;
          const auto bi = b.elems.find(index);
          const QState sb = bi != b.elems.end() ? bi->second : b.whole;
          a.elems[index] = join(sa, sb);
        }
        a.whole = join(a.whole, b.whole);
      }
    }
  }

  // --- types ---------------------------------------------------------------------
  Type resolve(const TypeRef& ref) {
    // The types written by a name alone. Kept as a plain table: a `std::map` built from a list
    // of pairs leaves lines that no run marks as run.
    static constexpr std::pair<std::string_view, K> simple[] = {
        {"Unit", K::Unit},   {"Bool", K::Bool},         {"Int", K::Int},         {"Float", K::Float},
        {"String", K::String}, {"Angle", K::Angle},     {"Duration", K::Duration}, {"Stretch", K::Stretch},
        {"Vec", K::Vec},     {"Qubit", K::Qubit},       {"CBit", K::CBit},       {"Any", K::Any},
        {"U8", K::U8},       {"U16", K::U16},           {"U32", K::U32},         {"U64", K::U64},
        {"I8", K::I8},       {"I16", K::I16},           {"I32", K::I32},         {"I64", K::Int},
        {"F32", K::F32},     {"F64", K::Float},         {"File", K::File},       {"U128", K::U128},
        {"I128", K::I128}};
    if (ref.is_fn) {  // the type of a function kept as a value
      Type fn = make(K::Fn);
      fn.effects = ref.fn_effects;
      bool known = true;
      for (const TypeRef& p : ref.fn_params) {
        Type takes = resolve(p);
        if (takes.kind == K::Error) {
          known = false;
        } else if (affine(takes) || !stands_for(takes) || takes.kind == K::File) {
          error(p.span, "E0323", "a function kept as a value cannot take a " + takes.str(),
                affine(takes) ? "a qubit is lent to a function that is called by its name" : "");
          known = false;
        }
        fn.params.push_back(std::move(takes));
      }
      if (ref.elem) {
        Type gives = resolve(*ref.elem);
        if (gives.kind == K::Error) {
          known = false;
        } else if (gives.kind != K::Unit) {
          if (affine(gives) || !stands_for(gives)) {
            error(ref.elem->span, "E0323", "a function kept as a value cannot give a " + gives.str());
            known = false;
          }
          fn.elem = std::make_shared<Type>(std::move(gives));
        }
      }
      return known ? fn : make(K::Error);
    }
    if (const auto g = generic_structs.find(ref.name); g != generic_structs.end()) return use_pattern(ref, g->second->type_params, true);
    if (const auto g = generic_enums.find(ref.name); g != generic_enums.end()) return use_pattern(ref, g->second->type_params, false);
    if (ref.name == "ParMap" || ref.name == "ParSet" || ref.name == "ParIndex") return resolve_par(ref);
    if (!ref.args.empty()) {  // `Fact<Int>` where `Fact` has no type parameters
      TypeRef plain = ref;
      plain.args.clear();
      if (resolve(plain).kind != K::Error) {
        error(ref.span, "E0302", "`" + ref.name + "` has no type parameters", "write `" + ref.name + "` alone");
      }
      return make(K::Error);
    }
    if (const std::optional<K> kind = kind_named(simple, ref.name)) return make(*kind);
    if (ref.name == "Bytes") return list_of(make(K::U8));
    if (ref.name == "Array") {
      if (!ref.elem || (ref.n < 0 && ref.arg.empty())) {
        error(ref.span, "E0302", "`Array` needs the type of its items and how many it holds, as in `Array<Float, 4>`");
        return make(K::Error);
      }
      Type item = resolve(*ref.elem);
      if (affine(item)) error(ref.elem->span, "E0506", "a qubit cannot be put in an array; use a register (qreg)");
      std::int64_t count = ref.n;
      if (!ref.arg.empty()) {
        const std::optional<std::int64_t> named = constant_count(ref.arg, ref.span);
        if (!named) return make(K::Error);
        count = *named;
      }
      if (!array_length(count, ref.span)) return make(K::Error);
      return array_of(std::move(item), static_cast<int>(count));
    }
    if (ref.name == "Atomic") {
      if (!ref.elem) {
        error(ref.span, "E0302", "`Atomic` needs the integer it holds: `Atomic<Int>` or `Atomic<U64>`");
        return make(K::Error);
      }
      Type item = resolve(*ref.elem);
      if (item.kind == K::Error) return make(K::Error);
      if (item.kind != K::Int && item.kind != K::U64) {
        error(ref.elem->span, "E0302", "an Atomic holds an Int or a U64, not a " + item.str(),
              "keep a wider value in an actor, or count in an `Atomic<Int>`");
        return make(K::Error);
      }
      return atomic_of(std::move(item));
    }
    if (ref.name == "Option") {
      if (!ref.elem) error(ref.span, "E0302", "`Option` needs the type it may hold, as in `Option<Int>`");
      Type inner = ref.elem ? resolve(*ref.elem) : make(K::Error);
      if (!data(inner)) error(ref.elem->span, "E0302", "an Option cannot hold a " + inner.str());
      return option_of(std::move(inner));
    }
    if (ref.name == "Result") {
      if (!ref.elem || !ref.elem2) {
        error(ref.span, "E0302", "`Result` needs its two types, as in `Result<Int, String>`");
        return make(K::Error);
      }
      Type ok = resolve(*ref.elem);
      Type err = resolve(*ref.elem2);
      if (!data(ok) && ok.kind != K::Unit && ok.kind != K::File) error(ref.elem->span, "E0302", "a Result cannot hold a " + ok.str());
      if (!data(err)) error(ref.elem2->span, "E0302", "the error of a Result cannot be a " + err.str());
      return result_of(std::move(ok), std::move(err));
    }
    if (ref.name == "Map") {
      if (!ref.elem || !ref.elem2) {
        error(ref.span, "E0302", "`Map` needs its key and value types, as in `Map<String, Int>`");
        return make(K::Error);
      }
      Type key = resolve(*ref.elem);
      check_key(key, ref.elem->span);
      Type held = resolve(*ref.elem2);
      if (!data(held)) error(ref.elem2->span, "E0302", "a map cannot hold a " + held.str());
      return map_of(std::move(key), std::move(held));
    }
    if (info.structs.count(ref.name) != 0 || declaring_structs.count(ref.name) != 0) return make(K::Struct, ref.name);
    if (info.enums.count(ref.name) != 0 || declaring_enums.count(ref.name) != 0) return make(K::Enum, ref.name);
    if (ref.name == "QReg" || ref.name == "CReg") {
      if (ref.n < 0) {
        error(ref.span, "E0302", "`" + ref.name + "` needs its size, as in `" + ref.name + "<3>`");
      }
      return sized(ref.name == "QReg" ? K::QReg : K::CReg, ref.n);
    }
    if (ref.name == "Point" || ref.name == "Hit" || ref.name == "Route") {
      if (info.spaces.count(ref.arg) == 0) {
        error(ref.span, "E0300", "`" + ref.name + "<" + ref.arg + ">` names no declared space",
              "declare it first: `space " + (ref.arg.empty() ? std::string("S") : ref.arg) + " { dim: 3 }`");
        return make(K::Error);
      }
      return make(ref.name == "Point" ? K::Point : ref.name == "Hit" ? K::Hit : K::Route, ref.arg);
    }
    if (ref.name == "Actor") {
      if (info.actors.count(ref.arg) == 0 && declaring_actors.count(ref.arg) == 0 && ref.arg != kEntityActor) {
        error(ref.span, "E0701", "`Actor<" + ref.arg + ">` names no declared actor type");
        return make(K::Error);
      }
      return make(K::Actor, ref.arg);
    }
    if (ref.name == "List" || ref.name == "Future") {
      Type elem = ref.elem ? resolve(*ref.elem) : make(K::Any);
      return ref.name == "List" ? list_of(std::move(elem)) : future_of(std::move(elem));
    }
    if (const std::string hint = module_hint(ref.name, ref.span.file); !hint.empty()) {
      error(ref.span, "E0300", "`" + ref.name + "` is not a type", hint);
      return make(K::Error);
    }
    error(ref.span, "E0300", "`" + ref.name + "` is not a type",
          "the types are Int, Float, F32, Bool, String, Unit, U8, U16, U32, U64, U128, I8, I16, I32, I128, Bytes, List<T>, Map<K, V>, "
          "Option<T>, Result<T, E>, the structs and enums of the program, Angle, Duration, Stretch, Vec, Point<S>, "
          "Hit<S>, Route<S>, Qubit, QReg<N>, CBit, CReg<N>, Actor<A>, Future<T> and File");
    return make(K::Error);
  }

  /// How many items an array of this length holds, if it may: 0 to kMaxArray.
  bool array_length(std::int64_t count, Span span) {
    if (count < 0 || count > kMaxArray) {
      error(span, "E0302", "an array holds 0 to " + std::to_string(kMaxArray) + " items, not " + std::to_string(count),
            count < 0 ? "" : "an array lives where its variable is; a large buffer is a List");
      return false;
    }
    return true;
  }
  /// The value of a whole number known before the program runs: a literal, a constant, or
  /// operators on them. Empty when it is not one (or a division by zero).
  std::optional<std::int64_t> count_of(const Expr& e, int depth = 0) {
    static const std::set<std::string> conversions = {"u8", "u16", "u32", "u64", "i8", "i16", "i32", "int"};
    if (depth > 64) return std::nullopt;
    switch (e.kind) {
      case Expr::Kind::Int:
        if (e.high != 0) return std::nullopt;
        return e.integer;
      case Expr::Kind::Ident: {
        if (find(e.text) != nullptr) return std::nullopt;
        const ConstDecl* decl = whole_constant(e.text);
        if (decl == nullptr) return std::nullopt;
        return count_of(*decl->init, depth + 1);
      }
      case Expr::Kind::Unary: {
        const auto x = count_of(*e.args[0], depth + 1);
        if (!x || e.text != "-") return std::nullopt;
        return static_cast<std::int64_t>(0 - static_cast<std::uint64_t>(*x));
      }
      case Expr::Kind::Call:
        if (e.args.size() != 1 || conversions.count(e.text) == 0 || info.funcs.count(e.text) != 0) return std::nullopt;
        return count_of(*e.args[0], depth + 1);
      case Expr::Kind::Binary: {
        const auto a = count_of(*e.args[0], depth + 1);
        const auto b = count_of(*e.args[1], depth + 1);
        if (!a || !b) return std::nullopt;
        const auto ua = static_cast<std::uint64_t>(*a);
        const auto ub = static_cast<std::uint64_t>(*b);
        if (e.text == "+") return static_cast<std::int64_t>(ua + ub);
        if (e.text == "-") return static_cast<std::int64_t>(ua - ub);
        if (e.text == "*") return static_cast<std::int64_t>(ua * ub);
        if ((e.text == "/" || e.text == "%") && (*b == 0 || (*b == -1 && *a == INT64_MIN))) return std::nullopt;
        if (e.text == "/") return *a / *b;
        if (e.text == "%") return *a % *b;
        if (e.text == "<<" && *b >= 0 && *b < 64) return static_cast<std::int64_t>(ua << *b);
        if (e.text == ">>" && *b >= 0 && *b < 64) return *a >> *b;
        if (e.text == "&") return static_cast<std::int64_t>(ua & ub);
        if (e.text == "|") return static_cast<std::int64_t>(ua | ub);
        if (e.text == "^") return static_cast<std::int64_t>(ua ^ ub);
        return std::nullopt;
      }
      default: return std::nullopt;
    }
  }
  /// The constant `name` when it is a whole number. Before the constants are checked (a struct
  /// or an enum is declared first) its declared type says so, or a value written with no type.
  const ConstDecl* whole_constant(const std::string& name) {
    if (const auto decl = const_decls.find(name); decl != const_decls.end()) return const_type(name).integral() ? decl->second : nullptr;
    const auto early = early_consts.find(name);
    if (early == early_consts.end()) return nullptr;
    static const std::set<std::string> whole = {"Int", "I8", "I16", "I32", "I64", "U8", "U16", "U32", "U64"};
    const TypeRef& declared = early->second->type;
    return declared.empty() || (whole.count(declared.name) != 0 && !declared.elem) ? early->second : nullptr;
  }
  /// The length an array type names with a constant: `Array<Float, BLADES>`.
  std::optional<std::int64_t> constant_count(const std::string& name, Span span) {
    if (const_decls.count(name) == 0 && early_consts.count(name) == 0) {
      error(span, "E0302", "`" + name + "` is not a constant: the length of an array is a whole number or a constant");
      return std::nullopt;
    }
    const ConstDecl* decl = whole_constant(name);
    if (decl == nullptr) {
      const Type t = const_decls.count(name) != 0 ? const_type(name) : make(K::Any);
      if (t.kind != K::Error) error(span, "E0302", "the length of an array is a whole number, and the constant `" + name + "` is not one");
      return std::nullopt;
    }
    const std::optional<std::int64_t> count = count_of(*decl->init);
    if (!count) error(span, "E0302", "the constant `" + name + "` is not a whole number that the length of an array can be");
    return count;
  }

  /// N of `[x; N]`: a whole number known before the program runs, 0 to kMaxArray.
  std::optional<std::int64_t> repeat_count(const Expr& e) {
    const Expr& n = *e.args[1];
    const Type t = check_expr(n);
    if (!t.integral() && t.kind != K::Error) {
      error(n.span, "E0302", "how many copies `[x; N]` makes is a whole number, found " + t.str());
      return std::nullopt;
    }
    const std::optional<std::int64_t> count = count_of(n);
    if (!count) {
      if (t.kind != K::Error) {
        error(n.span, "E0302", "the length of an array is known before the program runs: a whole number or a constant",
              "a list of a length worked out when the program runs is built with `append`");
      }
      return std::nullopt;
    }
    if (!array_length(*count, n.span)) return std::nullopt;
    info.repeat_counts[&e] = *count;
    return count;
  }

  /// An index of an array known before the program runs is inside it (E0328).
  void array_index(const Type& base, const Expr& index) {
    if (base.kind != K::List || base.n < 0) return;
    const std::optional<std::int64_t> at = count_of(index);
    if (at && (*at < 0 || *at >= base.n)) {
      error(index.span, "E0328",
            "index " + std::to_string(*at) + " is outside the " + base.str() +
                (base.n == 0 ? " (it holds nothing)" : " (0 to " + std::to_string(base.n - 1) + ")"));
    }
  }

  bool is_pattern_type(const std::string& name) const { return generic_structs.count(name) != 0 || generic_enums.count(name) != 0; }

  /// `Pair<Int, String>` where `Pair` is a struct or an enum with type parameters: the struct
  /// or enum made from it for these types.
  Type use_pattern(const TypeRef& ref, const std::vector<std::string>& names, bool is_struct) {
    if (ref.args.size() != names.size()) {
      std::string example = ref.name;
      for (std::size_t i = 0; i < names.size(); ++i) example += (i == 0 ? "<" : ", ") + names[i];
      error(ref.span, "E0302",
            "`" + ref.name + "` is used with " + std::to_string(names.size()) + (names.size() == 1 ? " type" : " types") + ", as in `" +
                example + ">`" + (ref.args.empty() ? std::string() : ", found " + std::to_string(ref.args.size())));
      return make(K::Error);
    }
    std::vector<Type> args;
    bool ok = true;
    for (const TypeRef& a : ref.args) {
      Type t = resolve(a);
      if (t.kind == K::Error) {
        ok = false;
      } else if (!data(t) || !stands_for(t)) {
        error(a.span, "E0302", "`" + ref.name + "` cannot be used with a " + t.str(),
              affine(t) ? "a qubit lives in the quantum executor; a struct and an enum hold classical data" : "");
        ok = false;
      }
      args.push_back(std::move(t));
    }
    return ok ? made_type(ref.name, args, ref.span, is_struct) : make(K::Error);
  }

  /// The struct or enum made from the pattern `pattern` for `args`: declared the first time it is asked for.
  Type made_type(const std::string& pattern, const std::vector<Type>& args, Span span, bool is_struct) {
    std::string name = pattern;
    for (std::size_t i = 0; i < args.size(); ++i) name += (i == 0 ? "<" : ", ") + args[i].str();
    name += ">";
    const K kind = is_struct ? K::Struct : K::Enum;
    if (info.structs.count(name) != 0 || info.enums.count(name) != 0 || declaring_structs.count(name) != 0 ||
        declaring_enums.count(name) != 0) {
      return make(kind, name);
    }
    if (++instances_made > 2000 || name.size() > 1024) {
      error(span, "E0322", "`" + pattern + "` is used with types that keep growing, or with more than 2000 sets of types",
            "a type that holds itself with a larger type each time would never be finished");
      return make(K::Error);
    }
    const std::vector<std::string>& names = is_struct ? generic_structs.at(pattern)->type_params : generic_enums.at(pattern)->type_params;
    std::map<std::string, Type> bound;
    for (std::size_t i = 0; i < names.size(); ++i) bound[names[i]] = args[i];
    if (!meets_bounds(pattern, names, is_struct ? generic_structs.at(pattern)->type_bounds : generic_enums.at(pattern)->type_bounds, bound,
                      span)) {
      return make(K::Error);
    }
    made_types[name] = MadeType{pattern, args};
    const std::string saved_note = instance_note;
    instance_note = "`" + (name.size() > 80 ? name.substr(0, 60) + "..." : name) + "`";
    if (is_struct) {
      declaring_structs.insert(name);
      declare_struct(*generic_structs.at(pattern), name, &bound);
      made_structs_now.push_back(name);
    } else {
      declaring_enums.insert(name);
      declare_enum(*generic_enums.at(pattern), name, &bound);
    }
    instance_note = saved_note;
    return make(kind, name);
  }

  /// Can a value of type `from` be used where `to` is expected?
  static bool fits(const Type& from, const Type& to) {
    if (from.kind == K::Int && to.kind == K::Float) return true;
    // An array goes where a list is taken as a copy of its items.
    if (from.kind == K::List && from.n >= 0 && ((to.kind == K::List && to.n < 0) || to.kind == K::Vec)) return same_shape(as_list(from), to);
    return same_shape(from, to);
  }

  /// As `fits` without the Int -> Float conversion: what holds inside a list
  /// or a future, whose items are not converted one by one. A Vec and a
  /// List<Float> are one thing.
  static bool same_shape(const Type& from, const Type& to) {
    if (from.kind == K::Error || to.kind == K::Error || to.kind == K::Any || from.kind == K::Any) return true;
    const bool container = from.kind == K::List || from.kind == K::Future || from.kind == K::Option ||
                           from.kind == K::Result || from.kind == K::Map;
    if (container && to.kind == from.kind) {
      if (from.kind == K::List && from.n != to.n) return false;
      return (!from.elem || !to.elem || same_shape(*from.elem, *to.elem)) &&
             (!from.elem2 || !to.elem2 || same_shape(*from.elem2, *to.elem2));
    }
    // A function fits where one that may do more is taken: same values in, same value out.
    if (from.kind == K::Fn && to.kind == K::Fn) {
      Type as = from;
      as.effects = to.effects;
      return (from.effects & ~to.effects) == 0 && as == to;
    }
    if (from.kind == K::Vec && to.kind == K::List) return !to.elem || same_shape(make(K::Float), *to.elem);
    if (from.kind == K::List && to.kind == K::Vec) return !from.elem || same_shape(*from.elem, make(K::Float));
    return from == to;
  }

  static bool concrete(const Type& t) {
    if (t.kind == K::Any || t.kind == K::Error) return false;
    for (const Type& p : t.params) {
      if (!concrete(p)) return false;
    }
    return (!t.elem || concrete(*t.elem)) && (!t.elem2 || concrete(*t.elem2));
  }

  /// May a struct field, a variant, an Option, a Result or a Map hold a value of this type?
  /// Plain data only: what a snapshot can keep and a message can carry.
  /// What a map's key may be, in the words of an error.
  static constexpr const char* kKeyKinds =
      "an integer, a String or a Bool, or a struct, an enum, an Option, a Result or a List made of them";
  static bool composite_key(const Type& t) {
    return t.kind == K::Struct || t.kind == K::Enum || t.kind == K::Option || t.kind == K::Result || t.kind == K::List;
  }
  /// Can `t` be a map's key? A key is hashed and compared part by part, so it is made of
  /// integers, Strings and Bools, all the way down. When it cannot, `why` says which part
  /// keeps it from being one ("a Float: the field `level` of `Reading`").
  bool key_parts(const Type& t, std::set<std::string>& seen, std::string& why, const std::string& where) const {
    const auto refuse = [&why, &where](const Type& part) {
      why = (part.kind == K::Fn ? std::string("a function") : (part.kind == K::F32 ? "an " : "a ") + part.str()) + where;
      return false;
    };
    if (t.integral() || t.kind == K::String || t.kind == K::Bool || t.kind == K::Error) return true;
    switch (t.kind) {
      case K::List:
      case K::Option:
        return !t.elem || key_parts(*t.elem, seen, why, where);
      case K::Result: return (!t.elem || key_parts(*t.elem, seen, why, where)) && (!t.elem2 || key_parts(*t.elem2, seen, why, where));
      case K::Struct: {
        if (standin_of(t) != nullptr || !seen.insert(t.name).second) return true;
        const auto found = info.structs.find(t.name);
        if (found == info.structs.end()) return true;
        for (const auto& [field, type] : found->second.fields) {
          if (!key_parts(type, seen, why, ": the field `" + field + "` of `" + t.name + "`")) return false;
        }
        return true;
      }
      case K::Enum: {
        if (!seen.insert(t.name).second) return true;
        const auto found = info.enums.find(t.name);
        if (found == info.enums.end()) return true;
        for (const VariantInfo& v : found->second.variants) {
          for (const Type& type : v.fields) {
            if (!key_parts(type, seen, why, ": what `" + v.name + "` of `" + t.name + "` holds")) return false;
          }
        }
        return true;
      }
      default: return refuse(t);
    }
  }

  static bool data(const Type& t) {
    switch (t.kind) {
      case K::Qubit:
      case K::QReg:
      case K::Future:
      case K::Space:
      case K::Stretch:
      case K::Route:
      case K::File:
      case K::Unit: return false;
      case K::Fn: return true;  // a function is held whatever it takes and gives; it does not travel (see travels)
      default: return (!t.elem || data(*t.elem)) && (!t.elem2 || data(*t.elem2));
    }
  }

  static bool sendable(const Type& t) {
    switch (t.kind) {
      case K::Qubit:
      case K::QReg:
      case K::Future:
      case K::Space:
      case K::File:
      case K::Fn:
      case K::Stretch: return false;
      case K::List:
      case K::Option:
      case K::Result:
      case K::Map: return (!t.elem || sendable(*t.elem)) && (!t.elem2 || sendable(*t.elem2));
      default: return true;
    }
  }
  /// Does a value of this type hold a function somewhere inside - in a list, a map, a field
  /// of a struct, a variant? Such a value stays where it is: it is not sent, not kept as an
  /// actor's state, not packed, and not compared.
  bool holds_fn(const Type& t) const {
    std::set<std::string> seen;
    return holds(t, K::Fn, seen);
  }
  /// Does a value of this type hold an Atomic somewhere inside? The cell of an Atomic is
  /// shared by every copy of the value, so such a value is not kept as an actor's state
  /// (written to snapshots), not packed and not compared; it may travel in a message, and the
  /// actor that receives it shares the cell.
  bool holds_atomic(const Type& t) const {
    std::set<std::string> seen;
    return holds(t, K::Atomic, seen);
  }
  // --- ParMap, ParSet and ParIndex --------------------------------------------------------------
  /// The operations of the lock-free ordered map and set: methods, settled as `ParMap.put` and
  /// the like (settle_call), and checked by par_call.
  static bool is_par_op(const std::string& name) {
    static const std::set<std::string> ops = {"put",       "put_new",        "add",          "remove",           "get",       "has",
                                              "size",      "first",          "last",         "first_key",        "last_key",  "pop_first",
                                              "pop_last",  "walk",           "walk_back",    "walk_from",        "walk_back_from",
                                              "walk_between", "walk_back_between", "within", "keys_from",        "values_from",
                                              "index",     "index_z"};
    return ops.count(name) != 0;
  }
  /// Can values of `t` be the key of an order: numbers (Floats too), Strings, Bools, and lists,
  /// Options, Results, structs and enums made of them?
  bool orderable(const Type& t) const {
    std::set<std::string> seen;
    return orderable(t, seen);
  }
  bool orderable(const Type& t, std::set<std::string>& seen) const {
    if (t.integral() || t.floating() || t.kind == K::String || t.kind == K::Bool || t.kind == K::Vec || t.kind == K::Error ||
        standin_of(t) != nullptr) {
      return true;
    }
    switch (t.kind) {
      case K::List:
      case K::Option: return t.elem && orderable(*t.elem, seen);
      case K::Result: return t.elem && t.elem2 && (t.elem->kind == K::Unit || orderable(*t.elem, seen)) && orderable(*t.elem2, seen);
      case K::Struct: {
        if (!seen.insert(t.name).second) return true;
        const auto st = info.structs.find(t.name);
        if (st == info.structs.end()) return false;
        for (const auto& field : st->second.fields) {
          if (!orderable(field.second, seen)) return false;
        }
        return true;
      }
      case K::Enum: {
        if (!seen.insert(t.name).second) return true;
        const auto en = info.enums.find(t.name);
        if (en == info.enums.end()) return false;
        for (const VariantInfo& v : en->second.variants) {
          for (const Type& held : v.fields) {
            if (!orderable(held, seen)) return false;
          }
        }
        return true;
      }
      default: return false;
    }
  }
  bool check_order_key(const Type& t, Span span) {
    if (orderable(t)) return true;
    error(span, "E0302",
          "the key of a ParMap, a ParSet or an index is ordered: a number (a Float too), a String, a Bool, or a list, an Option, "
          "a Result, a struct or an enum made of them; not " + t.str(),
          holds_fn(t) || holds_atomic(t) || holds_par(t) ? "order the entries by a part of them that is such a value: `s.index(fn(x) => x.name)`" : "");
    return false;
  }
  /// A point: a struct of 1 to 16 numbers (integers of at most 64 bits, Floats, F32s), or
  /// (`alone`) one such number.
  bool point_type(const Type& t, bool alone) const {
    const auto coordinate = [](const Type& c) { return (c.integral() && !c.wide()) || c.floating(); };
    if (t.kind == K::Error || standin_of(t) != nullptr) return true;
    if (alone && coordinate(t)) return true;
    if (t.kind != K::Struct) return false;
    const auto st = info.structs.find(t.name);
    if (st == info.structs.end() || st->second.fields.empty() || st->second.fields.size() > 16) return false;
    for (const auto& field : st->second.fields) {
      if (!coordinate(field.second)) return false;
    }
    return true;
  }
  /// `ParMap<K, V>`, `ParSet<T>`, `ParIndex<I, T>` (of a set) and `ParIndex<I, K, V>` (of a map).
  Type resolve_par(const TypeRef& ref) {
    const bool set = ref.name == "ParSet";
    const bool map = ref.name == "ParMap";
    const std::size_t n = ref.args.size();
    if ((set && n != 1) || (map && n != 2) || (!set && !map && n != 2 && n != 3)) {
      error(ref.span, "E0302",
            "`" + ref.name + "` needs " +
                (set   ? std::string("the type of its values, as in `ParSet<Int>`")
                 : map ? std::string("its key and value types, as in `ParMap<String, Int>`")
                       : std::string("the key of its order and what it orders: `ParIndex<Int, T>` for a set of T, `ParIndex<Int, K, V>` for a map")));
      return make(K::Error);
    }
    std::vector<Type> parts;
    for (const TypeRef& a : ref.args) {
      parts.push_back(resolve(a));
      if (parts.back().kind == K::Error) return make(K::Error);
    }
    if (!check_order_key(parts[0], ref.args[0].span)) return make(K::Error);
    if (!set && !map && !check_order_key(parts[1], ref.args[1].span)) return make(K::Error);
    const std::size_t value = map ? 1 : n == 3 ? 2 : 0;
    if (value != 0 && (!data(parts[value]) || affine(parts[value]))) {
      error(ref.args[value].span, "E0302", "a ParMap cannot hold a " + parts[value].str());
      return make(K::Error);
    }
    if (set) return par_of("ParSet", parts[0]);
    if (map) return par_of("ParMap", parts[0], parts[1]);
    return n == 3 ? par_of("ParIndex", parts[0], parts[1], parts[2]) : par_of("ParIndex", parts[0], parts[1]);
  }

  /// `m.put(k, v)`, `s.walk(f)`, `ix.pop_first()`, ...: what each operation takes and gives.
  /// The key of the order is `ord` (a map's key, a set's value, an index's key); an entry is
  /// told by `ident` (a map's key, a set's value) and holds `val` (a map's value, a set's
  /// value). A walk hands a map's entries to `Fn(K, V) -> Bool` and a set's to `Fn(T) -> Bool`.
  Type par_call(const Expr& e, const std::string& op) {
    const auto arg = [&e](std::size_t i) -> const Expr& { return *e.args[i]; };
    const auto check_rest = [&]() {
      for (std::size_t i = 1; i < e.args.size(); ++i) check_expr(arg(i));
    };
    // Only settle_call names these calls, and only for a receiver whose type is a ParMap, a
    // ParSet or a ParIndex (par_of always gives one what it holds): the receiver is there.
    const Type self = check_expr(arg(0));
    const bool is_map = self.name == "ParMap";
    const bool is_set = self.name == "ParSet";
    const bool is_index = !is_map && !is_set;
    const bool mapish = is_map || (is_index && !self.params.empty());
    const Type ord = *self.elem;
    const Type ident = is_index ? (self.elem2 ? *self.elem2 : make(K::Error)) : ord;
    const Type val = is_map ? (self.elem2 ? *self.elem2 : make(K::Error)) : mapish ? self.params[0] : ident;
    const std::size_t given = e.args.size() - 1;
    const auto values = [](std::size_t k) { return std::to_string(k) + (k == 1 ? " value" : " values"); };
    const auto takes = [&](std::size_t k) {
      if (given == k) return true;
      error(e.span, "E0303", "`" + op + "` of a " + self.str() + " takes " + values(k) + ", found " + values(given));
      check_rest();
      return false;
    };
    const auto refuse = [&](const std::string& what) {
      error(e.span, "E0302", "`" + op + "` " + what + "; this is a " + self.str());
      check_rest();
      return make(K::Error);
    };
    Type walker = make(K::Fn);
    if (mapish) walker.params.push_back(ident);
    walker.params.push_back(val);
    walker.elem = std::make_shared<Type>(make(K::Bool));
    const std::string calls = "the function `" + op + "` calls with each entry (false stops it)";

    if (op == "put" || op == "put_new") {
      if (!is_map) return refuse("puts a key and its value in a ParMap");
      if (takes(2)) {
        expect_type(arg(1), ident, "the key of `" + op + "`");
        expect_type(arg(2), val, "the value of `" + op + "`");
      }
      return op == "put" ? option_of(val) : make(K::Bool);
    }
    if (op == "add") {
      if (!is_set) return refuse("puts a value in a ParSet; a ParMap takes `put(key, value)`");
      if (takes(1)) expect_type(arg(1), ident, "the value of `add`");
      return make(K::Bool);
    }
    if (op == "remove") {
      if (is_index) return refuse("takes an entry out of a ParMap or a ParSet; an index is changed through them (or `pop_first`)");
      if (takes(1)) expect_type(arg(1), ident, "what `remove` takes out");
      return is_map ? option_of(val) : make(K::Bool);
    }
    if (op == "index" || op == "index_z") {
      if (is_index) return refuse("makes an index of a ParMap or a ParSet");
      if (!takes(1)) return make(K::Error);
      Type want = make(K::Fn);
      want.params.push_back(val);
      want.elem = std::make_shared<Type>(make(K::Any));
      const Type f = flow(arg(1), want);
      if (f.kind == K::Error) return make(K::Error);
      if (f.kind != K::Fn || f.params.size() != 1 || !(f.params[0] == val) || !f.elem || f.elem->kind == K::Unit || f.elem->kind == K::Any) {
        error(arg(1).span, "E0302", "`" + op + "` takes the function that gives the key of each entry: a Fn(" + val.str() + ") -> K, found " + f.str());
        return make(K::Error);
      }
      if (f.effects != kPure) {
        error(arg(1).span, "E0327", "the key function of an index is called by every thread that puts a value: it gives the key and does nothing else",
              "take the `with` away; work out what it needs before the entries go in");
      }
      const Type key = *f.elem;
      if (op == "index" && !check_order_key(key, arg(1).span)) return make(K::Error);
      if (op == "index_z" && !point_type(key, false)) {
        error(arg(1).span, "E0302",
              "the key of `index_z` is a point: a struct of 1 to 16 numbers (integers of at most 64 bits, Floats, F32s), not " + key.str(),
              "declare one: `struct At { x: Float, y: Float }`");
        return make(K::Error);
      }
      return mapish ? par_of("ParIndex", key, ident, val) : par_of("ParIndex", key, ident);
    }
    if (op == "size") {
      takes(0);
      return make(K::Int);
    }
    if (op == "get" || op == "has") {
      if (takes(1)) expect_type(arg(1), ord, "the key `" + op + "` looks for");
      return op == "has" ? make(K::Bool) : option_of(val);
    }
    if (op == "first" || op == "last" || op == "pop_first" || op == "pop_last") {
      takes(0);
      return option_of(val);
    }
    if (op == "first_key" || op == "last_key") {
      takes(0);
      return option_of(ident);
    }
    if (op == "walk" || op == "walk_back") {
      if (takes(1)) expect_type(arg(1), walker, calls);
      return make(K::Unit);
    }
    if (op == "walk_from" || op == "walk_back_from") {
      if (takes(2)) {
        expect_type(arg(1), ord, "the key `" + op + "` starts from");
        expect_type(arg(2), walker, calls);
      }
      return make(K::Unit);
    }
    if (op == "walk_between" || op == "walk_back_between" || op == "within") {
      if (op == "within" && !point_type(ord, true)) {
        return refuse("finds the entries whose key lies in a box: the key is a number or a struct of numbers");
      }
      if (takes(3)) {
        expect_type(arg(1), ord, "the low end of `" + op + "`");
        expect_type(arg(2), ord, "the high end of `" + op + "`");
        expect_type(arg(3), walker, calls);
      }
      return make(K::Unit);
    }
    // What is left is `keys_from` or `values_from`: settle_call names only the operations
    // of is_par_op, and every other one is handled above.
    if (takes(2)) {
      expect_type(arg(1), ord, "the key the list starts from");
      expect_type(arg(2), make(K::Int), "how many `" + op + "` gives at most");
    }
    return list_of(op == "keys_from" ? ident : val);
  }

  /// Does a value of this type hold a ParMap, a ParSet or a ParIndex somewhere inside? It is
  /// shared by its copies, as an Atomic is.
  bool holds_par(const Type& t) const {
    std::set<std::string> seen;
    return holds(t, K::Par, seen);
  }
  /// Does a value of type `t` hold a value of the kind `kind` somewhere inside?
  bool holds(const Type& t, K kind, std::set<std::string>& seen) const {
    if (t.kind == kind) return true;
    if ((t.elem && holds(*t.elem, kind, seen)) || (t.elem2 && holds(*t.elem2, kind, seen))) return true;
    if (t.kind == K::Struct) {
      const auto st = info.structs.find(t.name);
      if (st == info.structs.end() || !seen.insert(t.name).second) return false;
      for (const auto& field : st->second.fields) {
        if (holds(field.second, kind, seen)) return true;
      }
    } else if (t.kind == K::Enum) {
      const auto en = info.enums.find(t.name);
      if (en == info.enums.end() || !seen.insert(t.name).second) return false;
      for (const VariantInfo& v : en->second.variants) {
        for (const Type& held : v.fields) {
          if (holds(held, kind, seen)) return true;
        }
      }
    }
    return false;
  }
  /// May a value of this type travel in a message?
  bool travels(const Type& t) const { return sendable(t) && !holds_fn(t); }

  static bool affine(const Type& t) { return t.kind == K::Qubit || t.kind == K::QReg; }

  // --- effects ---------------------------------------------------------------------
  void need(unsigned effects, const Expr* expr, Span span, const std::string& what) {
    if (expr != nullptr) info.expr_effects[expr] |= effects;
    needed_now |= effects;
    const unsigned missing = effects & ~allowed;
    if (missing == 0) return;
    std::string hint;
    if (body_kind == "def" || body_kind == "handler") {
      hint = "add `with " + effect_names(allowed | effects) + "` to " + body_name +
             ", or move this out of it";
    }
    error(span, "E0401",
          what + " needs the effect " + effect_names(missing) + ", but " + body_name + " is " +
              (allowed == kPure ? std::string("pure") : "declared with " + effect_names(allowed) + " only"),
          hint);
  }

  // --- constant expressions (settings) -------------------------------------------------
  static bool constant(const Expr& e, double& out) {
    switch (e.kind) {
      case Expr::Kind::Int:
      case Expr::Kind::Float:
      case Expr::Kind::Duration:
      case Expr::Kind::Angle: out = e.kind == Expr::Kind::Int ? static_cast<double>(e.integer) : e.number; return true;
      case Expr::Kind::Ident:
        if (e.text == "pi") {
          out = 3.14159265358979323846;
          return true;
        }
        return false;
      case Expr::Kind::Unary: {
        double v = 0.0;
        if (e.text != "-" || !constant(*e.args[0], v)) return false;
        out = -v;
        return true;
      }
      case Expr::Kind::Binary: {
        double a = 0.0;
        double b = 0.0;
        if (!constant(*e.args[0], a) || !constant(*e.args[1], b)) return false;
        if (e.text == "+") out = a + b;
        else if (e.text == "-") out = a - b;
        else if (e.text == "*") out = a * b;
        else if (e.text == "/" && b != 0.0) out = a / b;
        else return false;
        return true;
      }
      default: return false;
    }
  }

  void check_number_setting(const KeyValue& kv, double lo, double hi, bool integer) {
    double v = 0.0;
    if (!constant(*kv.value, v)) {
      error(kv.value->span, "E0306", "the setting `" + kv.key + "` needs a constant number");
      return;
    }
    if (v < lo || v > hi || (integer && std::floor(v) != v)) {
      error(kv.value->span, "E0306",
            "the setting `" + kv.key + "` is out of range (" + format_number(lo) + " to " + format_number(hi) +
                (integer ? ", whole numbers" : "") + ")");
    }
  }

  static std::string format_number(double v) {
    if (v >= 1e300) return "any";
    if (v == std::floor(v) && std::fabs(v) < 1e15) return std::to_string(static_cast<long long>(v));
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%g", v);
    return buffer;
  }

  void check_word_setting(const KeyValue& kv, std::initializer_list<const char*> words) {
    std::string all;
    for (const char* w : words) {
      if (kv.value->kind == Expr::Kind::Ident && kv.value->text == w) return;
      all += (all.empty() ? "" : ", ") + std::string(w);
    }
    error(kv.value->span, "E0306", "the setting `" + kv.key + "` must be one of: " + all);
  }

  void check_bool_setting(const KeyValue& kv) {
    if (kv.value->kind != Expr::Kind::Bool) error(kv.value->span, "E0306", "the setting `" + kv.key + "` must be true or false");
  }

  void check_duration_setting(const KeyValue& kv) {
    if (kv.value->kind != Expr::Kind::Duration) {
      error(kv.value->span, "E0306", "the setting `" + kv.key + "` needs a duration such as 50ms");
    }
  }

  void check_space(const SpaceDecl& decl) {
    bool has_dim = false;
    std::set<std::string> seen;
    for (const KeyValue& kv : decl.props) {
      if (!seen.insert(kv.key).second) error(kv.span, "E0306", "the setting `" + kv.key + "` is given twice");
      if (space_keys().count(kv.key) == 0) {
        error(kv.span, "E0306", "`" + kv.key + "` is not a setting of a space",
              "the settings are dim, kappa, model, omega0, M, M_max, ef_construction, ef_search, alpha, gamma, "
              "min_angle_deg, prune_mode, backfill, seed, max_level, metric, path_steps, embedding, channels and memory");
        continue;
      }
      if (kv.key == "dim") {
        has_dim = true;
        check_number_setting(kv, 2, 4096, true);
      } else if (kv.key == "kappa") {
        double v = 0.0;
        if (!constant(*kv.value, v) || !(v > 0.0)) {
          error(kv.value->span, "E0306", "the curvature kappa must be a constant greater than 0",
                "an elliptic or spherical space has positive curvature; its radius is 1/sqrt(kappa)");
        }
      } else if (kv.key == "model") {
        check_word_setting(kv, {"elliptic", "spherical"});
      } else if (kv.key == "prune_mode") {
        check_word_setting(kv, {"point", "edge"});
      } else if (kv.key == "channels") {
        check_word_setting(kv, {"grade", "one"});
      } else if (kv.key == "memory") {
        check_number_setting(kv, 1, 1 << 30, true);  // MiB
      } else if (kv.key == "metric" || kv.key == "embedding") {
        // midpoint, path, or the name of a registered plugin (checked when the space is created).
        if (kv.value->kind != Expr::Kind::Ident) {
          error(kv.value->span, "E0306", "the setting `" + kv.key + "` needs a name",
                kv.key == "metric" ? "midpoint, path, or the name of a registered metric plugin"
                                   : "hash, or the name of a registered embedding plugin");
        }
      } else if (kv.key == "backfill") {
        check_bool_setting(kv);
      } else if (kv.key == "omega0") {
        check_number_setting(kv, 1e-6, 1e9, false);
      } else if (kv.key == "alpha" || kv.key == "gamma") {
        check_number_setting(kv, 0.0, 1e6, false);
      } else if (kv.key == "min_angle_deg") {
        check_number_setting(kv, 0.0, 90.0, false);
      } else if (kv.key == "seed") {
        check_number_setting(kv, 0, 9e15, true);
      } else {
        check_number_setting(kv, 1, 100000, true);
      }
    }
    if (!has_dim) {
      error(decl.span, "E0306", "the space `" + decl.name + "` needs its dimension",
            "add `dim: 3` (the number of coordinates of its unit vectors)");
    }
  }

  void check_config(const ConfigDecl& decl) {
    for (const KeyValue& kv : decl.props) {
      if (decl.section == "quantum") {
        if (kv.key == "backend") {
          // statevector, density, or the name of a registered backend plugin.
          if (kv.value->kind == Expr::Kind::Ident) {
            quantum_backend = kv.value->text;
          } else {
            error(kv.value->span, "E0306", "the setting `backend` needs a name",
                  "statevector, density, or the name of a registered backend plugin");
          }
        } else if (kv.key == "seed") {
          check_number_setting(kv, 0, 9e15, true);
        } else if (kv.key == "max_qubits") {
          check_number_setting(kv, 1, 24, true);
        } else if (kv.key == "shots") {
          check_number_setting(kv, 0, 1000000, true);
        } else if (kv.key == "depolarizing" || kv.key == "readout_p01" || kv.key == "readout_p10") {
          check_number_setting(kv, 0.0, 1.0, false);
        } else if (kv.key == "t1" || kv.key == "t2" || kv.key == "dt") {
          check_duration_setting(kv);
        } else {
          error(kv.span, "E0306", "`" + kv.key + "` is not a setting of `quantum`",
                "the settings are backend, seed, max_qubits, shots, depolarizing, readout_p01, readout_p10, t1, t2 and dt");
        }
      } else if (decl.section == "math") {
        if (kv.key == "backend") {
          // cpu, shared, or the name of a backend registered through conforma/math.h.
          if (kv.value->kind != Expr::Kind::Ident) {
            error(kv.value->span, "E0306", "the setting `backend` needs a name",
                  "cpu (the default), shared, or the name of a backend registered with conforma_register_math");
          }
        } else {
          error(kv.span, "E0306", "`" + kv.key + "` is not a setting of `math`", "the one setting is backend");
        }
      } else {
        if (kv.key == "seed") {
          check_number_setting(kv, 0, 9e15, true);
        } else if (kv.key == "threads") {
          check_number_setting(kv, 0, 256, true);
        } else if (kv.key == "ask_timeout" || kv.key == "sweep" || kv.key == "entity_idle") {
          check_duration_setting(kv);
        } else if (kv.key == "store") {
          if (kv.value->kind != Expr::Kind::String || kv.value->text.empty()) {
            error(kv.value->span, "E0306", "the setting `store` needs the name of a directory, as a string",
                  "store: \"state\" keeps each actor's state in a file in the directory `state`");
          }
        } else if (kv.key == "durability") {
          if (kv.value->kind != Expr::Kind::String ||
              (kv.value->text != "none" && kv.value->text != "flush" && kv.value->text != "sync")) {
            error(kv.value->span, "E0306", "the setting `durability` is \"none\", \"flush\" or \"sync\"",
                  "\"flush\" (the default) writes each change of state to the store's log before the message is "
                  "acknowledged; \"sync\" also waits for the device; \"none\" keeps no log");
          }
        } else if (kv.key == "log_bytes") {
          check_number_setting(kv, 4096, 1e15, true);
        } else {
          error(kv.span, "E0306", "`" + kv.key + "` is not a setting of `system`",
                "the settings are seed, threads, ask_timeout, sweep, entity_idle, store, durability and log_bytes");
        }
      }
    }
  }

  // --- declarations --------------------------------------------------------------------
  /// A type a function written in C++ takes or gives, as C++ has it: a number (`std::int64_t`,
  /// `double`, `float`, `std::uint8_t`, ...), `bool`, `std::string`, and a `std::vector` or a
  /// `std::array` of them (Bytes, Vec, a list, an array).
  static bool crosses_to_cpp(const Type& t) {
    switch (t.kind) {
      case K::Bool:
      case K::Int:
      case K::Float:
      case K::F32:
      case K::String:
      case K::Vec:
      case K::U8:
      case K::U16:
      case K::U32:
      case K::U64:
      case K::U128:
      case K::I8:
      case K::I16:
      case K::I32:
      case K::I128: return true;
      case K::List: return t.elem && crosses_to_cpp(*t.elem);
      default: return false;
    }
  }

  /// A function of an `extern` block: what it takes and gives crosses to C++ as it is.
  void check_external(const FuncDecl& fn, const FuncSig& sig) {
    static const char* const kHint = "a function written in C++ takes and gives numbers, Bool, String, Bytes, Vec, and lists and arrays of them";
    if (fn.name == "main") {
      error(fn.span, "E0329", "`main` is written in Conforma: the program starts there", "call the C++ function from `main`");
    }
    for (std::size_t i = 0; i < fn.params.size() && i < sig.params.size(); ++i) {
      const Type& t = sig.params[i].second;
      if (t.kind == K::Error || crosses_to_cpp(t)) continue;
      error(fn.params[i].span, "E0329",
            "the C++ function `" + fn.name + "` takes `" + fn.params[i].name + ": " + t.str() + "`, a type that does not cross to C++", kHint);
    }
    if (sig.ret.kind != K::Unit && sig.ret.kind != K::Error && !crosses_to_cpp(sig.ret)) {
      error(fn.span, "E0329", "the C++ function `" + fn.name + "` gives " + sig.ret.str() + ", a type that does not cross from C++", kHint);
    }
  }

  /// What C and JavaScript hand an exported function and get back from it: numbers up to
  /// 64 bits, Bool, String, and lists of numbers (Bytes, Vec).
  static bool crosses_to_c(const Type& t, bool in_list) {
    switch (t.kind) {
      case K::Bool: return !in_list;
      case K::String: return !in_list;
      case K::Int:
      case K::Float:
      case K::F32:
      case K::U8:
      case K::U16:
      case K::U32:
      case K::U64:
      case K::I8:
      case K::I16:
      case K::I32: return true;
      case K::Vec: return !in_list;
      case K::List: return !in_list && t.n < 0 && t.elem && crosses_to_c(*t.elem, true);
      default: return false;
    }
  }

  /// A function of the program that C and JavaScript call (`export def`).
  void check_export(const FuncDecl& fn, const FuncSig& sig) {
    static const char* const kHint =
        "C and JavaScript hand an exported function numbers of up to 64 bits, Bool, String, Bytes, Vec and lists of numbers, and get "
        "the same back";
    if (fn.name == "main") error(fn.span, "E0330", "`main` is where the program starts: C and JavaScript call other functions");
    if (fn.export_name.find('.') != std::string::npos) {
      error(fn.span, "E0330", "a function of a type is not exported: C and JavaScript call plain functions",
            "export a plain function that calls it");
    }
    static const std::set<std::string> kCWords = {
        "alignas",   "alignof",  "and",      "asm",       "auto",     "bool",       "break",    "case",     "catch",
        "char",      "class",    "compl",    "const",     "constexpr", "continue",  "decltype", "default",  "delete",
        "do",        "double",   "else",     "enum",      "explicit", "export",     "extern",   "false",    "float",
        "for",       "friend",   "goto",     "if",        "inline",   "int",        "long",     "mutable",  "namespace",
        "new",       "noexcept", "not",      "nullptr",   "operator", "or",         "private",  "protected", "public",
        "register",  "restrict", "return",   "short",     "signed",   "sizeof",     "static",   "struct",   "switch",
        "template",  "this",     "throw",    "true",      "try",      "typedef",    "typeid",   "typename", "union",
        "unsigned",  "using",    "virtual",  "void",      "volatile", "while",      "xor",      "malloc",   "free",
        "exit",      "abort",    "Span",     "Value",     "cf"};
    if (kCWords.count(fn.export_name) != 0) {
      error(fn.span, "E0330", "`" + fn.export_name + "` is a word of C and C++ or a function of the C library: C cannot call a function of that name",
            "export a function of another name that calls it");
    }
    if (fn.export_name.rfind("conforma_", 0) == 0) {
      error(fn.span, "E0330", "`" + fn.export_name + "`: the names that start with `conforma_` are the runtime's", "export it by another name");
    }
    if (const auto [at, fresh] = exported_.emplace(fn.export_name, fn.span); !fresh) {
      error(fn.span, "E0330", "two functions are exported as `" + fn.export_name + "`", "C and JavaScript call each by its name");
    }
    for (std::size_t i = 0; i < fn.params.size() && i < sig.params.size(); ++i) {
      const Type& t = sig.params[i].second;
      if (fn.params[i].inout) {
        error(fn.params[i].span, "E0330", "an exported function takes no `inout` parameter: C and JavaScript hand it copies");
      } else if (t.kind != K::Error && !crosses_to_c(t, false)) {
        error(fn.params[i].span, "E0330",
              "the exported function `" + fn.export_name + "` takes `" + fn.params[i].name + ": " + t.str() + "`, a type C and JavaScript do not hand over",
              kHint);
      }
    }
    if (sig.ret.kind != K::Unit && sig.ret.kind != K::Error && !crosses_to_c(sig.ret, false)) {
      error(fn.span, "E0330", "the exported function `" + fn.export_name + "` gives " + sig.ret.str() + ", a type C and JavaScript do not take",
            kHint);
    }
  }

  FuncSig signature(const FuncDecl& fn, unsigned default_effects) {
    FuncSig sig;
    for (const Param& p : fn.params) sig.params.emplace_back(p.name, resolve(p.type));
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
      if (!fn.params[i].inout) continue;
      sig.inout.resize(fn.params.size(), false);
      sig.inout[i] = true;
      if (affine(sig.params[i].second)) {
        error(fn.params[i].span, "E0320", "a qubit is never `inout`: the function already works on the caller's own qubit");
      }
    }
    sig.ret = fn.ret.empty() ? make(K::Unit) : resolve(fn.ret);
    sig.effects = fn.has_effects ? fn.effects : default_effects;
    return sig;
  }

  void declare_actor(const ActorDecl& decl) {
    ActorInfo actor;
    actor.decl = &decl;
    for (const KeyValue& kv : decl.options) {
      if (kv.key == "idle") {
        check_duration_setting(kv);
      } else if (kv.key == "on_failure") {
        check_word_setting(kv, {"restart", "stop", "escalate"});
      } else if (kv.key == "max_restarts") {
        check_number_setting(kv, 0, 1000000, true);
      } else if (kv.key == "mailbox") {
        check_number_setting(kv, 0, 1000000, true);
      } else if (kv.key == "pinned" || kv.key == "restore") {
        check_bool_setting(kv);
      } else if (kv.key == "supervisor") {
        const Expr& e = *kv.value;
        if (e.kind != Expr::Kind::Call || e.args.size() != 1 || e.args[0]->kind != Expr::Kind::String) {
          error(e.span, "E0306", "the supervisor is written as an actor reference, e.g. `Guardian(\"root\")`");
        }
      } else {
        error(kv.span, "E0306", "`" + kv.key + "` is not an option of an actor",
              "the options are idle, on_failure, max_restarts, mailbox, pinned, restore and supervisor");
      }
    }
    for (const StateDecl& s : decl.state) {
      Type t = resolve(s.type);
      if (!travels(t) || t.kind == K::Route || holds_atomic(t) || holds_par(t)) {
        error(s.span, "E0704", "the state variable `" + s.name + "` has type " + t.str() + ", which cannot be kept in a snapshot",
              affine(t) ? "a qubit lives in the quantum executor; an actor can only hold classical values"
              : holds_fn(t) ? "a function cannot be written to a snapshot; keep what tells which function to call, and choose it in the handler"
              : holds_atomic(t) ? "an Atomic is shared by its copies, and a snapshot holds values; keep the number, or hand the Atomic over in each message"
              : holds_par(t) ? "a ParMap, a ParSet or a ParIndex is shared by its copies, and a snapshot holds values (every actor's state is "
                               "written to one when it is passivated and when the system stops); hand it over in each message that uses it"
                             : "");
      }
      if (actor.state.count(s.name) != 0) error(s.span, "E0305", "the state variable `" + s.name + "` is declared twice");
      if (s.name == "pi" || s.name == "self") error(s.span, "E0305", "`" + s.name + "` is a reserved name");
      if (const_decls.count(s.name) != 0) error(s.span, "E0305", "`" + s.name + "` is already the name of a constant");
      actor.state[s.name] = std::move(t);
    }
    for (const FuncDecl& h : decl.handlers) {
      if (actor.handlers.count(h.name) != 0) {
        error(h.span, "E0305", "the actor `" + decl.name + "` handles `" + h.name + "` twice");
      }
      FuncSig sig = signature(h, kActorIo);
      if (sig.lends_any()) {
        error(h.span, "E0320", "the message `" + h.name + "` cannot take an `inout` parameter: a message carries copies",
              "send the value and reply with the changed one");
        sig.inout.clear();
      }
      for (const auto& [name, type] : sig.params) {
        if (!travels(type)) {
          error(h.span, "E0703", "the parameter `" + name + "` of the message `" + h.name + "` has type " + type.str() +
                                     ", which cannot travel in a message");
        }
      }
      if (!travels(sig.ret)) {
        error(h.span, "E0703", "the reply of `" + h.name + "` has type " + sig.ret.str() + ", which cannot travel in a message");
      }
      actor.handlers[h.name] = std::move(sig);
    }
    info.actors[decl.name] = std::move(actor);
  }

  /// What holds for a struct whatever types it is used with: it has fields, each named once.
  void check_fields(const StructDecl& decl) {
    std::set<std::string> names;
    if (decl.fields.empty()) error(decl.span, "E0314", "the struct `" + decl.name + "` needs at least one field");
    for (const Param& field : decl.fields) {
      if (!names.insert(field.name).second) error(field.span, "E0305", "the field `" + field.name + "` is declared twice");
    }
  }

  /// `name` and `bound`: for a struct made from a pattern, its name (`Pair<Int, String>`) and
  /// the types the pattern's names stand for.
  void declare_struct(const StructDecl& decl, const std::string& name, const std::map<std::string, Type>* bound) {
    StructInfo st;
    st.decl = &decl;
    for (const Param& field : decl.fields) {
      TypeRef type = field.type;
      if (bound != nullptr) put_types(type, *bound);
      Type t = resolve(type);
      if (!data(t)) {
        error(field.span, "E0314", "the field `" + field.name + "` has type " + t.str() + ", which a struct cannot hold",
              affine(t) ? "a qubit lives in the quantum executor; a struct holds classical data" : "");
      }
      st.fields.emplace_back(field.name, std::move(t));
    }
    info.structs[name] = std::move(st);
  }

  /// The variants of an enum, each a name of the whole program. Those of an enum with type
  /// parameters lead to the pattern: which enum a use builds is the type of that expression.
  void declare_variants(const EnumDecl& decl) {
    if (decl.variants.empty()) error(decl.span, "E0314", "the enum `" + decl.name + "` needs at least one variant");
    int tag = 0;
    for (const VariantDecl& v : decl.variants) {
      const auto other = info.variants.find(v.name);
      if (reserved_variant(v.name)) {
        error(v.span, "E0305", "`" + v.name + "` is a variant of the built-in Option or Result");
      } else if (other != info.variants.end()) {
        error(v.span, "E0305", "`" + v.name + "` is already a variant of the enum `" + other->second.first + "`",
              "variant names are used without their enum's name, so each one is declared once");
      } else if (info.structs.count(v.name) != 0 || declaring_structs.count(v.name) != 0 || info.enums.count(v.name) != 0 ||
                 declaring_enums.count(v.name) != 0 || info.funcs.count(v.name) != 0 || info.actors.count(v.name) != 0 ||
                 declaring_actors.count(v.name) != 0 || info.spaces.count(v.name) != 0 || is_pattern_type(v.name)) {
        error(v.span, "E0305", "`" + v.name + "` is already declared");
      }
      info.variants[v.name] = {decl.name, tag++};
    }
  }

  /// As for a struct.
  void declare_enum(const EnumDecl& decl, const std::string& name, const std::map<std::string, Type>* bound) {
    EnumInfo en;
    en.decl = &decl;
    for (const VariantDecl& v : decl.variants) {
      VariantInfo variant;
      variant.name = v.name;
      for (const TypeRef& ref : v.fields) {
        TypeRef type = ref;
        if (bound != nullptr) put_types(type, *bound);
        Type t = resolve(type);
        if (!data(t)) error(ref.span, "E0314", "the variant `" + v.name + "` cannot hold a " + t.str());
        variant.fields.push_back(std::move(t));
      }
      en.variants.push_back(std::move(variant));
    }
    info.enums[name] = std::move(en);
  }

  /// Does every value of the struct `name` hold a value of the struct `target` directly
  /// (through struct fields alone: a list, an option, a map or an enum can be empty or end)?
  bool struct_holds(const std::string& name, const std::string& target, std::set<std::string>& visited) const {
    if (!visited.insert(name).second) return false;
    const auto st = info.structs.find(name);
    if (st == info.structs.end()) return false;
    for (const auto& [field, type] : st->second.fields) {
      if (type.kind != K::Struct) continue;
      if (type.name == target || struct_holds(type.name, target, visited)) return true;
    }
    return false;
  }

  // --- qubit states -----------------------------------------------------------------
  struct QRef {
    Var* var = nullptr;
    std::string name;
    int index = -1;       ///< constant element index, or -1
    bool whole = true;    ///< the variable itself (a qubit, or all of a register)
    bool dynamic = false; ///< element with a non-constant index
  };

  /// Resolves `q`, `r[2]` or `r[i]` to a variable; nullopt-like (var == nullptr) otherwise.
  QRef qref(const Expr& e) {
    QRef ref;
    const Expr* base = &e;
    if (e.kind == Expr::Kind::Index) {
      base = e.args[0].get();
      ref.whole = false;
      if (e.args[1]->kind == Expr::Kind::Int) {
        ref.index = static_cast<int>(e.args[1]->integer);
      } else {
        ref.dynamic = true;
      }
    }
    if (base->kind != Expr::Kind::Ident) return ref;
    ref.name = base->text;
    ref.var = find(base->text);
    if (ref.var != nullptr && !affine(ref.var->type)) ref.var = nullptr;
    return ref;
  }

  static QState state_of(const QRef& ref) {
    const QInfo& q = ref.var->q;
    if (!ref.whole && !ref.dynamic) {
      const auto it = q.elems.find(ref.index);
      return it != q.elems.end() ? it->second : q.whole;
    }
    // An element reached through a computed index: only what is known of the
    // whole register can be said here. The engine checks the element itself
    // when the program runs (the same rule, reported as a run-time error).
    if (ref.dynamic) return q.whole;
    QState s = q.whole;  // the variable as a whole: the worst of its parts
    for (const auto& [index, state] : q.elems) {
      if (state != QState::Live) s = s == QState::Live ? state : join(s, state);
    }
    return s;
  }

  static void set_state(const QRef& ref, QState s) {
    QInfo& q = ref.var->q;
    if (!ref.whole && !ref.dynamic) {
      q.elems[ref.index] = s;
    } else if (ref.dynamic) {
      // Unknown element: nothing is recorded statically (see state_of).
    } else {
      q.whole = s;
      q.elems.clear();
    }
  }

  std::string describe(const Expr& e) { return "`" + format(e) + "`"; }

  /// A gate, delay or barrier touches the qubit: it must be live.
  void use_qubit(const Expr& e, const std::string& what) {
    const QRef ref = qref(e);
    if (ref.var == nullptr) return;
    const QState s = state_of(ref);
    const std::string fix = "add `reset " + format(e) + ";` before this, or keep the measurement for last";
    switch (s) {
      case QState::Live: break;
      case QState::Measured:
        error(e.span, "E0501", describe(e) + " was measured and not reset, so " + what + " cannot use it", fix);
        break;
      case QState::MaybeMeasured:
        error(e.span, "E0505",
              describe(e) + " may have been measured on another path (a branch or an earlier loop pass), so " + what +
                  " cannot use it",
              fix);
        break;
      case QState::Moved:
        error(e.span, "E0502", describe(e) + " was moved away and no longer names a qubit");
        break;
      case QState::MaybeMoved:
        error(e.span, "E0502", describe(e) + " may have been moved away on another path");
        break;
    }
  }

  void move_out(const Expr& e) {
    const QRef ref = qref(e);
    if (ref.var == nullptr) return;
    if (!ref.whole) {
      error(e.span, "E0506", "a single qubit cannot be moved out of its register",
            "use " + describe(e) + " where it is needed; registers are moved whole");
      return;
    }
    const QState s = state_of(ref);
    if (s == QState::Moved || s == QState::MaybeMoved) {
      error(e.span, "E0502", describe(e) + " was already moved away; a qubit cannot be copied");
      return;
    }
    if (!ref.var->q.owned) {
      error(e.span, "E0506", describe(e) + " is borrowed from the caller and cannot be moved",
            "a function may use its qubit parameters, not keep or return them");
      return;
    }
    set_state(ref, QState::Moved);
  }

  // --- methods ------------------------------------------------------------------------
  /// The name a type's own functions are declared under (`def Tally.note`, `def Int.half`);
  /// empty for a type that has none of its own (a List<T>, a Map<K, V>, an Option<T>, ...).
  std::string owner_name(const Type& t) const {
    switch (t.kind) {
      case K::Struct:
      case K::Enum: {  // the functions of a `Pair<Int, String>` are those declared on `Pair`
        const auto made = made_types.find(t.name);
        return made != made_types.end() ? made->second.pattern : t.name;
      }
      case K::Bool:
      case K::Int:
      case K::Float:
      case K::F32:
      case K::String:
      case K::Angle:
      case K::Duration:
      case K::Vec:
      case K::U8:
      case K::U16:
      case K::U32:
      case K::U64:
      case K::I8:
      case K::I16:
      case K::I32:
      case K::U128:
      case K::I128:
      case K::File: return t.str();
      case K::List: return t.elem && t.elem->kind == K::U8 ? "Bytes" : "";
      default: return "";
    }
  }
  bool owns_functions(const std::string& name) const {
    static const std::set<std::string> simple = {"Bool", "Int", "Float", "F32", "String", "Angle", "Duration", "Vec", "U8",
                                                 "U16",  "U32", "U64",   "I8",  "I16",    "I32",   "File",     "Bytes", "U128", "I128"};
    return info.structs.count(name) != 0 || info.enums.count(name) != 0 || simple.count(name) != 0 || is_pattern_type(name);
  }
  // --- traits -------------------------------------------------------------------------
  /// The traits of the language itself: `Ordered` (two values are compared with `<`, `<=`,
  /// `>`, `>=`), `Number` (`+`, `-`, `*`, `/` on two values give one more), `Integer`, and
  /// `Key` (a value is a map's key: made of integers, Strings and Bools all the way down).
  static bool builtin_trait(const std::string& name) { return name == "Ordered" || name == "Number" || name == "Integer" || name == "Key"; }
  /// The traits a name that stands for a type asks for, when the type is such a name.
  const std::vector<std::string>* standin_of(const Type& t) const {
    if (t.kind != K::Struct) return nullptr;
    const auto found = standins.find(t.name);
    return found == standins.end() ? nullptr : &found->second;
  }
  /// Does a name that stands for a type have the trait of the language `trait`? `Integer`
  /// gives `Number`, and `Number` gives `Ordered`: every type that has the one has the other.
  bool standin_has(const Type& t, const std::string& trait) const {
    const std::vector<std::string>* asked = standin_of(t);
    if (asked == nullptr) return false;
    for (const std::string& a : *asked) {
      if (a == trait || (a == "Integer" && (trait == "Number" || trait == "Ordered" || trait == "Key")) || (a == "Number" && trait == "Ordered")) {
        return true;
      }
    }
    return false;
  }
  bool numeric_standin(const Type& t) const { return standin_has(t, "Number"); }
  bool is_trait(const std::string& name) const { return builtin_trait(name) || traits.count(name) != 0; }

  /// What a function takes and gives, laid out to be compared.
  struct Shape {
    std::vector<Type> params;
    std::vector<bool> inout;
    Type ret;
    unsigned effects = kPure;
  };
  /// A function of a trait for the type `self`.
  Shape trait_shape(const FuncDecl& fn, const Type& self) {
    const std::map<std::string, Type> put = {{"Self", self}};
    Shape shape;
    ++silent;
    for (const Param& p : fn.params) {
      TypeRef ref = p.type;
      put_types(ref, put);
      shape.params.push_back(resolve(ref));
      shape.inout.push_back(p.inout);
    }
    shape.ret = make(K::Unit);
    if (!fn.ret.empty()) {
      TypeRef ref = fn.ret;
      put_types(ref, put);
      shape.ret = resolve(ref);
    }
    --silent;
    shape.effects = fn.has_effects ? fn.effects : kPure;
    return shape;
  }
  static std::string a_value(const Type& t, bool inout) { return std::string(inout ? "an `inout` " : "a ") + t.str(); }

  /// Does the type have the trait? It has when each function of the trait is a function of
  /// the type (`def Circle.area(c: Circle) -> Float`) that takes and gives the same, and has
  /// no effect the trait's does not name. `why` says what is missing.
  bool has_trait(const Type& t, const std::string& trait, std::string& why) {
    if (t.kind == K::Error || t.kind == K::Any) return true;
    if (standin_of(t) != nullptr) {
      // A name that stands for a type has what it asks for (and a trait whose functions those
      // give it), nothing more.
      if (builtin_trait(trait) ? standin_has(t, trait) : has_trait_functions(t, trait, why)) return true;
      why = "`" + t.name + "` does not ask for it";
      return false;
    }
    if (builtin_trait(trait)) return has_builtin_trait(t, trait, why);
    return has_trait_functions(t, trait, why);
  }
  bool has_builtin_trait(const Type& t, const std::string& trait, std::string& why) const {
    if (trait == "Ordered") {
      if (t.integral() || t.floating() || t.kind == K::String || t.kind == K::Duration || t.kind == K::Angle) return true;
      why = "two values of it are not compared with `<`";
      return false;
    }
    if (trait == "Number") {
      if (t.integral() || t.floating()) return true;
      why = "it is not a number";
      return false;
    }
    if (trait == "Integer") {
      if (t.integral()) return true;
      why = "it is not a whole number";
      return false;
    }
    // What is left is `Key`: this is called only for a trait builtin_trait names.
    std::set<std::string> seen;
    std::string part;
    if (key_parts(t, seen, part, "")) return true;
    why = composite_key(t) ? "it holds " + part : "it is not made of integers, Strings and Bools";
    return false;
  }
  /// Does the type have each function of the trait `trait`, declared by the program?
  bool has_trait_functions(const Type& t, const std::string& trait, std::string& why) {
    const auto found = traits.find(trait);
    if (found == traits.end()) return true;  // no trait: said where the name is written
    const std::string owner = owner_name(t);
    for (const FuncDecl& fn : found->second->functions) {
      if (owner.empty()) {
        why = "it has no functions of its own";
        return false;
      }
      const std::string name = owner + "." + fn.name;
      const std::string shown = "`" + name + "`";
      const Shape want = trait_shape(fn, t);
      Shape has;
      if (const auto sig = info.funcs.find(name); sig != info.funcs.end()) {
        for (std::size_t i = 0; i < sig->second.params.size(); ++i) {
          has.params.push_back(sig->second.params[i].second);
          has.inout.push_back(sig->second.lends(i));
        }
        has.ret = sig->second.ret;
        has.effects = sig->second.effects;
      } else if (const auto pattern = generics.find(name); pattern != generics.end()) {
        // A function of a type with type parameters (`def Box.area<T>(b: Box<T>)`): what it
        // would take and give for these types, without making it.
        const FuncDecl& p = *pattern->second;
        if (std::any_of(p.params.begin(), p.params.end(), [](const Param& q) { return q.type.is_fn; })) {
          why = shown + " takes a function, and the trait's `" + fn.name + "` does not";
          return false;
        }
        if (p.params.size() == want.params.size()) {
          std::map<std::string, Type> bound;
          for (std::size_t i = 0; i < p.params.size(); ++i) bind(p, p.params[i].type, want.params[i], bound);
          if (!p.ret.empty()) bind(p, p.ret, want.ret, bound);
          ++silent;
          for (const Param& q : p.params) {
            TypeRef ref = q.type;
            put_types(ref, bound);
            has.params.push_back(resolve(ref));
            has.inout.push_back(q.inout);
          }
          has.ret = make(K::Unit);
          if (!p.ret.empty()) {
            TypeRef ref = p.ret;
            put_types(ref, bound);
            has.ret = resolve(ref);
          }
          --silent;
        } else {
          has.params.resize(p.params.size());
        }
        has.effects = p.has_effects ? p.effects : kPure;
      } else {
        why = "it has no function `" + fn.name + "` (`def " + name + "(...)`)";
        return false;
      }
      if (has.params.size() != want.params.size()) {
        const auto values = [](std::size_t n) { return n == 0 ? std::string("nothing") : std::to_string(n) + (n == 1 ? " value" : " values"); };
        why = shown + " takes " + values(has.params.size()) + ", and the trait's `" + fn.name + "` takes " + values(want.params.size());
        return false;
      }
      for (std::size_t i = 0; i < want.params.size(); ++i) {
        if (want.params[i].kind == K::Error) continue;
        if (!(has.params[i] == want.params[i]) || has.inout[i] != want.inout[i]) {
          why = shown + " takes " + a_value(has.params[i], has.inout[i]) + " as argument " + std::to_string(i + 1) + ", and the trait's `" +
                fn.name + "` takes " + a_value(want.params[i], want.inout[i]);
          return false;
        }
      }
      if (want.ret.kind != K::Error && !(has.ret == want.ret)) {
        const auto gives = [](const Type& r) { return r.kind == K::Unit ? std::string("nothing") : "a " + r.str(); };
        why = shown + " gives " + gives(has.ret) + ", and the trait's `" + fn.name + "` gives " + gives(want.ret);
        return false;
      }
      if ((has.effects & ~want.effects) != 0) {
        why = shown + " has an effect that the trait's `" + fn.name + "` does not name";
        return false;
      }
    }
    return true;
  }

  /// `<T: Ordered, S: Shape>`: the type each name stands for has what the name asks of it.
  bool meets_bounds(const std::string& who, const std::vector<std::string>& names, const std::vector<std::vector<std::string>>& asked,
                    const std::map<std::string, Type>& bound, Span span) {
    bool ok = true;
    for (std::size_t i = 0; i < names.size() && i < asked.size(); ++i) {
      const auto type = bound.find(names[i]);
      if (type == bound.end()) continue;
      for (const std::string& trait : asked[i]) {
        std::string why;
        if (has_trait(type->second, trait, why)) continue;
        error(span, "E0324",
              "`" + names[i] + "` of `" + who + "` asks for `" + trait + "`, and " + type->second.str() + " does not have it: " + why,
              standin_of(type->second) != nullptr ? "ask for it where `" + type->second.name + "` is named: `<" + type->second.name + ": " + trait + ">`"
              : builtin_trait(trait)              ? ""
                                                  : "a type has a trait when it has each function of the trait as a function of its own");
        ok = false;
      }
    }
    return ok;
  }

  /// The names after `:` in `<T: Ordered + Shape>` are traits.
  void check_bounds(const std::vector<std::vector<std::string>>& asked, Span span) {
    for (const std::vector<std::string>& list : asked) {
      for (const std::string& trait : list) {
        if (is_trait(trait)) continue;
        error(span, "E0324", "`" + trait + "` is not a trait",
              "the traits are `Ordered`, `Number`, `Integer` and those the program declares with `trait`; a `private` one is known in its own file only");
      }
    }
  }

  /// A trait's own declaration: each function once, each type a type (`Self` is the type that has the trait).
  void check_trait(const TraitDecl& decl) {
    std::set<std::string> seen;
    for (const FuncDecl& fn : decl.functions) {
      if (!seen.insert(fn.name).second) error(fn.span, "E0305", "the trait `" + decl.name + "` lists `" + fn.name + "` twice");
      std::set<std::string> params;
      for (const Param& p : fn.params) {
        if (!params.insert(p.name).second) error(p.span, "E0305", "`" + p.name + "` is already a parameter of `" + fn.name + "`");
        check_trait_type(p.type);
      }
      if (!fn.ret.empty()) check_trait_type(fn.ret);
    }
  }
  void check_trait_type(const TypeRef& ref) {
    if (ref.is_fn) {
      error(ref.span, "E0323", "a function of a trait takes no function", "a function type stands only as the type of a parameter of a `def`");
      return;
    }
    for (const TypeRef& inner : ref.args) check_trait_type(inner);
    if (ref.elem) check_trait_type(*ref.elem);
    if (ref.elem2) check_trait_type(*ref.elem2);
    if (ref.name == "Self") {
      if (ref.elem || ref.elem2 || !ref.args.empty()) error(ref.span, "E0300", "`Self` is the type that has the trait: it takes no types");
      return;
    }
    if (!names_a_type(ref.name) && declaring_structs.count(ref.name) == 0 && declaring_enums.count(ref.name) == 0) {
      error(ref.span, "E0300", "`" + ref.name + "` is not a type", "`Self` stands for the type that has the trait");
    }
  }

  /// A variable, a constant, a literal, or a field or an item of one: checking it changes nothing.
  static bool plain_read(const Expr& e) {
    switch (e.kind) {
      case Expr::Kind::Int:
      case Expr::Kind::Float:
      case Expr::Kind::String:
      case Expr::Kind::Bool:
      case Expr::Kind::Ident: return true;
      case Expr::Kind::Field: return plain_read(*e.args[0]);
      case Expr::Kind::Index: return plain_read(*e.args[0]) && plain_read(*e.args[1]);
      default: return false;
    }
  }

  bool is_function(const std::string& name) const { return info.funcs.count(name) != 0 || generics.count(name) != 0; }
  /// Is `field` a field of this struct that holds a function?
  bool holds_function(const Type& type, const std::string& field) const {
    if (type.kind != K::Struct) return false;
    const auto st = info.structs.find(type.name);
    if (st == info.structs.end()) return false;
    for (const auto& [name, held] : st->second.fields) {
      if (name == field) return held.kind == K::Fn;
    }
    return false;
  }
  /// What a `private` function of a type has after its name: the file it is known in.
  static std::string in_file(const Expr& call) { return "$" + std::to_string(call.span.file); }

  /// `x.name(args)`: settles what is called, once, and writes it into the call.
  /// `Tally.name(args)` with a type in front is the function `Tally.name` itself. With a
  /// value in front it is the function `name` of the value's type when the type has one,
  /// otherwise the function or built-in `name`; either way the value is the first argument,
  /// and it is lent (`inout`) when the function changes its first parameter.
  /// The tree belongs to whoever asked for the check and is never a constant object.
  void settle_call(const Expr& written) {
    Expr& e = const_cast<Expr&>(written);
    e.method = 2;
    const Expr& first = *e.args[0];
    if (first.kind == Expr::Kind::Ident && find(first.text) == nullptr && const_decls.count(first.text) == 0 &&
        owns_functions(first.text)) {
      e.text = first.text + "." + e.text;
      if (!is_function(e.text) && is_function(e.text + in_file(e))) e.text += in_file(e);  // a private one, in its own file
      e.args.erase(e.args.begin());
      if (!e.names.empty()) e.names.erase(e.names.begin());
      e.method = 0;
      return;
    }
    Type type;
    ++silent;
    if (plain_read(first)) {
      type = expr_type(first);
    } else {  // a measurement in front must not count twice
      const Scopes saved = scopes;
      type = expr_type(first);
      scopes = saved;
    }
    --silent;
    if (type.kind == K::Error) {
      lost_receivers.insert(&e);
      return;
    }
    // The operations of a ParMap, a ParSet and a ParIndex are methods: `m.put(k, v)` is the
    // built-in `ParMap.put`, whatever functions of the same name a program or a library has.
    if (type.kind == K::Par && is_par_op(e.text)) {
      e.text = type.name + "." + e.text;
      return;
    }
    const std::string owner = owner_name(type);
    if (!owner.empty() && is_function(owner + "." + e.text)) {
      e.text = owner + "." + e.text;
    } else if (!owner.empty() && is_function(owner + "." + e.text + in_file(e))) {
      e.text = owner + "." + e.text + in_file(e);  // a private function of the type, called in its own file
    } else if (holds_function(type, e.text)) {
      // `button.on_click(x)`: the field holds a function, and it is called.
      auto field = std::make_unique<Expr>();
      field->kind = Expr::Kind::Field;
      field->span = first.span;
      field->text = e.text;
      field->args.push_back(std::move(e.args[0]));
      e.args[0] = std::move(field);
      e.kind = Expr::Kind::Apply;
      e.text.clear();
      e.names.clear();
      e.method = 0;
      return;
    } else {
      e.text = seen_as(e.text, e.span.file);  // the file's own function of that name comes first
    }
    const auto fn = info.funcs.find(e.text);
    const auto pattern = generics.find(e.text);
    if (fn != info.funcs.end() ? fn->second.lends(0)
                               : pattern != generics.end() && !pattern->second->params.empty() && pattern->second->params[0].inout) {
      auto lent = std::make_unique<Expr>();
      lent->kind = Expr::Kind::InOut;
      lent->span = first.span;
      lent->args.push_back(std::move(e.args[0]));
      e.args[0] = std::move(lent);
    }
  }
  /// Settles every method call of an expression, the inner ones first.
  void settle(const Expr& e) {
    for (const ExprPtr& a : e.args) {
      if (a) settle(*a);
    }
    if (e.kind == Expr::Kind::Call && e.method == 1) settle_call(e);
  }
  void settle(const Stmt& s) {
    if (s.value) settle(*s.value);
    if (s.value2) settle(*s.value2);
    if (s.target) settle(*s.target);
    for (const ExprPtr& a : s.args) settle(*a);
    for (const ExprPtr& a : s.operands) settle(*a);
    for (const Modifier& m : s.mods) {
      if (m.arg) settle(*m.arg);
    }
  }

  // --- generic functions ----------------------------------------------------------------
  bool names_a_type(const std::string& name) const {
    static const std::set<std::string> built_in = {"Unit",   "Bool",  "Int",    "Float", "String", "Angle", "Duration", "Stretch", "Vec",
                                                   "Qubit",  "CBit",  "Any",    "U8",    "U16",    "U32",   "U64",      "I8",      "I16",
                                                   "I32",    "I64",   "File",   "Bytes", "Option", "Result", "Map",     "List",    "Future",
                                                   "Point",  "Hit",   "Route",  "Actor", "QReg",   "CReg",  "U128",     "I128", "Array", "Atomic",
                                                   "ParMap", "ParSet", "ParIndex"};
    return built_in.count(name) != 0 || info.structs.count(name) != 0 || info.enums.count(name) != 0 || info.actors.count(name) != 0 ||
           is_pattern_type(name);
  }
  /// The type as it is written in a program: `resolve` gives the type back. (Also in a
  /// program that is checked again from the start, with the functions made for it: a struct
  /// made from a pattern is written as the pattern and its types, which make it again.)
  TypeRef written(const Type& t, Span span) const {
    TypeRef ref;
    ref.span = span;
    const auto inner = [span, this](const std::shared_ptr<Type>& part) {
      return part ? std::make_shared<TypeRef>(written(*part, span)) : std::shared_ptr<TypeRef>();
    };
    switch (t.kind) {
      case K::List:
        ref.name = t.n >= 0 ? "Array" : "List";
        ref.elem = inner(t.elem);
        ref.n = t.n;
        break;
      case K::Future: ref.name = "Future"; ref.elem = inner(t.elem); break;
      case K::Option: ref.name = "Option"; ref.elem = inner(t.elem); break;
      case K::Atomic: ref.name = "Atomic"; ref.elem = inner(t.elem); break;
      case K::Par:
        ref.name = t.name;
        if (t.elem) ref.args.push_back(written(*t.elem, span));
        if (t.elem2) ref.args.push_back(written(*t.elem2, span));
        for (const Type& p : t.params) ref.args.push_back(written(p, span));
        break;
      case K::Result: ref.name = "Result"; ref.elem = inner(t.elem); ref.elem2 = inner(t.elem2); break;
      case K::Map: ref.name = "Map"; ref.elem = inner(t.elem); ref.elem2 = inner(t.elem2); break;
      case K::Point: ref.name = "Point"; ref.arg = t.name; break;
      case K::Hit: ref.name = "Hit"; ref.arg = t.name; break;
      case K::Route: ref.name = "Route"; ref.arg = t.name; break;
      case K::Actor: ref.name = "Actor"; ref.arg = t.name; break;
      case K::QReg: ref.name = "QReg"; ref.n = t.n; break;
      case K::CReg: ref.name = "CReg"; ref.n = t.n; break;
      case K::Fn:
        ref.name = "Fn";
        ref.is_fn = true;
        for (const Type& p : t.params) ref.fn_params.push_back(written(p, span));
        ref.elem = inner(t.elem);
        ref.fn_has_effects = t.effects != kPure;
        ref.fn_effects = t.effects;
        break;
      case K::Struct:
      case K::Enum:
        if (const auto made = made_types.find(t.name); made != made_types.end()) {
          ref.name = made->second.pattern;
          for (const Type& arg : made->second.args) ref.args.push_back(written(arg, span));
        } else {
          ref.name = t.name;
        }
        break;
      default: ref.name = t.str(); break;
    }
    return ref;
  }
  /// A type a name may stand for: one that is fully known and can be written.
  static bool stands_for(const Type& t) {
    if (!concrete(t) || t.kind == K::Space || t.kind == K::Stretch || t.kind == K::Unit) return false;
    if ((t.kind == K::QReg || t.kind == K::CReg) && t.n < 0) return false;
    for (const Type& p : t.params) {
      if (!stands_for(p)) return false;
    }
    return (!t.elem || stands_for(*t.elem)) && (!t.elem2 || stands_for(*t.elem2));
  }
  /// `names`: the names that stand for types in a pattern (a function, a struct or an enum).
  static bool is_param(const std::vector<std::string>& names, const TypeRef& ref) {
    return !ref.elem && !ref.elem2 && ref.arg.empty() && ref.args.empty() &&
           std::find(names.begin(), names.end(), ref.name) != names.end();
  }
  static bool is_param(const FuncDecl& pattern, const TypeRef& ref) { return is_param(pattern.type_params, ref); }
  static bool mentions_param(const std::vector<std::string>& names, const TypeRef& ref) {
    for (const TypeRef& p : ref.fn_params) {
      if (mentions_param(names, p)) return true;
    }
    for (const TypeRef& p : ref.args) {
      if (mentions_param(names, p)) return true;
    }
    return is_param(names, ref) || (ref.elem && mentions_param(names, *ref.elem)) || (ref.elem2 && mentions_param(names, *ref.elem2));
  }
  static bool mentions_param(const FuncDecl& pattern, const TypeRef& ref) { return mentions_param(pattern.type_params, ref); }
  /// What the type of an argument says about the names in the parameter's type. The first
  /// argument that names a type decides it; the later ones are then checked against it.
  void bind(const std::vector<std::string>& names, const TypeRef& ref, const Type& got, std::map<std::string, Type>& bound) const {
    if (is_param(names, ref)) {
      if (bound.count(ref.name) == 0 && stands_for(got)) bound[ref.name] = got;
      return;
    }
    if ((ref.name == "List" || ref.name == "Array") && ref.elem && got.kind == K::Vec) {
      bind(names, *ref.elem, make(K::Float), bound);
      return;
    }
    if (ref.is_fn) {  // `Fn(T) -> U` against a function value: what it takes and gives
      if (got.kind != K::Fn || got.params.size() != ref.fn_params.size()) return;
      for (std::size_t i = 0; i < ref.fn_params.size(); ++i) bind(names, ref.fn_params[i], got.params[i], bound);
      if (ref.elem && got.elem) bind(names, *ref.elem, *got.elem, bound);
      return;
    }
    // `ParMap<K, V>` against a `ParMap<String, Int>`: each name takes the type in its place.
    if (got.kind == K::Par && ref.name == got.name) {
      std::vector<const Type*> parts;
      if (got.elem) parts.push_back(got.elem.get());
      if (got.elem2) parts.push_back(got.elem2.get());
      for (const Type& p : got.params) parts.push_back(&p);
      for (std::size_t i = 0; i < ref.args.size() && i < parts.size(); ++i) bind(names, ref.args[i], *parts[i], bound);
      return;
    }
    // `Pair<A, B>` against a `Pair<Int, String>`: each name takes the type in its place.
    if (!ref.args.empty() && (got.kind == K::Struct || got.kind == K::Enum)) {
      const auto made = made_types.find(got.name);
      if (made == made_types.end() || made->second.pattern != ref.name || made->second.args.size() != ref.args.size()) return;
      for (std::size_t i = 0; i < ref.args.size(); ++i) bind(names, ref.args[i], made->second.args[i], bound);
      return;
    }
    const bool one = (ref.name == "List" && got.kind == K::List) || (ref.name == "Array" && got.kind == K::List) ||
                     (ref.name == "Future" && got.kind == K::Future) ||
                     (ref.name == "Option" && got.kind == K::Option) || (ref.name == "Atomic" && got.kind == K::Atomic);
    const bool two = (ref.name == "Result" && got.kind == K::Result) || (ref.name == "Map" && got.kind == K::Map);
    if ((one || two) && ref.elem && got.elem) bind(names, *ref.elem, *got.elem, bound);
    if (two && ref.elem2 && got.elem2) bind(names, *ref.elem2, *got.elem2, bound);
  }
  void bind(const FuncDecl& pattern, const TypeRef& ref, const Type& got, std::map<std::string, Type>& bound) const {
    bind(pattern.type_params, ref, got, bound);
  }
  void put_types(TypeRef& ref, const std::map<std::string, Type>& bound) const {
    if (ref.empty()) return;
    for (TypeRef& p : ref.fn_params) put_types(p, bound);
    for (TypeRef& p : ref.args) put_types(p, bound);
    if (const auto it = bound.find(ref.name); it != bound.end() && !ref.elem && !ref.elem2 && ref.arg.empty() && ref.args.empty()) {
      ref = written(it->second, ref.span);
      return;
    }
    if (ref.elem) {
      auto inner = std::make_shared<TypeRef>(*ref.elem);
      put_types(*inner, bound);
      ref.elem = std::move(inner);
    }
    if (ref.elem2) {
      auto inner = std::make_shared<TypeRef>(*ref.elem2);
      put_types(*inner, bound);
      ref.elem2 = std::move(inner);
    }
  }
  void put_types(Expr& e, const std::map<std::string, Type>& bound) const {
    for (ExprPtr& a : e.args) {
      if (a) put_types(*a, bound);
    }
    // `T.fresh()`: a function of the type the name stands for, called with the type in front.
    if (e.kind == Expr::Kind::Call && e.method == 1 && !e.args.empty() && e.args[0]->kind == Expr::Kind::Ident) {
      if (const auto it = bound.find(e.args[0]->text); it != bound.end()) {
        if (const std::string owner = owner_name(it->second); !owner.empty()) e.args[0]->text = owner;
      }
    }
    if (e.block) put_types(*e.block, bound);
    if (e.lambda) {
      for (Param& p : e.lambda->params) put_types(p.type, bound);
      put_types(e.lambda->ret, bound);
      put_types(e.lambda->body, bound);
    }
    for (MatchArm& arm : e.arms) {
      if (arm.guard) put_types(*arm.guard, bound);
      if (arm.value) put_types(*arm.value, bound);
    }
  }
  void put_types(Block& block, const std::map<std::string, Type>& bound) const {
    for (auto& held : block.stmts) {
      Stmt& s = *held;
      put_types(s.type, bound);
      if (s.value) put_types(*s.value, bound);
      if (s.value2) put_types(*s.value2, bound);
      if (s.target) put_types(*s.target, bound);
      for (ExprPtr& a : s.args) put_types(*a, bound);
      for (ExprPtr& a : s.operands) put_types(*a, bound);
      for (Modifier& m : s.mods) {
        if (m.arg) put_types(*m.arg, bound);
      }
      for (MatchArm& arm : s.arms) {
        if (arm.guard) put_types(*arm.guard, bound);
        if (arm.body) put_types(*arm.body, bound);
      }
      if (s.body) put_types(*s.body, bound);
      if (s.orelse) put_types(*s.orelse, bound);
    }
  }

  /// How a function made by the checker is named in what is reported inside it.
  static std::string note_for(const FuncDecl& made) {
    if (made.name.rfind("fn#", 0) == 0) return "the `fn` on line " + std::to_string(made.span.line);
    return "`" + (made.name.size() > 80 ? made.name.substr(0, 60) + "..." : made.name) + "`";
  }

  // --- functions handed to functions ------------------------------------------------------
  /// Every expression of a block, the inner ones included (also inside a `fn`).
  template <typename Visit>
  static void each_expr(Expr& e, const Visit& visit) {
    visit(e);
    for (ExprPtr& a : e.args) {
      if (a) each_expr(*a, visit);
    }
    if (e.block) each_expr(*e.block, visit);
    if (e.lambda) each_expr(e.lambda->body, visit);
    for (MatchArm& arm : e.arms) {
      if (arm.guard) each_expr(*arm.guard, visit);
      if (arm.value) each_expr(*arm.value, visit);
    }
  }
  template <typename Visit>
  static void each_expr(Block& block, const Visit& visit) {
    for (auto& held : block.stmts) {
      Stmt& s = *held;
      if (s.value) each_expr(*s.value, visit);
      if (s.value2) each_expr(*s.value2, visit);
      if (s.target) each_expr(*s.target, visit);
      for (ExprPtr& a : s.args) each_expr(*a, visit);
      for (ExprPtr& a : s.operands) each_expr(*a, visit);
      for (Modifier& m : s.mods) {
        if (m.arg) each_expr(*m.arg, visit);
      }
      for (MatchArm& arm : s.arms) {
        if (arm.guard) each_expr(*arm.guard, visit);
        if (arm.body) each_expr(*arm.body, visit);
      }
      if (s.body) each_expr(*s.body, visit);
      if (s.orelse) each_expr(*s.orelse, visit);
    }
  }
  /// The names a block reads or assigns that it does not declare itself, in the order they
  /// are met: what a `fn` takes with it from the function around it. (`own` is a copy for
  /// each block: what a block declares ends with it.) With `calls`, also the names called
  /// as `f(x)`: one of them is a variable that holds a function, or a function.
  static void outside_names(const Expr& e, const std::set<std::string>& own, std::vector<std::string>& used, bool calls = false) {
    const bool named = e.kind == Expr::Kind::Ident || (calls && e.kind == Expr::Kind::Call && e.method == 0);
    if (named && own.count(e.text) == 0 && std::find(used.begin(), used.end(), e.text) == used.end()) {
      used.push_back(e.text);
    }
    for (const ExprPtr& a : e.args) {
      if (a) outside_names(*a, own, used, calls);
    }
    if (e.block) outside_names(*e.block, own, used, calls);
    if (e.lambda) {
      std::set<std::string> inner = own;
      for (const Param& p : e.lambda->params) inner.insert(p.name);
      outside_names(e.lambda->body, std::move(inner), used, calls);
    }
    for (const MatchArm& arm : e.arms) {
      std::set<std::string> inner = own;
      for (const std::string& name : arm.names()) inner.insert(name);
      if (arm.guard) outside_names(*arm.guard, inner, used, calls);
      if (arm.value) outside_names(*arm.value, inner, used, calls);
    }
  }
  /// What a `fn` takes with it: the names `outside_names` finds, and the variables of the
  /// function around it that hold a function and that it calls (`f(x)` reads `f`).
  void taken_names(const Block& body, const std::set<std::string>& own, std::vector<std::string>& used) {
    outside_names(body, own, used);
    std::vector<std::string> called;
    outside_names(body, own, called, true);
    for (const std::string& name : called) {
      if (std::find(used.begin(), used.end(), name) != used.end()) continue;
      const Var* var = find(name);
      if (var != nullptr && var->type.kind == K::Fn) used.push_back(name);
    }
  }
  static void outside_names(const Block& block, std::set<std::string> own, std::vector<std::string>& used, bool calls = false) {
    for (const auto& held : block.stmts) {
      const Stmt& s = *held;
      if (s.value) outside_names(*s.value, own, used, calls);
      if (s.value2) outside_names(*s.value2, own, used, calls);
      if (s.target) outside_names(*s.target, own, used, calls);
      for (const ExprPtr& a : s.args) outside_names(*a, own, used, calls);
      for (const ExprPtr& a : s.operands) outside_names(*a, own, used, calls);
      for (const Modifier& m : s.mods) {
        if (m.arg) outside_names(*m.arg, own, used, calls);
      }
      if (s.kind == Stmt::Kind::Let || s.kind == Stmt::Kind::Var) {
        own.insert(s.name);
      } else if (s.kind == Stmt::Kind::Assign && !s.target && own.count(s.name) == 0 &&
                 std::find(used.begin(), used.end(), s.name) == used.end()) {
        used.push_back(s.name);
      }
      for (const MatchArm& arm : s.arms) {
        std::set<std::string> inner = own;
        for (const std::string& name : arm.names()) inner.insert(name);
        if (arm.guard) outside_names(*arm.guard, inner, used, calls);
        if (arm.body) outside_names(*arm.body, std::move(inner), used, calls);
      }
      if (s.body && (s.kind == Stmt::Kind::ForRange || s.kind == Stmt::Kind::ForIn)) {
        std::set<std::string> inner = own;
        inner.insert(s.name);
        outside_names(*s.body, std::move(inner), used, calls);
      } else if (s.body) {
        outside_names(*s.body, own, used, calls);
      }
      if (s.orelse) outside_names(*s.orelse, own, used, calls);
    }
  }

  /// The type of a place in a variable: `t.rows[i].name`. An error type when it is not one.
  Type place_type(const Expr& e) {
    if (e.kind == Expr::Kind::Ident) {
      const Var* var = find(e.text);
      return var != nullptr ? var->type : make(K::Error);
    }
    if (e.args.empty() || !e.args[0]) return make(K::Error);
    const Type base = e.kind == Expr::Kind::Field || e.kind == Expr::Kind::Index ? place_type(*e.args[0]) : make(K::Error);
    if (e.kind == Expr::Kind::Field && base.kind == K::Struct) {
      const auto st = info.structs.find(base.name);
      if (st == info.structs.end()) return make(K::Error);
      for (const auto& [name, type] : st->second.fields) {
        if (name == e.text) return type;
      }
    }
    if (e.kind == Expr::Kind::Index) {
      if (base.kind == K::Map && base.elem2) return *base.elem2;
      if (base.kind == K::List && base.elem) return *base.elem;
      if (base.kind == K::Vec) return make(K::Float);
    }
    return make(K::Error);
  }

  /// The variables of the function around it that a `fn` changes: it assigns to them,
  /// changes them where they are (`append`, a function that takes them `inout`), or hands
  /// them to a `fn` of its own that does. Those are lent to it; the others it reads as copies.
  void outside_changes(const Expr& e, const std::set<std::string>& own, std::set<std::string>& changed) {
    const auto change = [&](const Expr& place) {
      const std::string root = root_of(place);
      if (!root.empty() && own.count(root) == 0) changed.insert(root);
    };
    if (e.kind == Expr::Kind::InOut && !e.args.empty() && e.args[0]) change(*e.args[0]);
    if (e.kind == Expr::Kind::Call && !e.args.empty() && e.args[0]) {
      const Expr& first = *e.args[0];
      const std::string root = root_of(first);
      if (e.text == "append" || e.text == "pop" || e.text == "clear" || e.text == "erase") {
        change(first);
      } else if (e.method == 1 && !root.empty() && own.count(root) == 0 && find(root) != nullptr) {
        // `v.name(...)` is not settled yet inside a `fn`: the function it will call says whether `v` is changed.
        const std::string owner = owner_name(place_type(first));
        std::string name = e.text;
        if (!owner.empty() && (info.funcs.count(owner + "." + name) != 0 || generics.count(owner + "." + name) != 0)) {
          name = owner + "." + name;
        }
        const auto fn = info.funcs.find(name);
        const auto pattern = generics.find(name);
        if (fn != info.funcs.end() ? fn->second.lends(0)
                                   : pattern != generics.end() && !pattern->second->params.empty() && pattern->second->params[0].inout) {
          changed.insert(root);
        }
      }
    }
    for (const ExprPtr& a : e.args) {
      if (a) outside_changes(*a, own, changed);
    }
    if (e.block) outside_changes(*e.block, own, changed);
    if (e.lambda) {
      std::set<std::string> inner = own;
      for (const Param& p : e.lambda->params) inner.insert(p.name);
      outside_changes(e.lambda->body, std::move(inner), changed);
    }
    for (const MatchArm& arm : e.arms) {
      std::set<std::string> inner = own;
      for (const std::string& name : arm.names()) inner.insert(name);
      if (arm.guard) outside_changes(*arm.guard, inner, changed);
      if (arm.value) outside_changes(*arm.value, inner, changed);
    }
  }
  void outside_changes(const Block& block, std::set<std::string> own, std::set<std::string>& changed) {
    for (const auto& held : block.stmts) {
      const Stmt& s = *held;
      if (s.value) outside_changes(*s.value, own, changed);
      if (s.value2) outside_changes(*s.value2, own, changed);
      if (s.target) outside_changes(*s.target, own, changed);
      for (const ExprPtr& a : s.args) outside_changes(*a, own, changed);
      for (const ExprPtr& a : s.operands) outside_changes(*a, own, changed);
      if (s.kind == Stmt::Kind::Let || s.kind == Stmt::Kind::Var) {
        own.insert(s.name);
      } else if (s.kind == Stmt::Kind::Assign) {
        const std::string root = s.target ? root_of(*s.target) : s.name;
        if (!root.empty() && own.count(root) == 0) changed.insert(root);
      }
      for (const MatchArm& arm : s.arms) {
        std::set<std::string> inner = own;
        for (const std::string& name : arm.names()) inner.insert(name);
        if (arm.guard) outside_changes(*arm.guard, inner, changed);
        if (arm.body) outside_changes(*arm.body, std::move(inner), changed);
      }
      if (s.body && (s.kind == Stmt::Kind::ForRange || s.kind == Stmt::Kind::ForIn)) {
        std::set<std::string> inner = own;
        inner.insert(s.name);
        outside_changes(*s.body, std::move(inner), changed);
      } else if (s.body) {
        outside_changes(*s.body, own, changed);
      }
      if (s.orelse) outside_changes(*s.orelse, own, changed);
    }
  }

  /// Is the variable that travels with a function as its extra `k` lent to it (the function
  /// changes it), rather than copied?
  // --- kernels -----------------------------------------------------------------------------
  /// Looks through a function, and the functions it calls, for what a function run on several
  /// threads at once may not do although it is pure: print, use qubits, or call a function
  /// kept as a value (what that does is not known before the run). `what` says the first
  /// thing found, `where` the function it is done in.
  struct KernelLook {
    const ProgramInfo& info;
    std::set<std::string> seen;
    std::string what;
    std::string where;

    void function(const std::string& name) {
      if (!what.empty() || !seen.insert(name).second) return;
      const auto decl = info.func_decls.find(name);
      if (decl != info.func_decls.end()) block(decl->second->body, name);
    }
    void block(const Block& b, const std::string& in) {
      for (const auto& s : b.stmts) stmt(*s, in);
    }
    void found(const char* thing, const std::string& in) {
      if (!what.empty()) return;
      what = thing;
      where = in;
    }
    void stmt(const Stmt& s, const std::string& in) {
      if (!what.empty()) return;
      switch (s.kind) {
        case Stmt::Kind::Gate:
        case Stmt::Kind::Reset:
        case Stmt::Kind::Delay:
        case Stmt::Kind::Barrier:
        case Stmt::Kind::Box:
        case Stmt::Kind::Channel: found("uses qubits", in); return;
        default: break;
      }
      if (s.value) expr(*s.value, in);
      if (s.value2) expr(*s.value2, in);
      if (s.target) expr(*s.target, in);
      // The statements with arguments or operands are those on qubits, found above, and a
      // message to an actor, which takes `actor_io`: a kernel's functions are pure.
      for (const MatchArm& arm : s.arms) {
        if (arm.guard) expr(*arm.guard, in);
        if (arm.body) block(*arm.body, in);
      }
      if (s.body) block(*s.body, in);
      if (s.orelse) block(*s.orelse, in);
    }
    void expr(const Expr& e, const std::string& in) {
      if (!what.empty()) return;
      if (e.kind == Expr::Kind::Apply) {
        found("calls a function kept as a value", in);
        return;
      }
      if (e.kind == Expr::Kind::Call) {
        if (info.func_decls.count(e.text) != 0) {
          function(e.text);
        } else if (e.text == "print") {
          found("prints", in);
        } else if (e.text == "qubit" || e.text == "qreg") {
          found("uses qubits", in);
        }
      }
      for (const ExprPtr& a : e.args) {
        if (a) expr(*a, in);
      }
      if (e.block) block(*e.block, in);
      for (const MatchArm& arm : e.arms) {
        if (arm.guard) expr(*arm.guard, in);
        if (arm.value) expr(*arm.value, in);
      }
      // A `fn` written here is a function of its own: met where it is called.
    }
  };

  /// An instance of a kernel (`par_collect<Int, fn#1>`): a compiled program calls the
  /// function it was handed on several threads at once, so that function gives a value and
  /// does nothing else. Told at the call that made the instance.
  void check_kernel(const FuncDecl& kernel) {
    const auto made = made_for.find(kernel.name);
    const auto bound = fn_bindings.find(kernel.name);
    if (made == made_for.end() || bound == fn_bindings.end()) return;
    const Span at = made->second.second;
    std::string pattern = plain_name(kernel.name.substr(0, kernel.name.find('<')));
    if (pattern.size() > 6 && pattern.compare(pattern.size() - 6, 6, "_range") == 0) pattern.resize(pattern.size() - 6);  // as written
    const std::string head = "`" + pattern + "` calls the function handed to it on several threads at once: ";
    // What to do instead of changing a variable, or of printing, inside the calls.
    const std::string change_hint = pattern == "par_for"    ? "count or add up in an `Atomic` (`let n = atomic(0);`, `n.fetch_add(1)`)"
                                    : pattern == "par_fold" ? "let the function give the new value: `par_fold` hands it to the next call"
                                                            : "let the function give a value, and change the variable with the list `" + pattern +
                                                                  "` gives back";
    const std::string print_hint = pattern == "par_collect" ? "print the list `par_collect` gives back" : "print before or after the call";
    for (const auto& handed_in : bound->second) {
      const FnValue& handed = handed_in.second;
      const std::string& target = handed.target;
      const auto sig = info.funcs.find(target);
      if (sig == info.funcs.end()) continue;
      if (target.rfind("call#", 0) == 0) {
        error(at, "E0327", head + "what a function kept as a value does is not known before the run, so none is handed to it",
              "hand it a function by its name, or write one in place: `" + pattern + "(xs, fn(x) => x * 2)`");
        continue;
      }
      const auto who_is = [&](const std::string& name) {
        return name.rfind("fn#", 0) == 0 ? std::string("the `fn` handed to it") : "`" + plain_name(name) + "`";
      };
      const std::string who = who_is(target);
      if (sig->second.effects != kPure) {
        error(at, "E0327", head + who + " needs the effect " + effect_names(sig->second.effects) + ", and such a function has none",
              "do what needs the effect before or after the call: the function gives a value and does nothing else");
        continue;
      }
      bool lends = false;
      for (std::size_t k = 0; k < handed.extras.size() && !lends; ++k) {
        if (!lends_extra(handed, k)) continue;
        const auto decl = info.func_decls.find(target);
        const std::size_t index = sig->second.params.size() - handed.extras.size() + k;
        const std::string var = decl != info.func_decls.end() && index < decl->second->params.size() ? decl->second->params[index].name : "a variable";
        error(at, "E0327", head + who + " changes `" + var + "`, a variable of the function around it", change_hint);
        lends = true;
      }
      if (lends) continue;
      KernelLook look{info, {}, {}, {}};
      look.function(target);
      if (look.what.empty()) continue;
      const std::string in = look.where == target ? std::string() : " (in `" + plain_name(look.where) + "`, which it calls)";
      std::string why;
      std::string hint;
      if (look.what == "prints") {
        why = ", and lines printed on several threads at once would come in no fixed order";
        hint = print_hint;
      } else if (look.what == "uses qubits") {
        why = ", and the quantum machine takes the instructions of one program in one order";
        hint = "use the qubits before or after the call";
      } else {
        why = ", and what such a function does is not known before the run";
        hint = "call the function by its name";
      }
      error(at, "E0327", head + who + " " + look.what + in + why, hint);
    }
  }

  bool lends_extra(const FnValue& f, std::size_t k) const {
    const auto sig = info.funcs.find(f.target);
    return sig != info.funcs.end() && sig->second.lends(sig->second.params.size() - f.extras.size() + k);
  }
  /// The argument that carries such a variable: its name, with `inout` in front when lent.
  static ExprPtr extra_argument(const std::string& name, bool lent, const Span& span) {
    auto with = std::make_unique<Expr>();
    with->kind = Expr::Kind::Ident;
    with->span = span;
    with->text = name;
    if (!lent) return with;
    auto lend = std::make_unique<Expr>();
    lend->kind = Expr::Kind::InOut;
    lend->span = span;
    lend->args.push_back(std::move(with));
    return lend;
  }

  /// A `fn` written in place becomes a function of its own. Its parameters take the types
  /// written, or those the parameter it is given to names; the variables it uses from the
  /// function around it become further parameters - a copy of each it only reads, the
  /// caller's own variable (`inout`) for each it changes; it may do what the function
  /// around it may do.
  bool lift(const Expr& a, const FuncDecl& pattern, const Param& param, std::map<std::string, Type>& bound, FnValue& out) {
    const FuncDecl& lam = *a.lambda;
    const TypeRef& want = param.type;
    if (lam.params.size() != want.fn_params.size()) {
      error(a.span, "E0303",
            "this `fn` takes " + std::to_string(lam.params.size()) + " value(s), but `" + param.name + "` of `" + pattern.name +
                "` is called with " + std::to_string(want.fn_params.size()) + ": " + want.str());
      return false;
    }
    auto made = std::make_unique<FuncDecl>();
    do {
      made->name = "fn#" + std::to_string(++lambdas_made);
    } while (info.funcs.count(made->name) != 0);  // a program checked before holds those made then
    made->instance = true;
    made->span = lam.span;
    std::set<std::string> own;
    for (std::size_t j = 0; j < lam.params.size(); ++j) {
      Param p = lam.params[j];
      if (p.type.empty()) {
        TypeRef type = want.fn_params[j];
        put_types(type, bound);
        if (mentions_param(pattern, type)) {
          error(p.span, "E0322", "the type of `" + p.name + "` is not known here: the arguments before this `fn` do not tell it",
                "write it: `fn(" + p.name + ": Int) ...`");
          return false;
        }
        type.span = p.span;
        p.type = std::move(type);
      }
      own.insert(p.name);
      made->params.push_back(std::move(p));
    }
    std::vector<std::string> used;
    taken_names(lam.body, own, used);
    std::set<std::string> changed;
    outside_changes(lam.body, own, changed);
    // A function the function around it was handed, handed on inside the `fn`: it goes
    // along, and so does what travels with it - lent, where that function changes it.
    std::map<std::string, FnValue> inner;
    for (std::size_t k = 0; k < used.size(); ++k) {
      const std::string name = used[k];
      const auto handed = fn_now.find(name);
      if (find(name) != nullptr || handed == fn_now.end()) continue;
      inner[name] = handed->second;
      const std::vector<std::string>& extras = handed->second.extras;
      for (std::size_t x = 0; x < extras.size(); ++x) {
        if (std::find(used.begin(), used.end(), extras[x]) == used.end()) used.push_back(extras[x]);
        if (lends_extra(handed->second, x)) changed.insert(extras[x]);
      }
    }
    for (const std::string& name : used) {
      const Var* var = find(name);
      if (var == nullptr) continue;  // a constant, a function, or a mistake the check of the body reports
      if (affine(var->type) || !stands_for(var->type)) {
        error(a.span, "E0323", "a `fn` cannot take `" + name + "` (" + var->type.str() + ") with it",
              "it reads and changes the variables of the function around it; hand this one to the function as an argument");
        return false;
      }
      Param p;
      p.name = name;
      p.type = written(var->type, a.span);
      p.span = a.span;
      // A variable the `fn` changes is the function's own, lent for the call. One that cannot
      // be changed there (a `let`, a parameter) goes as a copy: the check of the body says so.
      p.inout = changed.count(name) != 0 && var->is_mutable;
      if (!p.inout) taken_by[made->name].insert(name);
      made->params.push_back(std::move(p));
      out.extras.push_back(name);
    }
    made->body = std::move(copy(lam)->body);
    bool gives_nothing = false;
    if (!lam.ret.empty()) {
      made->ret = lam.ret;
    } else if (!want.elem) {
      gives_nothing = true;
    } else {
      TypeRef type = *want.elem;
      put_types(type, bound);
      if (!mentions_param(pattern, type)) {
        made->ret = std::move(type);
      } else if (lam.arrow && made->body.stmts.size() == 1 && made->body.stmts[0]->value) {
        // The value it gives tells the type: checked once, quietly, with the parameters in scope.
        const Scopes saved = scopes;
        const std::map<std::string, FnValue> saved_fns = fn_now;
        fn_now = inner;
        scopes.assign(1, {});
        scopes.emplace_back();
        ++silent;
        for (const Param& p : made->params) {
          Var var;
          var.type = resolve(p.type);
          var.is_mutable = p.inout;
          scopes.back()[p.name] = std::move(var);
        }
        const Type gives = expr_type(*made->body.stmts[0]->value);
        --silent;
        scopes = saved;
        fn_now = saved_fns;
        if (!stands_for(gives)) {
          error(a.span, "E0322", "the type of what this `fn` gives is not known here", "write it: `fn(...) -> Int => ...`");
          return false;
        }
        made->ret = written(gives, a.span);
      } else {
        error(a.span, "E0322", "the type of what this `fn` gives is not known here", "write it: `fn(...) -> Int { ... }`");
        return false;
      }
    }
    // `fn(x) => print(x)` where nothing is expected back: the value is computed and dropped.
    if (gives_nothing && lam.arrow && made->body.stmts.size() == 1) made->body.stmts[0]->kind = Stmt::Kind::ExprStmt;
    out.target = made->name;
    made_for[made->name] = {instance_name, a.span};
    if (!inner.empty()) fn_bindings[made->name] = std::move(inner);
    // It may do what the function around it may do, and its effects are those it has: the
    // function made for it, and the value it may be kept as, need no more than it does.
    const unsigned may = allowed;
    made->effects = effects_of(*made) & may;
    made->has_effects = true;
    const std::string saved_note = instance_note;
    instance_note = note_for(*made);
    info.funcs[made->name] = signature(*made, kPure);
    instance_note = saved_note;
    info.func_decls[made->name] = made.get();
    fresh->push_back(std::move(made));
    return true;
  }

  /// Whether an argument is a function rather than a value: a `fn`, or the name of one.
  bool names_function(const Expr& a) {
    if (a.kind == Expr::Kind::Lambda) return true;
    std::string name;
    if (a.kind == Expr::Kind::Ident) {
      name = a.text;
    } else if (a.kind == Expr::Kind::Field && a.args[0]->kind == Expr::Kind::Ident && find(a.args[0]->text) == nullptr) {
      name = a.args[0]->text + "." + a.text;
    }
    return !name.empty() && find(name) == nullptr && (info.funcs.count(name) != 0 || generics.count(name) != 0 || fn_now.count(name) != 0);
  }

  /// The argument for a parameter of type `Fn(...)`: the name of a function, a function the
  /// current function was handed itself, or a `fn` written in place. What the function
  /// takes and gives tells the pattern's open types.
  bool function_argument(const Expr& a, const FuncDecl& pattern, const Param& param, std::map<std::string, Type>& bound, FnValue& out) {
    const TypeRef& want = param.type;
    std::string name;
    if (a.kind == Expr::Kind::Ident) {
      name = a.text;
    } else if (a.kind == Expr::Kind::Field && a.args[0]->kind == Expr::Kind::Ident && find(a.args[0]->text) == nullptr &&
               owns_functions(a.args[0]->text)) {
      name = a.args[0]->text + "." + a.text;  // Tally.size
    }
    if (a.kind == Expr::Kind::Lambda) {
      if (fresh == nullptr || !lift(a, pattern, param, bound, out)) return false;
    } else if (a.kind == Expr::Kind::Ident && find(name) == nullptr && fn_now.count(name) != 0) {
      out = fn_now.at(name);
    } else if (!name.empty() && find(name) == nullptr && info.funcs.count(name) != 0) {
      out.target = name;
    } else {
      // A value where a function belongs. A mistake in the value itself (a name that is not
      // declared) is reported by the caller, and is enough.
      const Scopes saved = scopes;
      ++silent;
      const Type got = generics.count(name) != 0 ? make(K::Unit) : expr_type(a.kind == Expr::Kind::InOut ? *a.args[0] : a);
      --silent;
      scopes = saved;
      if (got.kind == K::Fn && a.kind == Expr::Kind::Ident && fresh != nullptr) {
        // A variable that holds a function: the parameter stands for the call of that value,
        // and the value travels along.
        out.target = value_caller(got, a.span);
        out.extras.push_back(a.text);
      } else if (got.kind == K::Fn) {
        error(a.span, "E0323", "`" + param.name + "` of `" + pattern.name + "` takes a function by its name, a `fn`, or a variable that holds one",
              "put this value in a variable first: `let f = " + format(a) + ";`");
        return false;
      } else if (got.kind != K::Error) {
        error(a.span, "E0323", "`" + param.name + "` of `" + pattern.name + "` takes a function: " + want.str(),
              generics.count(name) != 0 ? "`" + name + "` has open types of its own: wrap it, `fn(x) => " + name + "(x)`"
                                        : "give the name of a function, or write one in place: `fn(x) => x + 1`");
      }
      if (out.target.empty()) return false;
    }
    const FuncSig& sig = info.funcs.at(out.target);
    const std::size_t takes = want.fn_params.size();
    if (sig.params.size() != takes + out.extras.size()) {
      error(a.span, "E0303",
            "`" + out.target + "` takes " + std::to_string(sig.params.size() - out.extras.size()) + " argument(s), but `" + param.name +
                "` of `" + pattern.name + "` is called with " + std::to_string(takes) + ": " + want.str());
      return false;
    }
    for (std::size_t j = 0; j < takes; ++j) {
      if (sig.lends(j)) {
        error(a.span, "E0323", "`" + out.target + "` changes its argument " + std::to_string(j + 1) + " (`inout`): a function handed to a function takes values");
        return false;
      }
      bind(pattern, want.fn_params[j], sig.params[j].second, bound);
    }
    if (want.elem) bind(pattern, *want.elem, sig.ret, bound);
    return true;
  }

  /// A call of a pattern - a function with type parameters, or with parameters that take
  /// functions: tells the types from the arguments, makes the function for these types and
  /// functions if this is their first use, and turns the call into a call of it. From
  /// there on it is a call of an ordinary function.
  bool instantiate(const Expr& written_call, const FuncDecl& pattern) {
    Expr& e = const_cast<Expr&>(written_call);  // the tree is the caller's own; see settle_call
    const bool method = e.method == 2;
    // What the place this call's result goes to says about it (see flow); none for most calls.
    const bool has_want = wanted_for == &e;
    const Type want_result = has_want ? wanted : make(K::Error);
    wanted_for = nullptr;
    if (e.args.size() != pattern.params.size()) {
      error(e.span, "E0303",
            "`" + pattern.name + "` takes " + std::to_string(pattern.params.size() - (method ? 1 : 0)) + " argument(s)" +
                (method ? " after the value in front" : "") + ", found " + std::to_string(e.args.size() - (method ? 1 : 0)));
      return false;
    }
    std::map<std::string, Type> bound;
    for (int pass = 0; pass < 2; ++pass) {  // a bare number last: `largest(xs, 0)` takes the type of the list's items
      for (std::size_t i = 0; i < e.args.size(); ++i) {
        const Expr& a = e.args[i]->kind == Expr::Kind::InOut ? *e.args[i]->args[0] : *e.args[i];
        if (pattern.params[i].type.is_fn) continue;  // after the values: see below
        if ((pass == 1) != literal_only(a) || !mentions_param(pattern, pattern.params[i].type)) continue;
        Type got;
        ++silent;
        if (plain_read(a)) {
          got = expr_type(a);
        } else {
          const Scopes saved = scopes;
          got = expr_type(a);
          scopes = saved;
        }
        --silent;
        bind(pattern, pattern.params[i].type, got, bound);
      }
    }
    // A name no argument told: the place the result goes to tells it, when the result names it
    // (`var s: Stack<Int> = Stack.new();`).
    if (has_want && !pattern.ret.empty()) bind(pattern, pattern.ret, want_result, bound);
    // The functions handed in, in order: each may tell types the later ones need.
    std::vector<FnValue> handed(pattern.params.size());
    bool hands_functions = false;
    for (std::size_t i = 0; i < e.args.size(); ++i) {
      if (!pattern.params[i].type.is_fn) continue;
      hands_functions = true;
      if (!function_argument(*e.args[i], pattern, pattern.params[i], bound, handed[i])) return false;
    }
    std::string name = pattern.name + "<";
    std::string sep;
    for (std::size_t i = 0; i < pattern.type_params.size(); ++i) {
      const auto it = bound.find(pattern.type_params[i]);
      if (it == bound.end()) {
        error(e.span, "E0322", "this call does not say what `" + pattern.type_params[i] + "` of `" + pattern.name + "` is",
              "a type is told by an argument whose parameter names it, or by the place the result goes to when the result names "
              "it; an empty list, a `None` or a `map()` alone does not say");
        return false;
      }
      name += sep + it->second.str();
      sep = ", ";
    }
    if (!meets_bounds(pattern.name, pattern.type_params, pattern.type_bounds, bound, e.span)) return false;
    // Each function is what its parameter says, now that the types are known.
    for (std::size_t i = 0; i < e.args.size(); ++i) {
      if (!pattern.params[i].type.is_fn) continue;
      TypeRef want = pattern.params[i].type;
      put_types(want, bound);
      const FuncSig& sig = info.funcs.at(handed[i].target);
      const bool written_in_place = e.args[i]->kind == Expr::Kind::Lambda;
      const std::string who = written_in_place ? "this `fn`" : "`" + handed[i].target + "`";
      bool fits_it = true;
      for (std::size_t j = 0; j < want.fn_params.size(); ++j) {
        const Type takes = resolve(want.fn_params[j]);
        if (takes.kind != K::Error && sig.params[j].second.kind != K::Error && !(takes == sig.params[j].second)) {
          error(e.args[i]->span, "E0302",
                who + " takes a " + sig.params[j].second.str() + " as argument " + std::to_string(j + 1) + ", but `" +
                    pattern.params[i].name + "` of `" + pattern.name + "` is called with a " + takes.str());
          fits_it = false;
        }
      }
      const Type gives = want.elem ? resolve(*want.elem) : make(K::Unit);
      if (gives.kind != K::Error && sig.ret.kind != K::Error && !(gives == sig.ret)) {
        error(e.args[i]->span, "E0302",
              who + " gives " + (sig.ret.kind == K::Unit ? std::string("nothing") : "a " + sig.ret.str()) + ", but `" +
                  pattern.params[i].name + "` of `" + pattern.name + "` is to give " +
                  (gives.kind == K::Unit ? std::string("nothing") : "a " + gives.str()));
        fits_it = false;
      }
      if (!fits_it) return false;
      name += sep + handed[i].target;
      sep = ", ";
    }
    name += ">";
    if (info.funcs.count(name) == 0) {
      if (fresh == nullptr || ++instances_made > 2000 || name.size() > 1024) {
        error(e.span, "E0322", "`" + pattern.name + "` is used with types that keep growing, or with more than 2000 sets of types",
              "a function that calls itself with a larger type each time would never be finished");
        return false;
      }
      std::unique_ptr<FuncDecl> made = copy(pattern);
      made->name = name;
      made->type_params.clear();
      made->instance = true;
      for (Param& p : made->params) put_types(p.type, bound);
      put_types(made->ret, bound);
      put_types(made->body, bound);
      if (hands_functions) {
        // The parameters that took functions go; what travels with each function comes
        // after the others. Calls of such a parameter become calls of the function.
        std::map<std::string, FnValue> inner;
        std::vector<Param> kept;
        unsigned effects = pattern.has_effects ? pattern.effects : kPure;
        for (std::size_t i = 0; i < pattern.params.size(); ++i) {
          if (!pattern.params[i].type.is_fn) kept.push_back(made->params[i]);
        }
        for (std::size_t i = 0; i < pattern.params.size(); ++i) {
          if (!pattern.params[i].type.is_fn) continue;
          const FuncSig& sig = info.funcs.at(handed[i].target);
          const std::size_t takes = pattern.params[i].type.fn_params.size();
          FnValue in;
          in.target = handed[i].target;
          for (std::size_t k = 0; k < handed[i].extras.size(); ++k) {
            Param p;
            p.name = pattern.params[i].name + "#" + std::to_string(k);  // no name a program can write
            p.type = written(sig.params[takes + k].second, pattern.params[i].span);
            p.span = pattern.params[i].span;
            p.inout = sig.lends(takes + k);  // the variable a `fn` changes comes through as the caller's own
            in.extras.push_back(p.name);
            kept.push_back(std::move(p));
          }
          effects |= sig.effects;
          inner[pattern.params[i].name] = std::move(in);
        }
        made->params = std::move(kept);
        made->effects = effects;
        made->has_effects = true;
        each_expr(made->body, [&inner, this](Expr& x) {
          if (x.kind != Expr::Kind::Call) return;
          const auto it = inner.find(x.text);
          if (it == inner.end()) return;
          x.text = it->second.target;
          if (x.method == 1) x.method = 2;  // `v.f()`: the function handed in, with `v` first; no function of v's type is looked for
          for (std::size_t k = 0; k < it->second.extras.size(); ++k) {
            x.args.push_back(extra_argument(it->second.extras[k], lends_extra(it->second, k), x.span));
            if (!x.names.empty()) x.names.emplace_back();
          }
        });
        fn_bindings[name] = std::move(inner);
      }
      made_for[name] = {instance_name, e.span};
      const std::string saved_note = instance_note;
      instance_note = note_for(*made);
      info.funcs[name] = signature(*made, kPure);
      instance_note = saved_note;
      info.func_decls[name] = made.get();
      fresh->push_back(std::move(made));
    }
    if (hands_functions) {
      // The call keeps its values; what travels with each function follows them.
      e.written = copy(e);
      std::vector<ExprPtr> args;
      for (std::size_t i = 0; i < e.args.size(); ++i) {
        if (!pattern.params[i].type.is_fn) args.push_back(std::move(e.args[i]));
      }
      for (std::size_t i = 0; i < handed.size(); ++i) {
        if (!pattern.params[i].type.is_fn) continue;
        for (std::size_t k = 0; k < handed[i].extras.size(); ++k) {
          args.push_back(extra_argument(handed[i].extras[k], lends_extra(handed[i], k), e.span));
        }
      }
      e.args = std::move(args);
      if (!e.names.empty()) e.names.resize(e.args.size());
    }
    e.text = name;
    return true;
  }

  // --- functions kept as values -----------------------------------------------------------
  /// The type of a function as a value: what it takes before what travels with it (the last
  /// `taken` of its parameters), what it gives, what it may do.
  static Type fn_type(const FuncSig& sig, std::size_t taken) {
    Type t = make(K::Fn);
    for (std::size_t j = 0; j + taken < sig.params.size(); ++j) {
      if (sig.params[j].second.kind == K::Error) return make(K::Error);
      t.params.push_back(sig.params[j].second);
    }
    if (sig.ret.kind == K::Error) return make(K::Error);
    if (sig.ret.kind != K::Unit) t.elem = std::make_shared<Type>(sig.ret);
    t.effects = sig.effects;
    return t;
  }
  /// The function an expression names: `double`, `Tally.size`. Empty when it names none.
  std::string function_name(const Expr& a) {
    if (a.kind == Expr::Kind::Ident) return a.text;
    if (a.kind == Expr::Kind::Field && a.args[0]->kind == Expr::Kind::Ident && find(a.args[0]->text) == nullptr &&
        owns_functions(a.args[0]->text)) {
      return a.args[0]->text + "." + a.text;
    }
    return {};
  }
  static ExprPtr name_expr(const std::string& name, const Span& span) {
    auto e = std::make_unique<Expr>();
    e->kind = Expr::Kind::Ident;
    e->span = span;
    e->text = name;
    return e;
  }
  /// What a `fn` may do when no place says it: its body is checked once, quietly, with every
  /// effect allowed, and what it needed is the answer.
  unsigned effects_of(FuncDecl& made) {
    made.effects = kAllEffects;
    made.has_effects = true;
    // The statement around the `fn` is in the middle of its own check: what that check holds
    // about the statement is put back afterwards.
    const unsigned saved = needed_now;
    const Expr* const saved_mutator = mutator_ok;
    const Expr* const saved_lend = lend_ok;
    const Expr* const saved_wanted_for = wanted_for;
    const Type saved_wanted = wanted;
    const bool saved_box = in_box;
    std::vector<std::vector<Scopes>> saved_loops;
    saved_loops.swap(loop_exits);
    needed_now = kPure;
    in_box = false;
    ++silent;
    const FuncSig sig = signature(made, kPure);
    check_function(made, sig, "def", "this `fn`", nullptr);
    --silent;
    const unsigned needed = needed_now;
    needed_now = saved;
    mutator_ok = saved_mutator;
    lend_ok = saved_lend;
    wanted_for = saved_wanted_for;
    wanted = saved_wanted;
    in_box = saved_box;
    loop_exits.swap(saved_loops);
    return needed;
  }
  /// A `fn` written where a value is used becomes a function of its own, and the value is
  /// that function with a copy of each variable it reads from the function around it. Its
  /// parameters take the types written, or those of the place it goes to (`want`). `at` is
  /// the expression the value is made at.
  Type lambda_value(const Expr& a, const Type* want, const Expr& at) {
    const FuncDecl& lam = *a.lambda;
    const bool typed = want != nullptr && want->kind == K::Fn;
    // A body is checked more than once (a loop, a `fn` whose effects are found first): the
    // expression keeps the function made for it the first time.
    if (const auto before = info.fn_values.find(&at); before != info.fn_values.end()) {
      const auto sig = info.funcs.find(before->second.target);
      if (sig != info.funcs.end() && sig->first.rfind("fn#", 0) == 0) return fn_type(sig->second, before->second.taken.size());
    }
    // `fresh` is set for as long as a program is checked, so the function made here has a home.
    if (typed && lam.params.size() != want->params.size()) {
      error(a.span, "E0303",
            "this `fn` takes " + std::to_string(lam.params.size()) + " value(s), but a " + want->str() + " is called with " +
                std::to_string(want->params.size()));
      return make(K::Error);
    }
    auto made = std::make_unique<FuncDecl>();
    do {
      made->name = "fn#" + std::to_string(++lambdas_made);
    } while (info.funcs.count(made->name) != 0);  // a program checked before holds those made then
    made->instance = true;
    made->span = lam.span;
    std::set<std::string> own;
    for (std::size_t j = 0; j < lam.params.size(); ++j) {
      Param p = lam.params[j];  // never `inout`: the parser takes that only of a function
      if (p.type.empty()) {
        if (!typed) {
          error(p.span, "E0322", "the type of `" + p.name + "` is not known here",
                "write it: `fn(" + p.name + ": Int) ...`, or say the type of the place the `fn` goes to");
          return make(K::Error);
        }
        p.type = written(want->params[j], p.span);
      }
      own.insert(p.name);
      made->params.push_back(std::move(p));
    }
    std::vector<std::string> used;
    taken_names(lam.body, own, used);
    std::set<std::string> changed;
    outside_changes(lam.body, own, changed);
    // A function the function around it was handed, used inside the `fn`: it goes along with
    // what travels with it. One that changes a variable is lent it for a call, and cannot.
    std::map<std::string, FnValue> inner;
    for (std::size_t k = 0; k < used.size(); ++k) {
      const std::string name = used[k];
      const auto handed = fn_now.find(name);
      if (find(name) != nullptr || handed == fn_now.end()) continue;
      const std::vector<std::string>& extras = handed->second.extras;
      for (std::size_t x = 0; x < extras.size(); ++x) {
        if (lends_extra(handed->second, x)) {
          error(a.span, "E0325", "this `fn` calls `" + name + "`, a function that changes a variable of the function it was written in: it cannot be kept",
                "such a function is lent the variable for one call");
          return make(K::Error);
        }
        if (std::find(used.begin(), used.end(), extras[x]) == used.end()) used.push_back(extras[x]);
      }
      inner[name] = handed->second;
    }
    std::vector<std::string> taken;
    for (const std::string& name : used) {
      const Var* var = find(name);
      if (var == nullptr) continue;  // a constant, a function, or a mistake the check of the body reports
      if (affine(var->type) || !stands_for(var->type)) {
        error(a.span, "E0323", "a `fn` cannot take `" + name + "` (" + var->type.str() + ") with it",
              "a `fn` that is kept takes a copy of each variable it reads");
        return make(K::Error);
      }
      if (changed.count(name) != 0 && var->is_mutable) {
        error(a.span, "E0325", "this `fn` changes `" + name + "`, a variable of the function around it: it cannot be kept",
              "a `fn` that is kept takes a copy of what it reads; one handed straight to a function is lent the variable for that call");
        return make(K::Error);
      }
      Param p;
      p.name = name;
      p.type = written(var->type, a.span);
      p.span = a.span;
      taken_by[made->name].insert(name);
      made->params.push_back(std::move(p));
      taken.push_back(name);
    }
    made->body = std::move(copy(lam)->body);
    if (!inner.empty()) fn_bindings[made->name] = inner;
    made_for[made->name] = {instance_name, a.span};
    bool gives_nothing = false;
    bool unknown = false;
    if (!lam.ret.empty()) {
      made->ret = lam.ret;
    } else if (typed && !(want->elem && want->elem->kind == K::Any && lam.arrow)) {  // Any: what the body gives says
      if (want->elem) {
        made->ret = written(*want->elem, a.span);
      } else {
        gives_nothing = true;
      }
    } else if (lam.arrow && made->body.stmts.size() == 1 && made->body.stmts[0]->value) {
      // The value it gives tells the type: checked once, quietly, with the parameters in scope.
      const Scopes saved = scopes;
      const std::map<std::string, FnValue> saved_fns = fn_now;
      const unsigned saved_needed = needed_now;
      fn_now = inner;
      scopes.assign(1, {});
      scopes.emplace_back();
      ++silent;
      for (const Param& p : made->params) {
        Var var;
        var.type = resolve(p.type);
        scopes.back()[p.name] = std::move(var);
      }
      const Type gives = expr_type(*made->body.stmts[0]->value);
      --silent;
      scopes = saved;
      fn_now = saved_fns;
      needed_now = saved_needed;
      if (gives.kind == K::Unit) {
        gives_nothing = true;
      } else if (gives.kind == K::Error) {
        unknown = true;  // the check of the body says what is wrong with it
        gives_nothing = true;
      } else if (!stands_for(gives)) {
        error(a.span, "E0322", "the type of what this `fn` gives is not known here", "write it: `fn(...) -> Int => ...`");
        return make(K::Error);
      } else {
        made->ret = written(gives, a.span);
      }
    } else {
      gives_nothing = true;
    }
    // `fn(x) => print(x)` where nothing is given back: the value is computed and dropped.
    if (gives_nothing && lam.arrow && made->body.stmts.size() == 1) made->body.stmts[0]->kind = Stmt::Kind::ExprStmt;
    const unsigned effects = typed ? want->effects : effects_of(*made);
    made->effects = effects;
    made->has_effects = true;
    const std::string saved_note = instance_note;
    instance_note = note_for(*made);
    const FuncSig sig = signature(*made, kPure);
    instance_note = saved_note;
    info.funcs[made->name] = sig;
    info.func_decls[made->name] = made.get();
    info.fn_values[&at] = ProgramInfo::FnMake{made->name, taken};
    fresh->push_back(std::move(made));
    return unknown ? make(K::Error) : fn_type(sig, taken.size());
  }
  /// `fn(arg#1, ...) => callee(arg#1, ...)` for a function with open types: the `fn` whose
  /// parameter types the place says.
  static ExprPtr call_in_fn(const std::string& callee, std::size_t n, const Span& span) {
    auto lam = std::make_unique<Expr>();
    lam->kind = Expr::Kind::Lambda;
    lam->span = span;
    lam->lambda = std::make_unique<FuncDecl>();
    lam->lambda->span = span;
    lam->lambda->arrow = true;
    auto call = std::make_unique<Expr>();
    call->kind = Expr::Kind::Call;
    call->span = span;
    call->text = callee;
    for (std::size_t i = 0; i < n; ++i) {
      Param p;
      p.name = "arg#" + std::to_string(i + 1);  // no name a program can write
      p.span = span;
      lam->lambda->params.push_back(p);
      call->args.push_back(name_expr(p.name, span));
    }
    auto gives = std::make_unique<Stmt>();
    gives->kind = Stmt::Kind::Return;
    gives->span = span;
    gives->value = std::move(call);
    lam->lambda->body.stmts.push_back(std::move(gives));
    return lam;
  }
  /// An expression that gives a function as a value: a `fn`, or the name of a function (one
  /// declared, or one the current function was handed). `want` is the type of the place it
  /// goes to, when that is a function type.
  Type function_value(const Expr& e, const Type* want) {
    if (e.kind == Expr::Kind::Lambda) return lambda_value(e, want, e);
    const std::string name = function_name(e);
    if (e.kind == Expr::Kind::Ident && fn_now.count(name) != 0) {
      const FnValue handed = fn_now.at(name);
      for (std::size_t k = 0; k < handed.extras.size(); ++k) {
        if (lends_extra(handed, k)) {
          error(e.span, "E0325", "the function handed in as `" + name + "` changes a variable of the function it was written in: it cannot be kept",
                "such a function is lent the variable for one call; a `fn` that only reads what is around it can be kept");
          return make(K::Error);
        }
      }
      info.fn_values[&e] = ProgramInfo::FnMake{handed.target, handed.extras};
      return fn_type(info.funcs.at(handed.target), handed.extras.size());
    }
    if (const auto fn = info.funcs.find(name); fn != info.funcs.end()) {
      const FuncSig& sig = fn->second;
      if (sig.lends_any()) {
        error(e.span, "E0325", "`" + name + "` changes an argument where it is (`inout`): a function kept as a value takes values",
              "write a `fn` around it that takes the value and gives the changed one back");
        return make(K::Error);
      }
      for (const auto& [pname, type] : sig.params) {
        if (affine(type) || type.kind == K::File || (type.kind != K::Error && !stands_for(type))) {
          error(e.span, "E0325", "`" + name + "` takes a " + type.str() + ": it is called by its name, not kept as a value");
          return make(K::Error);
        }
      }
      if (sig.ret.kind != K::Unit && sig.ret.kind != K::Error && (affine(sig.ret) || !stands_for(sig.ret))) {
        error(e.span, "E0325", "`" + name + "` gives a " + sig.ret.str() + ": it is called by its name, not kept as a value");
        return make(K::Error);
      }
      info.fn_values[&e] = ProgramInfo::FnMake{name, {}};
      return fn_type(sig, 0);
    }
    if (generics.count(name) != 0) {
      if (want == nullptr || want->kind != K::Fn) {
        error(e.span, "E0322", "`" + name + "` has open types: the place it is kept in says them",
              "say the type of the place: `let f: Fn(Int) -> Int = " + name + ";`");
        return make(K::Error);
      }
      const ExprPtr around = call_in_fn(name, want->params.size(), e.span);
      return lambda_value(*around, want, e);
    }
    return make(K::Error);
  }
  /// The function that calls a function value of this type: `call#Fn(Int) -> Int(arg#1, f#)`.
  /// It is what a parameter of type `Fn(...)` stands for when a value is handed to it, with
  /// the value travelling along; one for each type, whatever value is handed in.
  std::string value_caller(const Type& fn, const Span& span) {
    const std::string name = "call#" + fn.str();
    if (info.funcs.count(name) != 0) return name;
    auto made = std::make_unique<FuncDecl>();
    made->name = name;
    made->instance = true;
    made->span = span;
    auto call = std::make_unique<Expr>();
    call->kind = Expr::Kind::Apply;
    call->span = span;
    call->args.push_back(name_expr("f#", span));
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
      Param p;
      p.name = "arg#" + std::to_string(i + 1);
      p.type = written(fn.params[i], span);
      p.span = span;
      call->args.push_back(name_expr(p.name, span));
      made->params.push_back(std::move(p));
    }
    Param value;
    value.name = "f#";
    value.type = written(fn, span);
    value.span = span;
    made->params.push_back(std::move(value));
    auto does = std::make_unique<Stmt>();
    does->kind = fn.elem ? Stmt::Kind::Return : Stmt::Kind::ExprStmt;
    does->span = span;
    does->value = std::move(call);
    made->body.stmts.push_back(std::move(does));
    if (fn.elem) made->ret = written(*fn.elem, span);
    made->effects = fn.effects;
    made->has_effects = true;
    made_for[name] = {instance_name, span};
    info.funcs[name] = signature(*made, kPure);
    info.func_decls[name] = made.get();
    fresh->push_back(std::move(made));
    return name;
  }
  /// `f(args)` where `f` holds a function: what the function takes, gives and may do is in
  /// the type of the value.
  Type apply_type(const Expr& e) {
    const Type callee = check_expr(*e.args[0]);
    const auto rest = [&e, this]() {
      for (std::size_t i = 1; i < e.args.size(); ++i) check_expr(e.args[i]->kind == Expr::Kind::InOut ? *e.args[i]->args[0] : *e.args[i]);
    };
    if (callee.kind == K::Error || callee.kind == K::Any) {
      rest();
      return make(K::Error);
    }
    if (callee.kind != K::Fn) {
      error(e.args[0]->span, "E0302", "only a function is called, and this is a " + callee.str());
      rest();
      return make(K::Error);
    }
    const Type gives = callee.elem ? *callee.elem : make(K::Unit);
    if (e.args.size() - 1 != callee.params.size()) {
      error(e.span, "E0303",
            "this function takes " + std::to_string(callee.params.size()) + " argument(s), found " + std::to_string(e.args.size() - 1) +
                ": " + callee.str());
      rest();
      return gives;
    }
    for (std::size_t i = 0; i < callee.params.size(); ++i) {
      const Expr& a = *e.args[i + 1];
      if (a.kind == Expr::Kind::InOut) {
        error(a.span, "E0320", "a function kept as a value takes values: nothing is lent to it");
        check_expr(*a.args[0]);
        continue;
      }
      expect_type(a, callee.params[i], "argument " + std::to_string(i + 1) + " of this function");
    }
    if (callee.effects != kPure) need(callee.effects, &e, e.span, "calling this function");
    return gives;
  }
  /// `f(args)` as it was parsed, a call by name, where `f` is a variable that holds a
  /// function: the call becomes the call of that value.
  bool calls_value(const Expr& written) {
    if (written.method != 0) return false;
    const std::string plain = plain_name(written.text);
    const Var* var = find(plain);
    if (var == nullptr || var->type.kind != K::Fn) return false;
    Expr& e = const_cast<Expr&>(written);  // the tree is the caller's own; see settle_call
    if (!e.names.empty()) {
      error(e.span, "E0303", "a function kept as a value takes its arguments in order, without names");
      e.names.clear();
    }
    e.kind = Expr::Kind::Apply;
    e.args.insert(e.args.begin(), name_expr(plain, e.span));
    e.text.clear();
    return true;
  }

  // --- expressions --------------------------------------------------------------------
  Type remember(const Expr& e, Type t) {
    info.expr_types[&e] = t;
    return t;
  }

  Type check_expr(const Expr& e) { return remember(e, expr_type(e)); }

  /// Checks `e` where a value of type `want` is expected. A list literal takes
  /// the expected list type, and an Int that becomes a Float is noted (widen).
  /// An integer literal where a fixed-width integer is expected is a constant of that type.
  bool adapt_literal(const Expr& e, const Type& want) {
    bool negative = false;
    std::uint64_t magnitude = 0;
    if (numeric_standin(want) && int_literal(e, negative, magnitude)) {
      // A whole number where a name that stands for a number type is wanted: it fits each of
      // them (an I8 ends at 127; a U8 has no number below 0).
      if ((negative && magnitude != 0) || magnitude > 127) {
        error(e.span, "E0102", "the value " + format(e) + " does not fit every type `" + want.name + "` may stand for",
              "a whole number from 0 to 127 fits each type that has `Number`, an I8 and a U8 too; take another as an argument");
      }
      info.expr_types[&e] = want;
      if (e.kind == Expr::Kind::Unary) info.expr_types[e.args[0].get()] = want;
      return true;
    }
    uint128 wide = 0;
    if (!want.fixed() || !wide_literal(e, negative, wide)) return false;
    const int bits = want.bits();
    const uint128 one = 1;
    bool ok = false;
    if (want.is_unsigned()) {
      ok = (!negative || wide == 0) && (bits == 128 || wide < (one << bits));
    } else {
      const uint128 limit = one << (bits - 1);
      ok = negative ? wide <= limit : wide < limit;
    }
    if (!ok) {
      error(e.span, "E0102", "the value " + format(e) + " does not fit in a " + want.str() + " (" + range_text(want) + ")");
    }
    info.expr_types[&e] = want;
    if (e.kind == Expr::Kind::Unary) info.expr_types[e.args[0].get()] = want;
    return true;
  }

  /// An expression made of integer literals only: `1 << 3`, `-(2 + 4)`, `~0xff`. Next to an
  /// integer of a fixed width it is a constant of that type, as a single literal is.
  static bool literal_only(const Expr& e) {
    bool negative = false;
    uint128 magnitude = 0;
    if (wide_literal(e, negative, magnitude)) return true;
    if (e.kind == Expr::Kind::Unary && (e.text == "-" || e.text == "~")) return literal_only(*e.args[0]);
    if (e.kind == Expr::Kind::Binary) {
      static const std::set<std::string> ops = {"+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>"};
      return ops.count(e.text) != 0 && literal_only(*e.args[0]) && literal_only(*e.args[1]);
    }
    return false;
  }

  /// Number literals and the arithmetic of them: `1.5`, `-2`, `(1.0 + 2) / 3`. Next to an F32
  /// it is a constant of that type, as an integer literal is next to a U8.
  static bool number_literal_only(const Expr& e) {
    if (e.kind == Expr::Kind::Int || e.kind == Expr::Kind::Float) return true;
    if (e.kind == Expr::Kind::Unary && e.text == "-") return number_literal_only(*e.args[0]);
    if (e.kind == Expr::Kind::Binary) {
      static const std::set<std::string> ops = {"+", "-", "*", "/"};
      return ops.count(e.text) != 0 && number_literal_only(*e.args[0]) && number_literal_only(*e.args[1]);
    }
    return false;
  }

  /// Gives every part of a literal-only expression the type F32: each literal is the nearest
  /// F32, which is to be finite, and each step rounds as F32 arithmetic does.
  Type flow_f32_literals(const Expr& e, const Type& want) {
    if (e.kind == Expr::Kind::Int || e.kind == Expr::Kind::Float) {
      const double value = e.kind == Expr::Kind::Int ? static_cast<double>(e.integer) : e.number;
      if (std::isinf(f32_rounded(value))) {
        error(e.span, "E0102", "the value " + format(e) + " does not fit in an F32 (its largest is about 3.4e38)");
      }
      return remember(e, want);
    }
    flow_f32_literals(*e.args[0], want);
    if (e.kind == Expr::Kind::Binary) flow_f32_literals(*e.args[1], want);
    return remember(e, want);
  }

  /// Gives every part of a literal-only expression the fixed-width type `want`
  /// (the count of a shift stays a number of its own).
  Type flow_literals(const Expr& e, const Type& want) {
    if (adapt_literal(e, want)) return want;
    flow_literals(*e.args[0], want);
    if (e.kind == Expr::Kind::Binary) {
      if (e.text == "<<" || e.text == ">>") {
        check_expr(*e.args[1]);
      } else {
        flow_literals(*e.args[1], want);
      }
    }
    return remember(e, want);
  }

  /// A value whose type comes from where it is used: `None`, `Ok(x)`, `Err(e)`, `[]`, `map()`,
  /// and integer literals next to a fixed-width integer.
  bool takes_type(const Expr& e, const Type& want) const {
    if (e.kind == Expr::Kind::Match) {  // when one of its cases does
      for (const MatchArm& arm : e.arms) {
        if (arm.value && takes_type(*arm.value, want)) return true;
      }
      return false;
    }
    if ((want.fixed() || numeric_standin(want)) && literal_only(e)) return true;
    if (want.kind == K::F32 && number_literal_only(e)) return true;
    if (e.kind == Expr::Kind::Ident && e.text == "None") return true;
    if (e.kind == Expr::Kind::Call && (e.text == "Ok" || e.text == "Err" || e.text == "Some" || e.text == "map")) return true;
    if (e.kind == Expr::Kind::Call && (e.text == "par_map" || e.text == "par_set") && e.args.empty()) return true;
    if (!built_pattern(e).empty()) return true;
    return e.kind == Expr::Kind::List || e.kind == Expr::Kind::Map || e.kind == Expr::Kind::Repeat;
  }

  // --- structs and enums with type parameters, where one is built ----------------------------
  /// The pattern a value is built from: `Pair(...)` of a struct with type parameters,
  /// `Node(...)` or `Leaf` of such an enum. Empty for anything else.
  std::string built_pattern(const Expr& e) const {
    if (e.kind == Expr::Kind::Call && generic_structs.count(e.text) != 0) return e.text;
    if (e.kind != Expr::Kind::Call && e.kind != Expr::Kind::Ident) return {};
    const auto found = info.variants.find(e.text);
    return found != info.variants.end() && generic_enums.count(found->second.first) != 0 ? found->second.first : std::string();
  }

  /// The struct or enum a use of a pattern builds (`Pair<Int, String>`, `Tree<Int>`); empty
  /// when the use does not say, which is reported. The place the value goes to says it
  /// (see flow); otherwise the values tell.
  std::string made_for_use(const Expr& e, const std::string& pattern) {
    const bool has_want = wanted_for == &e;
    const Type want = has_want ? wanted : make(K::Error);
    wanted_for = nullptr;
    if (want.kind == K::Struct || want.kind == K::Enum) {
      const auto made = made_types.find(want.name);
      if (made != made_types.end() && made->second.pattern == pattern) return want.name;
    }
    return build_inferred(e, pattern);
  }

  /// Nothing says which one: the values tell. The first value that names a type decides it,
  /// a bare number last, as for a function with type parameters.
  std::string build_inferred(const Expr& e, const std::string& pattern) {
    const bool is_struct = generic_structs.count(pattern) != 0;
    std::vector<const TypeRef*> fields;
    const std::vector<std::string>* names = nullptr;
    if (is_struct) {
      const StructDecl& decl = *generic_structs.at(pattern);
      names = &decl.type_params;
      for (const Param& field : decl.fields) fields.push_back(&field.type);
      if (e.args.size() != fields.size()) {
        std::string list;
        for (const Param& field : decl.fields) list += (list.empty() ? "" : ", ") + field.name;
        error(e.span, "E0303",
              "the struct `" + pattern + "` has " + std::to_string(fields.size()) + " field(s) (" + list + "), found " +
                  std::to_string(e.args.size()) + " value(s)");
        return {};
      }
    } else {
      const EnumDecl& decl = *generic_enums.at(pattern);
      names = &decl.type_params;
      const VariantDecl& variant = decl.variants[static_cast<std::size_t>(info.variants.at(e.text).second)];
      for (const TypeRef& ref : variant.fields) fields.push_back(&ref);
      if (e.args.size() != fields.size()) {
        error(e.span, "E0303",
              e.kind == Expr::Kind::Ident
                  ? "the variant `" + e.text + "` holds " + std::to_string(fields.size()) + " value(s): write `" + e.text + "(...)`"
                  : "the variant `" + e.text + "` holds " + std::to_string(fields.size()) + " value(s), found " + std::to_string(e.args.size()));
        return {};
      }
    }
    std::map<std::string, Type> bound;
    for (int pass = 0; pass < 2; ++pass) {
      for (std::size_t i = 0; i < e.args.size(); ++i) {
        const Expr& a = *e.args[i];
        if ((pass == 1) != literal_only(a) || !mentions_param(*names, *fields[i])) continue;
        Type got;
        ++silent;
        if (plain_read(a)) {
          got = expr_type(a);
        } else {
          const Scopes saved = scopes;
          got = expr_type(a);
          scopes = saved;
        }
        --silent;
        bind(*names, *fields[i], got, bound);
      }
    }
    std::vector<Type> args;
    for (const std::string& name : *names) {
      const auto it = bound.find(name);
      if (it == bound.end()) {
        std::string example = pattern;
        for (std::size_t i = 0; i < names->size(); ++i) example += (i == 0 ? "<" : ", ") + (bound.count((*names)[i]) != 0 ? bound.at((*names)[i]).str() : std::string("Int"));
        error(e.span, "E0322", "this `" + e.text + "` does not say what `" + name + "` of `" + pattern + "` is",
              "a value that names the type tells it, or the place the value goes to: `let x: " + example + "> = ...`");
        return {};
      }
      args.push_back(it->second);
    }
    const Type made = made_type(pattern, args, e.span, is_struct);
    return made.kind == K::Error ? std::string() : made.name;
  }

  /// `Node(left, 3, right)`, `Leaf`: a value of the enum `owner`, built from its variant `tag`.
  Type build_variant(const Expr& e, const std::string& owner, int tag) {
    const VariantInfo& variant = info.enums.at(owner).variants[static_cast<std::size_t>(tag)];
    if (e.kind == Expr::Kind::Ident) {
      if (!variant.fields.empty()) {
        error(e.span, "E0303", "the variant `" + variant.name + "` holds " + std::to_string(variant.fields.size()) +
                                   " value(s): write `" + variant.name + "(...)`");
      }
    } else if (e.args.size() != variant.fields.size()) {
      error(e.span, "E0303",
            "the variant `" + variant.name + "` holds " + std::to_string(variant.fields.size()) + " value(s), found " +
                std::to_string(e.args.size()));
      for (const ExprPtr& a : e.args) check_expr(*a);
    } else {
      for (std::size_t i = 0; i < e.args.size(); ++i) {
        expect_type(*e.args[i], variant.fields[i], "value " + std::to_string(i + 1) + " of `" + variant.name + "`");
      }
    }
    return make(K::Enum, owner);
  }

  /// The two sides of a comparison or an operator: a side that takes its type from the other one gets it.
  void pair_types(const Expr& lhs, const Expr& rhs, Type& a, Type& b) {
    bool negative = false;
    std::uint64_t magnitude = 0;
    const bool open_l = (lhs.kind == Expr::Kind::Ident && lhs.text == "None") ||
                        (lhs.kind == Expr::Kind::Call && (lhs.text == "Ok" || lhs.text == "Err" || lhs.text == "map" || lhs.text == "par_map" ||
                                                          lhs.text == "par_set")) ||
                        int_literal(lhs, negative, magnitude) || literal_only(lhs) || !built_pattern(lhs).empty();
    if (open_l) {
      b = check_expr(rhs);
      a = takes_type(lhs, b) ? flow(lhs, b) : check_expr(lhs);
    } else {
      a = check_expr(lhs);
      b = takes_type(rhs, a) ? flow(rhs, a) : check_expr(rhs);
      if (b.kind == K::F32 && number_literal_only(lhs)) a = flow(lhs, b);  // `1.5 * x`: the literal is an F32 too
    }
  }

  bool is_unpack(const Expr& e) const {
    return e.kind == Expr::Kind::Call && e.text == "unpack" && e.args.size() == 1 && e.names.empty() && info.funcs.count("unpack") == 0;
  }

  Type flow(const Expr& e, const Type& want) {
    if (e.kind == Expr::Kind::Call && e.method == 1) settle_call(e);
    // A `fn`, or the name of a function, going to a place that keeps a function: the place
    // says what the function takes and gives.
    if (want.kind == K::Fn && (e.kind == Expr::Kind::Lambda || names_function(e))) return remember(e, function_value(e, &want));
    // A `match` gives what the place it goes to takes: each case is checked as that.
    if (e.kind == Expr::Kind::Match && concrete(want) && want.kind != K::Unit) {
      return remember(e, check_match(*e.args[0], e.arms, e.span, true, &want));
    }
    // What the value is to be may tell what the values alone do not: which struct or enum of
    // a pattern is built (`let t: Tree<Int> = Leaf;`), or a type of a function with type
    // parameters that no argument names (`var s: Stack<Int> = Stack.new();`).
    if (!built_pattern(e).empty() || (e.kind == Expr::Kind::Call && generics.count(e.text) != 0 && info.funcs.count(e.text) == 0)) {
      wanted_for = &e;
      wanted = want;
    }
    if (adapt_literal(e, want)) return want;
    if ((want.fixed() || numeric_standin(want)) && literal_only(e)) return flow_literals(e, want);
    if (want.kind == K::F32 && number_literal_only(e)) return flow_f32_literals(e, want);
    if (e.kind == Expr::Kind::Ident && e.text == "None" && want.kind == K::Option && find("None") == nullptr) {
      return remember(e, want);
    }
    if (e.kind == Expr::Kind::Call && e.args.size() == 1 && e.names.empty() && info.funcs.count(e.text) == 0) {
      const Type* inner = nullptr;
      if (e.text == "Some" && want.kind == K::Option) inner = want.elem.get();
      if (e.text == "Ok" && want.kind == K::Result) inner = want.elem.get();
      if (e.text == "Err" && want.kind == K::Result) inner = want.elem2.get();
      if (inner != nullptr) {
        const Type got = flow(*e.args[0], *inner);
        if (!fits(got, *inner)) {
          error(e.args[0]->span, "E0302", "`" + e.text + "` of a " + want.str() + " holds " + inner->str() + ", found " + got.str());
        }
        return remember(e, want);
      }
    }
    if (e.kind == Expr::Kind::Call && e.text == "map" && e.args.empty() && want.kind == K::Map && info.funcs.count("map") == 0) {
      return remember(e, want);
    }
    // `par_map()` and `par_set()` make what the place they go to holds.
    if (e.kind == Expr::Kind::Call && (e.text == "par_map" || e.text == "par_set") && e.args.empty() && want.kind == K::Par &&
        want.name == (e.text == "par_map" ? "ParMap" : "ParSet") && info.funcs.count(e.text) == 0) {
      return remember(e, want);
    }
    // `Ok()`: the success of a Result<Unit, E>, which holds nothing.
    if (e.kind == Expr::Kind::Call && e.text == "Ok" && e.args.empty() && e.names.empty() && want.kind == K::Result && want.elem &&
        want.elem->kind == K::Unit && info.funcs.count("Ok") == 0) {
      return remember(e, want);
    }
    if (e.kind == Expr::Kind::List && want.kind == K::List && want.elem && concrete(*want.elem)) {
      if (want.n >= 0 && e.args.size() != static_cast<std::size_t>(want.n)) {
        error(e.span, "E0302", "an " + want.str() + " holds " + std::to_string(want.n) + (want.n == 1 ? " item" : " items") + ", found " +
                                   std::to_string(e.args.size()),
              "`[x; " + std::to_string(want.n) + "]` is " + std::to_string(want.n) + " copies of `x`");
      }
      for (const ExprPtr& item : e.args) {
        const Type got = flow(*item, *want.elem);
        if (affine(got)) {
          error(item->span, "E0506", "a qubit cannot be put in a list; use a register (qreg)");
        } else if (!fits(got, *want.elem)) {
          error(item->span, "E0302", "the list holds " + want.elem->str() + ", found " + got.str());
        }
      }
      return remember(e, want);
    }
    if (e.kind == Expr::Kind::List && e.args.empty() && want.kind == K::Vec) return remember(e, want);
    // `[x; N]` where a list or an array is wanted: N copies of x, of the type the place says.
    if (e.kind == Expr::Kind::Repeat && ((want.kind == K::List && want.elem && concrete(*want.elem)) || want.kind == K::Vec)) {
      const Type item = want.kind == K::Vec ? make(K::Float) : *want.elem;
      const Type got = flow(*e.args[0], item);
      if (affine(got)) {
        error(e.args[0]->span, "E0506", "a qubit cannot be put in an array; use a register (qreg)");
      } else if (!fits(got, item)) {
        error(e.args[0]->span, "E0302", std::string(want.n >= 0 ? "the array holds " : "the list holds ") + item.str() + ", found " + got.str());
      }
      const std::optional<std::int64_t> count = repeat_count(e);
      if (count && want.n >= 0 && *count != want.n) {
        error(e.args[1]->span, "E0302", "an " + want.str() + " holds " + std::to_string(want.n) + (want.n == 1 ? " item" : " items") + ", found " +
                                            std::to_string(*count));
      }
      return remember(e, want);
    }
    // `[k: v, ...]` where a map is wanted: its keys and values take the map's types.
    if (e.kind == Expr::Kind::Map && want.kind == K::Map && want.elem && want.elem2 && concrete(*want.elem) && concrete(*want.elem2)) {
      for (std::size_t i = 0; i + 1 < e.args.size(); i += 2) {
        const Type key = flow(*e.args[i], *want.elem);
        if (!fits(key, *want.elem)) error(e.args[i]->span, "E0302", "the map's keys are " + want.elem->str() + ", found " + key.str());
        const Type held = flow(*e.args[i + 1], *want.elem2);
        if (affine(held)) {
          error(e.args[i + 1]->span, "E0506", "a qubit cannot be put in a map; use a register (qreg)");
        } else if (!fits(held, *want.elem2)) {
          error(e.args[i + 1]->span, "E0302", "the map holds " + want.elem2->str() + ", found " + held.str());
        }
      }
      return remember(e, want);
    }
    // `unpack(bytes)` reads the type that the place it goes to names; behind a `try`, that
    // place names the inside and the function's own result names the error.
    if (is_unpack(e) && want.kind == K::Result && want.elem && want.elem2) {
      std::string why;
      if (want.elem2->kind != K::String) {
        error(e.span, "E0302", "`unpack` says what is wrong with the bytes in a String: it gives a Result<..., String>, not a " + want.str());
      } else if (!packable(*want.elem, info, why)) {
        error(e.span, "E0302", "a " + want.elem->str() + " has no packed form" + (why == want.elem->str() ? std::string() : ": it holds a " + why));
      }
      expect_type(*e.args[0], list_of(make(K::U8)), "the bytes `unpack` reads");
      return remember(e, want);
    }
    if (e.kind == Expr::Kind::Try && e.args.size() == 1 && is_unpack(*e.args[0]) && ret_type.kind == K::Result && ret_type.elem2 &&
        concrete(want)) {
      (void)flow(*e.args[0], result_of(want, *ret_type.elem2));
    }
    const Type got = check_expr(e);
    if (got.kind == K::Int && want.kind == K::Float) info.widen.insert(&e);
    return got;
  }

  Type expect_type(const Expr& e, const Type& want, const std::string& where) {
    Type got = flow(e, want);
    if (!fits(got, want)) {
      error(e.span, "E0302", where + " needs " + want.str() + ", found " + got.str());
    }
    return got;
  }

  bool space_arg(const Expr& e, std::string& space, const std::string& fn) {
    if (e.kind == Expr::Kind::Ident && info.spaces.count(e.text) != 0 && find(e.text) == nullptr) {
      space = e.text;
      info.expr_types[&e] = make(K::Space, e.text);
      return true;
    }
    error(e.span, "E0300", "the first argument of `" + fn + "` must be a declared space, found " + describe(e));
    return false;
  }

  int space_dim(const std::string& space) const {
    const auto it = info.spaces.find(space);
    if (it == info.spaces.end()) return -1;
    for (const KeyValue& kv : it->second->props) {
      double v = 0.0;
      if (kv.key == "dim" && constant(*kv.value, v)) return static_cast<int>(v);
    }
    return -1;
  }

  /// A Vec or a Point<space> where a position in `space` is expected.
  void position_arg(const Expr& e, const std::string& space, const std::string& where) {
    const Type t = check_expr(e);
    if (t.kind == K::Point) {
      if (t.name != space) {
        error(e.span, "E0301",
              where + " is a point of the space `" + t.name + "`, but the operation works in `" + space + "`",
              "values of two spaces never mix; convert explicitly with point(" + space + ", ...) from coordinates");
      }
      return;
    }
    if (t.kind == K::Vec || t.kind == K::Error || t.kind == K::Any) {
      const int dim = space_dim(space);
      if (e.kind == Expr::Kind::List && dim > 0 && static_cast<int>(e.args.size()) != dim) {
        error(e.span, "E0308",
              where + " has " + std::to_string(e.args.size()) + " coordinates, but the space `" + space + "` has dim " +
                  std::to_string(dim));
      }
      return;
    }
    error(e.span, "E0302", where + " needs a Vec or a Point<" + space + ">, found " + t.str());
  }

  /// Two points that must share a space; returns the space (empty on error).
  std::string same_space(const Expr& a, const Expr& b, const std::string& op) {
    const Type ta = check_expr(a);
    const Type tb = check_expr(b);
    const std::pair<const Expr*, const Type*> sides[] = {{&a, &ta}, {&b, &tb}};
    for (const auto& [expr, type] : sides) {
      if (type->kind != K::Point && type->kind != K::Error && type->kind != K::Any) {
        error(expr->span, "E0302", "`" + op + "` works on points of a space, found " + type->str(),
              "make a point with point(S, [x, y, z])");
        return {};
      }
    }
    if (ta.kind == K::Point && tb.kind == K::Point && ta.name != tb.name) {
      error(a.span, "E0301",
            "`" + op + "` mixes the spaces `" + ta.name + "` and `" + tb.name + "`: " + describe(a) + " is a " + ta.str() +
                " and " + describe(b) + " is a " + tb.str(),
            "a distance is only defined inside one space");
      return {};
    }
    return ta.kind == K::Point ? ta.name : tb.name;
  }

  Type numeric_result(const Type& a, const Type& b) {
    return a.kind == K::Int && b.kind == K::Int ? make(K::Int) : make(K::Float);
  }

  Type binary_type(const Expr& e) {
    const std::string& op = e.text;
    const Expr& lhs = *e.args[0];
    const Expr& rhs = *e.args[1];
    if (op == "~") {
      need(kApproxRoute, &e, e.span, "`~` (conformal proximity)");
      same_space(lhs, rhs, "~");
      return make(K::Float);
    }
    if (op == "&&" || op == "||") {
      expect_type(lhs, make(K::Bool), "the left side of `" + op + "`");
      expect_type(rhs, make(K::Bool), "the right side of `" + op + "`");
      return make(K::Bool);
    }
    if (op == "==" || op == "!=") {
      // Exact equality. Points compare inside one space only.
      Type a;
      Type b;
      pair_types(lhs, rhs, a, b);
      if (holds_fn(a) || holds_fn(b)) {
        error(e.span, "E0302", "`" + op + "` cannot compare a " + (holds_fn(a) ? a : b).str() + ": a function is not compared",
              "compare the values the function is told apart by");
        return make(K::Bool);
      }
      if (holds_atomic(a) || holds_atomic(b)) {
        error(e.span, "E0302", "`" + op + "` cannot compare a " + (holds_atomic(a) ? a : b).str() + ": an Atomic changes while it is read",
              "compare what `load` gives");
        return make(K::Bool);
      }
      if (holds_par(a) || holds_par(b)) {
        error(e.span, "E0302", "`" + op + "` cannot compare a " + (holds_par(a) ? a : b).str() + ": it changes while it is read",
              "compare what it gives: `m.size()`, `m.get(k)`");
        return make(K::Bool);
      }
      if (a.kind == K::Point && b.kind == K::Point) {
        if (a.name != b.name) {
          error(e.span, "E0301", "`" + op + "` compares points of the spaces `" + a.name + "` and `" + b.name + "`",
                "points of two spaces are never equal or unequal: they are not comparable");
        }
        return make(K::Bool);
      }
      const bool bits_a = a.kind == K::CBit || a.kind == K::CReg;
      const bool bits_b = b.kind == K::CBit || b.kind == K::CReg;
      const bool ok = fits(a, b) || fits(b, a) || (bits_a && (b.kind == K::Int || bits_b)) || (bits_b && a.kind == K::Int);
      if (!ok) error(e.span, "E0302", "`" + op + "` cannot compare " + a.str() + " with " + b.str());
      if (affine(a) || affine(b)) error(e.span, "E0506", "qubits cannot be compared; measure them first");
      return make(K::Bool);
    }
    Type a;
    Type b;
    if (op == "<<" || op == ">>") {  // the count is its own number, not a value of the left side's type
      a = check_expr(lhs);
      b = check_expr(rhs);
    } else {
      pair_types(lhs, rhs, a, b);
    }
    return operator_type(op, a, b, e.span);
  }

  /// The type of `a op b` for an arithmetic, bit or ordering operator.
  Type operator_type(const std::string& op, const Type& a, const Type& b, Span span) {
    if (a.kind == K::Error || b.kind == K::Error) return make(K::Error);
    const bool ordering = op == "<" || op == "<=" || op == ">" || op == ">=";
    if (a.kind == K::Any || b.kind == K::Any) return ordering ? make(K::Bool) : make(K::Any);
    if (standin_of(a) != nullptr || standin_of(b) != nullptr) return standin_operator(op, a, b, span);
    const bool shift = op == "<<" || op == ">>";
    const bool bits = op == "&" || op == "|" || op == "^";
    if (shift) {
      if (!a.integral() || !b.integral()) {
        error(span, "E0302", "`" + op + "` shifts an integer by a whole number of bits, found " + a.str() + " and " + b.str());
        return make(K::Error);
      }
      return a;
    }
    if (a.integral() && b.integral() && (a.fixed() || b.fixed() || bits)) {
      if (a.kind != b.kind) {
        error(span, "E0302", "`" + op + "` needs two integers of one type, found " + a.str() + " and " + b.str(),
              "integers of different widths never mix by themselves: convert one side, e.g. with u32(...) or int(...)");
        return ordering ? make(K::Bool) : make(K::Error);
      }
      return ordering ? make(K::Bool) : a;
    }
    if (bits) {
      error(span, "E0302", "`" + op + "` works on integers, found " + a.str() + " and " + b.str());
      return make(K::Error);
    }
    if (a.kind == K::F32 || b.kind == K::F32) {  // 32-bit floats: with each other only
      if (a.kind != b.kind) {
        error(span, "E0302", "`" + op + "` cannot mix " + a.str() + " and " + b.str(),
              "convert explicitly: f32(...) on the " + (a.kind == K::F32 ? b.str() : a.str()) + ", or float(...) on the F32");
        return ordering ? make(K::Bool) : make(K::Error);
      }
      if (op == "%") {
        error(span, "E0302", "`%` needs two Int values, found " + a.str() + " and " + b.str(), "the remainder of two F32 values is `fmod(x, y)`");
        return make(K::Error);
      }
      return ordering ? make(K::Bool) : a;
    }
    if (a.fixed() || b.fixed()) {
      error(span, "E0302", "`" + op + "` cannot mix " + a.str() + " and " + b.str(),
            "convert explicitly: int(...) or float(...) on the " + (a.fixed() ? a.str() : b.str()));
      return ordering ? make(K::Bool) : make(K::Error);
    }
    if (ordering) {
      const bool ok = (a.numeric() && b.numeric()) || (a.kind == b.kind && (a.kind == K::Duration || a.kind == K::Angle || a.kind == K::String));
      if (!ok) error(span, "E0302", "`" + op + "` cannot order " + a.str() + " and " + b.str());
      return make(K::Bool);
    }
    if (a.numeric() && b.numeric()) {
      if (op == "%" && !(a.kind == K::Int && b.kind == K::Int)) {
        error(span, "E0302", "`%` needs two Int values, found " + a.str() + " and " + b.str());
      }
      return numeric_result(a, b);
    }
    if (op == "+" && a.kind == K::String && b.kind == K::String) return make(K::String);
    if ((op == "+" || op == "-") && a.kind == b.kind && (a.kind == K::Angle || a.kind == K::Duration || a.kind == K::Vec)) {
      return a;
    }
    if ((op == "*" || op == "/") && (a.kind == K::Angle || a.kind == K::Duration || a.kind == K::Vec) && b.numeric()) return a;
    if (op == "*" && a.numeric() && (b.kind == K::Angle || b.kind == K::Duration || b.kind == K::Vec)) return b;
    if (op == "/" && a.kind == b.kind && (a.kind == K::Angle || a.kind == K::Duration)) return make(K::Float);
    error(span, "E0302", "`" + op + "` is not defined for " + a.str() + " and " + b.str());
    return make(K::Error);
  }

  /// `a op b` where a side is a name that stands for a type: what its traits give it. Ordering
  /// needs `Ordered`, `+ - * /` need `Number`, `%`, the bit operators and the shifts need
  /// `Integer`; both sides are of that one type (the count of a shift is a whole number).
  Type standin_operator(const std::string& op, const Type& a, const Type& b, Span span) {
    const bool ordering = op == "<" || op == "<=" || op == ">" || op == ">=";
    const bool shift = op == "<<" || op == ">>";
    const Type& t = standin_of(a) != nullptr ? a : b;
    if (shift ? !(a == t && b.integral()) : !(a == b)) {
      error(span, "E0302", "`" + op + "` needs two values of one type, found " + a.str() + " and " + b.str(),
            "`" + t.name + "` stands for a type of its own, which a value of another type does not mix with");
      return ordering ? make(K::Bool) : make(K::Error);
    }
    const std::string trait = ordering ? "Ordered" : (op == "+" || op == "-" || op == "*" || op == "/") ? "Number" : "Integer";
    if (!standin_has(t, trait)) {
      error(span, "E0302",
            "`" + op + "` " + (ordering ? "orders" : "works on") + " values of a type that has `" + trait + "`, and `" + t.name +
                "` does not ask for it",
            "ask for it where `" + t.name + "` is named: `<" + t.name + ": " + trait + ">`");
      return ordering ? make(K::Bool) : make(K::Error);
    }
    return ordering ? make(K::Bool) : a;
  }

  /// The variants of an enum, an Option or a Result, by tag. False for any other type.
  bool variants_of(const Type& t, std::vector<VariantInfo>& out) const {
    if (t.kind == K::Enum) {
      const auto it = info.enums.find(t.name);
      if (it == info.enums.end()) return false;
      out = it->second.variants;
      return true;
    }
    if (t.kind == K::Option) {
      out = {VariantInfo{"None", {}}, VariantInfo{"Some", {t.elem ? *t.elem : make(K::Any)}}};
      return true;
    }
    if (t.kind == K::Result) {
      out = {VariantInfo{"Ok", {t.elem ? *t.elem : make(K::Any)}}, VariantInfo{"Err", {t.elem2 ? *t.elem2 : make(K::Any)}}};
      if (t.elem && t.elem->kind == K::Unit) out[0].fields.clear();  // the Ok of a Result<Unit, E> holds nothing
      return true;
    }
    return false;
  }

  /// How far a value says its own type: 2 when it has one (a variable, a call, a string);
  /// 1 when it has one unless the place it is used says another (a bare whole number, a
  /// `Some` of one); 0 when only that place can say (`None`, `Ok(...)`, `Err(...)`, `[]`,
  /// `map()`). A `match` says what the most telling of its cases says.
  /// A value that only the place it goes to can type: `None`, `Ok(...)`, `Err(...)`, `map()`,
  /// `[:]` (an empty list says it is a list of something, and goes as one).
  bool waits_for_type(const Expr& e) { return says_type(e) == 0 && !(e.kind == Expr::Kind::List && e.args.empty()); }

  int says_type(const Expr& e) {
    if (literal_only(e)) return 1;
    if (e.kind == Expr::Kind::Ident && e.text == "None" && find("None") == nullptr) return 0;
    if (e.kind == Expr::Kind::List || e.kind == Expr::Kind::Map) return e.args.empty() ? 0 : 2;
    if (e.kind == Expr::Kind::Repeat) return 2;
    if (e.kind == Expr::Kind::Call && info.funcs.count(e.text) == 0) {
      if (e.text == "Ok" || e.text == "Err" || ((e.text == "map" || e.text == "par_map" || e.text == "par_set") && e.args.empty())) return 0;
      if (e.text == "Some" && e.args.size() == 1) return says_type(*e.args[0]);
    }
    if (e.kind == Expr::Kind::Match) {
      int most = 0;
      for (const MatchArm& arm : e.arms) {
        if (arm.value) most = std::max(most, says_type(*arm.value));
      }
      return most;
    }
    return built_pattern(e).empty() ? 2 : 1;
  }

  /// A whole number a case is written with: its value as text, however it is written
  /// (`0x10` and `16` are one value).
  static bool case_number(const Expr& e, std::string& text, bool& negative, uint128& magnitude) {
    if (!wide_literal(e, negative, magnitude)) return false;
    if (magnitude == 0) negative = false;
    text = (negative ? "-" : "") + u128_text(magnitude);
    return true;
  }

  // --- what the cases of a `match` cover -------------------------------------------
  //
  // A case that looks inside its variant (`Some(Circle(r))`) takes only some of the values
  // of that variant. Which of them the cases take together is read from a table: a row per
  // case, a column per value the variant holds, each place a pattern as `Cover` sees it. A
  // row is of use when some value fits it and no row above it; the variant is covered when
  // a row of `_` is of no use.

  /// A pattern as coverage sees it: any value; a variant (or `true`, `false`) with what it
  /// holds; or a value written out or a range, which take some of a number or a String.
  struct Cover {
    enum class Kind { Any, Variant, Value } kind = Kind::Any;
    std::string name;  ///< the variant; the value or the range, as text
    std::vector<Cover> held;
  };
  using Row = std::vector<Cover>;

  /// The variants a value of `t` is one of, each with what it holds; a Bool is `true` or
  /// `false`. Empty where the values have no such list (numbers, Strings, structs, ...).
  std::vector<VariantInfo> signature(const Type& t) const {
    std::vector<VariantInfo> out;
    if (t.kind == K::Bool) return {VariantInfo{"true", {}}, VariantInfo{"false", {}}};
    if (!variants_of(t, out)) out.clear();
    return out;
  }

  /// The pattern `p`, at a place of type `t`, as coverage sees it (after check_inner).
  Cover cover_of(const Pattern& p, const Type& t) const {
    Cover c;
    if (p.takes_any()) return c;
    if (!p.variant.empty()) {
      c.kind = Cover::Kind::Variant;
      c.name = p.variant;
      for (const VariantInfo& v : signature(t)) {
        if (v.name != p.variant) continue;
        for (std::size_t k = 0; k < v.fields.size(); ++k) {
          c.held.push_back(p.has_held && k < p.held.size() ? cover_of(p.held[k], v.fields[k]) : Cover{});
        }
      }
      return c;
    }
    if (t.kind == K::Bool && p.value && !p.upto) {
      c.kind = Cover::Kind::Variant;
      c.name = format(*p.value);
      return c;
    }
    c.kind = Cover::Kind::Value;
    std::string from;
    bool negative = false;
    uint128 size = 0;
    c.name = p.value && case_number(*p.value, from, negative, size) ? from : (p.value ? format(*p.value) : std::string());
    if (p.upto) {
      std::string to;
      c.name += " .. " + (case_number(*p.upto, to, negative, size) ? to : format(*p.upto));
    }
    return c;
  }

  /// The rows that go on when the first place is the variant `v` (with `count` values): what
  /// it holds takes the first place's room. A row whose first place is `_` takes `_` for each.
  static std::vector<Row> specialize(const std::vector<Row>& rows, const std::string& v, std::size_t count) {
    std::vector<Row> out;
    for (const Row& row : rows) {
      const Cover& first = row[0];
      if (first.kind == Cover::Kind::Variant && first.name != v) continue;
      if (first.kind == Cover::Kind::Value) continue;
      Row next = first.kind == Cover::Kind::Any ? Row(count) : first.held;
      next.resize(count);
      next.insert(next.end(), row.begin() + 1, row.end());
      out.push_back(std::move(next));
    }
    return out;
  }

  /// The rows whose first place takes any value, without that place.
  static std::vector<Row> rest_of(const std::vector<Row>& rows) {
    std::vector<Row> out;
    for (const Row& row : rows) {
      if (row[0].kind == Cover::Kind::Any) out.emplace_back(row.begin() + 1, row.end());
    }
    return out;
  }

  /// Whether some value of the places `types` fits `row` and none of `rows`.
  bool of_use(const std::vector<Row>& rows, const Row& row, const std::vector<Type>& types) const {
    if (row.empty()) return rows.empty();
    const std::vector<Type> rest(types.begin() + 1, types.end());
    const Cover& first = row[0];
    if (first.kind == Cover::Kind::Value) {
      std::vector<Row> same;
      for (const Row& r : rows) {
        if (r[0].kind == Cover::Kind::Any || (r[0].kind == Cover::Kind::Value && r[0].name == first.name)) {
          same.emplace_back(r.begin() + 1, r.end());
        }
      }
      return of_use(same, Row(row.begin() + 1, row.end()), rest);
    }
    const std::vector<VariantInfo> sig = signature(types[0]);
    const auto expand = [&](const VariantInfo& v, const std::vector<Cover>& held) {
      std::vector<Type> inner = v.fields;
      inner.insert(inner.end(), rest.begin(), rest.end());
      Row next = held;
      next.resize(v.fields.size());
      next.insert(next.end(), row.begin() + 1, row.end());
      return of_use(specialize(rows, v.name, v.fields.size()), next, inner);
    };
    if (first.kind == Cover::Kind::Variant) {
      for (const VariantInfo& v : sig) {
        if (v.name == first.name) return expand(v, first.held);
      }
      return false;
    }
    std::set<std::string> heads;
    for (const Row& r : rows) {
      if (r[0].kind == Cover::Kind::Variant) heads.insert(r[0].name);
    }
    if (!sig.empty() && heads.size() == sig.size()) {
      for (const VariantInfo& v : sig) {
        if (expand(v, {})) return true;
      }
      return false;
    }
    return of_use(rest_of(rows), Row(row.begin() + 1, row.end()), rest);
  }

  /// A value of the places `types` that no row takes, written as a case would be; nothing
  /// when the rows take every value.
  std::optional<std::vector<std::string>> not_taken(const std::vector<Row>& rows, const std::vector<Type>& types) const {
    if (types.empty()) return rows.empty() ? std::optional<std::vector<std::string>>(std::vector<std::string>{}) : std::nullopt;
    const std::vector<Type> rest(types.begin() + 1, types.end());
    const std::vector<VariantInfo> sig = signature(types[0]);
    std::set<std::string> heads;
    for (const Row& r : rows) {
      if (r[0].kind == Cover::Kind::Variant) heads.insert(r[0].name);
    }
    const auto written = [](const VariantInfo& v, const std::vector<std::string>& held) {
      std::string out = plain_name(v.name);
      if (v.fields.empty()) return out;
      out += "(";
      for (std::size_t k = 0; k < v.fields.size(); ++k) out += (k > 0 ? ", " : "") + (k < held.size() ? held[k] : std::string("_"));
      return out + ")";
    };
    if (!sig.empty() && heads.size() == sig.size()) {
      for (const VariantInfo& v : sig) {
        std::vector<Type> inner = v.fields;
        inner.insert(inner.end(), rest.begin(), rest.end());
        auto found = not_taken(specialize(rows, v.name, v.fields.size()), inner);
        if (!found) continue;
        std::vector<std::string> out{written(v, std::vector<std::string>(found->begin(), found->begin() + static_cast<std::ptrdiff_t>(v.fields.size())))};
        out.insert(out.end(), found->begin() + static_cast<std::ptrdiff_t>(v.fields.size()), found->end());
        return out;
      }
      return std::nullopt;
    }
    auto found = not_taken(rest_of(rows), rest);
    if (!found) return std::nullopt;
    std::string first = "_";
    for (const VariantInfo& v : sig) {
      if (heads.count(v.name) == 0) {
        first = written(v, {});
        break;
      }
    }
    found->insert(found->begin(), first);
    return found;
  }

  /// A pattern inside the parentheses of a case, at a place of type `t`: a name (made the
  /// variant of that name where `t` has one), `_`, a variant with what it holds, a value or a
  /// range. `names` gets each name with its type.
  void check_inner(Pattern& p, const Type& t, std::vector<std::pair<std::string, Type>>& names) {
    if (p.variant == "_" || t.kind == K::Error) {
      if (t.kind == K::Error) unknown_names(p, names);
      return;
    }
    std::vector<VariantInfo> variants;
    const bool has_variants = variants_of(t, variants);
    if (p.variant.empty() && !p.name.empty()) {
      for (const VariantInfo& v : variants) {
        if (v.name == p.name || plain_name(v.name) == p.name) {
          p.variant = v.name;
          p.name.clear();
          break;
        }
      }
      if (!p.name.empty()) {
        names.emplace_back(p.name, t);
        return;
      }
    }
    if (!p.variant.empty()) {
      const VariantInfo* found = nullptr;
      for (const VariantInfo& v : variants) {
        if (v.name != p.variant && plain_name(v.name) != p.variant) continue;
        p.variant = v.name;
        found = &v;
      }
      if (found == nullptr) {
        std::string all;
        for (const VariantInfo& v : variants) all += (all.empty() ? "" : ", ") + plain_name(v.name);
        error(p.span, "E0311",
              has_variants ? "`" + plain_name(p.variant) + "` is not a variant of " + t.str()
                           : "the value here is " + t.str() + ", which has no variants: this place takes a name, `_` or a value",
              has_variants ? "its variants: " + all : "");
        unknown_names(p, names);
        return;
      }
      if (!p.has_held) return;
      if (p.held.size() != found->fields.size()) {
        error(p.span, "E0311",
              "`" + plain_name(p.variant) + "` holds " + std::to_string(found->fields.size()) + " value(s), but this case names " +
                  std::to_string(p.held.size()),
              "name each one, or write `_` for a value the case does not use");
      }
      for (std::size_t k = 0; k < p.held.size(); ++k) {
        if (k < found->fields.size()) {
          check_inner(p.held[k], found->fields[k], names);
        } else {
          unknown_names(p.held[k], names);
        }
      }
      return;
    }
    // A value written out, or a range of whole numbers.
    const bool whole = t.kind == K::Int || t.fixed();
    if (!whole && t.kind != K::String && t.kind != K::Bool) {
      error(p.span, "E0311", "the value here is " + t.str() + ": a case takes it with a name or `_`, not a value written out",
            t.kind == K::Float ? "a Float has no cases: compare it with `<` and `>=` in a condition after `if`" : "");
      return;
    }
    const auto fits_here = [&](const Expr& value) {
      const Type got = flow(value, t);
      if (fits(got, t)) return true;
      error(value.span, "E0311", "the value here is " + t.str() + ", but the case has " + got.str());
      return false;
    };
    if (!fits_here(*p.value) || !p.upto) return;
    if (!whole) {
      error(p.span, "E0311", "a range is of whole numbers, and the value here is " + t.str());
      return;
    }
    if (!fits_here(*p.upto)) return;
    std::string from, to;
    bool from_negative = false, to_negative = false;
    uint128 from_size = 0, to_size = 0;
    (void)case_number(*p.value, from, from_negative, from_size);
    (void)case_number(*p.upto, to, to_negative, to_size);
    const bool rises = from_negative != to_negative ? from_negative : (from_negative ? from_size > to_size : from_size < to_size);
    if (!rises) {
      error(p.span, "E0311", "the range " + format(*p.value) + " .. " + format(*p.upto) + " holds no value",
            "a range runs up to its end, which is not part of it");
    }
  }

  /// A way of a case as it would be written: `Some(1)`, `Pair(0, x)`, `Ok(1 .. 10)`.
  static std::string way_text(const Pattern& p) {
    std::string out = !p.variant.empty() ? plain_name(p.variant)
                      : !p.name.empty()  ? plain_name(p.name)
                      : p.value          ? format(*p.value) + (p.upto ? " .. " + format(*p.upto) : std::string())
                                         : std::string("_");
    if (!p.has_held) return out;
    out += "(";
    for (std::size_t k = 0; k < p.held.size(); ++k) out += (k > 0 ? ", " : "") + way_text(p.held[k]);
    return out + ")";
  }

  /// The names a later way of a case gives (`mine`) against those of its first way
  /// (`first`): each way names the same values, each of one type, since the case's body reads
  /// them whichever way took the value.
  void same_names(const std::vector<std::pair<std::string, Type>>& first, const std::vector<std::pair<std::string, Type>>& mine,
                  Span span) {
    const std::string hint = "each way of a case with `|` names the same values, each of one type: the body reads them whichever way took the value";
    for (const auto& way : mine) {
      const std::string& name = way.first;
      const Type& type = way.second;
      const auto at = std::find_if(first.begin(), first.end(), [&](const auto& f) { return f.first == name; });
      if (at == first.end()) {
        error(span, "E0311", "this way of the case names `" + plain_name(name) + "`, and its first way does not", hint);
      } else if (type.kind != K::Error && at->second.kind != K::Error && type.str() != at->second.str()) {
        error(span, "E0311",
              "`" + plain_name(name) + "` is " + at->second.str() + " in the first way of the case, and " + type.str() + " in this one",
              hint);
      }
    }
    for (const auto& known : first) {
      const std::string& name = known.first;
      if (std::none_of(mine.begin(), mine.end(), [&](const auto& m) { return m.first == name; })) {
        error(span, "E0311", "this way of the case does not name `" + plain_name(name) + "`, which its first way names", hint);
      }
    }
  }

  /// The names inside a pattern whose place has no known type: each is known, of no type, so
  /// that the case says nothing more about them.
  void unknown_names(const Pattern& p, std::vector<std::pair<std::string, Type>>& names) const {
    std::vector<std::string> all;
    p.names(all);
    for (const std::string& name : all) names.emplace_back(name, make(K::Error));
  }

  /// The cases of a `match`: of a statement (each case is a block), or of one that gives a
  /// value (`gives`: each case is an expression; `want`, when there is one, is the type the
  /// value is to be). Gives the type of the value; nothing for a statement.
  Type check_match(const Expr& on, const std::vector<MatchArm>& arms, Span span, bool gives, const Type* want) {
    const Type subject = check_expr(on);
    std::vector<VariantInfo> variants;
    const bool by_variant = variants_of(subject, variants);
    const bool whole = subject.kind == K::Int || subject.fixed();
    const bool by_value = whole || subject.kind == K::String || subject.kind == K::Bool;
    if (!by_variant && !by_value && subject.kind != K::Error) {
      error(on.span, "E0311",
            "`match` takes a value of an enum, an Option, a Result, a whole number, a String or a Bool, found " + subject.str(),
            subject.kind == K::Any     ? "give the value a type first: `let v: Option<Int> = ...;`"
            : subject.kind == K::Float ? "a Float has no cases: compare it with `<` and `>=`"
                                       : "");
    }
    std::set<std::string> seen;  // the variants, or the values, that have a case
    bool wildcard = false;
    std::vector<std::vector<std::pair<std::string, Type>>> named(arms.size());  // the names of each case, with their types
    // Of each variant, the cases (without `if`) that take only some of its values: a row each.
    std::map<std::string, std::vector<Row>> partly;
    const auto fits_case = [&](const Expr& value) {
      const Type got = flow(value, subject);
      if (fits(got, subject)) return true;
      error(value.span, "E0311", "the `match` is on " + subject.str() + ", but this case is " + got.str());
      return false;
    };
    const auto patterns = [&](std::size_t i) {
      const MatchArm& arm = arms[i];
      if (wildcard) error(arm.span, "E0311", "this case is never reached: the `_` before it takes every value");
      // A case written with `|` inside parentheses repeats in each way the parts the ways
      // share: a problem in such a part is reported once.
      std::set<std::string> reports;
      if (!arm.written.empty()) once_in_case = &reports;
      for (std::size_t w = 0; w < arm.alts.size(); ++w) {
        const Pattern& p = arm.alts[w];
        std::vector<std::pair<std::string, Type>> mine;  // the names this way gives
        const auto one = [&]() {
          if (p.variant == "_") {
            if (!arm.guard) wildcard = true;  // `_ if ...` takes a value only when its condition holds
            if (p.has_held) error(arm.span, "E0311", "`_` names no values");
            if (arm.alts.size() > 1) error(p.span, "E0311", "`_` takes every value: nothing stands beside it in a case");
            unknown_names(p, mine);
            return;
          }
          if (!p.variant.empty()) {
            if (by_value) {
              error(p.span, "E0311",
                    "the `match` is on " + subject.str() + ": a case is a value written out or `_`, found `" + p.variant + "`",
                    "a value that has a name is compared with `==`");
              unknown_names(p, mine);
              return;
            }
            const VariantInfo* found = nullptr;
            for (const VariantInfo& v : variants) {
              // The value's type says which enum this is, so a case names a variant as it is
              // written, also where the enum is another file's own (`Circle$2`).
              if (v.name != p.variant && plain_name(v.name) != p.variant) continue;
              if (v.name != p.variant) const_cast<Pattern&>(p).variant = v.name;
              found = &v;
            }
            if (found == nullptr) {
              if (!variants.empty()) {
                std::string all;
                for (const VariantInfo& v : variants) all += (all.empty() ? "" : ", ") + v.name;
                error(p.span, "E0311", "`" + p.variant + "` is not a variant of " + subject.str(), "its variants: " + all);
              }
              unknown_names(p, mine);
              return;
            }
            // What the variant holds: each place's pattern is checked against the value there.
            Pattern& written = const_cast<Pattern&>(p);
            if (p.has_held) {
              if (p.held.size() != found->fields.size()) {
                error(arm.span, "E0311",
                      "`" + p.variant + "` holds " + std::to_string(found->fields.size()) + " value(s), but this case names " +
                          std::to_string(p.held.size()),
                      "name each one, or write `_` for a value the case does not use");
              }
              for (std::size_t k = 0; k < p.held.size(); ++k) {
                if (k < found->fields.size()) {
                  check_inner(written.held[k], found->fields[k], mine);
                } else {
                  unknown_names(p.held[k], mine);
                }
              }
            }
            const Cover cover = cover_of(p, subject);
            bool whole_variant = true;  // every place takes any value
            for (const Cover& c : cover.held) whole_variant = whole_variant && c.kind == Cover::Kind::Any;
            std::vector<Row>& rows = partly[p.variant];
            if (seen.count(p.variant) != 0) {
              // A case with a condition, or one that looks inside its variant, takes the variant
              // only in part, so it stands before the case that takes all of it.
              error(p.span, "E0311", "the variant `" + p.variant + "` has a case already",
                    arm.guard        ? "a case with `if` stands before the case of its variant that has none"
                    : !whole_variant ? "a case that looks inside its variant stands before the case that takes all of it"
                                     : "");
            } else if (!of_use(rows, cover.held, found->fields)) {
              error(p.span, "E0311",
                  arm.alts.size() > 1 ? "`" + way_text(p) + "`, one way of this case, is never reached: the cases and the ways before it take every value it takes"
                                      : "this case is never reached: the cases before it take every value it takes");
            } else if (!arm.guard) {
              if (whole_variant) {
                seen.insert(p.variant);
              } else {
                rows.push_back(cover.held);
              }
            }
            return;
          }
          // A value written out, or a range of whole numbers.
          if (by_variant) {
            error(p.span, "E0311", "the `match` is on " + subject.str() + ": a case names one of its variants, found " + format(*p.value));
            return;
          }
          if (!by_value || !fits_case(*p.value)) return;
          std::string from;
          bool from_negative = false;
          uint128 from_size = 0;
          if (whole) (void)case_number(*p.value, from, from_negative, from_size);
          if (p.upto) {
            if (!whole) {
              error(p.span, "E0311", "a range is of whole numbers, and the `match` is on " + subject.str());
              return;
            }
            if (!fits_case(*p.upto)) return;
            std::string to;
            bool to_negative = false;
            uint128 to_size = 0;
            (void)case_number(*p.upto, to, to_negative, to_size);
            const bool rises = from_negative != to_negative ? from_negative : (from_negative ? from_size > to_size : from_size < to_size);
            if (!rises) {
              error(p.span, "E0311", "the range " + format(*p.value) + " .. " + format(*p.upto) + " holds no value",
                    "a range runs up to its end, which is not part of it");
            }
            return;
          }
          const std::string key = whole ? from : format(*p.value);
          if (arm.guard ? seen.count(key) != 0 : !seen.insert(key).second) {
            error(p.span, "E0311", "the value " + format(*p.value) + " has a case already",
                  arm.guard ? "a case with `if` stands before the case of its value that has none" : "");
          }
        };
        one();
        if (w == 0) {
          named[i] = std::move(mine);
        } else {
          same_names(named[i], mine, p.span);
        }
      }
      once_in_case = nullptr;
    };
    const Scopes before = scopes;
    Scopes joined;
    bool first = true;
    Type result = want != nullptr ? *want : make(K::Error);
    bool typed = want != nullptr;
    const auto body = [&](std::size_t i) {
      const MatchArm& arm = arms[i];
      scopes = before;
      scopes.emplace_back();
      for (const auto& [name, type] : named[i]) {
        Var var;
        var.type = type;
        declare(name, std::move(var), arm.span);
      }
      if (arm.guard) {  // read with the names of the case; it decides, it changes nothing
        const Type cond = check_expr(*arm.guard);
        if (!fits(cond, make(K::Bool))) {
          error(arm.guard->span, "E0302", "the condition of a case needs a Bool, found " + cond.str());
        }
      }
      if (!gives) {
        check_block(*arm.body);
      } else if (!typed) {
        result = check_expr(*arm.value);
        typed = true;
        if (result.kind == K::Unit) {
          error(arm.value->span, "E0302", "this case gives no value",
                "a `match` whose cases only do something is a statement: `=> { ... }`");
        }
      } else {
        const Type got = flow(*arm.value, result);
        if (!fits(got, result)) {
          error(arm.value->span, "E0302",
                want != nullptr ? "this `match` is to give " + result.str() + ", but this case gives " + got.str()
                                : "the cases of a `match` give one type: " + result.str() + " here, but this case gives " + got.str());
        }
      }
      scopes.pop_back();
      if (first) {
        joined = scopes;
        first = false;
      } else {
        join_scopes(joined, scopes);
      }
    };
    if (gives && !typed) {
      // Nothing says what the value is to be: the case whose value says its type best
      // says it, the first of them (a `None`, a `[]` or a bare number takes it from the others).
      for (std::size_t i = 0; i < arms.size(); ++i) patterns(i);
      std::size_t decides = 0;
      for (std::size_t i = 1; i < arms.size(); ++i) {
        if (says_type(*arms[i].value) > says_type(*arms[decides].value)) decides = i;
      }
      if (!arms.empty()) body(decides);
      for (std::size_t i = 0; i < arms.size(); ++i) {
        if (i != decides) body(i);
      }
    } else {
      for (std::size_t i = 0; i < arms.size(); ++i) {
        patterns(i);
        body(i);
      }
    }
    if (!wildcard) {
      bool guarded = false;
      for (const MatchArm& arm : arms) guarded = guarded || arm.guard != nullptr;
      const std::string other = gives ? "`_ => value,`" : "`_ => { }`";
      const std::string why = guarded ? "; a case with `if` takes a value only when its condition holds, so it does not count here" : "";
      std::string missing;
      if (by_variant) {
        for (const VariantInfo& v : variants) {
          if (seen.count(v.name) != 0) continue;
          // Cases that look inside the variant may take all of it together.
          const auto rows = partly.find(v.name);
          if (rows == partly.end() || rows->second.empty()) {
            missing += (missing.empty() ? "" : ", ") + v.name;
            continue;
          }
          const auto left = not_taken(rows->second, v.fields);
          if (!left) continue;
          std::string one = plain_name(v.name) + "(";
          for (std::size_t k = 0; k < left->size(); ++k) one += (k > 0 ? ", " : "") + (*left)[k];
          missing += (missing.empty() ? "" : ", ") + one + ")";
        }
      } else if (subject.kind == K::Bool) {
        for (const char* value : {"true", "false"}) {
          if (seen.count(value) == 0) missing += (missing.empty() ? "" : ", ") + std::string(value);
        }
      }
      if (!missing.empty()) {
        error(span, "E0311", "this `match` has no case for: " + missing,
              "add the missing cases, or " + other + " for every other value" + why);
      } else if (by_value && subject.kind != K::Bool) {
        error(span, "E0311", std::string("this `match` has no case for every other ") + (whole ? "number" : "String"),
              "add " + other + " for every other value" + why);
      }
    }
    scopes = first ? before : joined;
    return gives ? result : make(K::Unit);
  }

  /// The variable a place is in: `xs` for `xs[i].name`.
  static std::string root_of(const Expr& e) {
    if (e.kind == Expr::Kind::Ident) return e.text;
    if ((e.kind == Expr::Kind::Index || e.kind == Expr::Kind::Field) && !e.args.empty()) return root_of(*e.args[0]);
    return {};
  }

  /// Does the expression read the variable `name` anywhere?
  static bool mentions(const Expr& e, const std::string& name) {
    if (e.kind == Expr::Kind::Ident) return e.text == name;
    for (const ExprPtr& a : e.args) {
      if (a && mentions(*a, name)) return true;
    }
    for (const MatchArm& arm : e.arms) {
      if (arm.guard && mentions(*arm.guard, name)) return true;
      if (arm.value && mentions(*arm.value, name)) return true;
    }
    return false;
  }

  /// Is `e` the whole value of the statement being checked (or what its `try` looks into)?
  bool stands_alone(const Expr& e) const {
    if (lend_ok == nullptr) return false;
    if (lend_ok == &e) return true;
    return lend_ok->kind == Expr::Kind::Try && !lend_ok->args.empty() && lend_ok->args[0].get() == &e;
  }

  /// A place whose content can be changed where it is: a `var` (or actor state in its own
  /// handler), an item of a list in a place, a field of a struct in a place, an entry of a map.
  Type check_place(const Expr& e, const std::string& what) {
    switch (e.kind) {
      case Expr::Kind::Ident: {
        Var* var = find(e.text);
        if (var == nullptr && const_decls.count(e.text) != 0) {
          error(e.span, "E0307", "`" + e.text + "` is a constant: it is never changed");
          return remember(e, make(K::Error));
        }
        if (var == nullptr) {
          error(e.span, "E0300", "`" + e.text + "` is not declared", "declare it with `var " + e.text + " = ...;`");
          return remember(e, make(K::Error));
        }
        if (!var->is_mutable && var->taken) {
          error(e.span, "E0307", "`" + e.text + "` cannot be changed by this `fn`: it is not a `var` of the function around it",
                "declare it with `var` there; a parameter or a loop variable is copied into a `var` first");
        } else if (!var->is_mutable) {
          error(e.span, "E0307", "`" + e.text + "` cannot be changed by " + what + ": it is not a `var`",
                "declare it with `var`; a parameter or a loop variable is copied into a `var` first");
        }
        if (affine(var->type)) error(e.span, "E0506", "a qubit variable is never reassigned");
        // Actor state is in scope only in the actor's own handlers, so it is changed only there.
        return remember(e, var->type);
      }
      case Expr::Kind::Index: {
        const Type base = check_place(*e.args[0], what);
        if (base.kind == K::Map) {
          expect_type(*e.args[1], base.elem ? *base.elem : make(K::Any), "the key");
          return remember(e, base.elem2 ? *base.elem2 : make(K::Any));
        }
        expect_type(*e.args[1], make(K::Int), "an index");
        array_index(base, *e.args[1]);
        if (base.kind == K::List) return remember(e, base.elem ? *base.elem : make(K::Any));
        if (base.kind == K::Vec) return remember(e, make(K::Float));
        if (base.kind != K::Error) error(e.span, "E0307", "an item of a " + base.str() + " cannot be changed");
        return remember(e, make(K::Error));
      }
      case Expr::Kind::Field: {
        const Type base = check_place(*e.args[0], what);
        if (standin_of(base) != nullptr) {
          error(e.span, "E0304", "`" + base.name + "` stands for a type and has no fields: `" + e.text + "` is not known of it");
          return remember(e, make(K::Error));
        }
        if (base.kind == K::Struct) {
          const auto st = info.structs.find(base.name);
          if (st != info.structs.end()) {
            for (const auto& [name, type] : st->second.fields) {
              if (name != e.text) continue;
              private_field(st->second, base.name, name, e.span, "changed");
              return remember(e, type);
            }
          }
          error(e.span, "E0304", "the struct `" + base.name + "` has no field `" + e.text + "`");
          return remember(e, make(K::Error));
        }
        if (base.kind != K::Error) {
          error(e.span, "E0307", "only the fields of a struct can be changed, not those of a " + base.str());
        }
        return remember(e, make(K::Error));
      }
      default:
        check_expr(e);
        error(e.span, "E0307", what + " needs a variable, an item `xs[i]`, a field `s.name` or an entry `m[key]`");
        return make(K::Error);
    }
  }

  static std::string field_names(const StructInfo& st) {
    std::string out;
    for (const auto& [name, type] : st.fields) out += (out.empty() ? "" : ", ") + name;
    return out;
  }

  /// `Fact("a", 3)` or `Fact(subject: "a", relation: 3)`: every field, in the order of the declaration.
  /// A field written `private` is read, changed and built only in the file that declares its
  /// struct: anywhere else E0326. `doing`: what is done with it ("read", "changed").
  void private_field(const StructInfo& st, const std::string& struct_name, const std::string& field, Span at, const char* doing) {
    if (st.decl == nullptr || st.decl->span.file == at.file) return;
    for (const Param& p : st.decl->fields) {
      if (p.name != field || !p.is_private) continue;
      error(at, "E0326",
            "the field `" + field + "` of `" + plain_name(struct_name) + "` is private: it is " + doing +
                " only in the file that declares `" + plain_name(struct_name) + "`",
            "a function of `" + plain_name(struct_name) + "` written in that file can do it for this file");
      return;
    }
  }

  Type construct_struct(const Expr& e, const std::string& name, const StructInfo& st) {
    const Type type = make(K::Struct, name);
    if (st.decl != nullptr && st.decl->span.file != e.span.file) {
      for (const Param& p : st.decl->fields) {
        if (!p.is_private) continue;
        error(e.span, "E0326",
              "`" + plain_name(name) + "` has the private field `" + p.name + "`: it is built only in the file that declares it",
              "a function of that file can build it: `def " + plain_name(name) + ".new(...) -> " + plain_name(name) + "`");
        break;
      }
    }
    if (e.args.size() != st.fields.size()) {
      error(e.span, "E0303",
            "the struct `" + name + "` has " + std::to_string(st.fields.size()) + " field(s) (" + field_names(st) + "), found " +
                std::to_string(e.args.size()) + " value(s)");
      for (const ExprPtr& a : e.args) check_expr(*a);
      return type;
    }
    for (std::size_t i = 0; i < e.args.size(); ++i) {
      const auto& [field, want] = st.fields[i];
      if (!e.names.empty() && e.names[i] != field) {
        error(e.args[i]->span, "E0303",
              e.names[i].empty() ? "name every value of `" + name + "`, or none of them"
                                 : "value " + std::to_string(i + 1) + " of `" + name + "` is the field `" + field + "`, not `" + e.names[i] + "`",
              "the fields in order: " + field_names(st));
      }
      expect_type(*e.args[i], want, "the field `" + field + "` of `" + name + "`");
    }
    return type;
  }

  /// Numeric argument of a math function or a gate parameter.
  /// An Int, a Float, an F32 or an angle; its type.
  Type numeric_arg(const Expr& e, const std::string& where) {
    const Type t = check_expr(e);
    if (!t.numeric() && t.kind != K::F32 && t.kind != K::Angle && t.kind != K::Error && t.kind != K::Any) {
      error(e.span, "E0302", where + " needs a number or an angle, found " + t.str());
    }
    return t;
  }

  /// The two numbers of `atan2`, `hypot`, `fmod`, `min`, `max` and `pow`, typed together, so
  /// that a literal beside an F32 is an F32. True when one of them is an F32: the function
  /// then works on two F32 values and gives one (an error says so when the other is not).
  bool f32_pair(const Expr& call, Type& a, Type& b) {
    ++silent;
    pair_types(*call.args[0], *call.args[1], a, b);
    --silent;
    if (a.kind != K::F32 && b.kind != K::F32) return false;
    pair_types(*call.args[0], *call.args[1], a, b);
    if (a.kind != b.kind && a.kind != K::Error && b.kind != K::Error) {
      error(call.span, "E0302", "`" + call.text + "` cannot mix " + a.str() + " and " + b.str(),
            "convert explicitly: f32(...) on the " + (a.kind == K::F32 ? b.str() : a.str()) + ", or float(...) on the F32");
    }
    return true;
  }

  bool arity(const Expr& e, std::size_t lo, std::size_t hi) {
    if (e.args.size() >= lo && e.args.size() <= hi) return true;
    const std::string want = lo == hi ? std::to_string(lo) : std::to_string(lo) + " to " + std::to_string(hi);
    error(e.span, "E0303",
          "`" + e.text + "` takes " + want + (hi == 1 ? " argument" : " arguments") + ", found " +
              std::to_string(e.args.size()));
    for (const ExprPtr& arg : e.args) check_expr(*arg);
    return false;
  }

  Type hits_of(const std::string& space) { return list_of(make(K::Hit, space)); }

  /// `par_collect(range(a, b), f)`, `par_fold(range(a, b), init, step, combine)` and
  /// `par_for(range(a, b), f)` of std:list become calls of the forms over a range
  /// (`par_collect_range(a, b, f)`, ...), which give the same and never make the list of the
  /// integers. Only the library's own functions are read so; the call is changed before
  /// anything of it is checked.
  void over_range(const Expr& written) {
    const std::string& fn = written.text;
    if (written.method != 0 || written.args.empty() || !written.names.empty()) return;
    if (fn != "par_collect" && fn != "par_fold" && fn != "par_for") return;
    const auto kernel = generics.find(fn);
    const auto ranged = generics.find(fn + "_range");
    if (kernel == generics.end() || ranged == generics.end() || !kernel->second->kernel || !ranged->second->kernel ||
        info.funcs.count(fn) != 0 || find(fn) != nullptr) {
      return;
    }
    const Expr& first = *written.args[0];
    if (first.kind != Expr::Kind::Call || first.text != "range" || first.method != 0 || first.args.size() != 2 || !first.names.empty() ||
        find("range") != nullptr) {
      return;
    }
    const auto range = info.func_decls.find("range");
    if (range == info.func_decls.end() || range->second->span.file < kLibraryFile) return;
    Expr& e = const_cast<Expr&>(written);  // the tree is the caller's own; see settle_call
    ExprPtr whole = std::move(e.args[0]);
    std::vector<ExprPtr> args;
    args.push_back(std::move(whole->args[0]));
    args.push_back(std::move(whole->args[1]));
    for (std::size_t i = 1; i < e.args.size(); ++i) args.push_back(std::move(e.args[i]));
    e.args = std::move(args);
    e.text = fn + "_range";
    retired.push_back(std::shared_ptr<const Expr>(std::move(whole)));
  }

  Type call_type(const Expr& e) {
    if (e.method == 1) settle_call(e);
    if (lost_receivers.count(&e) != 0) {
      for (const ExprPtr& a : e.args) {
        if (!names_function(*a)) check_expr(*a);
      }
      return make(K::Error);
    }
    if (e.kind == Expr::Kind::Apply || calls_value(e)) return apply_type(e);  // a variable or a field that holds a function
    const std::string& fn = e.text;
    const auto arg = [&e](std::size_t i) -> const Expr& { return *e.args[i]; };
    // A struct or an enum with type parameters: the one made for the types of this use.
    if (const std::string pattern = built_pattern(e); !pattern.empty()) {
      const std::string made = made_for_use(e, pattern);
      if (made.empty()) {
        for (const ExprPtr& a : e.args) check_expr(*a);
        return make(K::Error);
      }
      if (const auto st = info.structs.find(made); st != info.structs.end()) return construct_struct(e, made, st->second);
      if (!e.names.empty()) error(e.span, "E0303", "only a struct is built with named values; `" + fn + "` takes its values in order");
      return build_variant(e, made, info.variants.at(fn).second);
    }
    if (!e.names.empty() && info.structs.count(fn) == 0) {
      error(e.span, "E0303", "only a struct is built with named values; `" + fn + "` takes its arguments in order");
    }

    over_range(e);

    // --- a function with type parameters becomes the function for the types of this call ---
    if (const auto pattern = generics.find(fn); pattern != generics.end() && info.funcs.count(fn) == 0) {
      if (!instantiate(e, *pattern->second)) {
        for (const ExprPtr& a : e.args) {
          if (!names_function(*a)) check_expr(a->kind == Expr::Kind::InOut ? *a->args[0] : *a);
        }
        return make(K::Error);
      }
    }

    // --- variables shadow nothing callable; user functions first --------------------
    if (const auto it = info.funcs.find(fn); it != info.funcs.end()) {
      const FuncSig& sig = it->second;
      if (sig.effects != kPure) need(sig.effects, &e, e.span, "calling `" + fn + "`");
      if (e.args.size() != sig.params.size()) {
        if (e.method == 2 && sig.params.empty()) {
          error(e.span, "E0303", "`" + fn + "` takes no value in front", "call it on the type: `" + fn + "()`");
        } else if (e.method == 2) {
          error(e.span, "E0303",
                "`" + fn + "` takes " + std::to_string(sig.params.size() - 1) + " argument(s) after the value in front, found " +
                    std::to_string(e.args.size() - 1));
        } else {
          error(e.span, "E0303",
                "`" + fn + "` takes " + std::to_string(sig.params.size()) + " argument(s), found " + std::to_string(e.args.size()));
        }
        for (const ExprPtr& a : e.args) {
          // The `inout` in front of a method's value was put there when the call was settled.
          check_expr(e.method == 2 && a == e.args[0] && a->kind == Expr::Kind::InOut ? *a->args[0] : *a);
        }
        return sig.ret;
      }
      // The variables a `fn` changes travel as `inout` arguments after those written: from
      // `carried` on. `taker` is the function the `fn` was handed to.
      std::size_t carried = e.args.size();
      std::string taker;
      if (e.written) {
        if (const auto pattern = generics.find(e.written->text); pattern != generics.end()) {
          taker = pattern->first;
          carried = 0;
          for (const Param& p : pattern->second->params) carried += p.type.is_fn ? 0 : 1;
        }
      }
      // A call that changes a variable stands on its own: nothing else in the statement then
      // reads that variable. (What travels with a function handed in - `f#0` - is no name the
      // statement can read: a call may lend it wherever it stands.)
      bool own_lend = false;  // an `inout` the call itself writes
      std::string by_fn;      // the first variable a `fn` of the call changes
      for (std::size_t i = 0; i < e.args.size(); ++i) {
        if (!sig.lends(i)) continue;
        const Expr* place = arg(i).kind == Expr::Kind::InOut ? arg(i).args[0].get() : nullptr;
        if (place != nullptr && place->kind == Expr::Kind::Ident && place->text.find('#') != std::string::npos) continue;
        if (i < carried || place == nullptr) own_lend = true;
        else if (by_fn.empty()) by_fn = root_of(*place);
      }
      if ((own_lend || !by_fn.empty()) && !stands_alone(e)) {
        const std::string how =
            "make it the statement, or the whole value of a `let`, an assignment, a `return`, an `if`, a `while` or a `match` (a `try` in front is fine)";
        if (own_lend || taker.empty()) {
          error(e.span, "E0320", "a call that changes an `inout` argument stands on its own", how);
        } else {
          error(e.span, "E0320", "the `fn` handed to `" + taker + "` changes `" + by_fn + "`: such a call stands on its own", how);
        }
      }
      std::set<std::string> lent;
      for (std::size_t i = 0; i < e.args.size(); ++i) {
        const Type& want = sig.params[i].second;
        const std::string nth = e.method != 2 ? "argument " + std::to_string(i + 1) + " of `" + fn + "`"
                                : i == 0      ? "the value in front of `" + fn + "`"
                                              : "argument " + std::to_string(i) + " of `" + fn + "`";
        if (sig.lends(i)) {
          if (arg(i).kind != Expr::Kind::InOut) {
            check_expr(arg(i));
            error(arg(i).span, "E0320", nth + " is changed by the function: write `inout` in front of the variable it may change",
                  "`" + fn + "(inout " + format(arg(i)) + ")`");
            continue;
          }
          const Expr& target = *arg(i).args[0];
          const Type got = check_place(target, "an `inout` argument");
          remember(arg(i), got);
          if (got.kind != K::Error && want.kind != K::Error && !(got == want)) {
            error(target.span, "E0302", nth + " is `inout` and needs a " + want.str() + " itself, found " + got.str());
          }
          // The function holds the variable for the length of the call: nothing else in the call reads it.
          const std::string root = root_of(target);
          for (std::size_t j = 0; j < e.args.size(); ++j) {
            if (j == i || root.empty()) continue;
            if (j < i && sig.lends(j) && e.args[j]->kind == Expr::Kind::InOut) continue;  // said once, at the first of the two
            const Expr& other = e.args[j]->kind == Expr::Kind::InOut ? *e.args[j]->args[0] : *e.args[j];
            if (const std::size_t mark = root.find('#'); mark != std::string::npos) {
              // What travels with a function handed in. Another argument reaches it only through a
              // call of that function, which is over before this call begins; what cannot be is
              // the same function handed to two parameters of one call.
              if (e.args[j]->kind != Expr::Kind::InOut || root_of(other) != root) continue;
              const std::string holder = root.substr(0, mark);
              error(e.span, "E0320",
                    "`" + holder + "` holds a `fn` that changes a variable of the function it is written in: one call takes `" + holder +
                        "` for one of its parameters, not for two");
              break;
            }
            if (!mentions(other, root)) continue;
            if (i >= carried && !taker.empty()) {
              error(e.args[j]->span, "E0320",
                    "`" + root + "` is changed by a `fn` handed to `" + taker + "`: the same call cannot use it again",
                    j >= carried ? "one `fn` of a call changes it, so no other `fn` of that call reads or changes it"
                                 : "copy what the other argument needs into a `let` first");
            } else {
              error(e.args[j]->span, "E0320",
                    "`" + root + "` is lent to `" + fn + "` as " + nth + ": the same call cannot use it again",
                    "copy what the other argument needs into a `let` first");
            }
            break;
          }
          continue;
        }
        if (arg(i).kind == Expr::Kind::InOut) {
          check_place(*arg(i).args[0], "an `inout` argument");
          error(arg(i).span, "E0320", "`" + fn + "` does not change its argument " + std::to_string(i + 1) + ": it is not declared `inout`");
          continue;
        }
        if (affine(want)) {
          // A qubit argument is lent for the call: it must be live, and lent once.
          const Type got = check_expr(arg(i));
          if (!fits(got, want)) error(arg(i).span, "E0302", nth + " needs " + want.str() + ", found " + got.str());
          use_qubit(arg(i), "the call of `" + fn + "`");
          if (!lent.insert(format(arg(i))).second) {
            error(arg(i).span, "E0503", describe(arg(i)) + " is passed twice to `" + fn + "`; a qubit cannot be in two places");
          }
        } else {
          expect_type(arg(i), want, nth);
        }
      }
      return sig.ret;
    }
    // --- actor references: Name("key") ----------------------------------------------------
    if (info.actors.count(fn) != 0) {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "the key of an actor reference");
      return make(K::Actor, fn);
    }

    // --- structs, variants, Option and Result -----------------------------------------------
    if ((standins.count(fn) != 0 || standins.count(fn + "$") != 0) && info.funcs.count(fn) == 0 && generics.count(fn) == 0) {
      for (const ExprPtr& a : e.args) check_expr(*a);
      error(e.span, "E0302", "`" + fn + "` stands for a type: a value of it is not built here",
            "take one as an argument, or ask for a trait with a function that gives one (`def zero() -> Self;`, then `" + fn + ".zero()`)");
      return make(K::Error);
    }
    if (const auto st = info.structs.find(fn); st != info.structs.end()) return construct_struct(e, fn, st->second);
    if (const auto found = info.variants.find(fn); found != info.variants.end()) {
      return build_variant(e, found->second.first, found->second.second);
    }
    if (fn == "Some") {
      if (!arity(e, 1, 1)) return make(K::Error);
      const Type inner = check_expr(arg(0));
      if (!data(inner) && inner.kind != K::Error) error(arg(0).span, "E0302", "an Option cannot hold a " + inner.str());
      return option_of(inner);
    }
    if (fn == "Ok" || fn == "Err" || fn == "map") {
      for (const ExprPtr& a : e.args) check_expr(*a);
      error(e.span, "E0312", "the type of this `" + fn + "(...)` is not known here",
            fn == "map" ? "say what the map holds: `var m: Map<String, Int> = map();`"
                        : "say which Result it is: a declared variable, a parameter or the function's result gives it");
      return make(K::Error);
    }
    if (fn == "is_some" || fn == "is_none" || fn == "is_ok" || fn == "is_err") {
      if (arity(e, 1, 1)) {
        const Type t = check_expr(arg(0));
        const K want = fn == "is_some" || fn == "is_none" ? K::Option : K::Result;
        if (t.kind != want && t.kind != K::Error && t.kind != K::Any) {
          error(arg(0).span, "E0302", "`" + fn + "` needs " + (want == K::Option ? "an Option" : "a Result") + ", found " + t.str());
        }
      }
      return make(K::Bool);
    }
    if (fn == "unwrap" || fn == "unwrap_or") {
      if (!arity(e, fn == "unwrap" ? 1 : 2, fn == "unwrap" ? 1 : 2)) return make(K::Error);
      const Type t = check_expr(arg(0));
      if (t.kind != K::Option && t.kind != K::Result) {
        if (e.args.size() == 2) check_expr(arg(1));
        if (t.kind != K::Error && t.kind != K::Any) error(arg(0).span, "E0302", "`" + fn + "` needs an Option or a Result, found " + t.str());
        return t.kind == K::Any ? make(K::Any) : make(K::Error);
      }
      const Type inner = t.elem ? *t.elem : make(K::Any);
      if (e.args.size() == 2) expect_type(arg(1), inner, "the value `unwrap_or` falls back to");
      return inner;
    }

    // --- maps, byte lists, slices -----------------------------------------------------------
    if (fn == "has" || fn == "get") {
      if (!arity(e, 2, 2)) return fn == "has" ? make(K::Bool) : make(K::Error);
      const Type m = check_expr(arg(0));
      if (m.kind != K::Map) {
        check_expr(arg(1));
        if (m.kind != K::Error && m.kind != K::Any) error(arg(0).span, "E0302", "`" + fn + "` needs a map, found " + m.str());
        return fn == "has" ? make(K::Bool) : make(K::Error);
      }
      expect_type(arg(1), m.elem ? *m.elem : make(K::Any), "the key");
      return fn == "has" ? make(K::Bool) : option_of(m.elem2 ? *m.elem2 : make(K::Any));
    }
    if (fn == "keys" || fn == "values") {
      if (!arity(e, 1, 1)) return make(K::Error);
      const Type m = check_expr(arg(0));
      if (m.kind != K::Map) {
        if (m.kind != K::Error && m.kind != K::Any) error(arg(0).span, "E0302", "`" + fn + "` needs a map, found " + m.str());
        return make(K::Error);
      }
      const std::shared_ptr<Type>& part = fn == "keys" ? m.elem : m.elem2;
      return list_of(part ? *part : make(K::Any));
    }
    // Grammars learned from treebanks (std:grammar): learning and reading are functions of their arguments; loading
    // gives a name its grammar for the rest of the program.
    if (fn == "grammar_learn") {
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::String), "the treebank, in CoNLL-U");
        expect_type(arg(1), make(K::String), "the plain text the groups of words are learned from");
      }
      return result_of(list_of(make(K::U8)), make(K::String));
    }
    if (fn == "grammar_load") {
      need(kIo, &e, e.span, "`grammar_load`");
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::String), "the grammar's name");
        expect_type(arg(1), list_of(make(K::U8)), "the grammar");
      }
      return result_of(make(K::Unit), make(K::String));
    }
    if (fn == "grammar_read" || fn == "grammar_scores") {
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::String), "the grammar's name");
        expect_type(arg(1), make(K::String), fn == "grammar_read" ? "the text" : "the treebank, in CoNLL-U");
      }
      return result_of(list_of(make(K::U8)), make(K::String));
    }
    if (fn == "grammar_relations" || fn == "grammar_tags") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "the grammar's name");
      return result_of(list_of(make(K::String)), make(K::String));
    }
    // Grammars written as rules (std:links): compiling and reading are functions of their arguments; loading gives a
    // name its grammar for the rest of the program.
    if (fn == "links_compile") {
      if (arity(e, 2, 2)) {
        expect_type(arg(0), map_of(make(K::String), make(K::String)), "the dictionary's files, by their paths");
        expect_type(arg(1), make(K::String), "the dictionary's language: the directory of its files");
      }
      return result_of(list_of(make(K::U8)), make(K::String));
    }
    if (fn == "links_load") {
      need(kIo, &e, e.span, "`links_load`");
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::String), "the grammar's name");
        expect_type(arg(1), list_of(make(K::U8)), "the grammar");
      }
      return result_of(make(K::Unit), make(K::String));
    }
    if (fn == "links_read") {
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::String), "the grammar's name");
        expect_type(arg(1), make(K::String), "the text");
      }
      return result_of(list_of(make(K::U8)), make(K::String));
    }
    if (fn == "links_acceptable") {
      if (arity(e, 5, 5)) {
        expect_type(arg(0), make(K::String), "the grammar's name");
        expect_type(arg(1), make(K::Int), "the number of words of the sentence");
        expect_type(arg(2), list_of(make(K::Int)), "the left end of each link");
        expect_type(arg(3), list_of(make(K::Int)), "the right end of each link");
        expect_type(arg(4), list_of(make(K::String)), "the name of each link");
      }
      return result_of(make(K::Bool), make(K::String));
    }
    if (fn == "links_sentences") {
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::String), "the grammar's name");
        expect_type(arg(1), make(K::String), "the text");
      }
      return result_of(list_of(make(K::U8)), make(K::String));
    }
    if (fn == "links_prepare") {
      if (arity(e, 4, 4)) {
        expect_type(arg(0), make(K::String), "the grammar's name");
        expect_type(arg(1), list_of(make(K::String)), "the tokens as written");
        expect_type(arg(2), list_of(make(K::Int)), "where each token starts in the text");
        expect_type(arg(3), list_of(make(K::Int)), "where each token ends in the text");
      }
      return result_of(list_of(make(K::U8)), make(K::String));
    }
    if (fn == "links_class") {
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::String), "the grammar's name");
        expect_type(arg(1), make(K::String), "the word");
      }
      return result_of(make(K::String), make(K::String));
    }
    if (fn == "links_dictionary") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "the grammar's name");
      return result_of(list_of(make(K::U8)), make(K::String));
    }
    if (fn == "links_names") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "the grammar's name");
      return result_of(list_of(make(K::String)), make(K::String));
    }
    if (fn == "links_entries") {
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::String), "the grammar's name");
        expect_type(arg(1), make(K::String), "the word");
      }
      return result_of(list_of(make(K::String)), make(K::String));
    }
    if (fn == "bytes") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "`bytes`");
      return list_of(make(K::U8));
    }
    if (fn == "text") {
      if (arity(e, 1, 1)) expect_type(arg(0), list_of(make(K::U8)), "`text`");
      return make(K::String);
    }
    if (fn == "slice") {
      if (!arity(e, 3, 3)) return make(K::Error);
      const Type t = check_expr(arg(0));
      expect_type(arg(1), make(K::Int), "the start of a slice");
      expect_type(arg(2), make(K::Int), "the end of a slice");
      if (t.kind != K::List && t.kind != K::Vec && t.kind != K::String && t.kind != K::Error && t.kind != K::Any) {
        error(arg(0).span, "E0302", "`slice` needs a list, a vector or a string, found " + t.str());
        return make(K::Error);
      }
      return as_list(t);  // part of an array is a list
    }

    // --- changes made where the value is: the first argument is a place ------------------------
    if ((fn == "append" || fn == "pop" || fn == "clear" || fn == "erase") && &e != mutator_ok) {
      error(e.span, "E0315",
            "`" + fn + "` changes its first argument where it is, so it stands alone: as a statement, or as the whole value of a `let`, `var`, `=` or `return`",
            fn == "pop" || fn == "erase" ? "give its result a name first: `let item = " + fn + "(...);`" : "");
    }
    if (fn == "append") {
      if (!arity(e, 2, 2)) return make(K::Unit);
      const Type list = check_place(arg(0), "`append`");
      if (list.kind == K::Vec) {
        expect_type(arg(1), make(K::Float), "an item of a Vec");
      } else if (list.kind == K::List && list.n >= 0) {
        check_expr(arg(1));
        error(arg(0).span, "E0302", "`append` needs a list, found " + list.str() + ": an array has a fixed length");
      } else if (list.kind == K::List) {
        const Type want = list.elem ? *list.elem : make(K::Any);
        const Type item = expect_type(arg(1), want, "an item of this list");
        if (affine(item)) error(arg(1).span, "E0506", "a qubit cannot be put in a list");
      } else {
        check_expr(arg(1));
        if (list.kind != K::Error) error(arg(0).span, "E0302", "`append` needs a list, found " + list.str());
      }
      return make(K::Unit);
    }
    if (fn == "pop") {
      if (!arity(e, 1, 1)) return make(K::Error);
      const Type list = check_place(arg(0), "`pop`");
      if (list.kind == K::Vec) return make(K::Float);
      if (list.kind == K::List && list.n >= 0) {
        error(arg(0).span, "E0302", "`pop` needs a list, found " + list.str() + ": an array has a fixed length");
        return list.elem ? *list.elem : make(K::Any);
      }
      if (list.kind == K::List) return list.elem ? *list.elem : make(K::Any);
      if (list.kind != K::Error) error(arg(0).span, "E0302", "`pop` needs a list, found " + list.str());
      return make(K::Error);
    }
    if (fn == "clear") {
      if (arity(e, 1, 1)) {
        const Type t = check_place(arg(0), "`clear`");
        if ((t.kind != K::List && t.kind != K::Vec && t.kind != K::Map && t.kind != K::Error) || (t.kind == K::List && t.n >= 0)) {
          error(arg(0).span, "E0302", "`clear` needs a list or a map, found " + t.str() + (t.kind == K::List ? ": an array has a fixed length" : ""));
        }
      }
      return make(K::Unit);
    }
    if (fn == "erase") {
      if (!arity(e, 2, 2)) return make(K::Bool);
      const Type m = check_place(arg(0), "`erase`");
      if (m.kind == K::Map) {
        expect_type(arg(1), m.elem ? *m.elem : make(K::Any), "the key");
      } else {
        check_expr(arg(1));
        if (m.kind != K::Error) error(arg(0).span, "E0302", "`erase` needs a map, found " + m.str());
      }
      return make(K::Bool);
    }

    // --- ParMap, ParSet and ParIndex: lock-free and ordered, shared by every copy ---------------
    if (fn == "par_map" || fn == "par_set") {
      for (const ExprPtr& a : e.args) check_expr(*a);
      error(e.span, "E0312", "the type of this `" + fn + "()` is not known here",
            fn == "par_map" ? "say what the map holds: `let m: ParMap<String, Int> = par_map();`"
                            : "say what the set holds: `let s: ParSet<Int> = par_set();`");
      return make(K::Error);
    }
    if (const std::size_t dot = fn.find('.'); dot != std::string::npos && (fn.compare(0, dot, "ParMap") == 0 || fn.compare(0, dot, "ParSet") == 0 ||
                                                                           fn.compare(0, dot, "ParIndex") == 0)) {
      return par_call(e, fn.substr(dot + 1));
    }

    // --- Atomic<Int> and Atomic<U64>: one integer, shared by every copy, changed by atomic instructions ---
    if (fn == "atomic") {
      if (!arity(e, 1, 1)) return make(K::Error);
      const Type t = check_expr(arg(0));
      if (t.kind == K::Int || t.kind == K::U64) return atomic_of(t);
      if (t.kind != K::Error) {
        error(arg(0).span, "E0302", "`atomic` holds an Int or a U64, found " + t.str(),
              t.integral() ? "make it one first: `atomic(int(x))` or `atomic(u64(x))`" : "");
      }
      return make(K::Error);
    }
    if ((fn == "load" && e.args.size() == 1) || fn == "store" || fn == "exchange" || fn == "fetch_add" || fn == "fetch_sub" ||
        fn == "compare_exchange") {
      const std::size_t takes = fn == "load" ? 1 : fn == "compare_exchange" ? 3 : 2;
      if (!arity(e, takes, takes)) return make(K::Error);
      const Type cell = check_expr(arg(0));
      if (cell.kind != K::Atomic) {
        if (cell.kind != K::Error && cell.kind != K::Any) {
          error(arg(0).span, "E0302", "`" + fn + "` works on an Atomic<Int> or an Atomic<U64>, found " + cell.str(),
                "make one with `atomic(0)`, and hand it to the functions that share it");
        }
        for (std::size_t i = 1; i < e.args.size(); ++i) check_expr(arg(i));
        return make(K::Error);
      }
      const Type item = cell.elem ? *cell.elem : make(K::Int);
      for (std::size_t i = 1; i < e.args.size(); ++i) {
        const std::string what = fn == "compare_exchange" ? (i == 1 ? "the value `compare_exchange` expects" : "the value it puts in")
                                                          : "the value `" + fn + "` takes";
        expect_type(arg(i), item, what);
      }
      return fn == "store" ? make(K::Unit) : item;
    }

    // --- integers of a fixed width ---------------------------------------------------------------
    static constexpr std::pair<std::string_view, K> casts[] = {{"u8", K::U8},   {"u16", K::U16}, {"u32", K::U32}, {"u64", K::U64},
                                                               {"i8", K::I8},   {"i16", K::I16}, {"i32", K::I32}, {"u128", K::U128},
                                                               {"i128", K::I128}};
    if (const std::optional<K> cast = kind_named(casts, fn)) {
      if (arity(e, 1, 1)) {
        const Type t = check_expr(arg(0));
        if (!t.integral() && t.kind != K::Bool && t.kind != K::Error && t.kind != K::Any) {
          error(arg(0).span, "E0302", "`" + fn + "` converts an integer (it keeps the low bits), found " + t.str(),
                t.floating() ? "make it an Int first: `" + fn + "(int(x))`" : "");
        }
      }
      return make(*cast);
    }

    // --- math ---------------------------------------------------------------------------
    if (fn == "round") {  // round(x) -> Int; round(x, decimals) -> Float (F32 for an F32)
      Type x = make(K::Error);
      if (arity(e, 1, 2)) {
        x = numeric_arg(arg(0), "`round`");
        if (e.args.size() == 2) expect_type(arg(1), make(K::Int), "the number of decimals");
      }
      return e.args.size() == 2 ? make(x.kind == K::F32 ? K::F32 : K::Float) : make(K::Int);
    }
    static const std::set<std::string> unary_math = {"sqrt", "sin", "cos", "tan", "asin", "acos", "atan",
                                                     "exp",  "log", "log2", "log10", "abs", "floor", "ceil"};
    if (unary_math.count(fn) != 0) {  // of an F32, an F32: worked out as a Float, then rounded
      Type x = make(K::Error);
      if (arity(e, 1, 1)) {
        // abs, sqrt, exp, acos and asin of a Vec: of each item, one fused kernel (src/fuse.hpp).
        x = check_expr(arg(0));
        if (x.kind == K::Vec && fuse::elementwise(fn) != 0) return make(K::Vec);
        if (!x.numeric() && x.kind != K::F32 && x.kind != K::Angle && x.kind != K::Error && x.kind != K::Any) {
          error(arg(0).span, "E0302",
                "`" + fn + "` needs a number or an angle" + std::string(fuse::elementwise(fn) != 0 ? ", or a Vec," : "") + " found " + x.str());
        }
      }
      if (fn == "abs" && e.args.size() == 1 && x.kind == K::Int) return make(K::Int);
      if (fn == "floor" || fn == "ceil") return make(K::Int);
      return make(x.kind == K::F32 ? K::F32 : K::Float);
    }
    if (fn == "atan2" || fn == "hypot" || fn == "fmod") {
      if (!arity(e, 2, 2)) return make(K::Float);
      Type a;
      Type b;
      if (f32_pair(e, a, b)) return make(K::F32);
      numeric_arg(arg(0), "`" + fn + "`");
      numeric_arg(arg(1), "`" + fn + "`");
      return make(K::Float);
    }
    if (fn == "is_finite" || fn == "is_nan" || fn == "mantissa" || fn == "exponent") {
      Type x = make(K::Error);
      if (arity(e, 1, 1)) x = numeric_arg(arg(0), "`" + fn + "`");
      if (fn == "mantissa") return make(x.kind == K::F32 ? K::F32 : K::Float);
      return fn == "exponent" ? make(K::Int) : make(K::Bool);
    }
    if (fn == "ldexp") {
      Type x = make(K::Error);
      if (arity(e, 2, 2)) {
        x = numeric_arg(arg(0), "`ldexp`");
        expect_type(arg(1), make(K::Int), "the power of two of `ldexp`");
      }
      return make(x.kind == K::F32 ? K::F32 : K::Float);
    }
    if (fn == "f32_bits") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::F32), "`f32_bits`");
      return make(K::U32);
    }
    if (fn == "f32_from_bits") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::U32), "`f32_from_bits`");
      return make(K::F32);
    }
    if (fn == "float_bits") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::Float), "`float_bits`");
      return make(K::U64);
    }
    if (fn == "float_from_bits") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::U64), "`float_from_bits`");
      return make(K::Float);
    }
    if (fn == "count_ones" || fn == "leading_zeros" || fn == "trailing_zeros" || fn == "rotate_left" || fn == "rotate_right") {
      const bool rotate = fn == "rotate_left" || fn == "rotate_right";
      if (!arity(e, rotate ? 2 : 1, rotate ? 2 : 1)) return rotate ? make(K::Error) : make(K::Int);
      const Type t = check_expr(arg(0));
      if (!t.integral() && t.kind != K::Error && t.kind != K::Any) {
        error(arg(0).span, "E0302", "`" + fn + "` works on the bits of an integer, found " + t.str(),
              t.kind == K::Float ? "the bits of a Float are `float_bits(x)`" : t.kind == K::F32 ? "the bits of an F32 are `f32_bits(x)`" : "");
      }
      if (rotate) expect_type(arg(1), make(K::Int), "the number of places of `" + fn + "`");
      return rotate ? (t.integral() ? t : make(K::Error)) : make(K::Int);
    }
    if (fn == "parse_float") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "`parse_float`");
      return option_of(make(K::Float));
    }
    if (fn == "shortest") {
      if (arity(e, 1, 1)) numeric_arg(arg(0), "`shortest`");
      return make(K::String);
    }
    if (fn == "fixed") {
      if (arity(e, 2, 2)) {
        numeric_arg(arg(0), "`fixed`");
        expect_type(arg(1), make(K::Int), "the number of decimals of `fixed`");
      }
      return make(K::String);
    }
    if (fn == "min" || fn == "max" || fn == "pow") {
      if (!arity(e, 2, 2)) return make(K::Float);
      {
        Type a;
        Type b;
        if (f32_pair(e, a, b)) return make(K::F32);
      }
      if (fn != "pow") {  // two integers of one fixed width
        Type a;
        Type b;
        ++silent;
        pair_types(arg(0), arg(1), a, b);
        --silent;
        if (a.fixed() && a.kind == b.kind) {
          pair_types(arg(0), arg(1), a, b);
          return a;
        }
      }
      numeric_arg(arg(0), "`" + fn + "`");
      numeric_arg(arg(1), "`" + fn + "`");
      const Type a = info.expr_types[&arg(0)];
      const Type b = info.expr_types[&arg(1)];
      return fn != "pow" && a.kind == K::Int && b.kind == K::Int ? make(K::Int) : make(K::Float);
    }
    if (fn == "int" || fn == "float") {
      if (arity(e, 1, 1)) {
        const Type t = check_expr(arg(0));
        const bool ok = t.numeric() || t.fixed() || t.kind == K::F32 || t.kind == K::Angle || t.kind == K::Bool || t.kind == K::CBit ||
                        t.kind == K::CReg || t.kind == K::Duration || t.kind == K::Any || t.kind == K::Error;
        if (!ok) error(arg(0).span, "E0302", "`" + fn + "` cannot convert " + t.str());
      }
      return fn == "int" ? make(K::Int) : make(K::Float);
    }
    if (fn == "f32") {  // to the nearest F32 (by way of a Float)
      if (arity(e, 1, 1)) {
        const Type t = check_expr(arg(0));
        const bool ok = t.numeric() || t.fixed() || t.kind == K::F32 || t.kind == K::Bool || t.kind == K::Any || t.kind == K::Error;
        if (!ok) error(arg(0).span, "E0302", "`f32` cannot convert " + t.str());
      }
      return make(K::F32);
    }
    if (fn == "deg" || fn == "rad") {
      if (arity(e, 1, 1)) numeric_arg(arg(0), "`" + fn + "`");
      return make(K::Angle);
    }
    if (fn == "str") {
      if (arity(e, 1, 2)) {
        const Type t = check_expr(arg(0));
        if (affine(t)) error(arg(0).span, "E0506", "a qubit has no text form; measure it first");
        if (e.args.size() == 2) {  // str(x, digits): a number with that many significant digits
          if (!t.numeric() && t.kind != K::F32 && t.kind != K::Error && t.kind != K::Any) {
            error(arg(0).span, "E0302", "`str(x, digits)` writes a number, found " + t.str());
          }
          expect_type(arg(1), make(K::Int), "the number of significant digits of `str`");
        }
      }
      return make(K::String);
    }
    if (fn == "len") {
      if (arity(e, 1, 1)) {
        const Type t = check_expr(arg(0));
        const bool ok = t.kind == K::List || t.kind == K::Vec || t.kind == K::String || t.kind == K::QReg ||
                        t.kind == K::CReg || t.kind == K::Map || t.kind == K::Any || t.kind == K::Error;
        if (!ok) error(arg(0).span, "E0302", "`len` needs a list, a vector, a string, a map or a register, found " + t.str());
      }
      return make(K::Int);
    }
    // Elliptic conformal geometric algebra (src/ecga.cpp): a multivector is a Vec of 2^(n+2)
    // coordinates; points, normals and translations are Vecs of n; counts are Ints.
    if (fn == "ga_apply_all" || fn == "ga_gp_all") {
      // One versor (or multivector) and a list of multivectors: v x ~v, or v x, for each.
      const Type all = list_of(make(K::Vec));
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::Vec), "`" + fn + "`");
        expect_type(arg(1), all, "the multivectors of `" + fn + "`");
      }
      return all;
    }
    if (fn.size() > 3 && fn.compare(0, 3, "ga_") == 0) {
      struct Signature {
        const char* name;
        std::vector<K> params;
        K result;
      };
      static const std::vector<Signature> algebra = {
          {"ga_gp", {K::Vec, K::Vec}, K::Vec},      {"ga_outer", {K::Vec, K::Vec}, K::Vec},
          {"ga_inner", {K::Vec, K::Vec}, K::Vec},   {"ga_rev", {K::Vec}, K::Vec},
          {"ga_grade", {K::Vec, K::Int}, K::Vec},   {"ga_dual", {K::Vec}, K::Vec},
          {"ga_undual", {K::Vec}, K::Vec},          {"ga_norm", {K::Vec}, K::Float},
          {"ga_blade", {K::Int, K::Int}, K::Vec},   {"ga_e0", {K::Int}, K::Vec},
          {"ga_einf", {K::Int}, K::Vec},            {"ga_point", {K::Vec}, K::Vec},
          {"ga_unpoint", {K::Vec}, K::Vec},         {"ga_sphere", {K::Vec, K::Float}, K::Vec},
          {"ga_plane", {K::Vec, K::Float}, K::Vec}, {"ga_meet", {K::Vec, K::Vec}, K::Vec},
          {"ga_join", {K::Vec, K::Vec}, K::Vec},    {"ga_rotor", {K::Vec, K::Float}, K::Vec},
          {"ga_translator", {K::Vec}, K::Vec},      {"ga_dilator", {K::Int, K::Float}, K::Vec},
          {"ga_apply", {K::Vec, K::Vec}, K::Vec},   {"ga_dist", {K::Vec, K::Vec}, K::Float},
      };
      for (const Signature& sig : algebra) {
        if (fn != sig.name) continue;
        if (arity(e, sig.params.size(), sig.params.size())) {
          for (std::size_t i = 0; i < sig.params.size(); ++i) expect_type(arg(i), make(sig.params[i]), "`" + fn + "`");
        }
        return make(sig.result);
      }
    }
    // The rest of the algebra (src/ecga_ops.cpp): the objects and relations a meaning engine
    // reads, the conformal maps, every grade and involution, inverses, exp and log. V is a
    // multivector or a point (a Vec), Vs a list of points, F a Float, I an Int, S a String.
    if (fn.size() > 3 && fn.compare(0, 3, "ga_") == 0) {
      enum class P { V, Vs, F, Is, S };
      struct Op {
        const char* name;
        std::vector<P> params;
        P result;
      };
      static const std::vector<Op> ops = {
          // objects and relations
          {"ga_cap", {P::V, P::F}, P::V},
          {"ga_cap_center", {P::V}, P::V},
          {"ga_cap_radius", {P::V}, P::F},
          {"ga_cap_distance", {P::V, P::V}, P::F},
          {"ga_round", {P::Vs}, P::V},
          {"ga_flat", {P::Vs}, P::V},
          {"ga_center", {P::V}, P::V},
          {"ga_radius2", {P::V}, P::F},
          {"ga_direction", {P::V}, P::V},
          {"ga_location", {P::V}, P::V},
          {"ga_euclid", {P::V}, P::V},
          {"ga_ends", {P::V}, P::Vs},
          {"ga_other_end", {P::V, P::V}, P::V},
          {"ga_kind", {P::V}, P::S},
          {"ga_inversive", {P::V, P::V}, P::F},
          {"ga_angle", {P::V, P::V}, P::F},
          {"ga_relation", {P::V, P::V}, P::S},
          {"ga_lens", {P::V, P::V}, P::V},
          {"ga_radical", {P::V, P::V}, P::V},
          {"ga_signed_distance", {P::V, P::V}, P::F},
          {"ga_gap", {P::V, P::V}, P::F},
          // conformal maps
          {"ga_sandwich", {P::V, P::V}, P::V},
          {"ga_dilator_at", {P::V, P::F}, P::V},
          {"ga_inversion", {P::V, P::F}, P::V},
          {"ga_reflection", {P::V, P::F}, P::V},
          {"ga_transversor", {P::V}, P::V},
          {"ga_motor", {P::V, P::V, P::F}, P::V},
          {"ga_sphere_rotor", {P::V, P::V}, P::V},
          {"ga_boost", {P::V, P::F}, P::V},
          // grades, involutions, products, inverses
          {"ga_involute", {P::V}, P::V},
          {"ga_conjugate", {P::V}, P::V},
          {"ga_scalar", {P::V}, P::F},
          {"ga_grades", {P::V}, P::Is},
          {"ga_even", {P::V}, P::V},
          {"ga_odd", {P::V}, P::V},
          {"ga_rcontract", {P::V, P::V}, P::V},
          {"ga_scalar_product", {P::V, P::V}, P::F},
          {"ga_commutator", {P::V, P::V}, P::V},
          {"ga_vee", {P::V, P::V}, P::V},
          {"ga_versor_inverse", {P::V}, P::V},
          {"ga_inverse", {P::V}, P::V},
          {"ga_normalize", {P::V}, P::V},
          {"ga_project", {P::V, P::V}, P::V},
          {"ga_reject", {P::V, P::V}, P::V},
          // exponential and logarithm
          {"ga_exp", {P::V}, P::V},
          {"ga_log", {P::V}, P::V},
          {"ga_sqrt", {P::V}, P::V},
          {"ga_interp", {P::V, P::V, P::F}, P::V},
      };
      const auto type_of = [](P p) {
        switch (p) {
          case P::V:
            return make(K::Vec);
          case P::Vs:
            return list_of(make(K::Vec));
          case P::F:
            return make(K::Float);
          case P::Is:
            return list_of(make(K::Int));
          case P::S:
            break;
        }
        return make(K::String);
      };
      for (const Op& op : ops) {
        if (fn != op.name) continue;
        if (arity(e, op.params.size(), op.params.size())) {
          for (std::size_t i = 0; i < op.params.size(); ++i) expect_type(arg(i), type_of(op.params[i]), "`" + fn + "`");
        }
        return type_of(op.result);
      }
    }
    if (fn == "dot" || fn == "dot_accurate") {
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::Vec), "`" + fn + "`");
        expect_type(arg(1), make(K::Vec), "`" + fn + "`");
      }
      return make(K::Float);
    }
    if (fn == "norm_accurate") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::Vec), "`norm_accurate`");
      return make(K::Float);
    }
    if (fn == "norm" || fn == "normalize") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::Vec), "`" + fn + "`");
      return fn == "norm" ? make(K::Float) : make(K::Vec);
    }
    if (fn == "matvec" || fn == "distances" || fn == "dots") {
      // A matrix is a list of rows, each a Vec: matvec(m, x) is m times x, distances(m, q)
      // the distance from each row to q, dots(a, b) each row of a against each row of b.
      const Type rows = list_of(make(K::Vec));
      if (arity(e, 2, 2)) {
        expect_type(arg(0), rows, "the matrix of `" + fn + "`");
        expect_type(arg(1), fn == "dots" ? rows : make(K::Vec), fn == "dots" ? "the second matrix of `dots`" : "`" + fn + "`");
      }
      return fn == "dots" ? rows : make(K::Vec);
    }
    if (fn == "push") {
      if (!arity(e, 2, 2)) return make(K::Any);
      const Type list = check_expr(arg(0));
      const Type item = list.kind == K::Vec                                               ? flow(arg(1), make(K::Float))
                        : list.kind == K::List && list.elem && concrete(*list.elem) ? flow(arg(1), *list.elem)
                                                                                    : check_expr(arg(1));
      if (affine(item)) error(arg(1).span, "E0506", "a qubit cannot be put in a list");
      if (list.kind == K::Vec) {
        if (!item.numeric() && item.kind != K::Error) error(arg(1).span, "E0302", "a Vec holds numbers, found " + item.str());
        return list;
      }
      if (list.kind != K::List && list.kind != K::Error && list.kind != K::Any) {
        error(arg(0).span, "E0302", "`push` needs a list, found " + list.str());
        return make(K::Error);
      }
      if (list.kind == K::List && list.elem && list.elem->kind != K::Any && !fits(item, *list.elem)) {
        error(arg(1).span, "E0302", "the list holds " + list.elem->str() + ", found " + item.str());
      }
      if (list.kind == K::List && (!list.elem || list.elem->kind == K::Any)) return list_of(item);
      return as_list(list);  // an array with one more item is a list
    }
    if (fn == "print") {
      for (const ExprPtr& a : e.args) {
        const Type t = check_expr(*a);
        if (affine(t)) error(a->span, "E0506", "a qubit cannot be printed; measure it first");
      }
      return make(K::Unit);
    }
    if (fn == "fail") {
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "`fail`");
      return make(K::Unit);
    }
    if (fn == "assert") {
      if (arity(e, 1, 2)) {
        expect_type(arg(0), make(K::Bool), "`assert`");
        if (e.args.size() == 2) expect_type(arg(1), make(K::String), "the message of `assert`");
      }
      return make(K::Unit);
    }

    // --- typed binary records ------------------------------------------------------------------
    if (fn == "pack") {
      if (!arity(e, 1, 1)) return list_of(make(K::U8));
      const Type t = check_expr(arg(0));
      std::string why;
      if (t.kind != K::Error && !packable(t, info, why)) {
        error(arg(0).span, "E0302", "a " + t.str() + " has no packed form" + (why == t.str() ? std::string() : ": it holds a " + why),
              "numbers, Bool, String, lists, maps, structs, enums, Option and Result of such are packed; give an empty list or map its type first");
      }
      return list_of(make(K::U8));
    }
    if (fn == "unpack") {
      // Where the place it goes to names the type, flow() has checked the argument already.
      if (const auto known = info.expr_types.find(&e); known != info.expr_types.end() && known->second.kind == K::Result) return known->second;
      if (arity(e, 1, 1)) expect_type(arg(0), list_of(make(K::U8)), "the bytes `unpack` reads");
      error(e.span, "E0312", "the type of this `unpack(...)` is not known here",
            "say what the bytes hold: `let f: Result<Fact, String> = unpack(data);`, or `let f: Fact = try unpack(data);`");
      return make(K::Error);
    }

    // --- the program's arguments, files and the standard streams -----------------------------
    if (fn == "args") {
      (void)arity(e, 0, 0);
      return list_of(make(K::String));
    }
    if (fn == "open" || fn == "create" || fn == "open_append") {
      need(kIo, &e, e.span, "`" + fn + "`");
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "the path");
      return result_of(make(K::File), make(K::String));
    }
    if (fn == "stdin" || fn == "stdout" || fn == "stderr") {
      need(kIo, &e, e.span, "`" + fn + "`");
      (void)arity(e, 0, 0);
      return make(K::File);
    }
    if (fn == "read") {
      need(kIo, &e, e.span, "`read`");
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::File), "`read`");
        expect_type(arg(1), make(K::Int), "the most bytes to read");
      }
      return result_of(list_of(make(K::U8)), make(K::String));
    }
    if (fn == "read_line") {
      need(kIo, &e, e.span, "`read_line`");
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::File), "`read_line`");
      return result_of(option_of(make(K::String)), make(K::String));
    }
    if (fn == "write") {
      need(kIo, &e, e.span, "`write`");
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::File), "`write`");
        ++silent;
        const Type first = check_expr(arg(1));
        --silent;
        expect_type(arg(1), first.kind == K::String ? make(K::String) : list_of(make(K::U8)), "what `write` writes (a String or Bytes)");
      }
      return result_of(make(K::Unit), make(K::String));
    }
    if (fn == "flush" || fn == "close" || fn == "sync") {
      need(kIo, &e, e.span, "`" + fn + "`");
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::File), "`" + fn + "`");
      return result_of(make(K::Unit), make(K::String));
    }
    if (fn == "seek") {
      need(kIo, &e, e.span, "`seek`");
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::File), "`seek`");
        expect_type(arg(1), make(K::Int), "the position, in bytes from the start");
      }
      return result_of(make(K::Unit), make(K::String));
    }
    if (fn == "position") {
      need(kIo, &e, e.span, "`position`");
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::File), "`position`");
      return result_of(make(K::Int), make(K::String));
    }
    if (fn == "remove_file" || fn == "file_size" || fn == "file_exists") {
      need(kIo, &e, e.span, "`" + fn + "`");
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "the path");
      if (fn == "file_exists") return make(K::Bool);
      return result_of(make(fn == "file_size" ? K::Int : K::Unit), make(K::String));
    }
    if (fn == "rename_file") {
      need(kIo, &e, e.span, "`rename_file`");
      if (arity(e, 2, 2)) {
        expect_type(arg(0), make(K::String), "the path the file has");
        expect_type(arg(1), make(K::String), "the path the file gets");
      }
      return result_of(make(K::Unit), make(K::String));
    }

    // --- directories, the environment and the operating system's random bytes: `io` too -------
    if (fn == "list_dir" || fn == "make_dir" || fn == "remove_dir" || fn == "is_dir" || fn == "modified_ms") {
      need(kIo, &e, e.span, "`" + fn + "`");
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "the path");
      if (fn == "is_dir") return make(K::Bool);
      if (fn == "list_dir") return result_of(list_of(make(K::String)), make(K::String));
      return result_of(make(fn == "modified_ms" ? K::Int : K::Unit), make(K::String));
    }
    if (fn == "math_backend") {
      (void)arity(e, 0, 0);
      return make(K::String);
    }
    if (fn == "env") {
      need(kIo, &e, e.span, "`env`");
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::String), "the name of the variable");
      return option_of(make(K::String));
    }
    if (fn == "random_bytes") {
      need(kIo, &e, e.span, "`random_bytes`");
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::Int), "the number of bytes");
      return list_of(make(K::U8));
    }

    // --- the clocks: a reading is not a pure function, so it needs `io` as a file does ---------
    if (fn == "clock_ns" || fn == "unix_ms") {
      need(kIo, &e, e.span, "`" + fn + "`");
      (void)arity(e, 0, 0);
      return make(K::Int);
    }

    // --- spaces ---------------------------------------------------------------------------
    std::string space;
    // A space as the basis of a meaning engine: tags, caps (entries with a scope), the graph,
    // batches, files. Exact scans need actor_io; what the approximate index answers, approx_route.
    if ((fn == "insert" && e.args.size() == 4) || fn == "insert_cap") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 4, fn == "insert" ? 4 : 5) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      position_arg(arg(2), space, fn == "insert" ? "the position" : "the centre");
      if (fn == "insert") {
        expect_type(arg(3), list_of(make(K::String)), "the tags");
      } else {
        numeric_arg(arg(3), "the radius");
        if (e.args.size() == 5) expect_type(arg(4), list_of(make(K::String)), "the tags");
      }
      return make(K::Int);
    }
    if (fn == "insert_caps") {
      need(kActorIo, &e, e.span, "`insert_caps`");
      if (!arity(e, 4, 4) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), list_of(make(K::String)), "the entity names");
      expect_type(arg(2), list_of(make(K::Vec)), "the centres");
      expect_type(arg(3), list_of(make(K::Float)), "the radii");
      return make(K::Int);
    }
    if (fn == "fit_caps") {
      need(kActorIo, &e, e.span, "`fit_caps`");
      if (!arity(e, 5, 5) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), list_of(make(K::String)), "the entity names");
      expect_type(arg(2), list_of(make(K::Vec)), "the centres");
      expect_type(arg(3), list_of(make(K::Float)), "the radii");
      expect_type(arg(4), list_of(list_of(make(K::String))), "the spheres each lies in");
      return list_of(list_of(make(K::String)));
    }
    if (fn == "remove_all") {
      need(kActorIo, &e, e.span, "`remove_all`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), list_of(make(K::String)), "the entity names");
      return make(K::Int);
    }
    if (fn == "insert_all") {
      need(kActorIo, &e, e.span, "`insert_all`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), list_of(make(K::String)), "the entity names");
      expect_type(arg(2), list_of(make(K::Vec)), "the positions");
      return make(K::Int);
    }
    if (fn == "nearest_all") {
      need(kApproxRoute, &e, e.span, "`nearest_all`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), list_of(make(K::Vec)), "the queries");
      expect_type(arg(2), make(K::Int), "the number of hits");
      return list_of(hits_of(space));
    }
    if (fn == "nearest_where" || fn == "exact_where") {
      need(fn == "nearest_where" ? kApproxRoute : kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 4, 4) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the query");
      expect_type(arg(2), make(K::Int), "the number of hits");
      expect_type(arg(3), make(K::String), "the tag");
      return hits_of(space);
    }
    if (fn == "tag" || fn == "untag" || fn == "set_radius") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      if (fn == "set_radius") {
        numeric_arg(arg(2), "the radius");
      } else {
        expect_type(arg(2), make(K::String), "the tag");
      }
      return make(K::Bool);
    }
    if (fn == "tags" || fn == "cap_radius" || fn == "caps_over" || fn == "caps_under" || fn == "caps_overlapping") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      return fn == "tags" ? list_of(make(K::String)) : fn == "cap_radius" ? make(K::Float) : hits_of(space);
    }
    if (fn == "cap_relation" || fn == "cap_gap" || fn == "cap_depth" || fn == "cap_lens") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the first entity's name");
      expect_type(arg(2), make(K::String), "the second entity's name");
      return fn == "cap_relation" ? make(K::String) : make(K::Float);
    }
    if (fn == "caps_containing") {
      need(kActorIo, &e, e.span, "`caps_containing`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the query");
      return hits_of(space);
    }
    if (fn == "caps_disjoint") {
      need(kActorIo, &e, e.span, "`caps_disjoint`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      expect_type(arg(2), make(K::Int), "the number of caps");
      return hits_of(space);
    }
    if (fn == "neighbors") {
      need(kApproxRoute, &e, e.span, "`neighbors`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      expect_type(arg(2), make(K::Int), "the layer");
      return list_of(make(K::String));
    }
    if (fn == "expand") {
      need(kApproxRoute, &e, e.span, "`expand`");
      if (!arity(e, 4, 4) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      expect_type(arg(2), make(K::Int), "the number of hops");
      expect_type(arg(3), make(K::Int), "the number of entries");
      return hits_of(space);
    }
    if (fn == "graph_path") {
      need(kApproxRoute, &e, e.span, "`graph_path`");
      if (!arity(e, 4, 4) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the first entity's name");
      expect_type(arg(2), make(K::String), "the last entity's name");
      expect_type(arg(3), make(K::Int), "the number of hops");
      return list_of(make(K::String));
    }
    // --- router channels by grade (`channels: grade`): pairs and circles made from points,
    // what meets what, the walks up and down the spheres, and the search of one grade.
    if (fn == "insert_pair" || fn == "insert_circle") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      const std::size_t n = fn == "insert_pair" ? 4 : 5;
      if (!arity(e, n, n + 1) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      for (std::size_t i = 2; i < n; ++i) expect_type(arg(i), make(K::String), "the name of a point");
      if (e.args.size() == n + 1) expect_type(arg(n), list_of(make(K::String)), "the tags");
      return make(K::Int);
    }
    if (fn == "insert_pairs" || fn == "insert_circles") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      const std::size_t n = fn == "insert_pairs" ? 4 : 5;
      if (!arity(e, n, n + 1) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), list_of(make(K::String)), "the entity names");
      for (std::size_t i = 2; i < n; ++i) expect_type(arg(i), list_of(make(K::String)), "the names of the points");
      if (e.args.size() == n + 1) expect_type(arg(n), list_of(list_of(make(K::String))), "the tags of each");
      return make(K::Int);
    }
    if (fn == "insert_edges" || fn == "remove_edges") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 4, 4) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), list_of(make(K::String)), "the names the edges come from");
      expect_type(arg(2), list_of(make(K::String)), "the names the edges go to");
      expect_type(arg(3), list_of(make(K::String)), "the tags");
      return make(K::Int);
    }
    if (fn == "edges_of") {
      need(kActorIo, &e, e.span, "`edges_of`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      return list_of(list_of(make(K::String)));
    }
    if (fn == "edges_out" || fn == "edges_in") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      expect_type(arg(2), make(K::String), "the tag");
      return list_of(make(K::String));
    }
    if (fn == "edge_count") {
      need(kActorIo, &e, e.span, "`edge_count`");
      if (!arity(e, 1, 1) || !space_arg(arg(0), space, fn)) return make(K::Error);
      return make(K::Int);
    }
    if (fn == "space_spans") {
      need(kActorIo, &e, e.span, "`space_spans`");
      if (!arity(e, 1, 1) || !space_arg(arg(0), space, fn)) return make(K::Error);
      return list_of(make(K::Int));
    }
    if (fn == "ends") {
      need(kActorIo, &e, e.span, "`ends`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      return list_of(make(K::String));
    }
    if (fn == "grade" || fn == "over" || fn == "under" || fn == "level_up" || fn == "level_down") {
      need(fn == "level_up" || fn == "level_down" ? kApproxRoute : kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      if (fn == "grade") return make(K::Int);
      if (fn == "level_up") return make(K::String);
      return fn == "level_down" ? list_of(make(K::String)) : hits_of(space);
    }
    if (fn == "meets") {
      need(kActorIo, &e, e.span, "`meets`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      expect_type(arg(2), make(K::String), "how they meet");
      return list_of(make(K::String));
    }
    if (fn == "nearest_grade") {
      need(kApproxRoute, &e, e.span, "`nearest_grade`");
      if (!arity(e, 4, 4) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::Int), "the grade");
      position_arg(arg(2), space, "the query");
      expect_type(arg(3), make(K::Int), "the number of hits");
      return hits_of(space);
    }
    if (fn == "nearest_across") {
      need(kApproxRoute, &e, e.span, "`nearest_across`");
      if (!arity(e, 5, 5) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the query");
      expect_type(arg(2), make(K::Int), "the grade searched");
      expect_type(arg(3), make(K::Int), "the grade of the answers");
      expect_type(arg(4), make(K::Int), "the number of hits");
      return hits_of(space);
    }
    if (fn == "space_bytes") {
      need(kActorIo, &e, e.span, "`space_bytes`");
      if (!arity(e, 1, 1) || !space_arg(arg(0), space, fn)) return make(K::Error);
      return make(K::Int);
    }
    if (fn == "renew") {
      need(kActorIo, &e, e.span, "`renew`");
      if (!arity(e, 1, 1) || !space_arg(arg(0), space, fn)) return make(K::Error);
      return make(K::Unit);
    }
    if (fn == "save_bytes") {
      need(kActorIo, &e, e.span, "`save_bytes`");
      if (!arity(e, 1, 1) || !space_arg(arg(0), space, fn)) return make(K::Error);
      return list_of(make(K::U8));
    }
    if (fn == "load_bytes") {
      need(kActorIo, &e, e.span, "`load_bytes`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), list_of(make(K::U8)), "the bytes");
      return result_of(make(K::Int), make(K::String));
    }
    if (fn == "save" || fn == "load") {
      need(kIo, &e, e.span, "`" + fn + "`");
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the path");
      return result_of(make(K::Int), make(K::String));
    }
    if (fn == "point") {
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the position");
      return make(K::Point, space);
    }
    if (fn == "insert" || fn == "update") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      position_arg(arg(2), space, "the position");
      return fn == "insert" ? make(K::Int) : make(K::Bool);
    }
    if (fn == "remove" || fn == "lookup" || fn == "layer") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the entity name");
      return fn == "remove" ? make(K::Bool) : fn == "lookup" ? make(K::Point, space) : make(K::Int);
    }
    if (fn == "anchor") {
      need(kActorIo, &e, e.span, "`anchor`");
      if (!arity(e, 4, 4) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the anchor's position");
      numeric_arg(arg(2), "the anchor's weight");
      numeric_arg(arg(3), "the anchor's width");
      return make(K::Int);
    }
    if (fn == "set_anchor") {
      need(kActorIo, &e, e.span, "`set_anchor`");
      if (!arity(e, 4, 4) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::Int), "the anchor's index");
      numeric_arg(arg(2), "the anchor's weight");
      numeric_arg(arg(3), "the anchor's width");
      return make(K::Bool);
    }
    if (fn == "zoom") {
      need(kActorIo, &e, e.span, "`zoom`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      numeric_arg(arg(1), "the zoom factor");
      return make(K::Unit);
    }
    if (fn == "adapt") {
      need(kActorIo, &e, e.span, "`adapt`");
      if (!arity(e, 4, 4) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the position");
      numeric_arg(arg(2), "the target value of the field");
      numeric_arg(arg(3), "the learning rate");
      return make(K::Float);
    }
    if (fn == "repair" || fn == "compact" || fn == "size" || fn == "layers") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 1, 1) || !space_arg(arg(0), space, fn)) return make(K::Error);
      return make(K::Int);
    }
    if (fn == "omega") {
      need(kApproxRoute, &e, e.span, "`omega` (the conformal scale field)");
      if (arity(e, 1, 1)) {
        const Type t = check_expr(arg(0));
        if (t.kind != K::Point && t.kind != K::Error) error(arg(0).span, "E0302", "`omega` needs a point of a space, found " + t.str());
      }
      return make(K::Float);
    }
    if (fn == "dist") {
      // Exact geodesic distance of the manifold: no field and no index involved.
      if (arity(e, 2, 2)) same_space(arg(0), arg(1), fn);
      return make(K::Float);
    }
    if (fn == "cdist") {
      need(kApproxRoute, &e, e.span, "`cdist` (conformal distance)");
      if (arity(e, 2, 2)) same_space(arg(0), arg(1), fn);
      return make(K::Float);
    }
    if (fn == "embed") {
      need(kActorIo, &e, e.span, "`embed`");
      if (!arity(e, 2, 2) || !space_arg(arg(0), space, fn)) return make(K::Error);
      expect_type(arg(1), make(K::String), "the text to embed");
      return make(K::Point, space);
    }
    if (fn == "pathdist") {
      need(kApproxRoute, &e, e.span, "`pathdist`");
      if (arity(e, 3, 3)) {
        same_space(arg(0), arg(1), fn);
        expect_type(arg(2), make(K::Int), "the number of integration steps");
      }
      return make(K::Float);
    }
    if (fn == "angle") {
      // Exact manifold math on two points: no index and no field involved.
      if (arity(e, 2, 2)) same_space(arg(0), arg(1), fn);
      return make(K::Angle);
    }
    if (fn == "hop") {
      need(kApproxRoute, &e, e.span, "`hop`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the query");
      expect_type(arg(2), make(K::Int), "the layer to descend to");
      return make(K::Route, space);
    }
    if (fn == "refine" || fn == "take") {
      need(kApproxRoute, &e, e.span, "`" + fn + "`");
      if (!arity(e, 2, 2)) return make(K::Error);
      const Type route = check_expr(arg(0));
      expect_type(arg(1), make(K::Int), fn == "refine" ? "the beam width" : "the number of hits");
      if (route.kind != K::Route) {
        if (route.kind != K::Error) error(arg(0).span, "E0302", "`" + fn + "` needs a Route (from hop or refine), found " + route.str());
        return make(K::Error);
      }
      return fn == "refine" ? route : hits_of(route.name);
    }
    if (fn == "nearest" || fn == "exact") {
      need(fn == "nearest" ? kApproxRoute : kActorIo, &e, e.span, "`" + fn + "`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the query");
      expect_type(arg(2), make(K::Int), "the number of hits");
      return hits_of(space);
    }
    if (fn == "within") {
      need(kApproxRoute, &e, e.span, "`within`");
      if (!arity(e, 3, 3) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the query");
      numeric_arg(arg(2), "the conformal radius");
      return hits_of(space);
    }
    if (fn == "arc") {
      need(kApproxRoute, &e, e.span, "`arc`");
      if (!arity(e, 5, 5) || !space_arg(arg(0), space, fn)) return make(K::Error);
      position_arg(arg(1), space, "the start of the arc");
      position_arg(arg(2), space, "the end of the arc");
      expect_type(arg(3), make(K::Int), "the number of steps");
      expect_type(arg(4), make(K::Int), "the number of hits per step");
      return hits_of(space);
    }
    if (fn == "recall") {
      if (arity(e, 2, 2)) {
        const Type a = check_expr(arg(0));
        const Type b = check_expr(arg(1));
        const bool hits_a = a.kind == K::List && a.elem && a.elem->kind == K::Hit;
        const bool hits_b = b.kind == K::List && b.elem && b.elem->kind == K::Hit;
        if (!hits_a || !hits_b) {
          error(e.span, "E0302", "`recall` compares two lists of hits, found " + a.str() + " and " + b.str());
        } else if (a.elem->name != b.elem->name) {
          error(e.span, "E0301", "`recall` mixes hits of the spaces `" + a.elem->name + "` and `" + b.elem->name + "`");
        }
      }
      return make(K::Float);
    }

    // --- quantum --------------------------------------------------------------------------
    if (fn == "qubit") {
      arity(e, 0, 0);
      return make(K::Qubit);
    }
    if (fn == "qreg") {
      if (!arity(e, 1, 1)) return make(K::QReg);
      expect_type(arg(0), make(K::Int), "the size of a register");
      if (arg(0).kind == Expr::Kind::Int) {
        if (arg(0).integer < 1 || arg(0).integer > 24) error(arg(0).span, "E0605", "a register has 1 to 24 qubits");
        return sized(K::QReg, static_cast<int>(arg(0).integer));
      }
      return make(K::QReg);
    }
    if (fn == "expect" || fn == "prob") {
      need(kQuantumStochastic, &e, e.span, "`" + fn + "`");
      const std::size_t first = fn == "expect" ? 1 : 0;
      if (e.args.size() <= first) {
        arity(e, first + 1, 99);
        return make(K::Float);
      }
      std::size_t qubits = 0;
      bool known = true;
      if (fn == "expect") expect_type(arg(0), make(K::String), "the observable (a Pauli string such as \"ZZ\")");
      for (std::size_t i = first; i < e.args.size(); ++i) {
        const Type t = check_expr(arg(i));
        if (t.kind == K::Qubit) {
          ++qubits;
        } else if (t.kind == K::QReg) {
          if (t.n < 0) known = false;
          qubits += t.n > 0 ? static_cast<std::size_t>(t.n) : 0;
        } else if (t.kind != K::Error) {
          error(arg(i).span, "E0302", "`" + fn + "` reads qubits or registers, found " + t.str());
          known = false;
        }
        use_qubit(arg(i), "`" + fn + "`");
      }
      if (fn == "prob" && (e.args.size() != 1 || info.expr_types[&arg(0)].kind == K::QReg)) {
        error(e.span, "E0303", "`prob` reads one qubit");
      }
      if (fn == "expect" && arg(0).kind == Expr::Kind::String) {
        const std::string& paulis = arg(0).text;
        if (paulis.find_first_not_of("IXYZ") != std::string::npos || paulis.empty()) {
          error(arg(0).span, "E0606", "an observable is a string of the letters I, X, Y and Z");
        } else if (known && paulis.size() != qubits) {
          error(arg(0).span, "E0606",
                "the observable \"" + paulis + "\" has " + std::to_string(paulis.size()) + " letters for " +
                    std::to_string(qubits) + " qubit(s)");
        }
      }
      return make(K::Float);
    }
    if (fn == "q_angle_sim") {
      need(kQuantumStochastic, &e, e.span, "`q_angle_sim`");
      if (arity(e, 2, 2)) {
        const Type a = check_expr(arg(0));
        const Type b = check_expr(arg(1));
        for (std::size_t i = 0; i < 2; ++i) {
          const Type& t = i == 0 ? a : b;
          if (t.kind != K::QReg && t.kind != K::Qubit && t.kind != K::Error) {
            error(arg(i).span, "E0302", "`q_angle_sim` compares two registers (or two qubits), found " + t.str());
          }
          use_qubit(arg(i), "`q_angle_sim`");
        }
        const int na = a.kind == K::Qubit ? 1 : a.n;
        const int nb = b.kind == K::Qubit ? 1 : b.n;
        if (na >= 0 && nb >= 0 && na != nb) {
          error(e.span, "E0605", "`q_angle_sim` needs registers of one size, found " + std::to_string(na) + " and " + std::to_string(nb) + " qubits");
        }
        if (format(arg(0)) == format(arg(1))) {
          error(arg(1).span, "E0503", "`q_angle_sim` needs two different registers; a quantum state cannot be copied to compare it with itself");
        }
      }
      return make(K::Float);
    }
    if (fn == "q_swap_kernel") {
      need(kQuantumStochastic, &e, e.span, "`q_swap_kernel`");
      if (arity(e, 3, 3) && space_arg(arg(2), space, fn)) {
        position_arg(arg(0), space, "the first vector");
        position_arg(arg(1), space, "the second vector");
      }
      return make(K::Float);
    }

    // --- actors and the system ---------------------------------------------------------------
    if (fn == "passivate" || fn == "is_active" || fn == "activations" || fn == "passivations" || fn == "restarts" ||
        fn == "state_of") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      if (arity(e, 1, 1)) {
        const Type t = check_expr(arg(0));
        if (t.kind != K::Actor && t.kind != K::Error) error(arg(0).span, "E0302", "`" + fn + "` needs an actor reference, found " + t.str());
      }
      return fn == "passivate" || fn == "is_active" ? make(K::Bool) : fn == "state_of" ? make(K::String) : make(K::Int);
    }
    if (fn == "advance") {
      need(kActorIo, &e, e.span, "`advance`");
      if (arity(e, 1, 1)) expect_type(arg(0), make(K::Duration), "`advance`");
      return make(K::Unit);
    }
    if (fn == "sweep" || fn == "settle") {
      need(kActorIo, &e, e.span, "`" + fn + "`");
      arity(e, 0, 0);
      if (fn == "settle" && body_kind != "top") {
        error(e.span, "E0705", "`settle` waits for every actor, so it stands only at the top level",
              "a handler that waited for all actors would wait for itself");
      }
      return fn == "sweep" ? make(K::Int) : make(K::Unit);
    }
    if (fn == "checkpoint") {
      need(kActorIo, &e, e.span, "`checkpoint`");
      arity(e, 0, 0);
      if (body_kind != "handler") {
        error(e.span, "E0705", "`checkpoint` saves the snapshot of the running actor, so it stands only inside a handler");
      }
      return make(K::Unit);
    }

    for (const ExprPtr& a : e.args) check_expr(*a);
    std::string hint;
    if (quantum::find_builtin(quantum::canonical_gate_name(fn)) != nullptr || info.gates.count(fn) != 0) {
      hint = "`" + fn + "` is a gate: apply it as a statement, e.g. `" + fn + " q;`";
    }
    if (e.method == 2 && !e.args.empty()) {
      const Type first = info.expr_types[&arg(0)];
      const std::string owner = owner_name(first);
      if (standin_of(first) != nullptr) {
        // A name that stands for a type has the functions of the traits it asks for.
        std::string with;
        for (const auto& [name, trait] : traits) {
          for (const FuncDecl& f : trait->functions) {
            if (f.name == fn && with.empty()) with = name;
          }
        }
        error(e.span, "E0300", "`" + first.name + "` has no function `" + fn + "`: it has the functions of the traits it asks for",
              with.empty() ? "a trait that lists `" + fn + "` gives it: `trait Has { def " + fn + "(x: Self); }`"
                           : "ask for a trait that has it, where `" + first.name + "` is named: `<" + first.name + ": " + with + ">`");
        return make(K::Error);
      }
      error(e.span, "E0300",
            (owner.empty() ? "" : "`" + owner + "` has no function `" + fn + "`, and ") + "there is no function named `" + fn + "`",
            owner.empty() ? "`x." + fn + "(...)` calls `" + fn + "(x, ...)`"
                          : "declare `def " + owner + "." + fn + "(...)`, or a function `" + fn + "` whose first parameter is of type " + first.str());
      return make(K::Error);
    }
    if (e.method == 0) {
      // A variable of that name which holds no function: say what it is. One whose own
      // value was refused has been reported already.
      if (const Var* var = find(plain_name(fn)); var != nullptr) {
        if (var->type.kind != K::Error && var->type.kind != K::Any) {
          error(e.span, "E0302", "only a function is called, and `" + plain_name(fn) + "` is a " + var->type.str());
        }
        return make(K::Error);
      }
    }
    if (hint.empty()) hint = module_hint(fn, e.span.file);
    error(e.span, "E0300", "there is no function named `" + fn + "`", hint);
    return make(K::Error);
  }

  Type ask_type(const Expr& e) {
    need(kActorIo, &e, e.span, "an ask (`?`)");
    const Type target = check_expr(*e.args[0]);
    const Type reply = message(target, e.text, e, 1, e.span);
    return future_of(reply);
  }

  /// Checks a message against the target's actor type; returns the reply type.
  Type message(const Type& target, const std::string& name, const Expr& holder, std::size_t first, Span span) {
    return message_args(target, name, holder.args, first, span);
  }

  Type message_args(const Type& target, const std::string& name, const std::vector<ExprPtr>& args, std::size_t first,
                    Span span) {
    std::vector<Type> got;
    const FuncSig* known = nullptr;
    if (target.kind == K::Actor && target.name != kEntityActor) {
      const auto actor = info.actors.find(target.name);
      if (actor != info.actors.end()) {
        const auto handler = actor->second.handlers.find(name);
        if (handler != actor->second.handlers.end() && handler->second.params.size() == args.size() - first) {
          known = &handler->second;
        }
      }
    }
    for (std::size_t i = first; i < args.size(); ++i) {
      got.push_back(known != nullptr ? flow(*args[i], known->params[i - first].second) : check_expr(*args[i]));
      if (!travels(got.back())) {
        error(args[i]->span, "E0703",
              "a " + got.back().str() + " cannot travel in a message",
              affine(got.back()) ? "a qubit cannot be copied into a mailbox; send classical values, or measure first"
              : holds_fn(got.back()) ? "a function stays with the actor that made it; send the values it would work on" : "");
      }
    }
    if (target.kind == K::Error || target.kind == K::Any) return make(K::Any);
    if (target.kind != K::Actor) {
      error(span, "E0701", "a message needs an actor reference on its left, found " + target.str(),
            "make one with the actor's type and a key, e.g. `Counter(\"a\")`");
      return make(K::Any);
    }
    if (target.name == kEntityActor) {
      struct EntityMessage {
        std::vector<K> params;
        K ret;
      };
      static const std::map<std::string, EntityMessage> entity = {
          {"Vector", {{}, K::Vec}},        {"Name", {{}, K::String}},         {"Space", {{}, K::String}},
          {"Touch", {{}, K::Int}},         {"Set", {{K::String, K::Any}, K::Unit}}, {"Get", {{K::String}, K::Any}}};
      const auto it = entity.find(name);
      if (it == entity.end()) {
        error(span, "E0701", "an entity does not handle `" + name + "`",
              "entities handle Vector(), Name(), Space(), Touch(), Set(key, value) and Get(key)");
        return make(K::Any);
      }
      if (got.size() != it->second.params.size()) {
        error(span, "E0702",
              "`" + name + "` of an entity takes " + std::to_string(it->second.params.size()) + " argument(s), found " +
                  std::to_string(got.size()));
      } else {
        for (std::size_t i = 0; i < got.size(); ++i) {
          if (!fits(got[i], make(it->second.params[i]))) {
            error(args[first + i]->span, "E0702",
                  "argument " + std::to_string(i + 1) + " of `" + name + "` needs " + make(it->second.params[i]).str() +
                      ", found " + got[i].str());
          }
        }
      }
      return make(it->second.ret);
    }
    const auto actor = info.actors.find(target.name);
    if (actor == info.actors.end()) return make(K::Any);
    const auto handler = actor->second.handlers.find(name);
    if (handler == actor->second.handlers.end() || name == "activate" || name == "passivate" || name == "failure") {
      std::string known;
      for (const auto& [hname, sig] : actor->second.handlers) {
        if (hname == "activate" || hname == "passivate" || hname == "failure") continue;
        known += (known.empty() ? "" : ", ") + hname;
      }
      error(span, "E0701", "the actor type `" + target.name + "` does not handle the message `" + name + "`",
            known.empty() ? "it declares no message handlers" : "it handles: " + known);
      return make(K::Any);
    }
    const FuncSig& sig = handler->second;
    if (got.size() != sig.params.size()) {
      error(span, "E0702",
            "the message `" + name + "` takes " + std::to_string(sig.params.size()) + " argument(s), found " + std::to_string(got.size()));
      return sig.ret;
    }
    for (std::size_t i = 0; i < got.size(); ++i) {
      if (!fits(got[i], sig.params[i].second)) {
        error(args[first + i]->span, "E0702",
              "the argument `" + sig.params[i].first + "` of the message `" + name + "` needs " + sig.params[i].second.str() +
                  ", found " + got[i].str());
      }
    }
    return sig.ret;
  }

  Type expr_type(const Expr& e) {
    switch (e.kind) {
      case Expr::Kind::Int:
        if (e.high != 0) {  // more than 64 bits: only the 128-bit types hold it
          error(e.span, "E0102", "the integer " + e.text + " is too large for an Int",
                "an Int has 64 bits with a sign; an I128 or a U128 holds this value: `let x: I128 = " + e.text + ";`");
        } else if (e.integer < 0) {  // a literal is never negative: this one is above the largest Int
          error(e.span, "E0102", "the integer " + e.text + " is too large for an Int",
                "an Int has 64 bits with a sign; a U64 (or an I128) holds this value: `let x: U64 = " + e.text + ";`");
        }
        return make(K::Int);
      case Expr::Kind::Float: return make(K::Float);
      case Expr::Kind::String: return make(K::String);
      case Expr::Kind::Bool: return make(K::Bool);
      case Expr::Kind::Duration: return make(K::Duration);
      case Expr::Kind::Angle: return make(K::Angle);
      case Expr::Kind::Ident: {
        if (const Var* var = find(e.text)) return var->type;
        // The name of a function where a value is used: the function, kept as a value.
        if (fn_now.count(e.text) != 0 || info.funcs.count(e.text) != 0 || generics.count(e.text) != 0) return function_value(e, nullptr);
        if (const_decls.count(e.text) != 0) return const_type(e.text);
        if (e.text == "pi") return make(K::Float);
        if (e.text == "None") {
          error(e.span, "E0312", "the type of this `None` is not known here",
                "say which Option it is: a declared variable, a parameter or the function's result gives it");
          return make(K::Error);
        }
        if (const auto found = info.variants.find(e.text); found != info.variants.end()) {
          std::string owner = found->second.first;
          if (generic_enums.count(owner) != 0) {  // of an enum with type parameters: the one made for this use
            owner = made_for_use(e, owner);
            if (owner.empty()) return make(K::Error);
          }
          return build_variant(e, owner, found->second.second);
        }
        if (e.text == "self" && !self_actor.empty()) return make(K::Actor, self_actor);
        if (info.spaces.count(e.text) != 0) {
          error(e.span, "E0302", "the space `" + e.text + "` is not a value",
                "pass it as the first argument of point, insert, nearest, hop, ...");
          return make(K::Error);
        }
        error(e.span, "E0300", "`" + e.text + "` is not declared",
              info.funcs.count(e.text) != 0 ? "`" + e.text + "` is a function: call it with ( )" : module_hint(e.text, e.span.file));
        return make(K::Error);
      }
      case Expr::Kind::List: {
        if (e.args.empty()) return list_of(make(K::Any));
        // An item that only its place can type (`None`, `[:]`) takes the type of the others:
        // `[Some(1), None]`. It is checked after them.
        const bool some_say = std::any_of(e.args.begin(), e.args.end(), [&](const ExprPtr& item) { return !waits_for_type(*item); });
        bool all_numeric = true;
        std::vector<Type> types;
        for (const ExprPtr& item : e.args) {
          // After a function, a `fn` takes its types from the first item: `[double, fn(x) => x + 1]`.
          if (some_say && waits_for_type(*item)) {
            types.push_back(make(K::Any));
          } else if (!types.empty() && types[0].kind == K::Fn && (item->kind == Expr::Kind::Lambda || names_function(*item))) {
            const Type first = types[0];
            types.push_back(flow(*item, first));
          } else {
            types.push_back(check_expr(*item));
          }
          if (affine(types.back())) error(item->span, "E0506", "a qubit cannot be put in a list; use a register (qreg)");
          all_numeric = all_numeric && types.back().numeric();
        }
        if (all_numeric) return make(K::Vec);
        Type elem = make(K::Any);
        bool first = true;
        for (std::size_t i = 0; i < types.size(); ++i) {
          if (some_say && waits_for_type(*e.args[i])) continue;
          const Type& t = types[i];
          if (first) {
            elem = t;
            first = false;
            continue;
          }
          if (!fits(t, elem) && !fits(elem, t)) return list_of(make(K::Any));
          if (fits(elem, t)) elem = t;
        }
        for (std::size_t i = 0; i < types.size(); ++i) {
          if (!some_say || !waits_for_type(*e.args[i])) continue;
          const Type got = concrete(elem) ? flow(*e.args[i], elem) : check_expr(*e.args[i]);
          if (got.kind != K::Error && !fits(got, elem)) error(e.args[i]->span, "E0302", "the list holds " + elem.str() + ", found " + got.str());
        }
        return list_of(elem);
      }
      case Expr::Kind::Map: {
        if (e.args.empty()) {
          error(e.span, "E0312", "the type of this `[:]` is not known here", "say what the map holds: `var m: Map<String, Int> = [:];`");
          return make(K::Error);
        }
        // The keys have one type, and the values one: the first's, or one the others fit in (an
        // Int among Floats becomes a Float).
        // A key or a value that only its place can type (`None`, `[:]`) takes the type of the
        // others on its side, and is checked after them: `["a": Some(1), "b": None]`.
        bool says[2] = {false, false};
        for (std::size_t i = 0; i < e.args.size(); ++i) says[i % 2] = says[i % 2] || !waits_for_type(*e.args[i]);
        const auto waits = [&](std::size_t i) { return says[i % 2] && waits_for_type(*e.args[i]); };
        std::vector<Type> types(e.args.size(), make(K::Any));
        Type sides[2] = {make(K::Any), make(K::Any)};
        bool known[2] = {false, false};
        for (std::size_t i = 0; i < e.args.size(); ++i) {
          if (waits(i)) continue;
          types[i] = check_expr(*e.args[i]);
          Type& side = sides[i % 2];
          if (!known[i % 2]) {
            side = types[i];
            known[i % 2] = true;
          } else if (fits(side, types[i]) && !fits(types[i], side)) {
            side = types[i];
          }
        }
        for (std::size_t i = 0; i < e.args.size(); ++i) {
          if (!waits(i)) continue;
          types[i] = concrete(sides[i % 2]) ? flow(*e.args[i], sides[i % 2]) : check_expr(*e.args[i]);
        }
        for (std::size_t i = 0; i < types.size(); ++i) {
          const Type& side = sides[i % 2];
          if (types[i].kind == K::Error) continue;
          if (affine(types[i])) {
            error(e.args[i]->span, "E0506", "a qubit cannot be put in a map; use a register (qreg)");
          } else if (!fits(types[i], side)) {
            error(e.args[i]->span, "E0302", std::string(i % 2 == 0 ? "the map's keys are " : "the map holds ") + side.str() + ", found " + types[i].str());
          } else if (types[i].kind == K::Int && side.kind == K::Float) {
            info.widen.insert(e.args[i].get());
          }
        }
        check_key(sides[0], e.args[0]->span);
        if (!data(sides[1]) && sides[1].kind != K::Error) error(e.args[1]->span, "E0302", "a map cannot hold a " + sides[1].str());
        return map_of(sides[0], sides[1]);
      }
      case Expr::Kind::Repeat: {  // [x; N]: an Array<T, N>
        const Type item = check_expr(*e.args[0]);
        if (affine(item)) error(e.args[0]->span, "E0506", "a qubit cannot be put in an array; use a register (qreg)");
        const std::optional<std::int64_t> count = repeat_count(e);
        if (!count) return make(K::Error);
        return array_of(item, static_cast<int>(*count));
      }
      case Expr::Kind::Unary: {
        if (e.text == "-") {  // the smallest Int: its digits alone are one above the largest
          bool negative = false;
          std::uint64_t magnitude = 0;
          if (int_literal(e, negative, magnitude) && magnitude == (1ULL << 63)) {
            info.expr_types[e.args[0].get()] = make(K::Int);
            return make(K::Int);
          }
        }
        const Type t = check_expr(*e.args[0]);
        if (standin_of(t) != nullptr && e.text != "!") {
          const std::string trait = e.text == "~" ? "Integer" : "Number";
          if (!standin_has(t, trait)) {
            error(e.span, "E0302", "`" + e.text + "` works on a value of a type that has `" + trait + "`, and `" + t.name + "` does not ask for it",
                  "ask for it where `" + t.name + "` is named: `<" + t.name + ": " + trait + ">`");
            return make(K::Error);
          }
          return t;
        }
        if (e.text == "!") {
          if (!fits(t, make(K::Bool))) error(e.span, "E0302", "`!` needs a Bool, found " + t.str());
          return make(K::Bool);
        }
        if (e.text == "~") {
          if (!t.integral() && t.kind != K::Error && t.kind != K::Any) {
            error(e.span, "E0302", "`~` flips the bits of an integer, found " + t.str());
            return make(K::Error);
          }
          return t;
        }
        if (!t.numeric() && !t.fixed() && t.kind != K::F32 && t.kind != K::Angle && t.kind != K::Duration && t.kind != K::Vec &&
            t.kind != K::Error && t.kind != K::Any) {
          error(e.span, "E0302", "`-` needs a number, found " + t.str());
          return make(K::Error);
        }
        return t;
      }
      case Expr::Kind::Binary: return binary_type(e);
      case Expr::Kind::Call: return call_type(e);
      case Expr::Kind::Index: {
        const Type base = check_expr(*e.args[0]);
        if (base.kind == K::Map) {
          expect_type(*e.args[1], base.elem ? *base.elem : make(K::Any), "the key");
          return base.elem2 ? *base.elem2 : make(K::Any);
        }
        expect_type(*e.args[1], make(K::Int), "an index");
        const Expr& index = *e.args[1];
        if ((base.kind == K::QReg || base.kind == K::CReg) && base.n >= 0 && index.kind == Expr::Kind::Int &&
            (index.integer < 0 || index.integer >= base.n)) {
          error(index.span, "E0605",
                "index " + std::to_string(index.integer) + " is outside the register of " + std::to_string(base.n) + " (0 to " +
                    std::to_string(base.n - 1) + ")");
        }
        array_index(base, index);
        switch (base.kind) {
          case K::List: return base.elem ? *base.elem : make(K::Any);
          case K::Vec: return make(K::Float);
          case K::QReg: return make(K::Qubit);
          case K::CReg: return make(K::CBit);
          case K::Error:
          case K::Any: return make(K::Any);
          default: break;
        }
        error(e.span, "E0302", base.str() + " cannot be indexed");
        return make(K::Error);
      }
      case Expr::Kind::Field: {
        // `Tally.size` where a value is used: the function of the type, kept as a value.
        if (const std::string named = function_name(e); !named.empty() && is_function(named)) return function_value(e, nullptr);
        const Type base = check_expr(*e.args[0]);
        const std::string& f = e.text;
        if (standin_of(base) != nullptr) {
          error(e.span, "E0304", "`" + base.name + "` stands for a type and has no fields: `" + f + "` is not known of it",
                "a function of a trait it asks for reaches inside it: `x." + f + "()`");
          return make(K::Error);
        }
        if (base.kind == K::Struct) {
          const auto st = info.structs.find(base.name);
          if (st != info.structs.end()) {
            for (const auto& [name, type] : st->second.fields) {
              if (name != f) continue;
              private_field(st->second, base.name, name, e.span, "read");
              return type;
            }
            error(e.span, "E0304", "the struct `" + base.name + "` has the fields " + field_names(st->second) + ", not `" + f + "`");
          }
          return make(K::Error);
        }
        if (base.kind == K::Hit) {
          if (f == "name") return make(K::String);
          if (f == "dist") return make(K::Float);
          if (f == "label") return make(K::Int);
          if (f == "entity") return make(K::Actor, kEntityActor);
          error(e.span, "E0304", "a hit has the fields name, dist, label and entity, not `" + f + "`");
          return make(K::Error);
        }
        if (base.kind == K::Route) {
          if (f == "layer" || f == "size") return make(K::Int);
          if (f == "refined") return make(K::Bool);
          error(e.span, "E0304", "a route has the fields layer, size and refined, not `" + f + "`");
          return make(K::Error);
        }
        if (base.kind == K::Point) {
          if (f == "vec") return make(K::Vec);
          if (f == "space") return make(K::String);
          error(e.span, "E0304", "a point has the fields vec and space, not `" + f + "`");
          return make(K::Error);
        }
        if (base.kind == K::Actor) {
          if (f == "key" || f == "type") return make(K::String);
          error(e.span, "E0304", "an actor reference has the fields type and key, not `" + f + "`");
          return make(K::Error);
        }
        if (base.kind != K::Error && base.kind != K::Any) error(e.span, "E0304", base.str() + " has no field `" + f + "`");
        return base.kind == K::Any ? make(K::Any) : make(K::Error);
      }
      case Expr::Kind::Ask: return ask_type(e);
      case Expr::Kind::Await: {
        need(kActorIo, &e, e.span, "`await`");
        const Type t = check_expr(*e.args[0]);
        if (t.kind == K::Future) return t.elem ? *t.elem : make(K::Any);
        if (t.kind != K::Error && t.kind != K::Any) {
          error(e.span, "E0705", "`await` needs the reply of an ask, found " + t.str(), "write `await target ? Message(...)`");
        }
        return make(K::Any);
      }
      case Expr::Kind::Measure: {
        need(kQuantumStochastic, &e, e.span, "`measure`");
        const Expr& target = *e.args[0];
        const Type t = check_expr(target);
        if (t.kind != K::Qubit && t.kind != K::QReg) {
          if (t.kind != K::Error) error(target.span, "E0302", "`measure` needs a qubit or a register, found " + t.str());
          return make(K::Error);
        }
        const QRef ref = qref(target);
        if (ref.var != nullptr) {
          use_qubit(target, "`measure`");
          set_state(ref, QState::Measured);
        }
        return t.kind == K::Qubit ? make(K::CBit) : sized(K::CReg, t.n);
      }
      case Expr::Kind::Try: {
        const Type t = check_expr(*e.args[0]);
        if (t.kind != K::Option && t.kind != K::Result) {
          if (t.kind != K::Error) {
            error(e.span, "E0313", "`try` needs an Option or a Result, found " + t.str(),
                  t.kind == K::Any ? "give the value a type first: `let r: Result<Int, String> = ...;`" : "");
          }
          return make(K::Error);
        }
        const std::string leaves = t.kind == K::Option ? "a None" : "an Err";
        if (in_box) {
          error(e.span, "E0313", "`try` cannot stand inside a box or `durationof`: it may leave the function in the middle of the schedule");
        } else if (body_kind == "top") {
          error(e.span, "E0313", "`try` stands only inside a function or a handler: it leaves it with " + leaves,
                "at the top level, look inside with `match`");
        } else if (ret_type.kind != t.kind) {
          error(e.span, "E0313", body_name + " returns " + ret_type.str() + ", so `try` cannot leave it with " + leaves,
                "let it return " + std::string(t.kind == K::Option ? "an Option<...>" : "a Result<..., " + (t.elem2 ? t.elem2->str() : std::string("E")) + ">") +
                    ", or look inside with `match`");
        } else if (t.kind == K::Result && t.elem2 && ret_type.elem2 && !same_shape(*t.elem2, *ret_type.elem2)) {
          error(e.span, "E0313", "this value's error is a " + t.elem2->str() + ", but " + body_name + " returns errors of type " + ret_type.elem2->str());
        }
        return t.elem ? *t.elem : make(K::Any);
      }
      case Expr::Kind::InOut: {
        const Type t = check_expr(*e.args[0]);
        error(e.span, "E0320", "`inout` stands only in front of an argument that a function declares `inout`");
        return t;
      }
      case Expr::Kind::Lambda: return function_value(e, nullptr);
      case Expr::Kind::Apply: return apply_type(e);
      case Expr::Kind::Match: return check_match(*e.args[0], e.arms, e.span, true, nullptr);
      case Expr::Kind::DurationOf: break;  // checked below: every other kind returns above
    }
    const bool saved = in_box;
    in_box = true;
    scopes.emplace_back();
    const Scopes before = scopes;
    for (const auto& s : e.block->stmts) {
      straight_line(*s, "`durationof`");
      check_stmt(*s);
    }
    scopes = before;  // nothing inside durationof is executed: qubit states stay
    scopes.pop_back();
    in_box = saved;
    return make(K::Duration);
  }

  // --- statements ----------------------------------------------------------------------
  void straight_line(const Stmt& s, const std::string& where) {
    const bool ok = s.kind == Stmt::Kind::Gate || s.kind == Stmt::Kind::Delay || s.kind == Stmt::Kind::Barrier ||
                    s.kind == Stmt::Kind::Reset;
    if (!ok) {
      error(s.span, "E0603", "only gates, delays, barriers and resets may stand inside " + where,
            "its content is scheduled as one timed sequence, so it cannot branch, loop or measure into variables");
    }
  }

  void check_operand(const Expr& e, const std::string& what, bool allow_register) {
    const Type t = check_expr(e);
    if (t.kind == K::Qubit || (allow_register && t.kind == K::QReg)) {
      const QRef ref = qref(e);
      if (ref.var == nullptr && t.kind != K::Error) {
        error(e.span, "E0506", "the operand of " + what + " must be a qubit variable or an element of a register");
      }
      return;
    }
    if (t.kind == K::QReg) {
      error(e.span, "E0302", what + " works on single qubits; " + describe(e) + " is a whole register",
            "index it, e.g. `" + format(e) + "[0]`");
    } else if (t.kind != K::Error) {
      error(e.span, "E0302", what + " needs a qubit, found " + t.str());
    }
  }

  void check_gate(const Stmt& s) {
    const std::string canonical = quantum::canonical_gate_name(s.name);
    std::size_t nparams = 0;
    std::size_t arity_of = 0;
    if (const quantum::BuiltinInfo* builtin = quantum::find_builtin(canonical)) {
      nparams = static_cast<std::size_t>(builtin->nparams);
      arity_of = static_cast<std::size_t>(builtin->arity);
    } else if (const auto it = info.gates.find(s.name); it != info.gates.end()) {
      nparams = it->second.nparams;
      arity_of = it->second.arity;
    } else {
      for (const ExprPtr& a : s.args) check_expr(*a);
      for (const ExprPtr& o : s.operands) check_expr(*o);
      error(s.span, "E0601", "there is no gate named `" + s.name + "`",
            "native gates: h x y z s sdg t tdg id rx ry rz p u gphase cx (cnot) cz swap iswap ccx (toffoli); "
            "define others with `gate`");
      return;
    }
    std::size_t controls = 0;
    for (const Modifier& m : s.mods) {
      if (m.kind == Modifier::Kind::Ctrl || m.kind == Modifier::Kind::NegCtrl) {
        std::size_t n = 1;
        if (m.arg) {
          if (m.arg->kind != Expr::Kind::Int || m.arg->integer < 1 || m.arg->integer > 8) {
            error(m.arg->span, "E0602", "the number of controls is a literal from 1 to 8");
          } else {
            n = static_cast<std::size_t>(m.arg->integer);
          }
        }
        controls += n;
      } else if (m.kind == Modifier::Kind::Pow) {
        if (!m.arg) {
          error(m.span, "E0602", "`pow` needs its exponent, as in `pow(0.5) @`");
        } else {
          numeric_arg(*m.arg, "the exponent of `pow`");
        }
      } else if (m.arg) {
        error(m.arg->span, "E0602", "`inv` takes no argument");
      }
    }
    if (s.args.size() != nparams) {
      error(s.span, "E0602",
            "the gate `" + s.name + "` takes " + std::to_string(nparams) + " parameter(s), found " + std::to_string(s.args.size()));
    }
    for (const ExprPtr& a : s.args) numeric_arg(*a, "a parameter of `" + s.name + "`");
    if (s.operands.size() != arity_of + controls) {
      std::string want = std::to_string(arity_of + controls) + " qubit(s)";
      if (controls > 0) want += " (" + std::to_string(controls) + " control(s), then " + std::to_string(arity_of) + ")";
      error(s.span, "E0602", "`" + s.name + "` here acts on " + want + ", found " + std::to_string(s.operands.size()));
    }
    std::set<std::string> seen;
    for (const ExprPtr& o : s.operands) {
      check_operand(*o, "the gate `" + s.name + "`", false);
      use_qubit(*o, "the gate `" + s.name + "`");
      if (!seen.insert(format(*o)).second) {
        error(o->span, "E0503", describe(*o) + " appears twice in one gate; a qubit cannot be both of its own operands",
              "no-cloning: every operand must be a different qubit");
      }
    }
  }

  void check_block(const Block& block) {
    scopes.emplace_back();
    for (const auto& s : block.stmts) check_stmt(*s);
    scopes.pop_back();
  }

  void check_loop(const Block& body, const std::function<void()>& declare_loop_var) {
    // Pass 1, silent: what state do the qubits have after one more iteration?
    Scopes entry = scopes;
    ++silent;
    loop_exits.emplace_back();
    scopes.emplace_back();
    declare_loop_var();
    for (const auto& s : body.stmts) check_stmt(*s);
    scopes.pop_back();
    --silent;
    join_scopes(entry, scopes);  // entry state joined with the state after the body
    // A `continue` reaches the next pass, a `break` the code after the loop, with the state at that statement.
    for (const Scopes& at : loop_exits.back()) join_scopes(entry, at);
    loop_exits.back().clear();
    scopes = entry;
    // Pass 2, reported: the body must be valid from that joined state.
    scopes.emplace_back();
    declare_loop_var();
    for (const auto& s : body.stmts) check_stmt(*s);
    scopes.pop_back();
    join_scopes(scopes, entry);
    for (const Scopes& at : loop_exits.back()) join_scopes(scopes, at);
    loop_exits.pop_back();
  }

  void check_stmt(const Stmt& s) {
    settle(s);
    {
      const bool whole = s.kind == Stmt::Kind::Let || s.kind == Stmt::Kind::Var || s.kind == Stmt::Kind::Return ||
                         s.kind == Stmt::Kind::ExprStmt || (s.kind == Stmt::Kind::Assign && s.op.empty());
      mutator_ok = whole && s.value ? s.value.get() : nullptr;
      const bool tested = s.kind == Stmt::Kind::If || s.kind == Stmt::Kind::While || s.kind == Stmt::Kind::Match;
      lend_ok = (whole || tested) && s.value ? s.value.get() : nullptr;
    }
    switch (s.kind) {
      case Stmt::Kind::Let:
      case Stmt::Kind::Var: {
        Var var;
        var.is_mutable = s.kind == Stmt::Kind::Var;
        const bool has_type = !s.type.empty();
        const Type declared = has_type ? resolve(s.type) : make(K::Any);
        if (!s.value) {
          if (!has_type || declared.kind != K::Stretch) {
            error(s.span, "E0302", "`let " + s.name + "` needs a value",
                  "only a stretch is declared without one: `let s: Stretch;`");
          }
          var.type = declared;
          info.var_types[&s] = var.type;
          declare(s.name, std::move(var), s.span);
          break;
        }
        Type got = has_type ? flow(*s.value, declared) : check_expr(*s.value);
        if (has_type && !fits(got, declared)) {
          error(s.value->span, "E0302", "`" + s.name + "` is declared " + declared.str() + ", but its value is " + got.str());
        }
        if (got.kind == K::Unit) error(s.value->span, "E0302", "this expression has no value to give `" + s.name + "`");
        var.type = has_type && declared.kind != K::Error ? declared : got;
        if (has_type && declared.kind == K::QReg && declared.n < 0) var.type = got;
        if (affine(var.type)) {
          if (var.is_mutable) error(s.span, "E0506", "a qubit variable cannot be `var`: it is never reassigned");
          const Expr& v = *s.value;
          if (v.kind == Expr::Kind::Ident || v.kind == Expr::Kind::Index) {
            move_out(v);  // `let b = a;` moves the qubit: `a` is no longer usable
          } else if (v.kind != Expr::Kind::Call) {
            error(v.span, "E0506", "a qubit comes from qubit(), qreg(n), a function that returns one, or a move");
          }
        }
        info.var_types[&s] = var.type;
        // `let _ = ...;` says in so many words that the value is not wanted: nothing is declared.
        if (s.name == "_" && s.kind == Stmt::Kind::Let && !affine(var.type)) break;
        declare(s.name, std::move(var), s.span);
        break;
      }
      case Stmt::Kind::Assign: {
        Type slot;
        std::string shown = s.name;
        if (s.target) {
          slot = check_place(*s.target, "an assignment");
          shown = format(*s.target);
        } else {
          Var* var = find(s.name);
          if (var == nullptr && const_decls.count(s.name) != 0) {
            check_expr(*s.value);
            error(s.span, "E0307", "`" + s.name + "` is a constant: it is never changed");
            break;
          }
          if (var == nullptr) {
            check_expr(*s.value);
            error(s.span, "E0300", "`" + s.name + "` is not declared", "declare it with `var " + s.name + " = ...;`");
            break;
          }
          if (!var->is_mutable && var->taken) {
            error(s.span, "E0307", "`" + s.name + "` cannot be changed by this `fn`: it is not a `var` of the function around it",
                  "declare it with `var` there; a parameter or a loop variable is copied into a `var` first");
          } else if (!var->is_mutable) {
            error(s.span, "E0307", "`" + s.name + "` cannot be assigned: it was declared with `let`",
                  "declare it with `var` to change it later");
          }
          if (affine(var->type)) error(s.span, "E0506", "a qubit variable is never reassigned");
          // Actor state is in scope only in the actor's own handlers, so it is changed only there.
          slot = var->type;
        }
        info.var_types[&s] = slot;
        if (s.op.empty()) {
          const Type got = flow(*s.value, slot);
          if (!fits(got, slot)) {
            error(s.value->span, "E0302", "`" + shown + "` holds " + slot.str() + ", but the new value is " + got.str());
          }
          break;
        }
        // `x op= v` is `x = x op v` with the place read once.
        const bool is_shift = s.op == "<<" || s.op == ">>";
        const Type got = !is_shift && takes_type(*s.value, slot) ? flow(*s.value, slot) : check_expr(*s.value);
        const Type result = operator_type(s.op, slot, got, s.span);
        if (result.kind != K::Error && !same_shape(result, slot)) {
          error(s.value->span, "E0302",
                "`" + shown + "` holds " + slot.str() + ", but `" + s.op + "` with a " + got.str() + " gives " + result.str());
        }
        if (slot.kind == K::Float && got.kind == K::Int) info.widen.insert(s.value.get());
        break;
      }
      case Stmt::Kind::Break:
      case Stmt::Kind::Continue: {
        const std::string word = s.kind == Stmt::Kind::Break ? "break" : "continue";
        if (loop_exits.empty()) {
          error(s.span, "E0310", "`" + word + "` stands only inside a loop");
        } else {
          loop_exits.back().push_back(scopes);
        }
        break;
      }
      case Stmt::Kind::Match:
        (void)check_match(*s.value, s.arms, s.span, false, nullptr);
        break;
      case Stmt::Kind::If: {
        const Type cond = check_expr(*s.value);
        if (!fits(cond, make(K::Bool))) {
          error(s.value->span, "E0302", "a condition needs a Bool, found " + cond.str(),
                cond.kind == K::CBit ? "compare the bit: `b == 1`" : "");
        }
        const Scopes before = scopes;
        check_block(*s.body);
        Scopes after_then = scopes;
        scopes = before;
        if (s.orelse) check_block(*s.orelse);
        join_scopes(scopes, after_then);
        break;
      }
      case Stmt::Kind::While: {
        const Type cond = check_expr(*s.value);
        if (!fits(cond, make(K::Bool))) error(s.value->span, "E0302", "a condition needs a Bool, found " + cond.str());
        check_loop(*s.body, [] {});
        break;
      }
      case Stmt::Kind::ForRange: {
        expect_type(*s.value, make(K::Int), "the start of a range");
        expect_type(*s.value2, make(K::Int), "the end of a range");
        check_loop(*s.body, [this, &s] {
          Var var;
          var.type = make(K::Int);
          declare(s.name, std::move(var), s.span);
        });
        break;
      }
      case Stmt::Kind::ForIn: {
        const Type list = check_expr(*s.value);
        Type elem = make(K::Any);
        if (list.kind == K::List) {
          elem = list.elem ? *list.elem : make(K::Any);
        } else if (list.kind == K::Vec) {
          elem = make(K::Float);
        } else if (list.kind != K::Error && list.kind != K::Any) {
          error(s.value->span, "E0302", "`for ... in` walks a list or a vector, found " + list.str(),
                list.kind == K::Int ? "for a range write `for i in 0 .. n`" : "");
        }
        info.var_types[&s] = elem;
        check_loop(*s.body, [this, &s, elem] {
          Var var;
          var.type = elem;
          declare(s.name, std::move(var), s.span);
        });
        break;
      }
      case Stmt::Kind::Return: {
        if (body_kind == "top") {
          error(s.span, "E0309", "`return` stands only inside a function or a handler");
          if (s.value) check_expr(*s.value);
          break;
        }
        if (!s.value) {
          if (ret_type.kind != K::Unit) error(s.span, "E0309", body_name + " returns " + ret_type.str() + "; this `return` gives nothing");
          break;
        }
        const Type got = flow(*s.value, ret_type);
        if (ret_type.kind == K::Unit) {
          error(s.value->span, "E0309", body_name + " declares no result, but this returns " + got.str(),
                "add `-> " + got.str() + "` to its header");
        } else if (!fits(got, ret_type)) {
          error(s.value->span, "E0309", body_name + " returns " + ret_type.str() + ", but this is " + got.str());
        }
        if (affine(got)) move_out(*s.value);
        break;
      }
      case Stmt::Kind::ExprStmt: {
        const Type got = check_expr(*s.value);
        if (got.kind == K::Result) {
          error(s.value->span, "E0316", "this " + got.str() + " is dropped: whether it failed is never looked at",
                "pass a failure on with `try`, decide with `match`, stop the program on one with `unwrap(...)`, or say that "
                "it is not wanted: `let _ = ...;`");
        }
        break;
      }
      case Stmt::Kind::Tell: {
        need(kActorIo, nullptr, s.span, "a tell (`!`)");
        const Type target = check_expr(*s.value);
        message_args(target, s.name, s.args, 0, s.span);
        break;
      }
      case Stmt::Kind::Gate: check_gate(s); break;
      case Stmt::Kind::Reset:
        need(kQuantumStochastic, nullptr, s.span, "`reset`");
        for (const ExprPtr& o : s.operands) {
          check_operand(*o, "`reset`", true);
          const QRef ref = qref(*o);
          if (ref.var == nullptr) continue;
          const QState state = state_of(ref);
          if (state == QState::Moved || state == QState::MaybeMoved) {
            error(o->span, "E0502", describe(*o) + " was moved away and no longer names a qubit");
          } else {
            set_state(ref, QState::Live);  // no static change for a computed index
          }
        }
        break;
      case Stmt::Kind::Delay: {
        const Type t = check_expr(*s.value);
        if (t.kind == K::Stretch) {
          if (!in_box) {
            error(s.value->span, "E0603", "a stretch has a length only inside a `box [duration: ...]`",
                  "the box's duration is what the stretch fills");
          }
        } else if (t.kind != K::Duration && t.kind != K::Error) {
          error(s.value->span, "E0302", "`delay` needs a duration such as 500ns, found " + t.str());
        }
        for (const ExprPtr& o : s.operands) {
          check_operand(*o, "`delay`", true);
          use_qubit(*o, "`delay`");
        }
        break;
      }
      case Stmt::Kind::Barrier:
        for (const ExprPtr& o : s.operands) {
          check_operand(*o, "`barrier`", true);
          use_qubit(*o, "`barrier`");
        }
        break;
      case Stmt::Kind::Box: {
        expect_type(*s.value, make(K::Duration), "the duration of a box");
        if (in_box) error(s.span, "E0603", "a box cannot stand inside another box or inside `durationof`");
        const bool saved = in_box;
        in_box = true;
        scopes.emplace_back();
        for (const auto& inner : s.body->stmts) {
          straight_line(*inner, "a `box`");
          if (inner->kind == Stmt::Kind::Reset) {
            error(inner->span, "E0603", "`reset` is not scheduled inside a box in this version");
          }
          check_stmt(*inner);
        }
        scopes.pop_back();
        in_box = saved;
        break;
      }
      case Stmt::Kind::Channel: {
        need(kQuantumStochastic, nullptr, s.span, "a noise channel");
        if (s.name != "depolarizing" && s.name != "amplitude_damping" && s.name != "phase_damping") {
          error(s.span, "E0604", "`" + s.name + "` is not a noise channel",
                "the channels are depolarizing, amplitude_damping and phase_damping");
        }
        if (quantum_backend == "statevector") {
          error(s.span, "E0604", "a noise channel needs the density-matrix backend",
                "add `quantum { backend: density }` before this; the statevector backend cannot hold mixed states");
        }
        numeric_arg(*s.value, "the channel's strength");
        double p = 0.0;
        if (constant(*s.value, p) && (p < 0.0 || p > 1.0)) error(s.value->span, "E0604", "a channel's strength lies between 0 and 1");
        for (const ExprPtr& o : s.operands) {
          check_operand(*o, "a channel", false);
          use_qubit(*o, "a channel");
        }
        break;
      }
    }
  }

  // --- bodies ---------------------------------------------------------------------------
  void check_function(const FuncDecl& fn, const FuncSig& sig, const std::string& kind, const std::string& name,
                      const ActorInfo* actor) {
    const Scopes saved_scopes = scopes;
    // A function or a handler sees its parameters (and the actor's own state)
    // only: no top-level variable is visible, so no state is shared between
    // actors or between an actor and the top level except through messages.
    scopes.assign(1, {});
    const unsigned saved_allowed = allowed;
    const std::string saved_name = body_name;
    const std::string saved_kind = body_kind;
    const Type saved_ret = ret_type;
    const std::map<std::string, FnValue> saved_fns = fn_now;
    const auto handed = fn_bindings.find(fn.name);
    fn_now = handed != fn_bindings.end() ? handed->second : std::map<std::string, FnValue>();
    allowed = sig.effects;
    body_name = name;
    body_kind = kind;
    ret_type = sig.ret;
    scopes.emplace_back();
    if (actor != nullptr) {
      for (const auto& [sname, type] : actor->state) {
        Var var;
        var.type = type;
        var.is_mutable = true;
        scopes.back()[sname] = std::move(var);
      }
      scopes.emplace_back();
    }
    const auto took = taken_by.find(fn.name);
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
      Var var;
      var.type = sig.params[i].second;
      var.q.owned = false;
      var.is_mutable = sig.lends(i);  // an `inout` parameter is the caller's own variable
      var.taken = took != taken_by.end() && took->second.count(fn.params[i].name) != 0;
      declare(fn.params[i].name, std::move(var), fn.params[i].span);
    }
    scopes.emplace_back();
    for (const auto& s : fn.body.stmts) check_stmt(*s);
    scopes.pop_back();
    // Borrowed qubits go back to the caller unmeasured.
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
      const Var* var = find(fn.params[i].name);
      if (var == nullptr || !affine(var->type)) continue;
      QRef ref;
      ref.var = const_cast<Var*>(var);
      const QState s = state_of(ref);
      if (s == QState::Measured || s == QState::MaybeMeasured) {
        error(fn.params[i].span, "E0504",
              name + " measures its borrowed qubit `" + fn.params[i].name + "` and may hand it back measured",
              "end with `reset " + fn.params[i].name + ";`, or return the measured bit and leave the reset to this function");
      }
    }
    if (sig.ret.kind != K::Unit && sig.ret.kind != K::Error && !ends_in_return(fn.body)) {
      error(fn.span, "E0309", name + " must end by returning a " + sig.ret.str());
    }
    scopes = saved_scopes;
    allowed = saved_allowed;
    body_name = saved_name;
    body_kind = saved_kind;
    ret_type = saved_ret;
    fn_now = saved_fns;
  }

  static bool ends_in_return(const Block& block) {
    if (block.stmts.empty()) return false;
    const Stmt& last = *block.stmts.back();
    if (last.kind == Stmt::Kind::Return) return true;
    if (last.kind == Stmt::Kind::If && last.orelse) return ends_in_return(*last.body) && ends_in_return(*last.orelse);
    if (last.kind == Stmt::Kind::Match && !last.arms.empty()) {  // a match covers every value
      for (const MatchArm& arm : last.arms) {
        if (!ends_in_return(*arm.body)) return false;
      }
      return true;
    }
    if (last.kind == Stmt::Kind::ExprStmt && last.value->kind == Expr::Kind::Call && last.value->text == "fail") return true;
    return false;
  }

  void check_gate_decl(const GateDecl& decl) {
    std::set<std::string> params;
    std::set<std::string> qubits;
    for (const Param& p : decl.params) {
      const bool is_qubit = p.type.empty() || p.type.name == "Qubit";
      if (!is_qubit && p.type.name != "Angle" && p.type.name != "Float") {
        error(p.span, "E0602", "a gate parameter is an Angle or a Float; untyped names are its qubits");
      }
      if (!(is_qubit ? qubits : params).insert(p.name).second || (is_qubit ? params : qubits).count(p.name) != 0) {
        error(p.span, "E0305", "`" + p.name + "` appears twice in the gate's header");
      }
    }
    if (qubits.empty()) error(decl.span, "E0602", "the gate `" + decl.name + "` needs at least one qubit");
    if (quantum::find_builtin(quantum::canonical_gate_name(decl.name)) != nullptr) {
      error(decl.span, "E0305", "`" + decl.name + "` is a native gate and cannot be redefined", "calibrate it with `defcal` instead");
    }
    for (const auto& s : decl.body.stmts) {
      if (s->kind != Stmt::Kind::Gate) {
        error(s->span, "E0603", "a gate body holds gate applications only",
              "a gate is a unitary: no measurement, reset, delay or classical code");
        continue;
      }
      const std::string canonical = quantum::canonical_gate_name(s->name);
      std::size_t nparams = 0;
      std::size_t arity_of = 0;
      if (const quantum::BuiltinInfo* builtin = quantum::find_builtin(canonical)) {
        nparams = static_cast<std::size_t>(builtin->nparams);
        arity_of = static_cast<std::size_t>(builtin->arity);
      } else if (const auto it = info.gates.find(s->name); it != info.gates.end()) {
        nparams = it->second.nparams;
        arity_of = it->second.arity;
      } else {
        error(s->span, "E0601", "there is no gate named `" + s->name + "` (a gate may use native gates and gates defined before it)");
        continue;
      }
      std::size_t controls = 0;
      for (const Modifier& m : s->mods) {
        if (m.kind == Modifier::Kind::Ctrl || m.kind == Modifier::Kind::NegCtrl) {
          controls += m.arg && m.arg->kind == Expr::Kind::Int && m.arg->integer > 0 ? static_cast<std::size_t>(m.arg->integer) : 1;
        } else if (m.kind == Modifier::Kind::Pow && m.arg) {
          gate_param_expr(*m.arg, params);
        }
      }
      if (s->args.size() != nparams) {
        error(s->span, "E0602", "the gate `" + s->name + "` takes " + std::to_string(nparams) + " parameter(s), found " + std::to_string(s->args.size()));
      }
      for (const ExprPtr& a : s->args) gate_param_expr(*a, params);
      if (s->operands.size() != arity_of + controls) {
        error(s->span, "E0602", "`" + s->name + "` here acts on " + std::to_string(arity_of + controls) + " qubit(s), found " + std::to_string(s->operands.size()));
      }
      std::set<std::string> seen;
      for (const ExprPtr& o : s->operands) {
        if (o->kind != Expr::Kind::Ident || qubits.count(o->text) == 0) {
          error(o->span, "E0602", "inside a gate, operands are the gate's own qubits (" + join_names(qubits) + ")");
        } else if (!seen.insert(o->text).second) {
          error(o->span, "E0503", "`" + o->text + "` appears twice in one gate; a qubit cannot be both of its own operands");
        }
      }
    }
    GateInfo g;
    g.nparams = params.size();
    g.arity = qubits.size();
    info.gates[decl.name] = g;
    info.gate_decls[decl.name] = &decl;
  }

  static std::string join_names(const std::set<std::string>& names) {
    std::string out;
    for (const std::string& n : names) out += (out.empty() ? "" : ", ") + n;
    return out;
  }

  /// Gate-body parameter: numbers, pi, the gate's parameters, + - * / and unary minus.
  void gate_param_expr(const Expr& e, const std::set<std::string>& params) {
    switch (e.kind) {
      case Expr::Kind::Int:
      case Expr::Kind::Float:
      case Expr::Kind::Angle: return;
      case Expr::Kind::Ident:
        if (e.text == "pi" || params.count(e.text) != 0) return;
        error(e.span, "E0300", "`" + e.text + "` is not a parameter of this gate");
        return;
      case Expr::Kind::Unary:
        if (e.text == "-") {
          gate_param_expr(*e.args[0], params);
          return;
        }
        break;
      case Expr::Kind::Binary:
        if (e.text == "+" || e.text == "-" || e.text == "*" || e.text == "/") {
          gate_param_expr(*e.args[0], params);
          gate_param_expr(*e.args[1], params);
          return;
        }
        break;
      default: break;
    }
    error(e.span, "E0602", "a gate parameter is built from numbers, pi, the gate's own parameters and + - * /");
  }

  void check_defcal(const DefcalDecl& decl) {
    const std::string canonical = quantum::canonical_gate_name(decl.name);
    if (quantum::find_builtin(canonical) == nullptr && info.gates.count(decl.name) == 0) {
      error(decl.span, "E0601", "`defcal` calibrates a gate that exists; there is no gate named `" + decl.name + "`");
    }
    for (const KeyValue& kv : decl.props) {
      if (kv.key == "duration") {
        check_duration_setting(kv);
      } else if (kv.key == "depolarizing" || kv.key == "amplitude_damping" || kv.key == "phase_damping") {
        check_number_setting(kv, 0.0, 1.0, false);
        double v = 0.0;
        if (constant(*kv.value, v) && v > 0.0 && quantum_backend == "statevector") {
          error(kv.span, "E0604", "a calibration with noise needs the density-matrix backend",
                "add `quantum { backend: density }` before this");
        }
      } else {
        error(kv.span, "E0306", "`" + kv.key + "` is not a setting of a calibration",
              "the settings are duration, depolarizing, amplitude_damping and phase_damping");
      }
    }
    if (decl.body) {
      std::set<std::string> qubits;
      for (const Param& p : decl.params) qubits.insert(p.name);
      for (const auto& s : decl.body->stmts) {
        if (s->kind != Stmt::Kind::Gate || quantum::find_builtin(quantum::canonical_gate_name(s->name)) == nullptr) {
          error(s->span, "E0603", "a calibration body holds native gates only");
          continue;
        }
        for (const ExprPtr& o : s->operands) {
          if (o->kind != Expr::Kind::Ident || qubits.count(o->text) == 0) {
            error(o->span, "E0602", "inside a calibration, operands are its own qubits");
          }
        }
        for (const ExprPtr& a : s->args) gate_param_expr(*a, {});
      }
    }
  }

  // --- constants --------------------------------------------------------------------------
  /// Is the expression built from literals, other constants, operators and the number
  /// conversions only? Such a value is the same wherever it is written.
  bool constant_value(const Expr& e) {
    static const std::set<std::string> conversions = {"u8", "u16", "u32", "u64", "u128", "i8", "i16", "i32", "i128", "int", "float", "f32"};
    switch (e.kind) {
      case Expr::Kind::Int:
      case Expr::Kind::Float:
      case Expr::Kind::String:
      case Expr::Kind::Bool:
      case Expr::Kind::Duration:
      case Expr::Kind::Angle: return true;
      case Expr::Kind::Ident: return e.text == "pi" || const_decls.count(e.text) != 0;
      case Expr::Kind::Unary:
      case Expr::Kind::Binary:
      case Expr::Kind::List:
      case Expr::Kind::Map:
      case Expr::Kind::Repeat: break;  // a list, a map or an array of constant values
      case Expr::Kind::Call:
        if (conversions.count(e.text) == 0 || info.funcs.count(e.text) != 0) return false;
        break;
      default: return false;
    }
    for (const ExprPtr& a : e.args) {
      if (a && !constant_value(*a)) return false;
    }
    return true;
  }

  /// A map's key: a name that stands for a type may be one, and a use with a type that is not
  /// one is told where the map's type is made for it. What a struct or an enum holds is known
  /// once every type is declared, so such a key is looked at then (see key_parts).
  void check_key(const Type& key, Span span) {
    if (composite_key(key)) {
      pending_keys.emplace_back(key, span);
    } else if (!key.integral() && key.kind != K::String && key.kind != K::Bool && key.kind != K::Error && standin_of(key) == nullptr) {
      error(span, "E0302", "a map's key is " + std::string(kKeyKinds) + ", not " + key.str());
    }
  }

  /// What a constant may be: a number, a Bool, a String, an angle, a duration, or a list of
  /// them (a list of lists too).
  static bool constant_type(const Type& type) {
    if (type.integral() || type.floating() || type.kind == K::Bool || type.kind == K::String || type.kind == K::Angle ||
        type.kind == K::Duration || type.kind == K::Error || type.kind == K::Vec) {
      return true;
    }
    if (type.kind == K::Map) return type.elem && type.elem2 && constant_type(*type.elem) && constant_type(*type.elem2);
    return type.kind == K::List && type.elem && constant_type(*type.elem);
  }

  /// The type of a constant; checks its value the first time it is asked for, so
  /// constants may be written in any order and in any file.
  Type const_type(const std::string& name) {
    if (const auto done = info.consts.find(name); done != info.consts.end()) return done->second.type;
    const ConstDecl& decl = *const_decls.at(name);
    if (!consts_in_work.insert(name).second) {
      error(decl.span, "E0317", "the constant `" + name + "` is defined through itself");
      return make(K::Error);
    }
    const Scopes saved_scopes = scopes;
    const unsigned saved_allowed = allowed;
    const std::string saved_name = body_name;
    const std::string saved_kind = body_kind;
    const Expr* const saved_mutator = mutator_ok;
    const Expr* const saved_lend = lend_ok;
    scopes.assign(1, {});
    allowed = kPure;
    body_name = "the constant `" + name + "`";
    body_kind = "const";
    mutator_ok = nullptr;
    lend_ok = nullptr;
    Type type = make(K::Error);
    if (!constant_value(*decl.init)) {
      error(decl.init->span, "E0318",
            "the value of the constant `" + name + "` is built from literals, lists, maps, other constants, operators and number conversions",
            "anything else is computed when the program runs: use a function");
    } else {
      const Type want = decl.type.empty() ? make(K::Error) : resolve(decl.type);
      const Type got = decl.type.empty() ? check_expr(*decl.init) : flow(*decl.init, want);
      if (!decl.type.empty() && got.kind != K::Error && want.kind != K::Error && !fits(got, want)) {
        error(decl.init->span, "E0302", "the constant `" + name + "` is " + want.str() + ", but its value is " + got.str());
      }
      type = decl.type.empty() ? got : want;
      if (!constant_type(type)) {
        error(decl.span, "E0318", "a constant is a number, a Bool, a String, an angle, a duration, or a list or a map of them, not " + type.str());
        type = make(K::Error);
      }
    }
    scopes = saved_scopes;
    allowed = saved_allowed;
    body_name = saved_name;
    body_kind = saved_kind;
    mutator_ok = saved_mutator;
    lend_ok = saved_lend;
    consts_in_work.erase(name);
    info.consts[name] = ProgramInfo::ConstInfo{type, decl.init.get()};
    return type;
  }

  // --- a pattern, checked once where it is written ---------------------------------------------
  /// The body of a pattern - a function with type parameters, or one that takes functions -
  /// checked once, for whatever it is used with. Each name that stands for a type is a type
  /// of its own that has what its traits name and nothing more; a parameter that takes a
  /// function holds one. The check works on a copy of the checker: the copy of the body, and
  /// the functions and types made for it, go with that copy, and only what it reports stays.
  /// A function made from the pattern for real types is still checked where it is made, so
  /// what no trait can say (`==` on a type that holds a function) is told at the use.
  void check_pattern(const FuncDecl& pattern) {
    // What every expression checked so far is: not needed by the copy, and large.
    std::map<const Expr*, Type> seen = std::move(info.expr_types);
    info.expr_types.clear();
    Impl work = *this;
    info.expr_types = std::move(seen);
    work.check_pattern_here(pattern);
    // A mistake told here is not told again from a function made from the pattern.
    instance_reports.insert(work.instance_reports.begin(), work.instance_reports.end());
  }
  void check_pattern_here(const FuncDecl& pattern) {
    std::vector<std::unique_ptr<FuncDecl>> made;  // made by this check: dropped with it
    std::vector<std::unique_ptr<FuncDecl>> kept;
    fresh = &made;
    once = true;
    instance_note.clear();
    instance_name.clear();
    // Each name's type is named `T$`: no program writes such a name, a reader sees `T` (see
    // plain_name), and it is never taken for the `T` of another pattern the body calls.
    std::map<std::string, Type> stand;
    for (std::size_t i = 0; i < pattern.type_params.size(); ++i) {
      const std::string name = pattern.type_params[i] + "$";
      standins[name] = i < pattern.type_bounds.size() ? pattern.type_bounds[i] : std::vector<std::string>();
      info.structs[name] = StructInfo{};
      stand[pattern.type_params[i]] = make(K::Struct, name);
    }
    // The functions of the traits each name asks for: `T.area` as the trait says, with `T` for `Self`.
    for (std::size_t i = 0; i < pattern.type_params.size(); ++i) {
      const std::string name = pattern.type_params[i] + "$";
      const std::map<std::string, Type> self = {{"Self", make(K::Struct, name)}};
      for (const std::string& trait : standins.at(name)) {
        const auto found = traits.find(trait);
        if (found == traits.end()) continue;
        for (const FuncDecl& fn : found->second->functions) {
          std::unique_ptr<FuncDecl> f = copy(fn);
          f->name = name + "." + fn.name;
          if (info.funcs.count(f->name) != 0) continue;  // two traits with one function: the first says it
          for (Param& p : f->params) put_types(p.type, self);
          put_types(f->ret, self);
          ++silent;
          info.funcs[f->name] = signature(*f, kPure);
          --silent;
          info.func_decls[f->name] = f.get();
          kept.push_back(std::move(f));
        }
      }
    }
    std::unique_ptr<FuncDecl> body = copy(pattern);
    body->type_params.clear();
    body->type_bounds.clear();
    for (Param& p : body->params) {
      put_types(p.type, stand);
      // A function handed in may do what it does: the pattern takes that on where it is used.
      if (p.type.is_fn) p.type.fn_effects = kPure;
    }
    put_types(body->ret, stand);
    put_types(body->body, stand);
    const FuncSig sig = signature(*body, kPure);
    check_function(*body, sig, "def", "the function `" + pattern.name + "`", nullptr);
    // The `fn`s written in the body. A function made from another pattern (or from this one,
    // where it calls itself) is checked where that pattern is written, not here.
    while (!made.empty()) {
      std::vector<std::unique_ptr<FuncDecl>> batch = std::move(made);
      made.clear();
      for (std::unique_ptr<FuncDecl>& fn : batch) {
        if (fn->name.rfind("fn#", 0) == 0) {
          instance_note = note_for(*fn);
          instance_name = fn->name;
          check_function(*fn, info.funcs[fn->name], "def", instance_note, nullptr);
          instance_note.clear();
          instance_name.clear();
        }
        kept.push_back(std::move(fn));
      }
    }
    fresh = nullptr;
  }

  // --- the whole program ------------------------------------------------------------------
  void run(const Program& program) {
    if (scopes.empty()) scopes.emplace_back();
    if (program.names) names = program.names;
    std::vector<std::unique_ptr<FuncDecl>> made;  // functions made from patterns, bodies to check
    fresh = &made;
    instance_reports.clear();
    made_structs_now.clear();
    wanted_for = nullptr;
    early_consts.clear();
    for (const Item& item : program.items) {
      if (item.kind == Item::Kind::Const) early_consts.emplace(item.constant->name, item.constant.get());
    }
    // Declarations first, so that order in the file does not matter for them.
    for (const Item& item : program.items) {
      switch (item.kind) {
        case Item::Kind::Space:
          if (info.spaces.count(item.space->name) != 0 || info.actors.count(item.space->name) != 0) {
            error(item.space->span, "E0305", "`" + item.space->name + "` is already declared");
          }
          check_space(*item.space);
          info.spaces[item.space->name] = item.space.get();
          break;
        case Item::Kind::Config: check_config(*item.config); break;
        default: break;
      }
    }
    declaring_actors.clear();
    for (const Item& item : program.items) {
      if (item.kind == Item::Kind::Actor) declaring_actors.insert(item.actor->name);
    }
    // Structs and enums: the names first, so that a field may name a type declared later.
    declaring_structs.clear();
    declaring_enums.clear();
    for (const Item& item : program.items) {
      if (item.kind != Item::Kind::Struct && item.kind != Item::Kind::Enum) continue;
      const std::string& name = item.kind == Item::Kind::Struct ? item.record->name : item.choice->name;
      const Span span = item.kind == Item::Kind::Struct ? item.record->span : item.choice->span;
      static const std::set<std::string> builtin_types = {
          "Unit", "Bool", "Int", "Float", "String", "Angle", "Duration", "Stretch", "Vec", "Qubit", "CBit", "Any", "U8",
          "U16", "U32", "U64", "I8", "I16", "I32", "I64", "Bytes", "Option", "Result", "Map", "List", "Future", "Point",
          "Hit", "Route", "Actor", "QReg", "CReg", "File", "U128", "I128", "Array", "Atomic", "ParMap", "ParSet", "ParIndex"};
      if (builtin_types.count(name) != 0 || reserved_variant(name)) {
        error(span, "E0305", "`" + name + "` is a type of the language itself");
      } else if (info.structs.count(name) != 0 || info.enums.count(name) != 0 || info.spaces.count(name) != 0 ||
                 info.actors.count(name) != 0 || declaring_actors.count(name) != 0 || info.funcs.count(name) != 0 ||
                 info.variants.count(name) != 0 || declaring_structs.count(name) != 0 || declaring_enums.count(name) != 0 ||
                 is_pattern_type(name) || generics.count(name) != 0) {
        error(span, "E0305", "`" + name + "` is already declared");
        if (is_pattern_type(name)) continue;  // the first declaration stands
      }
      // With type parameters it is a pattern: structs and enums are made from it where it is used.
      if (item.kind == Item::Kind::Struct && !item.record->type_params.empty()) {
        generic_structs[name] = item.record.get();
        info.patterns.insert(name);
      } else if (item.kind == Item::Kind::Enum && !item.choice->type_params.empty()) {
        generic_enums[name] = item.choice.get();
        info.patterns.insert(name);
      } else {
        (item.kind == Item::Kind::Struct ? declaring_structs : declaring_enums).insert(name);
      }
    }
    // Traits: a name of its own, never a type's.
    for (const Item& item : program.items) {
      if (item.kind != Item::Kind::Trait) continue;
      const TraitDecl& decl = *item.trait;
      if (builtin_trait(decl.name) || decl.name == "Self") {
        error(decl.span, "E0305", "`" + decl.name + "` is a name of the language itself");
      } else if (traits.count(decl.name) != 0 || names_a_type(decl.name) || declaring_structs.count(decl.name) != 0 ||
                 declaring_enums.count(decl.name) != 0 || info.spaces.count(decl.name) != 0 || declaring_actors.count(decl.name) != 0 ||
                 info.funcs.count(decl.name) != 0 || info.variants.count(decl.name) != 0 || generics.count(decl.name) != 0 ||
                 const_decls.count(decl.name) != 0 || reserved_variant(decl.name)) {
        error(decl.span, "E0305", "`" + decl.name + "` is already declared");
      } else {
        traits[decl.name] = &decl;
      }
    }
    for (const Item& item : program.items) {
      if (item.kind == Item::Kind::Trait && traits.count(item.trait->name) != 0 && traits.at(item.trait->name) == item.trait.get()) {
        check_trait(*item.trait);
      }
    }
    const auto stand_for_types = [this](const std::vector<std::string>& names, Span span) {
      for (const std::string& name : names) {
        if (names_a_type(name) || declaring_structs.count(name) != 0 || declaring_enums.count(name) != 0) {
          error(span, "E0305", "`" + name + "` is already the name of a type, so it cannot stand for one");
        }
      }
    };
    for (const Item& item : program.items) {
      if (item.kind == Item::Kind::Struct) {
        const StructDecl& decl = *item.record;
        const auto pattern = generic_structs.find(decl.name);
        if (pattern != generic_structs.end() && pattern->second != &decl) continue;  // a second declaration of the name
        check_fields(decl);
        if (decl.type_params.empty()) {
          declare_struct(decl, decl.name, nullptr);
        } else {
          stand_for_types(decl.type_params, decl.span);
          check_bounds(decl.type_bounds, decl.span);
        }
      }
      if (item.kind == Item::Kind::Enum) {
        const EnumDecl& decl = *item.choice;
        const auto pattern = generic_enums.find(decl.name);
        if (pattern != generic_enums.end() && pattern->second != &decl) continue;
        declare_variants(decl);
        if (decl.type_params.empty()) {
          declare_enum(decl, decl.name, nullptr);
        } else {
          stand_for_types(decl.type_params, decl.span);
          check_bounds(decl.type_bounds, decl.span);
        }
      }
    }
    // Constants: the names now, the values once the functions are known (a value names none).
    for (const Item& item : program.items) {
      if (item.kind == Item::Kind::Import) {
        error(item.import->span, "E0213", "an import needs the program's files",
              "run, check or build the program from its file; a single chunk of text has no place to import from");
        continue;
      }
      if (item.kind != Item::Kind::Const) continue;
      const std::string& name = item.constant->name;
      if (const_decls.count(name) != 0 || info.structs.count(name) != 0 || info.enums.count(name) != 0 ||
          info.variants.count(name) != 0 || info.spaces.count(name) != 0 || info.actors.count(name) != 0 ||
          declaring_actors.count(name) != 0 || info.funcs.count(name) != 0 || is_pattern_type(name) || traits.count(name) != 0) {
        error(item.constant->span, "E0305", "`" + name + "` is already declared");
        continue;
      }
      if (name == "pi" || name == "self" || reserved_variant(name)) {
        error(item.constant->span, "E0305", "`" + name + "` is a reserved name");
        continue;
      }
      if (!scopes.empty() && scopes.front().count(name) != 0) {
        error(item.constant->span, "E0305", "`" + name + "` is already the name of a variable");
        continue;
      }
      const_decls[name] = item.constant.get();
    }
    std::set<std::string> never_ending;  // the structs already told so
    for (const Item& item : program.items) {
      if (item.kind != Item::Kind::Struct || !item.record->type_params.empty()) continue;
      std::set<std::string> visited;
      if (struct_holds(item.record->name, item.record->name, visited)) {
        error(item.record->span, "E0314", "the struct `" + item.record->name + "` holds a value of its own type in every value",
              "such a value would never end: put the inner one in an Option or a List");
        never_ending.insert(item.record->name);
      }
    }
    for (const Item& item : program.items) {
      if (item.kind == Item::Kind::Actor) {
        static const std::set<std::string> reserved = {"SpaceCoordinator", "LayerRouter", "Entity", "Query",
                                                       "QuantumExecutor", "Console", "Trace"};
        if (reserved.count(item.actor->name) != 0) {
          error(item.actor->span, "E0305", "`" + item.actor->name + "` is an actor type of the engine itself");
        } else if (info.actors.count(item.actor->name) != 0 || info.spaces.count(item.actor->name) != 0 ||
                   info.structs.count(item.actor->name) != 0 || info.enums.count(item.actor->name) != 0 ||
                   info.variants.count(item.actor->name) != 0 || is_pattern_type(item.actor->name)) {
          error(item.actor->span, "E0305", "`" + item.actor->name + "` is already declared");
        }
        declare_actor(*item.actor);
      }
    }
    for (const Item& item : program.items) {
      if (item.kind == Item::Kind::Func || item.kind == Item::Kind::Generic) {
        const FuncDecl& fn = *item.func;
        if (info.funcs.count(fn.name) != 0 || info.actors.count(fn.name) != 0 || info.structs.count(fn.name) != 0 ||
            info.variants.count(fn.name) != 0 || info.enums.count(fn.name) != 0 || const_decls.count(fn.name) != 0 ||
            generics.count(fn.name) != 0 || is_pattern_type(fn.name) || traits.count(fn.name) != 0) {
          // The first declaration stands; this one is not looked at further (its body
          // would be checked against the other's parameters).
          std::string where;
          const auto first = info.func_decls.find(fn.name);
          const FuncDecl* other = first != info.func_decls.end() ? first->second : generics.count(fn.name) != 0 ? generics.at(fn.name) : nullptr;
          if (other != nullptr && other->span.file >= kLibraryFile &&
              static_cast<std::size_t>(other->span.file - kLibraryFile) < library_modules().size()) {
            where = std::string(library_modules()[static_cast<std::size_t>(other->span.file - kLibraryFile)].name);
          }
          error(fn.span, "E0305", "`" + fn.name + "` is already declared" + (where.empty() ? "" : " by `" + where + "`"),
                where.empty() ? ""
                              : "a program that imports a module of the library takes its names: make this function `private`, or reach the "
                                "module by name (`import \"" + where + "\" as name;`)");
          continue;
        }
        if (reserved_variant(fn.name)) error(fn.span, "E0305", "`" + fn.name + "` is a reserved name");
        if (const std::size_t dot = fn.name.find('.'); dot != std::string::npos && !owns_functions(fn.name.substr(0, dot))) {
          error(fn.span, "E0321", "`" + fn.name.substr(0, dot) + "` is not a type a function is declared on",
                "a struct, an enum, or one of Bool, Int, Float, String, Bytes, Vec, Angle, Duration, File, I8 .. I128, U8 .. U128");
        }
        if (item.kind == Item::Kind::Generic) {
          for (const std::string& name : fn.type_params) {
            if (names_a_type(name)) error(fn.span, "E0305", "`" + name + "` is already the name of a type, so it cannot stand for one");
          }
          if (fn.name == "main") error(fn.span, "E0319", "`main` stands for itself: it takes no type parameters");
          if (!fn.export_name.empty()) {
            error(fn.span, "E0330", "an exported function takes no type parameters and no functions: C and JavaScript call one function",
                  "export a function for each type it is called with");
          }
          check_bounds(fn.type_bounds, fn.span);
          generics[fn.name] = &fn;
          continue;
        }
        info.funcs[fn.name] = signature(fn, kPure);
        info.func_decls[fn.name] = &fn;
        if (fn.external) check_external(fn, info.funcs[fn.name]);
        if (!fn.export_name.empty()) check_export(fn, info.funcs[fn.name]);
      }
    }
    for (const Item& item : program.items) {
      if (item.kind == Item::Kind::Const && const_decls.count(item.constant->name) != 0 &&
          const_decls.at(item.constant->name) == item.constant.get()) {
        (void)const_type(item.constant->name);
      }
    }
    // A program with `main` starts there.
    for (const Item& item : program.items) {
      if (item.kind != Item::Kind::Func || item.func->name != "main" || info.func_decls.count("main") == 0 ||
          info.func_decls.at("main") != item.func.get()) {
        continue;
      }
      const FuncSig& sig = info.funcs.at("main");
      const bool takes_args = sig.params.size() == 1 && sig.params[0].second.kind == K::List && sig.params[0].second.elem &&
                              sig.params[0].second.elem->kind == K::String;
      if (sig.lends_any()) error(item.func->span, "E0319", "the arguments of `main` are not `inout`: nothing calls it with a variable");
      if (!sig.params.empty() && !takes_args && (sig.params.size() != 1 || sig.params[0].second.kind != K::Error)) {
        error(item.func->span, "E0319", "`main` takes nothing, or the program's arguments",
              "write `def main()` or `def main(args: List<String>)`");
      }
      const Type& ret = sig.ret;
      const bool result = ret.kind == K::Result && ret.elem && ret.elem->kind == K::Unit && ret.elem2 && ret.elem2->kind == K::String;
      if (ret.kind != K::Unit && ret.kind != K::Int && ret.kind != K::Error && !result) {
        error(item.func->span, "E0319", "`main` returns nothing, an Int (the exit status, 0 .. 255) or a Result<Unit, String>, not " + ret.str());
      }
      for (const Item& other : program.items) {
        if (other.kind != Item::Kind::Stmt) continue;
        error(other.stmt->span, "E0319", "a program with `main` starts there: nothing is written outside the declarations",
              "move this statement into `main` or into a function it calls");
      }
    }
    // The patterns, each once where it is written.
    for (const Item& item : program.items) {
      if (item.kind != Item::Kind::Generic) continue;
      const auto kept = generics.find(item.func->name);
      if (kept != generics.end() && kept->second == item.func.get()) check_pattern(*item.func);
    }
    // Bodies, and the top level in order.
    for (const Item& item : program.items) {
      switch (item.kind) {
        case Item::Kind::Gate: check_gate_decl(*item.gate); break;
        case Item::Kind::Defcal: check_defcal(*item.defcal); break;
        case Item::Kind::Func: {
          // Of two functions of one name the first stands (E0305); the other has no place.
          const auto kept = info.func_decls.find(item.func->name);
          if (kept == info.func_decls.end() || kept->second != item.func.get()) break;
          if (item.func->external) break;  // written in C++: its body is C++'s
          check_function(*item.func, info.funcs[item.func->name], "def", "the function `" + item.func->name + "`", nullptr);
          break;
        }
        case Item::Kind::Actor: {
          const ActorInfo& actor = info.actors[item.actor->name];
          self_actor = item.actor->name;
          for (const StateDecl& s : item.actor->state) {
            const unsigned saved = allowed;
            allowed = kPure;
            const std::string saved_name = body_name;
            body_name = "a state initialiser";
            body_kind = "def";
            const Scopes saved_scopes = scopes;
            scopes.assign(1, {});
            const Type got = flow(*s.init, actor.state.at(s.name));
            scopes = saved_scopes;
            body_kind = "top";
            body_name = saved_name;
            allowed = saved;
            const Type want = actor.state.at(s.name);
            if (!fits(got, want)) {
              error(s.init->span, "E0302", "the state variable `" + s.name + "` is " + want.str() + ", but its initial value is " + got.str());
            }
          }
          for (const FuncDecl& h : item.actor->handlers) {
            check_function(h, actor.handlers.at(h.name), "handler",
                           "the handler `" + item.actor->name + "." + h.name + "`", &actor);
          }
          self_actor.clear();
          break;
        }
        case Item::Kind::Stmt: check_stmt(*item.stmt); break;
        default: break;
      }
    }
    // The functions made from patterns: their bodies, which may make further ones. Each
    // joins the program as an ordinary function, so whatever runs or compiles the program
    // finds it there.
    while (!made.empty()) {
      std::vector<std::unique_ptr<FuncDecl>> batch = std::move(made);
      made.clear();
      for (std::unique_ptr<FuncDecl>& fn : batch) {
        instance_note = note_for(*fn);
        instance_name = fn->name;
        check_function(*fn, info.funcs[fn->name], "def", fn->name.rfind("fn#", 0) == 0 ? instance_note : "the function `" + fn->name + "`", nullptr);
        instance_note.clear();
        instance_name.clear();
        Item item;
        item.kind = Item::Kind::Func;
        item.func = std::move(fn);
        const_cast<Program&>(program).items.push_back(std::move(item));
      }
    }
    // A kernel's function runs on several threads at once: what it may do is settled once every
    // function it can reach has been checked.
    for (const Item& item : program.items) {
      if (item.kind == Item::Kind::Func && item.func->kernel && item.func->instance) check_kernel(*item.func);
    }
    // The keys of maps that are made of other types, now that every type is declared.
    std::set<std::string> keys_told;
    for (const auto& [key, span] : pending_keys) {
      std::set<std::string> seen;
      std::string why;
      if (key_parts(key, seen, why, "") || !keys_told.insert(key.str() + "@" + std::to_string(span.file) + ":" + std::to_string(span.line) + ":" + std::to_string(span.col)).second) continue;
      error(span, "E0302", "a map's key is " + std::string(kKeyKinds) + ": `" + key.str() + "` holds " + why,
            "a key is hashed and compared part by part; a Float, a function or a collection other than a List does not make one");
    }
    fresh = nullptr;
    // A struct made from a pattern that holds itself in every value: told once, at the pattern.
    // (One that only does so through a struct of the program was told there.)
    std::set<std::string> told;
    for (const std::string& name : made_structs_now) {
      std::set<std::string> visited = never_ending;
      const std::string& pattern = made_types.at(name).pattern;
      if (!struct_holds(name, name, visited) || !told.insert(pattern).second) continue;
      error(generic_structs.at(pattern)->span, "E0314", "the struct `" + name + "` holds a value of its own type in every value",
            "such a value would never end: put the inner one in an Option or a List");
    }
    made_structs_now.clear();
    // Supervisors must be declared actor types.
    for (const Item& item : program.items) {
      if (item.kind != Item::Kind::Actor) continue;
      for (const KeyValue& kv : item.actor->options) {
        if (kv.key == "supervisor" && kv.value->kind == Expr::Kind::Call && info.actors.count(kv.value->text) == 0) {
          error(kv.value->span, "E0701", "the supervisor `" + kv.value->text + "` is not a declared actor type");
        }
      }
    }
    info.globals.clear();
    for (const auto& [name, var] : scopes.front()) info.globals[name] = var.type;
  }
};

Checker::Checker() : impl_(std::make_unique<Impl>()) {}
Checker::~Checker() = default;

bool Checker::check(const ast::Program& program, std::vector<Diagnostic>& diagnostics) {
  // Work on a copy, so that a program with errors leaves no trace.
  Impl work = *impl_;
  std::vector<Diagnostic> found;
  work.diags = &found;
  work.silent = 0;
  work.run(program);
  const bool ok = !has_errors(found);
  for (Diagnostic& d : found) diagnostics.push_back(std::move(d));
  if (ok) {
    work.diags = nullptr;
    before_ = std::move(impl_);
    impl_ = std::make_unique<Impl>(std::move(work));
  }
  return ok;
}

void Checker::forget_last_variables() {
  if (!before_) return;
  impl_->scopes = before_->scopes;
  impl_->info.globals.clear();
  if (!impl_->scopes.empty()) {
    for (const auto& [name, var] : impl_->scopes.front()) impl_->info.globals[name] = var.type;
  }
}

void Checker::forget_last_program() {
  if (before_) impl_ = std::move(before_);
}

const ProgramInfo& Checker::info() const noexcept { return impl_->info; }

}  // namespace conforma
