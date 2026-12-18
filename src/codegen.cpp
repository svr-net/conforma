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
//     in the order the lowering uses (by name inside a block, inner blocks first).
#include "codegen.hpp"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <vector>

#include "conforma/quantum.hpp"

namespace conforma::codegen {

namespace {

using namespace ast;
using K = Type::Kind;

Type make(K kind) {
  Type t;
  t.kind = kind;
  return t;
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

std::string span(Span s) {
  return "Span{" + std::to_string(s.line) + ", " + std::to_string(s.col) + ", " + std::to_string(s.len) + "}";
}

/// The C++ type that holds a value of the Conforma type `t`. The engine's own
/// types, and anything not known statically, are a boxed Value.
std::string ctype(const Type& t) {
  switch (t.kind) {
    case K::Unit: return "cf::Unit";
    case K::Bool: return "bool";
    case K::Int: return "std::int64_t";
    case K::Float: return "double";
    case K::String: return "std::string";
    case K::Vec: return "std::vector<double>";
    case K::List: return "std::vector<" + (t.elem ? ctype(*t.elem) : std::string("Value")) + ">";
    default: return "Value";
  }
}

bool is_vector(const std::string& c) { return c.rfind("std::vector<", 0) == 0; }
bool is_scalar(const std::string& c) { return c == "bool" || c == "std::int64_t" || c == "double" || c == "cf::Unit"; }
/// Held without any boxed part: its operations are plain C++.
bool is_native(const Type& t) { return t.kind != K::Unit && ctype(t).find("Value") == std::string::npos; }

Type elem_of(const Type& t) {
  if (t.kind == K::Vec) return make(K::Float);
  if (t.kind == K::List && t.elem) return *t.elem;
  return make(K::Any);
}

/// A C++ expression, and whether evaluating it can fail or have an effect
/// (then its place among the other operands can be observed).
struct Code {
  std::string text;
  bool effect = false;
};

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
  Generator(const Program& program, const ProgramInfo& info) : program_(program), info_(info) {}

  std::string run(std::string_view source, const Options& options) {
    out_ += "// Generated by `conforma build` from " + options.source_name + ". Do not edit.\n";
    out_ += "#include <cmath>\n#include <cstdint>\n#include <memory>\n#include <string>\n#include <string_view>\n#include <vector>\n\n";
    out_ += "#include \"conforma/native.hpp\"\n\n";
    out_ += "namespace cf = conforma::native;\nusing conforma::Span;\nusing Value = conforma::RuntimeValue;\n\nnamespace {\n\n";

    for (const Item& item : program_.items) {
      if (item.kind == Item::Kind::Func) line(signature(*item.func, info_.funcs.at(item.func->name), "fn_" + item.func->name, true) + ";");
    }
    out_ += "\n";
    for (const Item& item : program_.items) {
      if (item.kind != Item::Kind::Func) continue;
      actor_ = nullptr;
      function(*item.func, info_.funcs.at(item.func->name), "fn_" + item.func->name, Body::Def);
      out_ += "\n";
    }
    std::vector<std::string> actors;
    for (const Item& item : program_.items) {
      if (item.kind != Item::Kind::Actor) continue;
      actor(*item.actor);
      actors.push_back(item.actor->name);
      out_ += "\n";
    }
    main_function();
    out_ += "\n}  // namespace\n\n";

    out_ += "int main(int argc, char** argv) {\n";
    out_ += "  cf::Program program;\n";
    out_ += "  program.source_name = " + quote(options.source_name) + ";\n";
    out_ += "  program.source =\n";
    std::size_t at = 0;
    bool any = false;
    while (at < source.size()) {
      std::size_t end = source.find('\n', at);
      end = end == std::string_view::npos ? source.size() : end + 1;
      out_ += "      " + quote(source.substr(at, end - at)) + "\n";
      at = end;
      any = true;
    }
    if (!any) out_ += "      \"\"\n";
    out_ += "      ;\n";
    for (const std::string& name : actors) {
      out_ += "  program.actors.push_back(cf::ActorEntry{" + quote(name) +
              ", [] { return std::unique_ptr<cf::NativeActor>(new Actor_" + name + "()); }});\n";
    }
    out_ += "  program.main = &program_main;\n";
    out_ += "  return cf::run(program, argc, argv);\n}\n";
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
  };

  void line(const std::string& text) { out_ += std::string(static_cast<std::size_t>(indent_) * 2, ' ') + text + "\n"; }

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
  std::string fresh(const std::string& name) {
    const int n = ++used_[name];
    return n == 1 ? "v_" + name : "v" + std::to_string(n) + "_" + name;
  }

  std::string temp(const char* stem) { return std::string(stem) + std::to_string(++temps_); }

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
  Code convert(Code code, const Type& have, const Type& want, Span at) const {
    const std::string from = ctype(have);
    const std::string to = ctype(want);
    if (from == to) return code;
    if (from == "Value") return {"cf::from<" + to + ">(" + code.text + ", " + span(at) + ")", true};
    if (to == "Value") return {"cf::box(" + code.text + ")", code.effect};
    return {"cf::conv<" + to + ">(" + code.text + ")", code.effect || from.find("Value") != std::string::npos};
  }

  /// The expression as a value of type `want`.
  Code as(const Expr& e, const Type& want) { return convert(gen(e), type_of(e), want, e.span); }
  Code boxed(const Expr& e) { return as(e, make(K::Any)); }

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
        const std::string name = temp("o");
        out += "auto&& " + name + " = " + c.text + "; ";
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
  Code gen(const Expr& e) {
    const Type t = type_of(e);
    const std::string sp = span(e.span);
    switch (e.kind) {
      case Expr::Kind::Int: return {integer(e.integer), false};
      case Expr::Kind::Float: return {number(e.number), false};
      case Expr::Kind::String: return {text_literal(e.text), false};
      case Expr::Kind::Bool: return {e.boolean ? "true" : "false", false};
      case Expr::Kind::Duration: {
        const std::string& text = e.text;
        const bool steps = text.size() >= 2 && text.compare(text.size() - 2, 2, "dt") == 0;
        return {"Value(conforma::DurationV{" + number(e.number) + (steps ? " * ctx.dt" : "") + "})", false};
      }
      case Expr::Kind::Angle: return {"Value(conforma::AngleV{" + number(e.number) + "})", false};
      case Expr::Kind::Ident: {
        if (const Local* local = lookup(e.text)) return {local->cpp, false};
        if (e.text == "pi") return {"3.14159265358979323846", false};
        if (e.text == "self" && body_ == Body::Handler) return {"ctx.self(" + sp + ")", false};
        if (t.kind == K::Space) return {"Value(" + text_literal(e.text) + ")", false};
        if (actor_ != nullptr && actor_->state.count(e.text) != 0) return {"s_" + e.text, false};
        return {"Value()", false};
      }
      case Expr::Kind::List: {
        const Type item = elem_of(t);
        std::vector<Code> items;
        for (const ExprPtr& arg : e.args) items.push_back(as(*arg, item));
        std::vector<std::string> texts;
        for (const Code& c : items) texts.push_back(c.text);
        const std::string list = is_vector(ctype(t)) ? ctype(t) : "std::vector<" + ctype(item) + ">";
        Code out{list + "{" + join(texts) + "}", any_effect(items)};  // braces: left to right
        return is_vector(ctype(t)) ? out : Code{"cf::box(" + out.text + ")", out.effect};
      }
      case Expr::Kind::Unary: {
        const Type a = type_of(*e.args[0]);
        if (e.text == "!") {
          const Code x = as(*e.args[0], make(K::Bool));
          return {"(!" + x.text + ")", x.effect};
        }
        const Code x = gen(*e.args[0]);
        if (a.kind == K::Int) return {"cf::neg(" + x.text + ")", x.effect};
        if (a.kind == K::Float) return {"(-" + x.text + ")", x.effect};
        return convert({"ctx.unary(\"-\", " + convert(x, a, make(K::Any), e.span).text + ", " + sp + ")", true}, make(K::Any), t, e.span);
      }
      case Expr::Kind::Binary: return binary(e);
      case Expr::Kind::Call: return call(e);
      case Expr::Kind::Index: {
        const Type base = type_of(*e.args[0]);
        const Code index = as(*e.args[1], make(K::Int));
        if (is_vector(ctype(base))) {
          Code list = gen(*e.args[0]);
          const std::string item = ctype(elem_of(base));
          Code out{ordered({list, index}, item, [&](const std::vector<std::string>& o) { return "cf::at(" + o[0] + ", " + o[1] + ", " + sp + ")"; }), true};
          return convert(out, elem_of(base), t, e.span);
        }
        const Code list = boxed(*e.args[0]);
        Code out{ordered({list, index}, "Value", [&](const std::vector<std::string>& o) { return "ctx.index(" + o[0] + ", Value(" + o[1] + "), " + sp + ")"; }), true};
        return convert(out, make(K::Any), t, e.span);
      }
      case Expr::Kind::Field: {
        const Code base = boxed(*e.args[0]);
        return convert({"ctx.field(" + base.text + ", " + quote(e.text) + ", " + sp + ")", true}, make(K::Any), t, e.span);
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
      case Expr::Kind::DurationOf: {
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
        return {"([&]() -> Value { ctx.dur_begin();\n" + body + "return ctx.dur_end(" + sp + "); })()", true};
      }
    }
    return {"Value()", false};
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
      return {"cf::from<double>(ctx.builtin(\"cdist\", {" + x.text + ", " + y.text + "}, " + sp + "), " + sp + ")", true};
    }
    const bool compare = op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
    if (numeric(a) && numeric(b)) {
      const bool ints = a.kind == K::Int && b.kind == K::Int;
      const Type side = ints ? make(K::Int) : make(K::Float);
      const Code x = as(lhs, side);
      const Code y = as(rhs, side);
      const bool fails = ints && (op == "/" || op == "%");
      const std::string text = ordered({x, y}, compare ? "bool" : ctype(side), [&](const std::vector<std::string>& o) -> std::string {
        if (compare || !ints) return "(" + o[0] + " " + op + " " + o[1] + ")";
        if (op == "+") return "cf::add(" + o[0] + ", " + o[1] + ")";
        if (op == "-") return "cf::sub(" + o[0] + ", " + o[1] + ")";
        if (op == "*") return "cf::mul(" + o[0] + ", " + o[1] + ")";
        if (op == "/") return "cf::div(" + o[0] + ", " + o[1] + ", " + sp + ")";
        return "cf::rem(" + o[0] + ", " + o[1] + ", " + sp + ")";
      });
      return {text, x.effect || y.effect || fails};
    }
    const bool strings = a.kind == K::String && b.kind == K::String;
    const bool same_native = is_native(a) && ctype(a) == ctype(b);
    if ((strings && (op == "+" || compare)) || (same_native && (op == "==" || op == "!="))) {
      const Code x = gen(lhs);
      const Code y = gen(rhs);
      const std::string text = ordered({x, y}, compare ? "bool" : "std::string", [&](const std::vector<std::string>& o) {
        return "(" + o[0] + " " + op + " " + o[1] + ")";
      });
      return {text, x.effect || y.effect};
    }
    // Values of the engine's types, or types not known statically: the interpreter's operator.
    const Code x = boxed(lhs);
    const Code y = boxed(rhs);
    const std::string name = quote(op);
    Code out{ordered({x, y}, "Value", [&](const std::vector<std::string>& o) { return "ctx.binary(" + name + ", " + o[0] + ", " + o[1] + ", " + sp + ")"; }), true};
    return convert(out, make(K::Any), t, e.span);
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

  Code call(const Expr& e) {
    const std::string& fn = e.text;
    const Type t = type_of(e);
    const std::string sp = span(e.span);
    const auto arg = [&e](std::size_t i) -> const Expr& { return *e.args[i]; };
    const auto arg_type = [&](std::size_t i) { return type_of(*e.args[i]); };

    if (const auto it = info_.funcs.find(fn); it != info_.funcs.end()) {
      const FuncSig& sig = it->second;
      std::vector<Code> args;
      for (std::size_t i = 0; i < e.args.size() && i < sig.params.size(); ++i) args.push_back(as(arg(i), sig.params[i].second));
      return {ordered(args, ctype(sig.ret), [&](const std::vector<std::string>& o) {
                const std::string call = "fn_" + fn + "(ctx" + (o.empty() ? "" : ", " + join(o)) + ")";
                return quiet_ ? call : "(ctx.settle_pending(), " + call + ")";
              }), true};
    }
    if (info_.actors.count(fn) != 0) {
      const Code key = as(arg(0), make(K::String));
      return {"Value(conforma::ActorId{" + quote(fn) + ", " + key.text + "})", key.effect};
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
    if (fn == "qubit") return {"ctx.qalloc(1, false, " + sp + ")", true};
    if (fn == "qreg") return {"ctx.qalloc(" + as(arg(0), make(K::Int)).text + ", true, " + sp + ")", true};
    if (fn == "expect" || fn == "prob" || fn == "q_angle_sim" || fn == "q_swap_kernel") return quantum_value(e);

    // --- built-ins on plain numbers, strings and lists: plain C++ ---------------------------
    const std::size_t n = e.args.size();
    const bool one_number = n == 1 && numeric(arg_type(0));
    static const std::set<std::string> math = {"sqrt", "sin", "cos", "tan", "asin", "acos", "atan", "exp", "log"};
    if (math.count(fn) != 0 && one_number) {
      const Code x = as(arg(0), make(K::Float));
      return {"std::" + fn + "(" + x.text + ")", x.effect};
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
      if (arg_type(0).kind == K::Float) return {"cf::int_of(" + x.text + ", " + sp + ")", true};
      if (arg_type(0).kind == K::Bool) return {"(" + x.text + " ? INT64_C(1) : INT64_C(0))", x.effect};
    }
    if (fn == "float" && n == 1) {
      const Code x = gen(arg(0));
      if (arg_type(0).kind == K::Float) return x;
      if (arg_type(0).kind == K::Int) return {"static_cast<double>(" + x.text + ")", x.effect};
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
    if (fn == "len" && n == 1 && (is_vector(ctype(arg_type(0))) || arg_type(0).kind == K::String)) {
      const Code x = gen(arg(0));
      return {"cf::len(" + x.text + ")", x.effect};
    }
    const auto numbers = [&](std::size_t i) { return ctype(arg_type(i)) == "std::vector<double>"; };
    if (fn == "dot" && n == 2 && numbers(0) && numbers(1)) {
      const Code x = gen(arg(0));
      const Code y = gen(arg(1));
      return {ordered({x, y}, "double", [&](const std::vector<std::string>& o) { return "cf::dot(" + o[0] + ", " + o[1] + ", " + sp + ")"; }), true};
    }
    if (fn == "norm" && n == 1 && numbers(0)) {
      const Code x = gen(arg(0));
      return {"cf::norm(" + x.text + ")", x.effect};
    }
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

    // --- everything else is the engine's: the interpreter's built-in --------------------------
    std::vector<std::string> args;
    for (const ExprPtr& a : e.args) args.push_back(boxed(*a).text);
    return convert({"ctx.builtin(" + quote(fn) + ", {" + join(args) + "}, " + sp + ")", true}, make(K::Any), t, e.span);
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
    if (actor_ != nullptr) {
      const auto it = actor_->state.find(name);
      if (it != actor_->state.end()) {
        type = it->second;
        return "s_" + name;
      }
    }
    type = make(K::Any);
    return "v_" + name;
  }

  /// Sends the waiting quantum instructions, where this body can have left any.
  void settle() {
    if (!quiet_) line("ctx.settle_pending();");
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
        } else if (affine(type) && s.value->kind == Expr::Kind::Ident) {
          init = "cf::take(" + gen(*s.value).text + ")";  // the qubit moves: the old name holds nothing
        } else {
          init = as(*s.value, type).text;
        }
        const std::string name = fresh(s.name);
        line(ctype(type) + " " + name + " = " + init + ";");
        bind(s.name, name, type, !global, s.kind == Stmt::Kind::Let);
        break;
      }
      case Stmt::Kind::Assign: {
        Type type;
        const std::string target = place(s.name, type);
        const Expr& v = *s.value;
        // `xs = push(xs, item);` grows the list in place.
        if (v.kind == Expr::Kind::Call && v.text == "push" && info_.funcs.count("push") == 0 && v.args.size() == 2 &&
            v.args[0]->kind == Expr::Kind::Ident && v.args[0]->text == s.name && is_vector(ctype(type)) &&
            ctype(type_of(*v.args[0])) == ctype(type) && ctype(type_of(v)) == ctype(type)) {
          line(target + ".push_back(" + as(*v.args[1], elem_of(type)).text + ");");
          break;
        }
        line(target + " = " + as(v, type).text + ";");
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
        block(*s.body);
        line("}");
        break;
      }
      case Stmt::Kind::ForRange: {
        const std::string from = as(*s.value, make(K::Int)).text;
        const std::string to = as(*s.value2, make(K::Int)).text;
        const std::string name = fresh(s.name);
        const std::string end = temp("end");
        line("for (std::int64_t " + name + " = " + from + ", " + end + " = " + to + "; " + name + " < " + end + "; ++" + name + ") {");
        scopes_.emplace_back();
        bind(s.name, name, make(K::Int), false, true);
        ++indent_;
        for (const auto& inner : s.body->stmts) stmt(*inner);
        release_scope(scopes_.back(), s.span);
        --indent_;
        scopes_.pop_back();
        line("}");
        break;
      }
      case Stmt::Kind::ForIn: {
        const Type list_type = type_of(*s.value);
        const auto found = info_.var_types.find(&s);
        const Type item = found != info_.var_types.end() ? found->second : elem_of(list_type);
        const std::string list = temp("list");
        const std::string at = temp("i");
        const std::string count = temp("n");
        const std::string name = fresh(s.name);
        line("{");
        ++indent_;
        if (is_vector(ctype(list_type))) {
          // The loop walks the list as it is now. A name that is never assigned can be walked in place.
          const Local* source = s.value->kind == Expr::Kind::Ident ? lookup(s.value->text) : nullptr;
          const bool in_place = source != nullptr && source->fixed;
          line(std::string(in_place ? "const auto& " : "const auto ") + list + " = " + gen(*s.value).text + ";");
          line("for (std::size_t " + at + " = 0, " + count + " = " + list + ".size(); " + at + " < " + count + "; ++" + at + ") {");
          ++indent_;
          const std::string c = ctype(elem_of(list_type));
          const std::string read = list + "[" + at + "]";
          if (c == ctype(item)) {
            line((is_scalar(c) ? "const " + c + " " : "const " + c + "& ") + name + " = " + read + ";");
          } else {
            line("const " + ctype(item) + " " + name + " = " + convert({read, false}, elem_of(list_type), item, s.span).text + ";");
          }
        } else {
          line("const Value " + list + " = " + boxed(*s.value).text + ";");
          line("const std::int64_t " + count + " = cf::from<std::int64_t>(ctx.builtin(\"len\", {" + list + "}, " + sp + "), " + sp + ");");
          line("for (std::int64_t " + at + " = 0; " + at + " < " + count + "; ++" + at + ") {");
          ++indent_;
          line("const " + ctype(item) + " " + name + " = " +
               convert({"ctx.index(" + list + ", Value(" + at + "), " + sp + ")", true}, make(K::Any), item, s.span).text + ";");
        }
        scopes_.emplace_back();
        bind(s.name, name, item, false, true);
        for (const auto& inner : s.body->stmts) stmt(*inner);
        release_scope(scopes_.back(), s.span);
        scopes_.pop_back();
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
        const std::string value = moves ? "cf::take(" + gen(*s.value).text + ")" : as(*s.value, ret_).text;
        if (quiet_ && !holds_qubits()) {  // nothing to release, nothing waiting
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
      case Stmt::Kind::ExprStmt: line(gen(*s.value).text + ";"); break;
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
        line("ctx.box_begin(" + boxed(*s.value).text + ", " + sp + ");");
        straight(*s.body);
        line("ctx.box_end(" + sp + ");");
        break;
      }
    }
  }

  // --- functions, actors, the top level -----------------------------------------------------
  static std::string param_decl(const Type& type, const std::string& name) {
    const std::string c = ctype(type);
    // A qubit is held by value: the function may move it on. Everything else that is not a
    // plain number is read in place; a parameter is never assigned.
    if (is_scalar(c) || affine(type)) return c + " " + name;
    return "const " + c + "& " + name;
  }

  std::string signature(const FuncDecl& fn, const FuncSig& sig, const std::string& name, bool is_static) const {
    std::string out = std::string(is_static ? "static " : "") + ctype(sig.ret) + " " + name + "(cf::Ctx& ctx";
    for (std::size_t i = 0; i < fn.params.size(); ++i) out += ", " + param_decl(sig.params[i].second, "v_" + fn.params[i].name);
    return out + ")";
  }

  void function(const FuncDecl& fn, const FuncSig& sig, const std::string& name, Body body) {
    body_ = body;
    ret_ = sig.ret;
    quiet_ = !appends(fn.body);
    used_.clear();
    scopes_.clear();
    scopes_.emplace_back();
    for (std::size_t i = 0; i < fn.params.size(); ++i) bind(fn.params[i].name, fresh(fn.params[i].name), sig.params[i].second, false, true);
    line(signature(fn, sig, name, body == Body::Def) + " {");
    ++indent_;
    if (body == Body::Def) line("cf::enter(ctx, " + span(fn.span) + ");");
    line("(void)ctx;");
    scopes_.emplace_back();
    for (const auto& s : fn.body.stmts) stmt(*s);
    release_all();
    settle();
    if (sig.ret.kind == K::Unit) {
      line("return cf::Unit{};");
    } else {
      line("cf::fail(" + quote("`" + fn.name + "` ended without a result") + ", " + span(fn.span) + ");");
    }
    --indent_;
    line("}");
    scopes_.clear();
  }

  void actor(const ActorDecl& decl) {
    const ActorInfo& actor = info_.actors.at(decl.name);
    line("struct Actor_" + decl.name + " final : cf::NativeActor {");
    ++indent_;
    for (const StateDecl& state : decl.state) line(ctype(actor.state.at(state.name)) + " s_" + state.name + "{};");

    line("void init(cf::Ctx& ctx) override {");
    ++indent_;
    line("(void)ctx;");
    body_ = Body::Init;
    quiet_ = true;
    actor_ = nullptr;  // an initialiser sees no state
    used_.clear();
    scopes_.assign(1, {});
    for (const StateDecl& state : decl.state) {
      line("s_" + state.name + " = " + as(*state.init, actor.state.at(state.name)).text + ";");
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
    for (const Item& item : program_.items) {
      if (item.kind == Item::Kind::Stmt) stmt(*item.stmt);
    }
    --indent_;
    line("}");
    scopes_.clear();
  }

  const Program& program_;
  const ProgramInfo& info_;
  std::string out_;
  int indent_ = 0;
  std::vector<std::map<std::string, Local>> scopes_;
  std::map<std::string, int> used_;
  int temps_ = 0;
  Body body_ = Body::Main;
  bool quiet_ = true;  ///< the body being generated has no statement that leaves instructions waiting
  const ActorInfo* actor_ = nullptr;
  Type ret_;
};

}  // namespace

std::string emit_cpp(const ast::Program& program, const ProgramInfo& info, std::string_view source, const Options& options) {
  return Generator(program, info).run(source, options);
}

}  // namespace conforma::codegen
