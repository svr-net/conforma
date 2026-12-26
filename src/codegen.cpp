// Conforma - the native back end. See codegen.hpp.
//
// The generator walks the checked syntax tree, not the register IR: the tree
// still has the structure a C++ compiler optimises well (loops, conditions,
// expressions), and a list or a string is used in place instead of being
// copied from register to register.
//
// Rules the generated code keeps, so that it behaves as the interpreter does:
//
//   * operands are evaluated left to right. C++ leaves that order open for
//     function arguments and operators, so an operation with two or more
//     operands that can fail or have an effect is wrapped in a lambda that
//     names them in order (`ordered`);
//   * waiting quantum instructions are sent when a function returns, as the
//     interpreter's Return does. Only gate, reset, delay, barrier and channel
//     statements leave instructions waiting, so a function without any of
//     them (`quiet`) needs no check at all, provided it is entered with
//     nothing waiting: a function that has such statements sends what waits
//     before each call it makes (`ctx.settle_pending()`). The quantum machine
//     receives the same blocks in the same order either way;
//   * a qubit variable is released when its block ends and before a `return`,
//     in the order the lowering uses (by name inside a block, inner blocks first);
//   * a value that is changed where it is (`xs[i] = v`, `append(xs, v)`, `s.n += 1`)
//     is changed through a C++ reference to that very element: the index and key
//     expressions are evaluated first, left to right, then the new value, then
//     the bounds are checked and the element is written, as the interpreter's
//     Store does.
//
// Types: a struct is a C++ struct, an enum a struct around a std::variant of
// its variants, Option<T> a std::optional, Result<T, E> and Map<K, V> the
// templates of conforma/native.hpp. A field whose type holds its own struct
// or enum by value (a tree, a list cell) is kept behind a cf::Box.
#include "codegen.hpp"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include "conforma/quantum.hpp"
#include "fuse.hpp"

#include "math_levels.hpp"
#include "pack.hpp"

namespace conforma::codegen {

namespace {

using namespace ast;
using K = Type::Kind;

Type make(K kind) {
  Type t;
  t.kind = kind;
  return t;
}

/// A file an `extern` block names (a header, a C++ file), as an absolute path: taken from the
/// directory of the file that holds the block, as an import is.
std::string extern_path(const SourceSet& sources, const ExternDecl& decl, const std::string& path) {
  namespace fs = std::filesystem;
  fs::path where(path);
  if (where.is_relative()) {
    const std::size_t file = decl.span.file >= 0 ? static_cast<std::size_t>(decl.span.file) : sources.files.size();
    if (file < sources.files.size()) where = fs::path(sources.files[file].name).parent_path() / where;
    std::error_code ec;
    const fs::path absolute = fs::absolute(where, ec);
    if (!ec) where = absolute;
  }
  return where.lexically_normal().string();
}

/// The `extern` blocks of a program, each once, in the order they are written.
std::vector<const ExternDecl*> extern_blocks(const Program& program) {
  std::vector<const ExternDecl*> out;
  for (const Item& item : program.items) {
    if (item.kind != Item::Kind::Func || !item.func->external) continue;
    const ExternDecl* decl = item.func->external.get();
    if (std::find(out.begin(), out.end(), decl) == out.end()) out.push_back(decl);
  }
  return out;
}

bool affine(const Type& t) { return t.kind == K::Qubit || t.kind == K::QReg; }
bool numeric(const Type& t) { return t.kind == K::Int || t.kind == K::Float; }

/// A C++ string literal with exactly these bytes.
std::string quote(std::string_view text) {
  std::string out = "\"";
  for (const char raw : text) {
    const auto c = static_cast<unsigned char>(raw);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\t': out += "\\t"; break;
      case '\r': out += "\\r"; break;
      case '?': out += "\\?"; break;  // no trigraphs
      default:
        if (c < 0x20 || c >= 0x7f) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\%03o", static_cast<unsigned>(c));
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out + "\"";
}

std::string text_literal(std::string_view text) {
  return "std::string(" + quote(text) + ", " + std::to_string(text.size()) + ")";
}

std::string number(double v) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.17g", v);
  std::string out = buf;
  if (out.find_first_of(".en") == std::string::npos) out += ".0";
  return out;
}

std::string integer(std::int64_t v) {
  if (v == std::numeric_limits<std::int64_t>::min()) return "(INT64_C(-9223372036854775807) - 1)";
  return "INT64_C(" + std::to_string(v) + ")";
}

/// The C++ type of an integer of a fixed width; empty for every other type.
std::string fixed_ctype(K kind) {
  switch (kind) {
    case K::U8: return "std::uint8_t";
    case K::U16: return "std::uint16_t";
    case K::U32: return "std::uint32_t";
    case K::U64: return "std::uint64_t";
    case K::I8: return "std::int8_t";
    case K::I16: return "std::int16_t";
    case K::I32: return "std::int32_t";
    case K::U128: return "cf::uint128";
    case K::I128: return "cf::int128";
    default: return {};
  }
}

/// A constant of a fixed-width integer type.
std::string fixed_literal(const Type& t, bool negative, uint128 magnitude) {
  const std::string c = fixed_ctype(t.kind);
  if (t.wide()) {  // C++ has no literal of 128 bits: the high and the low 64 bits
    uint128 bits = magnitude;
    if (negative) bits = t.kind == K::I128 ? 0 - magnitude : 0;  // a U128 has no number below 0: only -0 is one
    const auto high = static_cast<std::uint64_t>(bits >> 64);
    const auto low = static_cast<std::uint64_t>(bits);
    const std::string value = high == 0 ? "static_cast<cf::uint128>(UINT64_C(" + std::to_string(low) + "))"
                                        : "((static_cast<cf::uint128>(UINT64_C(" + std::to_string(high) + ")) << 64) | UINT64_C(" +
                                              std::to_string(low) + "))";
    return t.kind == K::U128 ? value : "static_cast<cf::int128>(" + value + ")";
  }
  const auto small = static_cast<std::uint64_t>(magnitude);
  if (t.kind == K::U64) return "UINT64_C(" + std::to_string(negative ? 0 : small) + ")";
  if (negative) return "static_cast<" + c + ">(-INT64_C(" + std::to_string(small) + "))";
  return "static_cast<" + c + ">(INT64_C(" + std::to_string(small) + "))";
}

/// A name the checker made (`first<Int>`, `Pair<Int, String>`, `fn#2`) as part of a C++
/// name: letters and digits as they are, every other character as `_` and its two hex digits.
std::string spelled(const std::string& name) {
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  for (const char c : name) {
    const auto u = static_cast<unsigned char>(c);
    if ((u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z')) {
      out += c;
    } else {
      out += '_';
      out += kHex[u >> 4];
      out += kHex[u & 15];
    }
  }
  return out;
}

/// The C++ name of a struct or an enum. One made from a struct or an enum with type
/// parameters (`Pair<Int, String>`) is spelled out.
std::string type_name(const std::string& name) {
  return name.find_first_of("<$") == std::string::npos ? "T_" + name : "Tg_" + spelled(name);
}

/// The C++ name of what a variant holds. A variant's name is declared once in a program;
/// the variants of an enum made from one with type parameters carry the enum's types.
std::string variant_name(const std::string& owner, const std::string& variant) {
  const std::size_t types = owner.find('<');
  if (types == std::string::npos && variant.find('$') == std::string::npos) return "V_" + variant;
  return "Vg_" + spelled(variant + (types == std::string::npos ? std::string() : owner.substr(types)));
}

/// The C++ type that holds a value of the Conforma type `t`. The engine's own
/// types, and anything not known statically, are a boxed Value.
std::string ctype(const Type& t) {
  const auto part = [](const std::shared_ptr<Type>& p) { return p ? ctype(*p) : std::string("Value"); };
  switch (t.kind) {
    case K::Unit: return "cf::Unit";
    case K::Bool: return "bool";
    case K::Int: return "std::int64_t";
    case K::Float: return "double";
    case K::F32: return "float";
    case K::String: return "std::string";
    case K::Vec: return "std::vector<double>";
    case K::List:  // an Array<T, N> is a List of a length fixed before the program runs
      if (t.n >= 0) return "std::array<" + part(t.elem) + ", " + std::to_string(t.n) + ">";
      return "std::vector<" + part(t.elem) + ">";
    case K::Struct:
    case K::Enum: return type_name(t.name);
    case K::Option: return "cf::Option<" + part(t.elem) + ">";
    case K::Result: return "cf::Result<" + part(t.elem) + ", " + part(t.elem2) + ">";
    case K::Map: return "cf::Map<" + part(t.elem) + ", " + part(t.elem2) + ">";
    case K::Atomic: return "cf::Atomic<" + (t.elem ? ctype(*t.elem) : std::string("std::int64_t")) + ">";
    case K::Par:
      if (t.name == "ParMap") return "cf::ParMap<" + part(t.elem) + ", " + part(t.elem2) + ">";
      if (t.name == "ParSet") return "cf::ParSet<" + part(t.elem) + ">";
      if (!t.params.empty()) return "cf::ParIndex<" + part(t.elem) + ", " + part(t.elem2) + ", " + ctype(t.params[0]) + ">";
      return "cf::ParSetIndex<" + part(t.elem) + ", " + part(t.elem2) + ">";
    case K::Fn: {
      std::string out = "cf::Fn<" + (t.elem ? ctype(*t.elem) : std::string("cf::Unit")) + "(";
      for (std::size_t i = 0; i < t.params.size(); ++i) out += (i == 0 ? "" : ", ") + ctype(t.params[i]);
      return out + ")>";
    }
    default: {
      const std::string fixed = fixed_ctype(t.kind);
      return fixed.empty() ? "Value" : fixed;
    }
  }
}

/// A list held as a typed C++ container: a std::vector, or the std::array of an Array<T, N>.
bool is_vector(const std::string& c) { return c.rfind("std::vector<", 0) == 0 || c.rfind("std::array<", 0) == 0; }
bool is_scalar(const std::string& c) {
  return c == "bool" || c == "double" || c == "float" || c == "cf::Unit" || c.rfind("std::int", 0) == 0 || c.rfind("std::uint", 0) == 0 ||
         c == "cf::int128" || c == "cf::uint128";
}
/// Is some part of the value held as a boxed Value (so that reading it as a typed value can fail)?
bool has_boxed(const Type& t) {
  switch (t.kind) {
    case K::Unit:
    case K::Bool:
    case K::Int:
    case K::Float:
    case K::F32:
    case K::String:
    case K::Vec:
    case K::Struct:
    case K::Fn:
    case K::Atomic:
    case K::Par:
    case K::Enum: return false;
    case K::List:
    case K::Option: return !t.elem || has_boxed(*t.elem);
    case K::Result:
    case K::Map: return !t.elem || has_boxed(*t.elem) || !t.elem2 || has_boxed(*t.elem2);
    default: return !t.fixed();
  }
}

Type elem_of(const Type& t) {
  if (t.kind == K::Vec) return make(K::Float);
  assert(t.kind == K::List);  // every caller holds a list or a vector (the checker sees to it)
  return t.elem ? *t.elem : make(K::Any);
}

/// A C++ expression, and whether evaluating it can fail or have an effect
/// (then its place among the other operands can be observed). `stable`: the
/// expression names something that lives in a variable (the variable itself,
/// an item or a field of it), so a reference to it stays valid for the whole
/// statement; anything else is a value of its own, or a part of a temporary.
struct Code {
  std::string text;
  bool effect = false;
  bool stable = false;
};

/// The texts of `codes`, in order.
std::vector<std::string> texts_of(const std::vector<Code>& codes) {
  std::vector<std::string> out;
  for (const Code& c : codes) out.push_back(c.text);
  return out;
}

bool is_mutator(const std::string& fn) { return fn == "append" || fn == "pop" || fn == "clear" || fn == "erase"; }

/// The variable a place is in: `xs` for `xs[i].name`. Empty when the expression is not a place.
/// The C++ name of a user function. A function of a type (`Tally.note`) carries the
/// length of the type's name, so no two functions share a name.
std::string fn_name(const std::string& name) {
  // Made by the checker - from a function with type parameters or one that takes
  // functions (`first<Int>`, `Tally.pick<List<U8>>`, `keep<Int, fn#2>`), or from a `fn`
  // written in place (`fn#2`).
  // A function that is not known in every file carries its file (`area$2`).
  if (name.find_first_of("<#$") != std::string::npos) return "fg_" + spelled(name);
  const std::size_t dot = name.find('.');
  if (dot == std::string::npos) return "fn_" + name;
  return "fm_" + std::to_string(dot) + name.substr(0, dot) + "_" + name.substr(dot + 1);
}

std::string root_name(const Expr& e) {
  if (e.kind == Expr::Kind::Ident) return e.text;
  if ((e.kind == Expr::Kind::Index || e.kind == Expr::Kind::Field) && !e.args.empty()) return root_name(*e.args[0]);
  return {};
}

/// The variables a block assigns to or changes in place.
void written_roots(const Block& block, std::set<std::string>& out);

void written_roots(const Stmt& s, std::set<std::string>& out) {
  if (s.kind == Stmt::Kind::Assign) out.insert(s.target ? root_name(*s.target) : s.name);
  if (s.value && s.value->kind == Expr::Kind::Call && is_mutator(s.value->text) && !s.value->args.empty()) {
    out.insert(root_name(*s.value->args[0]));
  }
  // A call that takes an argument `inout` changes that variable (the call is the statement's whole value, or under its `try`).
  const Expr* call = s.value.get();
  if (call != nullptr && call->kind == Expr::Kind::Try && !call->args.empty()) call = call->args[0].get();
  if (call != nullptr && call->kind == Expr::Kind::Call) {
    for (const ExprPtr& a : call->args) {
      if (a->kind == Expr::Kind::InOut && !a->args.empty()) out.insert(root_name(*a->args[0]));
    }
  }
  if (s.body) written_roots(*s.body, out);
  if (s.orelse) written_roots(*s.orelse, out);
  for (const MatchArm& arm : s.arms) {
    if (arm.body) written_roots(*arm.body, out);
  }
}

void written_roots(const Block& block, std::set<std::string>& out) {
  for (const auto& s : block.stmts) written_roots(*s, out);
}

/// Whether a case of these has a condition (`Circle(r) if r > 1.0 => ...`).
bool has_guard(const std::vector<MatchArm>& arms) {
  for (const MatchArm& arm : arms) {
    if (arm.guard) return true;
  }
  return false;
}

/// Does a statement of this block leave quantum instructions waiting to be sent?
bool appends(const Block& block);

bool appends(const Stmt& s) {
  switch (s.kind) {
    case Stmt::Kind::Gate:
    case Stmt::Kind::Reset:
    case Stmt::Kind::Delay:
    case Stmt::Kind::Barrier:
    case Stmt::Kind::Channel: return true;
    default: break;
  }
  for (const MatchArm& arm : s.arms) {
    if (arm.body && appends(*arm.body)) return true;
  }
  return (s.body && appends(*s.body)) || (s.orelse && appends(*s.orelse));
}

bool appends(const Block& block) {
  for (const auto& s : block.stmts) {
    if (appends(*s)) return true;
  }
  return false;
}

class Generator {
 public:
  Generator(const Program& program, const ProgramInfo& info, bool library) : program_(program), info_(info), library_(library) {}

  std::string run(const SourceSet& sources) {
    out_ += "// Generated by `conforma build` from " + (sources.files.empty() ? std::string("a program") : sources.files[0].name) +
            ". Do not edit.\n";
    std::set<std::string> included;  // each header once
    for (const char* header : {"<cmath>", "<cstdint>", "<memory>", "<optional>", "<stdexcept>", "<string>", "<string_view>", "<variant>",
                               "<vector>"}) {
      out_ += "#include " + std::string(header) + "\n";
      included.insert(header);
    }
    out_ += "\n";
    // The headers of the functions written in C++, before the runtime's: they see only C++.
    const std::size_t standard = included.size();
    for (const ExternDecl* decl : extern_blocks(program_)) {
      const bool system = decl->header.front() == '<';
      const std::string text = system ? decl->header : "\"" + extern_path(sources, *decl, decl->header) + "\"";
      if (included.insert(text).second) out_ += "#include " + text + "\n";
    }
    if (included.size() > standard) out_ += "\n";
    out_ += "#include \"conforma/native.hpp\"\n\n";
    out_ += "namespace cf = conforma::native;\nusing conforma::Span;\nusing Value = conforma::RuntimeValue;\n\n";
    types();
    out_ += "namespace {\n\n";
    constant_lists();

    for (const Item& item : program_.items) {
      if (item.kind == Item::Kind::Func) line(signature(*item.func, info_.funcs.at(item.func->name), fn_name(item.func->name), true) + ";");
    }
    out_ += "\n";
    for (const Item& item : program_.items) {
      if (item.kind != Item::Kind::Func) continue;
      actor_ = nullptr;
      if (item.func->external) {
        external(*item.func, info_.funcs.at(item.func->name), fn_name(item.func->name));
      } else {
        function(*item.func, info_.funcs.at(item.func->name), fn_name(item.func->name), Body::Def);
      }
      out_ += "\n";
    }
    std::vector<const ActorDecl*> actors;
    for (const Item& item : program_.items) {
      if (item.kind != Item::Kind::Actor) continue;
      actor(*item.actor);
      actors.push_back(item.actor.get());
      out_ += "\n";
    }
    main_function();
    out_ += "\n// The program as the runtime starts it: its declarations, the parts of the runtime it uses, its actors, its first\n"
            "// statements, and the lines an error of the run can point at.\n";
    out_ += "void conforma_program(cf::Program& program) {\n";
    std::vector<Span> places;
    const std::string declarations = pack_declarations(program_, &places);
    for (const Span& s : places) lines_[s.file].insert(s.line);
    if (!declarations.empty()) {
      out_ += "  program.declarations = std::string_view(" + quote(declarations) + ", " + std::to_string(declarations.size()) + ");\n";
    }
    const std::string parts = parts_used();
    if (!parts.empty()) out_ += "  program.parts = {" + parts + "};\n";
    source_lines(sources);
    for (const ActorDecl* decl : actors) {
      const std::string& name = decl->name;
      // The fields as the actor's stored state names them, with the hash of each shape.
      std::string fields;
      for (const StateField& field : state_fields(*decl, info_)) {
        fields += std::string(fields.empty() ? "" : ", ") + "conforma::StateField{" + quote(field.name) + ", " +
                  quote(field.type) + ", " + std::to_string(field.shape) + "ull}";
      }
      out_ += "  program.actors.push_back(cf::ActorEntry{" + quote(name) +
              ", [] { return std::unique_ptr<cf::NativeActor>(new Actor_" + name + "()); }, {" + fields + "}});\n";
    }
    out_ += "  program.main = &program_main;\n}\n";
    out_ += "\n}  // namespace\n";
    if (library_) exports();
    if (!library_) {
      out_ += "\nint main(int argc, char** argv) {\n  cf::Program program;\n  conforma_program(program);\n  return cf::run(program, argc, argv);\n}\n";
    }
    return std::move(out_);
  }

 private:
  enum class Body { Main, Def, Handler, Init };

  struct Local {
    std::string cpp;
    Type type;
    bool is_affine = false;
    bool owned = false;  ///< released when its block ends
    bool fixed = true;   ///< never assigned: `let`, a parameter, a loop variable
    const Stmt* decl = nullptr;  ///< the `let` or `var` that declared it: see plan_moves
  };

  void line(const std::string& text) { out_ += std::string(static_cast<std::size_t>(indent_) * 2, ' ') + text + "\n"; }

  /// A place in the source, as the generated code hands it to the runtime: its line goes with the program.
  std::string span(Span s) {
    lines_[s.file].insert(s.line);
    return "Span{" + std::to_string(s.line) + ", " + std::to_string(s.col) + ", " + std::to_string(s.len) +
           (s.file != 0 ? ", " + std::to_string(s.file) : std::string()) + "}";
  }

  /// A call of one of the runtime's built-ins by its name.
  std::string built_in(const std::string& fn, const std::string& args, const std::string& at) {
    built_ins_.insert(fn);
    return "ctx.builtin(" + quote(fn) + ", " + args + ", " + at + ")";
  }

  /// The parts of the runtime (native.hpp) that this program's declarations and calls reach.
  std::string parts_used() const {
    std::set<std::string> used;
    for (const Item& item : program_.items) {
      if (item.kind == Item::Kind::Space) used.insert("spaces");
      const bool quantum = item.kind == Item::Kind::Gate || item.kind == Item::Kind::Defcal ||
                           (item.kind == Item::Kind::Config && item.config->section == "quantum");
      if (quantum) used.insert("qubits");
    }
    if (qubits_) used.insert("qubits");
    for (const std::string& fn : built_ins_) {
      if (fn.rfind("ga_", 0) == 0) used.insert("algebra");
      if (fn.rfind("grammar_", 0) == 0) used.insert("grammars");
      if (fn.rfind("links_", 0) == 0) used.insert("links");
    }
    std::string out;
    for (const std::string& part : used) out += std::string(out.empty() ? "" : ", ") + "&cf::" + part;
    return out;
  }

  /// The text of each file and library module that a place of the program lies in: the lines the places are on, the
  /// others left empty, so that every line keeps its number.
  void source_lines(const SourceSet& sources) {
    for (const auto& [file, wanted] : lines_) {
      std::string_view name = "<program>";
      std::string_view text;
      if (file >= kLibraryFile) {
        const LibraryModule& module = library_modules().at(static_cast<std::size_t>(file - kLibraryFile));
        name = module.name;
        text = module.text;
      } else if (static_cast<std::size_t>(file) < sources.files.size()) {
        name = sources.files[static_cast<std::size_t>(file)].name;
        text = sources.files[static_cast<std::size_t>(file)].text;
      }
      out_ += "  program.sources.push_back(cf::SourceText{" + std::to_string(file) + ", " + quote(name) + ",";
      std::string skipped;  // the ends of the lines before a wanted one, which stand empty
      int number = 1;
      for (std::size_t at = 0; at < text.size() && number <= *wanted.rbegin(); ++number) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        if (wanted.count(number) != 0) out_ += "\n      " + quote(std::exchange(skipped, {}) + std::string(text.substr(at, end - at)));
        skipped += '\n';
        at = end + 1;
      }
      out_ += " \"\"});\n";
    }
  }

  /// The list constants, each a vector of its own, declared before the functions (one that
  /// another names first) and built once, when the program starts (see build_constant_lists).
  void constant_lists() {
    std::set<std::string> started;
    const auto write = [&](const auto& self, const std::string& name) -> void {
      if (!started.insert(name).second) return;
      std::set<std::string> named;
      names_in(*info_.consts.at(name).init, named);
      for (const std::string& other : named) {
        if (list_constant(other)) self(self, other);
      }
      const std::string cpp = "k" + std::to_string(constant_lists_.size()) + "_" + cpp_safe(name);
      line(ctype(info_.consts.at(name).type) + " " + cpp + ";");
      constant_lists_[name] = cpp;
      constant_order_.push_back(name);
    };
    for (const auto& entry : info_.consts) {
      if (list_constant(entry.first)) write(write, entry.first);
    }
    if (!constant_lists_.empty()) out_ += "\n";
  }

  /// The start of the program builds each list constant, before the first statement: an
  /// error in one (a division by zero) is reported there, as the interpreter reports it.
  void build_constant_lists() {
    for (const std::string& name : constant_order_) {
      const ProgramInfo::ConstInfo& c = info_.consts.at(name);
      line(constant_lists_.at(name) + " = " + as(*c.init, c.type).text + ";");
    }
  }

  /// A constant that is a list (or a Vec) or a map: built once, not written out where it is named.
  bool list_constant(const std::string& name) const {
    const auto found = info_.consts.find(name);
    if (found == info_.consts.end() || found->second.init == nullptr) return false;
    const K kind = found->second.type.kind;
    return kind == K::List || kind == K::Vec || kind == K::Map;
  }

  /// A name as a C++ identifier: letters, digits and `_`, every other byte `_`.
  static std::string cpp_safe(const std::string& name) {
    std::string out;
    for (const char c : name) out += std::isalnum(static_cast<unsigned char>(c)) != 0 ? c : '_';
    return out;
  }

  Type type_of(const Expr& e) const {
    const auto it = info_.expr_types.find(&e);
    return it != info_.expr_types.end() ? it->second : Type{};
  }

  const Local* lookup(const std::string& name) const {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
      const auto found = it->find(name);
      if (found != it->end()) return &found->second;
    }
    return nullptr;
  }

