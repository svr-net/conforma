// Conforma - QISA / OpenQASM-3-style quantum operations with real state
// evolution: a statevector simulator, a density-matrix simulator for Kraus
// noise channels, gate modifiers (ctrl @, negctrl @, inv @, pow(k) @),
// mid-circuit measurement and reset, timing (delay / barrier / box), defcal
// calibrations, expectation values, swap-test kernels and OpenQASM 3 export.
//
// Conventions
// -----------
//  * Qubit q is bit q of a basis-state index (qubit 0 is the least
//    significant bit).
//  * The matrix of a k-qubit gate applied to operands (o_0, ..., o_{k-1})
//    uses o_0 as the MOST significant bit of the local index, so `cx c, t`
//    is the textbook matrix with the control first.
//  * U(theta, phi, lambda) follows OpenQASM 3:
//        [[cos(t/2), -e^{i lambda} sin(t/2)], [e^{i phi} sin(t/2), e^{i(phi+lambda)} cos(t/2)]].
//  * Modifiers are applied from the gate outward: `inv @ pow(0.5) @ z` is
//    (z^{1/2})^dagger. Fractional powers use the principal branch
//    (eigenphases in (-pi, pi]).
//
// Trade-offs
// ----------
//  * Measurement is stochastic. The outcome is drawn from the machine's
//    seeded Rng, so a fixed seed reproduces every outcome.
//  * `expect` and the swap-test kernels read probabilities directly from the
//    simulated state (no sampling) unless a shot count is requested; hardware
//    could only estimate them.
//  * Noise channels need the density-matrix backend (4^n numbers); the
//    statevector backend rejects them instead of approximating.
//  * Durations are a scheduling model: every gate has a duration by arity
//    (or a defcal override); `inv` and `pow` do not change it.
//  * Not thread-safe: one QuantumMachine is owned by one actor.
#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "conforma/common.hpp"

namespace conforma::quantum {

using Complex = std::complex<double>;

// --- types and units ---------------------------------------------------------

struct Angle {
  double rad = 0.0;
  static Angle radians(double r) noexcept { return Angle{r}; }
  static Angle degrees(double d) noexcept { return Angle{d * 0.017453292519943295769}; }
  double deg() const noexcept { return rad / 0.017453292519943295769; }
};

enum class TimeUnit { ns, us, ms, s, dt };
const char* unit_name(TimeUnit unit) noexcept;
bool parse_time_unit(std::string_view text, TimeUnit& unit) noexcept;

struct Duration {
  double value = 0.0;
  TimeUnit unit = TimeUnit::ns;
  /// `dt_seconds` is the backend time step used for the `dt` unit.
  double seconds(double dt_seconds = 1e-9) const noexcept;
};

/// A duration that is unknown until scheduling stretches it to fill a box.
struct Stretch {
  double seconds = -1.0;
  bool resolved() const noexcept { return seconds >= 0.0; }
};

struct Qubit {
  std::uint32_t index = 0;
};

template <std::size_t N>
struct QReg {
  std::array<Qubit, N> q{};
  static QReg contiguous(std::uint32_t first) noexcept {
    QReg r;
    for (std::size_t i = 0; i < N; ++i) r.q[i].index = first + static_cast<std::uint32_t>(i);
    return r;
  }
  Qubit operator[](std::size_t i) const noexcept { return q[i]; }
  static constexpr std::size_t size() noexcept { return N; }
};

struct CBit {
  std::uint8_t value = 0;
};

template <std::size_t N>
struct CReg {
  std::array<CBit, N> b{};
  /// Bit 0 is the least significant.
  std::uint64_t to_uint() const noexcept {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < N && i < 64; ++i) v |= static_cast<std::uint64_t>(b[i].value & 1u) << i;
    return v;
  }
};

// --- small dense complex matrices --------------------------------------------

class Matrix {
 public:
  Matrix() = default;
  explicit Matrix(std::size_t dim) : dim_(dim), a_(dim * dim) {}
  /// Row-major entries; the list must hold dim*dim values.
  Matrix(std::size_t dim, std::initializer_list<Complex> row_major);
  static Matrix identity(std::size_t dim);

