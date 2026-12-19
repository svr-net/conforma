// Conforma - lowering of the checked AST to the register HIR, the listing, the
// gate / calibration declarations and the QISA scheduler. See ir.hpp.
#include "ir.hpp"

#include "pack.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <functional>
#include <set>
#include <stdexcept>

namespace conforma::ir {

using namespace ast;

const char* to_string(OpCode code) noexcept {
  switch (code) {
    case OpCode::Const: return "const";
    case OpCode::Move: return "move";
    case OpCode::Clear: return "clear";
    case OpCode::GetVar: return "getvar";
    case OpCode::SetVar: return "setvar";
    case OpCode::Self: return "self";
    case OpCode::Unary: return "unary";
    case OpCode::Binary: return "binary";
    case OpCode::List: return "list";
    case OpCode::Index: return "index";
    case OpCode::Field: return "field";
    case OpCode::Call: return "call";
    case OpCode::Append: return "append";
    case OpCode::CallFn: return "callfn";
    case OpCode::ActorRef: return "actor";
    case OpCode::Tell: return "tell";
    case OpCode::Ask: return "ask";
    case OpCode::Await: return "await";
    case OpCode::Jump: return "jump";
    case OpCode::JumpIfNot: return "jumpifnot";
    case OpCode::Return: return "return";
    case OpCode::Route: return "route";
    case OpCode::QAlloc: return "qalloc";
    case OpCode::QRelease: return "qrelease";
    case OpCode::Quantum: return "quantum";
    case OpCode::QMeasure: return "qmeasure";
    case OpCode::QValue: return "qvalue";
    case OpCode::BoxBegin: return "boxbegin";
    case OpCode::BoxEnd: return "boxend";
    case OpCode::DurBegin: return "durbegin";
    case OpCode::DurEnd: return "durend";
    case OpCode::Wrap: return "wrap";
    case OpCode::Record: return "record";
    case OpCode::Tag: return "tag";
    case OpCode::Part: return "part";
    case OpCode::Load: return "load";
    case OpCode::Store: return "store";
    case OpCode::Mutate: return "mutate";
    case OpCode::Probe: return "probe";
    case OpCode::MakeFn: return "makefn";
    case OpCode::CallValue: return "callvalue";
    case OpCode::Fused: return "fused";
  }
  return "?";
}

const char* to_string(RoutePlan::Step step) noexcept {
  switch (step) {
    case RoutePlan::Step::Descend: return "descend";
    case RoutePlan::Step::Beam: return "beam";
    case RoutePlan::Step::Take: return "take";
    case RoutePlan::Step::Radius: return "radius";
    case RoutePlan::Step::Arc: return "arc";
    case RoutePlan::Step::Scan: return "scan";
  }
  return "?";
}

double duration_seconds(const Expr& literal, double dt) {
  const std::string& text = literal.text;
  const bool steps = text.size() >= 2 && text.compare(text.size() - 2, 2, "dt") == 0;
  return steps ? literal.number * dt : literal.number;
}

namespace {

bool affine(const Type& t) noexcept { return t.kind == Type::Kind::Qubit || t.kind == Type::Kind::QReg; }

/// The names an expression, a statement or a block reads (a `fn` written inside is a
/// function of its own, and left out).
void names_in(const Block& block, std::set<std::string>& out);

void names_in(const Expr& e, std::set<std::string>& out) {
  if (e.kind == Expr::Kind::Ident) out.insert(e.text);
  if (e.kind == Expr::Kind::Lambda) return;
  for (const ExprPtr& a : e.args) {
    if (a) names_in(*a, out);
  }
  if (e.written) names_in(*e.written, out);
  if (e.block) names_in(*e.block, out);
  for (const MatchArm& arm : e.arms) {
    if (arm.guard) names_in(*arm.guard, out);
    if (arm.value) names_in(*arm.value, out);
    if (arm.body) names_in(*arm.body, out);
  }
}

void names_in(const Stmt& s, std::set<std::string>& out) {
  for (const ExprPtr* e : {&s.value, &s.value2, &s.target}) {
    if (*e) names_in(**e, out);
  }
  for (const ExprPtr& a : s.args) {
    if (a) names_in(*a, out);
  }
  for (const ExprPtr& a : s.operands) {
    if (a) names_in(*a, out);
  }
  for (const MatchArm& arm : s.arms) {
    if (arm.guard) names_in(*arm.guard, out);
    if (arm.value) names_in(*arm.value, out);
    if (arm.body) names_in(*arm.body, out);
  }
  if (s.body) names_in(*s.body, out);
  if (s.orelse) names_in(*s.orelse, out);
}

void names_in(const Block& block, std::set<std::string>& out) {
  for (const auto& s : block.stmts) names_in(*s, out);
}

std::vector<const Stmt*> statements(const Block& block) {
  std::vector<const Stmt*> out;
  for (const auto& s : block.stmts) out.push_back(s.get());
  return out;
}

class Lowerer {
 public:
  enum class Kind { Main, Def, Handler };

  Lowerer(const ProgramInfo& info, const LowerOptions& options, Module& module)
      : info_(info), options_(options), module_(module) {}

  void begin(Function& fn, Kind kind) {
    fn_ = &fn;
    kind_ = kind;
    scopes_.clear();
    scopes_.emplace_back();
    loops_.clear();
    constant_lists_.clear();
  }

  /// The list constants, each given a slot of the module's constants, and the function that
  /// builds them all, once, before the program starts (one that another names first).
  void constants(Function& fn) {
    std::vector<std::string> order;
    std::set<std::string> started;
    const auto visit = [&](const auto& self, const std::string& name) -> void {
      if (!started.insert(name).second) return;
      std::set<std::string> named;
      names_in(*info_.consts.at(name).init, named);
      for (const std::string& other : named) {
        if (list_constant(other)) self(self, other);
      }
      order.push_back(name);
    };
    for (const auto& entry : info_.consts) {
      if (list_constant(entry.first)) visit(visit, entry.first);
    }
    if (order.empty()) return;
    fn.name = "constants";
    begin(fn, Kind::Def);
    std::vector<Reg> built;
    for (const std::string& name : order) {
      const Reg value = expr(*info_.consts.at(name).init);
      constant_lists_[name] = value;
      built.push_back(value);
      constant_slots_[name] = static_cast<int>(module_.consts.size());
      module_.constant_slots.push_back(Module::ConstantSlot{static_cast<int>(module_.consts.size()), name});
      module_.consts.emplace_back();
    }
    const Reg all = fresh();
    Op& list = emit(OpCode::List, Span{});
    list.dst = all;
    list.args = std::move(built);
    list.index = 0;
    ret(all, Span{});
    finish(Span{});
  }

  /// The list constants these statements name, each read from its slot once, here at the
  /// start: a read of one reads its register where it is (`K[i]` copies nothing), as a
  /// variable's.
  void constant_lists(const std::vector<const Stmt*>& stmts) {
    std::set<std::string> named;
    for (const Stmt* s : stmts) names_in(*s, named);
    for (const std::string& name : named) {
      const auto slot = constant_slots_.find(name);
      if (slot == constant_slots_.end()) continue;
      const Reg value = fresh();
      Op& op = emit(OpCode::Const, info_.consts.at(name).init->span);
      op.dst = value;
      op.index = slot->second;
      constant_lists_[name] = value;
    }
  }

  /// A constant that is a list (or a Vec) or a map: built once, not written out where it is named.
  bool list_constant(const std::string& name) const {
    const auto found = info_.consts.find(name);
    if (found == info_.consts.end() || found->second.init == nullptr) return false;
    const Type::Kind kind = found->second.type.kind;
    return kind == Type::Kind::List || kind == Type::Kind::Vec || kind == Type::Kind::Map;
  }

  void params(const FuncDecl& decl, const FuncSig& sig) {
    for (std::size_t i = 0; i < decl.params.size(); ++i) {
      const Reg reg = fresh();
      fn_->params.push_back(decl.params[i].name);
      // Borrowed: a qubit parameter is never released by the callee.
      scopes_.back()[decl.params[i].name] = Slot{reg, affine(sig.params[i].second), false};
    }
    scopes_.emplace_back();
  }

  void finish(Span span) {
    release_all();
    emit(OpCode::Return, span);
  }

  void statement(const Stmt& s) { stmt(s); }

  Reg expression(const Expr& e) { return expr(e); }

  void ret(Reg value, Span span) { emit(OpCode::Return, span).a = value; }

  /// The program's start: `main` is called, with the arguments if it takes them, and what
  /// it returns becomes the exit status ($exit reads an Int or a Result<Unit, String>).
  void start_main(const FuncDecl& decl, const FuncSig& sig) {
    std::vector<Reg> args;
    if (!sig.params.empty()) {
      const Reg list = fresh();
      Op& get = emit(OpCode::Call, decl.span);
      get.dst = list;
      get.name = "args";
      args.push_back(list);
    }
    const Reg result = fresh();
    Op& call = emit(OpCode::CallFn, decl.span);
    call.dst = result;
    call.name = "main";
    call.args = std::move(args);
    if (sig.ret.kind == Type::Kind::Unit) return;
    Op& leave = emit(OpCode::Call, decl.span);
    leave.dst = fresh();
    leave.name = "$exit";
    leave.args = {result};
  }


 private:
  struct Slot {
    Reg reg = kNoReg;
    bool is_affine = false;
    bool owned = false;
  };

  Reg fresh() { return fn_->nregs++; }

  Op& emit(OpCode code, Span span) {
    Op op;
    op.code = code;
    op.span = span;
    fn_->ops.push_back(std::move(op));
    return fn_->ops.back();
  }

  int here() const { return static_cast<int>(fn_->ops.size()); }

  Reg constant(RuntimeValue value, Span span) {
    module_.consts.push_back(std::move(value));
    const Reg dst = fresh();
    Op& op = emit(OpCode::Const, span);
    op.dst = dst;
    op.index = static_cast<int>(module_.consts.size() - 1);
    return dst;
  }

  Slot* lookup(const std::string& name) {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
      const auto found = it->find(name);
      if (found != it->end()) return &found->second;
    }
    return nullptr;
  }

  // --- values read where they are ------------------------------------------------------
  // A list, a map, a text or a record can be large. Where one sits in a variable - the
  // variable itself, or an item, an entry or a field inside it - the code below reads it
  // there instead of copying it into a register to read the copy.