  /// A C++ name for a new variable `name`. No two variables of one function
  /// share one, so an inner `let x = x + 1;` reads the outer x.
  /// The C++ name of a variable the first time a function declares it. A variable the
  /// checker made (what travels with a function handed in: `f#0`) is no name a program can
  /// write, and gets a prefix of its own.
  static std::string first_name(const std::string& name) {
    const std::size_t mark = name.find('#');
    if (mark == std::string::npos) return "v_" + name;
    return "h_" + name.substr(0, mark) + "_" + name.substr(mark + 1);
  }
  std::string fresh(const std::string& name) {
    const int n = ++used_[name];
    return n == 1 ? first_name(name) : "v" + std::to_string(n) + "_" + name;
  }

  std::string temp(const char* stem) { return std::string(stem) + std::to_string(++temps_); }

  /// What `fn` writes, as text instead of into the output.
  std::string capture(const std::function<void()>& fn) {
    std::string saved = std::move(out_);
    out_.clear();
    fn();
    std::string text = std::move(out_);
    out_ = std::move(saved);
    return text;
  }

  // --- the program's structs and enums --------------------------------------------------------
  const std::vector<std::pair<std::string, Type>>* struct_fields(const std::string& name) const {
    const auto st = info_.structs.find(name);
    return st != info_.structs.end() ? &st->second.fields : nullptr;
  }

  /// Does a value of type `t` hold a value of the struct or enum `target` inside itself
  /// (not behind a list or a map, which can be empty)?
  bool reaches(const Type& t, const std::string& target, std::set<std::string>& seen) const {
    switch (t.kind) {
      case K::Struct:
      case K::Enum: {
        if (t.name == target) return true;
        if (!seen.insert(t.name).second) return false;
        if (const auto* fields = struct_fields(t.name)) {
          for (const auto& [field, type] : *fields) {
            if (reaches(type, target, seen)) return true;
          }
        } else if (const auto en = info_.enums.find(t.name); en != info_.enums.end()) {
          for (const VariantInfo& v : en->second.variants) {
            for (const Type& type : v.fields) {
              if (reaches(type, target, seen)) return true;
            }
          }
        }
        return false;
      }
      case K::Option:
      case K::Result: return (t.elem && reaches(*t.elem, target, seen)) || (t.elem2 && reaches(*t.elem2, target, seen));
      default: return false;
    }
  }

  /// Can a value of type `t` be a map's key: is it made of integers, Strings and Bools all the
  /// way down? (The checker lets no other key through; a struct or an enum that can be one
  /// gets a `cf_key_hash`.)
  bool keyable(const Type& t, std::set<std::string>& seen) const {
    if (t.integral() || t.kind == K::String || t.kind == K::Bool) return true;
    switch (t.kind) {
      case K::List:
      case K::Option: return t.elem && keyable(*t.elem, seen);
      case K::Result: return t.elem && t.elem2 && keyable(*t.elem, seen) && keyable(*t.elem2, seen);
      case K::Struct:
      case K::Enum: {
        if (!seen.insert(t.name).second) return true;
        if (const auto* fields = struct_fields(t.name)) {
          for (const auto& [field, type] : *fields) {
            if (!keyable(type, seen)) return false;
          }
          return true;
        }
        const auto en = info_.enums.find(t.name);
        if (en == info_.enums.end()) return false;
        for (const VariantInfo& v : en->second.variants) {
          for (const Type& type : v.fields) {
            if (!keyable(type, seen)) return false;
          }
        }
        return true;
      }
      default: return false;
    }
  }

  /// Can values of `t` be the key of an order of a ParMap, a ParSet or an index (the checker's
  /// orderable)? A struct or an enum that can be one gets a `cf_order_key`.
  bool orderable(const Type& t, std::set<std::string>& seen) const {
    if (t.integral() || t.floating() || t.kind == K::String || t.kind == K::Bool || t.kind == K::Vec) return true;
    switch (t.kind) {
      case K::List:
      case K::Option: return t.elem && orderable(*t.elem, seen);
      case K::Result: return t.elem && t.elem2 && (t.elem->kind == K::Unit || orderable(*t.elem, seen)) && orderable(*t.elem2, seen);
      case K::Struct:
      case K::Enum: {
        if (!seen.insert(t.name).second) return true;
        if (const auto* fields = struct_fields(t.name)) {
          for (const auto& [field, type] : *fields) {
            if (!orderable(type, seen)) return false;
          }
          return true;
        }
        const auto en = info_.enums.find(t.name);
        if (en == info_.enums.end()) return false;
        for (const VariantInfo& v : en->second.variants) {
          for (const Type& type : v.fields) {
            if (!orderable(type, seen)) return false;
          }
        }
        return true;
      }
      default: return false;
    }
  }
  /// Is the struct `name` a point: 1 to 16 numbers (integers of at most 64 bits, Floats, F32s)?
  /// It gets a `cf_z_words`.
  bool point_struct(const std::string& name) const {
    const auto* fields = struct_fields(name);
    if (fields == nullptr || fields->empty() || fields->size() > 16) return false;
    for (const auto& [field, type] : *fields) {
      if (!((type.integral() && !type.wide()) || type.floating())) return false;
    }
    return true;
  }

  static void referenced(const Type& t, std::vector<std::string>& out) {
    if (t.kind == K::Struct || t.kind == K::Enum) out.push_back(t.name);
    if (t.elem) referenced(*t.elem, out);
    if (t.elem2) referenced(*t.elem2, out);
  }

  bool field_boxed(const std::string& owner, const std::string& field) const {
    const auto* fields = struct_fields(owner);
    if (fields == nullptr) return false;
    const auto at = std::find_if(fields->begin(), fields->end(), [&field](const auto& f) { return f.first == field; });
    return at != fields->end() && boxed_.count(owner + "." + std::to_string(at - fields->begin())) != 0;
  }

  std::string member_type(const Type& t, const std::string& key) const {
    return boxed_.count(key) != 0 ? "cf::Box<" + ctype(t) + ">" : ctype(t);
  }

  static std::string names_list(const std::vector<std::string>& names) {
    std::string out = "{";
    for (std::size_t i = 0; i < names.size(); ++i) out += (i == 0 ? "" : ", ") + quote(names[i]);
    return out + "}";
  }

  /// The C++ types of the program's structs and enums, and how each one is boxed.
  void types() {
    std::vector<std::string> names;
    for (const auto& [name, st] : info_.structs) names.push_back(name);
    for (const auto& [name, en] : info_.enums) names.push_back(name);
    if (names.empty()) return;

    // A member whose type holds its owner by value is kept behind a pointer.
    for (const auto& [name, st] : info_.structs) {
      for (std::size_t i = 0; i < st.fields.size(); ++i) {
        std::set<std::string> seen;
        if (reaches(st.fields[i].second, name, seen)) boxed_.insert(name + "." + std::to_string(i));
      }
    }
    for (const auto& [name, en] : info_.enums) {
      for (const VariantInfo& v : en.variants) {
        for (std::size_t i = 0; i < v.fields.size(); ++i) {
          std::set<std::string> seen;
          if (reaches(v.fields[i], name, seen)) boxed_.insert(name + "." + v.name + "." + std::to_string(i));
        }
      }
    }

    // Definition order: what a type holds directly comes before it.
    std::vector<std::string> order;
    std::set<std::string> done;
    const auto visit = [&](const auto& self, const std::string& name) -> void {
      if (!done.insert(name).second) return;
      std::vector<std::string> needs;
      if (const auto* fields = struct_fields(name)) {
        for (std::size_t i = 0; i < fields->size(); ++i) {
          if (boxed_.count(name + "." + std::to_string(i)) == 0) referenced((*fields)[i].second, needs);
        }
      } else if (const auto en = info_.enums.find(name); en != info_.enums.end()) {
        for (const VariantInfo& v : en->second.variants) {
          for (std::size_t i = 0; i < v.fields.size(); ++i) {
            if (boxed_.count(name + "." + v.name + "." + std::to_string(i)) == 0) referenced(v.fields[i], needs);
          }
        }
      }
      for (const std::string& other : needs) self(self, other);
      order.push_back(name);
    };
    for (const std::string& name : names) visit(visit, name);

    out_ += "namespace {\n\n";
    for (const std::string& name : order) line("struct " + type_name(name) + ";");
    out_ += "\n";
    for (const std::string& name : order) {
      const std::string self = type_name(name);
      std::string alternatives;
      if (const auto en = info_.enums.find(name); en != info_.enums.end()) {
        // What each variant holds is a type of its own, complete before the enum that
        // lists it (a variant's name is declared once in a program).
        for (const VariantInfo& v : en->second.variants) {
          const std::string held = variant_name(name, v.name);
          line("struct " + held + " {");
          ++indent_;
          for (std::size_t i = 0; i < v.fields.size(); ++i) {
            line(member_type(v.fields[i], name + "." + v.name + "." + std::to_string(i)) + " p" + std::to_string(i) + "{};");
          }
          line("friend bool operator==(const " + held + "&, const " + held + "&) = default;");
          --indent_;
          line("};");
          alternatives += (alternatives.empty() ? "" : ", ") + held;
        }
      }
      line("struct " + self + " {");
      ++indent_;
      if (const auto* fields = struct_fields(name)) {
        for (std::size_t i = 0; i < fields->size(); ++i) {
          line(member_type((*fields)[i].second, name + "." + std::to_string(i)) + " f_" + (*fields)[i].first + "{};");
        }
      } else {
        line("std::variant<" + alternatives + "> v;");
      }
      line("friend bool operator==(const " + self + "&, const " + self + "&) = default;");
      --indent_;
      line("};");
      out_ += "\n";
    }
    // The hash of a struct or an enum that can be a map's key: of its parts, one after another.
    std::vector<std::string> keys;
    for (const std::string& name : order) {
      Type t;
      t.kind = struct_fields(name) != nullptr ? K::Struct : K::Enum;
      t.name = name;
      std::set<std::string> seen;
      if (keyable(t, seen)) keys.push_back(name);
    }
    for (const std::string& name : keys) line("[[maybe_unused]] inline std::size_t cf_key_hash(const " + type_name(name) + "& x);");
    if (!keys.empty()) out_ += "\n";
    for (const std::string& name : keys) {
      line("[[maybe_unused]] inline std::size_t cf_key_hash(const " + type_name(name) + "& x) {");
      ++indent_;
      if (const auto* fields = struct_fields(name)) {
        line("std::size_t h = 0;");
        for (const auto& [field, type] : *fields) line("h = conforma::hash_join(h, cf::key_hash(x.f_" + field + "));");
      } else {
        const EnumInfo& en = info_.enums.at(name);
        line("std::size_t h = conforma::hash_join(0, x.v.index());");
        for (std::size_t tag = 0; tag < en.variants.size(); ++tag) {
          const VariantInfo& v = en.variants[tag];
          if (v.fields.empty()) continue;
          line("if (const auto* a = std::get_if<" + std::to_string(tag) + ">(&x.v)) {");
          for (std::size_t i = 0; i < v.fields.size(); ++i) {
            line("  h = conforma::hash_join(h, cf::key_hash(a->p" + std::to_string(i) + "));");
          }
          line("}");
        }
      }
      line("return h;");
      --indent_;
      line("}");
    }
    if (!keys.empty()) out_ += "\n";
    // The key of a struct or an enum in an order of a ParMap, a ParSet or an index: the bytes
    // of its parts one after another (an enum's variant first), as the interpreter writes them
    // (par::order_key); the coordinates of a point struct, one word each (par::z_words).
    std::vector<std::string> ordered_types;
    std::vector<std::string> points;
    for (const std::string& name : order) {
      Type t;
      t.kind = struct_fields(name) != nullptr ? K::Struct : K::Enum;
      t.name = name;
      std::set<std::string> seen;
      if (orderable(t, seen)) ordered_types.push_back(name);
      if (point_struct(name)) points.push_back(name);
    }
    for (const std::string& name : ordered_types) {
      line("[[maybe_unused]] inline void cf_order_key(std::string& out, const " + type_name(name) + "& x);");
    }
    for (const std::string& name : ordered_types) {
      line("[[maybe_unused]] inline void cf_order_key(std::string& out, const " + type_name(name) + "& x) {");
      ++indent_;
      if (const auto* fields = struct_fields(name)) {
        if (fields->empty()) line("(void)out; (void)x;");
        for (const auto& [field, type] : *fields) line("cf::order_key(out, x.f_" + field + ");");
      } else {
        const EnumInfo& en = info_.enums.at(name);
        line("out.push_back(static_cast<char>(x.v.index()));");
        for (std::size_t tag = 0; tag < en.variants.size(); ++tag) {
          const VariantInfo& v = en.variants[tag];
          if (v.fields.empty()) continue;
          line("if (const auto* a = std::get_if<" + std::to_string(tag) + ">(&x.v)) {");
          for (std::size_t i = 0; i < v.fields.size(); ++i) line("  cf::order_key(out, a->p" + std::to_string(i) + ");");
          line("}");
        }
      }
      --indent_;
      line("}");
    }
    for (const std::string& name : points) {
      line("[[maybe_unused]] inline void cf_z_words(std::vector<std::uint64_t>& out, const " + type_name(name) + "& x) {");
      for (const auto& [field, type] : *struct_fields(name)) line("  cf::z_words(out, x.f_" + field + ");");
      line("}");
    }
    if (!ordered_types.empty() || !points.empty()) out_ += "\n";
    out_ += "}  // namespace\n\n";

    // Boxing: the form a value has in a message, in an actor's snapshot and for `print`.
    out_ += "namespace conforma::native {\n\n";
    for (const std::string& name : order) {
      const std::string self = type_name(name);
      line("template <>");
      line("struct Boxer<" + self + "> {");
      line("  static const std::shared_ptr<const RecordType>& type();");
      line("  static RuntimeValue box(const " + self + "& x);");
      line("  static " + self + " unbox(const RuntimeValue& v);");
      line("};");
    }
    out_ += "\n";
    for (const std::string& name : order) {
      const std::string self = type_name(name);
      const std::string boxer = "Boxer<" + self + ">";
      const auto* fields = struct_fields(name);
      std::vector<std::string> shown;
      if (fields != nullptr) {
        for (const auto& [field, type] : *fields) shown.push_back(field);
      } else {
        for (const VariantInfo& v : info_.enums.at(name).variants) shown.push_back(v.name);
      }
      line("inline const std::shared_ptr<const RecordType>& " + boxer + "::type() {");
      line("  static const std::shared_ptr<const RecordType> t = record_type(" + quote(name) + ", " + (fields != nullptr ? "false" : "true") +
           ", " + names_list(shown) + ");");
      line("  return t;");
      line("}");
      line("inline RuntimeValue " + boxer + "::box(const " + self + "& x) {");
      ++indent_;
      line("RecordV r;");
      line("r.type = type();");
      if (fields != nullptr) {
        for (std::size_t i = 0; i < fields->size(); ++i) {
          const bool boxed = boxed_.count(name + "." + std::to_string(i)) != 0;
          line("r.fields.push_back(cf::box(" + std::string(boxed ? "*" : "") + "x.f_" + (*fields)[i].first + "));");
        }
      } else {
        const EnumInfo& en = info_.enums.at(name);
        line("r.tag = static_cast<std::uint32_t>(x.v.index());");
        for (std::size_t tag = 0; tag < en.variants.size(); ++tag) {
          const VariantInfo& v = en.variants[tag];
          if (v.fields.empty()) continue;
          line("if (const auto* a = std::get_if<" + std::to_string(tag) + ">(&x.v)) {");
          for (std::size_t i = 0; i < v.fields.size(); ++i) {
            const bool boxed = boxed_.count(name + "." + v.name + "." + std::to_string(i)) != 0;
            line("  r.fields.push_back(cf::box(" + std::string(boxed ? "*" : "") + "a->p" + std::to_string(i) + "));");
          }
          line("}");
        }
      }
      line("return r;");
      --indent_;
      line("}");
      line("inline " + self + " " + boxer + "::unbox(const RuntimeValue& v) {");
      ++indent_;
      if (fields != nullptr) {
        line("const RecordV& r = as_record(v, " + std::to_string(fields->size()) + ");");
        std::string parts;
        for (std::size_t i = 0; i < fields->size(); ++i) {
          parts += (i == 0 ? "" : ", ") + ("cf::unbox<" + ctype((*fields)[i].second) + ">(r.fields[" + std::to_string(i) + "])");
        }
        line("return " + self + "{" + parts + "};");
      } else {
        const EnumInfo& en = info_.enums.at(name);
        line("const RecordV& r = as_record(v, 0);");
        for (std::size_t tag = 0; tag < en.variants.size(); ++tag) {
          const VariantInfo& v = en.variants[tag];
          std::string parts;
          for (std::size_t i = 0; i < v.fields.size(); ++i) {
            parts += (i == 0 ? "" : ", ") + ("cf::unbox<" + ctype(v.fields[i]) + ">(as_record(v, " + std::to_string(v.fields.size()) + ").fields[" +
                                             std::to_string(i) + "])");
          }
          line("if (r.tag == " + std::to_string(tag) + ") return " + self + "{" + variant_name(name, v.name) + "{" + parts + "}};");
        }
        line("throw std::runtime_error(" + quote("this value is not a variant of `" + plain_name(name) + "`") + ");");
      }
      --indent_;
      line("}");
    }
    out_ += "\n}  // namespace conforma::native\n\n";
  }

  void bind(const std::string& name, std::string cpp, const Type& type, bool owned, bool fixed) {
    Local local;
    local.cpp = std::move(cpp);
    local.type = type;
    local.is_affine = affine(type);
    local.owned = owned;
    local.fixed = fixed;
    scopes_.back()[name] = std::move(local);
  }

  void release_scope(const std::map<std::string, Local>& scope, Span at) {
    for (const auto& [name, local] : scope) {
      if (local.is_affine && local.owned) line("ctx.qrelease(" + local.cpp + ", " + span(at) + ");");
    }
  }

  void release_all() {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) release_scope(*it, Span{});
  }

  bool holds_qubits() const {
    for (const auto& scope : scopes_) {
      for (const auto& [name, local] : scope) {
        if (local.is_affine && local.owned) return true;
      }
    }
    return false;
  }

  // --- conversions ----------------------------------------------------------------------
  Code convert(Code code, const Type& have, const Type& want, Span at) {
    const std::string from = ctype(have);
    const std::string to = ctype(want);
    if (from == to) return code;
    if (from == "Value") return {"cf::from<" + to + ">(" + code.text + ", " + span(at) + ")", true};
    if (to == "Value") return {"cf::box(" + code.text + ")", code.effect};
    return {"cf::conv<" + to + ">(" + code.text + ")", code.effect || has_boxed(have)};
  }

  /// The expression as a value of type `want`.
  Code as(const Expr& e, const Type& want) { return convert(gen(e), type_of(e), want, e.span); }
  Code boxed(const Expr& e) { return as(e, make(K::Any)); }

  /// The arguments of a built-in, boxed: a `{...}` list, made where the call stands and read there (Ctx::builtin_of).
  static std::string builtin_args(const std::vector<std::string>& boxes) { return "{" + join(boxes) + "}"; }

  /// One operation on these operands. When two or more of them can fail or
  /// have an effect, they are evaluated into names first, left to right.
  std::string ordered(const std::vector<Code>& operands, const std::string& result,
                      const std::function<std::string(const std::vector<std::string>&)>& combine) {
    std::size_t effects = 0;
    for (const Code& c : operands) effects += c.effect ? 1 : 0;
    std::vector<std::string> texts;
    if (effects < 2) {
      for (const Code& c : operands) texts.push_back(c.text);
      return combine(texts);
    }
    std::string out = "([&]() -> " + result + " { ";
    for (const Code& c : operands) {
      if (c.effect) {
        // A reference only to what lives in a variable; anything else is held by value
        // (an item of a list a call returned would not outlive this line).
        const std::string name = temp("o");
        out += std::string(c.stable ? "auto&& " : "auto ") + name + " = " + c.text + "; ";
        texts.push_back(name);
      } else {
        texts.push_back(c.text);
      }
    }
    out += (result == "void" ? "" : "return ") + combine(texts) + "; })()";
    return out;
  }

  static std::string join(const std::vector<std::string>& parts, std::size_t first = 0) {
    std::string out;
    for (std::size_t i = first; i < parts.size(); ++i) out += (i == first ? "" : ", ") + parts[i];
    return out;
  }

  static bool any_effect(const std::vector<Code>& codes) {
    for (const Code& c : codes) {
      if (c.effect) return true;
    }
    return false;
  }

  // --- expressions ------------------------------------------------------------------------
  /// The name of a function, or a `fn`, where a value is used: a callable that holds a copy
  /// of each variable taken along and hands them to the function after the arguments.
  Code make_fn(const Expr& e, const ProgramInfo::FnMake& made) {
    const FuncSig& sig = info_.funcs.at(made.target);
    const std::size_t takes = sig.params.size() - made.taken.size();
    std::string type = "cf::Fn<" + ctype(sig.ret) + "(";
    std::string params = "cf::Ctx& ctx";
    std::string args = "ctx";
    for (std::size_t i = 0; i < takes; ++i) {
      const std::string c = ctype(sig.params[i].second);
      type += (i == 0 ? "" : ", ") + c;
      params += ", const " + c + "& a" + std::to_string(i);
      args += ", a" + std::to_string(i);
    }
    type += ")>";
    std::string held;
    for (std::size_t k = 0; k < made.taken.size(); ++k) {
      const std::string& name = made.taken[k];
      const Local* local = lookup(name);
      const std::string from = local != nullptr ? local->cpp : "s_" + name;  // a variable, or the actor's own state
      held += (k == 0 ? "" : ", ") + ("c" + std::to_string(k)) + " = " + from;
      args += ", c" + std::to_string(k);
    }
    (void)e;
    return {type + "([" + held + "](" + params + ") -> " + ctype(sig.ret) + " { return " + fn_name(made.target) + "(" + args + "); })", false};
  }

  // --- fused math kernels -----------------------------------------------------------------
  /// A call of `e.text` that names a built-in: no function, actor, struct or variant of the program.
  bool names_builtin(const Expr& e) const {
    const std::string& fn = e.text;
    return info_.funcs.count(fn) == 0 && info_.actors.count(fn) == 0 && info_.structs.count(fn) == 0 &&
           info_.variants.count(fn) == 0 && info_.patterns.count(fn) == 0;
  }

  /// Arithmetic on vectors, dot, norm, matvec, dots and distances as one kernel (src/fuse.hpp).
  bool fused(const Expr& e, Code& out) {
    if (e.kind != Expr::Kind::Binary && e.kind != Expr::Kind::Unary && e.kind != Expr::Kind::Call) return false;
    fuse::Plan plan;
    const fuse::TypeOf type_fn = [this](const Expr& x) { return type_of(x); };
    const fuse::Builtin builtin_fn = [this](const Expr& x) { return x.kind == Expr::Kind::Call && names_builtin(x); };
    if (!fuse::plan(e, type_fn, builtin_fn, plan)) return false;
    // The leaves, in the order the program has them, each as the kernel reads it.
    std::vector<Code> leaves;
    for (std::size_t j = 0; j < plan.exprs.size(); ++j) {
      const Expr& leaf = *plan.exprs[j];
      switch (plan.kernel.leaves[j]) {
        case fuse::Leaf::Scalar: leaves.push_back(as(leaf, make(K::Float))); break;
        case fuse::Leaf::Vector: leaves.push_back(as(leaf, make(K::Vec))); break;
        case fuse::Leaf::Rows:
        case fuse::Leaf::Cols: {  // a list of rows, each a Vec
          Type rows = make(K::List);
          rows.elem = std::make_shared<Type>(make(K::Vec));
          leaves.push_back(as(leaf, rows));
          break;
        }
      }
    }
    out = kernel(plan.kernel, leaves);
    return true;
  }

  /// `x op y` on a Vec and a Vec or a number (a compound assignment `v += w`): a kernel of two leaves.
  Code vector_operate(const std::string& op, const Code& x, const Type& a, const Code& y, const Type& b, Span at) {
    fuse::Kernel k;
    k.name = op;
    k.span = at;
    k.shape = CONFORMA_MATH_MAP;
    k.gives = fuse::Gives::Vec;
    const bool xv = a.kind == K::Vec;
    const bool yv = b.kind == K::Vec;
    k.leaves = {xv ? fuse::Leaf::Vector : fuse::Leaf::Scalar, yv ? fuse::Leaf::Vector : fuse::Leaf::Scalar};
    k.code = {static_cast<std::uint8_t>(xv ? CONFORMA_MATH_INPUT : CONFORMA_MATH_SCALAR), 0,
              static_cast<std::uint8_t>(yv ? CONFORMA_MATH_INPUT : CONFORMA_MATH_SCALAR), static_cast<std::uint8_t>(xv && yv ? 1 : 0),
              static_cast<std::uint8_t>(op == "+" ? CONFORMA_MATH_ADD : op == "-" ? CONFORMA_MATH_SUB : op == "*" ? CONFORMA_MATH_MUL : CONFORMA_MATH_DIV)};
    if (xv && yv) k.joins = {fuse::Join{0, 1, at}};
    return kernel(k, {convert(x, a, xv ? a : make(K::Float), at), convert(y, b, yv ? b : make(K::Float), at)});
  }

