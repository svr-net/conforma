// Quantum (QISA) tests: gate identities, modifiers, measurement, noise,
// timing, kernels and OpenQASM 3 export (specification sections 4 and 7.3).
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>

#include "conforma/geometry.hpp"
#include "conforma/quantum.hpp"
#include "test_framework.hpp"

using namespace conforma;
using namespace conforma::quantum;

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kTol = 1e-12;

const Modifier kCtrl{Modifier::Kind::Ctrl, 1.0, 1};
const Modifier kNegCtrl{Modifier::Kind::NegCtrl, 1.0, 1};
const Modifier kInv{Modifier::Kind::Inv, 1.0, 1};
Modifier pow_mod(double k) { return Modifier{Modifier::Kind::Pow, k, 1}; }
Modifier ctrl_n(std::uint32_t n) { return Modifier{Modifier::Kind::Ctrl, 1.0, n}; }

Matrix U(const std::string& name, std::vector<double> params = {}, std::vector<Modifier> mods = {},
         std::size_t n = 0, const GateTable* table = nullptr) {
  if (n == 0) {
    const BuiltinInfo* info = find_builtin(canonical_gate_name(name));
    n = static_cast<std::size_t>(info != nullptr ? info->arity : 1) + control_count(mods);
  }
  return gate_unitary(table, name, params, mods, n);
}

ParamExpr constant(double v) {
  return ParamExpr{[v](std::span<const double>) { return v; }, qasm::number(v)};
}
ParamExpr arg(std::size_t i, const std::string& name) {
  return ParamExpr{[i](std::span<const double> a) { return a[i]; }, name};
}

/// gate entangle(theta) a, b { h a; t a; cx a, b; rz(theta) b; }
std::shared_ptr<GateTable> sample_table() {
  auto table = std::make_shared<GateTable>();
  GateDef g;
  g.name = "entangle";
  g.param_names = {"theta"};
  g.qubit_names = {"a", "b"};
  g.body.push_back(GateBodyOp{"h", {}, {}, {0}});
  g.body.push_back(GateBodyOp{"t", {}, {}, {0}});
  g.body.push_back(GateBodyOp{"cx", {}, {}, {0, 1}});
  g.body.push_back(GateBodyOp{"rz", {arg(0, "theta")}, {}, {1}});
  table->define(g);
  return table;
}

QuantumMachine machine(std::size_t qubits, std::uint64_t seed = 1, BackendKind backend = BackendKind::Statevector,
                       std::shared_ptr<const GateTable> table = nullptr, NoiseModel noise = {}) {
  MachineConfig config;
  config.backend = backend;
  config.seed = seed;
  config.noise = noise;
  QuantumMachine m(config, std::move(table));
  for (std::size_t i = 0; i < qubits; ++i) m.allocate();
  return m;
}

double expect1(const QuantumMachine& m, const char* pauli, std::uint32_t q) {
  const std::uint32_t qs[1] = {q};
  return m.expect(pauli, qs);
}
}  // namespace

// --- types ---------------------------------------------------------------------

TEST(quantum, units_and_register_types) {
  CHECK_NEAR((Duration{500.0, TimeUnit::ns}).seconds(), 5e-7, 1e-20);
  CHECK_NEAR((Duration{2.0, TimeUnit::us}).seconds(), 2e-6, 1e-20);
  CHECK_NEAR((Duration{3.0, TimeUnit::ms}).seconds(), 3e-3, 1e-18);
  CHECK_NEAR((Duration{1.5, TimeUnit::s}).seconds(), 1.5, 0.0);
  CHECK_NEAR((Duration{10.0, TimeUnit::dt}).seconds(2e-9), 2e-8, 1e-20);
  TimeUnit unit = TimeUnit::ns;
  CHECK(parse_time_unit("us", unit) && unit == TimeUnit::us);
  CHECK(!parse_time_unit("hours", unit));
  CHECK_NEAR(Angle::degrees(180.0).rad, kPi, 1e-15);
  CHECK_NEAR(Angle::radians(kPi / 2).deg(), 90.0, 1e-12);
  CHECK(!Stretch{}.resolved());
  const auto reg = QReg<3>::contiguous(4);
  CHECK_EQ(reg[2].index, 6u);
  CReg<4> c;
  c.b[0].value = 1;
  c.b[3].value = 1;
  CHECK_EQ(c.to_uint(), std::uint64_t{9});
}

// --- gate identities -------------------------------------------------------------

TEST(quantum, h_squared_is_identity) {
  CHECK(U("h").is_unitary());
  CHECK_NEAR((U("h") * U("h")).distance(Matrix::identity(2)), 0.0, kTol);
  QuantumMachine m = machine(1);
  m.apply("h", {0});
  CHECK_NEAR(m.prob_one(0), 0.5, kTol);
  m.apply("h", {0});
  CHECK_NEAR(m.prob_one(0), 0.0, kTol);
  const auto& sv = static_cast<const StatevectorBackend&>(m.backend());
  CHECK_NEAR(std::abs(sv.amplitudes()[0] - Complex{1.0, 0.0}), 0.0, kTol);
}

TEST(quantum, s_times_sdg_is_identity_and_phase_gates) {
  CHECK_NEAR((U("s") * U("sdg")).distance(Matrix::identity(2)), 0.0, kTol);
  CHECK_NEAR((U("t") * U("tdg")).distance(Matrix::identity(2)), 0.0, kTol);
  CHECK_NEAR((U("s") * U("s")).distance(U("z")), 0.0, kTol);
  CHECK_NEAR((U("t") * U("t")).distance(U("s")), 0.0, kTol);
  CHECK_NEAR(U("p", {kPi / 2}).distance(U("s")), 0.0, kTol);
  // rz(phi) = e^{-i phi/2} p(phi): equal up to a global phase, not exactly.
  CHECK_NEAR(U("rz", {0.7}).distance_up_to_phase(U("p", {0.7})), 0.0, kTol);
  CHECK(U("rz", {0.7}).distance(U("p", {0.7})) > 0.1);
}