  /// True when `e` names a variable: a local, a parameter, a top-level variable or actor
  /// state (not a constant, `pi`, `self`, a variant or None, which are values of their own).
  bool is_variable(const Expr& e) {
    if (e.kind != Expr::Kind::Ident) return false;
    if (lookup(e.text) != nullptr) return true;
    if (const auto found = info_.consts.find(e.text); found != info_.consts.end() && found->second.init != nullptr) return false;
    if (e.text == "pi" || (e.text == "self" && kind_ == Kind::Handler)) return false;
    const Type::Kind kind = type_of(e).kind;
    if (kind == Type::Kind::Space) return false;
    if (e.text == "None" && kind == Type::Kind::Option) return false;
    if (info_.variants.count(e.text) != 0 && kind == Type::Kind::Enum) return false;
    return true;
  }

  /// A variable, or an item of a list, an entry of a map or a field of a struct inside one.
  bool sits_in_a_variable(const Expr& e) {
    switch (e.kind) {
      case Expr::Kind::Ident: return is_variable(e);
      case Expr::Kind::Index: {
        const Type::Kind base = type_of(*e.args[0]).kind;
        return (base == Type::Kind::List || base == Type::Kind::Map) && sits_in_a_variable(*e.args[0]);
      }
      case Expr::Kind::Field: return type_of(*e.args[0]).kind == Type::Kind::Struct && sits_in_a_variable(*e.args[0]);
      default: return false;
    }
  }

  static const std::string& root_name(const Expr& e) {
    const Expr* at = &e;
    while (at->kind != Expr::Kind::Ident) at = at->args[0].get();
    return at->text;
  }

  static bool can_be_large(const Type& t) {
    switch (t.kind) {
      case Type::Kind::List:
      case Type::Kind::Vec:
      case Type::Kind::Map:
      case Type::Kind::String:
      case Type::Kind::Struct:
      case Type::Kind::Enum:
      case Type::Kind::Option:
      case Type::Kind::Result: return true;
      default: return false;
    }
  }

  /// True when the variable `name` is itself an index or a key on the way to the place `e`
  /// (`m[name]`, `rows[name].cells`): the place is then found through that variable's own
  /// register, so the variable has to stay where it is for as long as the place is in use.
  static bool steps_through(const Expr& e, const std::string& name) {
    const Expr* at = e.kind == Expr::Kind::InOut ? e.args[0].get() : &e;
    while (at->kind == Expr::Kind::Index || at->kind == Expr::Kind::Field) {
      if (at->kind == Expr::Kind::Index && at->args[1]->kind == Expr::Kind::Ident && at->args[1]->text == name) return true;
      at = at->args[0].get();
    }
    return false;
  }

  /// True when the argument `a` of a call is handed over where it sits, uncopied.
  bool passes_in_place(const Expr& a) {
    return info_.widen.count(&a) == 0 && can_be_large(type_of(a)) && sits_in_a_variable(a);
  }

  /// The place of an argument that is read where it sits. A step into a list or a map can
  /// fail (no such item, no such entry), and so can a variable that never got its value:
  /// those are checked here, in the argument's turn, so that errors come in the order the
  /// arguments are written. The call itself then walks a place that is known to be there.
  int place_checked(const Expr& a) {
    const int index = place(a);
    const Place& p = module_.places[static_cast<std::size_t>(index)];
    bool can_fail = p.root == kNoReg;
    for (const Place::Step& step : p.steps) can_fail = can_fail || step.kind != Place::Step::Kind::Field;
    if (can_fail) emit(OpCode::Probe, a.span).index = index;
    return index;
  }

  Type type_of(const Expr& e) const {
    const auto it = info_.expr_types.find(&e);
    return it != info_.expr_types.end() ? it->second : Type{};
  }

  /// A top-level `let` in the outermost block is a variable that later
  /// chunks (the REPL) can still see: it lives in the variable store.
  bool declares_global() const { return kind_ == Kind::Main && scopes_.size() == 1; }

  void release_scope(const std::map<std::string, Slot>& scope, Span span) {
    for (const auto& [name, slot] : scope) {
      if (slot.is_affine && slot.owned) emit(OpCode::QRelease, span).a = slot.reg;
    }
  }

  void release_all() {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) release_scope(*it, Span{});
  }

  void push_scope() { scopes_.emplace_back(); }
  void pop_scope(Span span) {
    release_scope(scopes_.back(), span);
    scopes_.pop_back();
  }

  void block(const Block& b) {
    push_scope();
    for (const auto& s : b.stmts) stmt(*s);
    pop_scope(b.span);
  }

  // --- expressions -----------------------------------------------------------------
  Reg unary_op(OpCode code, const std::string& name, Reg a, Span span) {
    const Reg dst = fresh();
    Op& op = emit(code, span);
    op.dst = dst;
    op.a = a;
    op.name = name;
    return dst;
  }

  Reg binary_op(const std::string& name, Reg a, Reg b, Span span) {
    const Reg dst = fresh();
    Op& op = emit(OpCode::Binary, span);
    op.dst = dst;
    op.a = a;
    op.b = b;
    op.name = name;
    return dst;
  }

  Reg move_to_fresh(Reg src, Span span) {
    const Reg dst = fresh();
    Op& op = emit(OpCode::Move, span);
    op.dst = dst;
    op.a = src;
    return dst;
  }

  /// An integer of a fixed width narrower than 64 bits is kept in range after every operation,
  /// and an F32 is rounded to 32 bits. A U64, an I128 and a U128 are held at their own width.
  Reg narrowed(Reg value, const Type& t, Span span) {
    if (t.kind != Type::Kind::F32 && (!t.fixed() || t.bits() >= 64)) return value;
    return wrap(value, t, span);
  }

  /// `value` as an integer of the type `t`: the low bits are kept; as an F32: the nearest one.
  Reg wrap(Reg value, const Type& t, Span span) {
    const Reg dst = fresh();
    Op& op = emit(OpCode::Wrap, span);
    op.dst = dst;
    op.a = value;
    op.index = t.kind == Type::Kind::F32 ? 0 : t.is_unsigned() ? t.bits() : -t.bits();
    return dst;
  }

  /// The descriptor of a struct or an enum: what `print` shows for its values.
  int record(const std::string& name) {
    const auto found = record_index_.find(name);
    if (found != record_index_.end()) return found->second;
    auto type = std::make_shared<RecordType>();
    type->name = name;
    if (const auto st = info_.structs.find(name); st != info_.structs.end()) {
      for (const auto& [field, field_type] : st->second.fields) type->fields.push_back(field);
    } else if (const auto en = info_.enums.find(name); en != info_.enums.end()) {
      type->is_enum = true;
      for (const VariantInfo& v : en->second.variants) type->variants.push_back(v.name);
    }
    module_.records.push_back(std::move(type));
    const int index = static_cast<int>(module_.records.size() - 1);
    record_index_[name] = index;
    return index;
  }

  Reg make_record(int type, int tag, std::vector<Reg> parts, Span span) {
    const Reg dst = fresh();
    Op& op = emit(OpCode::Record, span);
    op.dst = dst;
    op.index = type;
    op.tag = tag;
    op.args = std::move(parts);
    return dst;
  }

  Reg part(Reg record_value, int index, Span span) {
    const Reg dst = fresh();
    Op& op = emit(OpCode::Part, span);
    op.dst = dst;
    op.a = record_value;
    op.index = index;
    return dst;
  }

  Reg tag_of(Reg record_value, Span span) {
    const Reg dst = fresh();
    Op& op = emit(OpCode::Tag, span);
    op.dst = dst;
    op.a = record_value;
    return dst;
  }

  int field_index(const Type& record_type, const std::string& field) const {
    const auto st = info_.structs.find(record_type.name);
    if (st == info_.structs.end()) return 0;
    const auto& fields = st->second.fields;  // the checker has found `field` among them
    const auto at = std::find_if(fields.begin(), fields.end(), [&field](const auto& f) { return f.first == field; });
    return at == fields.end() ? 0 : static_cast<int>(at - fields.begin());
  }

  // --- places ----------------------------------------------------------------------
  void build_place(const Expr& e, Place& p) {
    switch (e.kind) {
      case Expr::Kind::Index: {
        build_place(*e.args[0], p);
        Place::Step step;
        step.kind = type_of(*e.args[0]).kind == Type::Kind::Map ? Place::Step::Kind::Key : Place::Step::Kind::Index;
        step.reg = expr(*e.args[1]);
        p.steps.push_back(step);
        break;
      }
      case Expr::Kind::Field: {
        build_place(*e.args[0], p);
        Place::Step step;
        step.kind = Place::Step::Kind::Field;
        step.field = field_index(type_of(*e.args[0]), e.text);
        p.steps.push_back(step);
        break;
      }
      default:  // a variable: the checker lets nothing else stand here
        if (const Slot* slot = lookup(e.text)) {
          p.root = slot->reg;
        } else {
          p.var = e.text;
        }
        break;
    }
  }

  /// The place `e` names. Its index and key expressions are evaluated here, once, left to right.
  int place(const Expr& e) {
    Place p;
    build_place(e, p);
    module_.places.push_back(std::move(p));
    return static_cast<int>(module_.places.size() - 1);
  }

  Reg load(int place_index, Span span) {
    const Reg dst = fresh();
    Op& op = emit(OpCode::Load, span);
    op.dst = dst;
    op.index = place_index;
    return dst;
  }

  // --- loops -----------------------------------------------------------------------
  struct Loop {
    std::size_t depth = 0;        ///< scopes open when the loop began
    std::vector<int> breaks;      ///< jumps to the end of the loop
    std::vector<int> continues;   ///< jumps to its next pass
  };

  /// `break` and `continue` leave the blocks opened inside the loop: their qubits go back.
  void leave_loop(bool is_break, Span span) {
    Loop& loop = loops_.back();
    for (std::size_t i = scopes_.size(); i-- > loop.depth;) release_scope(scopes_[i], span);
    (is_break ? loop.breaks : loop.continues).push_back(here());
    emit(OpCode::Jump, span);
  }

  void patch(const std::vector<int>& jumps, int target) {
    for (const int at : jumps) fn_->ops[static_cast<std::size_t>(at)].index = target;
  }

  /// The value of a qubit variable, taken out of the variable.
  Reg take_variable(const Expr& ident) {
    if (Slot* slot = lookup(ident.text)) {
      const Reg dst = move_to_fresh(slot->reg, ident.span);
      emit(OpCode::Clear, ident.span).a = slot->reg;
      return dst;
    }
    const Reg dst = fresh();
    Op& get = emit(OpCode::GetVar, ident.span);
    get.dst = dst;
    get.name = ident.text;
    const Reg unit = constant(UnitV{}, ident.span);
    Op& set = emit(OpCode::SetVar, ident.span);
    set.a = unit;
    set.name = ident.text;
    return dst;
  }