  std::size_t dim() const noexcept { return dim_; }
  Complex& operator()(std::size_t r, std::size_t c) noexcept { return a_[r * dim_ + c]; }
  const Complex& operator()(std::size_t r, std::size_t c) const noexcept { return a_[r * dim_ + c]; }

  Matrix operator*(const Matrix& rhs) const;
  Matrix dagger() const;
  Matrix conj() const;
  /// Largest absolute entry-wise difference (infinity if dimensions differ).
  double distance(const Matrix& other) const noexcept;
  /// Same, after removing the best global phase.
  double distance_up_to_phase(const Matrix& other) const noexcept;
  bool is_unitary(double tol = 1e-9) const;

 private:
  std::size_t dim_ = 0;
  std::vector<Complex> a_;
};

/// Eigendecomposition of a unitary (normal) matrix: u = V diag(values) V^dagger.
/// Works by diagonalising a generic Hermitian combination of u's Hermitian
/// and anti-Hermitian parts with complex Jacobi rotations. Returns false if
/// the residual |u V - V diag| exceeds 1e-8.
bool eigen_unitary(const Matrix& u, std::vector<Complex>& values, Matrix& vectors);

/// u^k. Integer k (within 1e-12): repeated multiplication (of u^dagger when
/// k < 0). Otherwise spectral: V diag(exp(i k arg(lambda))) V^dagger with
/// arg in (-pi, pi]. Throws std::runtime_error if the decomposition fails.
Matrix matrix_power(const Matrix& u, double k);

/// Block matrix of u controlled by `polarities.size()` extra qubits placed
/// before u's operands (true = control on |1>, false = control on |0>).
Matrix controlled(const Matrix& u, const std::vector<bool>& polarities);

// --- gates ----------------------------------------------------------------------

struct BuiltinInfo {
  const char* name;
  int nparams;
  int arity;
};
/// Canonical spelling: `cnot` -> `cx`, `toffoli` -> `ccx`; anything else unchanged.
std::string canonical_gate_name(std::string_view name);
/// Native gate table: h x y z s sdg t tdg id rx ry rz p u gphase cx cz swap iswap ccx.
const BuiltinInfo* find_builtin(std::string_view canonical_name) noexcept;
const std::vector<BuiltinInfo>& builtin_gates() noexcept;
/// Matrix of a native gate, or nullopt for an unknown name / wrong parameter count.
std::optional<Matrix> builtin_gate(std::string_view canonical_name, std::span<const double> params);

struct Modifier {
  enum class Kind { Ctrl, NegCtrl, Inv, Pow };
  Kind kind = Kind::Ctrl;
  double k = 1.0;        ///< exponent for Pow
  std::uint32_t n = 1;   ///< number of control qubits for Ctrl / NegCtrl
};

/// A gate parameter inside a user gate body, as a function of the gate's own
/// arguments. `text` is the source form used by the OpenQASM exporter.
struct ParamExpr {
  std::function<double(std::span<const double>)> eval;
  std::string text;
};

struct BodyModifier {
  Modifier::Kind kind = Modifier::Kind::Ctrl;
  std::uint32_t n = 1;
  ParamExpr k;  ///< only for Pow
};

struct GateBodyOp {
  std::string name;
  std::vector<ParamExpr> params;
  std::vector<BodyModifier> mods;
  std::vector<std::uint32_t> qubits;  ///< indices into the gate's own operands
};

/// A user-defined unitary subroutine (`gate name(params..., qubits...) { ... }`).
struct GateDef {
  std::string name;
  std::vector<std::string> param_names;
  std::vector<std::string> qubit_names;
  std::vector<GateBodyOp> body;
  std::size_t nparams() const noexcept { return param_names.size(); }
  std::size_t arity() const noexcept { return qubit_names.size(); }
};