  /// A kernel over its leaves (written already, in order): the leaves bound to names, the sizes
  /// checked, the description built, then the item as C++ run by cf::fused_*.
  Code kernel(const fuse::Kernel& k, const std::vector<Code>& leaves) {
    const std::string m = temp("m");  // one prefix for this kernel's names
    const bool grid = k.name == "matvec" || k.name == "distances" || k.name == "dots";
    const std::string result = k.gives == fuse::Gives::Float ? "double" : k.gives == fuse::Gives::Vec ? "std::vector<double>" : "std::vector<std::vector<double>>";
    std::string text = "([&]() -> " + result + " { ";
    std::vector<std::string> input_names;  // each input's container
    std::vector<fuse::Leaf> input_kinds;
    std::vector<std::string> scalar_names;
    bool effect = !k.joins.empty() || grid;
    for (std::size_t j = 0; j < leaves.size(); ++j) {
      const Code& c = leaves[j];
      effect = effect || c.effect;
      if (k.leaves[j] == fuse::Leaf::Scalar) {
        const std::string name = m + "s" + std::to_string(scalar_names.size());
        text += "const double " + name + " = " + c.text + "; ";
        scalar_names.push_back(name);
        continue;
      }
      const std::string name = m + "v" + std::to_string(input_names.size());
      // A reference only to what lives in a variable; anything else is held by value.
      text += std::string(c.stable ? "auto&& " : "auto ") + name + " = " + c.text + "; ";
      if (k.leaves[j] == fuse::Leaf::Vector) {
        text += "const double* " + m + "p" + std::to_string(input_names.size()) + " = " + name + ".data(); ";
      } else {
        text += "const std::vector<const double*> " + m + "r" + std::to_string(input_names.size()) + " = cf::math_rows(" + name + "); ";
      }
      input_names.push_back(name);
      input_kinds.push_back(k.leaves[j]);
    }
    for (const fuse::Join& join : k.joins) {
      text += "if (" + input_names[join.left] + ".size() != " + input_names[join.right] + ".size()) cf::fail_sizes(" + span(join.span) + "); ";
    }
    std::string rows = "1";
    std::string cols = "1";
    if (k.name == "dots") {
      text += "const std::size_t " + m + "n = cf::math_dots_width(" + input_names[0] + ", " + input_names[1] + ", " + span(k.span) + "); ";
      rows = input_names[0] + ".size()";
      cols = input_names[1] + ".size()";
    } else {
      text += "const std::size_t " + m + "n = " + input_names[k.first] + ".size(); ";
      if (grid) {
        text += "cf::math_check_rows(" + input_names[0] + ", " + m + "n, \"" + (k.name == "matvec" ? "vector" : "point") + "\", " + span(k.span) + "); ";
        rows = input_names[0] + ".size()";
      }
    }
    // The description: the same for every backend.
    text += "static constexpr std::uint8_t " + m + "code[] = {";
    for (std::size_t pc = 0; pc < k.code.size(); ++pc) text += (pc == 0 ? "" : ", ") + std::to_string(k.code[pc]);
    text += "}; const conforma_math_input " + m + "in[] = {";
    for (std::size_t i = 0; i < input_names.size(); ++i) {
      const std::string at = std::to_string(i);
      if (input_kinds[i] == fuse::Leaf::Vector) {
        text += (i == 0 ? "" : ", ") + std::string("{CONFORMA_MATH_VECTOR, ") + m + "p" + at + ", nullptr}";
      } else {
        text += (i == 0 ? "" : ", ") + std::string(input_kinds[i] == fuse::Leaf::Rows ? "{CONFORMA_MATH_BY_ROW" : "{CONFORMA_MATH_BY_COL") +
                ", nullptr, " + m + "r" + at + ".data()}";
      }
    }
    text += "}; ";
    if (!scalar_names.empty()) {
      text += "const double " + m + "sc[] = {";
      for (std::size_t i = 0; i < scalar_names.size(); ++i) text += (i == 0 ? "" : ", ") + scalar_names[i];
      text += "}; ";
    }
    const char* shape = k.shape == CONFORMA_MATH_MAP              ? "CONFORMA_MATH_MAP"
                        : k.shape == CONFORMA_MATH_SUM            ? "CONFORMA_MATH_SUM"
                        : k.shape == CONFORMA_MATH_SUM_SQRT       ? "CONFORMA_MATH_SUM_SQRT"
                        : k.shape == CONFORMA_MATH_SUM_ACCURATE   ? "CONFORMA_MATH_SUM_ACCURATE"
                                                                  : "CONFORMA_MATH_SUM_ACCURATE_SQRT";
    const bool exact = k.shape == CONFORMA_MATH_SUM_ACCURATE || k.shape == CONFORMA_MATH_SUM_ACCURATE_SQRT;
    text += "const conforma_math_kernel " + m + "k{" + shape + ", " + m + "code, sizeof " + m + "code, " + m + "in, " +
            std::to_string(input_names.size()) + ", " + (scalar_names.empty() ? std::string("nullptr") : m + "sc") + ", " +
            std::to_string(scalar_names.size()) + ", " + m + "n, " + rows + ", " + cols + "}; ";
    // One item, as C++, from the postfix description.
    std::vector<std::string> stack;
    bool uses_r = false;
    bool uses_c = false;
    for (std::size_t pc = 0; pc < k.code.size(); ++pc) {
      const std::uint8_t op = k.code[pc];
      if (op == CONFORMA_MATH_INPUT) {
        const std::size_t at = k.code[++pc];
        if (input_kinds[at] == fuse::Leaf::Vector) {
          stack.push_back(m + "p" + std::to_string(at) + "[i]");
        } else {
          const bool by_row = input_kinds[at] == fuse::Leaf::Rows;
          (by_row ? uses_r : uses_c) = true;
          stack.push_back(m + "r" + std::to_string(at) + (by_row ? "[r][i]" : "[c][i]"));
        }
      } else if (op == CONFORMA_MATH_SCALAR) {
        stack.push_back(scalar_names[k.code[++pc]]);
      } else if (op == CONFORMA_MATH_NEG) {
        stack.back() = "(-" + stack.back() + ")";
      } else if (op >= CONFORMA_MATH_ABS && op <= CONFORMA_MATH_ASIN) {  // math part three
        const char* fn = op == CONFORMA_MATH_ABS    ? "std::fabs("
                         : op == CONFORMA_MATH_SQRT ? "std::sqrt("
                         : op == CONFORMA_MATH_EXP  ? "std::exp("
                         : op == CONFORMA_MATH_ACOS ? "::conforma::math::acos_clip("
                                                    : "::conforma::math::asin_clip(";
        stack.back() = fn + stack.back() + ")";
      } else {
        const std::string b = std::move(stack.back());
        stack.pop_back();
        if (exact && op == CONFORMA_MATH_MUL && pc + 1 == k.code.size()) {
          // An accurate sum (math.h): the final product's two values, taken exactly.
          stack.back() = "::conforma::math::Two{" + stack.back() + ", " + b + "}";
          continue;
        }
        const char* sign = op == CONFORMA_MATH_ADD ? " + " : op == CONFORMA_MATH_SUB ? " - " : op == CONFORMA_MATH_MUL ? " * " : " / ";
        stack.back() = "(" + stack.back() + sign + b + ")";
      }
    }
    std::string item = stack.empty() ? "0.0" : stack.back();
    if (exact && !(k.code.size() > 0 && k.code.back() == CONFORMA_MATH_MUL)) item = "::conforma::math::Two{" + item + ", 1.0}";
    const std::string call = m + "k, [&](" + (grid ? std::string("std::size_t") + (uses_r ? " r" : "") + ", std::size_t" + (uses_c ? " c" : "") + ", " : "") +
                             "std::size_t i) { return " + item + "; })";
    if (k.gives == fuse::Gives::Float) {
      text += std::string("return cf::") + (exact ? "fused_accurate_sum" : "fused_sum") + "(ctx, " + call + "; })()";
    } else if (!grid) {
      text += "return cf::fused_map(ctx, " + call + "; })()";
    } else if (k.gives == fuse::Gives::Vec) {
      text += "return cf::fused_grid(ctx, " + call + "; })()";
    } else {
      text += "return cf::fused_rows(cf::fused_grid(ctx, " + call + ", " + rows + ", " + cols + "); })()";
    }
    return {text, effect};
  }

  Code gen(const Expr& e) {
    // `inout` stands only in front of an argument of a call (see call()), and the checker turns
    // each `fn` into a function of its own (make_fn, here).
    assert(e.kind != Expr::Kind::InOut && (e.kind != Expr::Kind::Lambda || info_.fn_values.count(&e) != 0));
    if (const auto made = info_.fn_values.find(&e); made != info_.fn_values.end()) return make_fn(e, made->second);
    if (Code kernel_code; fused(e, kernel_code)) return kernel_code;
    const Type t = type_of(e);
    const std::string sp = span(e.span);
    switch (e.kind) {
      case Expr::Kind::Int:
        if (t.fixed()) return {fixed_literal(t, false, (static_cast<uint128>(e.high) << 64) | static_cast<std::uint64_t>(e.integer)), false};
        if (t.kind == K::F32) return {"static_cast<float>(" + number(static_cast<double>(e.integer)) + ")", false};
        return {integer(e.integer), false};
      case Expr::Kind::Float:
        if (t.kind == K::F32) return {"static_cast<float>(" + number(e.number) + ")", false};
        return {number(e.number), false};
      case Expr::Kind::String: return {text_literal(e.text), false};
      case Expr::Kind::Bool: return {e.boolean ? "true" : "false", false};
      case Expr::Kind::Duration: {
        const std::string& text = e.text;
        const bool steps = text.size() >= 2 && text.compare(text.size() - 2, 2, "dt") == 0;
        return {"Value(conforma::DurationV{" + number(e.number) + (steps ? " * ctx.dt" : "") + "})", false};
      }
      case Expr::Kind::Angle: return {"Value(conforma::AngleV{" + number(e.number) + "})", false};
      case Expr::Kind::Ident: {
        // A variable that holds an Atomic is read where its place in the order is: a call
        // beside it may change the cell, and what is printed of it is the cell as it is then.
        if (const Local* local = lookup(e.text)) return {local->cpp, holds_atomic(local->type), true};
        if (e.text == "pi") return {"3.14159265358979323846", false};
        if (e.text == "self" && body_ == Body::Handler) return {"ctx.self(" + sp + ")", false};
        if (t.kind == K::Space) return {"Value(" + text_literal(e.text) + ")", false};
        if (actor_ != nullptr && actor_->state.count(e.text) != 0) return {"s_" + e.text, false, true};
        // A list constant is built once, before the program starts: its name reads it where it is.
        if (const auto list = constant_lists_.find(e.text); list != constant_lists_.end()) return {list->second, false, true};
        // A constant is its value, written out where the name stands (the C++ compiler folds it).
        if (const auto found = info_.consts.find(e.text); found != info_.consts.end() && found->second.init != nullptr) {
          const Code value = as(*found->second.init, found->second.type);
          return {"(" + value.text + ")", value.effect};
        }
        if (e.text == "None" && t.kind == K::Option) return {ctype(t) + "()", false};
        // What is left is a variant without fields (the checker lets no other name through); `t`
        // is also the enum made for this use, if from a pattern.
        assert(t.kind == K::Enum && info_.variants.count(e.text) != 0);
        return {type_name(t.name) + "{" + variant_name(t.name, e.text) + "{}}", false};
      }
      case Expr::Kind::List: {
        const Type item = elem_of(t);
        std::vector<Code> items;
        for (const ExprPtr& arg : e.args) items.push_back(take(*arg, item));
        std::vector<std::string> texts;
        for (const Code& c : items) texts.push_back(c.text);
        const std::string list = is_vector(ctype(t)) ? ctype(t) : "std::vector<" + ctype(item) + ">";
        Code out{list + "{" + join(texts) + "}", any_effect(items)};  // braces: left to right
        return is_vector(ctype(t)) ? out : Code{"cf::box(" + out.text + ")", out.effect};
      }
      case Expr::Kind::Repeat: {  // [x; N]: x worked out once, then N copies of it
        const Type item = elem_of(t);
        const Code x = take(*e.args[0], item);
        const auto found = info_.repeat_counts.find(&e);
        const std::string count = std::to_string(found != info_.repeat_counts.end() ? found->second : 0);
        const std::string c = ctype(t);
        if (c.rfind("std::array<", 0) == 0) return {"cf::filled<" + ctype(item) + ", " + count + ">(" + x.text + ")", x.effect};
        const std::string list = is_vector(c) ? c : "std::vector<" + ctype(item) + ">";
        Code out{list + "(std::size_t{" + count + "}, " + x.text + ")", x.effect};
        return is_vector(c) ? out : Code{"cf::box(" + out.text + ")", out.effect};
      }
      case Expr::Kind::Map: {
        // A new map, then each entry set in turn, a key before its value (`m.slot(k) = v`
        // alone would work out the value first).
        if (e.args.empty()) return {ctype(t) + "()", false};
        const Type key = t.elem ? *t.elem : make(K::Any);
        const Type held = t.elem2 ? *t.elem2 : make(K::Any);
        std::vector<Code> parts;
        for (std::size_t i = 0; i < e.args.size(); ++i) parts.push_back(take(*e.args[i], i % 2 == 0 ? key : held));
        std::string text = "[&]() { " + ctype(t) + " made; ";
        for (std::size_t i = 0; i + 1 < parts.size(); i += 2) {
          text += "{ auto&& key = " + parts[i].text + "; made.slot(key) = " + parts[i + 1].text + "; } ";
        }
        return {text + "return made; }()", any_effect(parts)};
      }
      case Expr::Kind::Unary: {
        const Type a = type_of(*e.args[0]);
        if (e.text == "!") {
          const Code x = as(*e.args[0], make(K::Bool));
          return {"(!" + x.text + ")", x.effect};
        }
        bool negative = false;
        uint128 magnitude = 0;
        if (e.text == "-" && t.fixed() && wide_literal(e, negative, magnitude)) return {fixed_literal(t, true, magnitude), false};
        const Code x = gen(*e.args[0]);
        if (e.text == "~" && a.integral()) return {"cf::bnot(" + x.text + ")", x.effect};
        if (e.text == "-" && a.integral()) return {"cf::neg(" + x.text + ")", x.effect};
        if (e.text == "-" && a.floating()) return {"(-" + x.text + ")", x.effect};
        return convert({"ctx.unary(" + quote(e.text) + ", " + convert(x, a, make(K::Any), e.span).text + ", " + sp + ")", true}, make(K::Any), t, e.span);
      }
      case Expr::Kind::Binary: return binary(e);
      case Expr::Kind::Call: return call(e);
      case Expr::Kind::Index: {
        const Type base = type_of(*e.args[0]);
        if (base.kind == K::Map) {
          const Type held = base.elem2 ? *base.elem2 : make(K::Any);
          const Code entries = gen(*e.args[0]);
          if (e.args[1]->kind == Expr::Kind::Ident && !entries.effect) {
            const Local* key = lookup(e.args[1]->text);
            for (const EntryAt& walk : entries_at_) {
              if (key != nullptr && key->cpp == walk.key && entries.text == walk.map) return convert({walk.value, false, true}, held, t, e.span);
            }
          }
          const Code key = as(*e.args[1], base.elem ? *base.elem : make(K::Any));
          Code out{ordered({entries, key}, ctype(held), [&](const std::vector<std::string>& o) { return "cf::map_at(" + o[0] + ", " + o[1] + ", " + sp + ")"; }),
                   true, entries.stable};
          return convert(out, held, t, e.span);
        }
        const Code index = as(*e.args[1], make(K::Int));
        if (is_vector(ctype(base))) {
          Code list = gen(*e.args[0]);
          const std::string item = ctype(elem_of(base));
          Code out{ordered({list, index}, item, [&](const std::vector<std::string>& o) { return "cf::at(" + o[0] + ", " + o[1] + ", " + sp + ")"; }),
                   true, list.stable};
          return convert(out, elem_of(base), t, e.span);
        }
        const Code list = boxed(*e.args[0]);
        Code out{ordered({list, index}, "Value", [&](const std::vector<std::string>& o) { return "ctx.index(" + o[0] + ", Value(" + o[1] + "), " + sp + ")"; }), true};
        return convert(out, make(K::Any), t, e.span);
      }
      case Expr::Kind::Field: {
        const Type owner = type_of(*e.args[0]);
        if (owner.kind == K::Struct) {
          const Code base = gen(*e.args[0]);
          std::string text = base.text + ".f_" + e.text;
          if (field_boxed(owner.name, e.text)) text = "(*" + text + ")";
          return {text, base.effect, base.stable};
        }
        const Code base = boxed(*e.args[0]);
        return convert({"ctx.field(" + base.text + ", " + quote(e.text) + ", " + sp + ")", true}, make(K::Any), t, e.span);
      }
      case Expr::Kind::Try: {
        // Inside a larger expression: the None or the Err is carried out of it to the function's end.
        const Code x = gen(*e.args[0]);
        needs_leave_ = true;
        const auto leave = [&] {
          release_all();
          settle();
        };
        const std::string before = capture(leave);
        return {"cf::pass<" + ctype(ret_) + ">(" + x.text + ", [&] {\n" + before + "})", true};
      }
      case Expr::Kind::Ask: {
        std::vector<Code> operands = {boxed(*e.args[0])};
        for (Code& c : message_args(type_of(*e.args[0]), e.text, e.args, 1)) operands.push_back(std::move(c));
        const std::string name = quote(e.text);
        return {ordered(operands, "Value", [&](const std::vector<std::string>& o) { return "ctx.ask(" + o[0] + ", " + name + ", {" + join(o, 1) + "}, " + sp + ")"; }), true};
      }
      case Expr::Kind::Await: {
        const Code future = boxed(*e.args[0]);
        return convert({"ctx.await(" + future.text + ", " + sp + ")", true}, make(K::Any), t, e.span);
      }
      case Expr::Kind::Measure: {
        const Code target = boxed(*e.args[0]);
        return {"ctx.qmeasure(" + target.text + ", " + sp + ")", true};
      }
      case Expr::Kind::Apply: {
        // The value in front is read first, then the arguments, left to right.
        const Type callee = type_of(*e.args[0]);
        std::vector<Code> parts;
        parts.push_back(gen(*e.args[0]));
        for (std::size_t i = 1; i < e.args.size(); ++i) {
          parts.push_back(i - 1 < callee.params.size() ? as(*e.args[i], callee.params[i - 1]) : gen(*e.args[i]));
        }
        const bool quiet = quiet_;
        const auto apply = [quiet](const std::vector<std::string>& o) {
          const std::string call = o[0] + "(ctx" + (o.size() > 1 ? ", " + join(o, 1) : std::string()) + ")";
          return quiet ? call : "(ctx.settle_pending(), " + call + ")";
        };
        return {ordered(parts, callee.elem ? ctype(*callee.elem) : "cf::Unit", apply), true};
      }
      case Expr::Kind::Match: {
        // An expression of its own in C++: a function written in place and called there,
        // whose cases each return their value.
        const Type subject = type_of(*e.args[0]);
        const Code x = gen(*e.args[0]);
        const std::string root = root_name(*e.args[0]);
        const bool in_place = x.stable && !root.empty() && lookup(root) != nullptr;
        const std::string m = temp("m");
        const auto cases = [&] {
          ++indent_;
          line(std::string(in_place ? "const auto& " : "const auto ") + m + " = " + x.text + ";");
          if (has_guard(e.arms)) {
            // A case with `if`: its names are bound before the condition is read, so each case
            // is a test of its own, tried in turn; a case whose condition fails falls through.
            for (const MatchArm& arm : e.arms) {
              std::vector<Bound> held;
              line(arm.takes_all() ? std::string("{") : "if (" + case_cond(arm, subject, m, held) + ") {");
              scopes_.emplace_back();
              ++indent_;
              bind_held(held);
              if (arm.guard) line("if (" + as(*arm.guard, make(K::Bool)).text + ") {");
              line(std::string(arm.guard ? "  " : "") + "return " + as(*arm.value, t).text + ";");
              if (arm.guard) line("}");
              --indent_;
              scopes_.pop_back();
              line("}");
            }
            line("__builtin_unreachable();  // the checker saw that the cases without `if` take every value");
            --indent_;
            return;
          }
          for (std::size_t i = 0; i < e.arms.size(); ++i) {
            const MatchArm& arm = e.arms[i];
            std::vector<Bound> held;
            const std::string cond = arm.takes_all() ? std::string() : case_cond(arm, subject, m, held);
            // The checker saw that the cases take every value: the last one needs no test.
            if (arm.takes_all() || i + 1 == e.arms.size()) {
              line(i == 0 ? "{" : "} else {");
            } else {
              line((i == 0 ? "if (" : "} else if (") + cond + ") {");
            }
            scopes_.emplace_back();
            ++indent_;
            bind_held(held);
            line("return " + as(*arm.value, t).text + ";");
            --indent_;
            scopes_.pop_back();
          }
          line("}");
          --indent_;
        };
        const std::string body = capture(cases);
        return {"[&]() -> " + ctype(t) + " {\n" + body + std::string(static_cast<std::size_t>(indent_) * 2, ' ') + "}()", true};
      }
      case Expr::Kind::InOut:   // never here (asserted above)
      case Expr::Kind::Lambda:  // never here (asserted above)
      case Expr::Kind::DurationOf: break;
    }
    // What is left is a `durationof`: the time its block takes.
    std::string saved = std::move(out_);
    out_.clear();
    const int saved_indent = indent_;
    indent_ = 0;
    scopes_.emplace_back();
    for (const auto& s : e.block->stmts) stmt(*s);
    scopes_.pop_back();
    const std::string body = std::move(out_);
    out_ = std::move(saved);
    indent_ = saved_indent;
    qubits_ = true;
    return {"([&]() -> Value { ctx.dur_begin();\n" + body + "return ctx.dur_end(" + sp + "); })()", true};
  }

  /// A name a case gives a value: how the value is read, in C++, and its type.
  struct Bound {
    std::string name;
    std::string read;
    Type type;
  };

  /// The test, in C++, that the value `m` of type `t` fits the pattern `p`; empty when every
  /// value does. `names` gets each name inside it, with how its value is read. A test inside
  /// a variant comes after the test of the variant, so `&&` reads a value only of the variant
  /// it is in.
  std::string pattern_cond(const Pattern& p, const Type& t, const std::string& m, std::vector<Bound>& names) {
    if (p.variant == "_") return {};
    if (p.variant.empty() && !p.name.empty()) {
      names.push_back(Bound{p.name, m, t});
      return {};
    }
    const Code value{m, false, true};
    std::string one;
    std::vector<std::pair<std::string, Type>> parts;  // how each value the variant holds is read, and its type
    if (!p.variant.empty() && t.kind == K::Enum) {
      const EnumInfo& en = info_.enums.at(t.name);
      std::size_t tag = 0;
      while (tag < en.variants.size() && en.variants[tag].name != p.variant) ++tag;
      one = m + ".v.index() == " + std::to_string(tag);
      for (std::size_t i = 0; tag < en.variants.size() && i < en.variants[tag].fields.size(); ++i) {
        std::string read = "std::get_if<" + std::to_string(tag) + ">(&" + m + ".v)->p" + std::to_string(i);
        if (boxed_.count(t.name + "." + p.variant + "." + std::to_string(i)) != 0) read = "(*" + read + ")";
        parts.emplace_back(read, en.variants[tag].fields[i]);
      }
    } else if (!p.variant.empty() && t.kind == K::Option) {
      one = std::string(p.variant == "Some" ? "" : "!") + m + ".has_value()";
      if (p.variant == "Some") parts.emplace_back("(*" + m + ")", t.elem ? *t.elem : make(K::Any));
    } else if (!p.variant.empty()) {
      one = std::string(p.variant == "Ok" ? "" : "!") + m + ".is_ok()";
      if (p.variant == "Ok") {
        parts.emplace_back(m + ".value()", t.elem ? *t.elem : make(K::Any));
      } else {
        parts.emplace_back(m + ".error()", t.elem2 ? *t.elem2 : make(K::Any));
      }
    } else if (p.upto) {  // a range: not below its start, and below its end
      const Code from = operate(">=", value, t, gen(*p.value), type_of(*p.value), make(K::Bool), p.span);
      const Code upto = operate("<", value, t, gen(*p.upto), type_of(*p.upto), make(K::Bool), p.span);
      one = "(" + from.text + " && " + upto.text + ")";
    } else {  // a value written out: what `==` is for the type
      one = operate("==", value, t, gen(*p.value), type_of(*p.value), make(K::Bool), p.span).text;
    }
    for (std::size_t k = 0; k < p.held.size() && k < parts.size(); ++k) {
      const std::string inner = pattern_cond(p.held[k], parts[k].second, parts[k].first, names);
      if (!inner.empty()) one += " && (" + inner + ")";
    }
    return one;
  }