  /// The tag of a variant, by its name: `Some` and `Err` are 1, `None` and `Ok` 0 (the
  /// language keeps those names for Option and Result); an enum's variant has its own.
  int variant_tag(const std::string& name) const {
    if (name == "Some" || name == "Err") return 1;
    if (name == "None" || name == "Ok") return 0;
    const auto found = info_.variants.find(name);
    return found != info_.variants.end() ? found->second.second : 0;
  }

  /// Tests `value` against `p`: each test jumps away when it fails (`fails`), and the names
  /// get their values (`names`). Inside a variant, each value it holds is read only once the
  /// variant has been found to be the one. `tag`: the value's tag, when it is read already.
  void test_pattern(Reg value, const Pattern& p, Reg tag, std::vector<int>& fails, std::vector<std::pair<std::string, Reg>>& names) {
    if (p.variant == "_") return;
    if (p.variant.empty() && !p.name.empty()) {
      names.emplace_back(p.name, value);
      return;
    }
    Reg is = kNoReg;
    if (!p.variant.empty()) {
      if (tag == kNoReg) tag = tag_of(value, p.span);
      const Reg want = constant(static_cast<std::int64_t>(variant_tag(p.variant)), p.span);
      is = binary_op("==", tag, want, p.span);
    } else if (p.upto) {  // a range: not below its start, and below its end
      const Reg from = binary_op(">=", value, expr(*p.value), p.span);
      fails.push_back(here());
      emit(OpCode::JumpIfNot, p.span).a = from;
      is = binary_op("<", value, expr(*p.upto), p.span);
    } else {
      is = binary_op("==", value, expr(*p.value), p.span);
    }
    fails.push_back(here());
    emit(OpCode::JumpIfNot, p.span).a = is;
    for (std::size_t k = 0; k < p.held.size(); ++k) {
      const Pattern& inner = p.held[k];
      if (inner.variant == "_") continue;
      test_pattern(part(value, static_cast<int>(k), inner.span), inner, kNoReg, fails, names);
    }
  }

  /// A `match`: the cases are tried in order, and the first that takes the value runs. Of
  /// a statement each case is a block; where the `match` gives a value (`gives`) each is an
  /// expression, and its value lands in the register this returns.
  Reg match(const Expr& on, const std::vector<MatchArm>& arms, Span span, bool gives) {
    const Type subject_type = type_of(on);
    Reg subject = expr(on);
    // A case of a statement may assign the variable it looks into: it reads the value as it was.
    if (!gives && on.kind == Expr::Kind::Ident && lookup(on.text) != nullptr) subject = move_to_fresh(subject, span);
    const bool by_variant = subject_type.kind == Type::Kind::Enum || subject_type.kind == Type::Kind::Option ||
                            subject_type.kind == Type::Kind::Result;
    const Reg tag = by_variant ? tag_of(subject, span) : kNoReg;
    const Reg result = gives ? fresh() : kNoReg;
    std::vector<int> to_end;
    for (const MatchArm& arm : arms) {
      // Each way the case takes a value is tried in turn: the first that holds goes to the
      // body, and when none does the next case is tried.
      std::vector<int> to_body;
      std::vector<int> to_next;
      std::vector<std::pair<std::string, Reg>> names;
      for (std::size_t i = 0; i < arm.alts.size() && !arm.takes_all(); ++i) {
        std::vector<int> fails;  // the jumps taken when this way does not hold
        std::vector<std::pair<std::string, Reg>> mine;
        test_pattern(subject, arm.alts[i], tag, fails, mine);
        if (arm.alts.size() == 1) {
          names = std::move(mine);
        } else if (i == 0) {
          // The names of a case with several ways: each way that holds puts its values in
          // the same registers, which the body reads.
          for (const auto& [name, reg] : mine) names.emplace_back(name, move_to_fresh(reg, arm.alts[i].span));
        } else {
          for (const auto& [name, reg] : mine) {
            for (const auto& [known, into] : names) {
              if (known != name) continue;
              Op& op = emit(OpCode::Move, arm.alts[i].span);
              op.dst = into;
              op.a = reg;
              break;
            }
          }
        }
        if (i + 1 < arm.alts.size()) {
          to_body.push_back(here());
          emit(OpCode::Jump, arm.alts[i].span);
          patch(fails, here());
        } else {
          to_next = std::move(fails);
        }
      }
      patch(to_body, here());
      push_scope();
      for (const auto& [name, reg] : names) scopes_.back()[name] = Slot{reg, false, false};
      if (arm.guard) {  // read once the names are bound; when it does not hold, the next case is tried
        const Reg holds = expr(*arm.guard);
        to_next.push_back(here());
        emit(OpCode::JumpIfNot, arm.guard->span).a = holds;
      }
      if (gives) {
        const Reg value = expr(*arm.value);
        Op& op = emit(OpCode::Move, arm.span);
        op.dst = result;
        op.a = value;
      } else {
        for (const auto& inner : arm.body->stmts) stmt(*inner);
      }
      pop_scope(arm.span);
      to_end.push_back(here());
      emit(OpCode::Jump, arm.span);
      patch(to_next, here());
    }
    patch(to_end, here());
    return result;
  }

  Reg short_circuit(const Expr& e) {
    // a && b: if (!a) result = false else result = b;   a || b: if (a) result = true else result = b
    const bool is_and = e.text == "&&";
    const Reg dst = fresh();
    const Reg lhs = expr(*e.args[0]);
    Op& first = emit(OpCode::Move, e.span);
    first.dst = dst;
    first.a = lhs;
    Reg test = dst;
    if (!is_and) test = unary_op(OpCode::Unary, "!", dst, e.span);
    const int jump = here();
    emit(OpCode::JumpIfNot, e.span).a = test;
    const Reg rhs = expr(*e.args[1]);
    Op& second = emit(OpCode::Move, e.span);
    second.dst = dst;
    second.a = rhs;
    fn_->ops[static_cast<std::size_t>(jump)].index = here();
    return dst;
  }

  Reg space_or_value(const Expr& e) {
    if (type_of(e).kind == Type::Kind::Space) return constant(e.text, e.span);
    return expr(e);
  }

  int plan(std::string source, std::string space, std::vector<RoutePlan::Step> steps, bool approximate) {
    RoutePlan p;
    p.source = std::move(source);
    p.space = std::move(space);
    p.steps = std::move(steps);
    p.approximate = approximate;
    module_.plans.push_back(std::move(p));
    return static_cast<int>(module_.plans.size() - 1);
  }

  int qop(QTemplate t) {
    module_.qops.push_back(std::move(t));
    return static_cast<int>(module_.qops.size() - 1);
  }