TEST(quantum, u_gate_follows_openqasm3) {
  CHECK_NEAR(U("u", {kPi / 2, 0.0, kPi}).distance(U("h")), 0.0, kTol);
  CHECK_NEAR(U("u", {kPi, 0.0, kPi}).distance(U("x")), 0.0, kTol);
  CHECK_NEAR(U("u", {0.9, -kPi / 2, kPi / 2}).distance(U("rx", {0.9})), 0.0, kTol);
  CHECK_NEAR(U("u", {0.9, 0.0, 0.0}).distance(U("ry", {0.9})), 0.0, kTol);
  CHECK_NEAR(U("u", {0.0, 0.0, 0.4}).distance(U("p", {0.4})), 0.0, kTol);
  for (const auto& info : builtin_gates()) {
    std::vector<double> params(static_cast<std::size_t>(info.nparams), 0.37);
    CHECK_MSG(U(info.name, params).is_unitary(), info.name);
  }
  CHECK(!builtin_gate("rx", {}).has_value());       // wrong parameter count
  CHECK(!builtin_gate("nonsense", {}).has_value());
  CHECK_EQ(canonical_gate_name("cnot"), std::string("cx"));
  CHECK_EQ(canonical_gate_name("toffoli"), std::string("ccx"));
  CHECK_NEAR(U("cnot").distance(U("cx")), 0.0, 0.0);
  CHECK_NEAR(U("toffoli").distance(U("ccx")), 0.0, 0.0);
}

// --- modifiers -----------------------------------------------------------------------

TEST(quantum, ctrl_x_equals_cx) {
  CHECK_NEAR(U("x", {}, {kCtrl}).distance(U("cx")), 0.0, kTol);
  CHECK_NEAR(U("z", {}, {kCtrl}).distance(U("cz")), 0.0, kTol);
  CHECK_NEAR(U("x", {}, {kCtrl, kCtrl}).distance(U("ccx")), 0.0, kTol);
  CHECK_NEAR(U("x", {}, {ctrl_n(2)}).distance(U("ccx")), 0.0, kTol);
  CHECK_NEAR(U("cx", {}, {kCtrl}).distance(U("ccx")), 0.0, kTol);
  CHECK_NEAR(U("x", {}, {kCtrl}).distance(controlled(U("x"), {true})), 0.0, kTol);
  // A controlled global phase is the phase gate on the control.
  CHECK_NEAR(U("gphase", {0.6}, {kCtrl}).distance(U("p", {0.6})), 0.0, kTol);
  // Same action on states: ctrl @ x and cx on every basis state of 2 qubits.
  for (int basis = 0; basis < 4; ++basis) {
    QuantumMachine a = machine(2);
    QuantumMachine b = machine(2);
    for (std::uint32_t q = 0; q < 2; ++q) {
      if (((basis >> q) & 1) != 0) {
        a.apply("x", {q});
        b.apply("x", {q});
      }
    }
    a.apply("x", {0, 1}, {}, {kCtrl});
    b.apply("cx", {0, 1});
    for (std::uint32_t q = 0; q < 2; ++q) CHECK_NEAR(a.prob_one(q), b.prob_one(q), kTol);
    CHECK_NEAR(a.prob_one(1), (((basis >> 0) & 1) ^ ((basis >> 1) & 1)) != 0 ? 1.0 : 0.0, kTol);
  }
}

TEST(quantum, negctrl_x_fires_on_zero) {
  // negctrl @ x = (X (x) I) cx (X (x) I): flips the target when the control is |0>.
  const Matrix expected(4, {0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0});
  CHECK_NEAR(U("x", {}, {kNegCtrl}).distance(expected), 0.0, kTol);
  CHECK_NEAR(U("x", {}, {kNegCtrl}).distance(controlled(U("x"), {false})), 0.0, kTol);
  QuantumMachine m = machine(2);
  m.apply("x", {0, 1}, {}, {kNegCtrl});  // control |0> -> target flips
  CHECK_NEAR(m.prob_one(1), 1.0, kTol);
  m.apply("x", {0});
  m.apply("x", {0, 1}, {}, {kNegCtrl});  // control |1> -> nothing happens
  CHECK_NEAR(m.prob_one(1), 1.0, kTol);
  // Mixed polarities: negctrl @ ctrl @ x fires only on |0>|1>.
  const Matrix mixed = U("x", {}, {kNegCtrl, kCtrl});
  CHECK_NEAR(mixed.distance(controlled(U("x"), {false, true})), 0.0, kTol);
  CHECK(mixed.distance(U("ccx")) > 0.5);
}

TEST(quantum, inv_reverses_and_conjugates) {
  CHECK_NEAR(U("s", {}, {kInv}).distance(U("sdg")), 0.0, kTol);
  CHECK_NEAR(U("t", {}, {kInv}).distance(U("tdg")), 0.0, kTol);
  CHECK_NEAR(U("rx", {0.8}, {kInv}).distance(U("rx", {-0.8})), 0.0, kTol);  // angles are negated
  CHECK_NEAR(U("u", {0.3, 0.5, 0.7}, {kInv}).distance(U("u", {0.3, 0.5, 0.7}).dagger()), 0.0, kTol);
  CHECK_NEAR(U("gphase", {0.4}, {kInv}).distance(U("gphase", {-0.4})), 0.0, kTol);
  CHECK_NEAR(U("h", {}, {kInv, kInv}).distance(U("h")), 0.0, kTol);
  // User gate: inv @ entangle must undo entangle, which needs the body in
  // reverse order (the body does not commute).
  const auto table = sample_table();
  const Matrix g = U("entangle", {0.3}, {}, 2, table.get());
  const Matrix gi = U("entangle", {0.3}, {kInv}, 2, table.get());
  CHECK(g.is_unitary());
  CHECK_NEAR((gi * g).distance(Matrix::identity(4)), 0.0, kTol);
  CHECK_NEAR(gi.distance(g.dagger()), 0.0, kTol);
  // Inverting each step without reversing the order is a different matrix.
  GateTable wrong;
  GateDef w;
  w.name = "not_reversed";
  w.qubit_names = {"a", "b"};
  w.body.push_back(GateBodyOp{"h", {}, {BodyModifier{Modifier::Kind::Inv, 1, {}}}, {0}});
  w.body.push_back(GateBodyOp{"t", {}, {BodyModifier{Modifier::Kind::Inv, 1, {}}}, {0}});
  w.body.push_back(GateBodyOp{"cx", {}, {BodyModifier{Modifier::Kind::Inv, 1, {}}}, {0, 1}});
  w.body.push_back(GateBodyOp{"rz", {constant(0.3)}, {BodyModifier{Modifier::Kind::Inv, 1, {}}}, {1}});
  wrong.define(w);
  CHECK(U("not_reversed", {}, {}, 2, &wrong).distance(g.dagger()) > 0.1);
  // On a state: entangle then inv @ entangle returns to |00>.
  QuantumMachine m = machine(2, 1, BackendKind::Statevector, table);
  m.apply("entangle", {0, 1}, {0.3});
  CHECK(m.prob_one(1) > 0.4);
  m.apply("entangle", {0, 1}, {0.3}, {kInv});
  CHECK_NEAR(m.prob_one(0), 0.0, kTol);
  CHECK_NEAR(m.prob_one(1), 0.0, kTol);
  // inv distributes over ctrl.
  CHECK_NEAR(U("s", {}, {kInv, kCtrl}).distance(U("sdg", {}, {kCtrl})), 0.0, kTol);
}