  /// When a case takes the value `m` of type `subject`: the test, in C++. `held` gets the
  /// names of the case, each with how its value is read.
  /// A case with several ways that names values reads each from the way that took the value:
  /// `(way 1) ? read 1 : (way 2) ? read 2 : read 3`, the test of each way read again (it
  /// only reads the value).
  std::string case_cond(const MatchArm& arm, const Type& subject, const std::string& m, std::vector<Bound>& held) {
    if (arm.alts.size() == 1) return pattern_cond(arm.alts[0], subject, m, held);
    std::string cond;
    std::vector<std::string> tests;
    std::vector<std::vector<Bound>> names(arm.alts.size());
    for (std::size_t i = 0; i < arm.alts.size(); ++i) {
      std::string one = pattern_cond(arm.alts[i], subject, m, names[i]);
      if (one.empty()) one = "true";
      tests.push_back("(" + one + ")");
      cond += (cond.empty() ? "" : " || ") + tests.back();
    }
    for (const Bound& first : names[0]) {
      std::string read;
      for (std::size_t i = names.size(); i-- > 0;) {
        const auto at = std::find_if(names[i].begin(), names[i].end(), [&](const Bound& b) { return b.name == first.name; });
        const std::string mine = at != names[i].end() ? at->read : first.read;
        read = read.empty() ? mine : tests[i] + " ? " + mine + " : " + read;
      }
      held.push_back(Bound{first.name, names.size() > 1 ? "(" + read + ")" : read, first.type});
    }
    return cond;
  }

  /// The names of a case, each bound to the value it names.
  /// The names of a case. `owns`: the `match` statement whose value they are parts of (see owns_subject); each
  /// is then a reference that its last read may move out of (`take`).
  void bind_held(const std::vector<Bound>& held, const Stmt* owns = nullptr) {
    for (const Bound& b : held) {
      const std::string c = ctype(b.type);
      const std::string name = fresh(b.name);
      const bool moves = owns != nullptr && !is_scalar(c) && !affine(b.type);
      if (moves) {
        line("auto&& " + name + " = " + b.read + ";");
      } else {
        line((is_scalar(c) ? "const " + c + " " : "const " + c + "& ") + name + " = " + b.read + ";");
      }
      bind(b.name, name, b.type, moves, true);
      if (moves) scopes_.back()[b.name].decl = owns;
    }
  }

  Code binary(const Expr& e) {
    const std::string& op = e.text;
    const Expr& lhs = *e.args[0];
    const Expr& rhs = *e.args[1];
    const Type a = type_of(lhs);
    const Type b = type_of(rhs);
    const Type t = type_of(e);
    const std::string sp = span(e.span);
    if (op == "&&" || op == "||") {  // C++ evaluates the right side only when it decides, as the language does
      const Code x = as(lhs, make(K::Bool));
      const Code y = as(rhs, make(K::Bool));
      return {"(" + x.text + " " + op + " " + y.text + ")", x.effect || y.effect};
    }
    if (op == "~") {
      const Code x = boxed(lhs);
      const Code y = boxed(rhs);
      return {"cf::from<double>(" + built_in("cdist", "{" + x.text + ", " + y.text + "}", sp) + ", " + sp + ")", true};
    }
    return operate(op, gen(lhs), a, gen(rhs), b, t, e.span);
  }

  /// `x op y` for two values that are already written: what a binary operator and a
  /// compound assignment (`place op= y`) both come to.
  Code operate(const std::string& op, const Code& x0, const Type& a, const Code& y0, const Type& b, const Type& t, Span at) {
    const std::string sp = span(at);
    const bool compare = op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
    if ((op == "<<" || op == ">>") && a.integral() && b.integral()) {
      const std::string fn = op == "<<" ? "cf::shl" : "cf::shr";
      Code out{ordered({x0, y0}, ctype(a), [&](const std::vector<std::string>& o) { return fn + "(" + o[0] + ", " + o[1] + ", " + sp + ")"; }), true};
      return convert(out, a, t, at);
    }
    if (a.integral() && b.integral() && a.kind == b.kind) {
      // Two integers of one type: the operation wraps in that type's width.
      static const std::map<std::string, std::string> names = {{"+", "add"}, {"-", "sub"}, {"*", "mul"}, {"/", "div"},
                                                               {"%", "rem"}, {"&", "band"}, {"|", "bor"}, {"^", "bxor"}};
      const bool fails = op == "/" || op == "%";
      const std::string text = ordered({x0, y0}, compare ? "bool" : ctype(a), [&](const std::vector<std::string>& o) -> std::string {
        const auto name = names.find(op);
        if (compare || name == names.end()) return "(" + o[0] + " " + op + " " + o[1] + ")";
        return "cf::" + name->second + "(" + o[0] + ", " + o[1] + (fails ? ", " + sp : "") + ")";
      });
      return {text, x0.effect || y0.effect || fails};
    }
    if (a.kind == K::F32 && b.kind == K::F32 && op != "%") {  // 32-bit arithmetic, as C++ does it on two floats
      const std::string text = ordered({x0, y0}, compare ? "bool" : "float", [&](const std::vector<std::string>& o) {
        return "(" + o[0] + " " + op + " " + o[1] + ")";
      });
      return {text, x0.effect || y0.effect};
    }
    if (numeric(a) && numeric(b)) {  // an Int beside a Float counts as a Float
      const Code x = convert(x0, a, make(K::Float), at);
      const Code y = convert(y0, b, make(K::Float), at);
      const std::string text = ordered({x, y}, compare ? "bool" : "double", [&](const std::vector<std::string>& o) {
        return "(" + o[0] + " " + op + " " + o[1] + ")";
      });
      return {text, x.effect || y.effect};
    }
    const bool strings = a.kind == K::String && b.kind == K::String;
    const bool same = !has_boxed(a) && ctype(a) == ctype(b);
    if ((strings && (op == "+" || compare)) || (same && (op == "==" || op == "!="))) {
      const std::string text = ordered({x0, y0}, compare ? "bool" : "std::string", [&](const std::vector<std::string>& o) {
        return "(" + o[0] + " " + op + " " + o[1] + ")";
      });
      return {text, x0.effect || y0.effect};
    }
    // A Vec and a Vec, or a Vec and a number: a kernel (a compound assignment `v += w` comes here).
    if ((op == "+" || op == "-" || op == "*" || op == "/") && t.kind == K::Vec && (a.kind == K::Vec || numeric(a)) &&
        (b.kind == K::Vec || numeric(b))) {
      return vector_operate(op, x0, a, y0, b, at);
    }
    // Values of the engine's types, or types not known statically: the interpreter's operator.
    const Code x = convert(x0, a, make(K::Any), at);
    const Code y = convert(y0, b, make(K::Any), at);
    const std::string name = quote(op);
    Code out{ordered({x, y}, "Value", [&](const std::vector<std::string>& o) { return "ctx.binary(" + name + ", " + o[0] + ", " + o[1] + ", " + sp + ")"; }), true};
    return convert(out, make(K::Any), t, at);
  }

  // --- places: what an assignment or a mutating built-in changes where it is ----------------------
  struct PlaceCode {
    std::vector<std::string> prelude;  ///< the index and key expressions that are more than a name or a constant, bound first
    std::string text;                  ///< the place (an lvalue); reading it checks every index and key on the way
    Type type;
    bool checked = false;              ///< the way to it has an index or a key
    bool entry = false;                ///< its last step is a map entry: `entries` and `key`
    std::string entries;
    std::string key;
  };

  static bool simple_step(const Expr& e) {
    return e.kind == Expr::Kind::Int || e.kind == Expr::Kind::String || e.kind == Expr::Kind::Bool || e.kind == Expr::Kind::Ident;
  }

  /// An index or a key of a place. Indexes and keys are evaluated left to right
  /// before the new value; the checks are made when the place is written.
  std::string step(PlaceCode& p, const Expr& e, const Type& want) {
    const Code code = as(e, want);
    if (simple_step(e) && !code.effect) return code.text;
    const std::string name = temp("k");
    p.prelude.push_back("const auto " + name + " = " + code.text + ";");
    return name;
  }

  /// `at`: where a failed check is reported, as the interpreter reports it (the statement, or the call).
  PlaceCode build_place(const Expr& e, Span at) {
    PlaceCode p;
    switch (e.kind) {
      case Expr::Kind::Index: {
        p = build_place(*e.args[0], at);
        const Type base = p.type;
        const std::string sp = span(at);
        if (base.kind == K::Map) {
          const std::string key = step(p, *e.args[1], base.elem ? *base.elem : make(K::Any));
          p.entry = true;
          p.entries = p.text;
          p.key = key;
          p.text = "cf::map_ref(" + p.entries + ", " + key + ", " + sp + ")";
          p.type = base.elem2 ? *base.elem2 : make(K::Any);
        } else {
          const std::string index = step(p, *e.args[1], make(K::Int));
          p.entry = false;
          p.text = "cf::at_mut(" + p.text + ", " + index + ", " + sp + ")";
          p.type = elem_of(base);
        }
        p.checked = true;
        return p;
      }
      case Expr::Kind::Field: {
        p = build_place(*e.args[0], at);
        const std::string owner = p.type.name;
        p.entry = false;
        p.text += ".f_" + e.text;
        if (field_boxed(owner, e.text)) p.text = "(*" + p.text + ")";
        p.type = make(K::Any);
        if (const auto* fields = struct_fields(owner)) {
          for (const auto& [field, type] : *fields) {
            if (field == e.text) p.type = type;
          }
        }
        return p;
      }
      default: p.text = place(e.text, p.type); return p;
    }
  }

  /// append, pop, clear, erase: the value is changed where it is.
  Code mutation(const Expr& e) {
    const std::string& fn = e.text;
    const std::string sp = span(e.span);
    PlaceCode p = build_place(*e.args[0], e.span);
    std::vector<std::string> lines = p.prelude;
    std::string result = "cf::Unit";
    std::string last;
    Type gives = make(K::Unit);
    // Another argument that can fail is evaluated before the place is checked.
    const auto other = [&](const Expr& arg, const Type& want) {
      Code code = take(arg, want);
      if (!p.checked || !code.effect) return code.text;
      const std::string name = temp("a");
      lines.push_back("auto " + name + " = " + code.text + ";");
      return "std::move(" + name + ")";
    };
    if (fn == "append") {
      last = "(" + p.text + ".push_back(" + other(*e.args[1], elem_of(p.type)) + "), cf::Unit{})";
    } else if (fn == "pop") {
      gives = elem_of(p.type);
      result = ctype(gives);
      last = "cf::pop(" + p.text + ", " + sp + ")";
    } else if (fn == "clear") {
      last = "(" + p.text + ".clear(), cf::Unit{})";
    } else {  // erase
      gives = make(K::Bool);
      result = "bool";
      last = p.text + ".erase(" + other(*e.args[1], p.type.elem ? *p.type.elem : make(K::Any)) + ")";
    }
    Code out{last, true};
    if (!lines.empty()) {
      out.text = "([&]() -> " + result + " { ";
      for (const std::string& l : lines) out.text += l + " ";
      out.text += "return " + last + "; })()";
    }
    return convert(out, gives, type_of(e), e.span);
  }

  std::vector<Code> message_args(const Type& target, const std::string& name, const std::vector<ExprPtr>& args, std::size_t first) {
    const FuncSig* sig = nullptr;
    if (target.kind == K::Actor) {
      const auto found = info_.actors.find(target.name);
      if (found != info_.actors.end()) {
        const auto handler = found->second.handlers.find(name);
        if (handler != found->second.handlers.end() && handler->second.params.size() == args.size() - first) sig = &handler->second;
      }
    }
    std::vector<Code> out;
    for (std::size_t i = first; i < args.size(); ++i) {
      if (sig != nullptr) {
        const Type& want = sig->params[i - first].second;
        out.push_back(convert(as(*args[i], want), want, make(K::Any), args[i]->span));
      } else {
        out.push_back(boxed(*args[i]));
      }
    }
    return out;
  }

  /// expect, prob, q_angle_sim, q_swap_kernel: the statement is built in the
  /// order the lowering reads its parts, then run for its value.
  Code quantum_value(const Expr& e) {
    const std::string& fn = e.text;
    qubits_ = true;
    std::string out = "([&]() -> double { cf::QStmt q_; ";
    if (fn == "expect") {
      out += "q_.kind = conforma::quantum::Instr::Kind::Expect; q_.text = " + as(*e.args[0], make(K::String)).text + "; ";
      for (std::size_t i = 1; i < e.args.size(); ++i) out += "q_.operands.push_back(" + boxed(*e.args[i]).text + "); ";
    } else if (fn == "prob") {
      out += "q_.kind = conforma::quantum::Instr::Kind::Expect; q_.name = \"prob\"; q_.operands.push_back(" + boxed(*e.args[0]).text + "); ";
    } else if (fn == "q_angle_sim") {
      out += "q_.kind = conforma::quantum::Instr::Kind::SwapTest; ";
      out += "q_.operands.push_back(" + boxed(*e.args[0]).text + "); q_.operands.push_back(" + boxed(*e.args[1]).text + "); ";
    } else {
      out += "q_.kind = conforma::quantum::Instr::Kind::SwapKernel; q_.name = " + quote(e.args[2]->text) + "; ";
      out += "q_.operands.push_back(" + boxed(*e.args[0]).text + "); q_.operands.push_back(" + boxed(*e.args[1]).text + "); ";
    }
    const std::string sp = span(e.span);
    out += "return cf::from<double>(ctx.qvalue(q_, " + sp + "), " + sp + "); })()";
    return {out, true};
  }

  /// `m.put(k, v)`, `s.walk(f)`, `ix.pop_first()`, ... of a ParMap, a ParSet or a ParIndex:
  /// a call of the method of the same name of cf::ParOf. Those that put a value (and call the
  /// key functions of the indexes) and those that walk (and call the function they are handed)
  /// take the context as well. The key of the order is `ord`, an entry is told by `ident`
  /// and holds `val`, as in the checker's par_call.
  Code par_call(const Expr& e, const std::string& op) {
    const Type self = type_of(*e.args[0]);
    const bool is_map = self.name == "ParMap";
    const bool is_index = !is_map && self.name != "ParSet";
    const Type ord = self.elem ? *self.elem : make(K::Any);
    const Type ident = is_index ? (self.elem2 ? *self.elem2 : make(K::Any)) : ord;
    const Type val = is_map ? (self.elem2 ? *self.elem2 : make(K::Any)) : !self.params.empty() ? self.params[0] : ident;
    const auto want = [&](std::size_t i) -> std::optional<Type> {
      if (op == "put" || op == "put_new") return i == 1 ? ident : val;
      if (op == "add" || op == "remove") return ident;
      if (op == "get" || op == "has") return ord;
      if (op == "walk_from" || op == "walk_back_from") return i == 1 ? std::optional<Type>(ord) : std::nullopt;
      if (op == "walk_between" || op == "walk_back_between" || op == "within") return i <= 2 ? std::optional<Type>(ord) : std::nullopt;
      if (op == "keys_from" || op == "values_from") return i == 1 ? ord : make(K::Int);
      return std::nullopt;  // a function: index, index_z and the walks take it as it is
    };
    std::vector<Code> parts{gen(*e.args[0])};
    for (std::size_t i = 1; i < e.args.size(); ++i) {
      const std::optional<Type> w = want(i);
      parts.push_back(w ? as(*e.args[i], *w) : gen(*e.args[i]));
    }
    const bool with_ctx = op == "put" || op == "put_new" || op == "add" || op == "within" || op.rfind("walk", 0) == 0;
    const auto method = [&](const std::vector<std::string>& o) {
      std::string text = "(" + o[0] + ")." + op + "(" + (with_ctx ? "ctx" : "");
      for (std::size_t i = 1; i < o.size(); ++i) text += (i == 1 && !with_ctx ? "" : ", ") + o[i];
      if (op == "index" || op == "index_z") text += ", " + span(e.span);  // made too late: a run-time error here
      return text + ")";
    };
    return {ordered(parts, ctype(type_of(e)), method), true};
  }