  Reg call(const Expr& e) {
    const std::string& fn = e.text;
    using Step = RoutePlan::Step;
    if (info_.funcs.count(fn) != 0) {
      // Arguments left to right; of an `inout` one, the indexes and keys on the way to its place.
      std::vector<Reg> args;
      std::vector<int> lent;
      std::vector<int> seen;
      std::vector<std::string> handed;  // variables this call already holds (a second use of one is copied)
      for (std::size_t i = 0; i < e.args.size(); ++i) {
        const Expr& a = *e.args[i];
        if (a.kind == Expr::Kind::InOut) {
          if (lent.empty()) lent.assign(e.args.size(), -1);
          lent[i] = place(*a.args[0]);
          handed.push_back(root_name(*a.args[0]));
          args.push_back(kNoReg);
        } else if (passes_in_place(a) && std::find(handed.begin(), handed.end(), root_name(a)) == handed.end() &&
                   std::none_of(e.args.begin(), e.args.end(), [&](const ExprPtr& other) {
                     return other.get() != &a && steps_through(*other, root_name(a));
                   })) {
          // (A variable that another argument's place is found through is copied instead:
          // moved out, it would take the key of that place with it.)
          if (seen.empty()) seen.assign(e.args.size(), -1);
          seen[i] = place_checked(a);
          handed.push_back(root_name(a));
          args.push_back(kNoReg);
        } else {
          args.push_back(expr(a));
        }
      }
      const Reg dst = fresh();
      Op& op = emit(OpCode::CallFn, e.span);
      op.dst = dst;
      op.name = fn;
      op.args = std::move(args);
      op.lent = std::move(lent);
      op.seen = std::move(seen);
      return dst;
    }
    if (info_.actors.count(fn) != 0) return unary_op(OpCode::ActorRef, fn, expr(*e.args[0]), e.span);

    // --- structs, variants, Option, Result, maps ------------------------------------
    // What is built from a struct or an enum with type parameters is the struct or enum made
    // for this use: the type of the expression names it (`Pair<Int, String>`, `Tree<Int>`).
    if (info_.structs.count(fn) != 0 || info_.patterns.count(fn) != 0) {
      std::vector<Reg> parts;
      for (const ExprPtr& a : e.args) parts.push_back(expr(*a));
      return make_record(record(info_.patterns.count(fn) != 0 ? type_of(e).name : fn), 0, std::move(parts), e.span);
    }
    if (const auto found = info_.variants.find(fn); found != info_.variants.end()) {
      std::vector<Reg> parts;
      for (const ExprPtr& a : e.args) parts.push_back(expr(*a));
      const std::string owner = info_.patterns.count(found->second.first) != 0 ? type_of(e).name : found->second.first;
      return make_record(record(owner), found->second.second, std::move(parts), e.span);
    }
    if (fn == "Some" || fn == "Ok" || fn == "Err") {
      std::vector<Reg> parts;
      for (const ExprPtr& a : e.args) parts.push_back(expr(*a));
      return make_record(fn == "Some" ? 0 : 1, fn == "Ok" ? 0 : 1, std::move(parts), e.span);
    }
    if (fn == "map" && e.args.empty()) return constant(MapV{}, e.span);

    // --- conversions to an integer of a fixed width ----------------------------------
    if (fn == "u8" || fn == "u16" || fn == "u32" || fn == "u64" || fn == "i8" || fn == "i16" || fn == "i32" || fn == "u128" ||
        fn == "i128") {
      return wrap(expr(*e.args[0]), type_of(e), e.span);
    }

    // --- changes made where the value is ---------------------------------------------
    if (fn == "append" || fn == "pop" || fn == "clear" || fn == "erase") {
      const int target = place(*e.args[0]);
      std::vector<Reg> args;
      for (std::size_t i = 1; i < e.args.size(); ++i) args.push_back(expr(*e.args[i]));
      const Reg dst = fresh();
      Op& op = emit(OpCode::Mutate, e.span);
      op.dst = dst;
      op.name = fn;
      op.index = target;
      op.args = std::move(args);
      return dst;
    }

    // --- geometric queries: one RoutePlan each -------------------------------------
    int plan_index = -1;
    std::size_t first = 1;
    if (fn == "nearest") {
      plan_index = plan(fn, e.args[0]->text, {Step::Descend, Step::Beam, Step::Take}, true);
    } else if (fn == "hop") {
      plan_index = plan(fn, e.args[0]->text, {Step::Descend}, true);
    } else if (fn == "refine") {
      plan_index = plan(fn, "", {Step::Beam}, true);
      first = 0;
    } else if (fn == "take") {
      plan_index = plan(fn, "", {Step::Take}, true);
      first = 0;
    } else if (fn == "within") {
      plan_index = plan(fn, e.args[0]->text, {Step::Radius}, true);
    } else if (fn == "arc") {
      plan_index = plan(fn, e.args[0]->text, {Step::Arc}, true);
    } else if (fn == "exact") {
      plan_index = plan(fn, e.args[0]->text, {Step::Scan, Step::Take}, false);
    }
    if (plan_index >= 0) {
      std::vector<Reg> args;
      for (std::size_t i = first; i < e.args.size(); ++i) args.push_back(expr(*e.args[i]));
      const Reg dst = fresh();
      Op& op = emit(OpCode::Route, e.span);
      op.dst = dst;
      op.index = plan_index;
      op.args = std::move(args);
      return dst;
    }

    // --- quantum values ------------------------------------------------------------------
    if (fn == "qubit" || fn == "qreg") {
      const Reg count = fn == "qreg" ? expr(*e.args[0]) : kNoReg;
      const Reg dst = fresh();
      Op& op = emit(OpCode::QAlloc, e.span);
      op.dst = dst;
      op.a = count;
      op.index = fn == "qreg" ? 1 : 0;
      return dst;
    }
    if (fn == "expect" || fn == "prob" || fn == "q_angle_sim" || fn == "q_swap_kernel") {
      QTemplate t;
      if (fn == "expect") {
        t.kind = quantum::Instr::Kind::Expect;
        t.text = expr(*e.args[0]);
        for (std::size_t i = 1; i < e.args.size(); ++i) t.operands.push_back(expr(*e.args[i]));
      } else if (fn == "prob") {
        t.kind = quantum::Instr::Kind::Expect;
        t.name = "prob";
        t.operands.push_back(expr(*e.args[0]));
      } else if (fn == "q_angle_sim") {
        t.kind = quantum::Instr::Kind::SwapTest;
        t.operands.push_back(expr(*e.args[0]));
        t.operands.push_back(expr(*e.args[1]));
      } else {
        t.kind = quantum::Instr::Kind::SwapKernel;
        t.name = e.args[2]->text;
        t.params.push_back(expr(*e.args[0]));
        t.params.push_back(expr(*e.args[1]));
      }
      const Reg dst = fresh();
      const int index = qop(std::move(t));
      Op& op = emit(OpCode::QValue, e.span);
      op.dst = dst;
      op.index = index;
      return dst;
    }

    // --- typed binary records: the layout of the type travels with the call -------------------
    if (fn == "pack" || fn == "unpack") {
      const Type whole = type_of(e);
      const Type packed = fn == "pack" ? type_of(*e.args[0]) : (whole.elem ? *whole.elem : Type{});
      // What is packed is read where it sits, like the argument of any other built-in.
      const Expr& a = *e.args[0];
      const bool in_place = !(a.kind == Expr::Kind::Ident && lookup(a.text) != nullptr) && passes_in_place(a);
      std::vector<int> seen;
      if (in_place) seen = {place_checked(a), -1};
      const Reg value = in_place ? kNoReg : expr(a);
      const Reg layout = constant(parse_pack_layout(pack_layout(packed, info_)), e.span);
      const Reg dst = fresh();
      Op& op = emit(OpCode::Call, e.span);
      op.dst = dst;
      op.name = fn;
      op.args = {value, layout};
      op.seen = std::move(seen);
      return dst;
    }

    // --- everything else is a built-in call; a space argument travels as its name ---
    std::vector<Reg> args;
    std::vector<int> seen;
    for (std::size_t i = 0; i < e.args.size(); ++i) {
      const Expr& a = *e.args[i];
      // A local variable is a register already; anything else that sits in a variable is read there.
      const bool is_local = a.kind == Expr::Kind::Ident && lookup(a.text) != nullptr;
      if (!is_local && passes_in_place(a)) {
        if (seen.empty()) seen.assign(e.args.size(), -1);
        seen[i] = place_checked(a);
        args.push_back(kNoReg);
      } else {
        args.push_back(space_or_value(a));
      }
    }
    if (fn == "count_ones" || fn == "leading_zeros" || fn == "trailing_zeros" || fn == "rotate_left" || fn == "rotate_right") {
      // The bits of an integer: its width and sign travel with the call, as with `Wrap`.
      const Type t = type_of(*e.args[0]);
      const int width = t.fixed() ? (t.is_unsigned() ? t.bits() : -t.bits()) : -64;
      args.push_back(constant(static_cast<std::int64_t>(width), e.span));
      if (!seen.empty()) seen.push_back(-1);
    }
    const Reg dst = fresh();
    Op& op = emit(OpCode::Call, e.span);
    op.dst = dst;
    op.name = fn;
    op.args = std::move(args);
    op.seen = std::move(seen);
    // A function of numbers works on Floats: an F32 it gives is rounded to 32 bits here.
    if (type_of(e).kind == Type::Kind::F32) return narrowed(dst, type_of(e), e.span);
    if (fn == "keys" || fn == "values") {
      // A list of bytes and a list of numbers have their own compact forms.
      const Type t = type_of(e);
      const Type::Kind item = t.elem ? t.elem->kind : Type::Kind::Any;
      if (item == Type::Kind::U8 || item == Type::Kind::Float) {
        const Reg packed = fresh();
        Op& pack = emit(OpCode::Call, e.span);
        pack.dst = packed;
        pack.name = item == Type::Kind::U8 ? "$bytes" : "$vec";
        pack.args = {dst};
        return packed;
      }
    }
    return dst;
  }

  /// The value of an expression, converted where the checker saw an Int flow into a Float.
  Reg expr(const Expr& e) {
    const Reg value = expr_raw(e);
    if (info_.widen.count(&e) == 0) return value;
    const Reg dst = fresh();
    Op& op = emit(OpCode::Call, e.span);
    op.dst = dst;
    op.name = "float";
    op.args = {value};
    return dst;
  }

  static bool is_numbers(const Type& t) {
    return t.kind == Type::Kind::Vec || (t.kind == Type::Kind::List && t.elem && t.elem->kind == Type::Kind::Float);
  }

  /// The value of a variable by its name: its register, or the named variable it is.
  Reg read_name(const std::string& name, const Span& span) {
    if (const Slot* slot = lookup(name)) return slot->reg;
    const Reg dst = fresh();
    Op& op = emit(OpCode::GetVar, span);
    op.dst = dst;
    op.name = name;
    return dst;
  }

  /// A call of `e.text` that names a built-in: no function, actor, struct or variant of the program.
  bool names_builtin(const Expr& e) const {
    const std::string& fn = e.text;
    return info_.funcs.count(fn) == 0 && info_.actors.count(fn) == 0 && info_.structs.count(fn) == 0 &&
           info_.variants.count(fn) == 0 && info_.patterns.count(fn) == 0;
  }

  /// Arithmetic on vectors (and dot, norm, matvec, dots, distances) as one fused kernel: its
  /// leaves worked out first, left to right, then the kernel over them.
  bool fused(const Expr& e, Reg& dst) {
    if (e.kind != Expr::Kind::Binary && e.kind != Expr::Kind::Unary && e.kind != Expr::Kind::Call) return false;
    fuse::Plan plan;
    const fuse::TypeOf type_fn = [this](const Expr& x) { return type_of(x); };
    const fuse::Builtin builtin_fn = [this](const Expr& x) { return x.kind == Expr::Kind::Call && names_builtin(x); };
    if (!fuse::plan(e, type_fn, builtin_fn, plan)) return false;
    std::vector<Reg> leaves;
    for (const Expr* leaf : plan.exprs) leaves.push_back(expr(*leaf));
    dst = fresh();
    Op& op = emit(OpCode::Fused, e.span);
    op.dst = dst;
    op.args = std::move(leaves);
    op.name = plan.kernel.name;
    op.index = static_cast<int>(module_.kernels.size());
    module_.kernels.push_back(std::move(plan.kernel));
    return true;
  }