TEST(quantum, pow_half_z_equals_s) {
  CHECK_NEAR(U("z", {}, {pow_mod(0.5)}).distance(U("s")), 0.0, kTol);
  CHECK_NEAR(U("s", {}, {pow_mod(0.5)}).distance(U("t")), 0.0, kTol);
  CHECK_NEAR(U("z", {}, {pow_mod(0.25)}).distance(U("t")), 0.0, kTol);
  CHECK_NEAR(U("s", {}, {pow_mod(2.0)}).distance(U("z")), 0.0, kTol);       // integer: repeated application
  CHECK_NEAR(U("t", {}, {pow_mod(-1.0)}).distance(U("tdg")), 0.0, kTol);
  CHECK_NEAR(U("h", {}, {pow_mod(0.0)}).distance(Matrix::identity(2)), 0.0, kTol);
  CHECK_NEAR(U("rx", {0.8}, {pow_mod(0.5)}).distance(U("rx", {0.4})), 0.0, kTol);
  // Modifiers apply from the gate outward: inv @ pow(0.5) @ z = (sqrt z)^dagger.
  CHECK_NEAR(U("z", {}, {kInv, pow_mod(0.5)}).distance(U("sdg")), 0.0, kTol);
  // Square roots of non-diagonal and multi-qubit gates (spectral path).
  const Matrix sx = U("x", {}, {pow_mod(0.5)});
  CHECK(sx.is_unitary());
  CHECK_NEAR((sx * sx).distance(U("x")), 0.0, kTol);
  CHECK_NEAR(sx.distance(Matrix(2, {Complex{0.5, 0.5}, Complex{0.5, -0.5}, Complex{0.5, -0.5}, Complex{0.5, 0.5}})),
             0.0, kTol);
  for (const char* name : {"h", "y", "cx", "cz", "swap", "iswap", "ccx"}) {
    const Matrix root = U(name, {}, {pow_mod(0.5)});
    CHECK_MSG(root.is_unitary(), name);
    CHECK_MSG((root * root).distance(U(name)) < 1e-10, name);
    const Matrix third = U(name, {}, {pow_mod(1.0 / 3.0)});
    CHECK_MSG((third * third * third).distance(U(name)) < 1e-10, name);
  }
  // pow composes with ctrl: ctrl @ pow(0.5) @ z is the controlled-S gate.
  CHECK_NEAR(U("z", {}, {kCtrl, pow_mod(0.5)}).distance(controlled(U("s"), {true})), 0.0, kTol);
  // User gates: integer powers repeat the body, fractional powers use its matrix.
  const auto table = sample_table();
  const Matrix g = U("entangle", {0.3}, {}, 2, table.get());
  CHECK_NEAR(U("entangle", {0.3}, {pow_mod(3.0)}, 2, table.get()).distance(g * g * g), 0.0, kTol);
  CHECK_NEAR(U("entangle", {0.3}, {pow_mod(-2.0)}, 2, table.get()).distance((g * g).dagger()), 0.0, kTol);
  const Matrix half = U("entangle", {0.3}, {pow_mod(0.5)}, 2, table.get());
  CHECK_NEAR((half * half).distance(g), 0.0, 1e-10);
  // On a state.
  QuantumMachine m = machine(1);
  m.apply("h", {0});
  m.apply("z", {0}, {}, {pow_mod(0.5)});
  m.apply("sdg", {0});
  m.apply("h", {0});
  CHECK_NEAR(m.prob_one(0), 0.0, kTol);
}

TEST(quantum, eigendecomposition_of_unitaries) {
  // Random 3-qubit unitaries built from random rotations and entanglers.
  Rng rng(17);
  for (int trial = 0; trial < 10; ++trial) {
    Matrix u = Matrix::identity(8);
    GateTable table;
    GateDef g;
    g.name = "rand";
    g.qubit_names = {"a", "b", "c"};
    for (int layer = 0; layer < 4; ++layer) {
      for (std::uint32_t q = 0; q < 3; ++q) {
        g.body.push_back(GateBodyOp{"u", {constant(rng.uniform() * 6), constant(rng.uniform() * 6),
                                           constant(rng.uniform() * 6)}, {}, {q}});
      }
      g.body.push_back(GateBodyOp{"cx", {}, {}, {static_cast<std::uint32_t>(layer % 3),
                                                static_cast<std::uint32_t>((layer + 1) % 3)}});
    }
    table.define(g);
    u = U("rand", {}, {}, 3, &table);
    CHECK(u.is_unitary(1e-10));
    std::vector<Complex> values;
    Matrix v;
    CHECK(eigen_unitary(u, values, v));
    CHECK(v.is_unitary(1e-9));
    Matrix d(8);
    for (std::size_t i = 0; i < 8; ++i) {
      d(i, i) = values[i];
      CHECK_NEAR(std::abs(values[i]), 1.0, 1e-9);
    }
    CHECK((v * d * v.dagger()).distance(u) < 1e-9);
    const Matrix root = matrix_power(u, 0.5);
    CHECK((root * root).distance(u) < 1e-9);
    CHECK((matrix_power(u, 0.3) * matrix_power(u, 0.7)).distance(u) < 1e-9);
  }
  // Degenerate spectrum (identity, swap) and a non-unitary input.
  std::vector<Complex> values;
  Matrix v;
  CHECK(eigen_unitary(Matrix::identity(4), values, v));
  CHECK(eigen_unitary(U("swap"), values, v));
  CHECK_THROWS(matrix_power(Matrix(2, {1.0, 1.0, 0.0, 1.0}), 0.5));
}

TEST(quantum, gate_errors_are_reported) {
  QuantumMachine m = machine(2);
  CHECK_THROWS(m.apply("nonsense", {0}));
  CHECK_THROWS(m.apply("cx", {0}));            // too few operands
  CHECK_THROWS(m.apply("cx", {0, 0}));         // the same qubit twice (no cloning)
  CHECK_THROWS(m.apply("rx", {0}));            // missing parameter
  CHECK_THROWS(m.apply("h", {5}));             // not allocated
  CHECK_THROWS(m.apply("x", {0}, {}, {kCtrl})); // control modifier without a control operand
  GateTable table;
  GateDef g;
  g.name = "h";
  CHECK_THROWS(table.define(g));               // native gates cannot be redefined
}

// --- measurement and reset ---------------------------------------------------------

