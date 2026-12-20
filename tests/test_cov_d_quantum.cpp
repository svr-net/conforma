// The parts of the quantum machine that the other quantum tests do not reach: the names of
// units and backends, integer powers, the density-matrix reset, noise channels and kernels
// seen by an observer, instructions that allocate and release, arity errors, and the export
// of instructions OpenQASM 3 cannot express.
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "conforma/quantum.hpp"
#include "test_framework.hpp"

using namespace conforma;
using namespace conforma::quantum;

namespace {
constexpr double kTol = 1e-12;

ParamExpr text_param(double v, std::string text) {
  return ParamExpr{[v](std::span<const double>) { return v; }, std::move(text)};
}

QuantumMachine density(std::size_t qubits, std::shared_ptr<const GateTable> table = nullptr) {
  MachineConfig config;
  config.backend = BackendKind::DensityMatrix;
  QuantumMachine m(config, std::move(table));
  for (std::size_t i = 0; i < qubits; ++i) m.allocate();
  return m;
}

bool throws_invalid(const std::function<void()>& f) {
  try {
    f();
  } catch (const std::invalid_argument&) {
    return true;
  }
  return false;
}

bool throws_runtime(const std::function<void()>& f) {
  try {
    f();
  } catch (const std::runtime_error&) {
    return true;
  }
  return false;
}
}  // namespace

TEST(cov_d_quantum, every_unit_has_its_name_and_its_seconds) {
  CHECK_EQ(std::string(unit_name(TimeUnit::ns)), std::string("ns"));
  CHECK_EQ(std::string(unit_name(TimeUnit::us)), std::string("us"));
  CHECK_EQ(std::string(unit_name(TimeUnit::ms)), std::string("ms"));
  CHECK_EQ(std::string(unit_name(TimeUnit::s)), std::string("s"));
  CHECK_EQ(std::string(unit_name(TimeUnit::dt)), std::string("dt"));
  CHECK_NEAR((Duration{3.0, TimeUnit::dt}).seconds(2e-9), 6e-9, 1e-22);
  CHECK_NEAR((Duration{1.5, TimeUnit::s}).seconds(), 1.5, kTol);
}

TEST(cov_d_quantum, the_backends_and_the_exporter_say_what_they_are) {
  StatevectorBackend pure;
  DensityMatrixBackend mixed;
  CHECK_EQ(std::string(pure.name()), std::string("statevector"));
  CHECK_EQ(std::string(mixed.name()), std::string("density-matrix"));
  CHECK_EQ(std::string(OpenQasm3Exporter().format()), std::string("openqasm3"));
  // A pure state has no room for a noise channel.
  pure.grow(1);
  const std::vector<Matrix> ops = kraus_operators("depolarizing", 0.1);
  CHECK(throws_runtime([&] { pure.apply_kraus(ops, 0); }));
}

TEST(cov_d_quantum, an_integer_power_is_repeated_multiplication) {
  const Matrix s = *builtin_gate("s", {});
  const Matrix z = *builtin_gate("z", {});
  const Matrix sdg = *builtin_gate("sdg", {});
  CHECK(matrix_power(s, 2.0).distance(z) < kTol);
  CHECK(matrix_power(s, -1.0).distance(sdg) < kTol);
  CHECK(matrix_power(s, 0.0).distance(Matrix::identity(2)) < kTol);
  CHECK(matrix_power(s, 5.0).distance(s) < kTol);  // s^4 is the identity
  CHECK(!builtin_gate("no_such_gate", {}).has_value());
}

TEST(cov_d_quantum, a_matrix_of_nans_has_no_eigenvectors) {
  Matrix m(2);
  m(0, 0) = std::numeric_limits<double>::quiet_NaN();
  m(1, 1) = 1.0;
  std::vector<Complex> values;
  Matrix vectors;
  CHECK(!eigen_unitary(m, values, vectors));
}

TEST(cov_d_quantum, reset_on_the_density_matrix_is_a_channel) {
  QuantumMachine m = density(1);
  m.apply("x", {0});
  CHECK_NEAR(m.prob_one(0), 1.0, kTol);
  m.reset(0);
  CHECK_NEAR(m.prob_one(0), 0.0, kTol);
  m.apply("h", {0});
  m.reset(0);
  CHECK_NEAR(m.prob_one(0), 0.0, kTol);
}