  Reg expr_raw(const Expr& e) {
    // `inout` stands only in front of an argument of a call (see call()), and the checker turns
    // each `fn` into a function of its own (fn_values, below).
    assert(e.kind != Expr::Kind::InOut && (e.kind != Expr::Kind::Lambda || info_.fn_values.count(&e) != 0));
    // The name of a function, or a `fn`, where a value is used: the function with a copy of
    // what it takes along.
    if (const auto made = info_.fn_values.find(&e); made != info_.fn_values.end()) {
      std::vector<Reg> taken;
      for (const std::string& name : made->second.taken) taken.push_back(read_name(name, e.span));
      const Reg dst = fresh();
      Op& op = emit(OpCode::MakeFn, e.span);
      op.dst = dst;
      op.name = made->second.target;
      op.args = std::move(taken);
      return dst;
    }
    if (Reg dst = kNoReg; fused(e, dst)) return dst;
    switch (e.kind) {
      case Expr::Kind::Int:
        if (type_of(e).wide()) {  // the literal's 128 bits: its high word and its low one
          const uint128 bits = (static_cast<uint128>(e.high) << 64) | static_cast<std::uint64_t>(e.integer);
          if (type_of(e).kind == Type::Kind::U128) return constant(U128V{bits}, e.span);
          return constant(I128V{static_cast<int128>(bits)}, e.span);
        }
        if (type_of(e).kind == Type::Kind::U64) return constant(static_cast<std::uint64_t>(e.integer), e.span);
        if (type_of(e).kind == Type::Kind::F32) return constant(f32_rounded(static_cast<double>(e.integer)), e.span);
        return constant(e.integer, e.span);
      case Expr::Kind::Float:
        if (type_of(e).kind == Type::Kind::F32) return constant(f32_rounded(e.number), e.span);
        return constant(e.number, e.span);
      case Expr::Kind::String: return constant(e.text, e.span);
      case Expr::Kind::Bool: return constant(e.boolean, e.span);
      case Expr::Kind::Duration: return constant(DurationV{duration_seconds(e, options_.dt)}, e.span);
      case Expr::Kind::Angle: return constant(AngleV{e.number}, e.span);
      case Expr::Kind::Ident: {
        if (const Slot* slot = lookup(e.text)) return slot->reg;
        if (const auto list = constant_lists_.find(e.text); list != constant_lists_.end()) return list->second;
        // A constant is its value, written out where the name stands.
        if (const auto found = info_.consts.find(e.text); found != info_.consts.end() && found->second.init != nullptr) {
          return expr(*found->second.init);
        }
        // `pi` and `self` are reserved names: the checker lets nothing else be called so.
        if (e.text == "pi") return constant(3.14159265358979323846, e.span);
        if (e.text == "self" && kind_ == Kind::Handler) {
          const Reg dst = fresh();
          emit(OpCode::Self, e.span).dst = dst;
          return dst;
        }
        if (e.text == "None" && type_of(e).kind == Type::Kind::Option) return make_record(0, 0, {}, e.span);
        if (const auto found = info_.variants.find(e.text); found != info_.variants.end() && type_of(e).kind == Type::Kind::Enum) {
          return make_record(record(type_of(e).name), found->second.second, {}, e.span);  // the enum made for this use, if from a pattern
        }
        const Reg dst = fresh();
        Op& op = emit(OpCode::GetVar, e.span);
        op.dst = dst;
        op.name = e.text;
        return dst;
      }
      case Expr::Kind::List: {
        std::vector<Reg> items;
        for (const ExprPtr& item : e.args) items.push_back(expr(*item));
        const Reg dst = fresh();
        Op& op = emit(OpCode::List, e.span);
        op.dst = dst;
        op.args = std::move(items);
        const Type list = type_of(e);
        op.index = is_numbers(list) ? 1 : 0;  // a Vec and a List<Float> are one thing
        if (list.kind == Type::Kind::List && list.elem && list.elem->kind == Type::Kind::U8) op.index = 2;  // Bytes
        return dst;
      }
      case Expr::Kind::Repeat: {  // [x; N]: x worked out once, then N copies of it
        const Reg item = expr(*e.args[0]);
        const Reg dst = fresh();
        Op& op = emit(OpCode::List, e.span);
        op.dst = dst;
        const Type list = type_of(e);
        op.index = is_numbers(list) ? 1 : 0;
        if (list.kind == Type::Kind::List && list.elem && list.elem->kind == Type::Kind::U8) op.index = 2;  // Bytes
        const auto count = info_.repeat_counts.find(&e);
        op.tag = count != info_.repeat_counts.end() ? static_cast<int>(count->second) : 0;
        if (op.tag > 0) op.args.push_back(item);  // no copies: an empty list, x still worked out
        return dst;
      }
      case Expr::Kind::Map: {
        // A new map, then each entry set in turn: a key, then its value.
        const Reg dst = constant(MapV{}, e.span);
        for (std::size_t i = 0; i + 1 < e.args.size(); i += 2) {
          Place p;
          p.root = dst;
          p.steps.push_back(Place::Step{Place::Step::Kind::Key, expr(*e.args[i]), 0});
          const Reg value = expr(*e.args[i + 1]);
          module_.places.push_back(std::move(p));
          Op& store = emit(OpCode::Store, e.args[i]->span);
          store.a = value;
          store.index = static_cast<int>(module_.places.size() - 1);
        }
        return dst;
      }
      case Expr::Kind::Unary: {
        const Type t = type_of(e);
        bool negative = false;
        std::uint64_t magnitude = 0;
        uint128 wide = 0;
        if (e.text == "-" && t.wide() && wide_literal(e, negative, wide)) {  // a constant of that type
          if (t.kind == Type::Kind::U128) return constant(U128V{0}, e.span);
          return constant(I128V{static_cast<int128>(0 - wide)}, e.span);
        }
        if (e.text == "-" && t.fixed() && int_literal(e, negative, magnitude)) {  // a constant of that type
          if (t.kind == Type::Kind::U64) return constant(std::uint64_t{0}, e.span);
          return constant(static_cast<std::int64_t>(0 - magnitude), e.span);
        }
        return narrowed(unary_op(OpCode::Unary, e.text, expr(*e.args[0]), e.span), t, e.span);
      }
      case Expr::Kind::Binary: {
        if (e.text == "&&" || e.text == "||") return short_circuit(e);
        const Reg a = expr(*e.args[0]);
        const Reg b = expr(*e.args[1]);
        if (e.text == "<<" || e.text == ">>") {
          const Reg dst = binary_op(e.text, a, b, e.span);
          fn_->ops.back().tag = type_of(*e.args[0]).bits();
          return narrowed(dst, type_of(e), e.span);
        }
        if (e.text == "~") {
          const Reg dst = fresh();
          Op& op = emit(OpCode::Call, e.span);
          op.dst = dst;
          op.name = "cdist";
          op.args = {a, b};
          return dst;
        }
        return narrowed(binary_op(e.text, a, b, e.span), type_of(e), e.span);
      }
      case Expr::Kind::Call: return call(e);
      case Expr::Kind::Index: {
        // An item of something that sits in a variable is read there: only the item is copied.
        // (A local variable is a register, which Index reads in place already.)
        const Expr& base = *e.args[0];
        if (!(base.kind == Expr::Kind::Ident && lookup(base.text) != nullptr) && sits_in_a_variable(base)) {
          return load(place(e), e.span);
        }
        const Reg a = expr(*e.args[0]);
        const Reg b = expr(*e.args[1]);
        const Reg dst = fresh();
        Op& op = emit(OpCode::Index, e.span);
        op.dst = dst;
        op.a = a;
        op.b = b;
        return dst;
      }
      case Expr::Kind::Field: {
        const Type base = type_of(*e.args[0]);
        if (base.kind == Type::Kind::Struct) {
          const Expr& of = *e.args[0];
          if (!(of.kind == Expr::Kind::Ident && lookup(of.text) != nullptr) && sits_in_a_variable(of)) {
            return load(place(e), e.span);  // only the field is copied, not the struct it is in
          }
          return part(expr(of), field_index(base, e.text), e.span);
        }
        return unary_op(OpCode::Field, e.text, expr(*e.args[0]), e.span);
      }
      case Expr::Kind::Try: {
        // The value inside a Some or an Ok; a None or an Err leaves the function as its result.
        const Type t = type_of(*e.args[0]);
        const Reg value = expr(*e.args[0]);
        const Reg want = constant(std::int64_t{t.kind == Type::Kind::Option ? 1 : 0}, e.span);
        const Reg holds = binary_op("==", tag_of(value, e.span), want, e.span);
        const int to_leave = here();
        emit(OpCode::JumpIfNot, e.span).a = holds;
        const bool empty = t.kind == Type::Kind::Result && t.elem && t.elem->kind == Type::Kind::Unit;
        const Reg dst = fresh();
        if (empty) {
          const Reg unit = constant(UnitV{}, e.span);
          Op& op = emit(OpCode::Move, e.span);
          op.dst = dst;
          op.a = unit;
        } else {
          Op& op = emit(OpCode::Part, e.span);
          op.dst = dst;
          op.a = value;
          op.index = 0;
        }
        const int over = here();
        emit(OpCode::Jump, e.span);
        fn_->ops[static_cast<std::size_t>(to_leave)].index = here();
        release_all();
        emit(OpCode::Return, e.span).a = value;
        fn_->ops[static_cast<std::size_t>(over)].index = here();
        return dst;
      }
      case Expr::Kind::Ask: {
        const Reg target = expr(*e.args[0]);
        std::vector<Reg> args;
        for (std::size_t i = 1; i < e.args.size(); ++i) args.push_back(expr(*e.args[i]));
        const Reg dst = fresh();
        Op& op = emit(OpCode::Ask, e.span);
        op.dst = dst;
        op.a = target;
        op.name = e.text;
        op.args = std::move(args);
        return dst;
      }
      case Expr::Kind::Await: return unary_op(OpCode::Await, "", expr(*e.args[0]), e.span);
      case Expr::Kind::Measure: return unary_op(OpCode::QMeasure, "", expr(*e.args[0]), e.span);
      case Expr::Kind::Apply: {
        const Reg callee = expr(*e.args[0]);
        std::vector<Reg> args;
        for (std::size_t i = 1; i < e.args.size(); ++i) args.push_back(expr(*e.args[i]));
        const Reg dst = fresh();
        Op& op = emit(OpCode::CallValue, e.span);
        op.dst = dst;
        op.a = callee;
        op.args = std::move(args);
        return dst;
      }
      case Expr::Kind::Match: return match(*e.args[0], e.arms, e.span, true);
      case Expr::Kind::InOut:   // never here (asserted above)
      case Expr::Kind::Lambda:  // never here (asserted above)
      case Expr::Kind::DurationOf: break;
    }
    // What is left is a `durationof`: the time its block takes.
    emit(OpCode::DurBegin, e.span);
    push_scope();
    for (const auto& s : e.block->stmts) stmt(*s);
    scopes_.pop_back();
    const Reg dst = fresh();
    emit(OpCode::DurEnd, e.span).dst = dst;
    return dst;
  }

  // --- statements ----------------------------------------------------------------------
  void quantum(QTemplate t, Span span) {
    const int index = qop(std::move(t));
    emit(OpCode::Quantum, span).index = index;
  }

  std::vector<Reg> operands(const std::vector<ExprPtr>& list) {
    std::vector<Reg> regs;
    for (const ExprPtr& o : list) regs.push_back(expr(*o));
    return regs;
  }