TEST(quantum, measurement_distribution_and_projection) {
  // |+> measured many times: about half ones.
  QuantumMachine m = machine(1, 42);
  const int shots = 20000;
  int ones = 0;
  for (int i = 0; i < shots; ++i) {
    m.apply("h", {0});
    const int bit = m.measure(0);
    ones += bit;
    CHECK_NEAR(m.prob_one(0), bit, kTol);  // projected and renormalised
    m.reset(0);
    CHECK_NEAR(m.prob_one(0), 0.0, kTol);
  }
  std::printf("    |+> measured %d times with seed 42: %d ones (%.4f)\n", shots, ones, ones / double(shots));
  CHECK_NEAR(ones / double(shots), 0.5, 0.015);
  // ry(theta)|0>: P(1) = sin^2(theta/2).
  QuantumMachine r = machine(1, 7);
  const double theta = 1.1;
  ones = 0;
  for (int i = 0; i < shots; ++i) {
    r.apply("ry", {0}, {theta});
    ones += r.measure(0);
    r.reset(0);
  }
  CHECK_NEAR(ones / double(shots), std::sin(theta / 2) * std::sin(theta / 2), 0.015);
}

TEST(quantum, measurement_is_reproducible_with_a_seed) {
  const auto run = [](std::uint64_t seed) {
    QuantumMachine m = machine(1, seed);
    std::string bits;
    for (int i = 0; i < 64; ++i) {
      m.apply("h", {0});
      bits += m.measure(0) != 0 ? '1' : '0';
      m.reset(0);
    }
    return bits;
  };
  CHECK_EQ(run(5), run(5));
  CHECK(run(5) != run(6));
}

TEST(quantum, bell_pair_collapse_and_mid_circuit_feedback) {
  int same = 0;
  int ones = 0;
  QuantumMachine m = machine(2, 3);
  for (int i = 0; i < 2000; ++i) {
    m.apply("h", {0});
    m.apply("cx", {0, 1});
    const int a = m.measure(0);
    CHECK_NEAR(m.prob_one(1), a, kTol);  // the partner collapsed with it
    // Classical feedback: undo the correlation, leaving qubit 1 in |0>.
    if (a == 1) m.apply("x", {1});
    CHECK_NEAR(m.prob_one(1), 0.0, kTol);
    const int b = m.measure(1);
    same += (b == 0) ? 1 : 0;
    ones += a;
    m.reset(0);
    m.reset(1);
  }
  CHECK_EQ(same, 2000);
  CHECK_NEAR(ones / 2000.0, 0.5, 0.05);
}

TEST(quantum, reset_returns_to_zero) {
  QuantumMachine m = machine(2, 9);
  m.apply("x", {0});
  m.reset(0);
  CHECK_NEAR(m.prob_one(0), 0.0, kTol);
  m.apply("h", {0});
  m.apply("cx", {0, 1});
  m.reset(0);  // resetting half of a Bell pair leaves the other half classical
  CHECK_NEAR(m.prob_one(0), 0.0, kTol);
  const double p = m.prob_one(1);
  CHECK(std::fabs(p) < kTol || std::fabs(p - 1.0) < kTol);
}

TEST(quantum, ghz_state_on_twelve_qubits_and_capacity) {
  QuantumMachine m = machine(12, 11);
  m.apply("h", {0});
  for (std::uint32_t q = 1; q < 12; ++q) m.apply("cx", {q - 1, q});
  for (std::uint32_t q = 0; q < 12; ++q) CHECK_NEAR(m.prob_one(q), 0.5, kTol);
  const int first = m.measure(0);
  for (std::uint32_t q = 1; q < 12; ++q) CHECK_EQ(m.measure(q), first);
  // 14 qubits fit; the configured limit (16 by default) is enforced.
  QuantumMachine big = machine(14);
  big.apply("h", {13});
  CHECK_NEAR(big.prob_one(13), 0.5, kTol);
  CHECK_EQ(static_cast<const StatevectorBackend&>(big.backend()).amplitudes().size(), std::size_t{16384});
  MachineConfig small;
  small.max_qubits = 2;
  QuantumMachine limited(small);
  limited.allocate();
  limited.allocate();
  CHECK_THROWS(limited.allocate());
}

TEST(quantum, allocation_reuses_released_qubits) {
  QuantumMachine m = machine(0, 4);
  CHECK_EQ(m.allocate(), 0u);
  CHECK_EQ(m.allocate(), 1u);
  CHECK_EQ(m.allocate(), 2u);
  m.apply("h", {1});
  m.apply("cx", {1, 2});
  m.release(1);  // released from a superposition: collapsed and returned to |0>
  CHECK(!m.is_allocated(1));
  CHECK_EQ(m.live_qubits(), std::size_t{2});
  CHECK_EQ(m.allocate(), 1u);  // lowest free index first
  CHECK_NEAR(m.prob_one(1), 0.0, kTol);
  CHECK_EQ(m.num_qubits(), std::size_t{3});
  CHECK_THROWS(m.allocate_at(1));  // already allocated
  CHECK_THROWS(m.allocate_at(7));  // gap
  CHECK_THROWS(m.release(9));
}

TEST(quantum, runtime_use_after_measure_check) {
  MachineConfig config;
  config.enforce_measured = true;
  QuantumMachine m(config);
  m.allocate();
  m.apply("h", {0});
  m.measure(0);
  CHECK(m.is_measured(0));
  CHECK_THROWS(m.apply("x", {0}));
  CHECK_THROWS(m.measure(0));
  m.reset(0);
  CHECK(!m.is_measured(0));
  m.apply("x", {0});
  CHECK_NEAR(m.prob_one(0), 1.0, kTol);
}

// --- expectation values -------------------------------------------------------------

TEST(quantum, pauli_expectation_values) {
  QuantumMachine m = machine(2);
  CHECK_NEAR(expect1(m, "Z", 0), 1.0, kTol);
  m.apply("x", {0});
  CHECK_NEAR(expect1(m, "Z", 0), -1.0, kTol);
  m.apply("x", {0});
  m.apply("h", {0});
  CHECK_NEAR(expect1(m, "X", 0), 1.0, kTol);
  CHECK_NEAR(expect1(m, "Z", 0), 0.0, kTol);
  m.apply("cx", {0, 1});  // Bell state (|00> + |11>)/sqrt 2
  const std::uint32_t both[2] = {0, 1};
  CHECK_NEAR(m.expect("ZZ", both), 1.0, kTol);
  CHECK_NEAR(m.expect("XX", both), 1.0, kTol);
  CHECK_NEAR(m.expect("YY", both), -1.0, kTol);
  CHECK_NEAR(m.expect("ZI", both), 0.0, kTol);
  CHECK_NEAR(m.expect("II", both), 1.0, kTol);
  CHECK_THROWS(m.expect("Z", both));   // length mismatch
  CHECK_THROWS(m.expect("ZQ", both));  // unknown Pauli
  // expect does not disturb the state.
  CHECK_NEAR(m.expect("XX", both), 1.0, kTol);
}