/// A `defcal` entry: overrides how a gate is realised when it is applied
/// directly (no modifier, not inside a controlled/inverted/powered context).
struct Calibration {
  double duration = -1.0;        ///< seconds; negative = keep the default
  std::optional<GateDef> body;   ///< replacement sequence of native gates
  double depolarizing = 0.0;     ///< channel applied to each operand afterwards
  double amplitude_damping = 0.0;
  double phase_damping = 0.0;
};

class GateTable {
 public:
  /// Throws std::invalid_argument when the name is a native gate or already defined.
  void define(GateDef def);
  const GateDef* find(std::string_view name) const noexcept;
  void calibrate(std::string name, Calibration calibration);
  const Calibration* calibration(std::string_view name) const noexcept;
  const std::map<std::string, GateDef, std::less<>>& gates() const noexcept { return gates_; }
  const std::map<std::string, Calibration, std::less<>>& calibrations() const noexcept { return cals_; }

 private:
  std::map<std::string, GateDef, std::less<>> gates_;
  std::map<std::string, Calibration, std::less<>> cals_;
};

/// Unitary of a (possibly modified) gate over `n_operands` operands, in the
/// matrix convention above. Calibrations are ignored. Throws on unknown
/// gates or arity / parameter-count mismatches.
Matrix gate_unitary(const GateTable* table, std::string_view name, std::span<const double> params,
                    std::span<const Modifier> mods, std::size_t n_operands);

// --- timing ---------------------------------------------------------------------

struct TimingModel {
  double dt = 1e-9;          ///< seconds per `dt`
  double gate_1q = 50e-9;
  double gate_2q = 300e-9;
  double gate_3q = 600e-9;   ///< three or more operands
  double measure = 1e-6;
  double reset = 1e-6;
  double for_arity(std::size_t n) const noexcept;
};

std::size_t control_count(std::span<const Modifier> mods) noexcept;

/// Scheduling duration of a gate application with `n_ctrl` control operands
/// out of `n_operands` operands in total. Native gates: the defcal duration
/// (only when n_ctrl == 0) or the duration for the operand count. User
/// gates: as-soon-as-possible schedule of the body. Independent of gate
/// parameters and of inv / pow.
double gate_duration(const GateTable* table, const TimingModel& timing, std::string_view name,
                     std::size_t n_ctrl, std::size_t n_operands);

// --- noise ------------------------------------------------------------------------

struct NoiseModel {
  double gate_depolarizing = 0.0;  ///< applied to every operand after each gate
  double readout_p01 = 0.0;        ///< P(report 1 | state 0)
  double readout_p10 = 0.0;        ///< P(report 0 | state 1)
  double t1 = 0.0;                 ///< seconds; > 0 makes `delay` apply amplitude damping
  double t2 = 0.0;                 ///< seconds; > 0 makes `delay` apply phase damping
  bool needs_density() const noexcept { return gate_depolarizing > 0.0 || t1 > 0.0 || t2 > 0.0; }
};

/// Kraus operators of the single-qubit channels. `name` is one of
/// depolarizing, amplitude_damping, phase_damping; throws otherwise or when
/// the parameter is outside [0, 1].
std::vector<Matrix> kraus_operators(std::string_view name, double p);

// --- backends -------------------------------------------------------------------

struct Control {
  std::uint32_t qubit = 0;
  bool positive = true;
};

enum class BackendKind { Statevector, DensityMatrix };