  void stmt(const Stmt& s) {
    switch (s.kind) {
      case Stmt::Kind::Let:
      case Stmt::Kind::Var: {
        Reg value = kNoReg;
        bool is_affine = false;
        if (!s.value) {
          value = constant(DurationV{-1.0}, s.span);  // an unresolved stretch
        } else {
          is_affine = affine(type_of(*s.value));
          if (is_affine && s.value->kind == Expr::Kind::Ident) {
            value = take_variable(*s.value);
          } else {
            value = expr(*s.value);
          }
        }
        if (s.name == "_" && s.kind == Stmt::Kind::Let && !is_affine) break;  // evaluated and not kept
        if (declares_global()) {
          Op& op = emit(OpCode::SetVar, s.span);
          op.a = value;
          op.name = s.name;
        } else {
          // A fresh register: the variable must not alias the register of another one.
          scopes_.back()[s.name] = Slot{move_to_fresh(value, s.span), is_affine, true};
        }
        break;
      }
      case Stmt::Kind::Assign: {
        const Expr& v = *s.value;
        if (!s.target && s.op.empty() && v.kind == Expr::Kind::Call && v.text == "push" && info_.funcs.count("push") == 0 && v.args.size() == 2 &&
            v.args[0]->kind == Expr::Kind::Ident && v.args[0]->text == s.name) {
          // `xs = push(xs, item);` grows the list where it is instead of copying it.
          const Reg item = expr(*v.args[1]);
          Op& op = emit(OpCode::Append, s.span);
          op.a = item;
          if (const Slot* slot = lookup(s.name)) {
            op.dst = slot->reg;
          } else {
            op.name = s.name;
          }
          break;
        }
        // `x op= v` is `x = x op v`; the place is found once.
        const auto slot_type = info_.var_types.find(&s);
        const Type held = slot_type != info_.var_types.end() ? slot_type->second : Type{};
        if (!s.target && s.op == "+" && held.kind == Type::Kind::String && type_of(v).kind == Type::Kind::String) {
          // `text += more;` grows the string where it is instead of copying it.
          const Reg more = expr(v);
          Op& op = emit(OpCode::Append, s.span);
          op.a = more;
          if (const Slot* slot = lookup(s.name)) {
            op.dst = slot->reg;
          } else {
            op.name = s.name;
          }
          break;
        }
        const auto combined = [&](Reg current, Reg operand) {
          const Reg result = binary_op(s.op, current, operand, s.span);
          if (s.op == "<<" || s.op == ">>") fn_->ops.back().tag = held.bits();
          return narrowed(result, held, s.span);
        };
        if (s.target) {
          const int target = place(*s.target);
          Reg value = kNoReg;
          if (s.op.empty()) {
            value = expr(*s.value);
          } else {
            const Reg current = load(target, s.span);
            value = combined(current, expr(*s.value));
          }
          Op& op = emit(OpCode::Store, s.span);
          op.a = value;
          op.index = target;
          break;
        }
        if (const Slot* slot = lookup(s.name)) {
          const Reg held_in = slot->reg;
          const Reg value = s.op.empty() ? expr(*s.value) : combined(held_in, expr(*s.value));
          Op& op = emit(OpCode::Move, s.span);
          op.dst = held_in;
          op.a = value;
        } else {
          Reg value = kNoReg;
          if (s.op.empty()) {
            value = expr(*s.value);
          } else {
            const Reg current = fresh();
            Op& get = emit(OpCode::GetVar, s.span);
            get.dst = current;
            get.name = s.name;
            value = combined(current, expr(*s.value));
          }
          Op& op = emit(OpCode::SetVar, s.span);
          op.a = value;
          op.name = s.name;
        }
        break;
      }
      case Stmt::Kind::Break: leave_loop(true, s.span); break;
      case Stmt::Kind::Continue: leave_loop(false, s.span); break;
      case Stmt::Kind::Match:
        (void)match(*s.value, s.arms, s.span, false);
        break;
      case Stmt::Kind::If: {
        const Reg cond = expr(*s.value);
        const int to_else = here();
        emit(OpCode::JumpIfNot, s.span).a = cond;
        block(*s.body);
        if (s.orelse) {
          const int to_end = here();
          emit(OpCode::Jump, s.span);
          fn_->ops[static_cast<std::size_t>(to_else)].index = here();
          block(*s.orelse);
          fn_->ops[static_cast<std::size_t>(to_end)].index = here();
        } else {
          fn_->ops[static_cast<std::size_t>(to_else)].index = here();
        }
        break;
      }
      case Stmt::Kind::While: {
        const int top = here();
        const Reg cond = expr(*s.value);
        const int exit = here();
        emit(OpCode::JumpIfNot, s.span).a = cond;
        loops_.push_back(Loop{scopes_.size(), {}, {}});
        block(*s.body);
        const Loop loop = std::move(loops_.back());
        loops_.pop_back();
        patch(loop.continues, top);
        emit(OpCode::Jump, s.span).index = top;
        fn_->ops[static_cast<std::size_t>(exit)].index = here();
        patch(loop.breaks, here());
        break;
      }
      case Stmt::Kind::ForRange: {
        const Reg counter = move_to_fresh(expr(*s.value), s.span);
        const Reg end = move_to_fresh(expr(*s.value2), s.span);
        const Reg one = constant(std::int64_t{1}, s.span);
        const int top = here();
        const Reg cond = binary_op("<", counter, end, s.span);
        const int exit = here();
        emit(OpCode::JumpIfNot, s.span).a = cond;
        loops_.push_back(Loop{scopes_.size(), {}, {}});
        push_scope();
        // The body sees a copy: assigning to it would not change the count.
        scopes_.back()[s.name] = Slot{move_to_fresh(counter, s.span), false, false};
        for (const auto& inner : s.body->stmts) stmt(*inner);
        pop_scope(s.span);
        const Loop loop = std::move(loops_.back());
        loops_.pop_back();
        patch(loop.continues, here());
        Op& step = emit(OpCode::Binary, s.span);
        step.dst = counter;
        step.a = counter;
        step.b = one;
        step.name = "+";
        emit(OpCode::Jump, s.span).index = top;
        fn_->ops[static_cast<std::size_t>(exit)].index = here();
        patch(loop.breaks, here());
        break;
      }
      case Stmt::Kind::ForIn: {
        const Reg list = move_to_fresh(expr(*s.value), s.span);
        const Reg length = fresh();
        Op& len = emit(OpCode::Call, s.span);
        len.dst = length;
        len.name = "len";
        len.args = {list};
        const Reg counter = constant(std::int64_t{0}, s.span);
        const Reg one = constant(std::int64_t{1}, s.span);
        const int top = here();
        const Reg cond = binary_op("<", counter, length, s.span);
        const int exit = here();
        emit(OpCode::JumpIfNot, s.span).a = cond;
        loops_.push_back(Loop{scopes_.size(), {}, {}});
        push_scope();
        const Reg item = fresh();
        Op& index = emit(OpCode::Index, s.span);
        index.dst = item;
        index.a = list;
        index.b = counter;
        scopes_.back()[s.name] = Slot{item, false, false};
        for (const auto& inner : s.body->stmts) stmt(*inner);
        pop_scope(s.span);
        const Loop loop = std::move(loops_.back());
        loops_.pop_back();
        patch(loop.continues, here());
        Op& step = emit(OpCode::Binary, s.span);
        step.dst = counter;
        step.a = counter;
        step.b = one;
        step.name = "+";
        emit(OpCode::Jump, s.span).index = top;
        fn_->ops[static_cast<std::size_t>(exit)].index = here();
        patch(loop.breaks, here());
        break;
      }
      case Stmt::Kind::Return: {
        Reg value = kNoReg;
        if (s.value) {
          const bool moves = affine(type_of(*s.value)) && s.value->kind == Expr::Kind::Ident;
          value = moves ? take_variable(*s.value) : expr(*s.value);
        }
        release_all();
        emit(OpCode::Return, s.span).a = value;
        break;
      }
      case Stmt::Kind::ExprStmt: (void)expr(*s.value); break;
      case Stmt::Kind::Tell: {
        const Reg target = expr(*s.value);
        std::vector<Reg> args;
        for (const ExprPtr& a : s.args) args.push_back(expr(*a));
        Op& op = emit(OpCode::Tell, s.span);
        op.a = target;
        op.name = s.name;
        op.args = std::move(args);
        break;
      }
      case Stmt::Kind::Gate: {
        QTemplate t;
        t.kind = quantum::Instr::Kind::Gate;
        const std::string canonical = quantum::canonical_gate_name(s.name);
        t.name = quantum::find_builtin(canonical) != nullptr ? canonical : s.name;
        for (const Modifier& m : s.mods) {
          QTemplate::Mod mod;
          switch (m.kind) {
            case Modifier::Kind::Ctrl: mod.kind = quantum::Modifier::Kind::Ctrl; break;
            case Modifier::Kind::NegCtrl: mod.kind = quantum::Modifier::Kind::NegCtrl; break;
            case Modifier::Kind::Inv: mod.kind = quantum::Modifier::Kind::Inv; break;
            case Modifier::Kind::Pow: mod.kind = quantum::Modifier::Kind::Pow; break;
          }
          if (m.kind == Modifier::Kind::Pow) {
            mod.k = expr(*m.arg);
          } else if (m.arg && m.kind != Modifier::Kind::Inv) {
            mod.n = static_cast<std::uint32_t>(m.arg->integer);
          }
          t.mods.push_back(mod);
        }
        for (const ExprPtr& a : s.args) t.params.push_back(expr(*a));
        t.operands = operands(s.operands);
        quantum(std::move(t), s.span);
        break;
      }
      case Stmt::Kind::Reset:
      case Stmt::Kind::Barrier: {
        QTemplate t;
        t.kind = s.kind == Stmt::Kind::Reset ? quantum::Instr::Kind::Reset : quantum::Instr::Kind::Barrier;
        t.operands = operands(s.operands);
        quantum(std::move(t), s.span);
        break;
      }
      case Stmt::Kind::Delay: {
        QTemplate t;
        t.kind = quantum::Instr::Kind::Delay;
        t.params.push_back(expr(*s.value));
        t.operands = operands(s.operands);
        quantum(std::move(t), s.span);
        break;
      }
      case Stmt::Kind::Channel: {
        QTemplate t;
        t.kind = quantum::Instr::Kind::Channel;
        t.name = s.name;
        t.params.push_back(expr(*s.value));
        t.operands = operands(s.operands);
        quantum(std::move(t), s.span);
        break;
      }
      case Stmt::Kind::Box: {
        const Reg duration = expr(*s.value);
        emit(OpCode::BoxBegin, s.span).a = duration;
        push_scope();
        for (const auto& inner : s.body->stmts) stmt(*inner);
        scopes_.pop_back();
        emit(OpCode::BoxEnd, s.span);
        break;
      }
    }
  }

  const ProgramInfo& info_;
  const LowerOptions& options_;
  Module& module_;
  Function* fn_ = nullptr;
  Kind kind_ = Kind::Main;
  std::vector<std::map<std::string, Slot>> scopes_;
  std::vector<Loop> loops_;
  std::map<std::string, Reg> constant_lists_;   ///< see constant_lists
  std::map<std::string, int> constant_slots_;   ///< see constants
  std::map<std::string, int> record_index_;
};

