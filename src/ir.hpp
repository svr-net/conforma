// Conforma - intermediate representations.
//
//   AST (checked)  --lower-->  HIR: a register machine per function / handler,
//                              typed by the checker, with explicit moves and
//                              releases of qubits and explicit jumps
//                  --at run--> LIR: * RoutePlan  - a geometric query as a list of
//                                     routing steps (descend, beam, take, ...),
//                                     executed step by step by the QueryActor
//                                   * QisaBlock  - a straight-line list of QISA
//                                     instructions with concrete qubits, sent to
//                                     the QuantumExecutorActor; `schedule` puts
//                                     it on per-qubit timelines and resolves
//                                     stretches inside a box
//
// The engine executes exactly these structures (src/engine.cpp is the HIR
// interpreter); `conforma explain --ir` prints them with `print`.
//
// ILoweringBackend is the seam for other targets (an LLVM or MLIR emitter
// would implement it and receive the same Module); none is built here.
#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "conforma/ast.hpp"
#include "conforma/quantum.hpp"
#include "conforma/value.hpp"
#include "fuse.hpp"

namespace conforma::ir {

using Reg = int;
inline constexpr Reg kNoReg = -1;

enum class OpCode {
  Const,      ///< dst = consts[index]
  Move,       ///< dst = a
  Clear,      ///< a = unit (the value was moved away)
  GetVar,     ///< dst = variable `name` (a top-level variable, or actor state inside a handler)
  SetVar,     ///< variable `name` = a
  Self,       ///< dst = the running actor's reference
  Unary,      ///< dst = name a
  Binary,     ///< dst = a name b
  List,       ///< dst = [args]; index 1 = a Vec of numbers, 2 = Bytes, 0 = a list. tag > 0: args[0] repeated tag times (`[x; N]`)
  Index,      ///< dst = a[b]
  Field,      ///< dst = a.name
  Call,       ///< dst = built-in `name`(args); an argument that sits in a variable is read there (seen)
  Append,     ///< `x = push(x, a);` in place: x is the register dst, or the variable `name` when dst is kNoReg
  CallFn,     ///< dst = user function `name`(args); an `inout` argument is moved out of its place and back (lent),
              ///< and so is a list, map, text or record that sits in a variable (seen): nothing is copied
  ActorRef,   ///< dst = actor type `name`, key a
  Tell,       ///< a ! name(args)
  Ask,        ///< dst = a ? name(args)   (a future)
  Await,      ///< dst = await a
  Jump,       ///< goto index
  JumpIfNot,  ///< if (!a) goto index
  Return,     ///< return a (kNoReg = unit)
  Route,      ///< dst = run plans[index] with args
  QAlloc,     ///< dst = one qubit (index 0), or a register of `a` qubits (index 1)
  QRelease,   ///< give the qubits in a back (nothing if a was moved away)
  Quantum,    ///< append qops[index] to the pending QISA block
  QMeasure,   ///< dst = measure a
  QValue,     ///< dst = value of qops[index] (expect, prob, swap test, swap kernel)
  BoxBegin,   ///< open a box of duration a
  BoxEnd,     ///< schedule and run the box
  DurBegin,   ///< start collecting instructions for durationof
  DurEnd,     ///< dst = scheduled length of the collected instructions (nothing is run)
  Wrap,       ///< dst = a as an integer of `index` bits (negative: signed): the low bits are kept; index 0: a rounded to an F32
  Record,     ///< dst = a value of records[index] with the tag `tag` holding args (a struct, a variant, Some, Ok, ...)
  Tag,        ///< dst = the tag of the record a (an Int)
  Part,       ///< dst = value number `index` of the record a (a field of a struct, what a variant holds)
  Load,       ///< dst = the value at places[index]
  Store,      ///< the value at places[index] = a
  Mutate,     ///< dst = `name` applied to places[index] where it is, with args: append, pop, clear, erase
  Probe,      ///< walk to places[index] and read nothing: a missing item or entry is reported here, in its turn
  MakeFn,     ///< dst = a function value: the function `name` and the values args, which follow the arguments of every call
  CallValue,  ///< dst = the function value a, called with args
  Fused,      ///< dst = kernels[index] run over args (its leaves, worked out in order): arithmetic on vectors in one pass
};
const char* to_string(OpCode code) noexcept;

struct Op {
  OpCode code = OpCode::Const;
  Reg dst = kNoReg;
  Reg a = kNoReg;
  Reg b = kNoReg;
  std::vector<Reg> args;
  std::string name;
  int index = -1;
  int tag = 0;  ///< Record: the variant. Binary `<<` / `>>`: the width in bits of the left side (0 = 64). List: how many copies of args[0]
  /// CallFn with `inout` arguments: for each argument the place it is lent from (-1: passed by
  /// value, read from args). Empty when no argument is lent.
  std::vector<int> lent;
  /// Call and CallFn: for each argument the place it is read at instead of being copied into a
  /// register first (-1: it is the register in args). Empty when there is none. A built-in reads
  /// the value where it is. A function gets the value itself for the length of the call - moved
  /// in and moved back, unchanged, since it cannot change a parameter that is not `inout`.
  std::vector<int> seen;
  Span span;
};

/// A place whose content is changed where it is: a variable (a register of the
/// function, or a named variable / actor state), then the steps into it.
struct Place {
  struct Step {
    enum class Kind {
      Index,  ///< item `reg` of a list
      Key,    ///< entry `reg` of a map
      Field,  ///< value number `field` of a struct
    };
    Kind kind = Kind::Index;
    Reg reg = kNoReg;
    int field = 0;
  };
  Reg root = kNoReg;  ///< kNoReg: the variable `var`
  std::string var;
  std::vector<Step> steps;
};

/// One quantum statement before its registers are read.
struct QTemplate {
  struct Mod {
    quantum::Modifier::Kind kind = quantum::Modifier::Kind::Ctrl;
    std::uint32_t n = 1;
    Reg k = kNoReg;  ///< exponent of pow
  };
  quantum::Instr::Kind kind = quantum::Instr::Kind::Gate;
  std::string name;           ///< gate or channel name; "prob" for prob()
  std::vector<Mod> mods;
  std::vector<Reg> params;    ///< gate parameters; channel strength; delay duration; kernel vectors
  std::vector<Reg> operands;  ///< qubits, or registers (expanded when run)
  Reg text = kNoReg;          ///< the Pauli string of expect
};

/// LIR of a geometric query. The arguments are read from the Route op.
struct RoutePlan {
  enum class Step {
    Descend,  ///< greedy descent to a layer                 (approximate)
    Beam,     ///< beam search on layer 0                     (approximate)
    Take,     ///< keep the k nearest candidates
    Radius,   ///< expanding beam up to a conformal radius    (approximate)
    Arc,      ///< k hits per sample along a great-circle arc (approximate)
    Scan,     ///< exact scan of every live point             (exact)
  };
  std::string source;  ///< nearest, hop, refine, take, within, arc, exact
  std::string space;   ///< empty for refine / take: the route carries its space
  std::vector<Step> steps;
  bool approximate = true;
};
const char* to_string(RoutePlan::Step step) noexcept;

struct Function {
  std::string name;
  std::vector<std::string> params;  ///< held in registers 0 .. params.size()-1
  int nregs = 0;
  unsigned effects = kPure;
  std::vector<Op> ops;
};

struct ActorCode {
  std::string name;
  const ast::ActorDecl* decl = nullptr;
  std::vector<std::pair<std::string, Function>> state;  ///< name, initialiser
  std::vector<StateField> fields;  ///< the same fields as `state`: name, type, shape
  std::map<std::string, Function> handlers;
};

struct Module {
  std::vector<RuntimeValue> consts;
  std::vector<QTemplate> qops;
  std::vector<RoutePlan> plans;
  std::vector<Place> places;
  /// The fused kernels of Fused ops (conforma/math.h): vector arithmetic, dot, norm, matvec, dots, distances.
  std::vector<fuse::Kernel> kernels;
  /// What `print` shows for the values of each struct and enum. 0 is Option, 1 is Result.
  std::vector<std::shared_ptr<const RecordType>> records;
  Function main;
  /// Builds the list constants once, before anything else runs, and gives them back as one
  /// list; the engine puts each in its slot of `consts` (constant_slots, in the same order),
  /// where a function that names it reads it.
  Function constants;
  struct ConstantSlot {
    int index = 0;     ///< in consts
    std::string name;  ///< the constant's name
  };
  std::vector<ConstantSlot> constant_slots;
  std::map<std::string, Function> funcs;
  std::map<std::string, ActorCode> actors;
};

struct LowerOptions {
  double dt = 1e-9;  ///< seconds per `dt` (quantum { dt: ... })
};

/// Lowers a program that passed the checker (it must be the Checker's own
/// `info`, taken after the successful check).
Module lower(const ast::Program& program, const ProgramInfo& info, const LowerOptions& options = {});

/// Listing of a module: functions, handlers, route plans and QISA templates.
std::string print(const Module& module);

/// Seam for other code generators.
class ILoweringBackend {
 public:
  virtual ~ILoweringBackend() = default;
  virtual const char* name() const noexcept = 0;
  virtual std::string emit(const Module& module) = 0;
};

// --- quantum declarations --------------------------------------------------------

/// `gate` declaration -> the machine's gate definition.
quantum::GateDef lower_gate(const ast::GateDecl& decl);
/// `defcal` declaration -> calibration (durations in seconds).
quantum::Calibration lower_calibration(const ast::DefcalDecl& decl, double dt);
/// Seconds of a duration literal (`dt` is multiplied by the step).
double duration_seconds(const ast::Expr& literal, double dt);

// --- scheduled QISA ----------------------------------------------------------------

/// A straight-line block with concrete qubits. A Delay whose parameter is
/// negative is a stretch: its length is found by `schedule`.
struct QisaBlock {
  std::vector<quantum::Instr> instrs;
  std::vector<Span> spans;      ///< source of each instruction
  double box_seconds = -1.0;    ///< >= 0: the block is a box of this duration
};

struct Schedule {
  double length = 0.0;          ///< end of the last instruction
  double stretch = 0.0;         ///< resolved length of every stretch delay
  std::vector<double> start;    ///< start time of each instruction
  std::vector<double> duration;
};

/// As-soon-as-possible schedule on per-qubit timelines starting at 0: an
/// instruction starts when all of its qubits are free. With box_seconds >= 0,
/// every stretch delay gets the same length, the largest for which the block
/// still fits the box (found by bisection: the length is monotone in it).
/// Throws std::runtime_error when the fixed content alone is longer than the box.
Schedule schedule(const QisaBlock& block, const quantum::GateTable* gates, const quantum::TimingModel& timing);

}  // namespace conforma::ir