  Code call(const Expr& e) {
    const std::string& fn = e.text;
    const Type t = type_of(e);
    const std::string sp = span(e.span);
    const auto arg = [&e](std::size_t i) -> const Expr& { return *e.args[i]; };
    const auto arg_type = [&](std::size_t i) { return type_of(*e.args[i]); };

    if (const auto it = info_.funcs.find(fn); it != info_.funcs.end()) {
      const FuncSig& sig = it->second;
      const auto invoke = [&](const std::vector<std::string>& o) {
        const std::string call = fn_name(fn) + "(ctx" + (o.empty() ? "" : ", " + join(o)) + ")";
        return quiet_ ? call : "(ctx.settle_pending(), " + call + ")";
      };
      if (!sig.lends_any()) {
        std::vector<Code> args;
        for (std::size_t i = 0; i < e.args.size() && i < sig.params.size(); ++i) args.push_back(as(arg(i), sig.params[i].second));
        return {ordered(args, ctype(sig.ret), invoke), true};
      }
      // `inout` arguments are passed as the places they are (C++ references). As in the
      // interpreter: every argument gets its value left to right, then the places are
      // checked left to right, then the function runs.
      std::vector<std::string> first;   // indexes and keys of the places, and arguments that can fail
      std::vector<std::string> places;  // the checked places, bound once
      std::vector<std::string> texts;
      for (std::size_t i = 0; i < e.args.size() && i < sig.params.size(); ++i) {
        if (arg(i).kind == Expr::Kind::InOut) {
          const Expr& target = *arg(i).args[0];
          PlaceCode p = build_place(target, e.span);
          for (const std::string& l : p.prelude) first.push_back(l);
          const bool bit = target.kind == Expr::Kind::Index && ctype(p.type) == "bool" && ctype(type_of(*target.args[0])) == "std::vector<bool>";
          if (bit) {  // C++ packs the bits of a List<Bool>: the function gets a bool that is written back
            const std::string name = temp("p");
            places.push_back("cf::BitLend " + name + "{" + p.text + "};");
            texts.push_back(name + ".value");
          } else if (p.checked) {
            const std::string name = temp("p");
            places.push_back("auto&& " + name + " = " + p.text + ";");
            texts.push_back(name);
          } else {
            texts.push_back(p.text);
          }
          continue;
        }
        const Code c = as(arg(i), sig.params[i].second);
        if (c.effect) {
          const std::string name = temp("a");
          first.push_back(std::string(c.stable ? "auto&& " : "auto ") + name + " = " + c.text + ";");
          texts.push_back(name);
        } else {
          texts.push_back(c.text);
        }
      }
      if (first.empty() && places.empty()) return {invoke(texts), true};
      std::string out = "([&]() -> " + ctype(sig.ret) + " { ";
      for (const std::string& l : first) out += l + " ";
      for (const std::string& l : places) out += l + " ";
      return {out + "return " + invoke(texts) + "; })()", true};
    }
    if (info_.actors.count(fn) != 0) {
      const Code key = as(arg(0), make(K::String));
      return {"Value(conforma::ActorId{" + quote(fn) + ", " + key.text + "})", key.effect};
    }

    // --- structs, enums, Option and Result: plain C++ values ----------------------------------
    const std::size_t n = e.args.size();
    // What is built from a struct or an enum with type parameters is the struct or enum made
    // for this use: the type of the expression names it.
    const std::string built = info_.patterns.count(fn) != 0 ? t.name : fn;
    if (const auto* fields = struct_fields(built)) {
      std::vector<Code> args;
      for (std::size_t i = 0; i < n && i < fields->size(); ++i) args.push_back(take(arg(i), (*fields)[i].second));
      return {type_name(built) + "{" + join(texts_of(args)) + "}", any_effect(args)};  // braces: left to right
    }
    if (const auto found = info_.variants.find(fn); found != info_.variants.end()) {
      const std::string owner = info_.patterns.count(found->second.first) != 0 ? t.name : found->second.first;
      const VariantInfo& variant = info_.enums.at(owner).variants[static_cast<std::size_t>(found->second.second)];
      std::vector<Code> args;
      for (std::size_t i = 0; i < n && i < variant.fields.size(); ++i) args.push_back(take(arg(i), variant.fields[i]));
      return {type_name(owner) + "{" + variant_name(owner, variant.name) + "{" + join(texts_of(args)) + "}}", any_effect(args)};
    }
    if (fn == "Some" && n == 1 && t.kind == K::Option) {
      const Code x = take(arg(0), t.elem ? *t.elem : make(K::Any));
      return {ctype(t) + "(std::in_place, " + x.text + ")", x.effect};
    }
    if (fn == "Ok" && t.kind == K::Result) {
      if (n == 0) return {ctype(t) + "::ok(cf::Unit{})", false};
      const Code x = take(arg(0), t.elem ? *t.elem : make(K::Any));
      return {ctype(t) + "::ok(" + x.text + ")", x.effect};
    }
    if (fn == "Err" && n == 1 && t.kind == K::Result) {
      const Code x = take(arg(0), t.elem2 ? *t.elem2 : make(K::Any));
      return {ctype(t) + "::err(" + x.text + ")", x.effect};
    }
    if (fn == "map" && n == 0 && t.kind == K::Map) return {ctype(t) + "()", false};
    const K first_kind = n >= 1 ? arg_type(0).kind : K::Error;
    const bool first_wrapped = first_kind == K::Option || first_kind == K::Result;
    if ((fn == "is_some" || fn == "is_none") && n == 1 && first_kind == K::Option) {
      const Code x = gen(arg(0));
      return {std::string(fn == "is_some" ? "" : "!") + "(" + x.text + ").has_value()", x.effect};
    }
    if ((fn == "is_ok" || fn == "is_err") && n == 1 && first_kind == K::Result) {
      const Code x = gen(arg(0));
      return {std::string(fn == "is_ok" ? "" : "!") + "(" + x.text + ").is_ok()", x.effect};
    }
    if (fn == "unwrap" && n == 1 && first_wrapped) {
      const Code x = gen(arg(0));
      return convert({"cf::unwrap(" + x.text + ", " + sp + ")", true}, arg_type(0).elem ? *arg_type(0).elem : make(K::Any), t, e.span);
    }
    if (fn == "unwrap_or" && n == 2 && first_wrapped) {
      const Type inner = arg_type(0).elem ? *arg_type(0).elem : make(K::Any);
      const Code x = gen(arg(0));
      const Code other = as(arg(1), inner);
      Code out{ordered({x, other}, ctype(inner), [](const std::vector<std::string>& o) { return "cf::unwrap_or(" + o[0] + ", " + o[1] + ")"; }),
               x.effect || other.effect};
      return convert(out, inner, t, e.span);
    }

    // --- maps, bytes and slices --------------------------------------------------------------
    if ((fn == "has" || fn == "get") && n == 2 && first_kind == K::Map) {
      const Type m = arg_type(0);
      const Code entries = gen(arg(0));
      const Code key = as(arg(1), m.elem ? *m.elem : make(K::Any));
      const std::string callee = fn == "has" ? "cf::map_has" : "cf::map_get";
      const std::string gives = fn == "has" ? "bool" : "cf::Option<" + ctype(m.elem2 ? *m.elem2 : make(K::Any)) + ">";
      return {ordered({entries, key}, gives, [&](const std::vector<std::string>& o) { return callee + "(" + o[0] + ", " + o[1] + ")"; }),
              entries.effect || key.effect};
    }
    if ((fn == "keys" || fn == "values") && n == 1 && first_kind == K::Map) {
      const Code entries = gen(arg(0));
      return {"(" + entries.text + ")." + fn + "()", entries.effect};
    }
    if (fn == "bytes" && n == 1) {
      const Code x = as(arg(0), make(K::String));
      return {"cf::bytes(" + x.text + ")", x.effect};
    }
    if (fn == "text" && n == 1 && ctype(arg_type(0)) == "std::vector<std::uint8_t>") {
      const Code x = gen(arg(0));
      return {"cf::text(" + x.text + ")", x.effect};
    }
    if (fn == "slice" && n == 3 && (is_vector(ctype(arg_type(0))) || first_kind == K::String)) {
      const Code x = gen(arg(0));
      const Code from = as(arg(1), make(K::Int));
      const Code to = as(arg(2), make(K::Int));
      return {ordered({x, from, to}, ctype(arg_type(0)),
                      [&](const std::vector<std::string>& o) { return "cf::slice(" + o[0] + ", " + o[1] + ", " + o[2] + ", " + sp + ")"; }),
              true};
    }
    if (is_mutator(fn) && n >= 1) return mutation(e);

    // --- ParMap, ParSet and ParIndex: the lock-free ordered store (cf::ParOf) ------------------
    if ((fn == "par_map" || fn == "par_set") && n == 0 && t.kind == K::Par) return {ctype(t) + "()", false};
    if (n >= 1 && first_kind == K::Par && fn.rfind("Par", 0) == 0 && fn.find('.') != std::string::npos) return par_call(e, fn.substr(fn.find('.') + 1));

    // --- Atomic<Int> and Atomic<U64>: one atomic instruction each (cf::Atomic) ----------------
    if (fn == "atomic" && n == 1 && t.kind == K::Atomic && t.elem) {
      const Code x = as(arg(0), *t.elem);
      return {ctype(t) + "(" + x.text + ")", x.effect};
    }
    if (n >= 1 && first_kind == K::Atomic &&
        ((fn == "load" && n == 1) || ((fn == "store" || fn == "exchange" || fn == "fetch_add" || fn == "fetch_sub") && n == 2) ||
         (fn == "compare_exchange" && n == 3))) {
      const Type item = arg_type(0).elem ? *arg_type(0).elem : make(K::Int);
      std::vector<Code> parts{gen(arg(0))};
      for (std::size_t i = 1; i < n; ++i) parts.push_back(as(arg(i), item));
      const auto method = [&](const std::vector<std::string>& o) {
        std::string text = "(" + o[0] + ")." + fn + "(";
        for (std::size_t i = 1; i < o.size(); ++i) text += (i == 1 ? "" : ", ") + o[i];
        return text + ")";
      };
      return {ordered(parts, fn == "store" ? "cf::Unit" : ctype(item), method), true};
    }

    // --- integers of a fixed width: a conversion keeps the low bits ---------------------------
    static constexpr std::pair<std::string_view, K> casts[] = {{"u8", K::U8}, {"u16", K::U16}, {"u32", K::U32},
                                                               {"u64", K::U64}, {"i8", K::I8}, {"i16", K::I16},
                                                               {"i32", K::I32}, {"u128", K::U128}, {"i128", K::I128}};
    if (const auto cast = std::find_if(std::begin(casts), std::end(casts), [&fn](const auto& c) { return c.first == fn; });
        cast != std::end(casts) && n == 1) {
      const Type have = arg_type(0);
      Code x = gen(arg(0));
      if (!have.integral() && have.kind != K::Bool) x = convert(x, have, make(K::Int), e.span);
      return {"static_cast<" + fixed_ctype(cast->second) + ">(" + x.text + ")", x.effect};
    }

    // --- geometric queries ----------------------------------------------------------------
    static const std::set<std::string> routes = {"nearest", "hop", "refine", "take", "within", "arc", "exact"};
    if (routes.count(fn) != 0) {
      const std::size_t first = fn == "refine" || fn == "take" ? 0 : 1;
      const std::string space = first == 1 ? arg(0).text : std::string();
      std::vector<std::string> args;
      for (std::size_t i = first; i < e.args.size(); ++i) args.push_back(boxed(arg(i)).text);
      return convert({"ctx.route(" + quote(fn) + ", " + quote(space) + ", {" + join(args) + "}, " + sp + ")", true}, make(K::Any), t, e.span);
    }

    // --- qubits and quantum values --------------------------------------------------------
    qubits_ = qubits_ || fn == "qubit" || fn == "qreg";
    if (fn == "qubit") return {"ctx.qalloc(1, false, " + sp + ")", true};
    if (fn == "qreg") return {"ctx.qalloc(" + as(arg(0), make(K::Int)).text + ", true, " + sp + ")", true};
    if (fn == "expect" || fn == "prob" || fn == "q_angle_sim" || fn == "q_swap_kernel") return quantum_value(e);

    // --- built-ins on plain numbers, strings and lists: plain C++ ---------------------------
    const bool one_number = n == 1 && numeric(arg_type(0));
    static const std::set<std::string> math = {"sqrt", "sin", "cos", "tan", "asin", "acos", "atan", "exp", "log", "log2", "log10"};
    if (math.count(fn) != 0 && one_number) {
      const Code x = as(arg(0), make(K::Float));
      return {"std::" + fn + "(" + x.text + ")", x.effect};
    }
    // --- an F32: worked out as a double, then rounded, as the interpreter does ----------------
    const bool one_f32 = n == 1 && arg_type(0).kind == K::F32;
    const auto widened = [](const std::string& x) { return "static_cast<double>(" + x + ")"; };
    if (math.count(fn) != 0 && one_f32) {
      const Code x = gen(arg(0));
      return {"static_cast<float>(std::" + fn + "(" + widened(x.text) + "))", x.effect};
    }
    static const std::set<std::string> f32_pairs = {"atan2", "hypot", "fmod", "pow", "min", "max"};
    if (f32_pairs.count(fn) != 0 && n == 2 && arg_type(0).kind == K::F32 && arg_type(1).kind == K::F32) {
      const Code x = gen(arg(0));
      const Code y = gen(arg(1));
      const std::string callee = fn == "min" ? "cf::min2" : fn == "max" ? "cf::max2" : "std::" + fn;
      return {ordered({x, y}, "float", [&](const std::vector<std::string>& o) {
                return "static_cast<float>(" + callee + "(" + widened(o[0]) + ", " + widened(o[1]) + "))";
              }),
              x.effect || y.effect};
    }
    if (fn == "abs" && one_f32) {
      const Code x = gen(arg(0));
      return {"std::fabs(" + x.text + ")", x.effect};
    }
    if ((fn == "floor" || fn == "ceil" || (fn == "round" && n == 1)) && one_f32) {
      const Code x = gen(arg(0));
      return {"cf::int_of(std::" + fn + "(" + widened(x.text) + "), " + sp + ")", true};
    }
    if ((fn == "is_finite" || fn == "is_nan") && one_f32) {
      const Code x = gen(arg(0));
      return {std::string("static_cast<bool>(std::") + (fn == "is_nan" ? "isnan(" : "isfinite(") + x.text + "))", x.effect};
    }
    if (fn == "f32" && n == 1) {
      const Type have = arg_type(0);
      if (have.kind == K::F32) return gen(arg(0));
      if (have.kind == K::Bool) {
        const Code x = gen(arg(0));
        return {"(" + x.text + " ? 1.0f : 0.0f)", x.effect};
      }
      if (have.integral() || have.kind == K::Float) {  // by way of a double, as the interpreter does
        const Code x = gen(arg(0));
        return {"static_cast<float>(" + widened(x.text) + ")", x.effect};
      }
    }
    if (fn == "f32_bits" && one_f32) {
      const Code x = gen(arg(0));
      return {"conforma::f32_bits(" + widened(x.text) + ")", x.effect};
    }
    if (fn == "f32_from_bits" && n == 1 && arg_type(0).kind == K::U32) {
      const Code x = gen(arg(0));
      return {"static_cast<float>(conforma::f32_from_bits(static_cast<std::uint32_t>(" + x.text + ")))", x.effect};
    }
    if ((fn == "atan2" || fn == "hypot" || fn == "fmod") && n == 2 && numeric(arg_type(0)) && numeric(arg_type(1))) {
      const Code x = as(arg(0), make(K::Float));
      const Code y = as(arg(1), make(K::Float));
      return {ordered({x, y}, "double", [&](const std::vector<std::string>& o) { return "std::" + fn + "(" + o[0] + ", " + o[1] + ")"; }),
              x.effect || y.effect};
    }
    if ((fn == "is_finite" || fn == "is_nan") && one_number) {
      const Code x = as(arg(0), make(K::Float));
      return {std::string("static_cast<bool>(std::") + (fn == "is_nan" ? "isnan(" : "isfinite(") + x.text + "))", x.effect};
    }
    if ((fn == "mantissa" || fn == "exponent") && one_number) {
      const Code x = as(arg(0), make(K::Float));
      return {std::string("conforma::float_") + fn + "(" + x.text + ")", x.effect};
    }
    if (fn == "ldexp" && n == 2 && numeric(arg_type(0)) && arg_type(1).kind == K::Int) {
      const Code x = as(arg(0), make(K::Float));
      const Code p = gen(arg(1));
      return {ordered({x, p}, "double", [](const std::vector<std::string>& o) { return "conforma::float_scaled(" + o[0] + ", " + o[1] + ")"; }),
              x.effect || p.effect};
    }
    if (fn == "float_bits" && n == 1 && arg_type(0).kind == K::Float) {
      const Code x = gen(arg(0));
      return {"conforma::float_bits(static_cast<double>(" + x.text + "))", x.effect};
    }
    if (fn == "float_from_bits" && n == 1 && arg_type(0).kind == K::U64) {
      const Code x = gen(arg(0));
      return {"conforma::float_from_bits(static_cast<std::uint64_t>(" + x.text + "))", x.effect};
    }
    if ((fn == "count_ones" || fn == "leading_zeros" || fn == "trailing_zeros") && n == 1 && arg_type(0).wide()) {
      const Code x = gen(arg(0));
      return {"cf::wide_" + fn + "(static_cast<cf::uint128>(" + x.text + "))", x.effect};
    }
    if ((fn == "rotate_left" || fn == "rotate_right") && n == 2 && arg_type(0).wide() && arg_type(1).kind == K::Int) {
      const Code x = gen(arg(0));
      const Code by = gen(arg(1));
      const std::string t = ctype(arg_type(0));
      const std::string left = fn == "rotate_left" ? "true" : "false";
      return {ordered({x, by}, t, [&](const std::vector<std::string>& o) { return "cf::wide_rotate<" + t + ">(" + o[0] + ", " + o[1] + ", " + left + ")"; }),
              x.effect || by.effect};
    }
    if ((fn == "count_ones" || fn == "leading_zeros" || fn == "trailing_zeros") && n == 1 && arg_type(0).integral()) {
      const Code x = gen(arg(0));
      const std::string op = fn == "count_ones" ? "popcount" : fn == "leading_zeros" ? "countl_zero" : "countr_zero";
      return {"static_cast<std::int64_t>(std::" + op + "(cf::bits_of(static_cast<" + ctype(arg_type(0)) + ">(" + x.text + "))))", x.effect};
    }
    if ((fn == "rotate_left" || fn == "rotate_right") && n == 2 && arg_type(0).integral() && arg_type(1).kind == K::Int) {
      const Code x = gen(arg(0));
      const Code by = gen(arg(1));
      const std::string t = ctype(arg_type(0));
      const std::string left = fn == "rotate_left" ? "true" : "false";
      return {ordered({x, by}, t, [&](const std::vector<std::string>& o) { return "cf::rotate<" + t + ">(" + o[0] + ", " + o[1] + ", " + left + ")"; }),
              x.effect || by.effect};
    }
    if (fn == "parse_float" && n == 1 && arg_type(0).kind == K::String) {
      const Code x = gen(arg(0));
      return {"cf::parse_float(" + x.text + ")", x.effect};
    }
    if ((fn == "fixed" || (fn == "str" && n == 2)) && n == 2 && (numeric(arg_type(0)) || arg_type(0).kind == K::F32) && arg_type(1).kind == K::Int) {
      const Code x = as(arg(0), make(K::Float));
      const Code d = gen(arg(1));
      const std::string callee = fn == "fixed" ? "conforma::fixed_text" : "conforma::float_text";
      return {ordered({x, d}, "std::string", [&](const std::vector<std::string>& o) { return callee + "(" + o[0] + ", " + o[1] + ")"; }),
              x.effect || d.effect};
    }
    if (fn == "shortest" && n == 1 && (numeric(arg_type(0)) || arg_type(0).kind == K::F32)) {
      const Code x = as(arg(0), make(K::Float));
      return {"conforma::shortest_text(" + x.text + ")", x.effect};
    }
    if (fn == "abs" && one_number) {
      const Code x = gen(arg(0));
      return {(arg_type(0).kind == K::Int ? "cf::iabs(" : "std::fabs(") + x.text + ")", x.effect};
    }
    if ((fn == "floor" || fn == "ceil" || (fn == "round" && n == 1)) && one_number) {
      const Code x = as(arg(0), make(K::Float));
      return {"cf::int_of(std::" + fn + "(" + x.text + "), " + sp + ")", true};
    }
    if (fn == "round" && n == 2 && numeric(arg_type(0)) && arg_type(1).kind == K::Int) {
      const Code x = as(arg(0), make(K::Float));
      const Code d = gen(arg(1));
      return {ordered({x, d}, "double", [](const std::vector<std::string>& o) { return "cf::round_to(" + o[0] + ", " + o[1] + ")"; }), x.effect || d.effect};
    }
    if ((fn == "min" || fn == "max") && n == 2 && arg_type(0).fixed() && arg_type(0).kind == arg_type(1).kind) {
      const Code x = gen(arg(0));
      const Code y = gen(arg(1));
      const std::string callee = fn == "min" ? "cf::min2" : "cf::max2";
      return {ordered({x, y}, ctype(arg_type(0)), [&](const std::vector<std::string>& o) { return callee + "(" + o[0] + ", " + o[1] + ")"; }), x.effect || y.effect};
    }
    if ((fn == "min" || fn == "max" || fn == "pow") && n == 2 && numeric(arg_type(0)) && numeric(arg_type(1))) {
      const bool ints = fn != "pow" && arg_type(0).kind == K::Int && arg_type(1).kind == K::Int;
      const Type side = ints ? make(K::Int) : make(K::Float);
      const Code x = as(arg(0), side);
      const Code y = as(arg(1), side);
      const std::string callee = fn == "pow" ? "std::pow" : fn == "min" ? "cf::min2" : "cf::max2";
      return {ordered({x, y}, ctype(side), [&](const std::vector<std::string>& o) { return callee + "(" + o[0] + ", " + o[1] + ")"; }), x.effect || y.effect};
    }
    if (fn == "int" && n == 1) {
      const Code x = gen(arg(0));
      if (arg_type(0).kind == K::Int) return x;
      if (arg_type(0).fixed()) return {"static_cast<std::int64_t>(" + x.text + ")", x.effect};  // the same bits for a U64
      if (arg_type(0).kind == K::Float) return {"cf::int_of(" + x.text + ", " + sp + ")", true};
      if (arg_type(0).kind == K::F32) return {"cf::int_of(static_cast<double>(" + x.text + "), " + sp + ")", true};
      if (arg_type(0).kind == K::Bool) return {"(" + x.text + " ? INT64_C(1) : INT64_C(0))", x.effect};
    }
    if (fn == "float" && n == 1) {
      const Code x = gen(arg(0));
      if (arg_type(0).kind == K::Float) return x;
      if (arg_type(0).integral() || arg_type(0).kind == K::F32) return {"static_cast<double>(" + x.text + ")", x.effect};
      if (arg_type(0).kind == K::Bool) return {"(" + x.text + " ? 1.0 : 0.0)", x.effect};
    }
    if (fn == "str" && n == 1) {
      const Code x = gen(arg(0));
      return {"cf::str(" + x.text + ")", x.effect};
    }
    if (fn == "print") {
      std::vector<Code> args;
      for (const ExprPtr& a : e.args) args.push_back(gen(*a));
      return {ordered(args, "cf::Unit", [](const std::vector<std::string>& o) {
                std::string text;
                for (std::size_t i = 0; i < o.size(); ++i) text += std::string(i == 0 ? "" : " + \" \" + ") + "cf::str(" + o[i] + ")";
                return "(ctx.print(" + (text.empty() ? std::string("std::string()") : text) + "), cf::Unit{})";
              }), true};
    }
    if (fn == "len" && n == 1 && (is_vector(ctype(arg_type(0))) || arg_type(0).kind == K::String || arg_type(0).kind == K::Map)) {
      const Code x = gen(arg(0));
      return {"cf::len(" + x.text + ")", x.effect};
    }
    // dot and norm are fused kernels always (see fused): they never come here.
    if (fn == "push" && n == 2 && is_vector(ctype(arg_type(0)))) {
      const Code list = gen(arg(0));
      const Code item = as(arg(1), elem_of(arg_type(0)));
      Code out{ordered({list, item}, ctype(arg_type(0)), [](const std::vector<std::string>& o) { return "cf::push(" + o[0] + ", " + o[1] + ")"; }), list.effect || item.effect};
      return convert(out, arg_type(0), t, e.span);
    }
    if (fn == "fail" && n == 1) {
      const Code text = as(arg(0), make(K::String));
      return {"(cf::fail(" + text.text + ", " + sp + "), cf::Unit{})", true};
    }
    if (fn == "assert" && (n == 1 || n == 2)) {
      std::vector<Code> args = {as(arg(0), make(K::Bool))};
      if (n == 2) args.push_back(as(arg(1), make(K::String)));
      return {ordered(args, "cf::Unit", [&](const std::vector<std::string>& o) { return "cf::check(" + join(o) + ", " + sp + ")"; }), true};
    }

    // --- the clocks: read where the call stands, in order with everything around it --------------
    if ((fn == "clock_ns" || fn == "unix_ms") && n == 0) return {"cf::" + fn + "()", true};

    // --- typed binary records: the layout of the type is read once, where the call stands -----
    if ((fn == "pack" || fn == "unpack") && n == 1) {
      const Type packed = fn == "pack" ? arg_type(0) : (t.elem ? *t.elem : make(K::Any));
      const std::string layout = "([]() -> const Value& { static const Value shape = cf::layout(" + quote(pack_layout(packed, info_)) +
                                 "); return shape; }())";
      return convert({built_in(fn, builtin_args({take(arg(0), make(K::Any)).text, layout}), sp), true},
                     make(K::Any), t, e.span);
    }

    // --- everything else is the engine's: the interpreter's built-in --------------------------
    // An argument read for the last time moves into its box (`take`); the boxes are read where they are made: a list
    // of bytes is not copied on its way in.
    std::vector<std::string> args;
    for (const ExprPtr& a : e.args) args.push_back(take(*a, make(K::Any)).text);
    return convert({built_in(fn, builtin_args(args), sp), true}, make(K::Any), t, e.span);
  }

  // --- statements ---------------------------------------------------------------------------
  void block(const Block& b) {
    scopes_.emplace_back();
    ++indent_;
    for (const auto& s : b.stmts) stmt(*s);
    release_scope(scopes_.back(), b.span);
    --indent_;
    scopes_.pop_back();
  }

  /// The statements of a box or a durationof: one scope, nothing released.
  void straight(const Block& b) {
    scopes_.emplace_back();
    for (const auto& s : b.stmts) stmt(*s);
    scopes_.pop_back();
  }

  void quantum_stmt(const Stmt& s) {
    const std::string sp = span(s.span);
    line("{");
    ++indent_;
    qubits_ = true;
    line("cf::QStmt q_;");
    const auto operands = [&] {
      for (const ExprPtr& o : s.operands) line("q_.operands.push_back(" + boxed(*o).text + ");");
    };
    const auto param = [&](const Expr& e) {
      const Type t = type_of(e);
      const Code x = gen(e);
      line("q_.params.push_back(cf::number(" + x.text + ", " + span(e.span) + "));");
      (void)t;
    };
    switch (s.kind) {
      case Stmt::Kind::Gate: {
        const std::string canonical = quantum::canonical_gate_name(s.name);
        line("q_.kind = conforma::quantum::Instr::Kind::Gate;");
        line("q_.name = " + quote(quantum::find_builtin(canonical) != nullptr ? canonical : s.name) + ";");
        for (const Modifier& m : s.mods) {
          std::string kind = "Ctrl";
          if (m.kind == Modifier::Kind::NegCtrl) kind = "NegCtrl";
          if (m.kind == Modifier::Kind::Inv) kind = "Inv";
          if (m.kind == Modifier::Kind::Pow) kind = "Pow";
          std::string k = "1.0";
          std::string count = "1";
          if (m.kind == Modifier::Kind::Pow) {
            k = "cf::number(" + gen(*m.arg).text + ", " + span(m.arg->span) + ")";
          } else if (m.arg && m.kind != Modifier::Kind::Inv) {
            count = std::to_string(static_cast<std::uint32_t>(m.arg->integer));
          }
          line("q_.mods.push_back(conforma::quantum::Modifier{conforma::quantum::Modifier::Kind::" + kind + ", " + k + ", " + count + "});");
        }
        for (const ExprPtr& a : s.args) param(*a);
        operands();
        break;
      }
      case Stmt::Kind::Reset:
        line("q_.kind = conforma::quantum::Instr::Kind::Reset;");
        operands();
        break;
      case Stmt::Kind::Barrier:
        line("q_.kind = conforma::quantum::Instr::Kind::Barrier;");
        operands();
        break;
      case Stmt::Kind::Delay:
        line("q_.kind = conforma::quantum::Instr::Kind::Delay;");
        param(*s.value);
        operands();
        break;
      default:  // Channel
        line("q_.kind = conforma::quantum::Instr::Kind::Channel;");
        line("q_.name = " + quote(s.name) + ";");
        param(*s.value);
        operands();
        break;
    }
    line("ctx.quantum(q_, " + sp + ");");
    --indent_;
    line("}");
  }

  /// The place a name is assigned to: a variable of the function, or actor state.
  std::string place(const std::string& name, Type& type) const {
    if (const Local* local = lookup(name)) {
      type = local->type;
      return local->cpp;
    }
    // Else actor state: the checker lets nothing else be assigned.
    assert(actor_ != nullptr && actor_->state.count(name) != 0);
    type = actor_->state.at(name);
    return "s_" + name;
  }

  /// Sends the waiting quantum instructions, where this body can have left any.
  void settle() {
    if (!quiet_) line("ctx.settle_pending();");
  }

  /// A `try` that is the whole value of a statement. Writes the test and the early
  /// return, and gives the C++ expression of the value inside.
  std::string try_first(const Expr& e, bool by_reference) {
    const Code x = gen(*e.args[0]);
    const std::string name = temp("t");
    // A value of its own (what a call gave) is moved out, into the variable or out of the function.
    const bool own = !(by_reference && x.stable);
    line(std::string(own ? "auto " : "const auto& ") + name + " = " + x.text + ";");
    const std::string held = own ? "std::move(" + name + ")" : name;
    line("if (!cf::holds(" + name + ")) {");
    ++indent_;
    release_all();
    settle();
    line("return cf::leave<" + ctype(ret_) + ">(" + held + ");");
    --indent_;
    line("}");
    return "cf::held(" + held + ")";
  }

  /// `xs[i] = v;`, `s.field = v;`, `m[key] = v;` and their `op=` forms. The indexes and
  /// keys come first, left to right; then the value; then the place is checked and written.
  void assign_place(const Stmt& s) {
    PlaceCode p = build_place(*s.target, s.span);
    const Expr& v = *s.value;
    const bool tries = s.op.empty() && v.kind == Expr::Kind::Try;
    const bool braces = !p.prelude.empty() || tries || !s.op.empty();
    if (braces) {
      line("{");
      ++indent_;
    }
    for (const std::string& l : p.prelude) line(l);
    if (!s.op.empty()) {
      // `place op= v`: the place is read first, then v, then the place is written.
      const std::string slot = temp("slot");
      line("auto&& " + slot + " = " + p.text + ";");
      const Code operand = gen(v);
      if (s.op == "+" && p.type.kind == K::String && type_of(v).kind == K::String) {
        line(slot + " += " + operand.text + ";");
      } else {
        line(slot + " = " + operate(s.op, {slot, false, true}, p.type, operand, type_of(v), p.type, s.span).text + ";");
      }
    } else {
      Code value = tries ? convert({try_first(v, false), false}, type_of(v), p.type, s.span) : take(v, p.type);
      // A value that lives in a variable is copied out first: writing the place may move
      // what it is a part of (a map that grows), or replace what holds it.
      if (value.stable && !is_scalar(ctype(p.type)) && (p.entry || root_name(v) == root_name(*s.target))) {
        const std::string copy = temp("copy");
        if (!braces) {
          line("{ auto " + copy + " = " + value.text + "; " + (p.entry ? p.entries + ".slot(" + p.key + ")" : p.text) + " = std::move(" + copy + "); }");
          return;
        }
        line("auto " + copy + " = " + value.text + ";");
        value.text = "std::move(" + copy + ")";
      }
      // Only a direct `m[key] = v` adds an entry to a map.
      line((p.entry ? p.entries + ".slot(" + p.key + ")" : p.text) + " = " + value.text + ";");
    }
    if (braces) {
      --indent_;
      line("}");
    }
  }