std::string reg_name(Reg r) { return r == kNoReg ? "_" : "r" + std::to_string(r); }

std::string reg_list(const std::vector<Reg>& regs) {
  std::string out;
  for (const Reg r : regs) out += (out.empty() ? "" : ", ") + reg_name(r);
  return out;
}

std::string quoted(const std::string& text) { return "\"" + json_escape(text) + "\""; }

std::string print_qop(const QTemplate& t) {
  std::string out;
  switch (t.kind) {
    case quantum::Instr::Kind::Gate: out = "gate"; break;
    case quantum::Instr::Kind::Reset: out = "reset"; break;
    case quantum::Instr::Kind::Barrier: out = "barrier"; break;
    case quantum::Instr::Kind::Delay: out = "delay"; break;
    case quantum::Instr::Kind::Channel: out = "channel"; break;
    case quantum::Instr::Kind::Expect: out = t.name == "prob" ? "prob" : "expect"; break;
    case quantum::Instr::Kind::SwapTest: out = "swap_test"; break;
    case quantum::Instr::Kind::SwapKernel: out = "swap_kernel"; break;
    default: out = "instr"; break;
  }
  for (const QTemplate::Mod& m : t.mods) {
    switch (m.kind) {
      case quantum::Modifier::Kind::Ctrl: out += " ctrl(" + std::to_string(m.n) + ") @"; break;
      case quantum::Modifier::Kind::NegCtrl: out += " negctrl(" + std::to_string(m.n) + ") @"; break;
      case quantum::Modifier::Kind::Inv: out += " inv @"; break;
      case quantum::Modifier::Kind::Pow: out += " pow(" + reg_name(m.k) + ") @"; break;
    }
  }
  if (!t.name.empty() && t.name != "prob") out += " " + t.name;
  if (t.text != kNoReg) out += " text=" + reg_name(t.text);
  if (!t.params.empty()) out += " (" + reg_list(t.params) + ")";
  if (!t.operands.empty()) out += " on " + reg_list(t.operands);
  return out;
}

std::string print_place(const Place& p) {
  std::string out = p.root != kNoReg ? reg_name(p.root) : "$" + p.var;
  for (const Place::Step& step : p.steps) {
    switch (step.kind) {
      case Place::Step::Kind::Index: out += "[" + reg_name(step.reg) + "]"; break;
      case Place::Step::Kind::Key: out += "{" + reg_name(step.reg) + "}"; break;
      case Place::Step::Kind::Field: out += "." + std::to_string(step.field); break;
    }
  }
  return out;
}

std::string print_plan(const RoutePlan& p) {
  std::string out = p.source;
  if (!p.space.empty()) out += " in " + p.space;
  out += ":";
  for (std::size_t i = 0; i < p.steps.size(); ++i) out += std::string(i == 0 ? " " : " -> ") + to_string(p.steps[i]);
  out += p.approximate ? "   [approximate]" : "   [exact]";
  return out;
}

void print_function(const Function& fn, const Module& module, const std::string& title, std::string& out) {
  out += title + "(";
  for (std::size_t i = 0; i < fn.params.size(); ++i) {
    out += (i == 0 ? "" : ", ") + fn.params[i] + "=r" + std::to_string(i);
  }
  out += ")  effects: " + effect_names(fn.effects) + "  registers: " + std::to_string(fn.nregs) + "\n";
  for (std::size_t pc = 0; pc < fn.ops.size(); ++pc) {
    const Op& op = fn.ops[pc];
    char head[32];
    std::snprintf(head, sizeof head, "  %04zu  ", pc);
    std::string line = head;
    if (op.dst != kNoReg) line += reg_name(op.dst) + " = ";
    line += to_string(op.code);
    switch (op.code) {
      case OpCode::Const: {
        // A list constant's slot is filled when the program starts: its name stands for it.
        const auto slot = std::find_if(module.constant_slots.begin(), module.constant_slots.end(),
                                       [&](const Module::ConstantSlot& c) { return c.index == op.index; });
        line += " " + (slot != module.constant_slots.end() ? slot->name : module.consts[static_cast<std::size_t>(op.index)].to_string());
        break;
      }
      case OpCode::Jump: line += " -> " + std::to_string(op.index); break;
      case OpCode::JumpIfNot: line += " " + reg_name(op.a) + " -> " + std::to_string(op.index); break;
      case OpCode::Route:
        line += " p" + std::to_string(op.index) + " (" + reg_list(op.args) + ")";
        break;
      case OpCode::Quantum:
      case OpCode::QValue:
        line += " q" + std::to_string(op.index) + "  ; " + print_qop(module.qops[static_cast<std::size_t>(op.index)]);
        break;
      case OpCode::QAlloc: line += op.index == 1 ? " register of " + reg_name(op.a) : " qubit"; break;
      case OpCode::Wrap:
        line += " " + reg_name(op.a) + " as " + (op.index == 0 ? "f32" : (op.index < 0 ? "i" : "u") + std::to_string(op.index < 0 ? -op.index : op.index));
        break;
      case OpCode::Record: {
        const RecordType& type = *module.records[static_cast<std::size_t>(op.index)];
        const auto tag = static_cast<std::size_t>(op.tag);
        line += " " + (type.is_enum && tag < type.variants.size() ? type.name + "." + type.variants[tag] : type.name) + " (" + reg_list(op.args) + ")";
        break;
      }
      case OpCode::Part: line += " " + reg_name(op.a) + " ." + std::to_string(op.index); break;
      case OpCode::List:
        line += " (" + reg_list(op.args) + ")";
        if (op.tag > 0) line += " x " + std::to_string(op.tag);
        break;
      case OpCode::Load: line += " " + print_place(module.places[static_cast<std::size_t>(op.index)]); break;
      case OpCode::Store:
        line += " " + print_place(module.places[static_cast<std::size_t>(op.index)]) + " = " + reg_name(op.a);
        break;
      case OpCode::Mutate:
        line += " " + op.name + " " + print_place(module.places[static_cast<std::size_t>(op.index)]) +
                (op.args.empty() ? "" : " (" + reg_list(op.args) + ")");
        break;
      case OpCode::Probe: line += " " + print_place(module.places[static_cast<std::size_t>(op.index)]); break;
      case OpCode::Fused: {
        // The kernel's shape, then what it does to one item, in postfix order.
        const fuse::Kernel& k = module.kernels[static_cast<std::size_t>(op.index)];
        line += std::string(" ") + (k.shape == CONFORMA_MATH_MAP ? "map" : k.shape == CONFORMA_MATH_SUM ? "sum" : k.shape == CONFORMA_MATH_SUM_SQRT ? "sqrt-sum" : k.shape == CONFORMA_MATH_SUM_ACCURATE ? "accurate-sum" : "sqrt-accurate-sum") + " " +
                quoted(op.name) + " (" + reg_list(op.args) + "):";
        for (std::size_t pc = 0; pc < k.code.size(); ++pc) {
          switch (k.code[pc]) {
            case CONFORMA_MATH_INPUT: line += " in" + std::to_string(k.code[++pc]); break;
            case CONFORMA_MATH_SCALAR: line += " s" + std::to_string(k.code[++pc]); break;
            case CONFORMA_MATH_ADD: line += " +"; break;
            case CONFORMA_MATH_SUB: line += " -"; break;
            case CONFORMA_MATH_MUL: line += " *"; break;
            case CONFORMA_MATH_DIV: line += " /"; break;
            case CONFORMA_MATH_NEG: line += " neg"; break;
            case CONFORMA_MATH_ABS: line += " abs"; break;
            case CONFORMA_MATH_SQRT: line += " sqrt"; break;
            case CONFORMA_MATH_EXP: line += " exp"; break;
            case CONFORMA_MATH_ACOS: line += " acos"; break;
            case CONFORMA_MATH_ASIN: line += " asin"; break;
          }
        }
        break;
      }
      case OpCode::Call:
      case OpCode::CallFn: {
        if (op.code == OpCode::Call && op.args.empty()) {
          line += " " + quoted(op.name);
          break;
        }
        line += " " + quoted(op.name) + " (";
        for (std::size_t i = 0; i < op.args.size(); ++i) {
          const bool is_lent = i < op.lent.size() && op.lent[i] >= 0;
          const bool is_seen = i < op.seen.size() && op.seen[i] >= 0;
          line += i == 0 ? "" : ", ";
          if (is_lent) {
            line += "inout " + print_place(module.places[static_cast<std::size_t>(op.lent[i])]);
          } else if (is_seen) {
            line += "at " + print_place(module.places[static_cast<std::size_t>(op.seen[i])]);
          } else {
            line += reg_name(op.args[i]);
          }
        }
        line += ")";
        break;
      }
      default:
        if (!op.name.empty()) line += " " + (op.code == OpCode::Unary || op.code == OpCode::Binary ? op.name : quoted(op.name));
        if (op.a != kNoReg) line += " " + reg_name(op.a);
        if (op.b != kNoReg) line += ", " + reg_name(op.b);
        if (!op.args.empty()) line += " (" + reg_list(op.args) + ")";
        break;
    }
    if (op.span.line > 0) line += "   ; line " + std::to_string(op.span.line);
    out += line + "\n";
  }
}

}  // namespace

