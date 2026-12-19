// Conforma - the engine: runs checked programs on the virtual actor runtime.
//
// What runs where
// ---------------
//  * The top level of a program runs on the caller's thread. It owns the
//    top-level variables and nothing else.
//  * Everything stateful is an actor, reached by messages only:
//      SpaceCoordinator/<space>  the conformal field (anchors, zoom), the
//                                entity directory (name <-> label), embeddings
//      LayerRouter/<space>       the EC-HNSW index: inserts, updates, removals,
//                                descents, beams, radius and arc searches, scans
//      Query/<client>            runs one RoutePlan step by step against the
//                                router and resolves the hits' names
//      Entity/<space>/<name>     one indexed point: activated on its first
//                                message, passivated when idle, state in a snapshot
//      QuantumExecutor/main      the quantum machine: gates, measurement,
//                                scheduling of boxes, noise, OpenQASM export
//      Console/main, Trace/main  printed lines and the explain trace
//    plus one actor per `actor` declared in the program.
//  * Code (the lowered module) and the declared manifolds are immutable once a
//    chunk is loaded; they are the only data that more than one actor reads.
//
// Determinism
// -----------
//  With threads = 0 (the default) the system runs in replay mode: one thread,
//  the next actor chosen by a seeded generator. The same program with the
//  same seed prints the same lines, takes the same routes and measures the
//  same bits. With threads > 0 the pool runs actors in parallel; every single
//  actor still sees its messages one at a time, but the interleaving between
//  actors is not reproducible.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "conforma/actor.hpp"
#include "conforma/ast.hpp"
#include "conforma/value.hpp"

namespace conforma {

namespace native {
struct Program;
class Ctx;
}

struct EngineOptions {
  std::optional<std::uint64_t> seed;  ///< overrides `system { seed }` (default 1)
  std::optional<unsigned> threads;    ///< overrides `system { threads }`; 0 = replay mode
  bool trace = false;                 ///< collect the explain trace
  bool record_quantum = false;        ///< keep every executed instruction for export_qasm
  /// Receives every printed line (without the newline), and what the program writes
  /// to `stdout()`, as written. Default: stdout. Called by the Console actor only.
  std::function<void(std::string_view)> out;
  /// Overrides `system { store }`: the directory that keeps the state of the program's
  /// actors, a file for each. Empty: as the program says (without a store, in memory).
  std::string store;
  std::string wal_path;               ///< non-empty: user messages are logged to this file
  std::vector<std::string> args;      ///< the program's own arguments: what `args()` gives
};

struct TraceEvent {
  std::uint64_t seq = 0;
  std::string kind;   ///< route, quantum, actor, message
  std::string actor;
  std::string text;
};
std::string to_json(const TraceEvent& event);

class Engine {
 public:
  explicit Engine(EngineOptions options = {});
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  /// Parses, checks, lowers and runs one chunk of source. Declarations and
  /// top-level variables of earlier chunks stay visible (the REPL). Returns
  /// false when a diagnostic of severity Error was added: a chunk with
  /// static errors does not run at all; a run-time error (code E09xx) stops
  /// the chunk where it happened.
  bool run(std::string_view source, std::vector<Diagnostic>& diagnostics);

  /// Runs a natively compiled program (see conforma/native.hpp): its source gives
  /// the declarations, its code is the compiled one. Diagnostics as for `run`.
  bool run_native(const native::Program& program, std::vector<Diagnostic>& diagnostics);

  /// A compiled program whose exported functions C and JavaScript call (`export def`): its
  /// declarations are applied and its statements outside functions run, as by run_native,
  /// in a context that is kept for the calls. Null, with the diagnostics, after an error.
  native::Ctx* open_native(const native::Program& program, std::vector<Diagnostic>& diagnostics);
  /// After a call made in that context: the actors work until none has anything left to
  /// do. False, with a diagnostic, when one of them failed the run.
  bool settle_native(std::vector<Diagnostic>& diagnostics);

  /// The same for a program already parsed: one read with load_program, which may be
  /// several files (each diagnostic's span names its file).
  bool run(std::unique_ptr<ast::Program> program, std::vector<Diagnostic>& diagnostics);

  /// Ends the run: every active actor is passivated, as at the end of the process, and
  /// with a store its state is written. False, with an error (E0900) for each, when an
  /// actor's state could not be written. Nothing runs after it, and the trace and the
  /// executed circuit, kept by actors of the runtime, are read before it (take_trace,
  /// export_qasm). The destructor does the same for an engine that was not closed,
  /// without reporting.
  bool close(std::vector<Diagnostic>& diagnostics);

  /// Static part only: parse and check, nothing runs.
  static bool check(std::string_view source, std::vector<Diagnostic>& diagnostics);
  static bool check(const ast::Program& program, std::vector<Diagnostic>& diagnostics);

  /// The level the program's math backend (`math { backend: ... }`) resolved to, as
  /// `math_backend()` gives it, and, for a level of the chains `gpu` and `qpu`, how many
  /// kernels that level has run and handed back to the CPU in this process: what
  /// `conforma run --verbose` prints, e.g. "math backend: gpu simulated on the CPU (12 kernels
  /// ran there, 0 handed back to the CPU)".
  std::string math_report() const;

  /// What the program's `main` returned: its Int, 1 after an Err, 0 otherwise.
  int exit_status() const noexcept;
  /// The Err of a `main` that returns a Result<Unit, String>; empty when it returned Ok.
  std::optional<std::string> exit_error() const;

  /// The trace collected since the last call (empty unless options.trace).
  std::vector<TraceEvent> take_trace();
  /// Listing of the lowered code of every chunk run so far.
  std::string ir() const;
  /// OpenQASM 3 text of the instructions executed so far (options.record_quantum).
  /// It is the executed sequence: branches and loops appear as they were taken.
  std::string export_qasm();

  /// A top-level variable, for hosts and tests.
  std::optional<RuntimeValue> global(const std::string& name) const;
  /// Failures that reached the root of the supervision tree.
  std::vector<RootFailure> root_failures() const;
  /// The running actor system (null before the first chunk).
  ActorSystem* system() noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace conforma