  void stmt(const Stmt& s) {
    const std::string sp = span(s.span);
    switch (s.kind) {
      case Stmt::Kind::Let:
      case Stmt::Kind::Var: {
        const auto found = info_.var_types.find(&s);
        const Type type = found != info_.var_types.end() ? found->second : (s.value ? type_of(*s.value) : make(K::Any));
        const bool global = body_ == Body::Main && scopes_.size() == 1;  // lives as long as the program
        std::string init;
        if (!s.value) {
          init = "Value(conforma::DurationV{-1.0})";  // a stretch: its length is found inside a box
        } else if (s.value->kind == Expr::Kind::Try) {
          init = convert({try_first(*s.value, true), false}, type_of(*s.value), type, s.span).text;
        } else if (affine(type) && s.value->kind == Expr::Kind::Ident) {
          init = "cf::take(" + gen(*s.value).text + ")";  // the qubit moves: the old name holds nothing
        } else {
          init = take(*s.value, type).text;
        }
        if (s.name == "_" && s.kind == Stmt::Kind::Let && !affine(type)) {  // evaluated and not kept
          line("(void)(" + init + ");");
          break;
        }
        const std::string name = fresh(s.name);
        line(ctype(type) + " " + name + " = " + init + ";");
        bind(s.name, name, type, !global, s.kind == Stmt::Kind::Let);
        scopes_.back()[s.name].decl = &s;
        break;
      }
      case Stmt::Kind::Assign: {
        if (s.target) {
          assign_place(s);
          break;
        }
        Type type;
        const std::string target = place(s.name, type);
        const Expr& v = *s.value;
        if (!s.op.empty()) {  // `x op= v`
          const Code operand = gen(v);
          if (s.op == "+" && type.kind == K::String && type_of(v).kind == K::String) {
            line(target + " += " + operand.text + ";");  // grows the string where it is
          } else {
            line(target + " = " + operate(s.op, {target, false, true}, type, operand, type_of(v), type, s.span).text + ";");
          }
          break;
        }
        // `xs = push(xs, item);` grows the list in place.
        if (v.kind == Expr::Kind::Call && v.text == "push" && info_.funcs.count("push") == 0 && v.args.size() == 2 &&
            v.args[0]->kind == Expr::Kind::Ident && v.args[0]->text == s.name && is_vector(ctype(type)) &&
            ctype(type_of(*v.args[0])) == ctype(type) && ctype(type_of(v)) == ctype(type)) {
          line(target + ".push_back(" + take(*v.args[1], elem_of(type)).text + ");");
          break;
        }
        if (v.kind == Expr::Kind::Try) {
          line("{");
          ++indent_;
          const std::string held = try_first(v, false);
          line(target + " = " + convert({held, false}, type_of(v), type, s.span).text + ";");
          --indent_;
          line("}");
          break;
        }
        // `x = x;` keeps x as it is: a value moved into itself would be lost.
        const Code value = v.kind == Expr::Kind::Ident && v.text == s.name ? as(v, type) : take(v, type);
        if (value.stable && v.kind != Expr::Kind::Ident && root_name(v) == s.name && !is_scalar(ctype(type))) {
          // A part of the variable becomes the variable: it is copied out before the old value goes.
          const std::string copy = temp("copy");
          line("{ auto " + copy + " = " + value.text + "; " + target + " = std::move(" + copy + "); }");
          break;
        }
        line(target + " = " + value.text + ";");
        break;
      }
      case Stmt::Kind::Break:
      case Stmt::Kind::Continue: {
        // The qubits of the blocks being left go back first.
        const std::size_t depth = loop_depths_.empty() ? scopes_.size() : loop_depths_.back();
        for (std::size_t i = scopes_.size(); i > depth; --i) release_scope(scopes_[i - 1], s.span);
        line(s.kind == Stmt::Kind::Break ? "break;" : "continue;");
        break;
      }
      case Stmt::Kind::Match: {
        const Type subject = type_of(*s.value);
        const Code x = gen(*s.value);
        // A case may change the variable it looks into: then it reads the value as it was.
        std::set<std::string> written;
        for (const MatchArm& arm : s.arms) {
          if (arm.body) written_roots(*arm.body, written);
        }
        const std::string root = root_name(*s.value);
        const bool in_place = x.stable && !root.empty() && lookup(root) != nullptr && written.count(root) == 0;
        const std::string m = temp("m");
        line("{");
        ++indent_;
        const Stmt* owns = owns_subject(s) ? &s : nullptr;  // the value is the statement's: a case's names may take its parts
        line(std::string(in_place ? "const auto& " : owns != nullptr ? "auto " : "const auto ") + m + " = " + x.text + ";");
        if (has_guard(s.arms)) {
          // Each case a test of its own, tried in turn (see the `match` that gives a value); the
          // case that runs goes to the end of the `match`.
          const std::string done = temp("matched");
          for (const MatchArm& arm : s.arms) {
            std::vector<Bound> held;
            line(arm.takes_all() ? std::string("{") : "if (" + case_cond(arm, subject, m, held) + ") {");
            scopes_.emplace_back();
            ++indent_;
            bind_held(held);
            if (arm.guard) {
              line("if (" + as(*arm.guard, make(K::Bool)).text + ") {");
              ++indent_;
            }
            if (arm.body) {
              for (const auto& inner : arm.body->stmts) stmt(*inner);
            }
            release_scope(scopes_.back(), arm.span);
            line("goto " + done + ";");
            if (arm.guard) {
              --indent_;
              line("}");
            }
            --indent_;
            scopes_.pop_back();
            line("}");
          }
          line(done + ":;");
          --indent_;
          line("}");
          break;
        }
        bool first = true;
        for (const MatchArm& arm : s.arms) {
          std::vector<Bound> held;
          if (arm.takes_all()) {
            line(first ? "{" : "} else {");
          } else {
            line((first ? "if (" : "} else if (") + case_cond(arm, subject, m, held) + ") {");
          }
          first = false;
          scopes_.emplace_back();
          ++indent_;
          bind_held(held, owns);
          if (arm.body) {
            for (const auto& inner : arm.body->stmts) stmt(*inner);
          }
          release_scope(scopes_.back(), arm.span);
          --indent_;
          scopes_.pop_back();
        }
        if (!first) line("}");
        --indent_;
        line("}");
        break;
      }
      case Stmt::Kind::If: {
        line("if (" + as(*s.value, make(K::Bool)).text + ") {");
        block(*s.body);
        if (s.orelse) {
          line("} else {");
          block(*s.orelse);
        }
        line("}");
        break;
      }
      case Stmt::Kind::While: {
        line("while (" + as(*s.value, make(K::Bool)).text + ") {");
        loop_depths_.push_back(scopes_.size());
        block(*s.body);
        loop_depths_.pop_back();
        line("}");
        break;
      }
      case Stmt::Kind::ForRange: {
        if (fill_loop(s)) break;
        const std::string from = as(*s.value, make(K::Int)).text;
        const std::string to = as(*s.value2, make(K::Int)).text;
        const std::string name = fresh(s.name);
        const std::string end = temp("end");
        line("for (std::int64_t " + name + " = " + from + ", " + end + " = " + to + "; " + name + " < " + end + "; ++" + name + ") {");
        loop_depths_.push_back(scopes_.size());
        scopes_.emplace_back();
        bind(s.name, name, make(K::Int), false, true);
        ++indent_;
        for (const auto& inner : s.body->stmts) stmt(*inner);
        release_scope(scopes_.back(), s.span);
        --indent_;
        scopes_.pop_back();
        loop_depths_.pop_back();
        line("}");
        break;
      }
      case Stmt::Kind::ForIn: {
        const Type list_type = type_of(*s.value);
        // The checker gives the loop's name the type of the list's items (or Any, for a value whose
        // type is known only as the program runs).
        const Type item = info_.var_types.at(&s);
        assert(!is_vector(ctype(list_type)) || ctype(item) == ctype(elem_of(list_type)));
        const std::string list = temp("list");
        const std::string at = temp("i");
        const std::string count = temp("n");
        const std::string name = fresh(s.name);
        line("{");
        ++indent_;
        std::set<std::string> written;
        written_roots(*s.body, written);
        const std::size_t walks = entries_at_.size();
        // A place the body never changes is walked where it is.
        const auto unchanged = [&](const Expr& place, const Code& walked) {
          const std::string root = root_name(place);
          return walked.stable && !root.empty() && lookup(root) != nullptr && written.count(root) == 0;
        };
        // `bytes(s)`, `keys(m)` and `values(m)` make a list only to walk it: the loop walks the string or the map instead.
        const Expr& over = *s.value;
        const bool built_in = over.kind == Expr::Kind::Call && over.args.size() == 1 && over.args[0]->kind != Expr::Kind::InOut &&
                              info_.funcs.count(over.text) == 0 && lookup(over.text) == nullptr;
        const Type first = built_in ? type_of(*over.args[0]) : make(K::Error);
        if (built_in && over.text == "bytes" && first.kind == K::String && is_vector(ctype(list_type))) {
          const Code walked = as(*over.args[0], first);
          line(std::string(unchanged(*over.args[0], walked) ? "const std::string& " : "const std::string ") + list + " = " + walked.text + ";");
          line("for (std::size_t " + at + " = 0, " + count + " = " + list + ".size(); " + at + " < " + count + "; ++" + at + ") {");
          ++indent_;
          const std::string read = "static_cast<std::uint8_t>(" + list + "[" + at + "])";
          line("const " + ctype(item) + " " + name + " = " + read + ";");
        } else if (built_in && (over.text == "keys" || over.text == "values") && first.kind == K::Map && ctype(first).rfind("cf::Map<", 0) == 0) {
          const Code walked = gen(*over.args[0]);
          const bool in_place = unchanged(*over.args[0], walked);
          const bool keys = over.text == "keys";
          const std::string c = ctype(item);
          std::string read;
          if (walked.stable && !in_place) {  // the body changes the map: the loop walks a copy of its keys or values, as it is now
            line("const auto " + list + " = (" + walked.text + ")." + over.text + "();");
            line("for (std::size_t " + at + " = 0, " + count + " = " + list + ".size(); " + at + " < " + count + "; ++" + at + ") {");
            ++indent_;
            read = list + "[" + at + "]";
          } else {  // a map in a place the body never changes, or one made for the loop
            line(std::string(in_place ? "const auto& " : "const auto ") + list + " = " + walked.text + ";");
            line("for (std::size_t " + at + " = 0, " + count + " = " + list + ".positions(); " + at + " < " + count + "; ++" + at + ") {");
            ++indent_;
            line("if (" + list + ".gone(" + at + ")) continue;");
            read = list + (keys ? ".key_at(" : ".value_at(") + at + ")";
          }
          line((is_scalar(c) ? "const " + c + " " : "const " + c + "& ") + name + " = " + read + ";");
          // `m[k]` in the body, with `k` this key and `m` this map, is the entry the walk is at.
          if (keys && in_place) entries_at_.push_back({walked.text, name, list + ".value_at(" + at + ")"});
        } else if (is_vector(ctype(list_type))) {
          // The loop walks the list as it is now. A list in a variable the body never changes is walked in place.
          const Code walked = gen(*s.value);
          const bool in_place = unchanged(*s.value, walked);
          line(std::string(in_place ? "const auto& " : "const auto ") + list + " = " + walked.text + ";");
          line("for (std::size_t " + at + " = 0, " + count + " = " + list + ".size(); " + at + " < " + count + "; ++" + at + ") {");
          ++indent_;
          const std::string c = ctype(item);
          const std::string read = list + "[" + at + "]";
          line((is_scalar(c) ? "const " + c + " " : "const " + c + "& ") + name + " = " + read + ";");
        } else {
          line("const Value " + list + " = " + boxed(*s.value).text + ";");
          line("const std::int64_t " + count + " = cf::from<std::int64_t>(ctx.builtin(\"len\", {" + list + "}, " + sp + "), " + sp + ");");
          line("for (std::int64_t " + at + " = 0; " + at + " < " + count + "; ++" + at + ") {");
          ++indent_;
          line("const " + ctype(item) + " " + name + " = " +
               convert({"ctx.index(" + list + ", Value(" + at + "), " + sp + ")", true}, make(K::Any), item, s.span).text + ";");
        }
        loop_depths_.push_back(scopes_.size());
        scopes_.emplace_back();
        bind(s.name, name, item, false, true);
        for (const auto& inner : s.body->stmts) stmt(*inner);
        release_scope(scopes_.back(), s.span);
        scopes_.pop_back();
        loop_depths_.pop_back();
        entries_at_.resize(walks);
        --indent_;
        line("}");
        --indent_;
        line("}");
        break;
      }
      case Stmt::Kind::Return: {
        if (!s.value) {
          release_all();
          settle();
          line("return cf::Unit{};");
          break;
        }
        const bool moves = affine(type_of(*s.value)) && s.value->kind == Expr::Kind::Ident;
        const bool quiet = quiet_ && !holds_qubits();
        // `return x;` of a variable of the function's own type: C++ moves it already.
        const bool plain = quiet && s.value->kind == Expr::Kind::Ident && ctype(type_of(*s.value)) == ctype(ret_);
        const std::string value = moves ? "cf::take(" + gen(*s.value).text + ")" : plain ? as(*s.value, ret_).text : take(*s.value, ret_).text;
        if (quiet) {  // nothing to release, nothing waiting
          line("return " + value + ";");
          break;
        }
        line("{");
        ++indent_;
        line(ctype(ret_) + " result_ = " + value + ";");
        release_all();
        settle();
        line("return result_;");
        --indent_;
        line("}");
        break;
      }
      case Stmt::Kind::ExprStmt: {
        if (s.value->kind == Expr::Kind::Try) {
          line("{");
          ++indent_;
          (void)try_first(*s.value, false);
          --indent_;
          line("}");
          break;
        }
        line(gen(*s.value).text + ";");
        break;
      }
      case Stmt::Kind::Tell: {
        std::vector<Code> operands = {boxed(*s.value)};
        for (Code& c : message_args(type_of(*s.value), s.name, s.args, 0)) operands.push_back(std::move(c));
        const std::string name = quote(s.name);
        line(ordered(operands, "void", [&](const std::vector<std::string>& o) { return "ctx.tell(" + o[0] + ", " + name + ", {" + join(o, 1) + "}, " + sp + ")"; }) + ";");
        break;
      }
      case Stmt::Kind::Gate:
      case Stmt::Kind::Reset:
      case Stmt::Kind::Delay:
      case Stmt::Kind::Barrier:
      case Stmt::Kind::Channel: quantum_stmt(s); break;
      case Stmt::Kind::Box: {
        qubits_ = true;
        line("ctx.box_begin(" + boxed(*s.value).text + ", " + sp + ");");
        straight(*s.body);
        line("ctx.box_end(" + sp + ");");
        break;
      }
    }
  }

  // --- functions, actors, the top level -----------------------------------------------------
  static std::string param_decl(const Type& type, const std::string& name, bool inout) {
    const std::string c = ctype(type);
    if (inout) return c + "& " + name;  // the caller's own variable
    // A qubit is held by value: the function may move it on. Everything else that is not a
    // plain number is read in place; a parameter is never assigned.
    if (is_scalar(c) || affine(type)) return c + " " + name;
    return "const " + c + "& " + name;
  }

  /// A function written in C++ (`extern`): a function of the program, as every other, that
  /// calls it with its arguments as they are held (`inout` ones as references to the caller's
  /// variables) and gives back what it gives, made the type the declaration states. An
  /// exception it throws is a run-time error at the declaration.
  void external(const FuncDecl& fn, const FuncSig& sig, const std::string& name) {
    line(signature(fn, sig, name, true) + " {");
    ++indent_;
    line("(void)ctx;");
    std::string args;
    for (std::size_t i = 0; i < fn.params.size(); ++i) args += (i == 0 ? "" : ", ") + first_name(fn.params[i].name);
    const std::string call = fn.cpp_name + "(" + args + ")";
    line("try {");
    if (sig.ret.kind == K::Unit) {
      line("  " + call + ";");
      line("  return {};");
    } else {
      line("  return static_cast<" + ctype(sig.ret) + ">(" + call + ");");
    }
    line("} catch (const cf::Failure&) {");
    line("  throw;");
    line("} catch (const std::exception& e) {");
    line("  cf::fail(std::string(\"the C++ function `" + fn.cpp_name + "` failed: \") + e.what(), " + span(fn.span) + ");");
    line("}");
    --indent_;
    line("}");
  }

  std::string signature(const FuncDecl& fn, const FuncSig& sig, const std::string& name, bool is_static) const {
    std::string out = std::string(is_static ? "static " : "") + ctype(sig.ret) + " " + name + "(cf::Ctx& ctx";
    for (std::size_t i = 0; i < fn.params.size(); ++i) out += ", " + param_decl(sig.params[i].second, first_name(fn.params[i].name), sig.lends(i));
    return out + ")";
  }

  /// The variable a place starts at when the way to it is fields only (`xs`, `t.rows`), else "".
  static std::string field_root(const Expr& place) {
    if (place.kind == Expr::Kind::Ident) return place.text;
    return place.kind == Expr::Kind::Field ? field_root(*place.args[0]) : std::string();
  }

  /// Is `e` the same each time round a loop that writes only `written` and whose name is `name`: a number, a Bool, a
  /// variable that holds one, a conversion of one to an integer type, or an empty list? None can fail or do anything.
  bool same_each_time(const Expr& e, const std::string& name, const std::set<std::string>& written) const {
    switch (e.kind) {
      case Expr::Kind::Int:
      case Expr::Kind::Float:
      case Expr::Kind::Bool: return true;
      case Expr::Kind::List: return e.args.empty();
      case Expr::Kind::Ident: {
        if (e.text == name || written.count(e.text) != 0 || lookup(e.text) == nullptr) return false;
        const Type t = type_of(e);
        return t.integral() || t.floating() || t.is(K::Bool);
      }
      case Expr::Kind::Unary: return e.text == "-" && (e.args[0]->kind == Expr::Kind::Int || e.args[0]->kind == Expr::Kind::Float);
      case Expr::Kind::Call: {
        static const std::set<std::string> widths = {"u8", "u16", "u32", "u64", "i8", "i16", "i32"};
        return e.args.size() == 1 && widths.count(e.text) != 0 && info_.funcs.count(e.text) == 0 && lookup(e.text) == nullptr &&
               type_of(*e.args[0]).integral() && same_each_time(*e.args[0], name, written);
      }
      default: return false;
    }
  }

  /// `for i in from .. to { append(xs, 0); append(t.rows, x); }`: every statement of the body appends what is the same each
  /// time round to a list of its own. Each list then gets its copies at once (cf::append_copies). False, having written
  /// nothing, for any other loop.
  bool fill_loop(const Stmt& s) {
    if (s.body->stmts.empty()) return false;
    std::set<std::string> written;
    written_roots(*s.body, written);
    std::set<std::string> places;
    for (const auto& inner : s.body->stmts) {
      if (inner->kind != Stmt::Kind::ExprStmt || !inner->value || inner->value->kind != Expr::Kind::Call) return false;
      const Expr& add = *inner->value;
      if (add.text != "append" || add.args.size() != 2) return false;
      const std::string root = field_root(*add.args[0]);
      if (root.empty() || root == s.name || lookup(root) == nullptr || !same_each_time(*add.args[1], s.name, written)) return false;
      const PlaceCode p = build_place(*add.args[0], add.span);
      if (p.checked || !p.prelude.empty() || !is_vector(ctype(p.type)) || !places.insert(p.text).second) return false;
    }
    const std::string from = temp("from");
    const std::string to = temp("to");
    line("{");
    ++indent_;
    line("const std::int64_t " + from + " = " + as(*s.value, make(K::Int)).text + ", " + to + " = " + as(*s.value2, make(K::Int)).text + ";");
    for (const auto& inner : s.body->stmts) {
      const Expr& add = *inner->value;
      const PlaceCode p = build_place(*add.args[0], add.span);
      line("cf::append_copies(" + p.text + ", " + from + ", " + to + ", " + as(*add.args[1], elem_of(p.type)).text + ");");
    }
    --indent_;
    line("}");
    return true;
  }

  /// The body of an instance of a kernel of std:list (par_collect, par_fold, par_for and their
  /// forms over a range): the loops the library writes, with the calls of the functions handed
  /// in shared out among the program's threads (cf::par_collect, cf::par_fold, cf::par_for and
  /// Ctx::parallel). Each call is compiled as it would be in the library's loop, with the Ctx of
  /// the thread that runs it. The checker made sure that those functions give a value and do
  /// nothing else (E0327). False, having written nothing, for a body of another shape: the
  /// function is then compiled as written, and runs on one thread.
  bool kernel_body(const FuncDecl& fn, const FuncSig& sig) {
    // `par_collect<...>`, or `par_collect$2<...>` when std:list is reached by a name of its own (`list.par_collect`).
    const std::string pattern = plain_name(fn.name.substr(0, fn.name.find('<')));
    if (pattern == "par_collect" || pattern == "par_collect_range") return collect_body(fn, sig, pattern == "par_collect_range");
    if (pattern == "par_fold" || pattern == "par_fold_range") return fold_body(fn, sig, pattern == "par_fold_range");
    assert(pattern == "par_for" || pattern == "par_for_range");  // the kernels of std:list are these six (is_kernel_name)
    return for_body(fn, pattern == "par_for_range");
  }

  /// Does a value of type `t` hold an Atomic somewhere inside (in a list, a field, a variant)?
  bool holds_atomic(const Type& t) const {
    std::set<std::string> seen;
    return holds_atomic(t, seen);
  }
  bool holds_atomic(const Type& t, std::set<std::string>& seen) const {
    if (t.kind == K::Atomic || t.kind == K::Par) return true;  // shared by its copies: a read is ordered as a call is
    if ((t.elem && holds_atomic(*t.elem, seen)) || (t.elem2 && holds_atomic(*t.elem2, seen))) return true;
    if (t.kind == K::Struct && seen.insert(t.name).second) {
      if (const auto st = info_.structs.find(t.name); st != info_.structs.end()) {
        for (const auto& field : st->second.fields) {
          if (holds_atomic(field.second, seen)) return true;
        }
      }
    } else if (t.kind == K::Enum && seen.insert(t.name).second) {
      if (const auto en = info_.enums.find(t.name); en != info_.enums.end()) {
        for (const VariantInfo& v : en->second.variants) {
          for (const Type& held : v.fields) {
            if (holds_atomic(held, seen)) return true;
          }
        }
      }
    }
    return false;
  }

  /// The C++ name of a parameter of the function being written.
  std::string param_cpp(const std::string& name) const {
    const Local* local = lookup(name);
    return local != nullptr ? local->cpp : std::string();
  }

  /// `for x in xs { out.append(f(x)); }` (par_collect) or `for i in from .. to { ... }`
  /// (par_collect_range).
  bool collect_body(const FuncDecl& fn, const FuncSig& sig, bool over_range) {
    if (fn.body.stmts.size() != 3 || sig.ret.kind != K::List || !sig.ret.elem) return false;
    const Stmt& loop = *fn.body.stmts[1];
    if (loop.kind != (over_range ? Stmt::Kind::ForRange : Stmt::Kind::ForIn) || !loop.value || !loop.body || loop.body->stmts.size() != 1) return false;
    const Stmt& add = *loop.body->stmts[0];
    if (add.kind != Stmt::Kind::ExprStmt || !add.value || add.value->kind != Expr::Kind::Call || add.value->text != "append" || add.value->args.size() != 2) return false;
    const Type gives = *sig.ret.elem;
    if (over_range) {
      if (!loop.value2) return false;
      const std::string from = as(*loop.value, make(K::Int)).text;
      const std::string to = as(*loop.value2, make(K::Int)).text;
      const std::string k = temp("k");
      const std::string i = fresh(loop.name);
      line("return cf::par_collect_n<" + ctype(gives) + ">(ctx, cf::range_count(" + from + ", " + to + "), [&](cf::Ctx& ctx, std::size_t " + k +
           ") -> " + ctype(gives) + " {");
      ++indent_;
      line("const std::int64_t " + i + " = cf::range_at(" + from + ", " + k + ");");
      scopes_.emplace_back();
      bind(loop.name, i, make(K::Int), false, true);
    } else {
      const Type list = type_of(*loop.value);
      if (ctype(list).rfind("std::vector<", 0) != 0) return false;
      const Type item = elem_of(list);
      const Code xs = gen(*loop.value);
      const std::string x = fresh(loop.name);
      line("return cf::par_collect<" + ctype(gives) + ">(ctx, " + xs.text + ", [&](cf::Ctx& ctx, const " + ctype(item) + "& " + x +
           ") -> " + ctype(gives) + " {");
      ++indent_;
      scopes_.emplace_back();
      bind(loop.name, x, item, false, true);
    }
    const std::string value = as(*add.value->args[1], gives).text;
    line("return " + value + ";");
    scopes_.pop_back();
    --indent_;
    line("});");
    return true;
  }