/// State-evolution seam: a simulator or an adapter to external hardware.
class IQuantumBackend {
 public:
  virtual ~IQuantumBackend() = default;
  virtual const char* name() const noexcept = 0;
  virtual std::size_t num_qubits() const noexcept = 0;
  /// Appends `n` qubits in |0>.
  virtual void grow(std::size_t n) = 0;
  /// Applies u to `targets` (first target = most significant local bit) on
  /// the subspace selected by `controls`.
  virtual void apply(const Matrix& u, std::span<const std::uint32_t> targets,
                     std::span<const Control> controls) = 0;
  virtual double prob_one(std::uint32_t q) const = 0;
  /// Projects qubit q onto `outcome` and renormalises.
  virtual void collapse(std::uint32_t q, int outcome) = 0;
  virtual bool supports_channels() const noexcept = 0;
  /// rho -> sum_i K_i rho K_i^dagger on one qubit.
  virtual void apply_kraus(std::span<const Matrix> ops, std::uint32_t q) = 0;
  /// <P> for a Pauli string (characters I, X, Y, Z), paulis[i] acting on qubits[i].
  virtual double expect_pauli(std::string_view paulis, std::span<const std::uint32_t> qubits) const = 0;
  /// Opaque state snapshot (used for actor passivation).
  virtual std::string save() const = 0;
  virtual void load(std::string_view bytes) = 0;
};

class StatevectorBackend final : public IQuantumBackend {
 public:
  const char* name() const noexcept override { return "statevector"; }
  std::size_t num_qubits() const noexcept override { return n_; }
  void grow(std::size_t n) override;
  void apply(const Matrix& u, std::span<const std::uint32_t> targets, std::span<const Control> controls) override;
  double prob_one(std::uint32_t q) const override;
  void collapse(std::uint32_t q, int outcome) override;
  bool supports_channels() const noexcept override { return false; }
  void apply_kraus(std::span<const Matrix> ops, std::uint32_t q) override;
  double expect_pauli(std::string_view paulis, std::span<const std::uint32_t> qubits) const override;
  std::string save() const override;
  void load(std::string_view bytes) override;
  const std::vector<Complex>& amplitudes() const noexcept { return amp_; }

 private:
  std::size_t n_ = 0;
  std::vector<Complex> amp_{Complex{1.0, 0.0}};
};

class DensityMatrixBackend final : public IQuantumBackend {
 public:
  const char* name() const noexcept override { return "density-matrix"; }
  std::size_t num_qubits() const noexcept override { return n_; }
  void grow(std::size_t n) override;
  void apply(const Matrix& u, std::span<const std::uint32_t> targets, std::span<const Control> controls) override;
  double prob_one(std::uint32_t q) const override;
  void collapse(std::uint32_t q, int outcome) override;
  bool supports_channels() const noexcept override { return true; }
  void apply_kraus(std::span<const Matrix> ops, std::uint32_t q) override;
  double expect_pauli(std::string_view paulis, std::span<const std::uint32_t> qubits) const override;
  std::string save() const override;
  void load(std::string_view bytes) override;
  /// rho(r, c).
  Complex element(std::size_t r, std::size_t c) const noexcept { return rho_[r | (c << n_)]; }
  /// Tr(rho^2).
  double purity() const noexcept;

 private:
  std::size_t n_ = 0;
  std::vector<Complex> rho_{Complex{1.0, 0.0}};  // index r | (c << n)
};

// --- instructions -----------------------------------------------------------------

/// One QISA instruction. The engine lowers Conforma quantum statements to
/// batches of these and sends them to the QuantumExecutorActor.
struct Instr {
  enum class Kind {
    Alloc, Release, Gate, Measure, Reset, Delay, Barrier, BoxBegin, BoxEnd, Channel, Expect, SwapTest, SwapKernel
  };
  Kind kind = Kind::Gate;
  std::string name;                   ///< gate or channel name; Pauli string for Expect
  std::vector<double> params;         ///< gate parameters; channel parameter; seconds for Delay / BoxEnd
  std::vector<Modifier> mods;
  std::vector<std::uint32_t> qubits;  ///< operands (SwapTest: register a then register b)
  std::vector<double> vec_u;          ///< SwapKernel inputs
  std::vector<double> vec_v;
  std::uint32_t shots = 0;            ///< 0 = exact probability, otherwise seeded sampling
};

struct InstrResult {
  std::vector<std::uint8_t> bits;  ///< Measure
  bool has_value = false;          ///< Expect / SwapTest / SwapKernel
  double value = 0.0;
};