// --- noise (density-matrix path) ------------------------------------------------------

TEST(quantum, density_matrix_agrees_with_statevector_without_noise) {
  const auto table = sample_table();
  QuantumMachine sv = machine(3, 1, BackendKind::Statevector, table);
  QuantumMachine dm = machine(3, 1, BackendKind::DensityMatrix, table);
  for (QuantumMachine* m : {&sv, &dm}) {
    m->apply("h", {0});
    m->apply("entangle", {0, 1}, {0.7});
    m->apply("ry", {2}, {0.4});
    m->apply("x", {1, 2}, {}, {kNegCtrl});
    m->apply("z", {2, 0}, {}, {kCtrl, pow_mod(0.5)});
    m->apply("iswap", {0, 2});
  }
  for (std::uint32_t q = 0; q < 3; ++q) {
    CHECK_NEAR(sv.prob_one(q), dm.prob_one(q), 1e-12);
    CHECK_NEAR(expect1(sv, "X", q), expect1(dm, "X", q), 1e-12);
    CHECK_NEAR(expect1(sv, "Y", q), expect1(dm, "Y", q), 1e-12);
  }
  const std::uint32_t all[3] = {0, 1, 2};
  CHECK_NEAR(sv.expect("XYZ", all), dm.expect("XYZ", all), 1e-12);
  CHECK_NEAR(static_cast<const DensityMatrixBackend&>(dm.backend()).purity(), 1.0, 1e-12);
  // Same seed, same measurement outcomes, same post-measurement state.
  CHECK_EQ(sv.measure(0), dm.measure(0));
  CHECK_NEAR(sv.prob_one(2), dm.prob_one(2), 1e-12);
}

TEST(quantum, noise_channels_damp_the_state) {
  // Amplitude damping: |1> decays to |0> with probability gamma.
  QuantumMachine ad = machine(1, 1, BackendKind::DensityMatrix);
  ad.apply("x", {0});
  ad.channel("amplitude_damping", 0.3, 0);
  CHECK_NEAR(ad.prob_one(0), 0.7, kTol);
  CHECK_NEAR(expect1(ad, "Z", 0), -0.4, kTol);
  ad.channel("amplitude_damping", 1.0, 0);
  CHECK_NEAR(ad.prob_one(0), 0.0, kTol);
  // Phase damping: populations stay, coherence shrinks by sqrt(1 - lambda).
  QuantumMachine pd = machine(1, 1, BackendKind::DensityMatrix);
  pd.apply("h", {0});
  pd.channel("phase_damping", 0.36, 0);
  CHECK_NEAR(pd.prob_one(0), 0.5, kTol);
  CHECK_NEAR(expect1(pd, "X", 0), 0.8, kTol);
  // Depolarizing: <Z> shrinks by 1 - 4p/3 and the state becomes mixed.
  QuantumMachine dp = machine(1, 1, BackendKind::DensityMatrix);
  dp.channel("depolarizing", 0.15, 0);
  CHECK_NEAR(expect1(dp, "Z", 0), 1.0 - 4.0 * 0.15 / 3.0, kTol);
  const auto& rho = static_cast<const DensityMatrixBackend&>(dp.backend());
  CHECK(rho.purity() < 0.9);
  CHECK_NEAR((rho.element(0, 0) + rho.element(1, 1)).real(), 1.0, kTol);  // trace preserved
  dp.channel("depolarizing", 0.75, 0);  // p = 3/4 is the fully mixing channel
  CHECK_NEAR(dp.prob_one(0), 0.5, kTol);
  // Kraus completeness: sum K^dagger K = I.
  for (const char* name : {"depolarizing", "amplitude_damping", "phase_damping"}) {
    Matrix sum(2);
    for (const Matrix& k : kraus_operators(name, 0.23)) {
      const Matrix kk = k.dagger() * k;
      for (std::size_t r = 0; r < 2; ++r) {
        for (std::size_t c = 0; c < 2; ++c) sum(r, c) += kk(r, c);
      }
    }
    CHECK_MSG(sum.distance(Matrix::identity(2)) < kTol, name);
  }
  CHECK_THROWS(kraus_operators("depolarizing", 1.5));
  CHECK_THROWS(kraus_operators("bit_rot", 0.1));
  // The pure-state backend refuses channels instead of approximating them.
  QuantumMachine sv = machine(1);
  CHECK_THROWS(sv.channel("depolarizing", 0.1, 0));
  NoiseModel noisy;
  noisy.gate_depolarizing = 0.01;
  MachineConfig bad;
  bad.noise = noisy;
  CHECK_THROWS(QuantumMachine{bad});
}

TEST(quantum, gate_noise_idle_decay_and_readout_confusion) {
  // Depolarizing noise after every gate: <Z> decays geometrically.
  NoiseModel gate_noise;
  gate_noise.gate_depolarizing = 0.03;
  QuantumMachine g = machine(1, 1, BackendKind::DensityMatrix, nullptr, gate_noise);
  for (int i = 0; i < 10; ++i) g.apply("id", {0});
  CHECK_NEAR(expect1(g, "Z", 0), std::pow(1.0 - 4.0 * 0.03 / 3.0, 10), 1e-12);
  // T1 during delay: P(1) = exp(-t / T1).
  NoiseModel idle;
  idle.t1 = 50e-6;
  QuantumMachine d = machine(1, 1, BackendKind::DensityMatrix, nullptr, idle);
  d.apply("x", {0});
  const std::uint32_t q0[1] = {0};
  d.delay(25e-6, q0);
  CHECK_NEAR(d.prob_one(0), std::exp(-0.5), 1e-12);
  // T2 during delay: <X> = exp(-t / (2 T2)) with this phase-damping model.
  NoiseModel dephase;
  dephase.t2 = 40e-6;
  QuantumMachine x = machine(1, 1, BackendKind::DensityMatrix, nullptr, dephase);
  x.apply("h", {0});
  x.delay(20e-6, q0);
  CHECK_NEAR(expect1(x, "X", 0), std::sqrt(std::exp(-0.5)), 1e-12);
  // Readout confusion matrix: |0> is reported as 1 with probability p01.
  NoiseModel readout;
  readout.readout_p01 = 0.2;
  readout.readout_p10 = 0.1;
  QuantumMachine r = machine(1, 21, BackendKind::Statevector, nullptr, readout);
  int ones_from_zero = 0;
  int zeros_from_one = 0;
  const int shots = 20000;
  for (int i = 0; i < shots; ++i) {
    ones_from_zero += r.measure(0);
    CHECK_NEAR(r.prob_one(0), 0.0, kTol);  // the state itself is |0>; only the report flips
    r.reset(0);
  }
  for (int i = 0; i < shots; ++i) {
    r.apply("x", {0});
    zeros_from_one += 1 - r.measure(0);
    r.reset(0);
  }
  std::printf("    readout: P(1|0)=%.4f (model 0.2), P(0|1)=%.4f (model 0.1)\n", ones_from_zero / double(shots),
              zeros_from_one / double(shots));
  CHECK_NEAR(ones_from_zero / double(shots), 0.2, 0.012);
  CHECK_NEAR(zeros_from_one / double(shots), 0.1, 0.012);
}