  /// The statement `name = <call>;` of a block, looked for at any depth.
  static const Stmt* assigned_call(const Block& b, const std::string& name) {
    for (const auto& s : b.stmts) {
      if (s->kind == Stmt::Kind::Assign && s->name == name && !s->target && s->op.empty() && s->value && s->value->kind == Expr::Kind::Call) {
        return s.get();
      }
      for (const Block* inner : {s->body.get(), s->orelse.get()}) {
        if (inner == nullptr) continue;
        if (const Stmt* found = assigned_call(*inner, name)) return found;
      }
    }
    return nullptr;
  }

  /// par_fold, par_fold_range: `acc = step(acc, xs[i]);` (or `step(acc, i)`) folds a part, and
  /// `total = combine(total, part);` joins the parts; cf::par_fold cuts the items into the
  /// parts the library cuts them into.
  bool fold_body(const FuncDecl& fn, const FuncSig& sig, bool over_range) {
    const Stmt* step = assigned_call(fn.body, "acc");
    const Stmt* combine = assigned_call(fn.body, "total");
    const std::string init = param_cpp("init");
    const std::string xs = param_cpp("xs");
    const std::string from = param_cpp("from");
    const std::string to = param_cpp("to");
    if (step == nullptr || combine == nullptr || init.empty() || (over_range ? from.empty() || to.empty() : xs.empty())) return false;
    if (!over_range && !is_vector(ctype(lookup("xs")->type))) return false;
    const Type a = sig.ret;
    const std::string ca = ctype(a);
    const std::string count = over_range ? "cf::range_count(" + from + ", " + to + ")" : xs + ".size()";
    const std::string k = temp("k");
    const std::string acc = fresh("acc");
    const std::string i = fresh("i");
    line("return cf::par_fold<" + ca + ">(ctx, " + count + ", " + init + ", [&](cf::Ctx& ctx, " + ca + " " + acc + ", std::size_t " + k + ") -> " + ca + " {");
    ++indent_;
    line("(void)ctx;");
    line("const std::int64_t " + i + " = " + (over_range ? "cf::range_at(" + from + ", " + k + ")" : "static_cast<std::int64_t>(" + k + ")") + ";");
    scopes_.emplace_back();
    bind("acc", acc, a, false, true);
    bind("i", i, make(K::Int), false, true);
    line("return " + as(*step->value, a).text + ";");
    scopes_.pop_back();
    --indent_;
    const std::string total = fresh("total");
    const std::string part = fresh("part");
    line("}, [&](cf::Ctx& ctx, " + ca + " " + total + ", " + ca + " " + part + ") -> " + ca + " {");
    ++indent_;
    line("(void)ctx;");
    scopes_.emplace_back();
    bind("total", total, a, false, true);
    bind("part", part, a, false, true);
    line("return " + as(*combine->value, a).text + ";");
    scopes_.pop_back();
    --indent_;
    line("});");
    return true;
  }

  /// par_for, par_for_range: `for x in xs { f(x); }` or `for i in from .. to { f(i); }`.
  bool for_body(const FuncDecl& fn, bool over_range) {
    if (fn.body.stmts.size() != 1) return false;
    const Stmt& loop = *fn.body.stmts[0];
    if (loop.kind != (over_range ? Stmt::Kind::ForRange : Stmt::Kind::ForIn) || !loop.value || !loop.body || loop.body->stmts.size() != 1) return false;
    const Stmt& call = *loop.body->stmts[0];
    if (call.kind != Stmt::Kind::ExprStmt || !call.value || call.value->kind != Expr::Kind::Call) return false;
    const std::string k = temp("k");
    const std::string x = fresh(loop.name);
    if (over_range) {
      if (!loop.value2) return false;
      const std::string from = as(*loop.value, make(K::Int)).text;
      const std::string to = as(*loop.value2, make(K::Int)).text;
      line("cf::par_for(ctx, cf::range_count(" + from + ", " + to + "), [&](cf::Ctx& ctx, std::size_t " + k + ") {");
      ++indent_;
      line("const std::int64_t " + x + " = cf::range_at(" + from + ", " + k + ");");
      scopes_.emplace_back();
      bind(loop.name, x, make(K::Int), false, true);
    } else {
      const Type list = type_of(*loop.value);
      if (!is_vector(ctype(list))) return false;
      const Type item = elem_of(list);
      const Code xs = gen(*loop.value);
      line("cf::par_for(ctx, (" + xs.text + ").size(), [&](cf::Ctx& ctx, std::size_t " + k + ") {");
      ++indent_;
      line("const " + ctype(item) + "& " + x + " = (" + xs.text + ")[" + k + "];");
      scopes_.emplace_back();
      bind(loop.name, x, item, false, true);
    }
    line("(void)ctx;");
    line("(void)(" + gen(*call.value).text + ");");
    scopes_.pop_back();
    --indent_;
    line("});");
    line("return cf::Unit{};");
    return true;
  }

  // --- moves at the last use ----------------------------------------------------------------
  // Before a function is written its body is read once, to find each read of a variable after
  // which nothing reads the variable again. Where such a read hands the value on to be kept
  // (into a constructor, a list, `append`, a `let`, an assignment or a `return`) the value
  // moves: a list, a string or a map changes owner and nothing is copied. Only a `let` or a
  // `var` of the function moves; a parameter, a loop variable and a name a case of `match`
  // gives are read where they are and never move. A read is the last one only when it is the
  // only read of the variable in its statement, nothing reads the variable after the
  // statement on any path, and no loop comes back to it: a variable declared outside a loop
  // and read inside it is read again each time round. A name a case gives, or a loop
  // variable, can be a reference into the variable the `match` or the loop looks into, so
  // each read of it is a read of that variable too.

  struct Use {
    const Expr* at = nullptr;  ///< the read; null where the value never moves (lent `inout`, taken along by a `fn`, ...)
    int decl = -1;             ///< the variable, by number
  };
  struct Plan {
    std::vector<const Stmt*> decls;                 ///< by number: the `let` or `var` that declared it; null for any other name
    std::vector<int> alias;                         ///< by number: the variable it may be a reference into, or -1
    std::vector<std::map<std::string, int>> names;  ///< the names in scope, as the body is read
    std::map<const void*, std::vector<Use>> units;  ///< the reads of a statement (of the head of one) or of a case's condition
    std::map<const Stmt*, int> declares;            ///< `let` and `var`: the variable declared
    std::map<const Stmt*, int> assigns;             ///< `x = v;`: x, whose old value ends there
    std::map<const Stmt*, std::pair<int, int>> inside;  ///< a loop: the numbers of the variables declared within it
    std::map<const Stmt*, std::set<int>> reads;     ///< a loop: every variable read within it
    std::vector<const Stmt*> loops;                 ///< the loops being read
  };
  using Live = std::set<int>;
  struct LoopLive {
    Live out;   ///< what is read after the loop
    Live head;  ///< what is read once the loop goes round again
  };

  int declare(const std::string& name, const Stmt* by, int alias) {
    const int id = static_cast<int>(plan_.decls.size());
    plan_.decls.push_back(by);
    plan_.alias.push_back(alias);
    plan_.names.back()[name] = id;
    return id;
  }

  int resolve(const std::string& name) const {
    for (auto it = plan_.names.rbegin(); it != plan_.names.rend(); ++it) {
      const auto found = it->find(name);
      if (found != it->end()) return found->second;
    }
    return -1;
  }

  int root_decl(const Expr& e) const {
    const std::string root = root_name(e);
    return root.empty() ? -1 : resolve(root);
  }

  void note(std::vector<Use>& unit, const Expr* at, int decl) {
    for (int d = decl; d >= 0; d = plan_.alias[static_cast<std::size_t>(d)]) {
      unit.push_back({d == decl ? at : nullptr, d});
      for (const Stmt* loop : plan_.loops) plan_.reads[loop].insert(d);
    }
  }

  /// Every name written anywhere in these: read where no move is planned (the body of a `fn`, ...).
  static void names_in(const Expr& e, std::set<std::string>& out) {
    if (e.kind == Expr::Kind::Ident) out.insert(e.text);
    for (const ExprPtr& a : e.args) {
      if (a) names_in(*a, out);
    }
    if (e.written) names_in(*e.written, out);
    if (e.block) names_in(*e.block, out);
    if (e.lambda) names_in(e.lambda->body, out);
    for (const MatchArm& arm : e.arms) names_in(arm, out);
  }
  static void names_in(const MatchArm& arm, std::set<std::string>& out) {
    if (arm.guard) names_in(*arm.guard, out);
    if (arm.value) names_in(*arm.value, out);
    if (arm.body) names_in(*arm.body, out);
  }
  static void names_in(const Block& b, std::set<std::string>& out) {
    for (const auto& s : b.stmts) {
      out.insert(s->name);
      for (const ExprPtr* e : {&s->value, &s->value2, &s->target}) {
        if (*e) names_in(**e, out);
      }
      for (const ExprPtr& a : s->args) names_in(*a, out);
      for (const ExprPtr& a : s->operands) names_in(*a, out);
      for (const Modifier& m : s->mods) {
        if (m.arg) names_in(*m.arg, out);
      }
      if (s->body) names_in(*s->body, out);
      if (s->orelse) names_in(*s->orelse, out);
      for (const MatchArm& arm : s->arms) names_in(arm, out);
    }
  }

  void read_names(const std::set<std::string>& names, std::vector<Use>& unit) {
    for (const std::string& name : names) {
      if (const int d = resolve(name); d >= 0) note(unit, nullptr, d);
    }
  }

  /// The names a case gives: each may be a reference into the variable the `match` looks into. When the `match`
  /// holds a value of its own (`owns`: see owns_subject), its names are its parts, and each may move on its last read.
  void case_names(const MatchArm& arm, int root, const Stmt* owns = nullptr) {
    for (const std::string& name : arm.names()) declare(name, owns, owns != nullptr ? -1 : root);
  }

  /// A `match` statement that looks into a value of its own (what a call gave, not a variable or a part of one) and
  /// has no case with a condition: the value is the statement's, and no case reads it after another case has run,
  /// so the names of the case that runs may take its parts.
  static bool owns_subject(const Stmt& s) { return s.kind == Stmt::Kind::Match && root_name(*s.value).empty() && !has_guard(s.arms); }

  void read(const Expr& e, std::vector<Use>& unit, bool moves = true) {
    if (const auto made = info_.fn_values.find(&e); made != info_.fn_values.end()) {
      for (const std::string& name : made->second.taken) {
        if (const int d = resolve(name); d >= 0) note(unit, nullptr, d);
      }
    }
    switch (e.kind) {
      case Expr::Kind::Ident:
        if (const int d = resolve(e.text); d >= 0) note(unit, moves ? &e : nullptr, d);
        return;
      case Expr::Kind::InOut:
        for (const ExprPtr& a : e.args) read(*a, unit, false);
        return;
      case Expr::Kind::Lambda:
      case Expr::Kind::DurationOf: {
        std::set<std::string> names;
        names_in(e, names);
        read_names(names, unit);
        return;
      }
      case Expr::Kind::Match: {
        read(*e.args[0], unit, moves);
        const int root = root_decl(*e.args[0]);
        for (const MatchArm& arm : e.arms) {
          plan_.names.emplace_back();
          case_names(arm, root);
          if (arm.guard) read(*arm.guard, unit, moves);
          read(*arm.value, unit, moves);  // a case of a `match` that gives a value holds a value, never a block
          plan_.names.pop_back();
        }
        return;
      }
      default: break;
    }
    for (const ExprPtr& a : e.args) {
      if (a) read(*a, unit, moves);
    }
    std::set<std::string> names;
    if (e.written) names_in(*e.written, names);
    if (e.block) names_in(*e.block, names);
    read_names(names, unit);
  }

  void read_stmts(const Block& b) {
    for (const auto& s : b.stmts) read_stmt(*s);
  }

  void read_block(const Block& b) {
    plan_.names.emplace_back();
    read_stmts(b);
    plan_.names.pop_back();
  }

  void read_stmt(const Stmt& s) {
    std::vector<Use>& unit = plan_.units[&s];
    const auto loop_begin = [&] {
      plan_.loops.push_back(&s);
      plan_.inside[&s].first = static_cast<int>(plan_.decls.size());
    };
    const auto loop_end = [&] {
      plan_.inside[&s].second = static_cast<int>(plan_.decls.size());
      plan_.loops.pop_back();
    };
    switch (s.kind) {
      case Stmt::Kind::Let:
      case Stmt::Kind::Var:
        if (s.value) read(*s.value, unit);
        plan_.declares[&s] = declare(s.name, &s, -1);
        return;
      case Stmt::Kind::Assign:
        if (s.value) read(*s.value, unit);
        if (s.target) {
          read(*s.target, unit, false);  // the variable is changed where it is
        } else if (const int d = resolve(s.name); d >= 0) {
          if (s.op.empty()) {
            plan_.assigns[&s] = d;
          } else {
            note(unit, nullptr, d);
          }
        }
        return;
      case Stmt::Kind::If:
        read(*s.value, unit);
        read_block(*s.body);
        if (s.orelse) read_block(*s.orelse);
        return;
      case Stmt::Kind::While:
        loop_begin();
        read(*s.value, unit);  // read each time round
        read_block(*s.body);
        loop_end();
        return;
      case Stmt::Kind::ForRange:
      case Stmt::Kind::ForIn: {
        read(*s.value, unit);  // read once, before the loop
        if (s.value2) read(*s.value2, unit);
        const int root = s.kind == Stmt::Kind::ForIn ? root_decl(*s.value) : -1;
        loop_begin();
        plan_.names.emplace_back();
        declare(s.name, nullptr, root);
        read_stmts(*s.body);
        plan_.names.pop_back();
        loop_end();
        return;
      }
      case Stmt::Kind::Match: {
        read(*s.value, unit);
        const int root = root_decl(*s.value);
        for (const MatchArm& arm : s.arms) {
          plan_.names.emplace_back();
          case_names(arm, root, owns_subject(s) ? &s : nullptr);
          if (arm.guard) read(*arm.guard, plan_.units[&arm]);
          if (arm.body) read_stmts(*arm.body);
          plan_.names.pop_back();
        }
        return;
      }
      case Stmt::Kind::Box:
        if (s.value) read(*s.value, unit);
        plan_.names.emplace_back();
        read_stmts(*s.body);
        plan_.names.pop_back();
        return;
      case Stmt::Kind::Break:
      case Stmt::Kind::Continue: return;
      default: break;  // return, an expression, tell, the quantum statements
    }
    if (s.value) read(*s.value, unit);
    if (s.value2) read(*s.value2, unit);
    if (s.target) read(*s.target, unit, false);
    for (const ExprPtr& a : s.args) read(*a, unit);
    for (const ExprPtr& a : s.operands) read(*a, unit, false);
    for (const Modifier& m : s.mods) {
      if (m.arg) read(*m.arg, unit);
    }
    // None of these has a body: the statements with one (if, while, for, box) are above.
  }

  /// The reads of one statement, with `after` read after it: each that is the last read of
  /// its variable moves. Adds the variables read to `in`.
  void settle_unit(const void* key, const Live& after, Live& in) {
    const auto found = plan_.units.find(key);
    if (found == plan_.units.end()) return;
    std::map<int, int> count;
    for (const Use& u : found->second) ++count[u.decl];
    for (const Use& u : found->second) {
      const Stmt* by = plan_.decls[static_cast<std::size_t>(u.decl)];
      if (u.at != nullptr && by != nullptr && count[u.decl] == 1 && after.count(u.decl) == 0) moves_[u.at] = by;
      in.insert(u.decl);
    }
  }

  Live live_stmts(const Block& b, Live live) {
    for (auto it = b.stmts.rbegin(); it != b.stmts.rend(); ++it) live = live_stmt(**it, std::move(live));
    return live;
  }

  /// What is read before the statement, given what is read after it (`out`).
  Live live_stmt(const Stmt& s, Live out) {
    switch (s.kind) {
      case Stmt::Kind::Let:
      case Stmt::Kind::Var:
      case Stmt::Kind::Assign: {
        const auto& ends = s.kind == Stmt::Kind::Assign ? plan_.assigns : plan_.declares;
        if (const auto found = ends.find(&s); found != ends.end()) out.erase(found->second);
        Live in = out;
        settle_unit(&s, out, in);
        return in;
      }
      case Stmt::Kind::Return: {
        Live in;
        settle_unit(&s, Live{}, in);
        return in;
      }
      case Stmt::Kind::Break: return loop_live_.empty() ? Live{} : loop_live_.back().out;
      case Stmt::Kind::Continue: return loop_live_.empty() ? Live{} : loop_live_.back().head;
      case Stmt::Kind::If: {
        Live after = live_stmts(*s.body, out);
        const Live other = s.orelse ? live_stmts(*s.orelse, out) : out;
        after.insert(other.begin(), other.end());
        Live in = after;
        settle_unit(&s, after, in);
        return in;
      }
      case Stmt::Kind::While:
      case Stmt::Kind::ForRange:
      case Stmt::Kind::ForIn: {
        // Going round again reads every variable from outside the loop that the loop reads.
        Live head = out;
        const auto [first, last] = plan_.inside[&s];
        for (const int d : plan_.reads[&s]) {
          if (d < first || d >= last) head.insert(d);
        }
        loop_live_.push_back({out, head});
        Live after = live_stmts(*s.body, head);
        loop_live_.pop_back();
        after.insert(head.begin(), head.end());
        Live in = after;
        settle_unit(&s, after, in);
        return in;
      }
      case Stmt::Kind::Match: {
        // After a case's condition comes its body or a later case: any of them, to be sure.
        Live after = out;
        for (const MatchArm& arm : s.arms) {
          if (arm.body) {
            const Live body = live_stmts(*arm.body, out);
            after.insert(body.begin(), body.end());
          }
        }
        Live conditions = after;
        for (const MatchArm& arm : s.arms) {
          if (arm.guard) settle_unit(&arm, after, conditions);
        }
        Live in = conditions;
        settle_unit(&s, conditions, in);
        return in;
      }
      case Stmt::Kind::Box: {
        Live in = live_stmts(*s.body, out);
        settle_unit(&s, in, in);
        return in;
      }
      default: {
        Live in = out;
        settle_unit(&s, out, in);
        return in;
      }
    }
  }

  /// Finds the reads of `fn`'s body where a variable's value moves (moves_).
  void plan_moves(const FuncDecl& fn) {
    plan_ = Plan{};
    moves_.clear();
    loop_live_.clear();
    plan_.names.emplace_back();
    for (const Param& p : fn.params) declare(p.name, nullptr, -1);
    plan_.names.emplace_back();
    read_stmts(fn.body);
    (void)live_stmts(fn.body, Live{});
    plan_ = Plan{};
  }

  /// The value of `e`, to be kept. Where `e` is a variable read for the last time, its value moves.
  Code take(const Expr& e, const Type& want) {
    if (const auto found = moves_.find(&e); found != moves_.end() && e.kind == Expr::Kind::Ident) {
      const Local* local = lookup(e.text);
      if (local != nullptr && local->decl == found->second && local->owned && !local->is_affine && !is_scalar(ctype(local->type))) {
        return convert({"std::move(" + local->cpp + ")", false}, type_of(e), want, e.span);
      }
    }
    return as(e, want);
  }