/// What the machine did for one instruction (for `explain` traces).
struct ExecRecord {
  std::string op;
  std::string detail;
  std::vector<std::uint32_t> qubits;
  double t0 = 0.0;        ///< start time in seconds on the operands' timeline
  double duration = 0.0;
  int outcome = -1;       ///< measured bit, if any
  bool has_value = false;
  double value = 0.0;
};
using ExecObserver = std::function<void(const ExecRecord&)>;
/// Called whenever a calibrated (defcal) gate is played: the pulse seam.
using PulseHook =
    std::function<void(const std::string& gate, std::span<const std::uint32_t> qubits, double t0, double duration)>;

struct MachineConfig {
  BackendKind backend = BackendKind::Statevector;
  std::size_t max_qubits = 16;
  TimingModel timing;
  NoiseModel noise;
  std::uint64_t seed = 1;
  /// Runtime side of the affine discipline: a measured qubit must be reset
  /// before it is used again. The Conforma engine turns this on.
  bool enforce_measured = false;
};

class QuantumMachine {
 public:
  explicit QuantumMachine(MachineConfig config = {}, std::shared_ptr<const GateTable> gates = nullptr);
  /// Uses a caller-supplied backend (external simulator / hardware adapter).
  QuantumMachine(MachineConfig config, std::shared_ptr<const GateTable> gates,
                 std::unique_ptr<IQuantumBackend> backend);

  // --- qubit management ------------------------------------------------------
  /// Allocates the lowest free index (growing the register if needed).
  std::uint32_t allocate();
  /// Allocates a specific index: a free one, or the next new one.
  void allocate_at(std::uint32_t q);
  /// Returns the qubit to |0> and frees its index for reuse.
  void release(std::uint32_t q);

  // --- operations ----------------------------------------------------------------
  void gate(std::string_view name, std::span<const double> params, std::span<const Modifier> mods,
            std::span<const std::uint32_t> qubits);
  /// Convenience form: apply("cx", {0, 1}); apply("rx", {0}, {0.5});
  void apply(std::string_view name, std::initializer_list<std::uint32_t> qubits,
             std::initializer_list<double> params = {}, std::initializer_list<Modifier> mods = {});
  /// Projective measurement in the computational basis with the seeded Rng;
  /// the reported bit additionally passes through the readout confusion matrix.
  int measure(std::uint32_t q);
  void reset(std::uint32_t q);
  void delay(double seconds, std::span<const std::uint32_t> qubits);
  void barrier(std::span<const std::uint32_t> qubits);
  void box_begin(std::span<const std::uint32_t> qubits);
  /// Throws std::runtime_error if the box content ran longer than `seconds`.
  void box_end(double seconds);
  void channel(std::string_view name, double p, std::uint32_t q);
  double expect(std::string_view paulis, std::span<const std::uint32_t> qubits) const;
  /// Swap test between two equally sized registers: returns Tr(rho_a rho_b)
  /// (= |<a|b>|^2 for pure product states). The ancilla is uncomputed, so the
  /// registers are left untouched. `shots` > 0 replaces the exact ancilla
  /// probability by a seeded sample mean.
  double swap_test(std::span<const std::uint32_t> a, std::span<const std::uint32_t> b, std::uint32_t shots = 0);
  /// Amplitude-encodes two real vectors with multiplexed RY rotations and
  /// swap-tests them: returns |<u|v>|^2 for the normalised vectors.
  double swap_kernel(const std::vector<double>& u, const std::vector<double>& v, std::uint32_t shots = 0);
  /// Hadamard test between two real vectors of the same non-zero size: an ancilla in
  /// (|0> + |1>)/sqrt(2), u amplitude-encoded on its |0> branch and v on its |1> branch
  /// (the RY trees of swap_kernel, each controlled by the ancilla), then H on the ancilla:
  /// P(0) = (1 + <u|v>) / 2. Returns <u|v> for the normalised vectors, with its sign (the
  /// swap test gives only its square), read off the state, or a seeded sample mean of
  /// `shots`. Everything is uncomputed and released; a vector of zeros is e_0, as in
  /// swap_kernel.
  double hadamard_kernel(const std::vector<double>& u, const std::vector<double>& v, std::uint32_t shots = 0);
  InstrResult execute(const Instr& instr);