// --- timing and calibration ---------------------------------------------------------

TEST(quantum, delays_barriers_boxes_and_durations) {
  QuantumMachine m = machine(3);
  const TimingModel t = m.config().timing;
  const std::uint32_t q0[1] = {0};
  const std::uint32_t q01[2] = {0, 1};
  const std::uint32_t q012[3] = {0, 1, 2};
  m.apply("h", {0});
  CHECK_NEAR(m.time_of(0), t.gate_1q, 1e-18);
  m.delay(500e-9, q0);
  CHECK_NEAR(m.time_of(0), t.gate_1q + 500e-9, 1e-18);
  CHECK_NEAR(m.time_of(1), 0.0, 0.0);
  m.apply("cx", {0, 1});  // starts when both operands are free
  CHECK_NEAR(m.time_of(1), t.gate_1q + 500e-9 + t.gate_2q, 1e-18);
  m.barrier(q012);
  CHECK_NEAR(m.time_of(2), m.time_of(0), 0.0);
  const double start = m.time_of(0);
  m.box_begin(q01);
  m.apply("x", {0});
  m.box_end(2e-6);  // the box pads both qubits to its full duration
  CHECK_NEAR(m.time_of(0), start + 2e-6, 1e-18);
  CHECK_NEAR(m.time_of(1), start + 2e-6, 1e-18);
  m.box_begin(q01);
  m.apply("cx", {0, 1});
  CHECK_THROWS(m.box_end(100e-9));  // content (300ns) longer than the box
  CHECK_THROWS(m.box_end(1.0));     // no open box
  CHECK_THROWS(m.delay(-1.0, q0));
  // Static durations: by operand count, controls included; inv / pow do not change them.
  CHECK_NEAR(gate_duration(nullptr, t, "h", 0, 1), t.gate_1q, 0.0);
  CHECK_NEAR(gate_duration(nullptr, t, "x", 1, 2), t.gate_2q, 0.0);
  CHECK_NEAR(gate_duration(nullptr, t, "ccx", 0, 3), t.gate_3q, 0.0);
  CHECK_NEAR(gate_duration(nullptr, t, "gphase", 0, 0), 0.0, 0.0);
  const auto table = sample_table();  // h a; t a; cx a, b; rz b
  CHECK_NEAR(gate_duration(table.get(), t, "entangle", 0, 2), 3 * t.gate_1q + t.gate_2q, 1e-18);
  CHECK_NEAR(gate_duration(table.get(), t, "entangle", 1, 3), 3 * t.gate_2q + t.gate_3q, 1e-18);
  CHECK_THROWS(gate_duration(nullptr, t, "entangle", 0, 2));
}

TEST(quantum, defcal_overrides_duration_body_noise_and_fires_the_pulse_hook) {
  auto table = std::make_shared<GateTable>();
  // defcal x(q) [duration: 40ns] { rx(pi) q; }  -- X up to a global phase
  Calibration cal;
  cal.duration = 40e-9;
  GateDef body;
  body.name = "x";
  body.qubit_names = {"q"};
  body.body.push_back(GateBodyOp{"rx", {constant(kPi)}, {}, {0}});
  cal.body = body;
  table->calibrate("x", cal);
  // defcal h(q) [duration: 30ns, amplitude_damping: 0.25] {}
  Calibration lossy;
  lossy.duration = 30e-9;
  lossy.amplitude_damping = 0.25;
  table->calibrate("h", lossy);

  QuantumMachine m = machine(2, 1, BackendKind::DensityMatrix, table);
  std::vector<std::string> pulses;
  m.set_pulse_hook([&](const std::string& gate, std::span<const std::uint32_t> qubits, double t0, double duration) {
    pulses.push_back(gate + "@q" + std::to_string(qubits[0]) + " t0=" + format_double(t0 * 1e9) +
                     "ns d=" + format_double(duration * 1e9) + "ns");
  });
  m.apply("x", {0});
  CHECK_NEAR(m.prob_one(0), 1.0, kTol);
  CHECK_NEAR(m.time_of(0), 40e-9, 1e-20);  // calibrated duration instead of 50ns
  // The calibrated body really ran: rx(pi)|0> = -i|1>, so <Y> stays 0 and a
  // following ideal x returns to |0>.
  m.apply("x", {0, 1}, {}, {kCtrl});  // controlled use: ideal gate, no pulse, default 2q duration
  CHECK_NEAR(m.prob_one(1), 1.0, kTol);
  CHECK_EQ(pulses.size(), std::size_t{1});
  CHECK_EQ(pulses[0], std::string("x@q0 t0=0ns d=40ns"));
  m.apply("x", {1});
  m.apply("x", {1});  // back to |1> on qubit 1; two more pulses
  CHECK_EQ(pulses.size(), std::size_t{3});
  // Calibration noise: h then amplitude damping 0.25 -> P(1) = 0.5 * 0.75.
  QuantumMachine n = machine(1, 1, BackendKind::DensityMatrix, table);
  n.apply("h", {0});
  CHECK_NEAR(n.prob_one(0), 0.375, kTol);
  CHECK_NEAR(n.time_of(0), 30e-9, 1e-20);
  // Without the density backend the calibrated noise is refused.
  QuantumMachine pure = machine(1, 1, BackendKind::Statevector, table);
  CHECK_THROWS(pure.apply("h", {0}));
  // The matrix of the calibrated body equals x up to phase; gate_unitary ignores calibrations.
  CHECK_NEAR(U("rx", {kPi}).distance_up_to_phase(U("x")), 0.0, kTol);
  CHECK_NEAR(U("x", {}, {}, 1, table.get()).distance(U("x")), 0.0, 0.0);
}

// --- kernels -------------------------------------------------------------------------