  void function(const FuncDecl& fn, const FuncSig& sig, const std::string& name, Body body) {
    body_ = body;
    ret_ = sig.ret;
    quiet_ = !appends(fn.body);
    used_.clear();
    scopes_.clear();
    scopes_.emplace_back();
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
      bind(fn.params[i].name, fresh(fn.params[i].name), sig.params[i].second, false, !sig.lends(i));
    }
    line(signature(fn, sig, name, body == Body::Def) + " {");
    ++indent_;
    if (body == Body::Def) line("cf::enter(ctx, " + span(fn.span) + ");");
    line("(void)ctx;");
    if (fn.kernel && fn.instance && kernel_body(fn, sig)) {
      --indent_;
      line("}");
      scopes_.clear();
      return;
    }
    needs_leave_ = false;
    loop_depths_.clear();
    plan_moves(fn);
    const auto statements = [&] {
      scopes_.emplace_back();
      for (const auto& s : fn.body.stmts) stmt(*s);
      release_all();
      settle();
      if (sig.ret.kind == K::Unit) {
        line("return cf::Unit{};");
      } else {
        line("cf::fail(" + quote("`" + plain_name(fn.name) + "` ended without a result") + ", " + span(fn.span) + ");");
      }
    };
    const std::string text = capture(statements);
    if (needs_leave_) {
      // A `try` in the middle of an expression leaves through here with the None or the Err.
      line("try {");
      out_ += text;
      line("} catch (cf::Leave<" + ctype(sig.ret) + ">& leave_) {");
      line("  return std::move(leave_.value);");
      line("}");
    } else {
      out_ += text;
    }
    --indent_;
    line("}");
    scopes_.clear();
    moves_.clear();
  }

  void actor(const ActorDecl& decl) {
    const ActorInfo& actor = info_.actors.at(decl.name);
    line("struct Actor_" + decl.name + " final : cf::NativeActor {");
    ++indent_;
    for (const StateDecl& state : decl.state) line(ctype(actor.state.at(state.name)) + " s_" + state.name + "{};");

    line("void init(cf::Ctx& ctx, const std::vector<bool>& restored) override {");
    ++indent_;
    line("(void)ctx;");
    line("(void)restored;");
    body_ = Body::Init;
    quiet_ = true;
    actor_ = nullptr;  // an initialiser sees no state
    used_.clear();
    scopes_.assign(1, {});
    for (std::size_t i = 0; i < decl.state.size(); ++i) {
      const StateDecl& state = decl.state[i];
      const std::string at = std::to_string(i);
      line("if (restored.size() <= " + at + " || !restored[" + at + "]) s_" + state.name + " = " +
           as(*state.init, actor.state.at(state.name)).text + ";");
    }
    --indent_;
    line("}");

    line("int arity(std::string_view message) const override {");
    ++indent_;
    for (const FuncDecl& handler : decl.handlers) {
      line("if (message == " + quote(handler.name) + ") return " + std::to_string(handler.params.size()) + ";");
    }
    line("return -1;");
    --indent_;
    line("}");

    line("Value receive(cf::Ctx& ctx, std::string_view message, const conforma::ValueList& args) override {");
    ++indent_;
    for (const FuncDecl& handler : decl.handlers) {
      const FuncSig& sig = actor.handlers.at(handler.name);
      std::string call = "on_" + handler.name + "(ctx";
      for (std::size_t i = 0; i < handler.params.size(); ++i) {
        call += ", cf::unbox<" + ctype(sig.params[i].second) + ">(args[" + std::to_string(i) + "])";
      }
      line("if (message == " + quote(handler.name) + ") return cf::box(" + call + "));");
    }
    line("(void)ctx;");
    line("(void)args;");
    line("return Value();");
    --indent_;
    line("}");

    line("void save(conforma::ValueList& out) const override {");
    ++indent_;
    line("(void)out;");
    for (const StateDecl& state : decl.state) {
      line("out.push_back(Value(" + text_literal(state.name) + "));");
      line("out.push_back(cf::box(s_" + state.name + "));");
    }
    --indent_;
    line("}");

    line("void load(const std::string& name, const Value& value) override {");
    ++indent_;
    line("(void)name;");
    line("(void)value;");
    for (const StateDecl& state : decl.state) {
      line("if (name == " + quote(state.name) + ") s_" + state.name + " = cf::unbox<" + ctype(actor.state.at(state.name)) + ">(value);");
    }
    --indent_;
    line("}");

    actor_ = &actor;
    for (const FuncDecl& handler : decl.handlers) {
      function(handler, actor.handlers.at(handler.name), "on_" + handler.name, Body::Handler);
    }
    actor_ = nullptr;
    --indent_;
    line("};");
  }

  void main_function() {
    body_ = Body::Main;
    actor_ = nullptr;
    ret_ = make(K::Unit);
    quiet_ = true;
    for (const Item& item : program_.items) {
      if (item.kind == Item::Kind::Stmt && appends(*item.stmt)) quiet_ = false;
    }
    used_.clear();
    scopes_.assign(1, {});
    line("void program_main(cf::Ctx& ctx) {");
    ++indent_;
    line("(void)ctx;");
    build_constant_lists();
    for (const Item& item : program_.items) {
      if (item.kind == Item::Kind::Stmt) stmt(*item.stmt);
    }
    // The program's start: `main`, with the arguments if it takes them; what it returns is the
    // exit status. A library has no start: C and JavaScript call its exported functions.
    for (const Item& item : program_.items) {
      if (library_ || item.kind != Item::Kind::Func || item.func->name != "main") continue;
      const FuncSig& sig = info_.funcs.at("main");
      const std::string sp = span(item.func->span);
      std::string call = "fn_main(ctx";
      if (!sig.params.empty()) {
        call += ", cf::from<" + ctype(sig.params[0].second) + ">(ctx.builtin(\"args\", {}, " + sp + "), " + sp + ")";
      }
      call += ")";
      if (sig.ret.kind == K::Unit) {
        line("(void)" + call + ";");
      } else {
        line("(void)ctx.builtin(\"$exit\", {cf::box(" + call + ")}, " + sp + ");");
      }
    }
    --indent_;
    line("}");
    scopes_.clear();
  }

  /// The functions C and JavaScript call (`export def`): each an `extern "C"` function of
  /// that name that hands its arguments to the program's function, in the context the
  /// runtime keeps for such calls, and gives back what it gives (a String, Bytes or a list
  /// through conforma_result(), and its length). An error makes it give 0, and
  /// conforma_error() the message.
  void exports() {
    for (const Item& item : program_.items) {
      if (item.kind != Item::Kind::Func || item.func->export_name.empty()) continue;
      const FuncDecl& fn = *item.func;
      const FuncSig& sig = info_.funcs.at(fn.name);
      std::string params;
      std::string args;
      for (std::size_t i = 0; i < fn.params.size(); ++i) {
        const Type& t = sig.params[i].second;
        const std::string p = "p_" + fn.params[i].name;
        if (!params.empty()) params += ", ";
        args += ", ";
        if (t.kind == K::String) {
          params += "const char* " + p + ", std::size_t " + p + "_size";
          args += "std::string(" + p + ", " + p + "_size)";
        } else if (t.kind == K::List || t.kind == K::Vec) {
          const std::string item_type = t.kind == K::Vec ? "double" : ctype(*t.elem);
          params += "const " + item_type + "* " + p + ", std::size_t " + p + "_count";
          args += "std::vector<" + item_type + ">(" + p + ", " + p + " + " + p + "_count)";
        } else {
          params += ctype(t) + " " + p;
          args += p;
        }
      }
      const bool unit = sig.ret.kind == K::Unit;
      const bool sized = sig.ret.kind == K::String || sig.ret.kind == K::List || sig.ret.kind == K::Vec;
      const std::string result = unit ? "void" : sized ? "std::size_t" : ctype(sig.ret);
      const std::string call = fn_name(fn.name) + "(*ctx" + args + ")";
      out_ += "\nextern \"C\" " + result + " " + fn.export_name + "(" + params + ") {\n";
      out_ += "  cf::ExportCall call(&conforma_program);\n";
      out_ += "  if (cf::Ctx* ctx = call.ctx()) {\n    try {\n";
      if (unit) {
        out_ += "      (void)" + call + ";\n      call.done();\n      return;\n";
      } else {
        out_ += "      const " + result + " made = " + (sized ? "cf::give(" + call + ")" : call) + ";\n";
        out_ += "      call.done();\n      return made;\n";
      }
      out_ += "    } catch (const std::exception& error) {\n      call.failed(error);\n    }\n  }\n";
      if (!unit) out_ += "  return {};\n";
      out_ += "}\n";
    }
  }

  const Program& program_;
  const ProgramInfo& info_;
  const bool library_;  ///< `conforma build --lib`: no `main`; C and JavaScript call the exported functions
  std::string out_;
  std::set<std::string> built_ins_;       ///< the runtime's built-ins the code calls by name
  bool qubits_ = false;                   ///< the code sends something to the quantum machine
  std::map<int, std::set<int>> lines_;    ///< by file: the lines the code hands the runtime a place on
  int indent_ = 0;
  std::vector<std::map<std::string, Local>> scopes_;
  Plan plan_;                                  ///< while plan_moves reads a body
  std::vector<LoopLive> loop_live_;            ///< while plan_moves reads a body
  std::map<const Expr*, const Stmt*> moves_;
  /// The maps whose keys a loop walks in place: `m[k]` with `k` the loop's key is the entry it is at.
  struct EntryAt {
    std::string map;    // the map, as the loop reads it
    std::string key;    // the loop variable
    std::string value;  // the entry's value
  };
  std::vector<EntryAt> entries_at_;   ///< the reads where a value moves: the `let` or `var` it moves out of
  std::map<std::string, std::string> constant_lists_;  ///< the C++ name of each list constant (see constant_lists)
  std::vector<std::string> constant_order_;            ///< the list constants, in the order they are built
  std::map<std::string, int> used_;
  int temps_ = 0;
  Body body_ = Body::Main;
  bool quiet_ = true;  ///< the body being generated has no statement that leaves instructions waiting
  const ActorInfo* actor_ = nullptr;
  Type ret_;
  std::set<std::string> boxed_;            ///< "Struct.3", "Enum.Variant.0": members held behind a pointer
  std::vector<std::size_t> loop_depths_;   ///< for each loop around the statement: the scopes open outside its body
  bool needs_leave_ = false;               ///< the function has a `try` inside a larger expression
};

}  // namespace

std::string emit_cpp(const ast::Program& program, const ProgramInfo& info, const SourceSet& sources, bool library) {
  return Generator(program, info, library).run(sources);
}

std::vector<std::string> cpp_sources(const ast::Program& program, const SourceSet& sources) {
  std::vector<std::string> out;
  for (const ExternDecl* decl : extern_blocks(program)) {
    for (const std::string& source : decl->sources) {
      std::string path = extern_path(sources, *decl, source);
      if (std::find(out.begin(), out.end(), path) == out.end()) out.push_back(std::move(path));
    }
  }
  return out;
}

bool calls_cpp(const ast::Program& program) { return !extern_blocks(program).empty(); }

}  // namespace conforma::codegen

namespace conforma::codegen {
namespace {

/// The exported functions of a program (`export def`), in the order they are written.
std::vector<const FuncDecl*> exported_functions(const ast::Program& program) {
  std::vector<const FuncDecl*> out;
  for (const Item& item : program.items) {
    if (item.kind == Item::Kind::Func && !item.func->export_name.empty()) out.push_back(item.func.get());
  }
  return out;
}

/// The C name of a number type: the C++ one without `std::`.
std::string c_number(const Type& t) {
  std::string c = ctype(t);
  return c.rfind("std::", 0) == 0 ? c.substr(5) : c;
}

/// The typed array JavaScript holds a list of these numbers in.
std::string js_array(const Type& item) {
  switch (item.kind) {
    case K::Int: return "BigInt64Array";
    case K::U64: return "BigUint64Array";
    case K::Float: return "Float64Array";
    case K::F32: return "Float32Array";
    case K::U8: return "Uint8Array";
    case K::U16: return "Uint16Array";
    case K::U32: return "Uint32Array";
    case K::I8: return "Int8Array";
    case K::I16: return "Int16Array";
    default: return "Int32Array";  // I32
  }
}

}  // namespace

std::vector<std::string> export_names(const ast::Program& program) {
  std::vector<std::string> out;
  for (const FuncDecl* fn : exported_functions(program)) out.push_back(fn->export_name);
  return out;
}

std::string exports_header(const ast::Program& program, const ProgramInfo& info, const std::string& from) {
  std::string out = "/* The functions " + from + " exports, as C calls them. Generated by `conforma build --lib`. Do not edit.\n"
                    " *\n"
                    " * Calls run one at a time; the first starts the program. A function that gives a String,\n"
                    " * Bytes or a list gives its length (bytes, or items) and leaves it at conforma_result()\n"
                    " * until the next call on the thread. After an error a function gives 0, and\n"
                    " * conforma_error() the message (null after a call that went well). */\n";
  out += "#pragma once\n\n#include <stdbool.h>\n#include <stddef.h>\n#include <stdint.h>\n\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n";
  for (const FuncDecl* fn : exported_functions(program)) {
    const FuncSig& sig = info.funcs.at(fn->name);
    std::string params;
    std::string written;  // the declaration as the program writes it
    for (std::size_t i = 0; i < fn->params.size(); ++i) {
      const Type& t = sig.params[i].second;
      const std::string& p = fn->params[i].name;
      if (!params.empty()) params += ", ";
      written += std::string(written.empty() ? "" : ", ") + p + ": " + t.str();
      if (t.kind == K::String) {
        params += "const char* " + p + ", size_t " + p + "_size";
      } else if (t.kind == K::List || t.kind == K::Vec) {
        params += "const " + (t.kind == K::Vec ? std::string("double") : c_number(*t.elem)) + "* " + p + ", size_t " + p + "_count";
      } else {
        params += c_number(t) + " " + p;
      }
    }
    const bool sized = sig.ret.kind == K::String || sig.ret.kind == K::List || sig.ret.kind == K::Vec;
    const std::string result = sig.ret.kind == K::Unit ? "void" : sized ? "size_t" : c_number(sig.ret);
    out += "/* " + fn->export_name + "(" + written + ")" + (sig.ret.kind == K::Unit ? "" : " -> " + sig.ret.str()) + " */\n";
    out += result + " " + fn->export_name + "(" + (params.empty() ? "void" : params) + ");\n\n";
  }
  out += "/* What went wrong in the last call on this thread; null when nothing did. */\nconst char* conforma_error(void);\n";
  out += "/* The String, Bytes or list the last call on this thread gave. */\nconst void* conforma_result(void);\n";
  out += "/* Ends the program: its actors are passivated and their state written. */\nvoid conforma_close(void);\n\n";
  out += "#ifdef __cplusplus\n}\n#endif\n";
  return out;
}

namespace {

/// Text as a string of JavaScript in single quotes.
std::string js_quote(std::string_view text) {
  std::string out = "'";
  for (const char c : text) {
    if (c == '\\' || c == '\'') {
      out += '\\';
      out += c;
    } else if (c == '\n') {
      out += "\\n";
    } else {
      out += c;
    }
  }
  return out + "'";
}

/// The backend the program's `math { backend: ... }` names, or none.
std::string program_math_backend(const ast::Program& program) {
  std::string backend;
  for (const ast::Item& item : program.items) {
    if (item.kind != ast::Item::Kind::Config || item.config == nullptr || item.config->section != "math") continue;
    for (const ast::KeyValue& kv : item.config->props) {
      if (kv.key == "backend") backend = kv.value->text;
    }
  }
  return backend;
}

}  // namespace

std::string exports_js(const ast::Program& program, const ProgramInfo& info, const std::string& wasm_file) {
  const std::string file = js_quote(wasm_file);  // the module's file name as a string of JavaScript
  std::string promised;                           // the module's functions that may wait for the GPU
  for (const FuncDecl* fn : exported_functions(program)) promised += js_quote(fn->export_name) + ", ";
  promised += "'conforma_close'";
  std::string out = R"js(
// The functions the program exports, as JavaScript calls them: `conformaLoad(options)` starts
// the module (options as Emscripten's) and gives a promise of an object with one function for
// each `export def`, and close(). `options.math` names the math backend the program runs its
// kernels on, in place of its own (`cpu`, `shared`, `gpu`, `qpu` or a registered one); a name
// that is none of those rejects the promise. An Int or a U64 is a BigInt; a String is a string; Bytes are
// a Uint8Array; a list of numbers is a typed array (a plain array is taken too). An error in a
// call is thrown as an Error with the message.
//
// When the backend is `gpu` or `qpu` (the host's, else the program's own) and the browser has
// WebGPU and JSPI (WebAssembly.Suspending and WebAssembly.promising), the kernels run on the
// browser's GPU (src/math_webgpu.cpp): the library's `async` is true, each function gives a
// Promise of what it gives, and the calls run one after another, so that the module is never
// entered while it waits for the GPU. `options.webgpu: false` keeps to the GPU simulated on the
// CPU. Elsewhere, or when the browser gives no device, `async` is false and each function gives
// its result.
var conformaScript = typeof document === 'object' && document.currentScript ? document.currentScript.src
  : typeof self === 'object' && self.location ? self.location.href : '';
// The browser's WebGPU device, with the shader of the level `gpu (WebGPU)` compiled; null when
// there is none.
function conformaWebgpu() {
  if (typeof navigator !== 'object' || !navigator.gpu || typeof WebAssembly.Suspending !== 'function' ||
      typeof WebAssembly.promising !== 'function') {
    return Promise.resolve(null);
  }
  var adapter = null;
  var device = null;
  return navigator.gpu.requestAdapter().then(function (found) {
    adapter = found;
    if (!adapter) return null;
    var limits = adapter.limits;
    return adapter.requestDevice({ requiredLimits: { maxStorageBufferBindingSize: limits.maxStorageBufferBindingSize,
                                                     maxBufferSize: limits.maxBufferSize } });
  }).then(function (found) {
    device = found;
    if (!device) return null;
    var shader = device.createShaderModule({ code: )js" + js_quote(math::webgpu_shader()) + R"js( });
    return device.createComputePipelineAsync({ layout: 'auto', compute: { module: shader, entryPoint: 'main' } });
  }).then(function (pipeline) {
    if (!pipeline) return null;
    var info = adapter.info || {};
    var name = info.description || [info.vendor, info.architecture].filter(Boolean).join(' ') || 'an adapter';
    var gpu = { memory: null };
    // The buffers of each binding, kept from one kernel to the next: each grows to the next
    // power of two that holds what a kernel gives it.
    var buffers = {};
    function buffer(key, bytes, usage) {
      var size = 256;
      while (size < bytes) size *= 2;
      var held = buffers[key];
      if (held && held.size >= size) return held;
      if (held) held.destroy();
      return (buffers[key] = device.createBuffer({ size: size, usage: usage }));
    }
    var put = GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST;
    // conforma_webgpu_device: the adapter's name, in UTF-8, at `at`.
    gpu.name = function (at, capacity) {
      var bytes = new TextEncoder().encode(name).subarray(0, capacity);
      new Uint8Array(gpu.memory.buffer, at >>> 0, bytes.length).set(bytes);
      return bytes.length;
    };
    // conforma_webgpu_run: the kernel math_webgpu.cpp laid out, in the module's memory; 1 once
    // the `work` doubles the shader wrote are at `out`, 0 when the device refuses it.
    gpu.run = function (code, codeWords, data, dataCount, meta, metaWords, scalars, scalarCount,
                        shape, n, cols, blocks, work, out) {
      code >>>= 0; data >>>= 0; meta >>>= 0; scalars >>>= 0; out >>>= 0; work >>>= 0;
      var limit = device.limits.maxStorageBufferBindingSize;
      var outBytes = work * 8;
      if (dataCount * 8 > limit || outBytes > limit) return Promise.resolve(0);
      try {
        var memory = gpu.memory.buffer;
        var bCode = buffer('code', codeWords * 4, put);
        device.queue.writeBuffer(bCode, 0, memory, code, codeWords * 4);
        var bData = buffer('data', dataCount * 8, put);
        if (dataCount > 0) device.queue.writeBuffer(bData, 0, memory, data, dataCount * 8);
        var bMeta = buffer('meta', metaWords * 4, put);
        if (metaWords > 0) device.queue.writeBuffer(bMeta, 0, memory, meta, metaWords * 4);
        var bScalars = buffer('scalars', scalarCount * 8, put);
        if (scalarCount > 0) device.queue.writeBuffer(bScalars, 0, memory, scalars, scalarCount * 8);
        var bOut = buffer('out', outBytes, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC);
        var bRead = buffer('read', outBytes, GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST);
        // Dispatches of at most 65,535 groups of 64 invocations, each with its parameters in
        // 256 bytes of its own.
        var per = 65535 * 64;
        var dispatches = Math.ceil(work / per);
        var bParams = buffer('params', dispatches * 256, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST);
        var params = new Uint32Array(dispatches * 64);
        for (var d = 0; d < dispatches; d++) params.set([shape, codeWords, n, cols, blocks, d * per, work, 0], d * 64);
        device.queue.writeBuffer(bParams, 0, params);
        var encoder = device.createCommandEncoder();
        var pass = encoder.beginComputePass();
        pass.setPipeline(pipeline);
        for (var e = 0; e < dispatches; e++) {
          var bindings = [bCode, bData, bMeta, bScalars, bOut].map(function (b, i) { return { binding: i, resource: { buffer: b } }; });
          bindings.push({ binding: 5, resource: { buffer: bParams, offset: e * 256, size: 32 } });
          pass.setBindGroup(0, device.createBindGroup({ layout: pipeline.getBindGroupLayout(0), entries: bindings }));
          pass.dispatchWorkgroups(Math.ceil(Math.min(per, work - e * per) / 64));
        }
        pass.end();
        encoder.copyBufferToBuffer(bOut, 0, bRead, 0, outBytes);
        device.queue.submit([encoder.finish()]);
        return bRead.mapAsync(GPUMapMode.READ, 0, outBytes).then(function () {
          new Uint8Array(gpu.memory.buffer, out, outBytes).set(new Uint8Array(bRead.getMappedRange(0, outBytes)));
          bRead.unmap();
          return 1;
        }, function () { return 0; });
      } catch (error) {
        return Promise.resolve(0);
      }
    };
    return gpu;
  }).catch(function () { return null; });
}
var conformaLoad = function (options) {
  options = options || {};
  var settings = Object.assign({}, options);
  // Emscripten 3.1.6 fetch()es the module wherever there is a fetch, and the one of Node.js
  // 18 takes no file: Node.js reads the module from beside this file instead.
  if (!settings.wasmBinary && typeof process === 'object' && process.versions && process.versions.node) {
    settings.wasmBinary = require('fs').readFileSync(require('path').join(__dirname, )js" + file + R"js());
  }
  var wants = options.math !== undefined && options.math !== null ? String(options.math) : )js" +
                    js_quote(program_math_backend(program)) + R"js(;
  var gpu = null;
  var started = (wants === 'gpu' || wants === 'qpu') && options.webgpu !== false ? conformaWebgpu() : Promise.resolve(null);
  return started.then(function (found) {
    gpu = found;
    if (!gpu) return conformaProgram(settings);
    // The module made here, so that the two imports of math_webgpu.cpp are the device's, one
    // of them suspending the module, and the functions that may wait give Promises.
    var bytes = settings.wasmBinary ? Promise.resolve(settings.wasmBinary) : fetch(settings.locateFile
      ? settings.locateFile()js" + file + R"js(, conformaScript.slice(0, conformaScript.lastIndexOf('/') + 1))
      : new URL()js" + file + R"js(, conformaScript || undefined).href).then(function (response) {
        if (!response.ok) throw new Error('cannot fetch the module: ' + response.status);
        return response.arrayBuffer();
      });
    return bytes.then(function (binary) { return WebAssembly.compile(binary); }).then(function (compiled) {
      return new Promise(function (resolve, reject) {
        settings.instantiateWasm = function (imports, done) {
          imports.env.conforma_webgpu_device = gpu.name;
          imports.env.conforma_webgpu_run = new WebAssembly.Suspending(gpu.run);
          WebAssembly.instantiate(compiled, imports).then(function (instance) {
            gpu.memory = instance.exports.memory;
            var exports = Object.assign({}, instance.exports);
            [)js" + promised + R"js(].forEach(function (name) {
              exports[name] = WebAssembly.promising(instance.exports[name]);
            });
            done({ exports: exports }, compiled);
          }, reject);
          return {};
        };
        conformaProgram(settings).then(resolve, reject);
      });
    });
  }).then(function (m) {
    var encoder = new TextEncoder();
    var decoder = new TextDecoder();
    function check() {
      var at = m._conforma_error();
      if (!at) return;
      var end = at;
      while (m.HEAPU8[end] !== 0) end++;
      throw new Error(decoder.decode(m.HEAPU8.slice(at, end)));
    }
    function items(Kind, values) {
      if (values instanceof Kind) return values;
      var big = Kind === BigInt64Array || Kind === BigUint64Array;
      return big ? Kind.from(values, function (v) { return BigInt(v); }) : Kind.from(values);
    }
    function place(array, held) {
      var at = m._malloc(array.byteLength || 1);
      m.HEAPU8.set(new Uint8Array(array.buffer, array.byteOffset, array.byteLength), at);
      held.push(at);
      return at;
    }
    function release(held) { held.forEach(function (at) { m._free(at); }); }
    function result(n) { var at = m._conforma_result(); return m.HEAPU8.slice(at, at + n); }
    // A call: `call` places the arguments (what it places goes in `held`) and calls the module;
    // `give` makes what it gave JavaScript's. Without WebGPU it gives that; with it, a Promise,
    // and each call starts once the one before has ended.
    var queue = Promise.resolve();
    function invoke(call, give) {
      if (!gpu) {
        var held = [];
        try {
          var r = call(held);
          check();
          return give(r);
        } finally {
          release(held);
        }
      }
      var run = function () {
        var waiting = [];
        return new Promise(function (resolve) { resolve(call(waiting)); })
          .then(function (r) { check(); return give(r); })
          .finally(function () { release(waiting); });
      };
      var next = queue.then(run, run);
      queue = next.then(function () {}, function () {});
      return next;
    }
    if (options.math !== undefined && options.math !== null) {
      var held = [];
      var chosen = m._conforma_math_choose(place(encoder.encode(String(options.math) + '\0'), held));
      release(held);
      if (!chosen) throw new Error('no math backend named `' + options.math + '` is registered');
    }
    return {
      async: gpu !== null,
)js";
  for (const FuncDecl* fn : exported_functions(program)) {
    const FuncSig& sig = info.funcs.at(fn->name);
    std::string params;
    std::string prepare;
    std::string args;
    for (std::size_t i = 0; i < fn->params.size(); ++i) {
      const Type& t = sig.params[i].second;
      const std::string p = "a" + std::to_string(i);
      params += std::string(params.empty() ? "" : ", ") + p;
      if (!args.empty()) args += ", ";
      if (t.kind == K::String || t.kind == K::List || t.kind == K::Vec) {
        const std::string array = t.kind == K::String ? "encoder.encode(String(" + p + "))"
                                                      : "items(" + (t.kind == K::Vec ? std::string("Float64Array") : js_array(*t.elem)) + ", " + p + ")";
        prepare += "          var b" + std::to_string(i) + " = " + array + ";\n";
        args += "place(b" + std::to_string(i) + ", held), b" + std::to_string(i) + ".length";
      } else if (t.kind == K::Int || t.kind == K::U64) {
        args += "BigInt(" + p + ")";
      } else if (t.kind == K::Bool) {
        args += p + " ? 1 : 0";
      } else {
        args += p;
      }
    }
    std::string give;  // what the call's result `r` becomes
    switch (sig.ret.kind) {
      case K::Unit: give = "undefined"; break;
      case K::Bool: give = "r !== 0"; break;
      case K::U64: give = "BigInt.asUintN(64, r)"; break;
      case K::U32: give = "r >>> 0"; break;
      case K::String: give = "decoder.decode(result(r))"; break;
      case K::Vec: give = "new Float64Array(result(r * 8).buffer)"; break;
      case K::List: {
        const std::string kind = js_array(*sig.ret.elem);
        give = kind == "Uint8Array" ? "result(r)" : "new " + kind + "(result(r * " + kind + ".BYTES_PER_ELEMENT).buffer)";
        break;
      }
      default: give = "r"; break;
    }
    out += "      " + fn->export_name + ": function (" + params + ") {\n";
    out += "        return invoke(function (held) {\n" + prepare + "          return m._" + fn->export_name + "(" + args + ");\n";
    out += "        }, function (r) {\n          return " + give + ";\n        });\n";
    out += "      },\n";
  }
  out += R"js(      close: function () {
        return invoke(function () { return m._conforma_close(); }, function () { return undefined; });
      }
    };
  });
};
if (typeof module === 'object' && module.exports) module.exports = conformaLoad;
)js";
  return out;
}

}  // namespace conforma::codegen