Module lower(const ast::Program& program, const ProgramInfo& info, const LowerOptions& options) {
  Module module;
  module.records = {option_type(), result_type()};
  Lowerer lowerer(info, options, module);
  lowerer.constants(module.constants);

  for (const Item& item : program.items) {
    if (item.kind == Item::Kind::Func) {
      const FuncDecl& decl = *item.func;
      const FuncSig& sig = info.funcs.at(decl.name);
      Function fn;
      fn.name = decl.name;
      fn.effects = sig.effects;
      lowerer.begin(fn, Lowerer::Kind::Def);
      lowerer.params(decl, sig);
      lowerer.constant_lists(statements(decl.body));
      for (const auto& s : decl.body.stmts) lowerer.statement(*s);
      lowerer.finish(decl.span);
      module.funcs[decl.name] = std::move(fn);
    } else if (item.kind == Item::Kind::Actor) {
      const ActorDecl& decl = *item.actor;
      const ActorInfo& actor = info.actors.at(decl.name);
      ActorCode code;
      code.name = decl.name;
      code.decl = &decl;
      code.fields = state_fields(decl, info);
      for (const StateDecl& state : decl.state) {
        Function init;
        init.name = decl.name + "." + state.name;
        lowerer.begin(init, Lowerer::Kind::Def);
        const Reg value = lowerer.expression(*state.init);
        lowerer.ret(value, state.span);
        code.state.emplace_back(state.name, std::move(init));
      }
      for (const FuncDecl& handler : decl.handlers) {
        const FuncSig& sig = actor.handlers.at(handler.name);
        Function fn;
        fn.name = decl.name + "." + handler.name;
        fn.effects = sig.effects;
        lowerer.begin(fn, Lowerer::Kind::Handler);
        lowerer.params(handler, sig);
        lowerer.constant_lists(statements(handler.body));
        for (const auto& s : handler.body.stmts) lowerer.statement(*s);
        lowerer.finish(handler.span);
        code.handlers[handler.name] = std::move(fn);
      }
      module.actors[decl.name] = std::move(code);
    }
  }

  module.main.name = "main";
  module.main.effects = kAllEffects;
  lowerer.begin(module.main, Lowerer::Kind::Main);
  std::vector<const Stmt*> top;
  for (const Item& item : program.items) {
    if (item.kind == Item::Kind::Stmt) top.push_back(item.stmt.get());
  }
  lowerer.constant_lists(top);
  for (const Stmt* s : top) lowerer.statement(*s);
  for (const Item& item : program.items) {
    if (item.kind == Item::Kind::Func && item.func->name == "main") lowerer.start_main(*item.func, info.funcs.at("main"));
  }
  lowerer.finish(Span{});
  return module;
}

std::string print(const Module& module) {
  std::string out;
  for (const auto& [name, fn] : module.funcs) print_function(fn, module, "def " + name, out);
  for (const auto& [name, actor] : module.actors) {
    for (const auto& [state, init] : actor.state) print_function(init, module, "state " + init.name, out);
    for (const auto& [message, fn] : actor.handlers) print_function(fn, module, "on " + fn.name, out);
  }
  if (!module.constant_slots.empty()) print_function(module.constants, module, "constants", out);
  print_function(module.main, module, "main", out);
  if (!module.plans.empty()) out += "route plans\n";
  for (std::size_t i = 0; i < module.plans.size(); ++i) {
    out += "  p" + std::to_string(i) + "  " + print_plan(module.plans[i]) + "\n";
  }
  return out;
}

// ---------------------------------------------------------------------------
// Gate and calibration declarations
// ---------------------------------------------------------------------------
namespace {

quantum::ParamExpr param_expr(const Expr& e, const std::vector<std::string>& params) {
  quantum::ParamExpr out;
  switch (e.kind) {
    case Expr::Kind::Int:
    case Expr::Kind::Float:
    case Expr::Kind::Angle: {
      const double value = e.kind == Expr::Kind::Int ? static_cast<double>(e.integer) : e.number;
      out.eval = [value](std::span<const double>) { return value; };
      out.text = quantum::qasm::number(value);
      return out;
    }
    case Expr::Kind::Ident: {
      if (e.text == "pi") {
        out.eval = [](std::span<const double>) { return 3.14159265358979323846; };
        out.text = "pi";
        return out;
      }
      const auto it = std::find(params.begin(), params.end(), e.text);
      const std::size_t index = static_cast<std::size_t>(it - params.begin());
      out.eval = [index](std::span<const double> values) { return index < values.size() ? values[index] : 0.0; };
      out.text = e.text;
      return out;
    }
    case Expr::Kind::Unary: {
      quantum::ParamExpr inner = param_expr(*e.args[0], params);
      out.eval = [f = inner.eval](std::span<const double> values) { return -f(values); };
      out.text = "-(" + inner.text + ")";
      return out;
    }
    case Expr::Kind::Binary: {
      quantum::ParamExpr a = param_expr(*e.args[0], params);
      quantum::ParamExpr b = param_expr(*e.args[1], params);
      const char op = e.text.empty() ? '+' : e.text[0];
      out.eval = [fa = a.eval, fb = b.eval, op](std::span<const double> values) {
        const double x = fa(values);
        const double y = fb(values);
        switch (op) {
          case '+': return x + y;
          case '-': return x - y;
          case '*': return x * y;
          default: return x / y;
        }
      };
      out.text = "(" + a.text + " " + e.text + " " + b.text + ")";
      return out;
    }
    default: break;
  }
  out.eval = [](std::span<const double>) { return 0.0; };
  out.text = "0";
  return out;
}

std::vector<quantum::GateBodyOp> gate_body(const Block& body, const std::vector<std::string>& params,
                                           const std::vector<std::string>& qubits) {
  std::vector<quantum::GateBodyOp> ops;
  for (const auto& s : body.stmts) {
    if (s->kind != Stmt::Kind::Gate) continue;
    quantum::GateBodyOp op;
    const std::string canonical = quantum::canonical_gate_name(s->name);
    op.name = quantum::find_builtin(canonical) != nullptr ? canonical : s->name;
    for (const ExprPtr& a : s->args) op.params.push_back(param_expr(*a, params));
    for (const ast::Modifier& m : s->mods) {
      quantum::BodyModifier mod;
      switch (m.kind) {
        case ast::Modifier::Kind::Ctrl: mod.kind = quantum::Modifier::Kind::Ctrl; break;
        case ast::Modifier::Kind::NegCtrl: mod.kind = quantum::Modifier::Kind::NegCtrl; break;
        case ast::Modifier::Kind::Inv: mod.kind = quantum::Modifier::Kind::Inv; break;
        case ast::Modifier::Kind::Pow: mod.kind = quantum::Modifier::Kind::Pow; break;
      }
      if (m.kind == ast::Modifier::Kind::Pow && m.arg) {
        mod.k = param_expr(*m.arg, params);
      } else if (m.arg && m.arg->kind == Expr::Kind::Int) {
        mod.n = static_cast<std::uint32_t>(m.arg->integer);
      }
      op.mods.push_back(std::move(mod));
    }
    for (const ExprPtr& o : s->operands) {
      const auto it = std::find(qubits.begin(), qubits.end(), o->text);
      op.qubits.push_back(static_cast<std::uint32_t>(it - qubits.begin()));
    }
    ops.push_back(std::move(op));
  }
  return ops;
}

}  // namespace

quantum::GateDef lower_gate(const ast::GateDecl& decl) {
  quantum::GateDef def;
  def.name = decl.name;
  for (const Param& p : decl.params) {
    const bool is_qubit = p.type.empty() || p.type.name == "Qubit";
    (is_qubit ? def.qubit_names : def.param_names).push_back(p.name);
  }
  def.body = gate_body(decl.body, def.param_names, def.qubit_names);
  return def;
}

quantum::Calibration lower_calibration(const ast::DefcalDecl& decl, double dt) {
  quantum::Calibration cal;
  for (const KeyValue& kv : decl.props) {
    const Expr& v = *kv.value;
    const double number = v.kind == Expr::Kind::Int ? static_cast<double>(v.integer) : v.number;
    if (kv.key == "duration") {
      cal.duration = duration_seconds(v, dt);
    } else if (kv.key == "depolarizing") {
      cal.depolarizing = number;
    } else if (kv.key == "amplitude_damping") {
      cal.amplitude_damping = number;
    } else if (kv.key == "phase_damping") {
      cal.phase_damping = number;
    }
  }
  if (decl.body) {
    quantum::GateDef body;
    body.name = decl.name;
    for (const Param& p : decl.params) body.qubit_names.push_back(p.name);
    body.body = gate_body(*decl.body, body.param_names, body.qubit_names);
    cal.body = std::move(body);
  }
  return cal;
}

// ---------------------------------------------------------------------------
// Scheduler
// ---------------------------------------------------------------------------
namespace {

double instr_duration(const quantum::Instr& instr, const quantum::GateTable* gates, const quantum::TimingModel& timing,
                      double stretch) {
  using Kind = quantum::Instr::Kind;
  switch (instr.kind) {
    case Kind::Gate:
      return quantum::gate_duration(gates, timing, instr.name, quantum::control_count(instr.mods), instr.qubits.size());
    case Kind::Measure: return timing.measure;
    case Kind::Reset: return timing.reset;
    case Kind::Delay: {
      const double seconds = instr.params.empty() ? 0.0 : instr.params[0];
      return seconds < 0.0 ? stretch : seconds;
    }
    default: return 0.0;
  }
}

Schedule asap(const QisaBlock& block, const quantum::GateTable* gates, const quantum::TimingModel& timing,
              double stretch) {
  Schedule out;
  out.stretch = stretch;
  std::map<std::uint32_t, double> free_at;
  for (const quantum::Instr& instr : block.instrs) {
    double start = 0.0;
    for (const std::uint32_t q : instr.qubits) start = std::max(start, free_at[q]);
    const double duration = instr_duration(instr, gates, timing, stretch);
    for (const std::uint32_t q : instr.qubits) free_at[q] = start + duration;
    out.start.push_back(start);
    out.duration.push_back(duration);
    out.length = std::max(out.length, start + duration);
  }
  return out;
}

}  // namespace

Schedule schedule(const QisaBlock& block, const quantum::GateTable* gates, const quantum::TimingModel& timing) {
  bool has_stretch = false;
  for (const quantum::Instr& instr : block.instrs) {
    has_stretch = has_stretch || (instr.kind == quantum::Instr::Kind::Delay && !instr.params.empty() && instr.params[0] < 0.0);
  }
  if (block.box_seconds < 0.0) {
    if (has_stretch) throw std::runtime_error("a stretch has a length only inside a box");
    return asap(block, gates, timing, 0.0);
  }
  Schedule fixed = asap(block, gates, timing, 0.0);
  // Relative slack for rounding: one part in 1e12 of the box.
  if (fixed.length > block.box_seconds * (1.0 + 1e-12) + 1e-18) {
    throw std::runtime_error("the content of the box takes " + quantum::qasm::duration_ns(fixed.length) +
                             ", longer than the box of " + quantum::qasm::duration_ns(block.box_seconds));
  }
  if (!has_stretch) return fixed;
  double lo = 0.0;                // fits
  double hi = block.box_seconds;  // a stretch as long as the box fits only if nothing else takes time
  if (asap(block, gates, timing, hi).length <= block.box_seconds) return asap(block, gates, timing, hi);
  for (int i = 0; i < 80; ++i) {
    const double mid = 0.5 * (lo + hi);
    if (asap(block, gates, timing, mid).length <= block.box_seconds) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return asap(block, gates, timing, lo);
}

}  // namespace conforma::ir