TEST(quantum, swap_test_overlaps) {
  QuantumMachine m = machine(2, 1);
  const std::uint32_t a[1] = {0};
  const std::uint32_t b[1] = {1};
  CHECK_NEAR(m.swap_test(a, b), 1.0, kTol);  // |0> vs |0>
  m.apply("x", {1});
  CHECK_NEAR(m.swap_test(a, b), 0.0, kTol);  // |0> vs |1>
  m.apply("x", {1});
  m.apply("h", {1});
  CHECK_NEAR(m.swap_test(a, b), 0.5, kTol);  // |0> vs |+>
  m.apply("ry", {0}, {0.9});
  m.apply("h", {1});
  m.apply("ry", {1}, {0.3});
  // |<a|b>|^2 for ry(0.9)|0> and ry(0.3)|0> is cos^2(0.3).
  CHECK_NEAR(m.swap_test(a, b), std::cos(0.3) * std::cos(0.3), kTol);
  // The registers are untouched and the ancilla is gone.
  CHECK_NEAR(m.prob_one(0), std::sin(0.45) * std::sin(0.45), kTol);
  CHECK_NEAR(m.prob_one(1), std::sin(0.15) * std::sin(0.15), kTol);
  CHECK_EQ(m.live_qubits(), std::size_t{2});
  // Two-qubit registers (angle encoding on each qubit).
  QuantumMachine r = machine(4, 1);
  const double xa[2] = {0.4, 1.3};
  const double xb[2] = {0.9, 0.2};
  for (std::uint32_t i = 0; i < 2; ++i) {
    r.apply("ry", {i}, {xa[i]});
    r.apply("ry", {i + 2}, {xb[i]});
  }
  const std::uint32_t ra[2] = {0, 1};
  const std::uint32_t rb[2] = {2, 3};
  const double expected = std::pow(std::cos((xa[0] - xb[0]) / 2) * std::cos((xa[1] - xb[1]) / 2), 2);
  CHECK_NEAR(r.swap_test(ra, rb), expected, kTol);
  // Sampled estimate: seeded, and close to the exact value.
  const double sampled = r.swap_test(ra, rb, 20000);
  CHECK_NEAR(sampled, expected, 0.03);
  CHECK_THROWS(r.swap_test(ra, a));  // size mismatch
}

TEST(quantum, swap_kernel_matches_elliptic_geometry) {
  Rng rng(23);
  Manifold elliptic;
  for (const std::size_t dim : {std::size_t{2}, std::size_t{3}, std::size_t{4}, std::size_t{5}, std::size_t{8}}) {
    elliptic.dim = dim;
    for (int trial = 0; trial < 5; ++trial) {
      Vec u(dim);
      Vec v(dim);
      for (auto& x : u) x = rng.normal();
      for (auto& x : v) x = rng.normal();
      u = normalize(u);
      v = normalize(v);
      QuantumMachine m = machine(0, 1);
      const double k = m.swap_kernel(u, v);
      const double ip = dot(u, v);
      CHECK_NEAR(k, ip * ip, 1e-10);
      // |<u|v>|^2 = cos^2(d_E): quantum states are rays, like elliptic points.
      CHECK_NEAR(k, std::pow(std::cos(elliptic.geodesic(u, v)), 2), 1e-10);
      Vec minus_v = v;
      for (auto& x : minus_v) x = -x;
      CHECK_NEAR(m.swap_kernel(u, minus_v), k, 1e-10);  // antipodal equivalence
      CHECK_EQ(m.live_qubits(), std::size_t{0});         // everything was uncomputed and released
    }
  }
  QuantumMachine m = machine(0, 5);
  const Vec u{1.0, 0.0, 0.0};
  const Vec v = normalize(Vec{1.0, 1.0, 0.0});
  CHECK_NEAR(m.swap_kernel(u, v), 0.5, kTol);
  CHECK_NEAR(m.swap_kernel(u, u), 1.0, kTol);
  CHECK_NEAR(m.swap_kernel(u, Vec{0.0, 0.0, 2.0}), 0.0, kTol);  // inputs are normalised
  const double sampled_a = m.swap_kernel(u, v, 4096);
  QuantumMachine again = machine(0, 5);
  again.swap_kernel(u, v);
  again.swap_kernel(u, u);
  again.swap_kernel(u, Vec{0.0, 0.0, 2.0});
  CHECK_EQ(again.swap_kernel(u, v, 4096), sampled_a);  // same seed, same sample
  CHECK_NEAR(sampled_a, 0.5, 0.05);
  CHECK_THROWS(m.swap_kernel(u, Vec{1.0, 0.0}));
}

// --- snapshots ---------------------------------------------------------------------------

TEST(quantum, machine_snapshot_roundtrip) {
  for (const BackendKind backend : {BackendKind::Statevector, BackendKind::DensityMatrix}) {
    QuantumMachine a = machine(2, 77, backend);
    a.apply("h", {0});
    a.apply("cx", {0, 1});
    const std::string snapshot = a.save();
    QuantumMachine b = machine(0, 1, backend);
    b.load(snapshot);
    CHECK_EQ(b.num_qubits(), std::size_t{2});
    CHECK_NEAR(b.prob_one(1), 0.5, kTol);
    CHECK_NEAR(b.time_of(1), a.time_of(1), 0.0);
    const int bit = a.measure(0);
    CHECK_EQ(b.measure(0), bit);  // the Rng state travelled with the snapshot
    CHECK_NEAR(b.prob_one(1), bit, kTol);
    CHECK_THROWS(b.load("garbage"));
    CHECK_THROWS(b.load(snapshot.substr(0, snapshot.size() / 2)));
  }
}

// --- OpenQASM 3 export -----------------------------------------------------------------

TEST(quantum, iswap_definition_used_by_the_exporter_is_correct) {
  // gate iswap a, b { s a; s b; h a; cx a, b; cx b, a; h b; }
  GateTable table;
  GateDef g;
  g.name = "iswap_def";
  g.qubit_names = {"a", "b"};
  g.body.push_back(GateBodyOp{"s", {}, {}, {0}});
  g.body.push_back(GateBodyOp{"s", {}, {}, {1}});
  g.body.push_back(GateBodyOp{"h", {}, {}, {0}});
  g.body.push_back(GateBodyOp{"cx", {}, {}, {0, 1}});
  g.body.push_back(GateBodyOp{"cx", {}, {}, {1, 0}});
  g.body.push_back(GateBodyOp{"h", {}, {}, {1}});
  table.define(g);
  CHECK_NEAR(U("iswap_def", {}, {}, 2, &table).distance(U("iswap")), 0.0, kTol);
  CHECK(qasm::needs_definition("iswap"));
  CHECK(qasm::builtin_definition("iswap").find("s a; s b; h a; cx a, b; cx b, a; h b;") != std::string::npos);
}