TEST(cov_d_quantum, the_observer_sees_channels_and_swap_tests) {
  QuantumMachine m = density(2);
  std::vector<ExecRecord> seen;
  m.set_observer([&](const ExecRecord& r) { seen.push_back(r); });
  m.channel("depolarizing", 0.25, 0);
  const std::uint32_t a[1] = {0};
  const std::uint32_t b[1] = {1};
  const double overlap = m.swap_test(a, b, 0);
  CHECK(seen.size() >= 2);
  bool channel = false;
  bool swap = false;
  for (const ExecRecord& r : seen) {
    if (r.op == "channel") {
      channel = true;
      CHECK_EQ(r.detail, std::string("depolarizing(0.25)"));
      CHECK_EQ(r.qubits.size(), std::size_t{1});
    }
    if (r.op == "swap_test") {
      swap = true;
      CHECK(r.has_value);
      CHECK_NEAR(r.value, overlap, kTol);
      CHECK_EQ(r.detail, std::string("shots=0"));
    }
  }
  CHECK(channel);
  CHECK(swap);
}

TEST(cov_d_quantum, kernels_of_a_zero_vector_take_the_first_basis_vector) {
  QuantumMachine m;
  const std::vector<double> zero = {0.0, 0.0};
  const std::vector<double> e0 = {1.0, 0.0};
  const std::vector<double> e1 = {0.0, 1.0};
  CHECK_NEAR(m.swap_kernel(zero, e0), 1.0, 1e-9);
  CHECK_NEAR(m.swap_kernel(zero, e1), 0.0, 1e-9);
  CHECK_NEAR(m.hadamard_kernel(zero, e0), 1.0, 1e-9);
  CHECK_NEAR(m.hadamard_kernel(zero, e1), 0.0, 1e-9);
  // Sampled: the estimate is a whole number of shots and stays in [-1, 1].
  const double sampled = m.hadamard_kernel(e0, e0, 64);
  CHECK_NEAR(sampled, 1.0, 1e-9);
  const double half = m.hadamard_kernel(e0, std::vector<double>{1.0, 1.0}, 200);
  CHECK(half > 0.4 && half < 1.0);
  CHECK(throws_invalid([&] { m.hadamard_kernel({}, {}); }));
  CHECK(throws_invalid([&] { m.hadamard_kernel(e0, {1.0, 2.0, 3.0}); }));
}

TEST(cov_d_quantum, instructions_allocate_and_release) {
  QuantumMachine m;
  Instr alloc;
  alloc.kind = Instr::Kind::Alloc;
  alloc.qubits = {0, 1};
  m.execute(alloc);
  CHECK(m.is_allocated(0));
  CHECK(m.is_allocated(1));
  m.apply("x", {1});
  Instr release;
  release.kind = Instr::Kind::Release;
  release.qubits = {1};
  m.execute(release);
  CHECK(!m.is_allocated(1));
  CHECK_EQ(m.live_qubits(), std::size_t{1});
}

TEST(cov_d_quantum, operand_counts_of_calibrations_and_gates_are_checked) {
  auto table = std::make_shared<GateTable>();
  // defcal x with a body of two operands: x has one.
  Calibration cal;
  GateDef body;
  body.name = "x";
  body.qubit_names = {"a", "b"};
  body.body.push_back(GateBodyOp{"cx", {}, {}, {0, 1}});
  cal.body = body;
  table->calibrate("x", cal);
  // gate pair a, b { cx a, b; }
  GateDef pair;
  pair.name = "pair";
  pair.qubit_names = {"a", "b"};
  pair.body.push_back(GateBodyOp{"cx", {}, {}, {0, 1}});
  table->define(pair);
  QuantumMachine m = density(3, table);
  CHECK(throws_invalid([&] { m.apply("x", {0}); }));
  CHECK(throws_invalid([&] { m.apply("pair", {0}); }));
  CHECK(throws_invalid([&] { m.apply("pair", {0, 1}, {0.5}); }));
  m.apply("pair", {0, 1});
}

TEST(cov_d_quantum, the_duration_of_a_gate_counts_the_controls_of_its_body) {
  auto table = std::make_shared<GateTable>();
  // gate cc a, b, c { ctrl @ ctrl @ x a, b, c; negctrl @ h b, c; }
  GateDef cc;
  cc.name = "cc";
  cc.qubit_names = {"a", "b", "c"};
  cc.body.push_back(GateBodyOp{"x", {}, {BodyModifier{Modifier::Kind::Ctrl, 1, {}}, BodyModifier{Modifier::Kind::Ctrl, 1, {}}}, {0, 1, 2}});
  cc.body.push_back(GateBodyOp{"h", {}, {BodyModifier{Modifier::Kind::NegCtrl, 1, {}}}, {1, 2}});
  table->define(cc);
  TimingModel timing;
  // ccx (three operands) then a controlled h (two operands), one after the other on b and c.
  CHECK_NEAR(gate_duration(table.get(), timing, "cc", 0, 3), timing.gate_3q + timing.gate_2q, 1e-20);
}