  // --- inspection ---------------------------------------------------------------
  double prob_one(std::uint32_t q) const;
  double time_of(std::uint32_t q) const;
  bool is_allocated(std::uint32_t q) const noexcept;
  bool is_measured(std::uint32_t q) const noexcept;
  std::size_t num_qubits() const noexcept { return backend_->num_qubits(); }
  std::size_t live_qubits() const noexcept;
  const IQuantumBackend& backend() const noexcept { return *backend_; }
  const MachineConfig& config() const noexcept { return config_; }
  Rng& rng() noexcept { return rng_; }

  void set_observer(ExecObserver observer) { observer_ = std::move(observer); }
  void set_pulse_hook(PulseHook hook) { pulse_hook_ = std::move(hook); }

  /// Snapshot of the dynamic state (backend state, allocation and measured
  /// flags, timelines, Rng). The configuration and gate table are not included.
  std::string save() const;
  void load(std::string_view bytes);

 private:
  struct BackendSink;
  void check_operands(std::span<const std::uint32_t> qubits, bool reject_measured) const;
  double advance(std::span<const std::uint32_t> qubits, double duration);
  void apply_channel_checked(std::string_view name, double p, std::uint32_t q);
  /// `control`, when given, is a qubit every rotation is controlled by (on |1> when
  /// `control_one`, else on |0>).
  void prepare_real_amplitudes(const std::vector<double>& amps, std::span<const std::uint32_t> reg, bool inverse,
                               const std::uint32_t* control = nullptr, bool control_one = true);
  void notify(ExecRecord record) const;

  MachineConfig config_;
  std::shared_ptr<const GateTable> gates_;
  std::unique_ptr<IQuantumBackend> backend_;
  Rng rng_;
  std::vector<std::uint8_t> allocated_;
  std::vector<std::uint8_t> measured_;
  std::vector<double> time_;
  struct OpenBox {
    std::vector<std::uint32_t> qubits;
    double start = 0.0;
  };
  std::vector<OpenBox> boxes_;
  ExecObserver observer_;
  PulseHook pulse_hook_;
};

// --- export ---------------------------------------------------------------------

namespace qasm {
/// Shortest decimal text that parses back to the same double.
std::string number(double value);
/// A duration literal in nanoseconds, e.g. "500ns" (rounded to 1e-6 ns).
std::string duration_ns(double seconds);
/// Spelling of a gate in OpenQASM 3 (`u` -> `U`, `cnot` -> `cx`, `toffoli` -> `ccx`, `id` -> `id`).
std::string gate_name(std::string_view name);
std::string modifier_prefix(Modifier::Kind kind, std::uint32_t n, const std::string& k_text);
/// True for native Conforma gates that stdgates.inc does not provide (iswap).
bool needs_definition(std::string_view canonical_name) noexcept;
std::string builtin_definition(std::string_view canonical_name);
/// `gate name(params) qubits { ... }`. Throws std::runtime_error if a body
/// parameter has no source text.
std::string gate_definition(const GateDef& def);
}  // namespace qasm

/// Exporter seam (OpenQASM 3 is implemented; QIR would be another implementation).
class IQuantumExporter {
 public:
  virtual ~IQuantumExporter() = default;
  virtual const char* format() const noexcept = 0;
  /// Exports a straight-line instruction list over `n_qubits` qubits.
  virtual std::string export_instrs(std::span<const Instr> instrs, std::size_t n_qubits,
                                    const GateTable* table) const = 0;
};

class OpenQasm3Exporter final : public IQuantumExporter {
 public:
  const char* format() const noexcept override { return "openqasm3"; }
  std::string export_instrs(std::span<const Instr> instrs, std::size_t n_qubits,
                            const GateTable* table) const override;
};

}  // namespace conforma::quantum