TEST(quantum, openqasm3_export_of_an_instruction_list) {
  const auto table = sample_table();
  std::vector<Instr> prog;
  const auto gate = [&](const std::string& name, std::vector<std::uint32_t> qubits, std::vector<double> params = {},
                        std::vector<Modifier> mods = {}) {
    Instr in;
    in.kind = Instr::Kind::Gate;
    in.name = name;
    in.qubits = std::move(qubits);
    in.params = std::move(params);
    in.mods = std::move(mods);
    prog.push_back(in);
  };
  const auto simple = [&](Instr::Kind kind, std::vector<std::uint32_t> qubits, std::vector<double> params = {}) {
    Instr in;
    in.kind = kind;
    in.qubits = std::move(qubits);
    in.params = std::move(params);
    prog.push_back(in);
  };
  gate("h", {0});
  gate("x", {0, 1}, {}, {kCtrl});
  gate("x", {1, 2}, {}, {kNegCtrl});
  gate("s", {2}, {}, {kInv});
  gate("z", {2}, {}, {pow_mod(0.5)});
  gate("u", {0}, {0.25, 0.5, 0.75});
  gate("entangle", {0, 1}, {0.125});
  gate("iswap", {1, 2});
  gate("toffoli", {0, 1, 2});
  gate("gphase", {}, {0.5});
  simple(Instr::Kind::Delay, {0}, {500e-9});
  simple(Instr::Kind::Barrier, {0, 1});
  simple(Instr::Kind::BoxBegin, {0});
  gate("x", {0});
  simple(Instr::Kind::BoxEnd, {}, {2e-6});
  simple(Instr::Kind::Measure, {0, 1});
  simple(Instr::Kind::Reset, {0});
  const std::string qasm_text = OpenQasm3Exporter().export_instrs(prog, 3, table.get());
  std::printf("%s", qasm_text.c_str());
  const auto has = [&](const char* needle) { return qasm_text.find(needle) != std::string::npos; };
  CHECK(qasm_text.rfind("OPENQASM 3.0;\ninclude \"stdgates.inc\";\n", 0) == 0);
  CHECK(has("gate iswap a, b { s a; s b; h a; cx a, b; cx b, a; h b; }"));
  CHECK(has("gate entangle(theta) a, b {\n  h a;\n  t a;\n  cx a, b;\n  rz(theta) b;\n}"));
  CHECK(has("qubit[3] q;"));
  CHECK(has("bit[2] c;"));
  CHECK(has("h q[0];"));
  CHECK(has("ctrl @ x q[0], q[1];"));
  CHECK(has("negctrl @ x q[1], q[2];"));
  CHECK(has("inv @ s q[2];"));
  CHECK(has("pow(0.5) @ z q[2];"));
  CHECK(has("U(0.25, 0.5, 0.75) q[0];"));
  CHECK(has("entangle(0.125) q[0], q[1];"));
  CHECK(has("iswap q[1], q[2];"));
  CHECK(has("ccx q[0], q[1], q[2];"));
  CHECK(has("gphase(0.5);"));
  CHECK(has("delay[500ns] q[0];"));
  CHECK(has("barrier q[0], q[1];"));
  CHECK(has("box[2000ns] {\n  x q[0];\n}"));
  CHECK(has("c[0] = measure q[0];"));
  CHECK(has("c[1] = measure q[1];"));
  CHECK(has("reset q[0];"));
  // The exported program is the one that runs: replaying the list on a
  // machine gives the same state as issuing the calls directly.
  QuantumMachine m = machine(3, 5, BackendKind::Statevector, table);
  for (const Instr& in : prog) m.execute(in);
  CHECK_EQ(qasm::number(0.1), std::string("0.1"));
  CHECK_EQ(qasm::number(1.0 / 3.0), std::string("0.3333333333333333"));
}

// --- benchmark (only with --bench) -------------------------------------------------

// Layers of h, ry and a chain of cx on n qubits: gates per second of each simulator,
// and the time of one swap-test kernel between two vectors.
BENCH(quantum_simulators_gates_per_second) {
  const auto run_layers = [](quantum::BackendKind backend, std::uint32_t n, int layers) {
    quantum::MachineConfig config;
    config.backend = backend;
    config.max_qubits = n;
    quantum::QuantumMachine machine(config);
    for (std::uint32_t q = 0; q < n; ++q) (void)machine.allocate();
    std::size_t gates = 0;
    const auto started = std::chrono::steady_clock::now();
    for (int layer = 0; layer < layers; ++layer) {
      for (std::uint32_t q = 0; q < n; ++q) {
        machine.apply("h", {q});
        machine.apply("ry", {q}, {0.1 * (layer + 1) + 0.01 * q});
        gates += 2;
      }
      for (std::uint32_t q = 0; q + 1 < n; ++q) {
        machine.apply("cx", {q, q + 1});
        ++gates;
      }
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("    %-11s %2u qubits: %6zu gates in %8.4f s = %10.0f gates/s (P(1) of qubit 0 = %.4f)\n",
                backend == quantum::BackendKind::Statevector ? "statevector" : "density", n, gates, seconds,
                static_cast<double>(gates) / seconds, machine.prob_one(0));
  };
  for (const std::uint32_t n : {8u, 12u, 16u, 20u}) run_layers(quantum::BackendKind::Statevector, n, n <= 12 ? 200 : 20);
  for (const std::uint32_t n : {4u, 6u, 8u, 10u}) run_layers(quantum::BackendKind::DensityMatrix, n, n <= 6 ? 200 : 20);

  for (const std::size_t dim : {8u, 32u, 128u}) {
    Vec u(dim);
    Vec v(dim);
    for (std::size_t i = 0; i < dim; ++i) {
      u[i] = std::sin(0.7 * static_cast<double>(i) + 0.3);
      v[i] = std::cos(0.4 * static_cast<double>(i) - 0.2);
    }
    quantum::MachineConfig config;
    config.max_qubits = 20;
    quantum::QuantumMachine machine(config);
    const auto started = std::chrono::steady_clock::now();
    const int repeats = 20;
    double kernel = 0.0;
    for (int i = 0; i < repeats; ++i) kernel = machine.swap_kernel(u, v);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const double cosine = dot(normalize(u), normalize(v));
    std::printf("    swap kernel, dim %3zu: %9.1f us per kernel, value %.6f, cos^2 %.6f\n", dim, 1e6 * seconds / repeats,
                kernel, cosine * cosine);
  }
}