TEST(cov_d_quantum, definitions_export_powers_and_refuse_missing_text) {
  CHECK_EQ(qasm::builtin_definition("h"), std::string(""));
  CHECK_EQ(qasm::modifier_prefix(Modifier::Kind::Pow, 1, "2"), std::string("pow(2) @ "));
  GateDef g;
  g.name = "half";
  g.qubit_names = {"a"};
  g.body.push_back(GateBodyOp{"x", {}, {BodyModifier{Modifier::Kind::Pow, 1, text_param(0.5, "0.5")}}, {0}});
  CHECK(qasm::gate_definition(g).find("pow(0.5) @ x a;") != std::string::npos);
  GateDef no_k = g;
  no_k.body[0].mods[0].k.text.clear();
  CHECK(throws_runtime([&] { qasm::gate_definition(no_k); }));
  GateDef no_param;
  no_param.name = "turn";
  no_param.qubit_names = {"a"};
  no_param.body.push_back(GateBodyOp{"rz", {text_param(0.25, "")}, {}, {0}});
  CHECK(throws_runtime([&] { qasm::gate_definition(no_param); }));
}

TEST(cov_d_quantum, the_export_marks_what_openqasm_cannot_say) {
  std::vector<Instr> prog;
  const auto add = [&](Instr::Kind kind, std::vector<std::uint32_t> qubits, std::string name = {},
                       std::vector<double> params = {}) {
    Instr in;
    in.kind = kind;
    in.qubits = std::move(qubits);
    in.name = std::move(name);
    in.params = std::move(params);
    prog.push_back(in);
  };
  add(Instr::Kind::BoxBegin, {0});
  add(Instr::Kind::BoxBegin, {0});
  add(Instr::Kind::Gate, {0}, "x");
  add(Instr::Kind::BoxEnd, {}, "", {1e-7});
  add(Instr::Kind::BoxEnd, {}, "", {3e-7});
  add(Instr::Kind::Channel, {1}, "depolarizing", {0.125});
  add(Instr::Kind::Channel, {1}, "phase_damping");
  add(Instr::Kind::Expect, {0, 1}, "ZZ");
  add(Instr::Kind::SwapTest, {0, 1});
  Instr kernel;
  kernel.kind = Instr::Kind::SwapKernel;
  kernel.vec_u = {1.0, 0.0, 0.0};
  kernel.vec_v = {0.0, 1.0, 0.0};
  prog.push_back(kernel);
  const std::string text = OpenQasm3Exporter().export_instrs(prog, 2, nullptr);
  const auto has = [&](const char* needle) { return text.find(needle) != std::string::npos; };
  CHECK(has("box[300ns] {\n  box[100ns] {\n    x q[0];\n  }\n}"));
  CHECK(has("// conforma: noise channel depolarizing(0.125) q[1] (not expressible in OpenQASM 3)"));
  CHECK(has("// conforma: noise channel phase_damping(0) q[1]"));
  CHECK(has("// conforma: expect(\"ZZ\") on q[0], q[1]"));
  CHECK(has("// conforma: swap test on q[0], q[1]"));
  CHECK(has("// conforma: amplitude-encoded swap kernel (dimension 3)"));
}

TEST(cov_d_quantum, a_gate_table_lists_its_gates_and_calibrations) {
  GateTable table;
  CHECK(table.gates().empty());
  CHECK(table.calibrations().empty());
  GateDef pair;
  pair.name = "pair";
  pair.qubit_names = {"a", "b"};
  pair.body.push_back(GateBodyOp{"cx", {}, {}, {0, 1}});
  table.define(pair);
  Calibration slow;
  slow.duration = 2e-8;
  table.calibrate("h", slow);
  CHECK_EQ(table.gates().size(), std::size_t{1});
  CHECK_EQ(table.gates().at("pair").arity(), std::size_t{2});
  CHECK_EQ(table.calibrations().size(), std::size_t{1});
  CHECK_EQ(table.calibrations().at("h").duration, 2e-8);
}

TEST(cov_d_quantum, two_machines_of_one_seed_draw_the_same_numbers) {
  MachineConfig config;
  config.seed = 7;
  QuantumMachine a(config);
  QuantumMachine b(config);
  for (int i = 0; i < 4; ++i) CHECK_EQ(a.rng().next(), b.rng().next());
  config.seed = 8;
  QuantumMachine c(config);
  QuantumMachine d;
  CHECK(c.rng().next() != d.rng().next());
}
